/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightmapBaker.h
 *
 * Runs the lightmap bake of a scene from its LightmapSettings. The App owns the one instance and
 * ticks it every frame; World Settings -> Lightmap and the BakeLightmaps console command drive it.
 */

#include "ToolKit.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace ToolKit
{
  // Declared only: App.h includes this header, and modules that include App.h do not see the bake
  // module's headers.
  namespace LightProbeBake
  {
    class GpuBakeContext;
    struct LightmapBakeJob;
  } // namespace LightProbeBake

  namespace Editor
  {

    /**
     * The snapshot is taken on the frame thread when a bake is asked for, the trace runs on a thread of
     * its own, and Update picks the result up and links the entities - again on the frame thread,
     * because that touches the scene. One bake at a time.
     */
    class TK_EDITOR_API LightmapBaker
    {
     public:
      LightmapBaker();
      ~LightmapBaker();

      LightmapBaker(const LightmapBaker&)            = delete;
      LightmapBaker& operator=(const LightmapBaker&) = delete;

      /** Starts a bake of `scene` with its m_lightmapSettings. Ignored while a bake runs. */
      void RequestBake(const ScenePtr& scene);

      void RequestCancel();

      bool IsBaking() const { return m_baking.load(); }

      /** Progress of the running bake over all of its steps, in [0, 1]. */
      float GetProgress() const { return m_progress.load(); }

      /**
       * Deletes the scene's bake: every LightmapComponent of `scene` drops its link (the component and
       * its LightmapScale stay) and the bake file is removed from disk. Refused while a bake runs.
       */
      void ClearBake(const ScenePtr& scene);

      /** Joins a finished bake and applies it to the scene that was baked, if it is still alive. */
      void Update();

      /** Stops and joins a running bake and drops its result. The App calls it before the engine goes. */
      void Shutdown();

      String GetStatus() const;

     private:
      std::thread m_bakeThread;
      mutable std::mutex m_statusMutex;
      std::atomic<bool> m_baking {false};
      std::atomic<bool> m_cancel {false};
      std::atomic<float> m_progress {0.0f};

      // Written by the worker, read on the frame thread once m_baking turns false.
      std::shared_ptr<LightProbeBake::LightmapBakeJob> m_job;

      /**
       * GL 4.3 context the worker traces on. Created and destroyed on the frame thread, because
       * windows belong to it; current on the worker only while the trace runs.
       */
      std::unique_ptr<LightProbeBake::GpuBakeContext> m_gpuContext;
      bool m_bakeSucceeded = false;

      /** The scene being baked, saved once the bake is applied to it. */
      std::weak_ptr<Scene> m_scene;
      String m_bakeFile;
      String m_status = "Not baked.";
    };

  } // namespace Editor
} // namespace ToolKit
