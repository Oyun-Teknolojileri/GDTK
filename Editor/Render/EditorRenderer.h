/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "EditorLight.h"
#include "EditorTypes.h"
#include "Gizmo.h"
#include "GizmoPass.h"
#include "LightProbeVisualPass.h"
#include "XRayBoxPass.h"

#include <BillboardPass.h>
#include <BloomPass.h>
#include <ForwardSceneRenderPath.h>
#include <GammaTonemapFxaaPass.h>
#include <OutlinePass.h>
#include <Types.h>

namespace ToolKit
{
  class Sphere;

  namespace LightProbeBake
  {
    class ProbeVoxelGrid;
  }

  namespace Editor
  {

    struct TK_EDITOR_API EditorRenderParams
    {
      class App* App                 = nullptr;
      class EditorViewport* Viewport = nullptr;
      EditorLitMode LitMode          = EditorLitMode::EditorLit;
    };

    class TK_EDITOR_API EditorRenderer : public RenderPath
    {
     public:
      EditorRenderer();
      explicit EditorRenderer(const EditorRenderParams& params);
      virtual ~EditorRenderer();

      void Render(Renderer* renderer) override;
      void PreRender(Renderer* renderer) override;
      void PostRender(Renderer* renderer) override;

      /**
       * Builds the single sample target the viewport's frames are resolved into, sized to the viewport's
       * render target, and assigns it to that target as its resolved texture.
       *
       * The viewport calls this from the resize, while it is recording the frame's image - earlier than the
       * resolve that fills it, which is the point: the handle recorded there is what ImGui samples when the
       * frame is submitted, so the target it names has to exist and has to be the one this frame's resolve
       * writes. Idempotent, a matching target is left alone.
       * @param viewportColor The viewport's render target, a multisampled one to resolve.
       * @return The resolved target, or null when there is nothing to resolve.
       */
      RenderTargetPtr PrepareViewportResolveTarget(RenderTargetPtr viewportColor);

      /**
       * What the last frame's light probe density view showed, for the viewport's legend: whether a
       * volume had VisualizeProbeDensity on, the base spacing of the first such volume (zero before a bake)
       * and the deepest level its pool holds.
       */
      bool ShowsProbeDensity() const { return m_showProbeDensity; }

      float ProbeDensityBaseSpacing() const { return m_probeDensitySpacing; }

      uint ProbeDensityLevels() const { return m_probeDensityLevels; }

      /** One line of the light probe status legend: the colour as it appears on screen, and its meaning. */
      struct ProbeStatusRow
      {
        Vec3 color;
        const char* name = "";
      };

      /**
       * The legend of the last frame's probe status view: every state the bake records, and the ones only
       * an old or missing bake has when a marker showed them. Empty while no volume shows its status.
       */
      const std::vector<ProbeStatusRow>& GetProbeStatusRows() const { return m_probeStatusRows; }

     private:
      void SetLitMode(Renderer* renderer, EditorLitMode mode);
      void InitRenderer();
      void OutlineSelecteds(Renderer* renderer);

      /**
       * Fills the light probe visual pass with the sample points of every light probe that asked to
       * be drawn.
       *
       * Each volume owns the decision through its `VisualizeProbe` parameter, so the points belong
       * to the level rather than to the current selection: several volumes can be shown at once,
       * and deselecting one no longer hides it. A volume that has not been baked yet still shows
       * its grid, in neutral grey, so the point layout can be inspected before the bake that
       * colours it.
       */
      void GatherLightProbeSamples(const ScenePtr& scene);

      /**
       * Fills the voxel visual pass with the placement grid of the first light probe volume that has
       * VisualizeVoxels or VisualizeVoxelInterior on: the surface voxels that face open space, and the
       * skin of the space sealed off inside geometry. The nearest chunks in view first, up to a cap; the
       * table is uploaded again only when the camera or the grid changed.
       */
      void GatherProbeVoxels(const ScenePtr& scene);

     public:
      /** Pass parameters. */
      EditorRenderParams m_params;

     private:
      /** Three point lighting system which is used to illuminate the scene in EditorLit mode. */
      ThreePointLightSystemPtr m_lightSystem = nullptr;

      /** Override material for EditorLitMode::Unlit. */
      MaterialPtr m_unlitOverride            = nullptr;
      MaterialPtr m_blackMaterial            = nullptr;

      BillboardPassPtr m_billboardPass       = nullptr;
      SceneRenderPathPtr m_sceneRenderPath   = nullptr;
      ForwardRenderPassPtr m_uiPass          = nullptr;
      ForwardRenderPassPtr m_editorPass      = nullptr;
      GizmoPassPtr m_gizmoPass               = nullptr;
      SSAOPassPtr m_ssaoPass                 = nullptr;
      OutlinePassPtr m_outlinePass           = nullptr;
      FullQuadPassPtr m_skipFramePass        = nullptr;
      LightProbeVisualPassPtr m_probeVisual  = nullptr;
      LightProbeVisualPassPtr m_voxelVisual  = nullptr;

      /** Walls of the boxes the box edit tool works on, while its x-ray is on. */
      XRayBoxPassPtr m_xrayBoxPass           = nullptr;

      /**
       * One block of the placement grid with a surface or the edge of an interior in it. Its drawable
       * voxels, as voxel visual table entries, are made when it is first drawn: a large scene has far
       * more of them than the view ever shows.
       */
      struct VoxelChunk
      {
        UVec3 block = UVec3(0);
        bool built  = false;
        BoundingBox box;
        std::vector<Vec4> surface;
        std::vector<Vec4> interior;
      };

      /** The grid the chunks were built from; rebuilt when the volume holds another one. */
      std::shared_ptr<const LightProbeBake::ProbeVoxelGrid> m_voxelGrid;
      std::vector<VoxelChunk> m_voxelChunks;

      /** Makes a chunk's drawable voxels, once. */
      static void BuildVoxelChunk(const LightProbeBake::ProbeVoxelGrid& grid, VoxelChunk& chunk);

      /** What the voxel table holds, to skip the upload while nothing changed. */
      Vec3 m_voxelEye         = Vec3(0.0f);
      Vec3 m_voxelDir         = Vec3(0.0f);
      int m_voxelLayers       = 0;

      /** A light probe volume in the scene has VisualizeProbeDensity on; found while gathering samples. */
      bool m_showProbeDensity = false;

      /** See GetProbeStatusRows. */
      std::vector<ProbeStatusRow> m_probeStatusRows;

      /** Base spacing and deepest level of the first volume that showed its density. */
      float m_probeDensitySpacing = 0.0f;
      uint m_probeDensityLevels   = 0;
      CameraPtr m_camera          = nullptr;

      /** Selected entity list. */
      EntityPtrArray m_selecteds;

      RenderData m_renderData;
      RenderData m_uiRenderData;

      /** Internal render job array for rendering selected entities. */
      RenderJobArray m_unCulledRenderJobs;

      /**
       * The overlay target the gizmos and the editor billboards draw into, with a depth buffer of its own.
       *
       * They clear depth so they sit in front of the scene, and the scene's depth is what the occlusion grid
       * is reduced from at the top of the next frame. Clearing it left the grid describing a cleared buffer - which
       * silently turns culling off at best, and at worst has the depth mask sphere's near depths culling scene
       * objects away. Drawing them apart and compositing the color keeps the scene depth untouched.
       */
      FramebufferPtr m_overlayFramebuffer = nullptr;
      RenderTargetPtr m_overlayRt         = nullptr;
      MaterialPtr m_overlayMaterial       = nullptr;

      /** Sizes and clears the overlay target the gizmos and billboards draw into.
       *  @param renderer is the renderer to size the target with.
       *  @param viewport supplies the size.
       */
      void PrepareOverlay(Renderer* renderer, Viewport* viewport);

      /** Blends the overlay target over the viewport frame buffer, color only, no depth.
       *  @param renderer is the renderer to draw with.
       *  @param viewport is the viewport whose frame buffer receives the overlay.
       */
      void CompositeOverlay(Renderer* renderer, Viewport* viewport);

      /** Resolved viewport frame buffer is stored here. */
      FramebufferPtr m_resolvedFramebuffer = nullptr;

      /**
       * Chrome spheres that preview what a reflection probe captured, keyed by the probe's id.
       *
       * They live here and not in the scene: a preview is editor only, so it must never be saved
       * or drawn by a game, and owning them on the renderer is what releases them with it instead
       * of at process exit (see AGENTS.md, object lifetime).
       */
      std::unordered_map<ObjectId, std::shared_ptr<Sphere>> m_reflectionPreviews;

      /** Reflection only material the preview spheres draw with; see reflectionPreviewFrag.shader. */
      MaterialPtr m_reflectionPreviewMaterial = nullptr;
    };

  } // namespace Editor
} // namespace ToolKit
