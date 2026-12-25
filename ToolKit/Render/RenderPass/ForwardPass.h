/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "Pass.h"
#include "Texture.h"

#include <functional>
#include <vector>

namespace ToolKit
{

  struct ForwardRenderPassParams
  {
    RenderData* renderData            = nullptr;
    CameraPtr Cam                     = nullptr;
    FramebufferPtr FrameBuffer        = nullptr;
    RenderTargetPtr SsaoTexture       = nullptr;

    /** How much of the occlusion map the lighting takes, see PostProcessingSettings::SSAOStrength. */
    float SsaoStrength                = 1.0f;

    /**
     * Screen space reflection of this frame, rgb the radiance and a how much of the pixel it answers. The opaque
     * surfaces blend their cubemap reflection towards it. Null while the reflections are off.
     */
    TexturePtr SsrTexture             = nullptr;

    /**
     * Forward pre process only: render the normal and depth target at half the frame's size. The
     * passes that read it - ambient occlusion and depth of field - work at half resolution anyway, so
     * this is four times fewer fragments for the same picture. Screen space reflections read it at
     * full resolution and must keep it.
     */
    bool HalfResolution               = false;
    GraphicBitFields clearBuffer      = GraphicBitFields::AllBits;
    bool hasForwardPrePass            = false;
    uint activeDirectionalLightCount  = 0;

    /**
     * The scene has point or spot lights, so a job that has none now may get one later. The programs for the
     * jobs with and for the jobs without such a light are then built together (ForwardRenderPass::ProgramFor).
     */
    bool sceneHasLocalLights          = false;

    /** The same for the reflection volumes a job may enter later. The sky is not one of them. */
    bool sceneHasLocalVolumes         = false;
    FramebufferPtr resolveFrameBuffer = nullptr;

    /**
     * Throws the depth and the stencil of the frame buffer away when the pass ends, which saves a tile based
     * gpu from writing them to memory. Only for a frame buffer whose depth nobody reads after this pass.
     */
    bool invalidateDepthBuffer        = false;

    /**
     * Use the camera's lens as it is. By default an orthographic lens is fitted to the target, one unit a
     * pixel; the UI pass draws a window sized layout into a target RenderResolutionScale makes smaller, so
     * it keeps the lens the UI manager set.
     */
    bool keepCameraLens               = false;

    /** Invoked at the end of PreRender, after shadow/ssao/sky passes have run. Pass-specific UBOs
        (slot 7) may have been re-bound by those earlier passes (e.g. ShadowPass uses gauss blur);
        any draw inside this forward pass that owns its own pass-specific UBO (slot 7) must Map() it here so the
        slot is restored before the actual draw. Currently the editor grid uses this to refresh
        its GridPassData buffer right before the forward render pass renders the grid entity. */
    std::function<void()> onPreRender;
  };

  /** Renders given entities with given lights using forward rendering. */
  class TK_API ForwardRenderPass : public Pass
  {
   public:
    ForwardRenderPass();

    void Render() override;
    void PreRender() override;
    void PostRender() override;

   protected:
    void RenderOpaque(RenderData* renderData);
    void RenderTranslucent(RenderData* renderData);

    /**
     * Drops the programs ProgramFor() handed out, so the next ones are built from the defines the
     * configuration material carries at this moment. Called once per job range after its fragment
     * defines are set: the per object and the instanced programs of a range draw the same jobs, so
     * they must come from the same defines or the batched draws of a range run with another range's.
     */
    void BuildPrograms();

    /**
     * The forward program a job draws with: per object or instanced, with or without skinning
     * (Skinned in defaultVertex.shader), and compiled for the job's baked indirect light
     * (IndirectLight in defaultFragment.shader), lights (LocalLights and SingleDirectionalLight in
     * lighting.shader) and reflection volumes (LocalVolumes in ibl.shader). Built on first use per range, so a
     * scene without skinned meshes, lightmaps, probe volumes, local lights or volumes never compiles those variants.
     * @param job The job, or the first job of an instanced run (a run shares its lights and indirect source).
     * @param instanced True for the instance table variant of the vertex shader.
     * @return The program, or null when it failed to build.
     */
    GpuProgramPtr ProgramFor(const RenderJob& job, bool instanced);

    /**
     * Draws a run of opaque jobs as instanced batches.
     *
     * Jobs are already sorted by material, so consecutive jobs with the same mesh, material,
     * light set and environment volumes become one draw with their transforms in the instance
     * table. Everything else falls back to the per object path.
     */
    void RenderOpaqueBatches(RenderData* renderData, RenderJobItr begin, RenderJobItr end);

    void RenderOpaqueHelper(RenderData* renderData, RenderJobItr begin, RenderJobItr end);

    void ConfigureProgram();

   public:
    ForwardRenderPassParams m_params;

   private:
    /** Whether the range being drawn binds the occlusion map; selects SSAO in defaultFragment.shader. */
    bool m_occlusionInRange  = false;

    /** Whether the range being drawn binds the screen space reflection; selects SSR in defaultFragment.shader. */
    bool m_reflectionInRange = false;
    int m_shadowPCF          = 0;

    /** Cascade blend state the fragment shader was built for. -1 so the first frame always sets it. */
    int m_cascadeBlend       = -1;

    /** Number of shadow cascades the fragment shader was built for. -1 so the first frame always sets it. */
    int m_cascadeCount       = -1;

    /** Shadow master switch the fragment shader was built for. -1 so the first frame always sets it. */
    int m_castShadow         = -1;

    /** Probe GI debug view the fragment shader was built for. -1 so the first frame always sets it. */
    int m_probeGIDensity     = -1;

    MaterialPtr m_programConfigMat;

    /** Pass-owned passive RenderState for the opaque + alpha-masked path. */
    RenderState m_opaquePassState;

    /** Pass-owned passive RenderState for the translucent path. */
    RenderState m_translucentPassState;

    /** Values of the IndirectLight define in defaultFragment.shader that ProgramFor() selects. */
    static constexpr int IndirectVariantCount    = 3;

    /** Vertex variants ProgramFor() selects: per object, instanced (PER_DRAW_INSTANCES), skinned. */
    static constexpr int VertexVariantCount      = 3;

    /** Values of the LocalLights define in lighting.shader: without and with point and spot lights. */
    static constexpr int LocalLightVariantCount  = 2;

    /** Values of the LocalVolumes define in ibl.shader: without and with local reflection volumes. */
    static constexpr int LocalVolumeVariantCount = 2;

    /** Programs that differ only in what reaches the job, by [LocalLights][LocalVolumes]. */
    typedef GpuProgramPtr LocalVariants[LocalLightVariantCount][LocalVolumeVariantCount];

    /**
     * Programs of the current job range, by [vertex variant][IndirectLight] and what is local to the job. A skinned
     * mesh is never instanced (CanShareDraw), so there is no instanced skinned variant. Filled lazily by
     * ProgramFor(), dropped by BuildPrograms().
     */
    LocalVariants m_programs[VertexVariantCount][IndirectVariantCount];

    /** Model matrices of the run being drawn. A member to keep its memory from draw to draw. */
    std::vector<InstanceRows> m_runInstances;
  };

  typedef std::shared_ptr<ForwardRenderPass> ForwardRenderPassPtr;

} // namespace ToolKit