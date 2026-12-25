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

  /** BloomPass UBO. Shared by `bloomGlow.shader` (bright pass) and `bloomComposite.shader`
      (the weighted sum of the glow pyramid). Mirrors bloomPassDataInc.shader byte for byte. */
  struct BloomPassDataLayout
  {
    /** .x = threshold, .y = HDR luminance ceiling. */
    Vec4 params;
    /** .x = intensity of the glow added to the frame, .y = 1 / sum of the level weights, .zw unused. */
    Vec4 composite;
    /** Radius shaped weight of glow level 0, 1, 2 and 3 of the glow pyramid. */
    Vec4 weightsA;
    /** Radius shaped weight of glow level 4 and 5. */
    Vec4 weightsB;
  };

  typedef GpuBufferBase<BloomPassDataLayout> BloomPassDataBuffer;

  struct BloomPassParams
  {
    /** The frame the glow is read from and added to. */
    FramebufferPtr FrameBuffer = nullptr;

    /** Number of glow levels the composite sums, 1 to 6. Each level is a factor of two wider
        than the one below, so this is the reach of the halo. */
    int iterationCount         = 5;

    /** How the energy is distributed over those levels. 1 gives every level the same weight, which is
        the widest halo the count allows; lower values pull the energy toward the tight levels with a
        Gaussian falloff, so the halo shrinks without the reach changing and no level pops on or off at
        a boundary. Weights are normalized, so the radius moves the shape and not the brightness. */
    float radius               = 1.0f;

    float minThreshold         = 1.0f;
    float intensity            = 1.0f;

    /** HDR luminance ceiling applied before the bright pass averages its samples. Without it a
        single very bright pixel (a specular glint, an emissive surface) owns the whole halo
        around it and the frame looks blown out. */
    float luminanceCap         = 10.0f;

    /**
     * False when the host adds the glow itself, in the composite that reads the frame, see GetGlowSum.
     *
     * Adding it here blends over the frame, for which a tile based gpu loads and stores all of it once more. It is
     * needed when anything between this pass and the composite reads the frame.
     */
    bool addToFrame            = true;
  };

  /**
   * Bloom as a pyramid rather than a chain of passes.
   *
   * A bright pass reduces the frame to a quarter of its size in each axis and writes level zero. Every
   * level above it is drawn from the level below by a 13 tap downsample, a tent shaped low pass that
   * covers six texels of the source. The composite sums a few of those levels into a half resolution
   * glow target, where level zero is the tight halo against the source and the wide levels carry the
   * spread, and one last pass adds that target over the frame with a single bilinear tap per pixel. The
   * iteration count is the reach of the sum, the radius shapes how much of the energy each level
   * carries, and the composite reads every level with a 2x2 box of bilinear taps.
   *
   * The levels are not a mip chain on purpose. A mip chain is built with a 2x2 box, which is not a low
   * pass: a highlight's share of a wide texel depends on where in the 2^i block it sits, so a light that
   * moves by a pixel shifts the energy of every wide level between neighbours, and the halo swims and
   * shows the blocks of the level grid. The tent downsample overlaps its neighbours, so the energy moves
   * smoothly from one texel to the next.
   *
   * The sum runs at half resolution because the glow is a low frequency signal - level zero only
   * carries one texel per 4x4 block of the frame - so sampling it per frame pixel was four times the
   * fetch work for detail the halo does not have. There is no upsample chain: the composite reads each
   * level once.
   */
  class TK_API BloomPass : public Pass
  {
   public:
    BloomPass();

    void Render() override;
    void PreRender() override;
    void PostRender() override;

    /** Levels the composite can weight. Level zero is a quarter of the frame and every level above it
        half of the one below. */
    static constexpr int LevelCount = 6;

    /** Level i of the glow pyramid: the halo at 2^i the glow resolution. */
    RenderTargetPtr GetGlowTexture(int level = 0) const { return m_levelRt[level]; }

    /** The weighted sum of the levels at half the size of the frame, with the intensity applied. */
    RenderTargetPtr GetGlowSum() const { return m_gatherRt; }

   public:
    BloomPassParams m_params;

   private:
    /** Bright pass: the frame's 4x4 blocks averaged, thresholded and capped, into level zero. */
    FullQuadPassPtr m_glowPass       = nullptr;
    ShaderPtr m_glowShader           = nullptr;

    /** The weighted sum of the glow pyramid, into the half resolution glow target. */
    FullQuadPassPtr m_compositePass  = nullptr;
    ShaderPtr m_compositeShader      = nullptr;

    /** Adds the glow target over the frame, one bilinear tap per pixel. */
    FullQuadPassPtr m_addPass        = nullptr;
    ShaderPtr m_addShader            = nullptr;

    /** Draws level i of the pyramid from level i - 1 with the 13 tap tent downsample. */
    FullQuadPassPtr m_downPass       = nullptr;
    ShaderPtr m_downShader           = nullptr;

    /** The levels of the pyramid and the framebuffer each one is drawn into. Separate targets rather
        than the mips of one texture: see the class comment. */
    RenderTargetPtr m_levelRt[LevelCount];
    FramebufferPtr m_levelFb[LevelCount];

    /** Half resolution sum of the pyramid, and the framebuffer it is drawn into. */
    RenderTargetPtr m_gatherRt       = nullptr;
    FramebufferPtr m_gatherFb        = nullptr;

    /** Size of level zero, so a resize rebuilds the pyramid. */
    UVec2 m_cachedGlowRes            = UVec2(0, 0);

    /** Size of the half resolution sum, so a resize rebuilds it as well. */
    UVec2 m_cachedGatherRes          = UVec2(0, 0);

    /** Pass-specific UBO (slot 7): bright pass and composite parameters. */
    BloomPassDataBuffer m_passDataBuffer;
    bool m_passDataBufferInitialized = false;
  };

  typedef std::shared_ptr<BloomPass> BloomPassPtr;

} // namespace ToolKit
