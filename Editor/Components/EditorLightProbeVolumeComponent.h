/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file EditorLightProbeVolumeComponent.h
 *
 * The editor half of a light probe volume: a Bake button that runs the CPU path tracer off the
 * frame thread, reports progress, and can be cancelled.
 *
 * The engine component stays data and upload only. The bake itself lives in
 * `Modules/LightProbeBake`, which the engine must not depend on, so the button and the worker
 * thread live here and the editor registers this subclass over the engine type.
 */

#include <GpuPathTracer.h>
#include <LightProbeBake.h>
#include <LightProbeVolumeComponent.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace ToolKit
{
  namespace Editor
  {
    class TK_EDITOR_API EditorLightProbeVolumeComponent : public LightProbeVolumeComponent
    {
     public:
      TKDeclareClass(EditorLightProbeVolumeComponent, LightProbeVolumeComponent);

      EditorLightProbeVolumeComponent();
      ~EditorLightProbeVolumeComponent() override;

      ComponentPtr Copy(EntityPtr ntt) override;

      /** Per frame tick from Scene::Update: joins a finished bake and loads its result. */
      void Update() override;

      /**
       * Starts a bake on its own thread. No-op while a bake runs or when the component has no
       * scene. The snapshot of the scene is taken on that thread too, so the scene must not be
       * edited while a bake runs; the viewport keeps rendering beside it.
       */
      void RequestBake() override;

      /** Asks the running bake to stop. It stops after the probe in flight. */
      void RequestCancelBake() override;

      bool IsBaking() const override { return m_baking.load(); }

      /** Fractions of the probes traced, 0 to 1. */
      float GetBakeProgress() const override { return m_progress.load(); }

      /** One line the inspector shows under the button. */
      String GetBakeStatus() const override;

      /**
       * Voxelizes the scene over the drawn box on a thread of its own, with the placement voxel size,
       * for the voxel view. No-op while a bake or a voxelization runs. A bake that places by voxels
       * replaces the grid with the one it used.
       */
      void RequestVoxelize();

      bool IsVoxelizing() const { return m_voxelizing.load(); }

      /** The latest placement grid, from a bake or RequestVoxelize; null before either. */
      LightProbeBake::ProbeVoxelGridPtr GetVoxels() const;

      /** Placement settings the bake and RequestVoxelize take. */
      LightProbeBake::ProbeLeakParams GetPlacementParams() const;

     protected:
      void ParameterConstructor() override;

     private:
      void FinishBake();

      /** The world box the placement grid covers: the drawn box and a probe cell around it. */
      void GetVoxelBox(Vec3& boxMin, Vec3& boxMax);

      void SetVoxels(const LightProbeBake::ProbeVoxelGridPtr& voxels);

      std::thread m_voxelThread;
      std::atomic<bool> m_voxelizing {false};
      std::atomic<bool> m_voxelCancel {false};

      /** Set when a voxelization failed, so the view does not start another one every frame. */
      std::atomic<bool> m_voxelizeFailed {false};

      /** Guards m_voxels, which the bake and voxelize threads write and the renderer reads. */
      mutable std::mutex m_voxelMutex;
      LightProbeBake::ProbeVoxelGridPtr m_voxels;

      std::thread m_bakeThread;
      mutable std::mutex m_statusMutex;

      /**
       * GL 4.3 context the worker traces the probe paths on. Created and destroyed on the frame
       * thread, because windows belong to it; each trace makes it current on the worker around
       * itself. Without one the bake traces on the CPU.
       */
      std::unique_ptr<LightProbeBake::GpuBakeContext> m_gpuContext;

      std::atomic<bool> m_baking {false};
      std::atomic<bool> m_cancel {false};
      std::atomic<float> m_progress {0.0f};

      // Written by the worker, read on the main thread once m_baking turns false.
      bool m_bakeSucceeded = false;
      String m_bakeFile    = "";
      String m_status      = "Not baked.";

     public:
      TKDeclareParam(VariantCallback, Bake);

      /**
       * Draws the volume's sample points in the viewport.
       *
       * An editor view toggle, so it lives on the editor half and not on the engine component or
       * the entity: nothing in the renderer or the bake reads it, and a shipped game has no
       * viewport to draw it in.
       */
      TKDeclareParam(bool, VisualizeProbe);

      /** Radius of one sample point marker, in world units. Only the view above reads it. */
      TKDeclareParam(float, VisualizeProbeSize);

      /**
       * Colours the points by what the bake did with each probe instead of by the light it holds.
       *
       * One colour per ProbeBakeStatus: cold ones for the probes that hold a value (traced, pushed out
       * of geometry, filled, blended with a coarser level), warm ones for those the shader drops
       * (against a surface, inside geometry, walled off), so a bake's holes and their reason read
       * straight off the frame. The viewport draws the key. Needs VisualizeProbe. Off by default: the point colour is
       * the probe's own irradiance, which is what makes the view useful for judging the light rather than the grid.
       */
      TKDeclareParam(bool, VisualizeProbeStatus);

      /**
       * Paints the scene with the probe lattice level each pixel reads instead of lighting it: blue
       * the base spacing, green, yellow and red each a third of the one before, grey where the
       * volume gives no GI. Shows where the bake made the lattice dense. Applies to the whole
       * viewport while any volume has it on, and is a shader variant of its own, so it costs
       * nothing while off.
       */
      TKDeclareParam(bool, VisualizeProbeDensity);

      /**
       * Places the probes by a voxel grid of the scene instead of the validity rays: a probe in a
       * voxel a triangle touches, or in empty space the sky does not reach, is dropped. On by default.
       */
      TKDeclareParam(bool, VoxelPlacement);

      /**
       * Edge of a placement voxel, in world units. It is also the margin a probe keeps from a
       * surface: up to a voxel diagonal.
       */
      TKDeclareParam(float, PlacementVoxelSize);

      /**
       * Draws the placement grid's surface voxels that face open space, grey. Voxelizes the drawn box
       * when no grid is held yet; RequestVoxelize rebuilds it after the scene changed.
       */
      TKDeclareParam(bool, VisualizeVoxels);

      /** Draws the skin of the empty space the sky does not reach - inside geometry - red. */
      TKDeclareParam(bool, VisualizeVoxelInterior);
    };

    typedef std::shared_ptr<EditorLightProbeVolumeComponent> EditorLightProbeVolumeComponentPtr;
  } // namespace Editor
} // namespace ToolKit
