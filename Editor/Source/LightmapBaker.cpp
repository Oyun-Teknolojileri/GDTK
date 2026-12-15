/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightmapBaker.h"

#include "App.h"

#include <GpuPathTracer.h>
#include <LightmapBake.h>
#include <LightmapComponent.h>
#include <LightmapData.h>
#include <LightmapSettings.h>
#include <Scene.h>
#include <ToolKit.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include <DebugNew.h>

namespace ToolKit
{
  namespace Editor
  {
    namespace
    {
      String Format(const char* format, ...)
      {
        char buffer[512];
        va_list args;
        va_start(args, format);
        vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        return String(buffer);
      }

      /**
       * Where each step of the bake sits in the overall progress. The bake reports every step from
       * zero to one; the bar shows the whole bake, so each step fills its own share of it. The trace
       * is nearly all of the time.
       */
      struct StepShare
      {
        const char* step;
        float start;
        float end;
      };

      const StepShare StepShares[] = {
          {"Unwrapping meshes",         0.0f,  0.15f},
          {"Packing atlases",           0.15f, 0.15f},
          {"Tracing texels on the GPU", 0.15f, 0.95f},
          {"Tracing texels",            0.15f, 0.95f},
          {"Filtering",                 0.95f, 0.99f},
          {"Done",                      1.0f,  1.0f },
      };

      float OverallProgress(const char* step, float progress, float previous)
      {
        for (const StepShare& share : StepShares)
        {
          if (std::strcmp(step, share.step) == 0)
          {
            return glm::mix(share.start, share.end, progress);
          }
        }
        return previous;
      }
    } // namespace

    LightmapBaker::LightmapBaker() {}

    LightmapBaker::~LightmapBaker() { Shutdown(); }

    void LightmapBaker::Shutdown()
    {
      // The worker writes the status this object owns, so it is stopped before the object goes.
      m_cancel = true;
      if (m_bakeThread.joinable())
      {
        m_bakeThread.join();
      }
      m_baking     = false;
      m_gpuContext = nullptr;
      m_job        = nullptr;
    }

    void LightmapBaker::RequestBake(const ScenePtr& scene)
    {
      if (m_baking.load() || scene == nullptr || scene->m_lightmapSettings == nullptr)
      {
        return;
      }

      // A finished thread that Update has not joined yet still holds the previous result.
      if (m_bakeThread.joinable())
      {
        m_bakeThread.join();
        m_gpuContext = nullptr;
      }

      const LightmapSettingsPtr settings = scene->m_lightmapSettings;

      LightProbeBake::LightmapBakeRequest request;
      request.scene         = scene.get();
      request.texelsPerUnit = settings->GetTexelsPerUnitVal();
      request.atlasSize     = (uint) glm::max(settings->GetAtlasSizeVal(), 64);
      request.maxAtlases    = (uint) glm::max(settings->GetMaxAtlasesVal(), 1);
      request.samples       = glm::max(settings->GetBakeSamplesVal(), 1);
      request.bounces       = glm::max(settings->GetBakeBouncesVal(), 0);
      request.denoise       = glm::max(settings->GetBakeDenoiseVal(), 0);
      request.cancel        = &m_cancel;
      request.onProgress    = [this](float progress, const char* step) -> void
      {
        m_progress = OverallProgress(step, progress, m_progress.load());
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = Format("%s, %.0f%%", step, 100.0f * progress);
      };

      // The snapshot reads engine objects, so it is taken here on the frame thread; the worker only
      // sees the copy.
      auto job = std::make_shared<LightProbeBake::LightmapBakeJob>();
      String error;
      if (!LightProbeBake::PrepareLightmapBake(request, *job, error))
      {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = "Bake refused: " + error;
        return;
      }

      // The worker must not reach the scene through the request.
      request.scene = nullptr;

      // Always on the GPU when there is one: Vulkan, else a GL 4.3 compute context, else the CPU.
      // The context is made here on the frame thread, which owns SDL's windows; the worker makes it
      // current for the trace, and a tracer that fails to start or to trace falls back to the CPU.
      m_gpuContext  = nullptr;
      {
        auto context = std::make_unique<LightProbeBake::GpuBakeContext>();
        String gpuError;
        if (context->Create(gpuError))
        {
          m_gpuContext = std::move(context);
          request.gpu  = m_gpuContext.get();
        }
        else
        {
          TK_WRN("Lightmap bake: %s Tracing on the CPU.", gpuError.c_str());
        }
      }

      const String relativeFile   = settings->ResolveBakeFile(scene.get());
      const bool absoluteBakeFile = std::filesystem::path(relativeFile).is_absolute();
      const String absoluteFile   = absoluteBakeFile ? relativeFile : ConcatPaths({ResourcePath(), relativeFile});

      {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = Format("Baking %zu entities over %zu meshes...", job->instances.size(), job->meshes.size());
        if (job->skippedPrefabEntities > 0)
        {
          m_status += Format(" %u prefab entities are left out.", job->skippedPrefabEntities);
        }
      }

      m_job           = job;
      m_scene         = scene;
      m_bakeFile      = relativeFile;
      m_bakeSucceeded = false;
      m_cancel        = false;
      m_progress      = 0.0f;
      m_baking        = true;

      m_bakeThread = std::thread(
          [this, job, request, absoluteFile]() -> void
          {
            LightmapData data;
            LightProbeBake::LightmapBakeStats stats;
            String bakeError;
            bool baked = LightProbeBake::BakeLightmaps(*job, request, data, stats, bakeError);
            bool saved = baked && SaveLightmapData(absoluteFile, data);

            std::lock_guard<std::mutex> lock(m_statusMutex);
            if (m_cancel.load())
            {
              m_status = "Bake cancelled.";
            }
            else if (!baked)
            {
              m_status = "Bake failed: " + bakeError;
            }
            else if (!saved)
            {
              m_status = "Bake finished but " + absoluteFile + " could not be written.";
            }
            else
            {
              m_status = Format("Baked %u entities into %u atlases of %ux%u (%zu texels, %.2f texels per unit) in "
                                "%.1f s on %s.",
                                stats.instances,
                                stats.atlases,
                                stats.atlasSize.x,
                                stats.atlasSize.y,
                                stats.coveredTexels,
                                stats.texelsPerUnit,
                                stats.seconds,
                                stats.device.c_str());
            }

            m_bakeSucceeded = baked && saved && !m_cancel.load();
            m_baking        = false;
          });
    }

    void LightmapBaker::RequestCancel()
    {
      if (m_baking.load())
      {
        m_cancel = true;
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = "Cancelling...";
      }
    }

    void LightmapBaker::ClearBake(const ScenePtr& scene)
    {
      if (scene == nullptr || scene->m_lightmapSettings == nullptr || m_baking.load())
      {
        return;
      }

      // Every bake file an entity links to, not only the one the settings name: a bake from before the
      // file setting changed is just as much part of the scene's bake.
      std::vector<String> files;
      size_t cleared = 0;
      for (const EntityPtr& entity : scene->GetEntities())
      {
        LightmapComponentPtr component = entity != nullptr ? entity->GetComponent<LightmapComponent>() : nullptr;
        if (component == nullptr)
        {
          continue;
        }

        const String file = component->GetBakeFileVal();
        if (!file.empty())
        {
          if (std::find(files.begin(), files.end(), file) == files.end())
          {
            files.push_back(file);
          }
          ++cleared;
        }
        component->ClearBake();
      }

      const String settingsFile = scene->m_lightmapSettings->ResolveBakeFile(scene.get());
      if (std::find(files.begin(), files.end(), settingsFile) == files.end())
      {
        files.push_back(settingsFile);
      }

      size_t deleted = 0;
      for (const String& file : files)
      {
        LightmapComponent::ForgetCachedBake(file);

        const bool absolute = std::filesystem::path(file).is_absolute();
        const String onDisk = absolute ? file : ConcatPaths({ResourcePath(), file});
        std::error_code error;
        if (std::filesystem::remove(onDisk, error))
        {
          ++deleted;
          TK_LOG("Lightmap bake: deleted '%s'.", onDisk.c_str());
        }
        else if (error)
        {
          TK_WRN("Lightmap bake: '%s' could not be deleted (%s).", onDisk.c_str(), error.message().c_str());
        }
      }

      m_progress = 0.0f;
      std::lock_guard<std::mutex> lock(m_statusMutex);
      m_status = Format("Cleared the bake of %zu entities and deleted %zu bake file%s. Save the scene to keep it "
                        "cleared.",
                        cleared,
                        deleted,
                        deleted == 1 ? "" : "s");
    }

    String LightmapBaker::GetStatus() const
    {
      std::lock_guard<std::mutex> lock(m_statusMutex);
      return m_status;
    }

    void LightmapBaker::Update()
    {
      if (m_baking.load() || !m_bakeThread.joinable())
      {
        return;
      }

      m_bakeThread.join();
      m_gpuContext = nullptr;

      // The links are weak: entities of a scene closed during the bake are simply gone.
      if (m_bakeSucceeded && m_job != nullptr)
      {
        LightProbeBake::ApplyLightmapBake(*m_job, m_bakeFile);
        TK_LOG("Lightmap bake: linked %zu entities to '%s'.", m_job->instances.size(), m_bakeFile.c_str());

        // The links live in the scene file, so it is saved with them.
        GetApp()->SaveSceneAfterBake(m_scene.lock(), "Lightmap bake");
      }

      m_job   = nullptr;
      m_scene.reset();
    }

  } // namespace Editor
} // namespace ToolKit
