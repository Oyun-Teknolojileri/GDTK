/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ForwardPass.h"

#include "EngineSettings.h"
#include "Light.h"
#include "LightmapComponent.h"
#include "Material.h"
#include "Mesh.h"
#include "Pass.h"
#include "Profiler.h"
#include "Shader.h"
#include "ToolKit.h"

#include "DebugNew.h"

namespace ToolKit
{
  ForwardRenderPass::ForwardRenderPass() : Pass("ForwardRenderPass")
  {
    ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;

    // The master switch wins over the filter setting: with nothing casting a shadow the whole
    // sampling path is dead code, and it is not free dead code - it is twelve of this shader's
    // twenty eight texture fetches and twenty of its eighty spill bytes on the reference phone.
    m_shadowPCF               = shadows->GetCastShadowVal() ? shadows->GetShadowPCFVal().GetValue<int>() : 0;

    m_programConfigMat        = GetMaterialManager()->GetCopyOfDefaultMaterial();

    ShaderPtr fragmentShader  = m_programConfigMat->GetFragmentShaderVal();
    fragmentShader->SetDefine("ShadowPCF", std::to_string(m_shadowPCF));

    m_cascadeBlend = shadows->GetCascadeBlendVal() ? 1 : 0;
    fragmentShader->SetDefine("CascadeBlend", std::to_string(m_cascadeBlend));

    m_cascadeCount = shadows->GetCascadeCountVal();
    fragmentShader->SetDefine("CascadeCount", std::to_string(m_cascadeCount));

    m_castShadow = shadows->GetCastShadowVal() ? 1 : 0;
    fragmentShader->SetDefine("CastShadow", std::to_string(m_castShadow));

    // Opaque + alpha-masked passive defaults. Lequal so a z-prepassed depth buffer keeps
    // exactly the visible fragments; depth write on so non-prepassed scenes still build
    // a correct z buffer.
    m_opaquePassState.depthFunction          = CompareFunctions::FuncLequal;
    m_opaquePassState.depthWriteEnabled      = true;
    m_opaquePassState.depthTestEnabled       = true;

    // Translucent passive defaults. Lequal matches the opaque path; depth write off so
    // back-to-front draws don't self-occlude.
    m_translucentPassState.depthFunction     = CompareFunctions::FuncLequal;
    m_translucentPassState.depthWriteEnabled = false;
    m_translucentPassState.depthTestEnabled  = true;
  }

  void ForwardRenderPass::Render()
  {
    TK_PROFILE_FUNCTION();

    // Pre-bind the slot-7 custom UBO (if any - set via m_requirements.customUbos by the
    // caller's onPreRender callback, typically the Grid's UBO). Doing this once at the
    // top of Render() means every subsequent renderer->Render(job) sees a descriptor set
    // already pointed at the right VkBuffer, so the grid material's draw picks up its
    // GridPassData without needing per-job rebinds.
    //
    // Pass-level passive state is also stamped in once; per-job bits (cull, blend,
    // alphaMask) are merged from the job's material inside Renderer::Render.
    m_requirements.frameBuffer    = m_params.FrameBuffer;
    m_requirements.clearBits      = m_params.clearBuffer;
    m_requirements.passState      = m_opaquePassState;
    m_requirements.program        = nullptr; // let Apply build from vert/frag below

    // We don't have a single vert/frag here (ForwardRenderPass builds programs
    // dynamically per-config-material). Pull vert/frag from m_programConfigMat so
    // ApplyRequirements has a valid program. For jobs that override the material
    // (shader materials, two-sided translucent), the per-job renderer->Render path
    // rebinds with the right program internally - the customUbos binding we set
    // here survives across those rebinds.
    m_requirements.fragmentShader = m_programConfigMat->GetFragmentShaderVal();
    m_requirements.vertexShader   = m_programConfigMat->GetVertexShaderVal();

    ApplyRequirements(GetRenderer());

    RenderOpaque(m_params.renderData);
    RenderTranslucent(m_params.renderData);
  }

  void ForwardRenderPass::PreRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PreRender();

    // Set self data.
    Renderer* renderer = GetRenderer();

    // Kept in the requirements because Render binds the frame buffer once more through them, and that bind is
    // the one FinishPass goes by.
    m_requirements.discardBits =
        m_params.invalidateDepthBuffer ? GraphicBitFields::DepthStencilBits : GraphicBitFields::None;

    renderer->SetFramebuffer(m_params.FrameBuffer, m_params.clearBuffer, Vec4(0.0f), m_requirements.discardBits);
    renderer->SetCamera(m_params.Cam, !m_params.keepCameraLens);

    if (m_params.onPreRender)
    {
      m_params.onPreRender();
    }
  }

  void ForwardRenderPass::PostRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PostRender();

    Renderer* renderer = GetRenderer();

    // The pass ends before the resolve. The resolve reads the frame buffer, which makes a tile based gpu write
    // out every attachment that still holds something, so a depth thrown away after it has already been paid for.
    renderer->FinishPass();

    // Resolve render target if necessary.
    if (m_params.FrameBuffer->IsMultiSampled() && m_params.resolveFrameBuffer != nullptr)
    {
      renderer->ResolveFramebuffer(m_params.FrameBuffer,
                                   m_params.resolveFrameBuffer,
                                   {(int) Framebuffer::Attachment::ColorAttachment0});
    }
  }

  namespace
  {
    /** IndirectLight values of defaultFragment.shader. */
    constexpr int IndirectNone            = 0;
    constexpr int IndirectLightmap        = 1;
    constexpr int IndirectProbe           = 2;
    constexpr const char* IndirectRuntime = "3"; // Decided in the shader; what every other user gets.

    /**
     * The baked indirect light a job reads. Mirrors the per draw block Renderer fills: a lightmap with
     * an atlas wins, otherwise the probe volume the job sits in. The shader still checks the per draw
     * flags, so a probe volume whose textures are not ready yet reads as no probe, as before.
     *
     * The probe density view is the exception: it shows the probe volume's level on every surface the
     * volume covers, and a lightmapped surface reads no probe, so the view painted a lightmapped scene
     * grey from end to end. With the view on, a job in a volume takes the probe variant.
     */
    int IndirectLightOf(const RenderJob& job, bool probeDensityView)
    {
      if (probeDensityView && job.ProbeVolume != nullptr)
      {
        return IndirectProbe;
      }
      if (job.Lightmap != nullptr && job.Lightmap->GetAtlasTexture() != nullptr)
      {
        return IndirectLightmap;
      }
      if (job.ProbeVolume != nullptr)
      {
        return IndirectProbe;
      }
      return IndirectNone;
    }

    /** Whether a point or spot light reaches the job. Every directional light is in the list as well. */
    bool HasLocalLight(const RenderJob& job)
    {
      return std::any_of(job.lights.begin(),
                         job.lights.end(),
                         [](Light* light) -> bool { return light->GetLightType() != Light::LightType::Directional; });
    }
  } // namespace

  void ForwardRenderPass::BuildPrograms()
  {
    // The programs are built where they are first needed, not here: the instanced and the per object
    // program of a range must share its fragment defines, so the range's defines are set first and the
    // programs of the previous range are dropped. Building the instanced one once in ConfigureProgram
    // left the masked range batched with DrawAlphaMasked = 0, so an instanced masked mesh filled the
    // holes its mask cuts and wrote depth where it is transparent.
    for (auto& vertexVariant : m_programs)
    {
      for (auto& indirectVariant : vertexVariant)
      {
        for (GpuProgramPtr& program : indirectVariant)
        {
          program = nullptr;
        }
      }
    }
  }

  GpuProgramPtr ForwardRenderPass::ProgramFor(const RenderJob& job, bool instanced)
  {
    // Renderer marks a draw skinned exactly when its mesh is (Renderer::FeedUniforms), and a
    // skinned mesh never shares an instanced draw.
    const bool skinned           = !instanced && job.Mesh->IsSkinned();
    const int vertex             = instanced ? 1 : (skinned ? 2 : 0);
    const int indirect           = IndirectLightOf(job, m_probeGIDensity == 1);
    const int localLights        = HasLocalLight(job) ? 1 : 0;

    GpuProgramPtr* programs      = m_programs[vertex][indirect];
    const GpuProgramPtr& program = programs[localLights];
    if (program != nullptr)
    {
      return program;
    }

    // The defines are flipped on the shared shaders, the program is created (and cached under that
    // state), and the defines are put back so every other user of the shaders still builds the per
    // object program that decides the indirect light and the lights at run time.
    ShaderPtr frag = m_programConfigMat->GetFragmentShaderVal();
    ShaderPtr vert = m_programConfigMat->GetVertexShaderVal();

    frag->SetDefine("IndirectLight", std::to_string(indirect));
    frag->SetDefine("SSAO", m_occlusionInRange ? "1" : "0");
    frag->SetDefine("SingleDirectionalLight", GetRenderer()->GetDirectionalLightCount() <= 1 ? "1" : "0");
    vert->SetDefine("Skinned", skinned ? "1" : "0");
    if (instanced)
    {
      vert->SetDefine("INSTANCE_TABLE", "1");
    }

    // In a scene with point or spot lights the program this job does not need is built along with its own. The
    // game would otherwise stop for that compile the moment a lamp reaches an object for the first time.
    for (int variant = 0; variant < LocalLightVariantCount; variant++)
    {
      if (variant == localLights || m_params.sceneHasLocalLights)
      {
        frag->SetDefine("LocalLights", std::to_string(variant));
        programs[variant] = GetRenderer()->GetGpuProgramManager()->CreateProgram(vert, frag);
      }
    }

    if (instanced)
    {
      vert->SetDefine("INSTANCE_TABLE", "0");
    }
    vert->SetDefine("Skinned", "1");
    frag->SetDefine("SSAO", "1");
    frag->SetDefine("SingleDirectionalLight", "0");
    frag->SetDefine("LocalLights", "1");
    frag->SetDefine("IndirectLight", IndirectRuntime);

    return program;
  }

  void ForwardRenderPass::RenderOpaque(RenderData* renderData)
  {
    TK_PROFILE_FUNCTION();

    // Adjust program configuration.
    ConfigureProgram();

    // Render opaque.
    ShaderPtr frag     = m_programConfigMat->GetFragmentShaderVal();

    // RenderOpaqueHelper binds this map for both opaque ranges; without one the lookup is compiled out.
    m_occlusionInRange = m_params.SsaoTexture != nullptr;

    frag->SetDefine("DrawAlphaMasked", "0");
    BuildPrograms();

    RenderJobItr begin = renderData->GetForwardOpaqueBegin();
    RenderJobItr end   = renderData->GetForwardAlphaMaskedBegin();
    RenderOpaqueHelper(renderData, begin, end);

    // Render alpha masked.
    frag->SetDefine("DrawAlphaMasked", "1");
    BuildPrograms();

    begin = renderData->GetForwardAlphaMaskedBegin();
    end   = renderData->GetForwardTranslucentBegin();
    RenderOpaqueHelper(renderData, begin, end);
  }

  void ForwardRenderPass::RenderTranslucent(RenderData* renderData)
  {
    TK_PROFILE_FUNCTION();

    ConfigureProgram();

    // Disable SSAO for translucent objects. The SSAO texture contains occlusion
    // from opaque geometry only, applying it to translucent surfaces causes
    // background AO to bleed onto transparent objects (e.g. glass).
    Renderer* renderer = GetRenderer();
    renderer->SetAmbientOcclusionTexture(nullptr);
    m_occlusionInRange = false;

    ShaderPtr frag     = m_programConfigMat->GetFragmentShaderVal();
    frag->SetDefine("DrawAlphaMasked", "0");
    BuildPrograms();

    RenderJobItr begin = renderData->GetForwardTranslucentBegin();
    RenderJobItr end   = renderData->jobs.end();
    RenderJobProcessor::SortByDistanceToCamera(begin, end, m_params.Cam);

    if (begin != end)
    {
      renderer->SetPassState(m_translucentPassState);

      RenderState twoSidedState  = m_translucentPassState;
      twoSidedState.cullOverride = true;

      for (RenderJobArray::iterator job = begin; job != end; job++)
      {
        if (job->Material->IsShaderMaterial())
        {
          renderer->RenderWithProgramFromMaterial(*job);
        }
        else
        {
          renderer->BindProgram(ProgramFor(*job, false));

          if (job->Material->cullMode == CullingType::TwoSided)
          {
            // Two-sided translucent: draw back faces first then front. cullOverride forces the
            // cull mode without touching the shared material - the pass state restores itself at
            // the end of the iteration so the next job sees the standard translucent state.
            twoSidedState.cullOverrideMode = CullingType::Front;
            renderer->SetPassState(twoSidedState);
            renderer->Render(*job);

            twoSidedState.cullOverrideMode = CullingType::Back;
            renderer->SetPassState(twoSidedState);
            renderer->Render(*job);

            renderer->SetPassState(m_translucentPassState);
          }
          else
          {
            renderer->Render(*job);
          }
        }
      }
    }
  }

  void ForwardRenderPass::RenderOpaqueHelper(RenderData* renderData, RenderJobItr begin, RenderJobItr end)
  {
    TK_PROFILE_FUNCTION();

    Renderer* renderer = GetRenderer();
    renderer->SetAmbientOcclusionTexture(m_params.SsaoTexture, m_params.SsaoStrength);

    renderer->SetPassState(m_opaquePassState);

    RenderOpaqueBatches(renderData, begin, end);
  }

  namespace
  {
    /** Two jobs can share a draw when nothing but their transform differs. */
    bool CanShareDraw(const RenderJob& a, const RenderJob& b)
    {
      if (a.Mesh != b.Mesh || a.Material != b.Material)
      {
        return false;
      }
      if (a.requireCullFlip != b.requireCullFlip)
      {
        return false;
      }
      if (a.EnvironmentVolume != b.EnvironmentVolume || a.SecondaryEnvironmentVolume != b.SecondaryEnvironmentVolume ||
          a.ProbeVolume != b.ProbeVolume || a.ProbeZones != b.ProbeZones)
      {
        return false;
      }
      if (a.Material->IsShaderMaterial() || a.Mesh->IsSkinned())
      {
        return false;
      }
      // A lightmapped job reads its own rectangle of the atlas from the per draw block, which an
      // instanced draw shares between all of its instances.
      if (a.Lightmap != nullptr || b.Lightmap != nullptr)
      {
        return false;
      }
      if (a.lights.size() != b.lights.size())
      {
        return false;
      }
      for (size_t i = 0; i < a.lights.size(); i++)
      {
        if (a.lights[i] != b.lights[i])
        {
          return false;
        }
      }
      return true;
    }
  } // namespace

  void ForwardRenderPass::RenderOpaqueBatches(RenderData* renderData, RenderJobItr begin, RenderJobItr end)
  {
    TK_PROFILE_FUNCTION();

    Renderer* renderer   = GetRenderer();
    RenderJobArray& jobs = renderData->jobs;
    const int first      = int(begin - jobs.begin());
    const int last       = int(end - jobs.begin());

    // Runs of consecutive jobs that can share a draw. The jobs are sorted by material, so these
    // runs are long for the usual case of many objects of one type.
    const bool mayBatch  = GetEngineSettings().m_graphics->GetInstancedBatchingVal();

    // Every draw the range produces, in the order the jobs are in. Batching is allowed to make a run of
    // them cheaper, never to move them: the order decides which surface wins where two of them meet at the
    // same depth, and the scene query that fills the job array does not promise the same order on two
    // frames. Drawing the runs first and the leftover jobs afterwards reordered the frame, so a pair of
    // surfaces at equal depth swapped winners whenever the order moved under it.
    struct DrawRun
    {
      int begin          = 0; //!< First job, as an index into jobs.
      int count          = 0; //!< 1 for a job that could not share a draw.
      uint firstInstance = 0; //!< Row in the instance table, for a shared draw.
    };

    std::vector<DrawRun> draws;
    uint instanceCount = 0;
    for (int i = first; i < last;)
    {
      int j = i + 1;
      while (mayBatch && j < last && CanShareDraw(jobs[i], jobs[j]))
      {
        j++;
      }

      const int count = j - i;
      if (count > 1)
      {
        draws.push_back({i, count, instanceCount});
        instanceCount += (uint) count;
      }
      else
      {
        draws.push_back({i, 1, 0u});
      }
      i = j;
    }

    // Pack every batched transform first, then upload once: the table is one texture for the
    // whole pass, not one per run.

    if (instanceCount > 0)
    {
      const int texelCount = instanceCount * InstanceTexelsPerItem;
      const int rows       = glm::max(1, (texelCount + InstanceTexWidth - 1) / InstanceTexWidth);
      m_instanceData.assign(size_t(rows) * size_t(InstanceTexWidth) * 4, 0.0f);

      for (const DrawRun& draw : draws)
      {
        // Only a shared draw owns rows. A lone job is drawn per object and reads its transform from the
        // per draw block, so packing it here would overwrite the first shared draw's row with it.
        if (draw.count < 2)
        {
          continue;
        }

        for (int k = 0; k < draw.count; k++)
        {
          const Mat4& m       = jobs[draw.begin + k].WorldTransform;
          const Mat4 normal   = glm::transpose(glm::inverse(m));
          const uint instance = draw.firstInstance + (uint) k;
          float* out          = m_instanceData.data() + size_t(instance) * InstanceTexelsPerItem * 4;

          for (int c = 0; c < 4; c++)
          {
            out[c * 4 + 0]      = m[c].x;
            out[c * 4 + 1]      = m[c].y;
            out[c * 4 + 2]      = m[c].z;
            out[c * 4 + 3]      = m[c].w;
            out[16 + c * 4 + 0] = normal[c].x;
            out[16 + c * 4 + 1] = normal[c].y;
            out[16 + c * 4 + 2] = normal[c].z;
            out[16 + c * 4 + 3] = normal[c].w;
          }
        }
      }

      if (m_instanceTable == nullptr || m_instanceTable->m_height != rows)
      {
        TextureSettings settings;
        settings.Target         = GraphicTypes::Target2D;
        settings.WarpS          = GraphicTypes::UVClampToEdge;
        settings.WarpT          = GraphicTypes::UVClampToEdge;
        settings.InternalFormat = GraphicTypes::FormatRGBA32F;
        settings.Format         = GraphicTypes::FormatRGBA;
        settings.Type           = GraphicTypes::TypeFloat;

        m_instanceTable         = MakeNewPtr<DataTexture>(InstanceTexWidth, rows, settings, "ForwardInstanceTable");
        m_instanceTable->Init(m_instanceData.data());
      }
      else
      {
        m_instanceTable->Map(m_instanceData.data());
      }

      renderer->SetInstanceData(m_instanceTable);
    }

    // The range is drawn in the order it is in, one draw per entry: a shared draw through the instanced
    // program and the table, a lone job through the per object one. Switching program instead of order is
    // what keeps the frame identical to the one the per object path would have produced.
    for (const DrawRun& draw : draws)
    {
      if (draw.count > 1)
      {
        // A run shares its probe volume and is never lightmapped (CanShareDraw), so its first job
        // picks the indirect light variant for all of it.
        if (GpuProgramPtr instanced = ProgramFor(jobs[draw.begin], true))
        {
          renderer->BindProgram(instanced);
          renderer->RenderBatch(jobs[draw.begin], (uint) draw.count, draw.firstInstance);
          continue;
        }
      }

      // A lone job, or a run whose instanced program failed to build: per object draws, in order.
      for (int k = 0; k < draw.count; k++)
      {
        RenderJob& job = jobs[draw.begin + k];
        if (job.Material->IsShaderMaterial())
        {
          renderer->RenderWithProgramFromMaterial(job);
        }
        else
        {
          renderer->BindProgram(ProgramFor(job, false));
          renderer->Render(job);
        }
      }
    }

    if (instanceCount > 0)
    {
      renderer->SetInstanceData(nullptr);
    }
  }

  void ForwardRenderPass::ConfigureProgram()
  {
    const ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;
    ShaderPtr frag                  = m_programConfigMat->GetFragmentShaderVal();

    // Same rule as the constructor, and it has to be re-derived every frame because the master
    // switch can turn the path off after the filter was already compiled in.
    int shadowPCF                   = shadows->GetCastShadowVal() ? shadows->GetShadowPCFVal().GetValue<int>() : 0;
    if (shadowPCF != m_shadowPCF)
    {
      m_shadowPCF = shadowPCF;
      frag->SetDefine("ShadowPCF", std::to_string(m_shadowPCF));
    }
    const int cascadeBlend = shadows->GetCascadeBlendVal() ? 1 : 0;
    if (cascadeBlend != m_cascadeBlend)
    {
      m_cascadeBlend = cascadeBlend;
      frag->SetDefine("CascadeBlend", std::to_string(m_cascadeBlend));
    }

    const int cascadeCount = shadows->GetCascadeCountVal();
    if (cascadeCount != m_cascadeCount)
    {
      m_cascadeCount = cascadeCount;
      frag->SetDefine("CascadeCount", std::to_string(m_cascadeCount));
    }

    const int castShadow = shadows->GetCastShadowVal() ? 1 : 0;
    if (castShadow != m_castShadow)
    {
      m_castShadow = castShadow;
      frag->SetDefine("CastShadow", std::to_string(m_castShadow));
    }

    Renderer* renderer       = GetRenderer();

    const int probeGIDensity = renderer->m_probeGIDensity ? 1 : 0;
    if (probeGIDensity != m_probeGIDensity)
    {
      m_probeGIDensity = probeGIDensity;
      frag->SetDefine("ProbeGIDensity", std::to_string(m_probeGIDensity));
    }

    switch (renderer->m_shadingMode)
    {
      case ShadingMode::Lighting:
        frag->SetDefine("ShadingMode", "1");
        break;
      case ShadingMode::Albedo:
        frag->SetDefine("ShadingMode", "2");
        break;
      case ShadingMode::Normal:
        frag->SetDefine("ShadingMode", "3");
        break;
      case ShadingMode::Metallic:
        frag->SetDefine("ShadingMode", "4");
        break;
      case ShadingMode::Roughness:
        frag->SetDefine("ShadingMode", "5");
        break;
      default:
      case ShadingMode::None:
        frag->SetDefine("ShadingMode", "0");
        break;
    }
  }

} // namespace ToolKit
