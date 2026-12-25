/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "SsrPass.h"

#include "Camera.h"
#include "MathUtil.h"
#include "Profiler.h"
#include "Shader.h"
#include "ToolKit.h"

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /**
     * SSR_STEP_COUNT variants the fragment shader is compiled with. Only the loop bound is picked
     * from here; the requested step count itself travels as a uniform, so the setting stays
     * continuous and a value between two bounds is not rounded away.
     */
    int ClampMaxSteps(int steps)
    {
      if (steps <= 8)
      {
        return 8;
      }

      if (steps <= 16)
      {
        return 16;
      }

      return steps <= 32 ? 32 : 64;
    }

    /** Texels of the depth copy, along an axis, that one texel of the copy the march steps through stands for. */
    constexpr int SSR_MARCH_DEPTH_DIVISOR  = 4;

    /** Texels of the full resolution target one texel of the average carries. */
    constexpr int SSR_AVG_RADIANCE_DIVISOR = 8;

    /** Taps the resolve's spatial window may use. The window is the reference's 15 tap Halton set. */
    constexpr int SSR_FILTER_TAPS_HIGH     = 15;
    constexpr int SSR_FILTER_TAPS_LOW      = 6;
  } // namespace

  SsrPass::SsrPass() : Pass("SsrPass")
  {
    m_quadPass                       = MakeNewPtr<FullQuadPass>();
    m_quadPass->m_params.frameBuffer = MakeNewPtr<Framebuffer>("SsrFB");
    m_ssrShader                      = GetShaderManager()->Create<Shader>(ShaderPath("ssrFrag.shader", true));
    m_copyTexture                    = MakeNewPtr<RenderTarget>("SsrSceneCopyRT");

    // The blue noise tile the sampler walks. It is an engine resource, so it is loaded like a shader and
    // lives next to them in the engine resource tree. Loaded by hand instead of through the manager: the
    // manager substitutes the class default when the file is not found, which would silently replace the
    // tile with the default image and leave the sampler reading a 1024 square of something else.
    m_blueNoise                      = MakeNewPtr<Texture>();
    m_blueNoise->SetFile(TexturePath("blueNoise.png", true));
    m_blueNoise->Load();

    // The tile is data, not a picture. Left as it loads, an sRGB target gamma decodes it, which warps the
    // uniform distribution the sampler walks: most values land near zero and the sampled directions lean to
    // one side of the lobe instead of spreading over it.
    TextureSettings noiseSet = m_blueNoise->Settings();
    noiseSet.InternalFormat  = GraphicTypes::FormatRGBA8;
    noiseSet.Format          = GraphicTypes::FormatRGBA;
    noiseSet.Type            = GraphicTypes::TypeUnsignedByte;
    noiseSet.MinFilter       = GraphicTypes::SampleNearest;
    noiseSet.MagFilter       = GraphicTypes::SampleNearest;
    m_blueNoise->Settings(noiseSet);

    m_blueNoise->Init();

    // Only the debug view draws into this one. The path shows it through GetOutputFramebuffer.
    m_reflectionRt                  = MakeNewPtr<RenderTarget>("SsrReflectionRT");
    m_reflectionFb                  = MakeNewPtr<Framebuffer>("SsrReflectionFB");

    // Phase one writes one sample per pixel, phase two its 1/8 resolution average, phase three filters
    // it in screen space and accumulates it. The forward pass reads the result.
    m_traceTexture                  = MakeNewPtr<RenderTarget>("SsrTraceRT");
    m_hitTexture                    = MakeNewPtr<RenderTarget>("SsrHitRT");
    m_avgRadiance                   = MakeNewPtr<RenderTarget>("SsrAvgRadianceRT");
    m_history[0]                    = MakeNewPtr<RenderTarget>("SsrHistory0RT");
    m_history[1]                    = MakeNewPtr<RenderTarget>("SsrHistory1RT");
    m_historyCount[0]               = MakeNewPtr<RenderTarget>("SsrHistoryCount0RT");
    m_historyCount[1]               = MakeNewPtr<RenderTarget>("SsrHistoryCount1RT");
    m_prevNormalDepth               = MakeNewPtr<RenderTarget>("SsrPrevNormalDepthRT");

    m_avgPass                       = MakeNewPtr<FullQuadPass>();
    m_avgPass->m_params.frameBuffer = MakeNewPtr<Framebuffer>("SsrAvgFB");
    m_avgShader                     = GetShaderManager()->Create<Shader>(ShaderPath("ssrAvgRadianceFrag.shader", true));

    m_depthPass                     = MakeNewPtr<FullQuadPass>();
    m_depthPass->m_params.frameBuffer   = MakeNewPtr<Framebuffer>("SsrDepthFB");
    m_depthShader                       = GetShaderManager()->Create<Shader>(ShaderPath("ssaoDepthFrag.shader", true));

    m_linearDepth                       = MakeNewPtr<RenderTarget>("SsrDepthRT");
    m_marchDepth                          = MakeNewPtr<RenderTarget>("SsrMarchDepthRT");
    m_marchDepthFb                        = MakeNewPtr<Framebuffer>("SsrMarchDepthFB");

    m_resolvePass                       = MakeNewPtr<FullQuadPass>();
    m_resolvePass->m_params.frameBuffer = MakeNewPtr<Framebuffer>("SsrResolveFB");
    m_resolveShader                     = GetShaderManager()->Create<Shader>(ShaderPath("ssrResolveFrag.shader", true));

    m_compositePass                     = MakeNewPtr<FullQuadPass>();
    m_compositePass->m_params.frameBuffer = m_reflectionFb;
    m_compositeShader = GetShaderManager()->Create<Shader>(ShaderPath("ssrCompositeFrag.shader", true));
  }

  SsrPass::~SsrPass()
  {
    m_quadPass        = nullptr;
    m_ssrShader       = nullptr;
    m_copyTexture     = nullptr;
    m_blueNoise       = nullptr;

    m_avgPass         = nullptr;
    m_avgShader       = nullptr;

    m_depthPass       = nullptr;
    m_depthShader     = nullptr;

    m_linearDepth     = nullptr;
    m_marchDepth      = nullptr;
    m_marchDepthFb    = nullptr;

    m_resolvePass     = nullptr;
    m_resolveShader   = nullptr;

    m_compositePass   = nullptr;
    m_compositeShader = nullptr;

    m_traceTexture    = nullptr;
    m_hitTexture      = nullptr;
    m_avgRadiance     = nullptr;
    m_history[0]      = nullptr;
    m_history[1]      = nullptr;
    m_historyCount[0] = nullptr;
    m_historyCount[1] = nullptr;
    m_prevNormalDepth = nullptr;

    m_reflectionRt    = nullptr;
    m_reflectionFb    = nullptr;
  }

  TexturePtr SsrPass::GetReflectionTexture() const { return m_reflectionReady ? m_history[m_historyIndex] : nullptr; }

  FramebufferPtr SsrPass::GetOutputFramebuffer() const
  {
    if (!m_outputWritten || m_reflectionFb == nullptr ||
        m_reflectionFb->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0) == nullptr)
    {
      return nullptr;
    }

    return m_reflectionFb;
  }

  void SsrPass::PreRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PreRender();

    m_reflectionReady = false;

    if (m_params.ColorRt == nullptr || m_params.GNormalDepthBuffer == nullptr || m_params.Cam == nullptr)
    {
      m_outputWritten = false;
      m_hasHistory    = false;
      return;
    }

    // A fragment shader that failed to compile keeps a null GpuResourceData, and handing that to the
    // program creation makes the backend dereference it. The backend has already logged the compile
    // error, so disable the pass instead of taking the renderer down with it.
    if (m_shaderUnavailable)
    {
      m_outputWritten = false;
      m_hasHistory    = false;
      return;
    }

    // Init first: it is what builds the define selection SetDefine edits, so a SetDefine that runs before it
    // fails with "Initialize the shader before setting a value for a define" and leaves the shader on its
    // first variant. The step count below was stored as if it had been applied, so the pass never asked
    // again, and the march ran the first variant's loop bound while the shader divided the screen by the
    // requested count: at 64 steps the reflection reached an eighth of the way to the screen edge and the
    // surfaces looked unreflective, at 8 it covered the whole screen. Init also keeps the rest of this
    // ordering: a shader with defines sets up its variants here and compiles them on demand, so the define
    // is still selected before the first compile.
    m_ssrShader->Init();
    m_avgShader->Init();
    m_depthShader->Init();
    m_resolveShader->Init();
    m_compositeShader->Init();

    // The shader is shared by every viewport's pass, so the variant is selected every frame: a pass that only did it
    // when its own count changed would march with whatever count another one selected last.
    const int steps = glm::clamp(m_params.StepCount, 1, m_maxStepCount);
    m_ssrShader->SetDefine("SSR_STEP_COUNT", std::to_string(ClampMaxSteps(steps)));
    m_ssrShader->SetDefine("SSR_DEBUG_VIEW", m_params.DebugView ? "1" : "0");

    // A shader that carries defines leaves Init without gpu data on purpose: Init only sets up the variant
    // selection, and the variant itself is compiled when a program first asks for it. Judging this one by its
    // gpu data disabled the pass on every frame of every run, which is why screen space reflections never
    // appeared while the shader itself was fine. Only a shader without defines compiles inside Init.
    if (m_ssrShader->m_defineArray.empty() && m_ssrShader->m_gpuData == nullptr)
    {
      TK_ERR("SsrPass: the fragment shader did not compile, screen space reflections are disabled.");
      m_shaderUnavailable = true;
      m_outputWritten     = false;
      m_hasHistory        = false;
      return;
    }

    // The rest of the shaders carry no defines, so Init compiled them above and a null gpu data here is a
    // real compile error. Same rule as the trace: report once, keep the pass out of the frame.
    if (m_avgShader->m_gpuData == nullptr || m_resolveShader->m_gpuData == nullptr ||
        m_depthShader->m_gpuData == nullptr || m_compositeShader->m_gpuData == nullptr)
    {
      TK_ERR("SsrPass: the depth, average, resolve or composite shader did not compile, screen space "
             "reflections are disabled.");
      m_shaderUnavailable = true;
      m_outputWritten     = false;
      m_hasHistory        = false;
      return;
    }

    // The color the rays pick from is the previous frame's, see KeepSceneColor. A target that has to be built anew
    // has no picture in it yet.
    TextureSettings copySet = m_params.ColorRt->Settings();
    copySet.msaaCount       = MsaaSampleCount::x0;
    copySet.GenerateMipMap  = false;
    copySet.MinFilter       = GraphicTypes::SampleLinear;
    copySet.MagFilter       = GraphicTypes::SampleLinear;
    copySet.WarpS           = GraphicTypes::UVClampToEdge;
    copySet.WarpT           = GraphicTypes::UVClampToEdge;
    if (m_copyTexture->m_width != m_params.ColorRt->m_width || m_copyTexture->m_height != m_params.ColorRt->m_height)
    {
      m_hasSceneColor = false;
    }
    m_copyTexture->ReconstructIfNeeded(m_params.ColorRt->m_width, m_params.ColorRt->m_height, &copySet);

    m_quadPass->SetFragmentShader(m_ssrShader, GetRenderer());
    m_avgPass->SetFragmentShader(m_avgShader, GetRenderer());
    m_depthPass->SetFragmentShader(m_depthShader, GetRenderer());
    m_resolvePass->SetFragmentShader(m_resolveShader, GetRenderer());
    m_compositePass->SetFragmentShader(m_compositeShader, GetRenderer());

    if (!m_passDataBufferInitialized)
    {
      m_passDataBuffer.Init(7);
      m_passDataBufferInitialized = true;
    }

    const Mat4& proj = m_params.Cam->GetProjectionMatrix();
    const Mat4& view = m_params.Cam->GetViewMatrix();
    const IVec2 size(m_copyTexture->m_width, m_copyTexture->m_height);

    m_passDataBuffer.m_data.view           = view;
    m_passDataBuffer.m_data.prevView       = m_prevView;
    m_passDataBuffer.m_data.viewToPrevView = m_prevView * glm::inverse(view);
    m_passDataBuffer.m_data.viewToPrevClip = m_prevViewProjection * glm::inverse(view);

    // clip.x = P00 * x + P20 * z, clip.y = P11 * y + P21 * z, clip.w = -z
    m_passDataBuffer.m_data.projParams     = Vec4(proj[0][0], proj[1][1], proj[2][0], proj[2][1]);

    m_passDataBuffer.m_data.params         = Vec4(glm::clamp(m_params.Intensity, 0.0f, 1.0f),
                                                  glm::max(m_params.Cam->Far(), 0.01f),
                                                  glm::max(m_params.Thickness, 0.001f),
                                                  glm::clamp(m_params.RoughnessCutoff, 0.0f, 1.0f));

    // Texel and screen size: the shader needs both for the hit gather and the screen edge fade.
    m_passDataBuffer.m_data.screenParams =
        Vec4(1.0f / float(size.x), 1.0f / float(size.y), float(size.x), float(size.y));

    // Step count: the requested count, as a uniform, because the shader divides the screen diagonal by it. The
    // clamp above keeps it within the highest variant and the variant was selected above, before the shader
    // was built, so the loop can always run all of it. The frame index seeds the sample sequence, so
    // consecutive frames sample different parts of the lobe.
    m_passDataBuffer.m_data.flags =
        Vec4(m_params.DebugView ? 1.0f : 0.0f, float(steps), float(m_params.DebugViewMode), m_frameIndex);

    // The screen border the reflections fade out across. It lives in the pass data rather than in the shader
    // so it can be tuned per project without a recompile.
    m_passDataBuffer.m_data.fades = Vec4(m_params.EdgeFade,
                                         1.0f / float(m_params.GNormalDepthBuffer->m_width),
                                         1.0f / float(m_params.GNormalDepthBuffer->m_height),
                                         0.0f);

    // The resolution the reflection itself is built at. The targets are the bandwidth, so a level down is
    // a quarter of the traffic (a level is a halving in each axis). The forward shader upsamples what it reads, so
    // the reflection keeps the full screen coverage; only its detail gets coarser, and the mirror sharpness goes
    // with it.
    const int divisor             = TracesFullResolution(m_params.Quality) ? 1 : (m_params.Quality == 1 ? 2 : 4);
    const IVec2 ssrSize           = IVec2(glm::max(size.x / divisor, 1), glm::max(size.y / divisor, 1));

    // History lifetime: a different camera, a resize or the first frame of the pass can not reuse the
    // accumulation, and neither can a frame that skipped the pass.
    const ObjectId cameraId       = m_params.Cam->GetIdVal();
    bool resetHistory             = !m_hasHistory || !m_hasSceneColor || m_historyCameraId != cameraId;

    if (m_historySize != ssrSize)
    {
      m_historySize = ssrSize;
      resetHistory  = true;
    }

    m_historyCameraId                = cameraId;

    // The reflection targets: the trace carries one sample per pixel, the average the low frequency the
    // temporal clip leans on, and the history the accumulation with its sample count.
    TextureSettings traceSet         = copySet;
    traceSet.GenerateMipMap          = false;
    traceSet.MinFilter               = GraphicTypes::SampleNearest;
    traceSet.MagFilter               = GraphicTypes::SampleNearest;

    // Nearest: the forward shader upsamples by hand, because it has to weigh the taps by their coverage.
    TextureSettings historyTargetSet = traceSet;

    // One channel is all the ray length and the depth copy hold. The wide targets are what the pass spends its
    // bandwidth on.
    TextureSettings depthSet         = traceSet;
    depthSet.InternalFormat          = GraphicTypes::FormatR16F;
    depthSet.Format                  = GraphicTypes::FormatRed;
    depthSet.Type                    = GraphicTypes::TypeFloat;

    // The sample count fits in 8 bits, the shader stores it as a fraction (SSR_COUNT_SCALE). All three, not just
    // the internal format: the pixel format and the type describe the same storage, and a target whose internal
    // format is a byte but whose type says float is an incomplete framebuffer on GL ES - the resolve then writes
    // nothing and the accumulation stays black.
    TextureSettings countSet         = traceSet;
    countSet.InternalFormat          = GraphicTypes::FormatR8;
    countSet.Format                  = GraphicTypes::FormatRed;
    countSet.Type                    = GraphicTypes::TypeUnsignedByte;

    m_traceTexture->ReconstructIfNeeded(ssrSize.x, ssrSize.y, &traceSet);
    m_hitTexture->ReconstructIfNeeded(ssrSize.x, ssrSize.y, &depthSet);
    m_history[0]->ReconstructIfNeeded(ssrSize.x, ssrSize.y, &historyTargetSet);
    m_history[1]->ReconstructIfNeeded(ssrSize.x, ssrSize.y, &historyTargetSet);
    m_historyCount[0]->ReconstructIfNeeded(ssrSize.x, ssrSize.y, &countSet);
    m_historyCount[1]->ReconstructIfNeeded(ssrSize.x, ssrSize.y, &countSet);

    // The depth the march reads, at the size of the g buffer it is taken from.
    m_linearDepth->ReconstructIfNeeded(m_params.GNormalDepthBuffer->m_width,
                                       m_params.GNormalDepthBuffer->m_height,
                                       &depthSet);
    m_marchDepth->ReconstructIfNeeded(glm::max(m_linearDepth->m_width / SSR_MARCH_DEPTH_DIVISOR, 1),
                                      glm::max(m_linearDepth->m_height / SSR_MARCH_DEPTH_DIVISOR, 1),
                                      &depthSet);

    const int avgWidth  = glm::max(ssrSize.x / SSR_AVG_RADIANCE_DIVISOR, 1);
    const int avgHeight = glm::max(ssrSize.y / SSR_AVG_RADIANCE_DIVISOR, 1);
    m_avgRadiance->ReconstructIfNeeded(avgWidth, avgHeight, &traceSet);

    // The g buffer the history was written for. Its format follows the source, so the disocclusion test
    // compares like with like whether the g buffer is 16 bit float or not.
    TextureSettings historySet = m_params.GNormalDepthBuffer->Settings();
    historySet.msaaCount       = MsaaSampleCount::x0;
    historySet.GenerateMipMap  = false;
    historySet.MinFilter       = GraphicTypes::SampleNearest;
    historySet.MagFilter       = GraphicTypes::SampleNearest;
    historySet.WarpS           = GraphicTypes::UVClampToEdge;
    historySet.WarpT           = GraphicTypes::UVClampToEdge;
    m_prevNormalDepth->ReconstructIfNeeded(m_params.GNormalDepthBuffer->m_width,
                                           m_params.GNormalDepthBuffer->m_height,
                                           &historySet);

    // The debug view replaces the frame, so it has the frame's size and format. Nobody pays for it otherwise.
    if (m_params.DebugView)
    {
      m_reflectionRt->ReconstructIfNeeded(size.x, size.y, &copySet);
    }
    else
    {
      m_outputWritten = false;
    }

    // The accumulation runs on every frame. The resolve holds on to the history by the response setting, less where
    // the pixel has few samples or the surface does not match. A reset (a different camera, a resize) travels as the
    // fourth component and drops the history for this frame.
    m_passDataBuffer.m_data.temporal =
        Vec4(glm::clamp(m_params.BrdfBias, 0.0f, 1.0f), resetHistory ? 1.0f : 0.0f, 0.0f, 0.0f);

    m_passDataBuffer.m_data.denoiser = Vec4(glm::max(m_params.MaxSamples, 1.0f),
                                            glm::max(m_params.HistoryClipWeight, 0.0f),
                                            glm::clamp(m_params.HistoryResponse, 0.0f, 0.99f),
                                            glm::clamp(m_params.HistoryHold, 0.0f, 0.99f));

    // Quality: how many taps the spatial filter may use, the scale the reflection was traced at so a shader
    // that needs to know the grid can ask, and the width of the lobe the trace samples.
    const int taps                   = m_params.Quality >= 1 ? SSR_FILTER_TAPS_HIGH : SSR_FILTER_TAPS_LOW;
    const float scale                = 1.0f / float(divisor);
    m_passDataBuffer.m_data.quality  = Vec4(float(taps), scale, glm::max(m_params.LobeWidth, 0.01f), 0.0f);

    m_quadPass->m_params.frameBuffer->ReconstructIfNeeded({ssrSize.x, ssrSize.y, false, false});
    m_quadPass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_traceTexture);
    m_quadPass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment1, m_hitTexture);

    m_depthPass->m_params.frameBuffer->ReconstructIfNeeded(
        {m_linearDepth->m_width, m_linearDepth->m_height, false, false});
    m_depthPass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_linearDepth);

    m_marchDepthFb->ReconstructIfNeeded({m_marchDepth->m_width, m_marchDepth->m_height, false, false});
    m_marchDepthFb->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_marchDepth);

    m_avgPass->m_params.frameBuffer->ReconstructIfNeeded({avgWidth, avgHeight, false, false});
    m_avgPass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_avgRadiance);

    m_resolvePass->m_params.frameBuffer->ReconstructIfNeeded({ssrSize.x, ssrSize.y, false, false});

    if (m_params.DebugView)
    {
      m_compositePass->m_params.frameBuffer->ReconstructIfNeeded({size.x, size.y, false, false});
      m_compositePass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                                                m_reflectionRt);
    }

    // Every quad covers its whole target. It is cleared all the same: without a clear a tile based gpu loads the old
    // content of every tile from memory first, only to overwrite it.
    for (const FullQuadPassPtr& pass : {m_depthPass, m_quadPass, m_avgPass, m_resolvePass, m_compositePass})
    {
      pass->m_params.blendFunc        = BlendFunction::NONE;
      pass->m_params.clearFrameBuffer = GraphicBitFields::ColorBits;
    }

    m_passDataBuffer.Invalidate();
    m_passDataBuffer.Map();
  }

  void SsrPass::Render()
  {
    TK_PROFILE_FUNCTION();

    // PreRender is where the targets get their size, and it bails out when the shader did not compile or
    // the params are missing. Drawing anyway hands the backend a framebuffer that was never given a size, and
    // the pass start dereferences its null gpu data: that is the crash this guard removes. The shader failure
    // itself is reported by PreRender.
    if (m_shaderUnavailable || m_params.ColorRt == nullptr || m_params.GNormalDepthBuffer == nullptr ||
        m_params.Cam == nullptr)
    {
      return;
    }

    Renderer* renderer     = GetRenderer();

    // The shader samples the g buffer with a sampler2D, so MSAA has to be resolved away first,
    // exactly like SSAOPass and DoFPass do.
    TexturePtr normalDepth = m_params.GNormalDepthBuffer;
    if (TexturePtr resolved = normalDepth != nullptr ? normalDepth->GetResolvedTexture() : nullptr)
    {
      normalDepth = resolved;
    }

    // The sampler state the march needs, stated here rather than inherited. This target is a float render
    // target with no mip chain, and a default sampler asks for mipmaps it does not have: the texture is then
    // incomplete, every fetch returns zero, and the march runs against a depth of zero and finds nothing.
    // That is why the reflections only showed up after ambient occlusion had been enabled - it applies the same
    // state, once, on the pass that used to be the only one reading this target.
    TextureSettings ndSettings = normalDepth->Settings();
    ndSettings.MinFilter       = GraphicTypes::SampleNearest;
    ndSettings.MagFilter       = GraphicTypes::SampleNearest;
    ndSettings.WarpS           = GraphicTypes::UVClampToEdge;
    ndSettings.WarpT           = GraphicTypes::UVClampToEdge;
    normalDepth->ApplyTextureSettings(ndSettings);

    m_quadPass->SetFragmentShader(m_ssrShader, renderer);
    m_avgPass->SetFragmentShader(m_avgShader, renderer);
    m_resolvePass->SetFragmentShader(m_resolveShader, renderer);

    // One history target is read and the other is written, and they swap at the end of the frame: a pass
    // can not sample the attachment it draws into.
    const int readIndex  = m_historyIndex;
    const int writeIndex = 1 - m_historyIndex;

    m_resolvePass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                                            m_history[writeIndex]);
    m_resolvePass->m_params.frameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment1,
                                                            m_historyCount[writeIndex]);

    // Phase 0: the depth channel on its own, see s_linearDepth in ssrFrag.shader.
    m_requirements = PassRequirements();
    GatherRequirements(m_requirements);
    m_requirements.fragmentShader                    = m_depthShader;
    m_requirements.vertexShader                      = m_depthPass->m_material->GetVertexShaderVal();
    m_requirements.program                           = m_depthPass->GetProgram();
    m_requirements.frameBuffer                       = m_depthPass->m_params.frameBuffer;
    m_requirements.semanticTextures["s_normalDepth"] = normalDepth;

    // Once in full for the hits and once small for the steps of the march, see s_marchDepth.
    const FramebufferPtr fullDepthFb                 = m_depthPass->m_params.frameBuffer;
    for (const FramebufferPtr& target : {fullDepthFb, m_marchDepthFb})
    {
      m_requirements.frameBuffer        = target;
      m_depthPass->m_params.frameBuffer = target;

      ApplyRequirements(renderer);
      RenderSubPass(m_depthPass);
    }
    m_depthPass->m_params.frameBuffer = fullDepthFb;

    // Phase 1: one ray per pixel. A hit leaves with its radiance and its trust as the coverage, a miss with
    // no coverage, which leaves the pixel to the forward pass's reflection.
    m_requirements = PassRequirements();
    GatherRequirements(m_requirements);
    m_requirements.fragmentShader                     = m_ssrShader;
    m_requirements.vertexShader                       = m_quadPass->m_material->GetVertexShaderVal();
    m_requirements.program                            = m_quadPass->GetProgram();
    m_requirements.frameBuffer                        = m_quadPass->m_params.frameBuffer;
    m_requirements.semanticTextures["s_diffuseColor"] = m_copyTexture;
    m_requirements.semanticTextures["s_normalDepth"]  = normalDepth;
    if (m_blueNoise != nullptr)
    {
      m_requirements.semanticTextures["s_blueNoise"] = m_blueNoise;
    }
    m_requirements.semanticTextures["s_linearDepth"] = m_linearDepth;
    m_requirements.semanticTextures["s_marchDepth"]  = m_marchDepth;
    m_requirements.customUbos[7]                     = &m_passDataBuffer.GetBuffer();

    ApplyRequirements(renderer);
    RenderSubPass(m_quadPass);

    // Phase 2: the 1/8 resolution average of the trace, which is the low frequency the temporal clip
    // leans on and what a pixel with few samples borrows its radiance from.
    m_requirements = PassRequirements();
    GatherRequirements(m_requirements);
    m_requirements.fragmentShader              = m_avgShader;
    m_requirements.vertexShader                = m_avgPass->m_material->GetVertexShaderVal();
    m_requirements.program                     = m_avgPass->GetProgram();
    m_requirements.frameBuffer                 = m_avgPass->m_params.frameBuffer;
    m_requirements.semanticTextures["s_trace"] = m_traceTexture;
    m_requirements.customUbos[7]               = &m_passDataBuffer.GetBuffer();

    ApplyRequirements(renderer);
    RenderSubPass(m_avgPass);

    // Phase 3: spatial filter, reprojection and the variance clipped accumulation. The requirements are
    // rebuilt so the sampler names of the trace phase do not leak into this one.
    m_requirements = PassRequirements();
    GatherRequirements(m_requirements);
    m_requirements.fragmentShader                        = m_resolveShader;
    m_requirements.vertexShader                          = m_resolvePass->m_material->GetVertexShaderVal();
    m_requirements.program                               = m_resolvePass->GetProgram();
    m_requirements.frameBuffer                           = m_resolvePass->m_params.frameBuffer;
    m_requirements.semanticTextures["s_trace"]           = m_traceTexture;
    m_requirements.semanticTextures["s_avgRadiance"]     = m_avgRadiance;
    m_requirements.semanticTextures["s_history"]         = m_history[readIndex];
    m_requirements.semanticTextures["s_historyCount"]    = m_historyCount[readIndex];
    m_requirements.semanticTextures["s_normalDepth"]     = normalDepth;
    m_requirements.semanticTextures["s_normalDepthPrev"] = m_prevNormalDepth;
    m_requirements.semanticTextures["s_hit"]             = m_hitTexture;
    m_requirements.customUbos[7]                         = &m_passDataBuffer.GetBuffer();

    ApplyRequirements(renderer);
    RenderSubPass(m_resolvePass);

    m_reflectionReady = true;
    m_hasHistory      = true;
    m_historyIndex    = writeIndex;

    // The g buffer this frame reprojected against becomes the one the next frame compares to. A copy
    // after the resolve, so the frame that was just drawn is the history and not the other way around.
    renderer->CopyTexture(normalDepth, m_prevNormalDepth);

    // The reprojection of the next frame needs the view projection this frame was drawn with, and the
    // comparison against it is what told the resolve (in PreRender) whether this frame is a moving one.
    m_prevViewProjection = m_params.Cam->GetProjectionMatrix() * m_params.Cam->GetViewMatrix();
    m_prevView           = m_params.Cam->GetViewMatrix();

    // The sample sequence rolls every frame, whether the view moves or not, so a still camera keeps
    // integrating the lobe it shows rather than freezing one sample of it. The seed walks a bounded range,
    // so the offset stays exact in a float and the sequence repeats (which is invisible: it is a sample
    // sequence, not a state).
    m_frameIndex         = m_frameIndex >= 32.0f ? 0.0f : m_frameIndex + 1.0f;
  }

  void SsrPass::KeepSceneColor()
  {
    // The targets were sized by this frame's PreRender; a frame the pass skipped has nothing to keep.
    if (!m_reflectionReady)
    {
      m_hasSceneColor = false;
      return;
    }

    Renderer* renderer = GetRenderer();
    renderer->CopyTexture(m_params.ColorRt, m_copyTexture);
    m_hasSceneColor = true;

    if (!m_params.DebugView)
    {
      return;
    }

    m_compositePass->SetFragmentShader(m_compositeShader, renderer);

    m_requirements = PassRequirements();
    GatherRequirements(m_requirements);
    m_requirements.fragmentShader              = m_compositeShader;
    m_requirements.vertexShader                = m_compositePass->m_material->GetVertexShaderVal();
    m_requirements.program                     = m_compositePass->GetProgram();
    m_requirements.frameBuffer                 = m_compositePass->m_params.frameBuffer;
    m_requirements.semanticTextures["s_trace"] = m_history[m_historyIndex];

    ApplyRequirements(renderer);
    RenderSubPass(m_compositePass);
    m_outputWritten = true;
  }

  void SsrPass::GatherRequirements(PassRequirements& reqs)
  {
    // Full screen composite onto an already rendered color buffer: no depth interaction at all.
    reqs.passState.depthTestEnabled  = false;
    reqs.passState.depthWriteEnabled = false;
    reqs.passState.depthFunction     = CompareFunctions::FuncAlways;
  }

  void SsrPass::PostRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PostRender();
  }

  // SsrColorPass
  //////////////////////////////////////////

  SsrColorPass::SsrColorPass(SsrPassPtr ssrPass) : Pass("SsrColorPass"), m_ssrPass(ssrPass) {}

  void SsrColorPass::Render()
  {
    TK_PROFILE_FUNCTION();

    // The nested pass is not executed here, only its copy, so it borrows this one's renderer.
    m_ssrPass->SetRenderer(GetRenderer());
    m_ssrPass->KeepSceneColor();
  }

} // namespace ToolKit
