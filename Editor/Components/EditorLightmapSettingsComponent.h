/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include <GpuPathTracer.h>
#include <LightmapBake.h>
#include <LightmapSettingsComponent.h>

#include <atomic>
#include <mutex>
#include <thread>

namespace ToolKit
{
  namespace Editor
  {

    /**
     * The scene's lightmap settings with the Bake button.
     *
     * The bake snapshot is taken on the frame thread when Bake is pressed, the trace runs on a
     * thread of its own, and the App ticks Update every frame to pick the result up and link the
     * entities - again on the frame thread, because that touches the scene.
     */
    class TK_EDITOR_API EditorLightmapSettingsComponent : public LightmapSettingsComponent
    {
     public:
      TKDeclareClass(EditorLightmapSettingsComponent, LightmapSettingsComponent);

      EditorLightmapSettingsComponent();
      ~EditorLightmapSettingsComponent() override;

      ComponentPtr Copy(EntityPtr ntt) override;

      /** Starts a bake of the owning scene. */
      void RequestBake();

      void RequestCancelBake();

      bool IsBaking() const { return m_baking.load(); }

      /** Joins a finished bake and applies it. Called by the App every frame. */
      void Update();

      String GetBakeStatus() const;

     protected:
      void ParameterConstructor() override;

     private:
      std::thread m_bakeThread;
      mutable std::mutex m_statusMutex;
      std::atomic<bool> m_baking {false};
      std::atomic<bool> m_cancel {false};

      // Written by the worker, read on the main thread once m_baking turns false.
      std::shared_ptr<LightProbeBake::LightmapBakeJob> m_job;

      /**
       * GL 4.3 context the worker traces on. Created and destroyed on the frame thread, because
       * windows belong to it; current on the worker only while the trace runs.
       */
      std::unique_ptr<LightProbeBake::GpuBakeContext> m_gpuContext;
      bool m_bakeSucceeded = false;
      String m_bakeFile;
      String m_status = "Not baked.";

     public:
      TKDeclareParam(VariantCallback, Bake);
      TKDeclareParam(VariantCallback, CancelBake);

      /** Read only mirror of the bake status for the inspector. */
      TKDeclareParam(String, Status);
    };

    typedef std::shared_ptr<EditorLightmapSettingsComponent> EditorLightmapSettingsComponentPtr;

  } // namespace Editor
} // namespace ToolKit
