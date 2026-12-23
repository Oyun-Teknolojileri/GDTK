/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "FullQuadPass.h"
#include "Renderer.h"

namespace ToolKit
{

  /** Screen space reflection pass UBO (`ssrPassDataInc.shader`). Mirrors the block in that include
      byte for byte. */
  struct SsrPassDataLayout
  {
    /** World -> view. The g buffer stores world space normals, the march happens in view space. */
    Mat4 view;
    /** Clip -> view, used to rebuild the view position from the stored linear depth. */
    Mat4 inverseProjection;
    /** View -> world, used to carry the surface pixel back to where it was last frame. */
    Mat4 inverseView;
    /** Previous frame's view projection, for the reprojection of the reflection history and of the hit color. */
    Mat4 prevViewProjection;
    /** Previous frame's view -> world, to rebuild the surface the history was written for. */
    Mat4 prevInverseView;
    /** (P00, P11, P20, P21) - turns a view position into a UV without a matrix multiply. */
    Vec4 projParams;
    /** .x = intensity, .y = max distance (the camera's far plane), .z = thickness, .w = roughness cutoff. */
    Vec4 params;
    /** .xy = 1 / size (texel size), .zw = size in pixels. */
    Vec4 screenParams;
    /** .x = debug view, .y = march step count (the requested count clamped to the loop bound),
     *  .z = debug view mode (see SSR_DEBUG_* in ssrFrag.shader), .w = frame index (sample seed). */
    Vec4 flags;
    /** .x = screen border fade. */
    Vec4 fades;
    /** .x = brdf bias (how far the sampled lobe is bent towards the mirror), .y = 1 when the history
     *  must be dropped. */
    Vec4 temporal;
    /** .x = sample cap, .y = history clip weight, .z = history response, .w = history hold. */
    Vec4 denoiser;
    /** .x = spatial filter taps, .y = resolution the reflection is traced at (1, 0.5 or 0.25), .z = lobe width. */
    Vec4 quality;
  };

  typedef GpuBufferBase<SsrPassDataLayout> SsrPassDataBuffer;

  struct SsrPassParams
  {
    /** G buffer the reflection rays are marched against: world normal + linear depth + roughness. */
    RenderTargetPtr GNormalDepthBuffer = nullptr;

    /** Scene color of the frame, single sample. SsrColorPass copies it for the next frame's rays, nothing writes it. */
    RenderTargetPtr ColorRt            = nullptr;

    CameraPtr Cam                      = nullptr;

    /** How much of the cubemap reflection a trusted hit replaces. */
    float Intensity                    = 0.5f;

    /** Depth window around a surface hit that still counts as the same surface. */
    float Thickness                    = 0.4f;

    /** March steps. Used exactly as given; the shader's SSR_STEP_COUNT variant only bounds the loop. */
    int StepCount                      = 32;

    /** Surfaces rougher than this keep the forward pass's reflection only. */
    float RoughnessCutoff              = 0.6f;

    /** Screen border the reflections fade out across, as a fraction of the frame's width plus height. */
    float EdgeFade                     = 0.05f;

    /** How far the sampled lobe is bent towards the mirror direction. 0 = pure GGX, 1 = mirror. */
    float BrdfBias                     = 0.7f;

    /** Cap on the samples the accumulation holds, before the roughness scaling. */
    float MaxSamples                   = 32.0f;

    /** Multiplier on the clip box the history is pulled into. 0 disables the accumulation. */
    float HistoryClipWeight            = 1.0f;

    /** Share of the accumulated reflection kept when the reprojection matches, per frame. */
    float HistoryResponse              = 0.9f;

    /** Share kept when the ray did not answer the pixel, per frame. */
    float HistoryHold                  = 0.85f;

    /** Multiplier on the alpha of the sampled lobe. 1 is the physical roughness. */
    float LobeWidth                    = 1.0f;

    /**
     * 2 traces and resolves at frame resolution, 1 at half and 0 at a quarter, with the forward shader doing
     * the upsample. The two reduced levels are what make the pass affordable on a mobile GPU, and they
     * cost the sharpness of a mirror in proportion.
     */
    int Quality                        = 2;

    /** Show a stage of this pass in place of the frame, see SsrPass::GetOutputFramebuffer. */
    bool DebugView                     = false;

    /** Which stage the debug view shows, see SSR_DEBUG_* in ssrFrag.shader. */
    int DebugViewMode                  = 0;
  };

  /**
   * Screen space reflections: one ray per pixel, sampled from the surface's reflection lobe, marched
   * against the pre process g buffer.
   *
   * It runs before the forward pass. A ray that finds a surface takes the radiance that surface had in the previous
   * frame (SsrColorPass keeps it), and the hit's trust - its confidence and the screen border fade - is the coverage.
   * The forward shader blends its cubemap reflection towards the result by that coverage, so both go through the same
   * Fresnel term, albedo tint and occlusion. Where the rays find nothing the cubemaps are all there is.
   *
   * The accumulation follows the same split as the reference. A mirror is traced along the exact mirror
   * direction and takes this frame's sample as it is - nothing to average, nothing to ghost. A glossy
   * surface goes through the spatial filter, the reprojected history and a variance clipped blend.
   */
  class TK_API SsrPass : public Pass
  {
   public:
    SsrPass();
    virtual ~SsrPass();

    void Render() override;
    void PreRender() override;
    void PostRender() override;

    /** Populates the passive render state every requirement set of this pass shares. */
    void GatherRequirements(PassRequirements& reqs) override;

    /**
     * The reflection of this frame, rgb the radiance and a the coverage, at the resolution of the quality setting.
     * Null when the pass did not run: its shader or its parameters were missing.
     */
    TexturePtr GetReflectionTexture() const;

    /**
     * The debug view, which replaces the frame. Null while there is none, the caller then shows the frame. The
     * reflections themselves have no target of their own, the forward pass shades with GetReflectionTexture.
     */
    FramebufferPtr GetOutputFramebuffer() const;

    /** Copies the color of this frame for the rays of the next one, and draws the debug view when it is on. */
    void KeepSceneColor();

   public:
    SsrPassParams m_params;

   private:
    /** Phase one: one ray per pixel, and the coverage of what the march found. */
    FullQuadPassPtr m_quadPass           = nullptr;
    ShaderPtr m_ssrShader                = nullptr;

    /** Build pass for the min depth hierarchy: one draw per level, all with the same shader. */
    FullQuadPassPtr m_pyramidPass        = nullptr;
    ShaderPtr m_pyramidShader            = nullptr;

    /** Phase two: the 1/8 resolution average of the trace, the anchor the temporal clip leans on. */
    FullQuadPassPtr m_avgPass            = nullptr;
    ShaderPtr m_avgShader                = nullptr;

    /** Phase three: spatial filter, reprojection and the variance clipped accumulation. */
    FullQuadPassPtr m_resolvePass        = nullptr;
    ShaderPtr m_resolveShader            = nullptr;

    /** Draws the debug view. */
    FullQuadPassPtr m_compositePass      = nullptr;
    ShaderPtr m_compositeShader          = nullptr;

    /** Color of the previous frame, what the rays pick their radiance from. */
    RenderTargetPtr m_copyTexture        = nullptr;

    /** Blue noise tile the trace draws its sample from. */
    TexturePtr m_blueNoise               = nullptr;

    /** This frame's reflection and its coverage, produced by the trace phase. */
    RenderTargetPtr m_traceTexture       = nullptr;

    /** Where each ray ended, for the reprojection of the reflected content. */
    RenderTargetPtr m_hitTexture[2]      = {nullptr, nullptr};

    /** Levels of the min depth hierarchy the march climbs, level 0 half the screen. */
    static constexpr int m_pyramidLevels = 6;
    RenderTargetPtr m_depthPyramid[m_pyramidLevels];

    /** Which of the two hit targets this frame writes; the other holds the frame before it. */
    int m_hitIndex                    = 0;

    /** 1/8 resolution average of the trace. */
    RenderTargetPtr m_avgRadiance     = nullptr;

    /** Accumulated reflection (rgb) and its coverage (a), one read and one written. */
    RenderTargetPtr m_history[2]      = {nullptr, nullptr};

    /** How many samples the accumulation holds, per pixel, carried next to the radiance. */
    RenderTargetPtr m_historyCount[2] = {nullptr, nullptr};

    /** The g buffer of the frame the history was written for, for the reprojection's disocclusion test. */
    RenderTargetPtr m_prevNormalDepth = nullptr;

    /** The debug view. Sized only while it is on. */
    RenderTargetPtr m_reflectionRt    = nullptr;
    FramebufferPtr m_reflectionFb     = nullptr;

    /** Index of the history texture the previous frame left its accumulation in. */
    int m_historyIndex                = 0;

    /** Set once a frame was accumulated, so the first frame after a reset starts clean. */
    bool m_hasHistory                 = false;

    /** The camera the history belongs to; a different camera can not reuse it. */
    ObjectId m_historyCameraId        = 0;

    /** Size the history targets were last built for. */
    IVec2 m_historySize               = IVec2(0);

    /** View projection of the last frame that accumulated, for the reprojection. */
    Mat4 m_prevViewProjection         = Mat4(1.0f);

    /** View to world of the same frame. */
    Mat4 m_prevInverseView            = Mat4(1.0f);

    /** Set once m_copyTexture holds the color of a frame of this size. */
    bool m_hasSceneColor              = false;

    /** Set when the pass produced this frame's reflection. */
    bool m_reflectionReady            = false;

    /** Seed of this frame's sample sequence. Wraps, so the offset stays exact in a float. */
    float m_frameIndex                = 0.0f;

    /** Set while m_reflectionFb holds a debug view. */
    bool m_outputWritten              = false;

    SsrPassDataBuffer m_passDataBuffer;
    bool m_passDataBufferInitialized    = false;

    /** Set once a fragment shader is known to not compile, so the pass stays out of the frame. */
    bool m_shaderUnavailable            = false;

    /** Highest SSR_STEP_COUNT variant the fragment shader is compiled with. */
    static constexpr int m_maxStepCount = 64;
  };

  typedef std::shared_ptr<SsrPass> SsrPassPtr;

  /**
   * The second half of the reflections, behind the forward pass and the bloom: hands the finished color of the frame
   * to SsrPass::KeepSceneColor. A pass of its own because the two halves sit on both sides of the forward pass.
   */
  class TK_API SsrColorPass : public Pass
  {
   public:
    explicit SsrColorPass(SsrPassPtr ssrPass);

    void Render() override;

   private:
    SsrPassPtr m_ssrPass = nullptr;
  };

  typedef std::shared_ptr<SsrColorPass> SsrColorPassPtr;

} // namespace ToolKit
