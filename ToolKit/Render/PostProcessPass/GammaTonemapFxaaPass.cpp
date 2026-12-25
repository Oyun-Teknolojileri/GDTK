/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "GammaTonemapFxaaPass.h"

#include "Material.h"
#include "Profiler.h"

#include <DebugNew.h>

namespace ToolKit
{

  GammaTonemapFxaaPass::GammaTonemapFxaaPass() : Pass("GammaTonemapFxaaPass")
  {
    m_quadPass          = MakeNewPtr<FullQuadPass>();
    m_processTexture    = MakeNewPtr<RenderTarget>();
    m_postProcessShader = GetShaderManager()->Create<Shader>(ShaderPath("gammaTonemapFxaa.shader", true));
  }

  void GammaTonemapFxaaPass::PreRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PreRender();

    Renderer* renderer         = GetRenderer();
    FramebufferPtr destination = m_params.frameBuffer;
    FramebufferPtr source      = m_params.sourceFrameBuffer != nullptr ? m_params.sourceFrameBuffer : destination;

    if (source == nullptr)
    {
      TK_ERR("GammaTonemapFxaaPass: no source framebuffer to composite.");
      return;
    }

    RenderTargetPtr srcTexture     = source->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0);

    // Reading the attachment this pass writes is a feedback loop, so the in-place case composites
    // through a copy of the whole target. A destination that is something else - the window sized
    // target the game renderer composites into - is sampled directly and that copy is not made.
    RenderTargetPtr sampledTexture = srcTexture;
    if (destination == source)
    {
      m_processTexture->ReconstructIfNeeded(srcTexture->m_width, srcTexture->m_height, &srcTexture->Settings());
      renderer->CopyTexture(srcTexture, m_processTexture);
      sampledTexture = m_processTexture;
    }

    m_quadPass->m_material->SetDiffuseTextureVal(sampledTexture);
    m_quadPass->SetFragmentShader(m_postProcessShader, renderer);

    m_quadPass->m_params.frameBuffer      = destination;

    // Color and stencil only. A full quad writes every color pixel of the target, so the depth of a
    // composite pass is not in its way, and the frame's depth is still wanted after the pass: the light
    // occlusion grid reduces it to one value per block at the start of the next frame, before any pass of
    // that frame runs. Clearing depth here left the grid reading the clear value on every block, which is
    // what a depth buffer of nothing but far plane looks like from the outside.
    m_quadPass->m_params.clearFrameBuffer = GraphicBitFields::ColorStencilBits;

    // Push parameters through the pass-specific UBO. Lazy-init the buffer on the first PreRender
    //   the renderer/backend may not be live in the constructor.
    if (!m_passDataBufferInitialized)
    {
      m_passDataBuffer.Init(7);
      m_passDataBufferInitialized = true;
    }
    GammaTonemapFxaaPassDataLayout& ubo = m_passDataBuffer.m_data;
    ubo.enableFlags                     = IVec4((int) m_params.enableFxaa,
                                                (int) m_params.enableTonemapping,
                                                (int) m_params.enableGammaCorrection,
                                                (int) (m_params.glow != nullptr));
    ubo.screenSizeAndPad                = Vec4(m_params.screenSize, 0.0f, 0.0f);
    ubo.tonemapParams                   = Vec4((float) (uint) m_params.tonemapMethod, m_params.gamma, 0.0f, 0.0f);
    m_passDataBuffer.Invalidate();
    m_passDataBuffer.Map();
  }

  void GammaTonemapFxaaPass::Render()
  {
    TK_PROFILE_FUNCTION();

    // Stage slot 7's UBO into the sub-pass's PassRequirements so the descriptor set
    // picks up this buffer when the quad's program binds. Without this, earlier passes
    // (ForwardPreProcess, SSAO, DoF) that share slot 7 with their own buffers can
    // leave the Vulkan descriptor set pointing at the wrong VkBuffer by the time
    // GammaTonemapFxaa runs.
    PassRequirements& qreq = m_quadPass->GetRequirements();
    qreq.customUbos[7]     = &m_passDataBuffer.GetBuffer();

    // The slot always holds a texture of this pass. Left alone, it could still hold the target the quad draws into.
    qreq.semanticTextures["s_glow"] =
        m_params.glow != nullptr ? m_params.glow : m_quadPass->m_material->GetDiffuseTextureVal();

    RenderSubPass(m_quadPass);
  }

  void GammaTonemapFxaaPass::PostRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PostRender();
  }

  bool GammaTonemapFxaaPass::IsEnabled()
  {
    return m_params.enableFxaa || m_params.enableGammaCorrection || m_params.enableTonemapping;
  }

} // namespace ToolKit