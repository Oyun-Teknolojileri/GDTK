/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "Camera.h"
#include "GenericBuffers.h"
#include "GpuProgram.h"
#include "IGraphicsBackend.h"
#include "Material.h"
#include "Primative.h"
#include "RHI.h"
#include "RenderState.h"
#include "Sky.h"
#include "Types.h"
#include "Viewport.h"

#include <array>
#include <unordered_map>

namespace ToolKit
{

  class ForwardSceneRenderPath;

  // DrawCommand
  //////////////////////////////////////////

  struct DrawCommand
  {
    // --- Global data (2 Vec4) ---

    /** x: iblInUse, y: ambientOcclusionInUse, z: skyIntensity, w: unused */
    Vec4 global0;

    /** x: activePointLightCount, y: activeSpotLightCount, z: activeDirectionalLightCount, w: unused */
    Vec4 global1;

    // --- Volume 0 / Primary (11 Vec4) ---

    /** x: intensity, y: fadeDistance, z: interior, w: pccEnabled */
    Vec4 vol0Params;
    Vec4 vol0Min; /**< xyz: volume min (local space) */
    Vec4 vol0Max; /**< xyz: volume max (local space) */
    Vec4 vol0InvTransform0, vol0InvTransform1, vol0InvTransform2, vol0InvTransform3;
    Vec4 vol0WorldTransform0, vol0WorldTransform1, vol0WorldTransform2, vol0WorldTransform3;

    // --- Volume 1 / Secondary (11 Vec4) ---

    /** x: intensity, y: fadeDistance, z: interior, w: pccEnabled */
    Vec4 vol1Params;
    Vec4 vol1Min; /**< xyz: volume min (local space) */
    Vec4 vol1Max; /**< xyz: volume max (local space) */
    Vec4 vol1InvTransform0, vol1InvTransform1, vol1InvTransform2, vol1InvTransform3;
    Vec4 vol1WorldTransform0, vol1WorldTransform1, vol1WorldTransform2, vol1WorldTransform3;

    // --- Probe volume (8 Vec4) ---

    /** x: enabled, y: intensity, z: unused, w: L1 strength */
    Vec4 probeParams;
    Vec4 probeMin; /**< xyz: volume min (local space), w: zone entered + 1 */
    Vec4 probeMax; /**< xyz: volume max (local space), w: zone blend */
    Vec4 probeRes; /**< xyz: probes along each axis, w: zone left + 1, 0 reads every probe */
    Vec4 probeInvTransform0, probeInvTransform1, probeInvTransform2, probeInvTransform3;

    // --- Global setters ---

    void SetIblInUse(bool inUse) { global0.x = inUse ? 1.0f : 0.0f; }

    void SetAmbientOcclusionInUse(bool inUse) { global0.y = inUse ? 1.0f : 0.0f; }

    /** How much of the occlusion map the lighting takes, see PostProcessingSettings::SSAOStrength. */
    void SetAmbientOcclusionStrength(float strength) { global0.w = strength; }

    /** Sky intensity (0 = no sky). */
    void SetSkyIntensity(float intensity) { global0.z = intensity; }

    void SetActivePointLightCount(int count) { global1.x = (float) count; }

    void SetActiveSpotLightCount(int count) { global1.y = (float) count; }

    void SetActiveDirectionalLightCount(int count) { global1.z = (float) count; }

    int GetActiveDirectionalLightCount() const { return (int) global1.z; }

    // --- Per-volume setters ---

    void SetVolumeIntensity(int vol, float intensity) { Params(vol).x = intensity; }

    void SetVolumeFadeDistance(int vol, float fade) { Params(vol).y = fade; }

    void SetVolumeInterior(int vol, bool interior) { Params(vol).z = interior ? 1.0f : 0.0f; }

    void SetVolumePccEnabled(int vol, bool enabled) { Params(vol).w = enabled ? 1.0f : 0.0f; }

    void SetVolumeMin(int vol, const Vec3& minVal) { Min(vol) = Vec4(minVal, 0.0f); }

    void SetVolumeMax(int vol, const Vec3& maxVal) { Max(vol) = Vec4(maxVal, 0.0f); }

    void SetVolumeInverseTransform(int vol, const Mat4& m)
    {
      InvT(vol, 0) = Vec4(m[0]);
      InvT(vol, 1) = Vec4(m[1]);
      InvT(vol, 2) = Vec4(m[2]);
      InvT(vol, 3) = Vec4(m[3]);
    }

    void SetVolumeWorldTransform(int vol, const Mat4& m)
    {
      WldT(vol, 0) = Vec4(m[0]);
      WldT(vol, 1) = Vec4(m[1]);
      WldT(vol, 2) = Vec4(m[2]);
      WldT(vol, 3) = Vec4(m[3]);
    }

    // --- Probe volume setters ---

    void SetProbeVolumeEnabled(bool enabled) { probeParams.x = enabled ? 1.0f : 0.0f; }

    void SetProbeVolumeIntensity(float intensity) { probeParams.y = intensity; }

    /** How much of the probe pool's L1 term the lookup applies; 0 reads the DC term alone. */
    void SetProbeVolumeDirectional(float strength) { probeParams.w = strength; }

    void SetProbeVolumeMin(const Vec3& minVal) { probeMin = Vec4(minVal, probeMin.w); }

    void SetProbeVolumeMax(const Vec3& maxVal) { probeMax = Vec4(maxVal, probeMax.w); }

    /** Probe count per axis. */
    void SetProbeVolumeResolution(const Vec3& resolution) { probeRes = Vec4(resolution, probeRes.w); }

    /**
     * Zones the lookup may read, in the w channels of probeRes (from), probeMin (to) and probeMax
     * (blend). The ids travel as id + 1, the form of the pool's alpha; zero in probeRes.w reads
     * every probe.
     */
    void SetProbeZoneFilter(const ProbeZoneFilter& zone)
    {
      probeRes.w = zone.enabled ? (float) (zone.from + 1) : 0.0f;
      probeMin.w = zone.enabled ? (float) (zone.to + 1) : 0.0f;
      probeMax.w = zone.blend;
    }

    void SetProbeVolumeInverseTransform(const Mat4& m)
    {
      probeInvTransform0 = Vec4(m[0]);
      probeInvTransform1 = Vec4(m[1]);
      probeInvTransform2 = Vec4(m[2]);
      probeInvTransform3 = Vec4(m[3]);
    }

   private:
    Vec4& Params(int vol) { return vol == 0 ? vol0Params : vol1Params; }

    Vec4& Min(int vol) { return vol == 0 ? vol0Min : vol1Min; }

    Vec4& Max(int vol) { return vol == 0 ? vol0Max : vol1Max; }

    Vec4& InvT(int vol, int row)
    {
      Vec4* base = vol == 0 ? &vol0InvTransform0 : &vol1InvTransform0;
      return base[row];
    }

    Vec4& WldT(int vol, int row)
    {
      Vec4* base = vol == 0 ? &vol0WorldTransform0 : &vol1WorldTransform0;
      return base[row];
    }
  };

  // GraphicConstantsGpuBuffer
  //////////////////////////////////////////

  struct GraphicConstatsDataLayout
  {
    float shadowDistance;
    float shadowAtlasSize;
    int iblMaxReflectionLod;
    int cascadeCount;
    Vec4 cascadeDistances;

    /** x: variance scale of the geometric specular AA term, y: ceiling on the roughness it may add. */
    Vec4 specularAntiAliasing;

    float shadowFadeStart;      //!< Distance from the camera the shadows begin to fade out at.
    float shadowFadeScale;      //!< 1 / length of the fade, which ends at shadowDistance.
    float shadowAtlasTexelSize; //!< 1 / shadowAtlasSize.
    float pad0;                 //!< Padding for alignment.
  };

  typedef GpuBufferBase<GraphicConstatsDataLayout> GraphicConstantsGpuBuffer;

  // PerDrawGpuBuffer (slot 6)
  //////////////////////////////////////////

  /**
   * std140-packed CPU mirror for the PerDrawData UBO. Holds every per-draw uniform that today
   * is fed scatter-style via glUniform*; once a shader is migrated, it reads these fields out
   * of `layout(std140) uniform PerDrawData { ... }` instead. Layout intentionally pads to 16-byte
   * lines so the GPU view matches the C++ memcpy byte-for-byte.
   *
   * Shader-side mirror lives in `Resources/Engine/Shaders/perDrawDataInc.shader`. Any field added
   * here must be added to that file in the same order or the layouts drift.
   */
  /**
   * Head of PerDrawUboLayout: the fields every program reads, depth only programs included. A program
   * whose shaders declare PER_DRAW_GEOMETRY_ONLY ends its PerDrawData block after these, and only
   * this many bytes are uploaded for its draws (GpuProgram::m_perDrawDataSize).
   */
  struct PerDrawGeometryLayout
  {
    Mat4 model;
    Mat4 inverseTransposeModel;

    Vec4 keyFrameData;
    Vec4 blendFrameData;
    Vec4 skinParams;
    /** .x = animationBlendFactor. Padded to vec4 for std140 alignment. */
    Vec4 animBlendFactorAndPad;

    /** 4 vec4 - MaterialCacheItem::Data is documented std140 layout. Depth passes read the alpha
        and the alpha mask threshold from it. */
    MaterialCacheItem::Data materialData;
  };

  struct PerDrawUboLayout
  {
    PerDrawGeometryLayout geometry;

    // Everything below is read by the shading programs only.
    Mat4 modelWithoutTranslate;
    Mat4 iblRotation;
    Mat4 iblSecondaryRotation;

    /** .xy = viewportSize, .zw = pad. Bundled into a vec4 so the next struct lands on a
        16-byte boundary without an implicit gap. */
    Vec4 viewportSizeAndPad;

    /** 32 vec4 - already std140-clean. */
    DrawCommand drawCommand;

    /** 24 ints packed as 6 ivec4 - std140 would otherwise waste 12 bytes per int. */
    IVec4 activePointLightIndices[6];
    IVec4 activeSpotLightIndices[6];
    /** .x = activePointLightCount, .y = activeSpotLightCount. */
    IVec4 lightCounts;

    /** xy scale, zw offset from the mesh's lightmap square into the atlas. See LightmapComponent. */
    Vec4 lightmapScaleOffset;

    /** x: 1 when the draw is lightmapped, y: intensity, zw: unused. */
    Vec4 lightmapParams;
  };

  /**
   * Model matrix of an instance as its upper three rows. The fourth row of an affine matrix is always 0 0 0 1.
   *
   * A program whose vertex stage declares PER_DRAW_INSTANCES finds the rows of its draw's instances right behind the
   * fields it declares of the per draw block, be it PerDrawGeometryLayout or all of PerDrawUboLayout. A draw uploads
   * the instances it has and no more.
   */
  struct InstanceRows
  {
    InstanceRows() {}

    explicit InstanceRows(const Mat4& model)
    {
      for (int row = 0; row < RowCount; row++)
      {
        rows[row] = Vec4(model[0][row], model[1][row], model[2][row], model[3][row]);
      }
    }

    static constexpr int RowCount = 3;
    Vec4 rows[RowCount];
  };

  /** Bytes the most instances a draw can carry add to its per draw block. */
  constexpr size_t MaxInstanceDataSize = RHIConstants::MaxInstancesPerDraw * sizeof(InstanceRows);

  // std140 places every member of the GLSL block on a 16 byte line; the C++ mirror must not differ.
  static_assert(sizeof(PerDrawGeometryLayout) % 16 == 0, "PerDrawGeometryLayout must end on a vec4 boundary");
  static_assert(sizeof(PerDrawUboLayout) % 16 == 0, "PerDrawUboLayout must end on a vec4 boundary");
  static_assert(sizeof(InstanceRows) == InstanceRows::RowCount * 16, "InstanceRows must be three vec4");
  // The shadow maps make most of the instanced draws. Theirs fit into the buffer any other draw gets.
  static_assert(sizeof(PerDrawGeometryLayout) + MaxInstanceDataSize <= sizeof(PerDrawUboLayout),
                "The geometry head and its instances must fit into the room of PerDrawUboLayout");

  typedef GpuBufferBase<PerDrawUboLayout> PerDrawUboBuffer;

  // Pass-specific UBOs (slot 7)
  //////////////////////////////////////////
  //
  // Pass-specific UBOs all share GL slot 7. Each pass
  // owns its own buffer instance; no two passes are active simultaneously so the slot can be
  // re-bound by whichever pass is rendering. Each layout is intentionally tiny - only the
  // values one pass writes per frame.

  /** Gaussian blur shader UBO. Used by `Renderer::ApplyGaussianBlur*` family with the shared
      `gausBlurVert/Frag.shader` pair. Compact: just the per-tap scale + optional layer + UV
      clamp window. The shader uses `#if` guards on TextureArray / BlurClampEnabled defines to
      ignore unused fields, so the same UBO works across all blur variants. */
  struct GaussBlurPassDataLayout
  {
    /** .xyz = BlurScale, .w = BlurLayer (used only when TextureArray==1). */
    Vec4 blurScaleAndLayer;
    /** .xy = BlurClampMin, .zw = BlurClampMax (used only when BlurClampEnabled==1). */
    Vec4 blurClampMinMax;
  };

  typedef GpuBufferBase<GaussBlurPassDataLayout> GaussBlurPassDataBuffer;

  /**
   * Shadow atlas blur UBO, used by `Renderer::ApplyGaussianBlurToArrayLayerSlots` with the
   * `shadowAtlasBlurVert/Frag.shader` pair. Mirrors `shadowAtlasBlurPassDataInc.shader` (std140):
   * keep MaxTaps and MaxSlots in sync with the array sizes declared there.
   *
   * Every slot of one atlas layer is blurred by one draw: the vertex shader places quad i on
   * slotRects[i] and hands the slot's clamp window to the fragment shader, so no slot reads a
   * neighbour's texels and no scissor is needed.
   */
  struct ShadowAtlasBlurPassDataLayout
  {
    /** Taps of the widest kernel: a 7 wide kernel run 5 times is a binomial of order 30, 31 taps. */
    static constexpr int MaxTaps  = 32;

    /** Slots blurred by one draw. A layer that holds more is blurred in several draws. */
    static constexpr int MaxSlots = 128;

    /** .xy = uv step of one texel along the blur axis, .w = source layer (array pass only). */
    Vec4 stepAndLayer;
    /** .x = tap count (the shader loops over its TapCount define), .y = slot count of this draw,
        .z = half a texel in uv. */
    Vec4 counts;
    /** .x = offset in texels, .y = weight. */
    Vec4 taps[MaxTaps];
    /** .xy = uv min, .zw = uv max of each slot, without the half texel inset. */
    Vec4 slotRects[MaxSlots];
  };

  typedef GpuBufferBase<ShadowAtlasBlurPassDataLayout> ShadowAtlasBlurPassDataBuffer;

  struct CubemapEquirectPassDataLayout
  {
    Vec4 exposureAndPad;
    IVec4 lodLevelAndPad;
  };

  typedef GpuBufferBase<CubemapEquirectPassDataLayout> CubemapEquirectPassDataBuffer;

  struct PreFilterEnvMapPassDataLayout
  {
    /** .x = resPerFace, .y = roughness. */
    Vec4 params;
  };

  typedef GpuBufferBase<PreFilterEnvMapPassDataLayout> PreFilterEnvMapPassDataBuffer;

  /** GradientSky cubemap fragment UBO (`gradientSkyboxFrag.shader`). 3 vec3 colors + 1 float
      exponent - packed into 4 vec4s. */
  struct GradientSkyboxPassDataLayout
  {
    /** .xyz = top color, .w = unused. */
    Vec4 topColor;
    /** .xyz = middle color, .w = unused. */
    Vec4 middleColor;
    /** .xyz = bottom color, .w = unused. */
    Vec4 bottomColor;
    /** .x = exponent. */
    Vec4 exponentAndPad;
  };

  typedef GpuBufferBase<GradientSkyboxPassDataLayout> GradientSkyboxPassDataBuffer;

  // GlobalGpuBuffers
  //////////////////////////////////////////

  struct GlobalBufferInfo
  {
    const char* name;
    int slot;
    UniformBuffer* buffer;
  };

  struct GlobalGpuBuffers
  {
    /** Uniform buffer for camera data. */
    CameraGpuBuffer cameraGpuBuffer;

    /** Uniform buffer for graphic constants. */
    GraphicConstantsGpuBuffer graphicConstantBuffer;

    /** Active directional lights in gpu. */
    DirectionalLightBuffer directionalLightBuffer;

    /** Cached point lights in gpu. */
    PointLightCache pointLighBuffer;

    /** Cached spot lights in gpu. */
    SpotLightCache spotLightBuffer;

    /** Per-draw UBO - its data is the block of the draw being recorded, see AppendPerDrawData. */
    PerDrawUboBuffer perDrawBuffer;

    void InitGlobalGpuBuffers();

    /** Return corresponding global buffer, if not found returns null. */
    const GlobalBufferInfo* FindGlobalBufferInfo(const char* blockName) const;

   private:
    /** Every global buffer has one block name, the per draw buffer has two. See perDrawDataInc.shader. */
    static constexpr int BlockNameCount = ReservedUniformBufferSlots::GlobalBufferCount + 1;

    GlobalBufferInfo m_bufferTable[BlockNameCount];
  };

  // Renderer
  //////////////////////////////////////////

  class TK_API Renderer
  {
   public:
    Renderer();
    ~Renderer();

    /** If the back buffer is srgb, enables auto encoding from linear render target to backbuffer. */
    void SrgbAutoEncoding(bool enable);

    /** Performs required operations per frame at the begging of a full render cycle. */
    void BeginRenderFrame();

    /** Performs required operations per frame at the end of a full render cycle. */
    void EndRenderFrame();

    /** Allows application to re map graphics constants. */
    void InvalidateGraphicsConstants();

    void Init();

    void StartTimerQuery();
    void EndTimerQuery();

    /** Returns elapsed time between start - end time query in milliseconds.*/
    void GetElapsedTime(float& cpu, float& gpu);

    void ClearColorBuffer(const Vec4& color);
    void ClearBuffer(GraphicBitFields fields, const Vec4& value = Vec4(0.0f));

    /** Returns an opaque native texture handle as uint, obtained from the backend. */
    /** Returns an opaque native texture handle as uint64. GL backend returns a GLuint zero-extended
     *  to 64 bits; Vulkan backend returns a `VulkanTexture*` (pointer), cast to uint64. */
    static uint64 GetNativeTextureHandle(const TexturePtr& tex);

    // FrameBuffer Operations
    //////////////////////////////////////////

    FramebufferPtr GetFrameBuffer();

    void SetFramebuffer(FramebufferPtr frameBuffer,
                        GraphicBitFields attachmentsToClear,
                        const Vec4& clearColor       = Vec4(0.0f),
                        GraphicBitFields discardBits = GraphicBitFields::None);

    void FinishPass();

    /**
     * Resolves source multi sample buffer to single sample target buffer.
     * Source attachment must exist, target attachment will be created if not existing.
     */
    void ResolveFramebuffer(FramebufferPtr source, FramebufferPtr target, const IntArray& attachments);

    /**
     * Sets the src and dest frame buffers and copies the given fields.
     * After the operation sets the previous frame buffer back.
     */
    void CopyFrameBuffer(FramebufferPtr src, FramebufferPtr dest, GraphicBitFields fields);

    /**
     * Copies src to dst texture using a copy frame buffer.
     *
     * @param alphaToOne When true, forces dst's alpha channel to 1.0 during the copy.
     *                   Useful when copying color attachments that may have been
     *                   partially-cleared or alpha-blended; downstream passes that
     *                   treat the texture as opaque (e.g. bloom, DOF) shouldn't see a
     *                   premultiplied or zero alpha.
     */
    void CopyTexture(TexturePtr src, TexturePtr dst, bool alphaToOne = false);

    //////////////////////////////////////////

    void SetViewport(Viewport* viewport);
    void SetViewportRect(uint x, uint y, uint width, uint height);

    /** Size of the viewport being rendered, in pixels. */
    UVec2 GetViewportSize() const { return UVec2(m_viewportRect.x, m_viewportRect.y); }

    void SetScissor(uint x, uint y, uint width, uint height);

    void DrawFullQuad(ShaderPtr fragmentShader);
    void DrawFullQuad(MaterialPtr mat);
    void DrawCube(CameraPtr cam, MaterialPtr mat, const Mat4& transform = Mat4(1.0f));

    void SetTexture(ubyte slotIndx, TexturePtr texture);

    /**
     * Returns the 1x1 black texture to stand in for a sampler slot the draw does not fill. A slot
     * with nothing bound reads black opaque in GL, and WebGL reports "there is no texture bound to
     * the unit" on every draw that samples one, so the stand-in keeps the value the shader already
     * saw while the unit becomes complete. Cube slots answer null: a 2D stand-in bound to a cube
     * sampler raises INVALID_OPERATION at the draw, which is worse than the warning.
     * @param slot is the texture unit, used to look up the view type the program declares for it.
     */
    TexturePtr GetDefaultTexture(int slot);

    /** Bind a pass-specific uniform buffer (custom slot, not a reserved global UBO).
     *  Preferred entry point for new code - PassRequirements::customUbos drives this. */
    void BindUniformBuffer(int slot, UniformBuffer* ubo);

    /** Binds a texture to the slot declared for the given semantic sampler name in the
     *  currently bound program. No-op if the program does not declare that sampler. */
    void SetTexture(const char* semanticName, TexturePtr texture);

    /** Reads an equirectengular hdr image and creates a cube map from it.
     *  minfilter defaults to a mipmapped linear filter because every caller of this performs a
     *  minification (the output face is smaller than the source image), and the resulting cubemap
     *  carries a mip chain. */
    CubeMapPtr GenerateCubemapFrom2DTexture(TexturePtr texture,
                                            uint size,
                                            float exposure         = 1.0f,
                                            GraphicTypes minfilter = GraphicTypes::SampleLinearMipmapLinear);

    /**
     * Projects a cubemap to an 2d texture using equirectengular projection.
     * If a non null, pointer address provided, fills the pixel content in it.
     * Life time management of the buffer belongs to caller.
     */
    TexturePtr GenerateEquiRectengularProjection(CubeMapPtr cubemap, int level, float exposure, void** pixels);

    /** Copies the source cube map into destination cube map's given mip level. Expects cubemaps tobe rgba float. */
    void CopyCubeMapToMipLevel(CubeMapPtr src, CubeMapPtr dst, int mipLevel);

    /** Generates specular environment for given number of mip levels. */
    CubeMapPtr GenerateSpecularEnvMap(CubeMapPtr cubemap, int size, int mipMaps);

    /** Generates irradiance map. */
    CubeMapPtr GenerateDiffuseEnvMap(CubeMapPtr cubemap, int size);

    /**
     * Renders the scene into a cubemap using the provided render path.
     * Camera is placed at the entity origin (with originOffset applied in local space),
     * oriented along the entity's world transform. Each cubemap face looks along a
     * local-space axis rotated into world space by the entity transform.
     * @param renderPath The render path to use for rendering each face.
     * @param worldTransform World transform of the environment volume entity.
     * @param originOffset Local-space offset from entity origin to capture position.
     * @param near Near clip plane.
     * @param far Far clip plane.
     * @param resolution Resolution of each cubemap face.
     * @param perFaceClipDist Optional per-face far clip distances (6 floats, in local face order: +X,-X,+Y,-Y,+Z,-Z).
     * @return The generated cubemap.
     */
    CubeMapPtr RenderToCubeMap(ForwardSceneRenderPath* renderPath,
                               const Mat4& worldTransform,
                               const Vec3& originOffset,
                               float near,
                               float far,
                               uint resolution,
                               const float* perFaceClipDist = nullptr);

    // Giving nullptr as argument means no shadows
    void SetShadowAtlas(TexturePtr shadowAtlas);

    void Render(const struct RenderJob& job);

    /**
     * Collects the draws made until EndDrawList and hands them to the backend together, in the order they were made.
     * Their per draw blocks then take one upload instead of one each, which is what a draw costs the most on some
     * mobile drivers. A draw outside of a list is a list of its own.
     *
     * Camera, framebuffer, viewport and pass changes made through the renderer draw what was collected before them.
     * Anything else a draw reads, a uniform buffer or a texture, must not be written while a list is open, unless
     * FlushDrawList is called first.
     */
    void BeginDrawList();
    void EndDrawList();

    /** Draws what the open list has collected so far. */
    void FlushDrawList();

    /**
     * Draws the mesh of the job instanceCount times in one draw. The instances get no matrices of their own, a
     * vertex shader that places them has to know them by their number. See RenderInstances for the ones that do.
     */
    void RenderBatch(const struct RenderJob& job, uint instanceCount);

    /**
     * Draws instances that share mesh, material and program and differ only in their model matrix. The program must
     * take the matrices from the per draw block (PER_DRAW_INSTANCES). It makes a draw for every
     * RHIConstants::MaxInstancesPerDraw of them.
     * @param job supplies everything but the transform.
     * @param instances are the model matrices, one after the other.
     */
    void RenderInstances(const struct RenderJob& job, const InstanceRows* instances, uint instanceCount);

    void Render(const RenderJobArray& jobs);

    void RenderWithProgramFromMaterial(const RenderJobArray& jobs);
    void RenderWithProgramFromMaterial(const RenderJob& job);

    /** Apply one tap of gauss blur via setting a temporary frame buffer. Does not reset frame buffer back. */
    void ApplyGaussianBlur(const TexturePtr src, RenderTargetPtr dst, const Vec3& axis, const float amount);

    /**
     * Applies a separable binomial blur to every given slot of one layer of a 2D array texture.
     *
     * All slots are blurred by one horizontal and one vertical draw (more only when the layer holds
     * more than ShadowAtlasBlurPassDataLayout::MaxSlots slots). Each fragment clamps its taps to its own
     * slot, so a slot never reads a neighbour's texels.
     *
     * Running a kernel of size k passCount times is the same as running the binomial of order
     * (k - 1) * passCount once, so the passes are folded into one wider kernel instead of ping-ponging
     * passCount times. With linear filtering on float textures, neighbouring taps share one fetch.
     * @param srcArray Source 2D array texture (e.g. shadow atlas). Receives the result.
     * @param tempRT Temporary 2D render target for the horizontal pass (same width/height as srcArray).
     * @param framebuffer Framebuffer to use for rendering.
     * @param layer The array layer to blur.
     * @param kernelSize Kernel size: 3, 5, or 7.
     * @param passCount How many times the kernel is applied.
     * @param slotRects Slots to blur, in pixels: .xy top-left coordinate, .z size.
     */
    void ApplyGaussianBlurToArrayLayerSlots(RenderTargetPtr srcArray,
                                            RenderTargetPtr tempRT,
                                            FramebufferPtr framebuffer,
                                            int layer,
                                            int kernelSize,
                                            int passCount,
                                            const Vec4Array& slotRects);

    /**
     * Sets the camera to be used for rendering. Also calculates camera related parameters, such as view, transform,
     * viewTransform etc...
     * if setLense is true sets the lens to fit aspect ratio to frame buffer.
     * Invalidates gpu program's related caches.
     */
    void SetCamera(CameraPtr camera, bool setLens);

    int GetMaxArrayTextureLayers();

    /** Texture units a bind can address (combined range); cached after the first backend query. */
    int GetMaxTextureUnits();

    /** Largest 2D texture dimension the device supports; cached after the first query. */
    int GetMaxTextureSize();

    /** Sets the passive pipeline state (depth test/write, depth func, stencil, color mask,
     *  depth clamp) that will be merged with each render job's active material state at draw time.
     *  Active fields (cullMode, blendFunction, drawType, alphaMaskTreshold, lineWidth) are
     *  ignored; they always come from the job's material. */
    void SetPassState(const RenderState& state);

    void BindProgramOfMaterial(Material* material);
    void BindProgram(const GpuProgramPtr& program);

    /** Initialize brdf lut textures. */
    void GenerateBRDFLutTexture();

    /** Ambient occlusion texture to be applied. If ao is not enabled, set this explicitly to null. */
    void SetAmbientOcclusionTexture(TexturePtr aoTexture, float strength = 1.0f);

    /**
     * Screen space reflection the next draws blend their cubemap reflection with, see SsrPass. Read only by programs
     * compiled with SSR 1. Set it to null when the reflections are off.
     */
    void SetScreenReflectionTexture(TexturePtr reflection);

    /** Sets the current material to use in render. */
    void SetMaterial(Material* mat);

    /** Sets active lights to be used in the render. Doesn't include directional lights. */
    void SetLights(const LightRawPtrArray& lights);

    /** Packs every light that changed since it was last sent to the GPU, whether or not a draw this
     *  frame uses it. The per draw path only refreshes the lights of the jobs it draws, so a light
     *  edited while nothing it reaches is on screen would keep the old value until something drew with
     *  it. Called once a frame, before the passes. */
    void UploadDirtyLights(const LightRawPtrArray& lights);

    /**
     /** Sets directional lights to be used for render. Should be called once per pass because all objects effected from
      * directional lights. No need to set it per object.
      */
    void SetDirectionalLights(const LightRawPtrArray& lights);

    /** Number of lights given to the last SetDirectionalLights call. Every draw is lit by all of them. */
    int GetDirectionalLightCount() const { return m_drawCommand.GetActiveDirectionalLightCount(); }

    /** Sets the graphics backend. Ownership is transferred to the Renderer. */
    void SetBackend(IGraphicsBackend* backend) { m_backend = backend; }

    /** Returns current backend. */
    IGraphicsBackend* GetBackend() { return m_backend; }

    /** Convenience wrapper around backend depth-clamp capability query. Callers (e.g. ShadowPass)
     *  use this to skip the pancake shader path when the rasterizer can clamp natively. */
    bool IsDepthClampSupported() { return m_backend != nullptr && m_backend->IsDepthClampSupported(); }

    GpuProgramManager* GetGpuProgramManager() { return m_gpuProgramManager; }

   private:
    /** Set textures to be used in render. SkyBox, Ibl, AmbientOcculution  */
    void SetDataTextures(const RenderJob& job);

    /** Sets the current model and derived transforms to be used in shader. */
    void SetTransforms(const Mat4& model);

    void FeedUniforms(const GpuProgramPtr& program, const RenderJob& job);

    /**
     * Appends the per draw block that FeedUniforms filled to the draw list, with the matrices of the draw's instances
     * behind it if the program reads them.
     */
    void AppendPerDrawData(const GpuProgramPtr& program);

    /**
     * Scissors the draw to the job's clip box (RenderJob::clipEnabled) projected with the bound camera. Render
     * turns it off again right after the draw: a scissor left on also limits blits and resolves, which do not go
     * through a job.
     */
    void ApplyJobClip(const RenderJob& job);

    /** Turns off a scissor ApplyJobClip turned on. */
    void ResetJobClip();

    /** Maps the atlas blur UBO and draws the slot quads with the program bound for the current axis. */
    void DrawAtlasBlurSlots();

   public:
    uint m_frameCount = 0;
    UVec2 m_windowSize; //!< Application window size.
    Vec4 m_clearColor         = Vec4(0.0f, 0.0f, 0.0f, 1.0f);
    CameraPtr m_uiCamera      = nullptr;
    SkyBasePtr m_sky          = nullptr;

    /** The scene's LightmapSettings::Intensity for the frame; scales every lightmapped draw. */
    float m_lightmapIntensity = 1.0f;

    ShadingMode m_shadingMode = ShadingMode::None;

    /**
     * Paints the forward pass with the probe lattice level each pixel reads instead of shading it
     * (a light probe volume's VisualizeProbeDensity). Compiled in as its own shader variant, so it costs
     * nothing while false. The editor sets it for the frames it renders and clears it after.
     */
    bool m_probeGIDensity     = false;

    /** Global gpu buffers for renderer. */
    GlobalGpuBuffers* m_globalGpuBuffers;

    GradientSkyboxPassDataBuffer m_gradientSkyboxBuffer;
    bool m_gradientSkyboxBufferInitialized = false;

   private:
    GpuProgramPtr m_currentProgram = nullptr;

    /** Current camera cache item. */
    CameraCacheItem m_cameraCacheItem;

    // Transform matrices.
    Mat4 m_model;
    Mat4 m_inverseTransposeModel;
    Mat4 m_modelWithoutTranslate;
    Mat4 m_iblRotation;
    Mat4 m_secondaryIblRotation;

    // Draw data
    std::array<int, RHIConstants::MaxPointLightPerObject> m_activePointLightIndices;
    std::array<int, RHIConstants::MaxSpotLightPerObject> m_activeSpotLightIndices;
    DrawCommand m_drawCommand;

    int m_activePointLightCount    = 0;
    int m_activeSpotLightCount     = 0;
    bool m_ambientOcculusionInUse  = false;

    FramebufferPtr m_framebuffer   = nullptr;
    TexturePtr m_shadowAtlas       = nullptr;
    RenderTargetPtr m_brdfLut      = nullptr;
    TexturePtr m_aoTexture         = nullptr;
    TexturePtr m_reflectionTexture = nullptr;

    /** 1x1 black textures bound to a sampler slot a draw leaves empty; see GetDefaultTexture. */
    TexturePtr m_defaultTex2D      = nullptr;
    TexturePtr m_defaultTexArray   = nullptr;
    TexturePtr m_defaultTex3D      = nullptr;
    /** Stand-in for an unbound usampler3D slot: one RGBA32UI texel of zeros. */
    TexturePtr m_defaultTex3DUint  = nullptr;

    /** Extra textures bound by Render(job) *after* BindPipeline so they survive the Vulkan
     * descriptor wipe in VulkanBackend::BindPipeline. Key is the shader-side sampler name
     * (e.g. "s_sourceArray"); value is the texture to bind. Used by utility passes that
     * sample from a slot the standard material / SetDataTextures flow does not bind.
     * The owning pass must clear its entry when done. */
    std::unordered_map<String, TexturePtr> m_postPipelineTextures;

    /** Instances of the draw RenderBatch or RenderInstances is making. */
    uint m_batchInstanceCount            = 1;

    /** Model matrices of the draw RenderInstances is making. Null for any other, which has the one of its job. */
    const InstanceRows* m_batchInstances = nullptr;

    struct ListedTexture
    {
      TexturePtr texture;
      ubyte slot;
    };

    /** A draw waiting in the draw list, with all the backend needs to make it. */
    struct ListedDraw
    {
      GpuProgramPtr program;
      RenderState state;
      DrawDesc desc;
      size_t textureEnd; //!< One past its last entry in m_listedTextures. The first follows the draw before.
      size_t dataOffset; //!< Of its block in m_listedDrawData.
      size_t dataSize;
    };

    std::vector<ListedDraw> m_listedDraws;
    std::vector<ListedTexture> m_listedTextures;
    std::vector<ubyte> m_listedDrawData; //!< Per draw blocks of the listed draws.
    int m_drawListDepth       = 0;       //!< Open BeginDrawList calls.
    bool m_recordingDraw      = false;   //!< Set while Render puts a draw together: its textures go to the list.

    /** One shot log that says the probe binding path ran, so a silent no-op is visible. */
    bool m_loggedProbeBinding = false;

    /** Current viewport size (x,y) and position (z,w) */
    UVec4 m_viewportRect;

    /** A job clip has left the scissor test on. See ApplyJobClip. */
    bool m_jobClipActive                           = false;

    /*
     * This framebuffer can ONLY have 1 color attachment and no other attachments.
     * This way, we can use without needing to resize or reInit.
     */
    FramebufferPtr m_oneColorAttachmentFramebuffer = nullptr;
    MaterialPtr m_gaussianBlurMaterial             = nullptr;
    /** Pass UBO (slot 7) shared with the gaussian blur material. Lazy-init on first
        ApplyGaussianBlur* call together with the material itself. */
    GaussBlurPassDataBuffer m_gaussianBlurBuffer;
    bool m_gaussianBlurBufferInitialized = false;
    /** Shared by GenerateCubemapFrom2DTexture / GenerateEquiRectengularProjection paths. */
    CubemapEquirectPassDataBuffer m_cubemapEquirectBuffer;
    bool m_cubemapEquirectBufferInitialized = false;
    PreFilterEnvMapPassDataBuffer m_preFilterEnvMapBuffer;
    bool m_preFilterEnvMapBufferInitialized = false;
    MaterialPtr m_averageBlurMaterial       = nullptr;
    /** Shadow atlas blur: material, pass UBO (slot 7) and one quad per slot. Lazy-init on first
        ApplyGaussianBlurToArrayLayerSlots call. */
    MaterialPtr m_atlasBlurMaterial         = nullptr;
    ShadowAtlasBlurPassDataBuffer m_atlasBlurBuffer;
    bool m_atlasBlurBufferInitialized                = false;
    EntityPtr m_atlasBlurQuads                       = nullptr;
    QuadPtr m_tempQuad                               = nullptr;
    MaterialPtr m_tempQuadMaterial                   = nullptr;

    /**
     * Framebuffers CopyTexture draws through, one per size and sample count. A frame copies at more
     * than one size - the msaa resolve of the frame and of the half resolution normal and depth target
     * are both copies on Mali - and a single framebuffer was torn down and created again for each of
     * them, every frame. A handful of sizes is all a frame uses; past CopyFrameBufferCacheSize the
     * oldest entry is rebuilt.
     */
    static constexpr size_t CopyFrameBufferCacheSize = 4;
    std::vector<FramebufferPtr> m_copyFrameBuffers;
    size_t m_copyFrameBufferNext = 0;
    MaterialPtr m_copyMaterial   = nullptr;

    /** Passive pipeline state merged with each job's active state in Render(). Set by passes
     *  once per pass (or per group) instead of looping over every job. */
    RenderState m_passiveState;

    int m_maxArrayTextureLayers            = -1;
    int m_maxTextureUnits                  = -1;
    int m_maxTextureSize                   = -1;

    /** One shot, so a program over the unit budget names itself once instead of every draw. */
    bool m_loggedTextureUnitOverflow       = false;

    // Dummy objects for draw commands.
    CubePtr m_dummyDrawCube                = nullptr;

    GpuProgramManager* m_gpuProgramManager = nullptr;

    IGraphicsBackend* m_backend            = nullptr;

    /** Per-frame draw counters keyed by framebuffer ObjectId. */
    std::unordered_map<ObjectId, int> m_drawnFrameBufferStats;
  };

} // namespace ToolKit
