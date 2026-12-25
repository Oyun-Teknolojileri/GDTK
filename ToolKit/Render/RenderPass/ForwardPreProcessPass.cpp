/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

// Purpose of this pass is exporting forward depths and normals before SSAO pass

#include "ForwardPreProcessPass.h"
#include "EngineSettings.h"

#include "Mesh.h"
#include "Shader.h"
#include "Profiler.h"

#include <algorithm>

#include "DebugNew.h"

namespace ToolKit
{

  ForwardPreProcessPass::ForwardPreProcessPass() : Pass("ForwardPreProcessPass")
  {
    m_framebuffer          = MakeNewPtr<Framebuffer>("ForwardPreProcessFB");
    m_resolveFramebuffer   = MakeNewPtr<Framebuffer>("ForwardPreProcessResolveFB");

    m_linearMaterial       = MakeNewPtr<Material>();
    ShaderPtr vertexShader = GetShaderManager()->Create<Shader>(ShaderPath("forwardPreProcessVert.shader", true));
    m_linearMaterial->SetVertexShaderVal(vertexShader);

    ShaderPtr fragmentShader = GetShaderManager()->Create<Shader>(ShaderPath("forwardPreProcess.shader", true));
    m_linearMaterial->SetFragmentShaderVal(fragmentShader);
    m_linearMaterial->Init();

    TextureSettings set           = {};
    set.WarpS                     = GraphicTypes::UVClampToEdge;
    set.WarpT                     = GraphicTypes::UVClampToEdge;
    set.InternalFormat            = GraphicTypes::FormatRGBA16F;
    set.Format                    = GraphicTypes::FormatRGBA;
    set.Type                      = GraphicTypes::TypeFloat;
    set.GenerateMipMap            = false;
    m_normalDepthRt               = MakeNewPtr<RenderTarget>(128, 128, set, "NormalDepthRT");

    // FuncLess is correct here: this pass renders into a freshly cleared depth buffer with
    // no prior writes from any other pass, and is itself the writer of that buffer.
    m_passState.depthTestEnabled  = true;
    m_passState.depthWriteEnabled = true;
    m_passState.depthFunction     = CompareFunctions::FuncLess;
  }

  void ForwardPreProcessPass::InitBuffers(int width, int height, MsaaSampleCount sampleCount, bool shareDepth)
  {
    const FramebufferSettings& fbs = m_framebuffer->GetSettings();

    // The frame's depth is worth sharing - it is what gives this pass its early z test - but only while
    // the buffers agree with the frame in size: a framebuffer whose attachments differ in size is
    // incomplete in GL ES. A reduced pre process target therefore gets a depth buffer of its own.
    //
    // A frame whose samples live in a shadow buffer gets its own depth buffer too, on top of that. A
    // multisampled render to texture target keeps its samples beside the texture and resolves them when
    // the framebuffer that wrote them is unbound, so one depth attachment written by two framebuffers -
    // this one and the frame's - is resolved twice, in an order the driver picks. On Mali the two resolves
    // alternate: every other frame is lit as if the environment were a low resolution capture of the
    // scene instead of the sky, everywhere in the picture. The buffer this pass allocates instead is a
    // plain single sample depth buffer and this pass is its only writer.
    const FramebufferSettings& mainSettings = m_params.FrameBuffer->GetSettings();
    const bool shareFrameDepth = shareDepth && width == mainSettings.width && height == mainSettings.height;

    m_sharesFrameDepth         = shareFrameDepth;

    bool requiresReconstruct   = fbs.width != width || fbs.height != height || fbs.msaaCount != sampleCount ||
                                 fbs.useDefaultDepth == shareFrameDepth;

    if (requiresReconstruct)
    {
      m_framebuffer->DetachDepthTexture();
      m_framebuffer->ReconstructIfNeeded({width, height, false, !shareFrameDepth, sampleCount});

      if (m_framebuffer->IsMultiSampled())
      {
        m_resolveFramebuffer->ReconstructIfNeeded({width, height, false, false, MsaaSampleCount::x0});
      }

      TextureSettings rtSettings = m_normalDepthRt->Settings();
      rtSettings.msaaCount       = sampleCount;
      m_normalDepthRt->ReconstructIfNeeded(width, height, &rtSettings);

      m_framebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_normalDepthRt);
    }

    // Pass incoming depth buffer to create z buffer for early z test.
    if (shareFrameDepth)
    {
      if (DepthTexturePtr depth = m_params.FrameBuffer->GetDepthTexture())
      {
        if (depth != m_framebuffer->GetDepthTexture())
        {
          m_framebuffer->AttachDepthTexture(depth);
        }
      }
    }
  }

  void ForwardPreProcessPass::Render()
  {
    TK_PROFILE_FUNCTION();

    GetRenderer()->SetPassState(m_passState);

    // Transparent objects are left out: ambient occlusion and depth of field are meant for opaque ones only.
    RenderData* renderData = m_params.renderData;
    RenderRange(renderData->GetForwardOpaqueBegin(), renderData->GetForwardAlphaMaskedBegin(), false);
    RenderRange(renderData->GetForwardAlphaMaskedBegin(), renderData->GetForwardTranslucentBegin(), true);
  }

  void ForwardPreProcessPass::RenderRange(RenderJobItr begin, RenderJobItr end, bool masked)
  {
    TK_PROFILE_FUNCTION();

    RenderJobArray& jobs = m_params.renderData->jobs;

    m_draws.clear();
    for (RenderJobItr job = begin; job != end; job++)
    {
      PrepassDraw draw;
      draw.skinned      = job->Mesh->IsSkinned();
      draw.normalMapped = job->Material->GetCacheItem().NormalTextureInUse();
      draw.mesh         = job->Mesh;
      draw.material     = masked || draw.normalMapped || m_writeRoughness ? job->Material : nullptr;
      draw.cullMode     = job->Material->cullMode;
      draw.cullFlip     = job->requireCullFlip;
      draw.job          = int(job - jobs.begin());
      m_draws.push_back(draw);
    }

    std::sort(m_draws.begin(),
              m_draws.end(),
              [](const PrepassDraw& a, const PrepassDraw& b) -> bool
              { return a.Key() == b.Key() ? a.job < b.job : a.Key() < b.Key(); });

    for (auto& variants : m_programs)
    {
      for (GpuProgramPtr& program : variants)
      {
        program = nullptr;
      }
    }

    Renderer* renderer  = GetRenderer();
    const bool mayBatch = GetEngineSettings().m_graphics->GetInstancedBatchingVal();

    renderer->BeginDrawList();
    for (size_t first = 0; first < m_draws.size();)
    {
      const PrepassDraw& draw = m_draws[first];
      const RenderJob& job    = jobs[draw.job];
      renderer->BindProgram(ProgramFor(draw, masked));

      // A skinned mesh reads the bones of its own draw, so it never shares one.
      if (draw.skinned)
      {
        renderer->Render(job);
        first++;
        continue;
      }

      m_runInstances.clear();
      do
      {
        m_runInstances.emplace_back(jobs[m_draws[first].job].WorldTransform);
        first++;
      } while (mayBatch && first < m_draws.size() && m_draws[first].Key() == draw.Key());

      renderer->RenderInstances(job, m_runInstances.data(), (uint) m_runInstances.size());
    }
    renderer->EndDrawList();
  }

  const GpuProgramPtr& ForwardPreProcessPass::ProgramFor(const PrepassDraw& draw, bool masked)
  {
    GpuProgramPtr& program = m_programs[draw.skinned ? 1 : 0][draw.normalMapped ? 1 : 0];
    if (program == nullptr)
    {
      // No other pass uses these two shaders, so the defines stay as the last program left them.
      ShaderPtr vert      = m_linearMaterial->GetVertexShaderVal();
      ShaderPtr frag      = m_linearMaterial->GetFragmentShaderVal();
      const bool textured = masked || draw.normalMapped || m_writeRoughness;

      vert->SetDefine("Skinned", draw.skinned ? "1" : "0");
      vert->SetDefine("PER_DRAW_INSTANCES", draw.skinned ? "0" : "1");
      vert->SetDefine("NormalMapped", draw.normalMapped ? "1" : "0");
      vert->SetDefine("Textured", textured ? "1" : "0");
      frag->SetDefine("NormalMapped", draw.normalMapped ? "1" : "0");
      frag->SetDefine("DrawAlphaMasked", masked ? "1" : "0");
      frag->SetDefine("Roughness", m_writeRoughness ? "1" : "0");

      program = GetRenderer()->GetGpuProgramManager()->CreateProgram(vert, frag);
    }

    return program;
  }

  void ForwardPreProcessPass::PreRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PreRender();

    Renderer* renderer           = GetRenderer();

    // Nobody reads a depth buffer of this pass's own once it ends, nor samples that were resolved into another texture.
    // Where the driver resolves the target itself, the target is that texture and has to stay.
    const bool dropSamples       = m_framebuffer->IsMultiSampled() && !ResolvedByDriver();
    GraphicBitFields discardBits = dropSamples ? GraphicBitFields::ColorBits : GraphicBitFields::None;
    if (!m_sharesFrameDepth)
    {
      discardBits = dropSamples ? GraphicBitFields::AllBits : GraphicBitFields::DepthStencilBits;
    }

    renderer->SetFramebuffer(m_framebuffer, GraphicBitFields::AllBits, Vec4(0.0f), discardBits);
    renderer->SetCamera(m_params.Cam, true);
  }

  void ForwardPreProcessPass::PostRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PostRender();

    // Without a resolve the later passes sample the target itself, see Texture::GetResolvedTexture.
    if (m_framebuffer->IsMultiSampled() && !ResolvedByDriver())
    {
      Renderer* renderer = GetRenderer();
      renderer->ResolveFramebuffer(m_framebuffer,
                                   m_resolveFramebuffer,
                                   {(int) Framebuffer::Attachment::ColorAttachment0});
    }
    GetRenderer()->FinishPass();
  }

  bool ForwardPreProcessPass::ResolvedByDriver()
  {
    return GetRenderer()->GetBackend()->UsesMultisampledRenderToTexture();
  }

} // namespace ToolKit
