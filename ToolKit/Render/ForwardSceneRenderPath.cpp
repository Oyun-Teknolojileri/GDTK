/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ForwardSceneRenderPath.h"

#include "GradientSky.h"
#include "LightmapSettings.h"
#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "Profiler.h"
#include "Scene.h"
#include "Shader.h"
#include "Stats.h"
#include "Threads.h"

#include <algorithm>

#include "DebugNew.h"

namespace ToolKit
{
  namespace
  {
    /** Texels per side that one texel of each level of depthGridFrag.shader covers in its source. The shader has
     *  them written out: the two have to agree or the grid the CPU indexes is not the grid the shader wrote. */
    constexpr int DepthGridLevelSize[]          = {4, 2};

    /** Pixels per side of a block of the depth grid. */
    constexpr int DepthGridBlockSize            = DepthGridLevelSize[0] * DepthGridLevelSize[1];

    /** Bytes of a grid texel, as read back. The depth is in the first three, see UnpackDepthGrid. */
    constexpr size_t DepthGridTexelBytes        = 4;

    /** What depthGridFrag.shader packs a depth on the far plane to, the largest number 24 bits hold. */
    constexpr float DepthGridMaxPackedDepth     = 16777215.0f;

    /** Share of a cell the blocks have to cover after the warp for the cell to count as known. Asking for less
     *  drops volumes that show through the uncovered part, asking for more keeps hidden ones along every seam the
     *  warp leaves. Measured on the city scene with a moving camera: at a half a visible mesh of 200 pixels was
     *  still dropped, at nine tenths clearly fewer hidden meshes were. */
    constexpr float DepthGridMinCoverage        = 0.75f;

    /** Longest run of frames a scene that stands still goes without a new grid. FrameDepthSignature covers what
     *  the engine is told about; this bounds what it is not, such as a vertex buffer written in place. */
    constexpr uint64 DepthGridMaxIdleFrames     = 30;

    /** How many frames in a row a light or a mesh has to look hidden before it is dropped. */
    constexpr int OcclusionStreakToCull         = 3;

    /** Below this many candidates the grid test stays on the calling thread: handing a few boxes to the pool
     *  costs more in dispatch than the tests themselves take, and a small scene would pay that every frame.
     *  Above it the pool splits the list and the verdicts are gathered back. Measured on the city scene by
     *  sweeping the candidate count, the two lines cross at about 64 boxes in a release build and about 16 in
     *  a debug one, so 128 leaves a margin on the release side while still letting the editor - which runs a
     *  debug build, where the test is three times dearer - use the pool for mid sized scenes. */
    constexpr size_t OcclusionParallelThreshold = 128;

    /** NDC depths closer than this count as sitting on the near plane, which no volume can be hidden
     *  behind: a corner that lands on it has no depth of its own to compare. */
    constexpr float OcclusionNearEpsilon        = 1e-4f;

    /** The fraction of its own magnitude a view space distance is allowed to be wrong by. The volume's
     *  nearest depth is computed exactly on the CPU from the box being tested, while the grid's depth has
     *  been through the frame's depth attachment and back out of the projection, which is one division:
     *  the two are close, not bit identical. The comparison gives up that much of the volume's depth so a
     *  rounding error cannot turn a volume that is in front of the geometry into one that is behind it. */
    constexpr float LinearDepthSlack            = 5e-4f;

    /** Fraction of a cell the warp ignores at the edges of a block's quad, see WarpDepthGrid. */
    constexpr float WarpRectEdgeTolerance       = 1e-3f;

    /** Folds a value into a signature. The order matters, so swapping two values changes the result. */
    constexpr uint64 FoldSignature(uint64 signature, uint64 value)
    {
      constexpr uint64 fnvPrime = 1099511628211ull;
      return (signature ^ value) * fnvPrime;
    }

    /** Blocks it takes to cover a run of pixels, the one the end of the run cuts included. */
    constexpr int BlocksToCover(int pixels, int blockSize) { return (pixels + blockSize - 1) / blockSize; }

    /**
     * Turns the texels depthGridFrag.shader wrote back into window depths, one per block. The shader rounds up, so
     * it never writes a zero: a block that holds one was not written, and it reads as the far plane, which hides
     * nothing.
     * @return False when every block is zero, which means the read never arrived.
     */
    bool UnpackDepthGrid(const std::vector<uint8>& pixels, std::vector<float>& depths)
    {
      const size_t count = pixels.size() / DepthGridTexelBytes;
      depths.resize(count);

      const uint8* texel = pixels.data();
      uint anyDepth      = 0;
      for (size_t i = 0; i < count; ++i, texel += DepthGridTexelBytes)
      {
        const uint packed  = uint(texel[0]) | (uint(texel[1]) << 8) | (uint(texel[2]) << 16);
        depths[i]          = packed != 0 ? float(packed) / DepthGridMaxPackedDepth : 1.0f;
        anyDepth          |= packed;
      }

      return anyDepth != 0;
    }

    /**
     * Turns the window depths a perspective projection wrote back into distances along the view axis. One over the
     * distance is linear in the depth, from the near plane at zero to the far plane at one, so reading it takes no
     * inverse matrix and no division.
     */
    class DepthDecoder
    {
     public:
      explicit DepthDecoder(const Mat4& projection)
      {
        const float inverseNear = (projection[2][2] - 1.0f) / projection[3][2];
        m_inverseFar            = (projection[2][2] + 1.0f) / projection[3][2];
        m_inverseRange          = inverseNear - m_inverseFar;
      }

      /** One over the distance. Measured from the far plane, where most of the depths are and one minus the depth is
       *  exact, because that is where a rounding error is worth the most distance. */
      float InverseDistance(float depth) const { return m_inverseFar + (1.0f - depth) * m_inverseRange; }

      float Distance(float depth) const { return 1.0f / InverseDistance(depth); }

     private:
      float m_inverseFar   = 0.0f;
      float m_inverseRange = 0.0f;
    };
  } // namespace

  ForwardSceneRenderPath::ForwardSceneRenderPath()
  {
    m_shadowPass            = MakeNewPtr<ShadowPass>();
    m_forwardRenderPass     = MakeNewPtr<ForwardRenderPass>();
    m_skyPass               = MakeNewPtr<CubeMapPass>();
    m_forwardPreProcessPass = MakeNewPtr<ForwardPreProcessPass>();
    m_ssaoPass              = MakeNewPtr<SSAOPass>();
    m_ssrPass               = MakeNewPtr<SsrPass>();
    m_ssrColorPass          = MakeNewPtr<SsrColorPass>(m_ssrPass);
    m_bloomPass             = MakeNewPtr<BloomPass>();
    m_dofPass               = MakeNewPtr<DoFPass>();
    m_gammaTonemapFxaaPass  = MakeNewPtr<GammaTonemapFxaaPass>();
    m_resolvedFramebuffer   = MakeNewPtr<Framebuffer>("ForwardResolveFB");
  }

  ForwardSceneRenderPath::~ForwardSceneRenderPath()
  {
    // A read that is still in flight belongs to the backend, and the consume that gives it back runs from
    // PreRender. A path destroyed before one - viewport closed, render path swapped, editor shutting down - never
    // reaches a consume, and the pixel buffer, its fence and the small record behind this handle are then never
    // released. That is a leak of a few dozen bytes per teardown, which is the kind that hides for a year. The
    // accessor is the null safe one: during teardown the backend may already be gone, and there is nothing left
    // to hand the buffer back to at that point.
    if (IGraphicsBackend* backend = GetBackend_noexcep())
    {
      for (DepthGridRead& read : m_depthGridReads)
      {
        if (read.handle != nullptr)
        {
          backend->EndReadPixels(read.handle, nullptr);
          read = DepthGridRead();
        }
      }
    }

    m_shadowPass            = nullptr;
    m_forwardRenderPass     = nullptr;
    m_skyPass               = nullptr;
    m_ssaoPass              = nullptr;
    m_ssrColorPass          = nullptr;
    m_ssrPass               = nullptr;
    m_forwardPreProcessPass = nullptr;
    m_bloomPass             = nullptr;
    m_dofPass               = nullptr;
    m_gammaTonemapFxaaPass  = nullptr;
  }

  void ForwardSceneRenderPath::Render(Renderer* renderer)
  {
    TK_PROFILE_FUNCTION();

    m_frameIndex++;

    PreRender(renderer);

    m_passArray.clear();

    // Shadow pass
    renderer->SetShadowAtlas(Cast<Texture>(m_shadowPass->GetShadowAtlas()));
    m_passArray.push_back(m_shadowPass);

    // Forward Pre Process Pass
    if (RequiresForwardPreProcessPass())
    {
      m_passArray.push_back(m_forwardPreProcessPass);
    }

    // SSAO pass
    if (m_params.postProcessSettings->GetSSAOEnabledVal())
    {
      m_passArray.push_back(m_ssaoPass);
    }

    // Screen space reflections. They are traced before the forward pass, against the color of the previous frame, so
    // that pass can blend them with the cubemaps per pixel, under the same Fresnel term, albedo tint and occlusion.
    const bool reflections = m_params.postProcessSettings->GetSSREnabledVal();
    if (reflections)
    {
      m_passArray.push_back(m_ssrPass);
    }

    // Draw sky pass
    renderer->m_sky    = m_sky;

    const Scene* scene = m_params.Scene.get();
    renderer->m_lightmapIntensity =
        scene != nullptr && scene->m_lightmapSettings != nullptr ? scene->m_lightmapSettings->GetIntensityVal() : 1.0f;
    if (m_drawSky)
    {
      m_passArray.push_back(m_skyPass);
    }

    // Forward pass
    m_passArray.push_back(m_forwardRenderPass);

    // Bloom pass. It runs before the color is kept for the reflections on purpose: whatever is not in the frame
    // when the copy is made is not in the mirror. Bloom adds the glow to the frame, the copy carries it into the
    // reflection, and a bright window reflected in another window comes back glowing instead of flat.
    if (m_params.postProcessSettings->GetBloomEnabledVal())
    {
      m_passArray.push_back(m_bloomPass);
    }

    // Keeps the color of this frame for the reflections of the next one, before the post process chain changes it.
    if (reflections)
    {
      m_passArray.push_back(m_ssrColorPass);
    }

    // Depth of field pass
    if (m_params.postProcessSettings->GetDepthOfFieldEnabledVal())
    {
      m_passArray.push_back(m_dofPass);
    }

    // A host that composites the frame itself - the game renderer, which also has to scale it up to the
    // window - applies the tone curve and the edges in its own last pass. Then this one does not run at all
    // and the hdr buffer goes out as the bloom chain left it.
    if (m_gammaTonemapFxaaPass->IsEnabled() && !m_params.CompositeElsewhere)
    {
      m_passArray.push_back(m_gammaTonemapFxaaPass);
    }

    // The passes run in order, and the forward pass is the last one that writes the frame's depth: the post
    // chain behind it - reflections, bloom, depth of field, gamma - draws full screen quads into targets of its
    // own but nothing stops one of them from touching the depth attachment. A cleared or overwritten depth would
    // leave the grid describing a frame nobody drew, because that grid is reduced from this depth once the passes
    // are done.
    for (PassPtr& pass : m_passArray)
    {
      pass->Execute(renderer);

      if (pass == m_ssrPass)
      {
        // Known only now: the pass swaps the targets it accumulates in, and it can skip a frame.
        m_forwardRenderPass->m_params.SsrTexture = m_ssrPass->GetReflectionTexture();
      }
    }

    // The depth this frame drew is what the grid is reduced from, so the camera that drew it travels with the read:
    // by the time the grid is installed and tested, the camera has moved again.
    m_depthCamera       = CaptureOcclusionCamera(m_params.Cam.get());
    m_depthCamera.frame = m_frameIndex;
    m_depthCameraValid  = true;

    // The grid is reduced here, from the depth this frame just finished, and its read starts right away. That is a
    // frame earlier than reducing it at the top of the next frame, which is what this used to do: a read started
    // there could land two frames after the depth was drawn at the soonest, one started here can land in one.
    // Whether it does depends on the GPU - a GPU bound phone is still drawing this frame when the next one culls,
    // and reads it two frames later either way - but it costs nothing either way: the reduction and the read are
    // queued, nothing waits on them here (measured: 3.0 ms frames on a desktop unpaced and 79 to 82 ms on the
    // reference phone, the same with the grid built at either point). Every grid a camera moves against is one
    // frame less stale wherever the GPU keeps up, which is what keeps the strip of the screen no grid has seen yet
    // narrow (see WarpDepthGrid).
    if (m_forwardRenderPass != nullptr && m_forwardRenderPass->m_params.FrameBuffer != nullptr)
    {
      BuildDepthGrid(renderer);
    }

    // The frame's depth is final here, which is what the audit compares this frame's culling against.
    AuditOcclusion(renderer);

    renderer->SetShadowAtlas(nullptr);

    // The grid pass leaves its own target bound and its viewport at the grid's size, which is not what the
    // rest of the frame expects - the editor draws its overlays into the scene's framebuffer right after
    // this returns. Nothing is cleared here, the scene's color is still the picture.
    if (m_params.MainFramebuffer != nullptr)
    {
      renderer->SetFramebuffer(m_params.MainFramebuffer, GraphicBitFields::None);
    }

    PostRender(renderer);
  }

  //////////////////////////////////////////
  // Depth grid occlusion culling

  void ForwardSceneRenderPath::BuildDepthGrid(Renderer* renderer)
  {
    TK_PROFILE_SCOPE("BuildDepthGrid");

    if (!OcclusionCullingEnabled())
    {
      InvalidateDepthGrid();
      return;
    }

    if (!m_depthGridDue)
    {
      return;
    }

    // The grid reduces the frame's own depth attachment. The pre process pass's G buffer was the other
    // candidate, because reading it needs no copy, but that target is half the frame size by default: a block
    // then covers sixteen frame pixels instead of eight, and a thin surface seen at a shallow angle slides
    // inside a block whose farthest depth comes from the surface in front of it. The cull reads that as "behind
    // what the frame shows" and drops a surface that is visible, which is what made thin geometry flicker out.
    // The depth attachment is always the frame size.
    FramebufferPtr depthSource = m_forwardRenderPass && m_forwardRenderPass->m_params.FrameBuffer
                                     ? m_forwardRenderPass->m_params.FrameBuffer
                                     : m_params.MainFramebuffer;

    TexturePtr depthBuffer     = depthSource ? depthSource->GetDepthTexture() : nullptr;
    if (depthBuffer == nullptr || depthBuffer->m_width == 0 || depthBuffer->m_height == 0)
    {
      InvalidateDepthGrid();
      return;
    }

    // A multisampled depth attachment cannot be read in place. It is a renderbuffer, because neither
    // GL ES 3.0 nor WebGL 2 has a multisample sampler to fetch it with, so the frame's depth is resolved
    // into a single sample depth texture first: one depth blit, which the hardware does, and the grid
    // reduces that copy exactly as it reduces a single sample frame. The blit is one to one, because a
    // multisampled source can be resolved but not scaled.
    //
    // The resolve picks one sample per pixel, so the copy is the picture the frame shows at pixel
    // centers rather than every sample of it. That can differ from the per sample depths only inside a
    // pixel that a silhouette crosses, which costs at most a fraction of one pixel of an edge - the
    // reason it is acceptable where a nearest downscale of the whole buffer would not be: that one lost
    // eight by eight blocks of depth at once, not one pixel's worth.
    const bool msaaDepth      = depthBuffer->IsMultiSampled();

    // Reported when the state changes rather than per read: whether the frame can be culled at all with MSAA on
    // decides both what the read costs and which path the grid takes, and a line every frame would bury the
    // rest of the log.
    const int depthSourceKind = msaaDepth ? 1 : 0;
    if (depthSourceKind != m_loggedDepthSource)
    {
      m_loggedDepthSource = depthSourceKind;

      TK_LOG("Occlusion culling: the frame's depth is %s (%dx%d), the grid reduces %s.",
             msaaDepth ? "multisampled" : "single sample",
             depthBuffer->m_width,
             depthBuffer->m_height,
             msaaDepth ? "a single sample resolve of it" : "it directly");
    }

    if (msaaDepth)
    {
      depthBuffer = ResolveDepthBuffer(renderer, depthSource.get(), depthBuffer);
      if (depthBuffer == nullptr)
      {
        InvalidateDepthGrid();
        return;
      }
    }

    const UVec2 gridSize(BlocksToCover(depthBuffer->m_width, DepthGridBlockSize),
                         BlocksToCover(depthBuffer->m_height, DepthGridBlockSize));

    // The target is sized for whatever the read is about to reduce, which is independent of the grid in hand:
    // that one keeps the size it was installed with, so the two are tracked apart.
    if (PrepareDepthGridTarget(m_depthGridRt, m_depthGridFb, gridSize, "DepthGrid"))
    {
      // The grid in hand belongs to the old size, so it is dropped but not reinstated with data of the new
      // one: the size and the validity flag now travel with the pixels that were installed, which happens in
      // ConsumeDepthGridReads once a read of this size lands.
      m_depthGridValid = false;
    }

    {
      // Split from the read back on purpose: the reduction is a pass over the depth, the read back is a
      // transfer plus whatever the CPU waits for at the end of it, and only one of the two can be made
      // asynchronous. Profiling them together cannot tell which is which.
      TK_PROFILE_SCOPE("BuildDepthGrid: grid pass");

      ReduceDepth(renderer, depthBuffer, m_depthGridFb);
    }

    // Start the read instead of waiting for it. What the build used to cost was the wait for the GPU to finish
    // the frame before the pixels came back; they are only needed by a later frame's culling, which warps them from
    // the very camera this frame drew with, so the transfer runs while the next frame is built and is picked up by
    // the first PreRender that finds it landed. That is also why a scene in motion reads every frame, with no
    // interval between reads: the frame overlaps the transfer, so skipping one would save little and make a stale
    // grid outlive a change by longer. A scene that stands still does not get here, see DepthGridRefreshNeeded.
    //
    // Read while the pass is still open, because the read takes the pass's own target.
    //
    // A backend without the asynchronous form cannot start anything: the request is parked instead, together with
    // the target it has to read, and the consume a frame later does the blocking read. That is the cheap point to
    // read at anyway - the frame that filled the target is behind the GPU by then - while a read started here would
    // wait for everything this frame has queued.
    IGraphicsBackend* backend = renderer->GetBackend();
    const bool supportsAsync  = backend->SupportsAsyncReadPixels();
    DepthGridRead* slot       = nullptr;
    for (DepthGridRead& read : m_depthGridReads)
    {
      if (read.handle == nullptr && !read.pending)
      {
        slot = &read;
        break;
      }
    }

    if (slot != nullptr)
    {
      TK_PROFILE_SCOPE("BuildDepthGrid: start read");

      void* handle = supportsAsync ? backend->BeginReadPixels(0,
                                                              0,
                                                              (int) gridSize.x,
                                                              (int) gridSize.y,
                                                              GraphicTypes::FormatRGBA,
                                                              GraphicTypes::TypeUnsignedByte)
                                   : nullptr;

      if (handle != nullptr || !supportsAsync)
      {
        slot->camera          = m_depthCameraValid ? m_depthCamera : CaptureOcclusionCamera(m_params.Cam.get());
        slot->handle          = handle;
        slot->pending         = !supportsAsync;
        slot->target          = supportsAsync ? nullptr : m_depthGridFb;
        slot->size            = gridSize;
        slot->blocksOnScreen  = Vec2(depthBuffer->m_width, depthBuffer->m_height) / float(DepthGridBlockSize);
        slot->signature       = m_frameDepthSignature;
        slot->discard         = false;
        slot->issue           = ++m_depthGridIssue;

        m_depthGridBuildFrame = m_frameIndex;
      }
    }

    m_depthGridQuads[DepthGridLevelCount - 1]->PostRender();
  }

  bool ForwardSceneRenderPath::OcclusionCullingEnabled() const
  {
    return GetEngineSettings().m_graphics->GetOcclusionCullingVal() && m_params.Cam != nullptr &&
           !m_params.Cam->IsOrtographic();
  }

  bool ForwardSceneRenderPath::DepthGridRefreshNeeded()
  {
    if (!OcclusionCullingEnabled())
    {
      return false;
    }

    // Only a camera that holds still can draw the same depth twice, so one that moves does not pay for the
    // signature. The first frame after it stops has none either and builds one more grid.
    const Mat4 viewProj   = m_params.Cam->GetProjectViewMatrix();
    m_frameDepthSignature = viewProj == m_lastFrameViewProj ? FrameDepthSignature(viewProj) : 0;
    m_lastFrameViewProj   = viewProj;

    // The grid in hand, or one on its way, may already describe the depth this frame is about to draw.
    const bool known      = m_frameDepthSignature != 0;
    bool described        = known && m_depthGridValid && m_depthGridSignature == m_frameDepthSignature;
    bool slotFree         = false;
    for (const DepthGridRead& read : m_depthGridReads)
    {
      if (read.handle == nullptr && !read.pending)
      {
        slotFree = true;
      }
      else if (known && !read.discard && read.signature == m_frameDepthSignature)
      {
        described = true;
      }
    }

    if (described && m_frameIndex - m_depthGridBuildFrame < DepthGridMaxIdleFrames)
    {
      return false;
    }

    // Both slots can still be transferring. Two frames in flight is what they are sized for, so this only happens
    // when the driver is late: a grid reduced now would have nowhere to go, and the one in hand keeps serving.
    return slotFree;
  }

  uint64 ForwardSceneRenderPath::FrameDepthSignature(const Mat4& viewProj) const
  {
    constexpr uint64 seed            = 1469598103934665603ull;

    // Which entities exist and which materials they carry, then the view and the size it is drawn at.
    uint64 signature                 = FoldSignature(seed, m_jobCacheVersion);

    const FramebufferSettings& frame = m_params.MainFramebuffer->GetSettings();
    signature                        = FoldSignature(signature, uint64(frame.width));
    signature                        = FoldSignature(signature, uint64(frame.height));

    for (int column = 0; column < 4; ++column)
    {
      for (int row = 0; row < 4; ++row)
      {
        signature = FoldSignature(signature, uint64(glm::floatBitsToUint(viewProj[column][row])));
      }
    }

    // The jobs are summed rather than chained, because the scene query does not promise them in the same order on
    // two frames. A translucent job writes no depth, so whatever it does says nothing about this frame's.
    uint64 jobs = 0;
    for (int i = m_renderData.forwardOpaqueStartIndex; i < m_renderData.forwardTranslucentStartIndex; ++i)
    {
      const RenderJob& job = m_renderData.jobs[i];
      if (job.Entity == nullptr || job.Mesh->IsSkinned() || job.animData.currentAnimation != nullptr ||
          job.Material->IsShaderMaterial())
      {
        return 0;
      }

      // The generation moves with the transform, the mesh and the components. The material's version moves with its
      // parameters, of which the alpha and the mask decide where depth is written.
      uint64 jobSignature  = FoldSignature(seed, uint64(reinterpret_cast<uintptr_t>(job.Entity)));
      jobSignature         = FoldSignature(jobSignature, job.Entity->GetSpatialGeneration());
      jobSignature         = FoldSignature(jobSignature, uint64(reinterpret_cast<uintptr_t>(job.Mesh)));
      jobSignature         = FoldSignature(jobSignature, uint64(reinterpret_cast<uintptr_t>(job.Material)));
      jobSignature         = FoldSignature(jobSignature, uint64(job.Material->GetCacheItem().version));

      // The product carries only upwards, so the upper half is folded down before the sum.
      jobs                += jobSignature ^ (jobSignature >> 32);
    }

    // Zero is taken: it stands for a depth that cannot be told apart.
    return glm::max(FoldSignature(signature, jobs), uint64(1));
  }

  bool ForwardSceneRenderPath::PrepareDepthGridTarget(RenderTargetPtr& target,
                                                      FramebufferPtr& framebuffer,
                                                      const UVec2& size,
                                                      const String& name)
  {
    if (target == nullptr)
    {
      target      = MakeNewPtr<RenderTarget>(name + "RT");
      framebuffer = MakeNewPtr<Framebuffer>(name + "FB");
    }

    if (target->m_width == (int) size.x && target->m_height == (int) size.y)
    {
      return false;
    }

    // Eight bits a channel, over which the shader spreads the depth. Every GL ES 3.0 and WebGL 2 device can render
    // to this format and read it back, which a float target would need an extension for.
    TextureSettings settings;
    settings.WarpS          = GraphicTypes::UVClampToEdge;
    settings.WarpT          = GraphicTypes::UVClampToEdge;
    settings.InternalFormat = GraphicTypes::FormatRGBA8;
    settings.Format         = GraphicTypes::FormatRGBA;
    settings.Type           = GraphicTypes::TypeUnsignedByte;
    settings.MinFilter      = GraphicTypes::SampleNearest;
    settings.MagFilter      = GraphicTypes::SampleNearest;

    target->Settings(settings);
    target->ReconstructIfNeeded(size.x, size.y);

    // No depth attachment on the grid itself: the full quad writes every texel and never tests one.
    framebuffer->ReconstructIfNeeded({(int) size.x, (int) size.y, false, false});
    framebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, target);

    return true;
  }

  void ForwardSceneRenderPath::ReduceDepth(Renderer* renderer,
                                           const TexturePtr& depthBuffer,
                                           const FramebufferPtr& gridTarget)
  {
    if (m_depthGridShader == nullptr)
    {
      // Initialized here rather than by the program build: a define can only be set once the shader knows its own.
      m_depthGridShader = GetShaderManager()->Create<Shader>(ShaderPath("depthGridFrag.shader", true));
      m_depthGridShader->Init();

      for (FullQuadPassPtr& quad : m_depthGridQuads)
      {
        quad = MakeNewPtr<FullQuadPass>();

        // The quads are drawn from here rather than from the pass array, so nothing else hands them a
        // renderer, and their own PreRender would build the program through a null one.
        quad->SetRenderer(renderer);

        // The grid shader goes on the material, because that is the one PreRender builds the program from: a
        // shader that only sits in the requirements is not what ends up compiled.
        quad->SetFragmentShader(m_depthGridShader, renderer);

        // The quad material's default diffuse texture sits on slot 0, the slot this shader wants for the
        // depth, and the quad's own requirement merge would push it back in after the depth is bound.
        quad->m_material->SetDiffuseTextureVal(nullptr);
      }
    }

    const UVec2 levelSize(BlocksToCover(depthBuffer->m_width, DepthGridLevelSize[0]),
                          BlocksToCover(depthBuffer->m_height, DepthGridLevelSize[0]));
    PrepareDepthGridTarget(m_depthGridLevelRt, m_depthGridLevelFb, levelSize, "DepthGridLevel");

    // Run by hand rather than through Execute: the last PostRender has to wait until the caller started its read.
    Stats::BeginGpuScope("DepthGridPass");
    for (int level = 0; level < DepthGridLevelCount; ++level)
    {
      const bool lastLevel             = level == DepthGridLevelCount - 1;
      const FullQuadPassPtr& quad      = m_depthGridQuads[level];

      quad->m_params.frameBuffer       = lastLevel ? gridTarget : m_depthGridLevelFb;
      quad->m_params.clearFrameBuffer  = GraphicBitFields::None;

      // Reset on every draw, or the program and the texture of the first one stay for good.
      quad->GetRequirements()          = PassRequirements();
      quad->GetRequirements().textures = {
          {0, level == 0 ? depthBuffer : m_depthGridLevelRt}
      };

      m_depthGridShader->SetDefine("DepthGridLevel", std::to_string(level));
      quad->PreRender();
      quad->Render();

      if (!lastLevel)
      {
        quad->PostRender();
      }
    }
    Stats::EndGpuScope();
  }

  TexturePtr ForwardSceneRenderPath::ResolveDepthBuffer(Renderer* renderer,
                                                        Framebuffer* depthSource,
                                                        TexturePtr depthBuffer)
  {
    if (renderer == nullptr || depthSource == nullptr || depthBuffer == nullptr)
    {
      return nullptr;
    }

    if (m_depthResolveFb == nullptr)
    {
      m_depthResolveFb = MakeNewPtr<Framebuffer>("DepthResolveFB");
    }

    // The destination of a depth blit has to carry the same depth format as the source - a depth
    // attachment that carries stencil is a different format - and it has to be single sample, which is
    // what the resolve is for. The size is the source's, because a multisampled source can be resolved
    // but not scaled.
    DepthTexture* srcDepth = depthBuffer->As<DepthTexture>();
    const bool stencil     = srcDepth != nullptr && srcDepth->m_stencil;
    const UVec2 size(depthBuffer->m_width, depthBuffer->m_height);

    // The target is rebuilt only when the frame it copies changes size or depth format. The check is
    // made on those two values rather than by handing the settings struct back to ReconstructIfNeeded,
    // which compares it with memcmp: the struct has padding that its constructor does not write, so two
    // equal settings can compare unequal and rebuild the attachment on every read.
    if (m_depthResolveSize != size || m_depthResolveStencil != stencil)
    {
      FramebufferSettings settings;
      settings.width           = size.x;
      settings.height          = size.y;
      settings.depthStencil    = stencil;
      settings.useDefaultDepth = true;

      m_depthResolveFb->ReconstructIfNeeded(settings);

      m_depthResolveSize    = size;
      m_depthResolveStencil = stencil;
    }

    // Cleared to the far plane before the copy. A blit that a driver refuses then leaves the grid with
    // one value everywhere instead of with whatever the allocation happened to hold: the whole buffer
    // reads as "behind everything", no volume is found in front of it, and the frame is drawn as if
    // culling were off, which is the only acceptable outcome for a resolve that did not happen.
    renderer->SetFramebuffer(m_depthResolveFb, GraphicBitFields::DepthStencilBits);

    renderer->GetBackend()->BlitDepth(depthSource, m_depthResolveFb.get());

    return m_depthResolveFb->GetDepthTexture();
  }

  ForwardSceneRenderPath::OcclusionCamera ForwardSceneRenderPath::CaptureOcclusionCamera(Camera* camera)
  {
    OcclusionCamera view;
    if (camera == nullptr)
    {
      return view;
    }

    view.viewProj   = camera->GetProjectViewMatrix();
    view.view       = camera->GetViewMatrix();
    view.projection = camera->GetProjectionMatrix();
    view.nearClip   = camera->Near();
    view.id         = camera->GetIdVal();

    return view;
  }

  void ForwardSceneRenderPath::ApplyOcclusionCamera(const OcclusionCamera& camera)
  {
    m_occlusionViewProj   = camera.viewProj;
    m_occlusionView       = camera.view;
    m_occlusionProjection = camera.projection;
    m_occlusionNear       = camera.nearClip;
    m_occlusionCameraId   = camera.id;
    m_occlusionFrame      = camera.frame;
  }

  void ForwardSceneRenderPath::InvalidateDepthGrid()
  {
    m_depthGridValid = false;
    m_lightOcclusionStreak.clear();
    ResetEntityOcclusionStreaks();

    // A read that is still in flight belongs to the grid being dropped, so it is marked rather than released
    // here: releasing needs the backend, and this runs from places that do not have a renderer. The next
    // consume, which does, throws it away instead of installing it.
    for (DepthGridRead& read : m_depthGridReads)
    {
      if (read.handle != nullptr || read.pending)
      {
        read.discard = true;
      }
    }
  }

  void ForwardSceneRenderPath::ConsumeDepthGridReads(Renderer* renderer)
  {
    IGraphicsBackend* backend = renderer ? renderer->GetBackend() : nullptr;
    if (backend == nullptr)
    {
      return;
    }

    for (DepthGridRead& read : m_depthGridReads)
    {
      if (read.handle == nullptr && !read.pending)
      {
        continue;
      }

      // A read the grid no longer wants - it was dropped while this was in flight - holds pixels nothing can be
      // culled with, and keeping the buffer would only delay the next read.
      const size_t count = (size_t) read.size.x * (size_t) read.size.y;

      if (read.discard || count == 0)
      {
        backend->EndReadPixels(read.handle, nullptr);
        read = DepthGridRead();
        continue;
      }

      m_depthGridPixels.resize(count * DepthGridTexelBytes);

      if (read.pending)
      {
        // The backend has no asynchronous form, so nothing was started when the grid was drawn: the pixels are
        // fetched here, a frame later, which is the point where the frame that filled the target is behind the GPU.
        // Reading there instead - at the end of the frame that drew it - would wait for that whole frame to finish.
        {
          TK_PROFILE_SCOPE("ConsumeDepthGridReads: blocking read");

          backend->ReadPixels(read.target.get(),
                              0,
                              0,
                              (int) read.size.x,
                              (int) read.size.y,
                              GraphicTypes::FormatRGBA,
                              GraphicTypes::TypeUnsignedByte,
                              m_depthGridPixels.data());
        }

        read.pending = false;
        read.target  = nullptr;
      }
      else if (!backend->EndReadPixels(read.handle, m_depthGridPixels.data()))
      {
        // Still in flight is the normal answer on the frame that issued the read, and not an error.
        continue;
      }

      const DepthGridRead landed = read;
      read                       = DepthGridRead();

      // Two reads can land in one frame after a stall. Installing the older one last would move the grid
      // backwards in time.
      if (landed.issue < m_depthGridInstalled)
      {
        continue;
      }
      m_depthGridInstalled = landed.issue;

      // Culling against a grid that never arrived would call every block nearer than every light and drop all of
      // them, which is exactly what a broken read looks like from the outside.
      const bool anyDepth  = UnpackDepthGrid(m_depthGridPixels, m_depthGrid);

      ApplyOcclusionCamera(landed.camera);
      m_depthGridGeneration++;
      m_depthGridSize           = landed.size;
      m_depthGridBlocksOnScreen = landed.blocksOnScreen;
      m_depthGridSignature      = landed.signature;
      m_depthGridValid          = anyDepth;

      // One line per transition, because an empty grid is silent otherwise: it turns culling off in the frame
      // that reads it, and nothing else in the log would say so.
      if (!anyDepth && !m_loggedEmptyGrid)
      {
        m_loggedEmptyGrid = true;
        TK_LOG("Occlusion culling: the depth grid read came back empty, nothing is culled until it has depths.");
      }
      else if (anyDepth && m_loggedEmptyGrid)
      {
        m_loggedEmptyGrid = false;
        TK_LOG("Occlusion culling: the depth grid has depths again.");
      }
    }
  }

  bool ForwardSceneRenderPath::OcclusionCullingReady()
  {
    if (!OcclusionCullingEnabled())
    {
      m_depthGridValid = false;
      return false;
    }

    Camera* camera          = m_params.Cam.get();
    const uint64 camId      = camera ? camera->GetIdVal() : 0;

    // The test projects into this frame's view, and the distance between that view and the one the grid was
    // reduced from is the screen space drift the warp carries (see WarpDepthGrid). Trusting the grid where it was
    // reduced instead - what this did before the warp - drops what the camera has just revealed, and it was
    // measured to cost no less: the warp runs either way.
    m_occlusionTestViewProj = camera ? camera->GetProjectViewMatrix() : m_occlusionViewProj;
    m_occlusionTestView     = camera ? camera->GetViewMatrix() : m_occlusionView;

    // A camera that just changed gets a frame with no culling, and its streaks start over: the grid in hand was
    // reduced from another view's depths, so it proves nothing about this one. A camera that merely has no grid
    // installed YET is a different case - the startup frame, and every frame a read is still in flight - and it
    // must not invalidate: that marks the very read which is about to bring the grid as discarded, which is a
    // grid that can never arrive.
    if (camId != m_lastFrameCameraId)
    {
      m_lastFrameCameraId = camId;
      InvalidateDepthGrid();
      return false;
    }

    if (!m_depthGridValid || m_depthGridSize.x == 0 || m_depthGridSize.y == 0)
    {
      return false;
    }

    // The grid in hand was reduced in another frame's screen space. Carrying it into this frame's view is what
    // makes it usable again: the depths land where their geometry now is, and the blocks nothing lands on are the
    // regions the old frame cannot speak for. Without a warp there is nothing to test against.
    if (!WarpDepthGrid())
    {
      return false;
    }

    return true;
  }

  DepthGridView ForwardSceneRenderPath::WarpedGridView() const
  {
    DepthGridView grid;

    const size_t cells = size_t(m_depthGridWarpSize.x) * size_t(m_depthGridWarpSize.y);
    if (!m_depthGridValid || cells == 0 || m_depthGridWarped.size() != cells)
    {
      return grid;
    }

    // The view this frame draws with, not the one the grid was reduced with: the grid has been warped into this
    // view, so it is here that the volume and the depths have to meet.
    grid.depth          = m_depthGridWarped.data();
    grid.covered        = m_depthGridCovered.data();
    grid.width          = int(m_depthGridWarpSize.x);
    grid.height         = int(m_depthGridWarpSize.y);
    grid.blocksOnScreen = m_depthGridBlocksOnScreen;
    grid.viewProj       = m_occlusionTestViewProj;
    grid.nearClip       = m_occlusionNear;

    return grid;
  }

  bool ForwardSceneRenderPath::IsOccludedByGrid(const Vec3& boxMin, const Vec3& boxMax, float nearestDepth) const
  {
    return GridTest(WarpedGridView(), boxMin, boxMax, nearestDepth) == GridVerdict::Hidden;
  }

  ForwardSceneRenderPath::GridVerdict ForwardSceneRenderPath::GridTest(const DepthGridView& grid,
                                                                       const Vec3& boxMin,
                                                                       const Vec3& boxMax,
                                                                       float nearestDepth)
  {
    const int gridW = grid.width;
    const int gridH = grid.height;
    if (grid.depth == nullptr || gridW == 0 || gridH == 0)
    {
      return GridVerdict::NoGrid;
    }

    // A volume that starts behind the near plane has nothing in the frame to be compared against.
    if (nearestDepth <= grid.nearClip)
    {
      return GridVerdict::Projection;
    }

    // The depth the occluders have to beat, in the same view space distance the grid holds, with the slack that
    // distance needs (see LinearDepthSlack).
    const float volumeDepth = nearestDepth * (1.0f - LinearDepthSlack);

    float ndcMinX           = 1e30f;
    float ndcMaxX           = -1e30f;
    float ndcMinY           = 1e30f;
    float ndcMaxY           = -1e30f;

    for (int corner = 0; corner < 8; ++corner)
    {
      const Vec3 p((corner & 1) ? boxMax.x : boxMin.x,
                   (corner & 2) ? boxMax.y : boxMin.y,
                   (corner & 4) ? boxMax.z : boxMin.z);

      const Vec4 clip = grid.viewProj * Vec4(p, 1.0f);

      // A corner at or behind the camera has no projection, and the part of the box that is behind
      // the near plane is not what the frame drew. Giving up is the only safe answer.
      if (clip.w <= OcclusionNearEpsilon)
      {
        return GridVerdict::Projection;
      }

      const Vec3 ndc = Vec3(clip) / clip.w;

      ndcMinX        = glm::min(ndcMinX, ndc.x);
      ndcMaxX        = glm::max(ndcMaxX, ndc.x);
      ndcMinY        = glm::min(ndcMinY, ndc.y);
      ndcMaxY        = glm::max(ndcMaxY, ndc.y);
    }

    // Only the part of the footprint that is on screen is tested. Off screen there is no depth to
    // compare against and no pixel of the volume that could be shown, so the overlap is all that has
    // anything to prove; a footprint that is entirely outside is left to the frustum test.
    const float u0 = glm::clamp(ndcMinX * 0.5f + 0.5f, 0.0f, 1.0f);
    const float u1 = glm::clamp(ndcMaxX * 0.5f + 0.5f, 0.0f, 1.0f);
    const float v0 = glm::clamp(ndcMinY * 0.5f + 0.5f, 0.0f, 1.0f);
    const float v1 = glm::clamp(ndcMaxY * 0.5f + 0.5f, 0.0f, 1.0f);

    if (u1 <= u0 || v1 <= v0)
    {
      return GridVerdict::Offscreen;
    }

    // By the screen's own size in blocks and not by the grid's, which counts a block the edge cuts as a whole one:
    // a block is always the same number of pixels, so stretching them all to fit would slide the footprint off them.
    const int gx0  = glm::clamp(int(u0 * grid.blocksOnScreen.x), 0, gridW - 1);
    const int gx1  = glm::clamp(int(u1 * grid.blocksOnScreen.x), 0, gridW - 1);
    const int gy0  = glm::clamp(int(v0 * grid.blocksOnScreen.y), 0, gridH - 1);
    const int gy1  = glm::clamp(int(v1 * grid.blocksOnScreen.y), 0, gridH - 1);

    // The unknown blocks are reported ahead of a depth failure: a footprint that has both would still be kept
    // with the blocks filled, so it is the depth that decides it, and that is what the reason has to say.
    bool uncovered = false;
    for (int y = gy0; y <= gy1; ++y)
    {
      for (int x = gx0; x <= gx1; ++x)
      {
        const size_t idx = size_t(y) * size_t(gridW) + size_t(x);

        // A block no source block landed on is a place the grid says nothing about: whatever was there in the frame it
        // was reduced from has moved out of the way, and this volume may be what is behind it. That is the whole point
        // of the warp - it turns "the old picture disagrees" into "the old picture has no opinion".
        if (grid.covered != nullptr && !grid.covered[idx])
        {
          uncovered = true;
          continue;
        }

        // The cell holds the farthest depth that landed on it, so "in front of the volume" means every contributing
        // surface was nearer than the volume's nearest point.
        if (!(grid.depth[idx] < volumeDepth))
        {
          return GridVerdict::Depth;
        }
      }
    }

    return uncovered ? GridVerdict::Uncovered : GridVerdict::Hidden;
  }

  float ForwardSceneRenderPath::NearestBoxDepth(const BoundingBox& box, const Mat4& view)
  {
    float nearestDepth = std::numeric_limits<float>::max();
    for (int corner = 0; corner < 8; ++corner)
    {
      const Vec3 p((corner & 1) ? box.max.x : box.min.x,
                   (corner & 2) ? box.max.y : box.min.y,
                   (corner & 4) ? box.max.z : box.min.z);

      nearestDepth = glm::min(nearestDepth, -(view * Vec4(p, 1.0f)).z);
    }

    return nearestDepth;
  }

  ForwardSceneRenderPath::GridVerdict ForwardSceneRenderPath::TestBoxAgainstGrid(const BoundingBox& box) const
  {
    // Only the box's own nearest point is used here: unlike a light, whose box encloses a smaller
    // sphere, the box is the volume the caller is asking about.
    return GridTest(WarpedGridView(), box.min, box.max, NearestBoxDepth(box, m_occlusionTestView));
  }

  bool ForwardSceneRenderPath::WarpDepthGrid()
  {
    TK_PROFILE_SCOPE("WarpDepthGrid");

    const int gridW    = int(m_depthGridSize.x);
    const int gridH    = int(m_depthGridSize.y);
    const size_t count = size_t(gridW) * size_t(gridH);
    if (!m_depthGridValid || count == 0 || m_depthGrid.size() != count)
    {
      return false;
    }

    // The warp depends on the grid and on the view it is carried into, so a scene that stands still - the common
    // case, and the one where culling earns the most - pays nothing after the first frame.
    if (WarpedDepthGridReady())
    {
      return true;
    }

    m_depthGridWarpViewProj   = m_occlusionTestViewProj;
    m_depthGridWarpGeneration = m_depthGridGeneration;

    // The warp keeps the grid's own resolution. A coarser target would write one cell for a 2x2 block, and the
    // splat already has to cover every cell a block's quad touches: shrinking it would only move the holes the
    // warp exists to avoid.
    m_depthGridWarpSize       = m_depthGridSize;
    m_depthGridWarped.assign(count, 0.0f);
    m_depthGridCovered.assign(count, 1);

    const DepthDecoder decoder(m_occlusionProjection);
    const float* depths = m_depthGrid.data();
    float* warped       = m_depthGridWarped.data();

    if (m_occlusionTestView == m_occlusionView && m_occlusionTestViewProj == m_occlusionViewProj)
    {
      // The view the grid was reduced in. Every block is in its own cell already, only its depth has to be decoded.
      for (size_t i = 0; i < count; ++i)
      {
        warped[i] = decoder.Distance(depths[i]);
      }

      return true;
    }

    m_depthGridWarpArea.assign(count, 0.0f);
    float* area               = m_depthGridWarpArea.data();

    // Everything the loop needs is folded once. A corner of a block at ndc (x, y) and at the distance d along the view
    // axis the grid was reduced with is d * (x / P[0][0], y / P[1][1], -1) in that view. In the clip space of the view
    // being culled, and divided by d - which the perspective division does not notice - it is
    //
    //   origin / d + forward + right * x + up * y
    //
    // with both transforms already in the four vectors. They hold the cell coordinates of the warped grid instead of
    // clip x and y, so the perspective division lands on the cells, and w: a perspective projection writes the view
    // distance there, so the depth comes for free and z has nothing to add.
    const Vec2 blocksOnScreen = m_depthGridBlocksOnScreen;
    const Mat4 gridToClip     = m_occlusionTestViewProj * glm::inverse(m_occlusionView);
    const auto clipToCells    = [&blocksOnScreen](const Vec4& clip) -> Vec3
    { return Vec3((clip.x + clip.w) * 0.5f * blocksOnScreen.x, (clip.y + clip.w) * 0.5f * blocksOnScreen.y, clip.w); };
    const Vec3 right   = clipToCells(gridToClip[0]) / m_occlusionProjection[0][0];
    const Vec3 up      = clipToCells(gridToClip[1]) / m_occlusionProjection[1][1];
    const Vec3 forward = -clipToCells(gridToClip[2]);
    const Vec3 origin  = clipToCells(gridToClip[3]);

    // Ndc of the edge in front of a column or a row of blocks. The one behind the last is the edge of the screen,
    // which can cut that block short.
    const auto edgeNdc = [](int index, float blockCount) -> float
    { return glm::min(float(index) / blockCount * 2.0f - 1.0f, 1.0f); };

    // One thread on purpose. Handing the blocks to the frame pool did not make a frame shorter on the reference
    // phone, and it cost 15 ms of processor time a frame over all cores. The loop is written out in single floats for
    // the same reason: it runs for every block of the screen, in the editor's debug build as well.
    for (int y = 0; y < gridH; ++y)
    {
      const Vec3 rowRays[2] = {forward + up * edgeNdc(y, blocksOnScreen.y),
                               forward + up * edgeNdc(y + 1, blocksOnScreen.y)};
      Vec3 nextColumn       = right * edgeNdc(0, blocksOnScreen.x);

      for (int x = 0; x < gridW; ++x)
      {
        const Vec3 columnRays[2]    = {nextColumn, right * edgeNdc(x + 1, blocksOnScreen.x)};
        nextColumn                  = columnRays[1];

        const float inverseDistance = decoder.InverseDistance(depths[size_t(y) * size_t(gridW) + size_t(x)]);
        const float originX         = origin.x * inverseDistance;
        const float originY         = origin.y * inverseDistance;
        const float originW         = origin.z * inverseDistance;

        // The block is a square in the frame it was reduced from, so it is splatted as the quad its four corners
        // make in the view being culled, all at the block's farthest depth. Adjacent blocks share an edge, so
        // their quads tile the surface and no cell is left between two block centres - which a point per block
        // did whenever the grid stretched.
        float minX                  = std::numeric_limits<float>::max();
        float minY                  = minX;
        float minW                  = minX;
        float maxX                  = -minX;
        float maxY                  = -minX;
        float maxW                  = -minX;
        for (int corner = 0; corner < 4; ++corner)
        {
          const Vec3& rowRay    = rowRays[corner >> 1];
          const Vec3& columnRay = columnRays[corner & 1];

          const float w         = originW + rowRay.z + columnRay.z;
          const float inverseW  = 1.0f / w;
          const float cellX     = (originX + rowRay.x + columnRay.x) * inverseW;
          const float cellY     = (originY + rowRay.y + columnRay.y) * inverseW;

          minX                  = glm::min(minX, cellX);
          maxX                  = glm::max(maxX, cellX);
          minY                  = glm::min(minY, cellY);
          maxY                  = glm::max(maxY, cellY);
          minW                  = glm::min(minW, w);
          maxW                  = glm::max(maxW, w);
        }

        // A corner behind the camera being culled leaves the quad without a projection. The block then stays
        // unknown rather than being splatted from a part of it.
        if (minW <= OcclusionNearEpsilon * inverseDistance)
        {
          continue;
        }

        minX = glm::max(minX, 0.0f);
        minY = glm::max(minY, 0.0f);
        maxX = glm::min(maxX, blocksOnScreen.x);
        maxY = glm::min(maxY, blocksOnScreen.y);
        if (maxX <= minX || maxY <= minY)
        {
          // Off screen in the view being culled.
          continue;
        }

        // The farthest corner is the reading that can only make culling more careful.
        const float distance = maxW / inverseDistance;

        // A quad edge that lands on a cell boundary comes out of the projection a rounding error past it, and the
        // neighbouring cell then gets this block's depth as well. Farthest wins, so every silhouette spread its far
        // side one cell outwards and the meshes right behind an edge were kept: 16 of 1626 hidden meshes on a still
        // city view. The edges are pulled in by WarpRectEdgeTolerance, a thousandth of a cell and far below a pixel,
        // so a cell the quad really reaches into is still written.
        const int firstX     = int(minX + WarpRectEdgeTolerance);
        const int firstY     = int(minY + WarpRectEdgeTolerance);
        const int lastX      = int(maxX - WarpRectEdgeTolerance);
        const int lastY      = int(maxY - WarpRectEdgeTolerance);

        float bottom         = minY;
        for (int cellY = firstY; cellY <= lastY; ++cellY)
        {
          const float top    = glm::min(maxY, float(cellY + 1));
          const float height = top - bottom;
          bottom             = top;

          float* warpedRow   = warped + size_t(cellY) * size_t(gridW);
          float* areaRow     = area + size_t(cellY) * size_t(gridW);
          float left         = minX;
          for (int cellX = firstX; cellX <= lastX; ++cellX)
          {
            const float nextLeft  = glm::min(maxX, float(cellX + 1));

            // Farthest wins: a block is only proven in front of a volume when it is nearer than the volume's nearest
            // point, so the farthest depth that lands on a cell is the reading that can only make culling more
            // careful.
            warpedRow[cellX]      = glm::max(warpedRow[cellX], distance);
            areaRow[cellX]       += (nextLeft - left) * height;
            left                  = nextLeft;
          }
        }
      }
    }

    // A cell the blocks only reached into is not known. Behind the rest of it is whatever the old frame did not see,
    // and dropping a volume on the word of the covered part leaves a hole where it shows through the other.
    uint8* covered = m_depthGridCovered.data();
    for (int y = 0; y < gridH; ++y)
    {
      const float height = glm::min(blocksOnScreen.y - float(y), 1.0f);
      for (int x = 0; x < gridW; ++x)
      {
        const float width = glm::min(blocksOnScreen.x - float(x), 1.0f);
        const size_t cell = size_t(y) * size_t(gridW) + size_t(x);
        covered[cell]     = area[cell] >= width * height * DepthGridMinCoverage ? 1 : 0;
      }
    }

    // Nothing is filled here from the neighbours on purpose. The rectangle a block splats is its own projected
    // quad, so every cell it writes is a direction the block's surface covers; a cell the blocks do not cover stays
    // unknown, and a volume that lands on one is drawn. Closing such a cell from the nearest covered neighbours
    // was measured twice and brought the thin occluder artifact back: a fill invents coverage the grid never had.
    return true;
  }

  void ForwardSceneRenderPath::ResetEntityOcclusionStreaks() { m_entityOcclusionStreak.clear(); }

  void ForwardSceneRenderPath::CullOccludedLights(LightRawPtrArray& lights)
  {
    if (!OcclusionCullingReady())
    {
      return;
    }

    Camera* camera        = m_params.Cam.get();
    const uint64 camId    = camera ? camera->GetIdVal() : 0;

    int culled            = 0;
    const int totalLights = (int) lights.size();

    LightRawPtrArray kept;
    kept.reserve(lights.size());

    std::vector<uint64> seenIds;
    seenIds.reserve(lights.size());

    for (Light* light : lights)
    {
      if (light->GetLightType() == Light::LightType::Directional)
      {
        kept.push_back(light);
        continue;
      }

      const Vec3 centre        = light->m_node->GetTranslation(TransformationSpace::TS_WORLD);
      const float radius       = light->AffectDistance();

      // The light's volume as a world box, projected to find the blocks it can reach on screen. A box is
      // a superset of the sphere the light really occupies, so the footprint it produces can only be too
      // large - never too small.
      const Vec3 boxMin        = centre - Vec3(radius);
      const Vec3 boxMax        = centre + Vec3(radius);

      // The nearest point of the volume itself, and not of its box. A box's nearest corner sits a radius
      // times the square root of three from the centre - well over a radius nearer the camera than the
      // sphere it encloses - and a light that looked that much deeper had the geometry standing in front
      // of it fail to count, which is exactly a light that stays lit when it should not.
      // The nearest point is measured in the view being culled, the same one the warped grid and the footprint use:
      // the grid's own view would put the light's depth in different units the moment the camera moved.
      const float centreDepth  = -(m_occlusionTestView * Vec4(centre, 1.0f)).z;

      const float nearestDepth = centreDepth - radius;
      const bool occluded      = IsOccludedByGrid(boxMin, boxMax, nearestDepth);

      const uint64 lightId     = light->GetIdVal();
      seenIds.push_back(lightId);

      int& streak = m_lightOcclusionStreak[lightId];
      if (occluded)
      {
        streak++;
      }
      else
      {
        streak = 0;
      }

      if (streak >= OcclusionStreakToCull)
      {
        culled++;
        continue;
      }

      kept.push_back(light);
    }

    lights.swap(kept);

    // A light removed from the scene would otherwise keep its counter for the life of the process.
    if (m_lightOcclusionStreak.size() > seenIds.size())
    {
      for (auto itr = m_lightOcclusionStreak.begin(); itr != m_lightOcclusionStreak.end();)
      {
        if (std::find(seenIds.begin(), seenIds.end(), itr->first) == seenIds.end())
        {
          itr = m_lightOcclusionStreak.erase(itr);
        }
        else
        {
          ++itr;
        }
      }
    }

    Stats::AddStat(FrameStatType::DepthGridCulledLight, (uint64) culled);

    // Reported when the decision changes rather than every frame: a camera that holds still has nothing
    // new to say, and one that moves would bury the rest of the log.
    if (culled != m_loggedCullCount || camId != m_loggedCullCameraId)
    {
      m_loggedCullCount    = culled;
      m_loggedCullCameraId = camId;

      TK_LOG("Occlusion culling: camera '%s' dropped %d of %d local lights.",
             camera ? camera->GetNameVal().c_str() : "?",
             culled,
             totalLights);
    }
  }

  void ForwardSceneRenderPath::CullOccludedEntities(EntityRawPtrArray& entities)
  {
    // The audit needs the candidates of every frame, the ones without a grid in hand as well: those are the frames
    // that lose the most, and skipping them would make the culler look better than it is.
    const bool ready           = OcclusionCullingReady();
    const bool audit           = OcclusionDebug().audit && OcclusionCullingEnabled();
    m_occlusionCandidatesFresh = false;
    if (!ready && !audit)
    {
      return;
    }

    const int totalEntities = (int) entities.size();

    // Pass one, on this thread: the decisions that are about an entity rather than about the grid. Reading
    // the bounding box belongs here and not in the test below, because GetBoundingBox can rebuild an
    // entity's spatial caches and the test has to stay a pure read of the grid and the stored camera.
    m_occlusionCandidates.clear();

    for (uint i = 0; i < (uint) entities.size(); ++i)
    {
      Entity* ntt = entities[i];
      if (ntt == nullptr)
      {
        continue;
      }

      // The editor's grid is a helper drawn over the scene, not something the scene's depths describe.
      if (m_params.grid != nullptr && ntt == m_params.grid.get())
      {
        continue;
      }

      const auto slotItr = m_jobRanges.find(ntt);
      if (slotItr == m_jobRanges.end() || !ntt->IsVisible())
      {
        // Nothing cached to test against, or nothing this frame draws anyway.
        continue;
      }

      // A skinned mesh deforms and an animated one can be driven without the entity moving, so the box
      // the test projects is not the geometry that would be drawn.
      if (m_animatedJobEntities.find(ntt) != m_animatedJobEntities.end())
      {
        m_entityOcclusionStreak.erase(ntt);
        continue;
      }

      // A shader material can place its vertices wherever its own code says, so neither is its box the
      // geometry on screen. The default and the PBR materials are the ones this test is sound for.
      const JobSlot& slot = slotItr->second;
      bool customShaded   = false;
      for (uint job = slot.begin; job < slot.end && !customShaded; ++job)
      {
        Material* material = m_cachedJobs[job].Material;
        customShaded       = material == nullptr || material->IsShaderMaterial();
      }

      const BoundingBox& box = ntt->GetBoundingBox(true);
      if (customShaded || !box.IsValid())
      {
        m_entityOcclusionStreak.erase(ntt);
        continue;
      }

      OcclusionCandidate candidate;
      candidate.entity = ntt;
      candidate.box    = box;
      candidate.index  = i;
      m_occlusionCandidates.push_back(candidate);
    }

    m_occlusionCandidatesFresh = true;
    if (!ready)
    {
      // Audited only: nothing is tested and nothing changes, the candidates keep their NoGrid verdict.
      return;
    }

    // Pass two, on the frame pool: the grid test itself. It only reads - the grid, its size, the units it is
    // in, the stored view and projection - and each candidate owns its own verdict, so the pool needs no
    // lock and the result does not depend on how the work was split.
    {
      TK_PROFILE_SCOPE("CullOccludedEntities: grid test");

      using poolstl::iota_iter;
      std::for_each(
          TKExecByConditional(m_occlusionCandidates.size() > OcclusionParallelThreshold, WorkerManager::FramePool),
          iota_iter<size_t>(0),
          iota_iter<size_t>(m_occlusionCandidates.size()),
          [&](size_t i)
          {
            OcclusionCandidate& candidate = m_occlusionCandidates[i];
            candidate.verdict             = TestBoxAgainstGrid(candidate.box);
          });
    }

    // Pass three, back on this thread: the bookkeeping, in the order the entities came in. The streak is a
    // shared map and the kept list has to keep the frame's original ordering, which is why neither moved
    // into the parallel part.
    EntityRawPtrArray kept;
    kept.reserve(entities.size());

    size_t candidateIdx = 0;
    int culled          = 0;
    int hidden          = 0;

    for (uint i = 0; i < (uint) entities.size(); ++i)
    {
      Entity* ntt = entities[i];

      if (candidateIdx >= m_occlusionCandidates.size() || m_occlusionCandidates[candidateIdx].index != i)
      {
        // Skipped above, and a skipped entity is one this frame still draws.
        kept.push_back(ntt);
        continue;
      }

      OcclusionCandidate& candidate = m_occlusionCandidates[candidateIdx++];

      if (candidate.verdict != GridVerdict::Hidden)
      {
        // Kept either way, but only a depth that is not nearer is evidence that the mesh is in front. An unknown
        // cell or a corner behind the near plane is the grid having no opinion, and it keeps the streak where it
        // was instead of starting it over: a moving camera puts a strip of unknown cells under a mesh for a frame
        // and takes it away the next, and resetting on that kept such meshes from ever reaching the streak.
        const bool noOpinion =
            candidate.verdict == GridVerdict::Uncovered || candidate.verdict == GridVerdict::Projection;
        if (!noOpinion)
        {
          m_entityOcclusionStreak.erase(ntt);
        }
        kept.push_back(ntt);
        continue;
      }

      hidden++;

      // The grid is a frame behind, so a single frame that looks hidden is not enough to take a mesh out of
      // the frame. Only a volume that kept its whole footprint behind the drawn depths for
      // OcclusionStreakToCull frames in a row is dropped.
      if (++m_entityOcclusionStreak[ntt] >= OcclusionStreakToCull)
      {
        candidate.dropped = true;
        culled++;
        continue;
      }

      kept.push_back(ntt);
    }

    entities.swap(kept);

    Stats::AddStat(FrameStatType::DepthGridCulledEntity, (uint64) culled);

    if (culled != m_loggedCulledEntityCount)
    {
      m_loggedCulledEntityCount = culled;

      TK_LOG("Occlusion culling: %d of %d visible entities found hidden, %d of them dropped.",
             hidden,
             totalEntities,
             culled);
    }
  }

  ForwardSceneRenderPath::OcclusionDebugSettings& ForwardSceneRenderPath::OcclusionDebug()
  {
    // Plain values only, so a process lifetime static holds nothing the engine has to release.
    static OcclusionDebugSettings settings;
    return settings;
  }

  void ForwardSceneRenderPath::AuditOcclusion(Renderer* renderer)
  {
    OcclusionDebugSettings& debug = OcclusionDebug();
    if (!debug.audit || !m_occlusionCandidatesFresh)
    {
      return;
    }
    m_occlusionCandidatesFresh = false;

    TK_PROFILE_SCOPE("AuditOcclusion");

    Camera* camera = m_params.Cam.get();
    if (camera == nullptr)
    {
      return;
    }

    if (!debug.auditCompare)
    {
      OcclusionAuditResult result;
      result.frame      = debug.lastAudit.frame + 1;
      result.candidates = (int) m_occlusionCandidates.size();
      result.hidden     = -1;
      result.gridAge    = m_depthGridValid ? (int) (m_frameIndex - m_occlusionFrame) : -1;
      for (const OcclusionCandidate& candidate : m_occlusionCandidates)
      {
        result.dropped += candidate.dropped ? 1 : 0;
      }
      debug.lastAudit = result;
      return;
    }

    // The same depth the next frame's grid will be reduced from, reduced the same way, but read now and in the view
    // that drew it: the grid the culler would have had with no latency at all. Whatever that grid proves hidden is
    // what a perfect version of this culler drops, at this block size.
    FramebufferPtr depthSource = m_forwardRenderPass && m_forwardRenderPass->m_params.FrameBuffer
                                     ? m_forwardRenderPass->m_params.FrameBuffer
                                     : m_params.MainFramebuffer;

    TexturePtr depthBuffer     = depthSource ? depthSource->GetDepthTexture() : nullptr;
    if (depthBuffer == nullptr || depthBuffer->m_width == 0 || depthBuffer->m_height == 0)
    {
      return;
    }

    if (depthBuffer->IsMultiSampled())
    {
      depthBuffer = ResolveDepthBuffer(renderer, depthSource.get(), depthBuffer);
      if (depthBuffer == nullptr)
      {
        return;
      }
    }

    const int gridW = BlocksToCover(depthBuffer->m_width, DepthGridBlockSize);
    const int gridH = BlocksToCover(depthBuffer->m_height, DepthGridBlockSize);

    PrepareDepthGridTarget(m_auditRt, m_auditFb, UVec2(gridW, gridH), "OcclusionAudit");
    ReduceDepth(renderer, depthBuffer, m_auditFb);

    m_auditPixels.resize(size_t(gridW) * size_t(gridH) * DepthGridTexelBytes);
    renderer->GetBackend()->ReadPixels(m_auditFb.get(),
                                       0,
                                       0,
                                       gridW,
                                       gridH,
                                       GraphicTypes::FormatRGBA,
                                       GraphicTypes::TypeUnsignedByte,
                                       m_auditPixels.data());
    m_depthGridQuads[DepthGridLevelCount - 1]->PostRender();

    // Into view space distance, the unit the grid test compares in, the same way the warp decodes it.
    UnpackDepthGrid(m_auditPixels, m_auditDepth);
    const DepthDecoder decoder(camera->GetProjectionMatrix());
    for (float& depth : m_auditDepth)
    {
      depth = decoder.Distance(depth);
    }

    DepthGridView grid;
    grid.depth          = m_auditDepth.data();
    grid.width          = gridW;
    grid.height         = gridH;
    grid.blocksOnScreen = Vec2(depthBuffer->m_width, depthBuffer->m_height) / float(DepthGridBlockSize);
    grid.viewProj       = camera->GetProjectViewMatrix();
    grid.nearClip       = camera->Near();

    const Mat4 view     = camera->GetViewMatrix();

    OcclusionAuditResult result;
    result.frame      = debug.lastAudit.frame + 1;
    result.candidates = (int) m_occlusionCandidates.size();
    result.gridAge    = m_depthGridValid ? (int) (m_frameIndex - m_occlusionFrame) : -1;

    // Where the unknown cells of the warped grid are: a flood from the screen border over unknown cells finds the
    // strip the old frame never saw, and whatever unknown is left is enclosed by known cells.
    const int warpW   = int(m_depthGridWarpSize.x);
    const int warpH   = int(m_depthGridWarpSize.y);
    if (m_depthGridValid && warpW > 0 && warpH > 0 && m_depthGridCovered.size() == size_t(warpW) * size_t(warpH))
    {
      const size_t cells = size_t(warpW) * size_t(warpH);
      std::vector<uint8> reached(cells, 0);
      m_auditFlood.clear();

      const auto seed = [&](int x, int y)
      {
        const size_t idx = size_t(y) * size_t(warpW) + size_t(x);
        if (!m_depthGridCovered[idx] && !reached[idx])
        {
          reached[idx] = 1;
          m_auditFlood.push_back((int) idx);
        }
      };

      for (int x = 0; x < warpW; ++x)
      {
        seed(x, 0);
        seed(x, warpH - 1);
      }
      for (int y = 0; y < warpH; ++y)
      {
        seed(0, y);
        seed(warpW - 1, y);
      }

      while (!m_auditFlood.empty())
      {
        const int idx = m_auditFlood.back();
        m_auditFlood.pop_back();
        const int x = idx % warpW;
        const int y = idx / warpW;
        if (x > 0)
        {
          seed(x - 1, y);
        }
        if (x + 1 < warpW)
        {
          seed(x + 1, y);
        }
        if (y > 0)
        {
          seed(x, y - 1);
        }
        if (y + 1 < warpH)
        {
          seed(x, y + 1);
        }
      }

      result.cells = (int) cells;
      for (size_t i = 0; i < cells; ++i)
      {
        if (!m_depthGridCovered[i])
        {
          (reached[i] ? result.holeCellsEdge : result.holeCellsInner)++;
        }
      }
    }

    for (const OcclusionCandidate& candidate : m_occlusionCandidates)
    {
      const float nearest  = NearestBoxDepth(candidate.box, view);
      const bool hidden    = GridTest(grid, candidate.box.min, candidate.box.max, nearest) == GridVerdict::Hidden;

      result.hidden       += hidden ? 1 : 0;
      result.dropped      += candidate.dropped ? 1 : 0;

      if (candidate.dropped)
      {
        if (!hidden)
        {
          result.falseDrops++;
          if (candidate.entity != nullptr)
          {
            const size_t used = strlen(result.falseNames);
            if (used + 2 < sizeof(result.falseNames))
            {
              snprintf(result.falseNames + used,
                       sizeof(result.falseNames) - used,
                       "%s%s",
                       used > 0 ? " " : "",
                       candidate.entity->GetNameVal().c_str());
            }
          }
        }
        continue;
      }

      if (!hidden)
      {
        continue;
      }

      switch (candidate.verdict)
      {
        case GridVerdict::Hidden:
          result.missStreak++;
          break;
        case GridVerdict::Uncovered:
          result.missUncovered++;
          break;
        case GridVerdict::Depth:
        case GridVerdict::Offscreen:
          result.missDepth++;
          break;
        case GridVerdict::Projection:
          result.missProjection++;
          break;
        case GridVerdict::NoGrid:
          result.missNoGrid++;
          break;
      }
    }

    debug.lastAudit = result;
  }

  void ForwardSceneRenderPath::PreRender(Renderer* renderer)
  {
    TK_PROFILE_FUNCTION();

    RenderPath::PreRender(renderer);

    // Before the frame culls: a read started a frame ago is polled here, so the depths it carried are in hand
    // for the culling below instead of arriving after it.
    ConsumeDepthGridReads(renderer);

    // Apply multi-sample resolve if needed.
    //
    // This has to stay above SetPassParams, which is where the frame's color target is handed to the post
    // chain. A reconstruction drops the resolve target's color attachment and builds a new one, so a pointer
    // taken from it before the reconstruction keeps the previous frame's render target, an orphan of the old
    // size that nothing writes this frame: the reflections copied and sized from it, the depth of field and
    // the tone curve followed its framebuffer, and the path reported it as the frame's output - which made a
    // host that copies that output into the viewport's buffer hand CopyTexture two textures of different
    // sizes on the frame of a resize. The size the post chain sees is therefore settled before it looks.
    m_forwardRenderPass->m_params.resolveFrameBuffer = nullptr;
    if (m_params.MainFramebuffer != nullptr && m_params.MainFramebuffer->IsMultiSampled())
    {
      using Attachment             = Framebuffer::Attachment;

      FramebufferSettings settings = m_params.MainFramebuffer->GetSettings();
      settings.msaaCount           = MsaaSampleCount::x0;

      m_resolvedFramebuffer->ReconstructIfNeeded(settings);

      // A reconstructed framebuffer comes back without a color attachment: the resolve used to create one
      // lazily, on the frame it first resolved into it. That is one frame too late for the pointers taken
      // below, which is the stale size this block exists to avoid. Sizing it here keeps every one of them
      // valid for the whole frame, on a resize frame as well.
      RenderTargetPtr mainRt     = m_params.MainFramebuffer->GetColorAttachment(Attachment::ColorAttachment0);
      RenderTargetPtr resolvedRt = m_resolvedFramebuffer->GetColorAttachment(Attachment::ColorAttachment0);
      if (renderer->GetBackend()->UsesMultisampledRenderToTexture())
      {
        // The driver has resolved the frame into its texture by the time the forward pass ends. The post chain goes on
        // in that texture, a copy of it would only cost a full screen pass.
        if (mainRt != nullptr && mainRt != resolvedRt)
        {
          m_resolvedFramebuffer->SetColorAttachment(Attachment::ColorAttachment0, mainRt);
        }
      }
      else if (resolvedRt == nullptr)
      {
        if (mainRt != nullptr)
        {
          // The resolved frame carries the color of the multisampled one it comes from, in the same format
          // and without the samples - the same target the backend would have created for the resolve.
          TextureSettings resolvedSettings = mainRt->Settings();
          resolvedSettings.msaaCount       = MsaaSampleCount::x0;

          resolvedRt                       = MakeNewPtr<RenderTarget>();
          resolvedRt->ReconstructIfNeeded(settings.width, settings.height, &resolvedSettings);

          m_resolvedFramebuffer->SetColorAttachment(Attachment::ColorAttachment0, resolvedRt);
        }
      }

      m_forwardRenderPass->m_params.resolveFrameBuffer = m_resolvedFramebuffer;
    }

    SetPassParams(renderer);

    // Init / ReInit forward pre process.
    if (RequiresForwardPreProcessPass())
    {
      FramebufferSettings settings                     = m_params.MainFramebuffer->GetSettings();

      // Screen space reflections read the normal and depth target at full resolution and keep it; the
      // other two consumers, ambient occlusion and depth of field, work at half resolution anyway, so
      // the target costs a quarter of the fragments for the same picture.
      m_forwardPreProcessPass->m_params.HalfResolution = PreProcessHalfResolution();
      if (m_forwardPreProcessPass->m_params.HalfResolution)
      {
        settings.width  = glm::max(1, settings.width / 2);
        settings.height = glm::max(1, settings.height / 2);
      }

      // A backend that resolves a multisampled render to texture keeps the g buffer off the frame's depth
      // attachment: two framebuffers writing that one attachment is what makes the frame alternate on
      // Mali, see ForwardPreProcessPass::InitBuffers.
      const bool shareDepth = !renderer->GetBackend()->UsesMultisampledRenderToTexture();
      m_forwardPreProcessPass->InitBuffers(settings.width, settings.height, settings.msaaCount, shareDepth);
    }

    // Whoever draws into the frame first clears it, the sky or else the forward pass. A pre process pass that shares
    // the frame's depth has cleared and filled it by then, and the frame tests against what it drew. The frame has no
    // clear of its own ahead of that: to a tile based gpu it is one more pass, whose attachments are stored only to be
    // loaded again by the next one.
    const bool depthDrawn            = RequiresForwardPreProcessPass() && m_forwardPreProcessPass->SharesFrameDepth();
    const GraphicBitFields clearBits = depthDrawn ? GraphicBitFields::ColorBits : GraphicBitFields::AllBits;
    if (m_drawSky)
    {
      m_skyPass->m_params.clearBuffer = clearBits;
    }
    else
    {
      m_forwardRenderPass->m_params.clearBuffer = clearBits;
    }
  }

  void ForwardSceneRenderPath::PostRender(Renderer* renderer)
  {
    TK_PROFILE_FUNCTION();

    RenderPath::PostRender(renderer);
  }

  void ForwardSceneRenderPath::SetPassParams(Renderer* renderer)
  {
    TK_PROFILE_FUNCTION();

    Frustum frustum;
    EntityRawPtrArray entities;
    {
      TK_PROFILE_SCOPE("SetPassParams: cull");
      frustum  = ExtractFrustum(m_params.Cam->GetProjectViewMatrix(), false);
      entities = m_params.Scene->m_aabbTree.VolumeQuery(frustum);
    }

    if (m_params.grid != nullptr)
    {
      entities.push_back(m_params.grid.get());
    }

    LightRawPtrArray lights;
    if (m_params.overrideLights.empty())
    {
      // Select non culled scene lights.
      MoveByType(entities, lights);

      // A light that is being edited belongs in the frame even when the camera does not see it. The
      // list above is what the camera frustum returned, so a light edited off screen never reached the
      // GPU: its cache entry was never packed, and the new value only appeared once something else
      // happened to bring the light into view.
      for (Light* light : m_params.Scene->GetLights())
      {
        if (light != nullptr && light->IsCacheItemDirty() &&
            std::find(lights.begin(), lights.end(), light) == lights.end())
        {
          lights.push_back(light);
        }
      }

      // Collect directional lights.
      const LightRawPtrArray& directionalLights = m_params.Scene->GetDirectionalLights();
      renderer->SetDirectionalLights(directionalLights);
      m_forwardRenderPass->m_params.activeDirectionalLightCount = (int) directionalLights.size();
      for (Light* light : directionalLights)
      {
        lights.push_back(light);
      }

      // At this point directional lights may be added twice, due to ones coming from frustum cull.
      auto dirLightEndItr =
          std::partition(lights.begin(),
                         lights.end(),
                         [](Light* light) -> bool { return light->GetLightType() == Light::LightType::Directional; });

      // Make sure there is no duplicate for directionals.
      RemoveDuplicates(lights, lights.begin(), dirLightEndItr);
    }
    else
    {
      // or use override lights.
      for (LightPtr light : m_params.overrideLights)
      {
        lights.push_back(light.get());
      }

      LightRawPtrArray directionalLights                        = ToRawPtrArray(m_params.overrideLights);
      m_forwardRenderPass->m_params.activeDirectionalLightCount = (int) directionalLights.size();
      renderer->SetDirectionalLights(directionalLights);
    }

    int dirEndIndx = RenderJobProcessor::PreSortLights(lights);

    // Directional lights keep the front, everything else is ordered by id. The atlas hands out slots
    // in list order, so a list whose order comes out of the threaded scene query differently on two
    // frames makes the shadows jump between slots. The id order is stable for the lifetime of the
    // session, which is all the atlas needs.
    std::sort(lights.begin() + dirEndIndx,
              lights.end(),
              [](Light* a, Light* b) -> bool { return a->GetIdVal() < b->GetIdVal(); });

    // Lights the depth grid proves are behind what is already drawn: dropped from the frame entirely, so
    // the shadow pass neither gives them an atlas slot nor renders a map for them.
    CullOccludedLights(lights);

    // An edited light is packed for the GPU here, before the passes, instead of waiting for a draw
    // that happens to use it. The light buffers used to be refreshed only from the per draw path, so a
    // light edited while nothing it reaches was on screen kept the old value in the GPU buffer, and
    // coming into view did not correct it.
    renderer->UploadDirtyLights(lights);

    // A different set of lights means the assignment the objects carry was built from a list that no
    // longer exists. The editor switching between its own lights and the scene ones is the case that
    // shows it: every object keeps the list it was given in the other mode, so no light reaches it
    // until something unrelated happens to invalidate it.
    uint64 lightSetSignature = 1469598103934665603ull;
    for (Light* light : lights)
    {
      lightSetSignature = (lightSetSignature ^ uint64(reinterpret_cast<uintptr_t>(light))) * 1099511628211ull;
    }

    const bool lightSetChanged                       = lightSetSignature != m_lightSetSignature;
    m_lightSetSignature                              = lightSetSignature;

    const EnvironmentComponentPtrArray& environments = m_params.Scene->GetEnvironmentVolumes();

    {
      TK_PROFILE_SCOPE("SetPassParams: create jobs");

      // Only structural changes rebuild the cache. Light assignment is not part of it: which lights
      // reach an object depends on where the lights are, so it is recomputed when they move below.
      //
      // A replaced material counts as structural even though the scene itself barely changed: a cached
      // job carries the material pointer it was built with, so without folding the mesh material revision
      // in, the substituted material shows in the editor while the objects keep drawing the old one.
      const uint64 version  = TKMixHash(m_params.Scene->GetCacheVersion(), Material::GetAssignmentRevision());
      const bool rebuild    = version != m_jobCacheVersion;

      const auto rebuildAll = [&]()
      {
        TK_PROFILE_SCOPE("SetPassParams: rebuild jobs");

        // Built from every drawable entity, not from the visible ones: the camera only decides
        // which of these survive the filter below, so the list can outlive a camera move. It has
        // to outlive visibility too, because visibility is not part of the cache key: building
        // only the visible entities left an entity that was hidden at that moment without a range,
        // and making it visible again asked for jobs the cache never made, so it drew nothing until
        // something else forced a rebuild - an object staying invisible for no reason on screen.
        EntityRawPtrArray allEntities = ToEntityRawPtrArray(m_params.Scene->GetEntities());
        m_cachedJobs.clear();
        RenderJobProcessor::CreateRenderJobs(m_cachedJobs, allEntities, true, dirEndIndx, lights, environments);

        m_jobCacheVersion = version;

        // Entity to job range, so a frame only has to walk the entities the AABB tree reports
        // instead of testing every cached job against the frustum.
        m_jobRanges.clear();
        for (uint i = 0; i < (uint) m_cachedJobs.size();)
        {
          const Entity* owner = m_cachedJobs[i].Entity;
          uint end            = i + 1;
          while (end < (uint) m_cachedJobs.size() && m_cachedJobs[end].Entity == owner)
          {
            end++;
          }

          if (owner != nullptr)
          {
            m_jobRanges[owner] = {owner->GetSpatialGeneration(), owner->GetLightAssignmentGeneration(), i, end};
          }
          i = end;
        }

        // A skinned mesh deforms without its entity moving, and an animated one can be driven
        // without a spatial invalidation, so neither is something the two counters can see. They are
        // listed here and their ranges are rebuilt every frame, which keeps the cache useful for the
        // static surroundings of an animated character instead of turning it off for the whole scene.
        m_animatedJobEntities.clear();
        for (const RenderJob& job : m_cachedJobs)
        {
          if (job.Mesh->IsSkinned() || job.animData.currentAnimation != nullptr)
          {
            if (job.Entity != nullptr)
            {
              m_animatedJobEntities.insert(job.Entity);
            }
          }
        }
      };

      if (rebuild)
      {
        rebuildAll();
      }
      else
      {
        // The scene is unchanged structurally, but individual entities may have moved. Only their
        // job ranges are rebuilt, which is what keeps a scene with a few animated objects cached.
        m_dirtyEntities.clear();
        m_lightDirtyEntities.clear();
        for (const auto& [entity, slot] : m_jobRanges)
        {
          if (entity->GetSpatialGeneration() != slot.generation ||
              m_animatedJobEntities.find(entity) != m_animatedJobEntities.end())
          {
            m_dirtyEntities.push_back(const_cast<Entity*>(entity));
          }
          else if (lightSetChanged || entity->GetLightAssignmentGeneration() != slot.lightGeneration)
          {
            // A light moved over it, or the whole light set changed under it: its own transform and
            // mesh did not change, so only the light list of its jobs is refreshed.
            m_lightDirtyEntities.push_back(const_cast<Entity*>(entity));
          }
        }

        for (Entity* entity : m_lightDirtyEntities)
        {
          const auto slotItr = m_jobRanges.find(entity);
          if (slotItr == m_jobRanges.end() || slotItr->second.begin >= m_cachedJobs.size())
          {
            continue;
          }

          JobSlot& slot       = slotItr->second;
          RenderJob& firstJob = m_cachedJobs[slot.begin];
          firstJob.lights.clear();
          RenderJobProcessor::AssignLight(firstJob, lights, dirEndIndx);
          for (uint sub = slot.begin + 1; sub < slot.end; sub++)
          {
            m_cachedJobs[sub].lights = firstJob.lights;
          }

          slot.lightGeneration = entity->GetLightAssignmentGeneration();
        }

        if (!m_dirtyEntities.empty())
        {
          // A large share of the scene moving is cheaper as one rebuild than as a scatter of
          // range copies, and a submesh count change moves the layout anyway.
          const bool tooMany = m_dirtyEntities.size() * 4 > m_jobRanges.size();

          bool layoutChanged = tooMany;
          if (!tooMany)
          {
            TK_PROFILE_SCOPE("SetPassParams: rebuild dirty jobs");

            // Same reasoning as the full rebuild: a dirty entity that happens to be hidden right now
            // still needs its jobs, or its range would shrink to nothing and the visibility filter in
            // the assembly loop would have nothing to hand back when it is shown again.
            m_dirtyJobs.clear();
            RenderJobProcessor::CreateRenderJobs(m_dirtyJobs, m_dirtyEntities, true, dirEndIndx, lights, environments);

            // CreateRenderJobs filters its input, so m_dirtyEntities now holds only the entities
            // that produced jobs, in the same order. Walk both and patch the ranges.
            uint job = 0;
            for (Entity* entity : m_dirtyEntities)
            {
              const auto slotItr = m_jobRanges.find(entity);
              if (slotItr == m_jobRanges.end())
              {
                continue;
              }

              JobSlot& slot       = slotItr->second;
              const uint expected = slot.end - slot.begin;
              uint count          = 0;
              while (job + count < (uint) m_dirtyJobs.size() && m_dirtyJobs[job + count].Entity == entity)
              {
                count++;
              }

              if (count != expected)
              {
                layoutChanged = true;
                break;
              }

              for (uint k = 0; k < count; k++)
              {
                m_cachedJobs[slot.begin + k] = m_dirtyJobs[job + k];
              }

              slot.generation = entity->GetSpatialGeneration();

              // The entity moved, or its geometry changed: whatever the grid proved about where it
              // used to be says nothing about it now, so the count starts over.
              m_entityOcclusionStreak.erase(entity);

              job += count;
            }
          }

          if (layoutChanged)
          {
            // Rebuild everything now, not on the next frame: the dirty entities' cached jobs may point
            // at meshes that are gone - a lightmap bake applied to two dozen entities releases their
            // lightmapped mesh copies at once - and this frame draws from the cache right after this.
            // Deferring it drew freed meshes for one frame and crashed the editor.
            rebuildAll();
          }
        }
      }

      m_renderData.jobs.clear();
      if (m_cachedJobs.empty())
      {
        RenderJobProcessor::CreateRenderJobs(m_renderData.jobs, entities, false, dirEndIndx, lights, environments);
      }
      else
      {
        // Entities the grid proves are behind what this frame can already show are taken out before
        // their jobs are copied, so an occluded entity costs neither a copied job nor a draw.
        CullOccludedEntities(entities);

        // The visible jobs are copied out of the cache. Two things make this affordable: the
        // visible entities come from the AABB tree query instead of a frustum test per job (which
        // measured four times slower for 6800 jobs), and the destination keeps its capacity,
        // including the per job light vectors, so no allocation happens after the first frames.
        if (m_renderData.jobs.capacity() < m_cachedJobs.size())
        {
          m_renderData.jobs.reserve(m_cachedJobs.size());
        }

        TK_PROFILE_SCOPE("SetPassParams: copy visible jobs");

        for (Entity* ntt : entities)
        {
          const auto range = m_jobRanges.find(ntt);
          if (range == m_jobRanges.end())
          {
            continue;
          }

          if (!ntt->IsVisible())
          {
            continue;
          }

          // Light and environment assignment needs no work here: an entity whose job range is
          // rebuilt runs through CreateRenderJobs, which reassigns both. A light that moves
          // invalidates the entities around it, so they arrive with a new generation.

          for (uint i = range->second.begin; i < range->second.end; i++)
          {
            const RenderJob& job = m_cachedJobs[i];
            const size_t index   = m_renderData.jobs.size();
            if (index < m_renderData.jobs.capacity())
            {
              m_renderData.jobs.resize(index + 1);
              m_renderData.jobs[index] = job;
            }
            else
            {
              m_renderData.jobs.push_back(job);
            }
          }
        }
      }
    }

    RenderJobProcessor::AssignProbeZones(m_renderData.jobs, *m_params.Scene);

    m_shadowPass->m_params.scene        = m_params.Scene;
    m_shadowPass->m_params.viewCamera   = m_params.Cam;
    m_shadowPass->m_params.lights       = lights;

    // The light culling above has carried the depth grid into this view, unless there is none to carry. The shadow
    // pass leaves the casters out whose shadow falls where the grid shows nothing.
    const bool cullShadowCasters        = OcclusionDebug().cullShadowCasters && WarpedDepthGridReady();
    m_shadowPass->m_params.visibleDepth = cullShadowCasters ? WarpedGridView() : DepthGridView();

    // The shadow pass keeps its caster jobs between frames, so it has to hear about the frames where
    // an entity changed without the scene version moving: when the cache rebuilt some ranges (a
    // transform, a light that moved) or when it could not be used at all.
    m_shadowPass->m_params.castersDirty = !m_dirtyEntities.empty();

    {
      TK_PROFILE_SCOPE("SetPassParams: partition");
      RenderJobProcessor::SeperateRenderData(m_renderData, true);
      RenderJobProcessor::SortByMaterial(m_renderData);
    }

    // Set CubeMapPass for sky. The sky is re-read unconditionally: `m_sky` lives as long as the
    // render path, so leaving it untouched would keep the IBL of a sky that the scene no longer
    // has (scene switch, deleted Sky entity) alive and lighting everything.
    m_drawSky = false;
    m_sky     = m_params.Scene->GetSky();
    if (m_sky)
    {
      m_sky->Init();
      if (m_drawSky = m_sky->GetDrawSkyVal())
      {
        if (m_sky->IsReadyToRender())
        {
          m_skyPass->m_params.FrameBuffer = m_params.MainFramebuffer;
          m_skyPass->m_params.Cam         = m_params.Cam;
          m_skyPass->m_params.Transform   = m_sky->m_node->GetTransform();
          m_skyPass->m_params.Material    = m_sky->GetSkyboxMaterial();

          if (m_sky->IsA<GradientSky>())
          {
            GradientSky* gSky               = static_cast<GradientSky*>(m_sky.get());
            m_skyPass->m_params.onPreRender = [renderer, gSky, this]()
            {
              if (!renderer->m_gradientSkyboxBufferInitialized)
              {
                renderer->m_gradientSkyboxBuffer.Init(7);
                renderer->m_gradientSkyboxBufferInitialized = true;
              }
              renderer->m_gradientSkyboxBuffer.m_data.topColor    = Vec4(gSky->GetTopColorVal(), 1.0f);
              renderer->m_gradientSkyboxBuffer.m_data.middleColor = Vec4(gSky->GetMiddleColorVal(), 1.0f);
              renderer->m_gradientSkyboxBuffer.m_data.bottomColor = Vec4(gSky->GetBottomColorVal(), 1.0f);
              renderer->m_gradientSkyboxBuffer.m_data.exponentAndPad =
                  Vec4(gSky->GetGradientExponentVal(), 0.0f, 0.0f, 0.0f);
              renderer->m_gradientSkyboxBuffer.Invalidate();
              renderer->m_gradientSkyboxBuffer.Map();

              // CubeMapPass::Render now drives ApplyRequirements, so populating
              // customUbos[7] is enough - the descriptor set picks up our VkBuffer
              // without needing a manual BindUniformBuffer here.
              m_skyPass->GetRequirements().customUbos[7] = &renderer->m_gradientSkyboxBuffer.GetBuffer();
            };
          }
        }
        else
        {
          m_drawSky = false;
        }
      }
    }

    m_forwardRenderPass->m_params.renderData  = &m_renderData;
    m_forwardRenderPass->m_params.Cam         = m_params.Cam;
    m_forwardRenderPass->m_params.FrameBuffer = m_params.MainFramebuffer;
    m_forwardRenderPass->m_params.clearBuffer = GraphicBitFields::None;

    // All lights of the scene, not the ones of this frame: a lamp that is out of view now counts as well.
    m_forwardRenderPass->m_params.sceneHasLocalLights =
        m_params.Scene->GetLights().size() > m_params.Scene->GetDirectionalLights().size();

    const EnvironmentComponentPtrArray& volumes = m_params.Scene->GetEnvironmentVolumes();
    m_forwardRenderPass->m_params.sceneHasLocalVolumes =
        std::any_of(volumes.begin(),
                    volumes.end(),
                    [](const EnvironmentComponentPtr& volume) -> bool
                    {
                      const EntityPtr owner = volume->OwnerEntity();
                      return owner == nullptr || !owner->IsA<SkyBase>();
                    });

    // The forward pass throws its depth away when it ends, unless somebody reads it after that: the host, the
    // occlusion grid on the frames that build a new one, or the audit.
    m_depthGridDue = DepthGridRefreshNeeded();
    m_forwardRenderPass->m_params.invalidateDepthBuffer =
        m_params.DiscardDepth && !m_depthGridDue && !OcclusionDebug().audit;

    PostProcessingSettingsPtr pps                   = m_params.postProcessSettings;
    m_forwardRenderPass->m_params.SsaoTexture       = pps->GetSSAOEnabledVal() ? m_ssaoPass->m_ssaoTexture : nullptr;
    m_forwardRenderPass->m_params.SsaoStrength      = pps->GetSSAOStrengthVal();
    m_forwardRenderPass->m_params.SsrTexture        = nullptr;

    bool forwardPreProcessExist                     = RequiresForwardPreProcessPass();
    m_forwardRenderPass->m_params.hasForwardPrePass = forwardPreProcessExist;

    m_forwardPreProcessPass->m_params               = m_forwardRenderPass->m_params;

    m_forwardPreProcessPass->m_writeRoughness       = pps->GetSSREnabledVal();

    m_ssaoPass->m_params.GNormalDepthBuffer         = m_forwardPreProcessPass->m_normalDepthRt;
    m_ssaoPass->m_params.Cam                        = m_params.Cam;
    m_ssaoPass->m_params.Radius                     = pps->GetSSAORadiusVal();
    m_ssaoPass->m_params.spread                     = pps->GetSSAOSpreadVal();
    m_ssaoPass->m_params.Bias                       = pps->GetSSAOBiasVal();
    m_ssaoPass->m_params.KernelSize                 = pps->GetSSAOKernelSizeVal().GetValue<int>();
    // The occlusion pass derives its size from the target it reads, so this halves whatever that is:
    // half the frame with a half resolution target, a quarter of it when this is on as well. The setting
    // is the project's own quality choice and is not masked here.
    // The occlusion map keeps the size it has without the reflections: they may need the pre process target at full
    // size, the occlusion does not get better by it and costs four times as much.
    m_ssaoPass->m_params.HalfResolution =
        pps->GetSSAOHalfResolutionVal() ||
        (GetEngineSettings().m_graphics->GetHalfResolutionForwardPreProcessVal() && !PreProcessHalfResolution());

    // The single sample target the color chain starts from: the frame the forward pass resolved, or the
    // frame itself when there is nothing to resolve. The post chain reads single sample textures, and an
    // MSAA color RT fed to a sampler2D both trips VUID-RuntimeSpirv-samples-08725 and puts the result
    // somewhere nothing behind it looks.
    //
    // The reflections are part of what the forward pass shades. Only their debug view leaves in a target of its own.
    FramebufferPtr sceneColorFb =
        m_params.MainFramebuffer->IsMultiSampled() ? m_resolvedFramebuffer : m_params.MainFramebuffer;

    FramebufferPtr frameColorFb = sceneColorFb;
    if (pps->GetSSREnabledVal() && pps->GetSSRDebugViewVal())
    {
      // Null until the pass has sized its target, which is the first frame it draws.
      if (FramebufferPtr ssrOutput = m_ssrPass->GetOutputFramebuffer())
      {
        frameColorFb = ssrOutput;
      }
    }
    m_frameColorFb                       = frameColorFb;

    // Bloom writes the glow into the frame the reflections copy, so its target is the scene color, not the debug
    // view of the reflections.
    m_bloomPass->m_params.FrameBuffer    = sceneColorFb;
    m_bloomPass->m_params.intensity      = pps->GetBloomIntensityVal();
    m_bloomPass->m_params.minThreshold   = pps->GetBloomThresholdVal();
    m_bloomPass->m_params.iterationCount = pps->GetBloomIterationCountVal();
    m_bloomPass->m_params.radius         = pps->GetBloomRadiusVal();

    // The reflections and the depth of field read the frame with the glow in it. A frame that is not half float cuts
    // the sum at one, which the composite would not.
    RenderTargetPtr sceneColorRt         = sceneColorFb->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0);
    const bool halfFloatFrame =
        sceneColorRt != nullptr && sceneColorRt->Settings().InternalFormat == GraphicTypes::FormatRGBA16F;
    m_bloomPass->m_params.addToFrame = !m_params.CompositeAddsGlow || !m_params.CompositeElsewhere || !halfFloatFrame ||
                                       pps->GetSSREnabledVal() || pps->GetDepthOfFieldEnabledVal();

    // DoF composites in place, so this is the target the frame's color is in from here on: the
    // reflections' debug view while that is on, the scene color otherwise.
    m_dofPass->m_params.ColorRt          = frameColorFb->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0);
    m_dofPass->m_params.DepthRt          = m_forwardPreProcessPass->m_normalDepthRt;
    m_dofPass->m_params.focusPoint       = pps->GetFocusPointVal();
    m_dofPass->m_params.focusScale       = pps->GetFocusScaleVal();
    m_dofPass->m_params.blurQuality      = pps->ParamDofBlurQuality().GetEnum<DoFQuality>();

    // SSR marches the rays against the pre process g buffer (normal + linear depth + roughness) and takes the color
    // of what they hit from the previous frame. ColorRt is what it keeps for the next one, never a render target.
    m_ssrPass->m_params.ColorRt          = sceneColorFb->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0);
    m_ssrPass->m_params.GNormalDepthBuffer                 = m_forwardPreProcessPass->m_normalDepthRt;
    m_ssrPass->m_params.Cam                                = m_params.Cam;
    m_ssrPass->m_params.Intensity                          = pps->GetSSRIntensityVal();
    m_ssrPass->m_params.Thickness                          = pps->GetSSRThicknessVal();
    m_ssrPass->m_params.StepCount                          = pps->GetSSRStepCountVal();
    m_ssrPass->m_params.RoughnessCutoff                    = pps->GetSSRRoughnessCutoffVal();
    m_ssrPass->m_params.EdgeFade                           = pps->GetSSREdgeFadeVal();
    m_ssrPass->m_params.BrdfBias                           = pps->GetSSRBRDFBiasVal();
    m_ssrPass->m_params.DebugView                          = pps->GetSSRDebugViewVal();
    m_ssrPass->m_params.DebugViewMode                      = pps->GetSSRDebugViewModeVal();
    m_ssrPass->m_params.Quality                            = glm::clamp(pps->GetSSRQualityVal(), 0, 2);
    m_ssrPass->m_params.HistoryResponse                    = pps->GetSSRHistoryResponseVal();
    m_ssrPass->m_params.HistoryHold                        = pps->GetSSRHistoryHoldVal();
    m_ssrPass->m_params.LobeWidth                          = pps->GetSSRLobeWidthVal();

    // Post Process Pass
    bool gammaNeeded                                       = GetRenderSystem()->IsGammaCorrectionNeeded();
    m_gammaTonemapFxaaPass->m_params.enableGammaCorrection = pps->GetGammaCorrectionEnabledVal() && gammaNeeded;
    m_gammaTonemapFxaaPass->m_params.enableFxaa            = pps->GetFXAAEnabledVal();
    m_gammaTonemapFxaaPass->m_params.enableTonemapping     = pps->GetTonemappingEnabledVal();

    // The tone curve composites in place, so it writes the frame's color where the frame's color already
    // is: the reflections' debug view while that is on, the resolved frame otherwise.
    m_gammaTonemapFxaaPass->m_params.frameBuffer           = frameColorFb;
    m_gammaTonemapFxaaPass->m_params.tonemapMethod         = pps->GetTonemapperModeVal().GetEnum<TonemapMethod>();
    m_gammaTonemapFxaaPass->m_params.gamma                 = pps->GetGammaVal();

    FramebufferSettings fbs                                = m_params.MainFramebuffer->GetSettings();
    m_gammaTonemapFxaaPass->m_params.screenSize            = Vec2(fbs.width, fbs.height);
  }

  RenderTargetPtr ForwardSceneRenderPath::GetPendingGlow() const
  {
    const bool pending = m_params.postProcessSettings->GetBloomEnabledVal() && !m_bloomPass->m_params.addToFrame;
    return pending ? m_bloomPass->GetGlowSum() : nullptr;
  }

  bool ForwardSceneRenderPath::RequiresForwardPreProcessPass()
  {
    bool ssaoEnabled = m_params.postProcessSettings->GetSSAOEnabledVal();
    bool dofEnabled  = m_params.postProcessSettings->GetDepthOfFieldEnabledVal();
    bool ssrEnabled  = m_params.postProcessSettings->GetSSREnabledVal();
    return ssaoEnabled || dofEnabled || ssrEnabled;
  }

} // namespace ToolKit
