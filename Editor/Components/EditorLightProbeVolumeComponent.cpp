/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "EditorLightProbeVolumeComponent.h"

#include "App.h"

#include <Entity.h>
#include <LightProbe.h>
#include <ProbeRefine.h>
#include <Scene.h>
#include <Threads.h>
#include <ToolKit.h>

#include <cstdarg>
#include <cstdio>
#include <filesystem>

#include <DebugNew.h>

namespace ToolKit
{
  namespace Editor
  {
    namespace
    {
      /** printf into a String, for the one line status the inspector shows. */
      String Format(const char* format, ...)
      {
        char buffer[256];
        va_list args;
        va_start(args, format);
        vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        return String(buffer);
      }
    } // namespace

    TKDefineClass(EditorLightProbeVolumeComponent, LightProbeVolumeComponent);

    EditorLightProbeVolumeComponent::EditorLightProbeVolumeComponent() {}

    EditorLightProbeVolumeComponent::~EditorLightProbeVolumeComponent()
    {
      // The bake thread holds a Scene pointer and writes the status the destructor is about to
      // free, so it has to be stopped and joined here rather than left to finish on its own.
      m_cancel      = true;
      m_voxelCancel = true;
      if (m_bakeThread.joinable())
      {
        m_bakeThread.join();
      }
      if (m_voxelThread.joinable())
      {
        m_voxelThread.join();
      }
      m_gpuContext = nullptr;
    }

    ComponentPtr EditorLightProbeVolumeComponent::Copy(EntityPtr ntt) { return Super::Copy(ntt); }

    void EditorLightProbeVolumeComponent::ParameterConstructor()
    {
      Super::ParameterConstructor();

      std::weak_ptr<EditorLightProbeVolumeComponent> weakSelf = Self<EditorLightProbeVolumeComponent>();

      Bake_Define(
          [weakSelf]() -> void
          {
            if (EditorLightProbeVolumeComponentPtr self = weakSelf.lock())
            {
              self->RequestBake();
            }
          },
          LightProbeVolumeCategory.Name,
          LightProbeVolumeCategory.Priority,
          true,
          true);

      // The volume's own parameter group stays hidden, so EntityView draws these two by hand
      // inside the entity's Light Probe block.
      VisualizeProbe_Define(false, LightProbeVolumeCategory.Name, LightProbeVolumeCategory.Priority, false, true);

      VisualizeProbeSize_Define(0.05f,
                                LightProbeVolumeCategory.Name,
                                LightProbeVolumeCategory.Priority,
                                false,
                                true,
                                {false, true, 0.001f, 10.0f, 0.01f});

      VisualizeProbeStatus_Define(false, LightProbeVolumeCategory.Name, LightProbeVolumeCategory.Priority, false, true);

      VisualizeProbeDensity_Define(false,
                                   LightProbeVolumeCategory.Name,
                                   LightProbeVolumeCategory.Priority,
                                   false,
                                   true);

      VoxelPlacement_Define(true, LightProbeVolumeCategory.Name, LightProbeVolumeCategory.Priority, false, true);

      PlacementVoxelSize_Define(LightProbeBake::ProbeLeakParams().voxelSize,
                                LightProbeVolumeCategory.Name,
                                LightProbeVolumeCategory.Priority,
                                false,
                                true,
                                {false, true, 0.02f, 2.0f, 0.01f});

      VisualizeVoxels_Define(false, LightProbeVolumeCategory.Name, LightProbeVolumeCategory.Priority, false, true);

      VisualizeVoxelInterior_Define(false,
                                    LightProbeVolumeCategory.Name,
                                    LightProbeVolumeCategory.Priority,
                                    false,
                                    true);
    }

    LightProbeBake::ProbeLeakParams EditorLightProbeVolumeComponent::GetPlacementParams() const
    {
      LightProbeBake::ProbeLeakParams params;
      params.placement = GetVoxelPlacementVal() ? LightProbeBake::ProbePlacementMode::Voxels
                                                : LightProbeBake::ProbePlacementMode::Rays;
      params.voxelSize = glm::max(GetPlacementVoxelSizeVal(), 0.001f);
      return params;
    }

    LightProbeBake::ProbeVoxelGridPtr EditorLightProbeVolumeComponent::GetVoxels() const
    {
      std::lock_guard<std::mutex> lock(m_voxelMutex);
      return m_voxels;
    }

    void EditorLightProbeVolumeComponent::SetVoxels(const LightProbeBake::ProbeVoxelGridPtr& voxels)
    {
      std::lock_guard<std::mutex> lock(m_voxelMutex);
      m_voxels = voxels;
    }

    void EditorLightProbeVolumeComponent::GetVoxelBox(Vec3& boxMin, Vec3& boxMax)
    {
      // The bake builds its grid over the drawn box and a cell around it (TraceBakeScene); the view
      // covers the same probes.
      const BoundingBox box = GetBoundingBox();
      const float margin    = glm::max(GetProbeSpacingVal(), 0.0f);
      boxMin                = Vec3(box.min) - Vec3(margin);
      boxMax                = Vec3(box.max) + Vec3(margin);
    }

    void EditorLightProbeVolumeComponent::RequestVoxelize()
    {
      if (m_baking.load() || m_voxelizing.load())
      {
        return;
      }

      // A finished voxelization is joined here as well as in Update, so a click right after one works.
      if (m_voxelThread.joinable())
      {
        m_voxelThread.join();
      }

      EntityPtr owner = OwnerEntity();
      if (owner == nullptr)
      {
        return;
      }

      ScenePtr scene = owner->m_scene.lock();
      if (scene == nullptr)
      {
        return;
      }

      // The snapshot reads engine objects, so it is taken on the frame thread, as for the bake.
      auto snapshot = std::make_shared<LightProbeBake::BakeScene>();
      String snapshotError;
      if (!LightProbeBake::BuildBakeScene(scene.get(), *snapshot, snapshotError))
      {
        m_voxelizeFailed = true;
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = "Voxelize failed: " + snapshotError;
        return;
      }

      LightProbeBake::ProbeVoxelGrid::Params params;
      GetVoxelBox(params.boxMin, params.boxMax);
      params.voxelSize = GetPlacementParams().voxelSize;
      params.cancel    = &m_voxelCancel;

      {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = Format("Voxelizing at %.2f...", params.voxelSize);
      }

      m_voxelizeFailed = false;
      m_voxelCancel    = false;
      m_voxelizing     = true;

      // Joined by Update, by the next request, or by the destructor.
      m_voxelThread    = std::thread(
          [this, snapshot, params]() -> void
          {
            auto grid = std::make_shared<LightProbeBake::ProbeVoxelGrid>();
            String error;
            const bool built = grid->Build(*snapshot, params, error);

            if (built)
            {
              SetVoxels(grid);
            }

            {
              std::lock_guard<std::mutex> lock(m_statusMutex);
              if (built)
              {
                m_status = Format("Voxelized %ux%ux%u at %.3f in %.2f s: %llu surface, %llu interior voxels.",
                                  grid->Dims().x,
                                  grid->Dims().y,
                                  grid->Dims().z,
                                  grid->VoxelSize(),
                                  grid->m_seconds,
                                  (unsigned long long) grid->m_surfaceCount,
                                  (unsigned long long) grid->m_interiorCount);
              }
              else
              {
                m_status = "Voxelize failed: " + error;
              }
            }

            m_voxelizeFailed = !built;
            m_voxelizing     = false;
          });
    }

    void EditorLightProbeVolumeComponent::RequestBake()
    {
      if (m_baking.load() || m_voxelizing.load())
      {
        return;
      }

      EntityPtr owner = OwnerEntity();
      if (owner == nullptr)
      {
        return;
      }

      ScenePtr scene = owner->m_scene.lock();
      if (scene == nullptr)
      {
        return;
      }

      const UVec3 resolution = ComputeBakeResolution();

      // A grid a bake cannot hold is refused rather than scaled down: a bake that covers a coarser
      // grid than the settings say is wrong in a way the author cannot see. The advice line names
      // the spacing that would fit, so nothing has to be bisected by hand.
      if (!ProbeGridFits(resolution))
      {
        const String advice = ProbeGridAdvice(resolution);
        TK_WRN("Light probe volume: %s", advice.c_str());

        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = "Bake refused. " + advice;
        return;
      }

      // The spacing is kept as typed, so the grid covers whole 8 probe bricks and spans more than
      // the drawn box: at 27 m spacing a brick is 216 m. The grid grows around the box's centre for
      // the bake alone; Size stays the box the author drew, and is the focus the bake traces and
      // refines in. Size used to be overwritten with the grown box, so the next bake started from it
      // and the probes spread over land nobody asked for. The runtime reads the grid in the box the
      // pool was baked in (GetBakedBox), not through Size.
      const Vec3 bakeSize   = ComputeBakeSize();

      // The bake traces world space radiance, so it gets the world box. A rotated node is the one
      // case this does not represent exactly: the grid is traced axis aligned around the world
      // bounds while the shader maps it back through the node's inverse transform.
      const BoundingBox box = GetBoundingBox();
      const Vec3 drawnSize  = glm::max(GetSizeVal(), Vec3(1.0e-6f));
      const Vec3 centre     = Vec3(box.min + box.max) * 0.5f;
      const Vec3 grownHalf  = Vec3(box.max - box.min) * 0.5f * (bakeSize / drawnSize);
      if (glm::any(glm::greaterThan(glm::abs(bakeSize - GetSizeVal()), Vec3(1.0e-4f))))
      {
        TK_LOG("Light probe volume: the %ux%ux%u probe grid at %.2f spacing spans %.2f %.2f %.2f around the "
               "drawn box of %.2f %.2f %.2f; only the drawn box is traced and refined.",
               resolution.x,
               resolution.y,
               resolution.z,
               GetProbeSpacingVal(),
               bakeSize.x,
               bakeSize.y,
               bakeSize.z,
               GetSizeVal().x,
               GetSizeVal().y,
               GetSizeVal().z);
      }

      const String relativeFile   = ResolveBakeFile();
      const bool absoluteBakeFile = std::filesystem::path(relativeFile).is_absolute();
      const String absoluteFile   = absoluteBakeFile ? relativeFile : ConcatPaths({ResourcePath(), relativeFile});

      LightProbeBake::BakeRequest request;
      request.scene             = scene.get();
      request.boxMin            = centre - grownHalf;
      request.boxMax            = centre + grownHalf;
      request.focusMin          = Vec3(box.min);
      request.focusMax          = Vec3(box.max);
      request.resolution        = resolution;
      request.samples           = GetBakeSamplesVal();
      request.bounces           = GetBakeBouncesVal();
      request.denoiseIterations = glm::max(GetBakeDenoiseVal(), 0);
      request.memoryBudgetBytes = MemoryBudgetBytes();

      // L1: the runtime reads four coefficients, and a quadratic bake measured no visible
      // difference on top of them for a 2.25x larger file.
      request.quality           = ProbeVolumeQuality::L1;
      request.leak              = GetPlacementParams();
      request.cancel            = &m_cancel;
      // The bar shows the step in flight and the status names it, so a bake with levels does not
      // sit at a full bar while the levels trace: step 1 is the lattice, each level is a scan and a
      // verification, and the last step writes the pool.
      const int refineSteps     = glm::clamp(GetRefineLevelsVal(), 0, (int) ProbeBrickPool::MaxLevels);
      const int totalSteps      = refineSteps > 0 ? 2 + 2 * refineSteps : 1;
      const float spacing       = GetProbeSpacingVal();
      request.onProgress        = [this, totalSteps, spacing](float progress) -> void
      {
        m_progress = progress;
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = Format("Step 1 of %d: lattice at %.2f m, %.0f%%", totalSteps, spacing, 100.0f * progress);
      };

      // The snapshot is taken here, on the frame thread: BuildBakeScene reads engine objects, and
      // doing that from the bake thread raced the frame loop - the coefficients came back as NaN,
      // which the shader interpolates across the whole volume and the GI disappears. Only the
      // tracing runs on the thread.
      auto snapshot = std::make_shared<LightProbeBake::BakeScene>();
      String snapshotError;
      if (!LightProbeBake::BuildBakeScene(scene.get(), *snapshot, snapshotError))
      {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = "Bake failed: " + snapshotError;
        return;
      }

      {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = Format("Baking %ux%ux%u probes, %d samples, %d bounces...",
                          resolution.x,
                          resolution.y,
                          resolution.z,
                          request.samples,
                          request.bounces);
      }

      const int refineLevels = glm::clamp(GetRefineLevelsVal(), 0, (int) ProbeBrickPool::MaxLevels);

      // The paths trace on the GPU when a Vulkan device or a GL 4.3 context can be had. The context
      // is made here on the frame thread, which owns SDL's windows, and Create leaves the editor's own
      // context current, so the worker's traces can make a GL one current for themselves.
      m_gpuContext           = nullptr;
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
          TK_WRN("Probe bake: %s Tracing on the CPU.", gpuError.c_str());
        }
      }

      m_progress   = 0.0f;
      m_cancel     = false;
      m_baking     = true;

      // Joined by Update on the main thread, or by the destructor when the component dies first.
      m_bakeThread = std::thread(
          [this, snapshot, request, absoluteFile, resolution, refineLevels]() -> void
          {
            LightProbeBake::BakeResult result;
            bool baked = LightProbeBake::TraceBakeScene(*snapshot, request, result);

            // The grid the probes were placed by is the one the voxel view shows.
            if (result.voxels != nullptr)
            {
              SetVoxels(result.voxels);
            }

            // The levels: the regions the lattice reads wrong are traced again at a third of the
            // spacing, level by level, with the bake's own samples, and kept as finer bricks.
            size_t levelBricks = 0;
            bool budgetCut     = false;

            // MemoryBudget bounds the whole pool, the levels included: the base took its share
            // when the trace checked it, and the levels get what is left. Nothing left means no
            // level is traced at all - the base alone already fills the budget.
            size_t levelBudget = 0;
            if (request.memoryBudgetBytes > 0)
            {
              const size_t fitting = ProbeBrickPoolBricksWithin(request.memoryBudgetBytes);
              levelBudget          = fitting > result.slottedBricks ? fitting - result.slottedBricks : 0;
              budgetCut            = refineLevels > 0 && levelBudget == 0;
            }

            if (baked && refineLevels > 0 && !budgetCut && !m_cancel.load())
            {
              m_progress = 0.0f;

              LightProbeBake::ProbeRefineParams refine;
              refine.levels         = refineLevels;
              refine.maxAddedBricks = levelBudget;
              refine.split          = (int) ProbeBrickPool::LevelSplit;
              refine.cancel         = &m_cancel;
              const int steps       = 2 + 2 * refineLevels;
              refine.onProgress     = [this, steps](const LightProbeBake::ProbeRefineProgress& progress) -> void
              {
                m_progress = progress.progress;

                String step;
                switch (progress.stage)
                {
                  case LightProbeBake::ProbeRefineStage::Scan:
                    step = Format("Step %d of %d: level %d of %d at %.2f m, scanning %zu of %zu bricks, %.0f%%",
                                  2 * progress.level,
                                  steps,
                                  progress.level,
                                  progress.levels,
                                  progress.spacing,
                                  progress.done,
                                  progress.total,
                                  100.0f * progress.progress);
                    break;
                  case LightProbeBake::ProbeRefineStage::Verify:
                    step = Format("Step %d of %d: level %d of %d at %.2f m, tracing region %zu of %zu, %.0f%%",
                                  2 * progress.level + 1,
                                  steps,
                                  progress.level,
                                  progress.levels,
                                  progress.spacing,
                                  glm::min(progress.done + 1, progress.total),
                                  progress.total,
                                  100.0f * progress.progress);
                    break;
                  case LightProbeBake::ProbeRefineStage::Write:
                    step =
                        Format("Step %d of %d: writing %zu level bricks into the pool", steps, steps, progress.total);
                    break;
                }

                std::lock_guard<std::mutex> lock(m_statusMutex);
                m_status = step;
              };

              ProbeBrickPool refined;
              refine.output = &refined;

              LightProbeBake::ProbeRefineReport report;
              String refineError;
              if (LightProbeBake::AnalyzeProbeRefinement(*snapshot, request, result, refine, report, refineError))
              {
                result.bricks = std::move(refined);
                levelBricks   = report.addedBricks;
                budgetCut     = report.budgetReached;
              }
              else
              {
                baked        = false;
                result.error = refineError;
              }
            }

            bool saved = false;
            if (baked)
            {
              saved = SaveProbeBrickPool(absoluteFile, result.bricks);
            }

            std::lock_guard<std::mutex> lock(m_statusMutex);

            if (m_cancel.load())
            {
              m_status = "Bake cancelled.";
            }
            else if (!baked)
            {
              m_status = "Bake failed: " + result.error;
            }
            else if (!saved)
            {
              m_status = "Bake finished but " + absoluteFile + " could not be written.";
            }
            else
            {
              m_status = Format("Baked %ux%ux%u probes in %.1f s (%u traced, %u filled, %u of %zu "
                                "bricks slotted, %zu level bricks, %.1f of %.1f MB).",
                                resolution.x,
                                resolution.y,
                                resolution.z,
                                result.seconds,
                                result.validProbes,
                                result.filledProbes,
                                result.slottedBricks,
                                result.bricks.BrickCount(),
                                levelBricks,
                                (double) result.bricks.PoolBytes() / (1024.0 * 1024.0),
                                (double) request.memoryBudgetBytes / (1024.0 * 1024.0));

              if (budgetCut)
              {
                m_status += " The levels stopped at MemoryBudget; raise it to keep more of them.";
              }
            }

            m_bakeSucceeded = baked && saved;
            m_baking        = false;
          });
    }

    void EditorLightProbeVolumeComponent::RequestCancelBake()
    {
      if (m_baking.load())
      {
        m_cancel = true;
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status = "Cancelling, stopping after the probe in flight...";
      }
    }

    String EditorLightProbeVolumeComponent::GetBakeStatus() const
    {
      std::lock_guard<std::mutex> lock(m_statusMutex);
      return m_status;
    }

    void EditorLightProbeVolumeComponent::Update()
    {
      // The entity mirrors these values into its own parameter group; a bake writes BakeFile and
      // the box edit tool writes Size and PositionOffset straight onto the component.
      if (EntityPtr owner = OwnerEntity())
      {
        if (LightProbe* probe = owner->As<LightProbe>())
        {
          probe->SyncFromComponent();
        }
      }

      if (!m_voxelizing.load() && m_voxelThread.joinable())
      {
        m_voxelThread.join();
      }

      // The voxel view voxelizes the drawn box the first time it is turned on.
      if ((GetVisualizeVoxelsVal() || GetVisualizeVoxelInteriorVal()) && !m_voxelizeFailed && GetVoxels() == nullptr)
      {
        RequestVoxelize();
      }

      if (m_baking.load())
      {
        return;
      }

      if (!m_bakeThread.joinable())
      {
        // The thread has not finished yet, or there is no bake to finish.
        return;
      }

      m_bakeThread.join();
      m_gpuContext = nullptr;

      if (!m_bakeSucceeded)
      {
        return;
      }

      // A finished bake is a new file on disk even when the path did not change. The BakeFile
      // callback's path guard exists for the entity mirror traffic, so go through the path that
      // suppresses it and loads the file exactly once; otherwise a re-bake of the same file kept
      // the previous bake on screen until the scene was reopened.
      ApplyBakeFile(ResolveBakeFile());

      // BakeFile and the Size the bake grew to live in the scene file, so it is saved with them.
      if (EntityPtr owner = OwnerEntity())
      {
        if (LightProbe* probe = owner->As<LightProbe>())
        {
          probe->SyncFromComponent();
        }

        GetApp()->SaveSceneAfterBake(owner->m_scene.lock(), "Probe bake");
      }
    }

  } // namespace Editor
} // namespace ToolKit
