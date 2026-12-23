/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "SsaoPass.h"

#include "Camera.h"
#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "RHI.h"
#include "Shader.h"
#include "Profiler.h"
#include "ToolKit.h"

#include "DebugNew.h"

namespace ToolKit
{

  // SSAOPass
  //////////////////////////////////////////

  SSAOPass::SSAOPass() : Pass("SSAOPass")
  {
    m_depthRt          = MakeNewPtr<RenderTarget>("SSAODepthRT");
    m_depthFramebuffer = MakeNewPtr<Framebuffer>("SSAODepthFB");
    m_depthPass        = MakeNewPtr<FullQuadPass>();
    m_depthShader      = GetShaderManager()->Create<Shader>(ShaderPath("ssaoDepthFrag.shader", true));

    m_ssaoFramebuffer  = MakeNewPtr<Framebuffer>("SSAOPassFB");
    m_blurFramebuffer  = MakeNewPtr<Framebuffer>("SSAOBlurFB");
    m_rawSsaoRt        = MakeNewPtr<RenderTarget>("SSAORawRT");
    m_ssaoTexture      = MakeNewPtr<RenderTarget>("SSAORT");
    m_quadPass         = MakeNewPtr<FullQuadPass>();
    m_blurPass         = MakeNewPtr<FullQuadPass>();

    m_ssaoShader       = GetShaderManager()->Create<Shader>(ShaderPath("ssaoCalcFrag.shader", true));
    m_blurShader       = GetShaderManager()->Create<Shader>(ShaderPath("ssaoBlurFrag.shader", true));
  }

  SSAOPass::SSAOPass(const SSAOPassParams& params) : SSAOPass() { m_params = params; }

  SSAOPass::~SSAOPass()
  {
    m_depthRt          = nullptr;
    m_depthFramebuffer = nullptr;
    m_depthPass        = nullptr;
    m_depthShader      = nullptr;
    m_ssaoFramebuffer  = nullptr;
    m_blurFramebuffer  = nullptr;
    m_rawSsaoRt        = nullptr;
    m_quadPass         = nullptr;
    m_blurPass         = nullptr;
    m_ssaoShader       = nullptr;
    m_blurShader       = nullptr;
  }

  void SSAOPass::Render()
  {
    TK_PROFILE_FUNCTION();

    Renderer* renderer           = GetRenderer();

    // Use resolved texture if multisampled, otherwise use the original render target.
    TexturePtr normalDepthBuffer = m_params.GNormalDepthBuffer;
    if (TexturePtr resolved = normalDepthBuffer->GetResolvedTexture())
    {
      normalDepthBuffer = resolved;
    }

    // The occlusion math reads one texel per sample: the normal in RG and the linear depth in B are
    // packed into the same target, so a filtered fetch averages a normal into a different normal and
    // a depth into a different depth, and the comparison then means nothing. Worse, a mip filter on
    // a target that has no mip chain makes the texture incomplete, which samples as zero - the pass
    // then reads a depth of zero everywhere, every pixel gets the same handful of hits, and the
    // result is a flat veil instead of occlusion. Both are sampler state, so it is stated here, on
    // the pass that depends on it, rather than trusting whatever the target was left with.
    TextureSettings ndSettings = normalDepthBuffer->Settings();
    ndSettings.MinFilter       = GraphicTypes::SampleNearest;
    ndSettings.MagFilter       = GraphicTypes::SampleNearest;
    ndSettings.WarpS           = GraphicTypes::UVClampToEdge;
    ndSettings.WarpT           = GraphicTypes::UVClampToEdge;
    normalDepthBuffer->ApplyTextureSettings(ndSettings);

    PassRequirements depthReqs;
    GatherRequirements(depthReqs);
    depthReqs.fragmentShader                    = m_depthShader;
    depthReqs.frameBuffer                       = m_depthFramebuffer;
    depthReqs.clearBits                         = GraphicBitFields::None;
    depthReqs.semanticTextures["s_normalDepth"] = normalDepthBuffer;
    RunSubPass(m_depthPass, depthReqs);

    // Build calc + blur requirements. Each gets its own framebuffer, custom UBO, and
    // semantic-named texture. SSAO shader's s_normalDepth is bound BEFORE the program is
    // bound in the old code, which made the SetTexture("s_normalDepth", ...) call a
    // silent no-op. RunSubPass now goes through ApplyRequirements which guarantees
    // program-bind first, then semantic → slot resolution.
    PassRequirements calcReqs;
    GatherRequirements(calcReqs);
    calcReqs.fragmentShader                    = m_ssaoShader;
    calcReqs.frameBuffer                       = m_ssaoFramebuffer;
    calcReqs.clearBits                         = GraphicBitFields::None;
    calcReqs.semanticTextures["s_normalDepth"] = normalDepthBuffer;
    calcReqs.semanticTextures["s_linearDepth"] = m_depthRt;
    calcReqs.customUbos[7]                     = &m_calcPassDataBuffer.GetBuffer();
    m_calcPassDataBuffer.Invalidate();
    m_calcPassDataBuffer.Map();
    RunSubPass(m_quadPass, calcReqs);

    PassRequirements blurReqs;
    GatherRequirements(blurReqs);
    blurReqs.fragmentShader                     = m_blurShader;
    blurReqs.frameBuffer                        = m_blurFramebuffer;
    blurReqs.clearBits                          = GraphicBitFields::None;
    blurReqs.semanticTextures["s_diffuseColor"] = m_rawSsaoRt;
    blurReqs.semanticTextures["s_linearDepth"]  = m_depthRt; // bilateral weights
    blurReqs.customUbos[7]                      = &m_blurPassDataBuffer.GetBuffer();
    m_blurPassDataBuffer.Invalidate();
    m_blurPassDataBuffer.Map();
    RunSubPass(m_blurPass, blurReqs);
  }

  void SSAOPass::GatherRequirements(PassRequirements& reqs)
  {
    // Default passive state: nothing pass-specific. Clear bits / framebuffer / textures
    // are filled in by the caller (Render()) because calc and blur need different ones.
    reqs.passState.depthTestEnabled  = false;
    reqs.passState.depthWriteEnabled = false;
    reqs.passState.depthFunction     = CompareFunctions::FuncAlways;
  }

  void SSAOPass::RunSubPass(FullQuadPassPtr quadPass, const PassRequirements& reqs)
  {
    // Steer the quad pass's own requirements and the m_program slot, then let it Render.
    quadPass->m_params.frameBuffer             = reqs.frameBuffer;
    quadPass->m_params.clearFrameBuffer        = reqs.clearBits;
    quadPass->GetRequirements()                = reqs;
    // Inject our program + fragment shader so the quad's Gather sees them.
    quadPass->GetRequirements().fragmentShader = reqs.fragmentShader;
    quadPass->GetRequirements().program        = reqs.program;
    RenderSubPass(quadPass);
  }

  void SSAOPass::PreRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PreRender();

    // Use resolved texture if multisampled to get correct dimensions.
    TexturePtr normalDepthBuffer = m_params.GNormalDepthBuffer;
    if (TexturePtr resolved = normalDepthBuffer->GetResolvedTexture())
    {
      normalDepthBuffer = resolved;
    }

    int fullWidth    = normalDepthBuffer->m_width;
    int fullHeight   = normalDepthBuffer->m_height;

    // Optionally render SSAO at half resolution for performance.
    int renderWidth  = m_params.HalfResolution ? glm::max(1, fullWidth / 2) : fullWidth;
    int renderHeight = m_params.HalfResolution ? glm::max(1, fullHeight / 2) : fullHeight;

    // Clamp kernel size to valid values (8, 16 or 32).
    if (m_params.KernelSize <= 8)
    {
      m_params.KernelSize = 8;
    }
    else if (m_params.KernelSize <= 16)
    {
      m_params.KernelSize = 16;
    }
    else
    {
      m_params.KernelSize = 32;
    }

    GenerateSSAONoise();

    // No need destroy and re init framebuffer when size is changed, because
    // the only render target is already being resized.
    m_ssaoFramebuffer->ReconstructIfNeeded({renderWidth, renderHeight, false, false});

    TextureSettings oneChannelSet;
    oneChannelSet.WarpS          = GraphicTypes::UVClampToEdge;
    oneChannelSet.WarpT          = GraphicTypes::UVClampToEdge;
    oneChannelSet.InternalFormat = GraphicTypes::FormatR8;
    oneChannelSet.Format         = GraphicTypes::FormatRed;
    oneChannelSet.Type           = GraphicTypes::TypeUnsignedByte;
    oneChannelSet.MinFilter      = GraphicTypes::SampleLinear;
    oneChannelSet.MagFilter      = GraphicTypes::SampleLinear;
    oneChannelSet.GenerateMipMap = false;

    // Init raw SSAO texture (bilinear filtering required for blur pass)
    m_rawSsaoRt->Settings(oneChannelSet);
    m_rawSsaoRt->ReconstructIfNeeded(renderWidth, renderHeight);

    m_ssaoFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_rawSsaoRt);

    // Init blurred output render target (consumed by forward pass)
    TextureSettings blurOutSet = oneChannelSet;
    blurOutSet.MinFilter       = GraphicTypes::SampleNearest;
    blurOutSet.MagFilter       = GraphicTypes::SampleNearest;
    m_ssaoTexture->Settings(blurOutSet);
    m_ssaoTexture->ReconstructIfNeeded(renderWidth, renderHeight);

    m_blurFramebuffer->ReconstructIfNeeded({renderWidth, renderHeight, false, false});
    m_blurFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_ssaoTexture);

    TextureSettings depthSet = blurOutSet;
    depthSet.InternalFormat  = GraphicTypes::FormatR16F;
    depthSet.Type            = GraphicTypes::TypeFloat;
    m_depthRt->Settings(depthSet);
    m_depthRt->ReconstructIfNeeded(fullWidth, fullHeight);

    m_depthFramebuffer->ReconstructIfNeeded({fullWidth, fullHeight, false, false});
    m_depthFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_depthRt);

    m_depthPass->m_params.frameBuffer      = m_depthFramebuffer;
    m_depthPass->m_params.clearFrameBuffer = GraphicBitFields::None;
    m_depthPass->SetFragmentShader(m_depthShader, GetRenderer());

    // Set shader define for kernel size when it changes.
    if (m_params.KernelSize != m_currentKernelSize)
    {
      m_ssaoShader->Init();
      m_ssaoShader->SetDefine("KERNEL_SIZE", std::to_string(m_params.KernelSize));
    }

    m_quadPass->m_params.frameBuffer      = m_ssaoFramebuffer;
    m_quadPass->m_params.clearFrameBuffer = GraphicBitFields::None;

    m_quadPass->SetFragmentShader(m_ssaoShader, GetRenderer());

    if (!m_calcPassDataBufferInitialized)
    {
      m_calcPassDataBuffer.Init(7);
      m_calcPassDataBufferInitialized = true;
    }

    if (m_params.KernelSize != m_currentKernelSize || m_prevSpread != m_params.spread)
    {
      for (int i = 0; i < m_params.KernelSize; i++)
      {
        m_calcPassDataBuffer.m_data.samples[i] = Vec4(m_ssaoKernel[i], 0.0f);
      }
      m_prevSpread = m_params.spread;
    }

    const Mat4& proj                              = m_params.Cam->GetProjectionMatrix();
    m_calcPassDataBuffer.m_data.inverseProjection = glm::inverse(proj);

    // Precompute projection params.
    // projParams = (P00, P11, P20, P21)
    // clip.x = P00*x_view + P20*z_view, clip.y = P11*y_view + P21*z_view, w_clip = -z_view
    m_calcPassDataBuffer.m_data.projParams        = Vec4(proj[0][0], proj[1][1], proj[2][0], proj[2][1]);

    // Stored as Mat4 (std140 mat3 padding would be 48 bytes anyway); shader extracts mat3().
    m_calcPassDataBuffer.m_data.normalToView      = Mat4(Mat3(m_params.Cam->GetViewMatrix()));

    // .z and .w carry what the shader needs to keep its sample count local on screen: the target
    // height, and the pixel budget the world radius is clamped to.
    m_calcPassDataBuffer.m_data.radiusBiasAndPad =
        Vec4(m_params.Radius, m_params.Bias, (float) renderHeight, MaxRadiusPixels);

    // Setup blur pass
    m_blurPass->m_params.frameBuffer              = m_blurFramebuffer;
    m_blurPass->m_params.clearFrameBuffer         = GraphicBitFields::None;

    m_blurPass->SetFragmentShader(m_blurShader, GetRenderer());

    if (!m_blurPassDataBufferInitialized)
    {
      m_blurPassDataBuffer.Init(7);
      m_blurPassDataBufferInitialized = true;
    }
    m_blurPassDataBuffer.m_data.texelSizeAndPad = Vec4(1.0f / renderWidth, 1.0f / renderHeight, 0.0f, 0.0f);
  }

  void SSAOPass::PostRender()
  {
    TK_PROFILE_FUNCTION();

    m_currentKernelSize = m_params.KernelSize;
    Pass::PostRender();
  }

  void SSAOPass::GenerateSSAONoise()
  {
    if (m_prevSpread != m_params.spread)
    {
      GenerateRandomSamplesInHemisphere(m_maximumKernelSize, m_params.spread, m_ssaoKernel);
    }
  }

} // namespace ToolKit