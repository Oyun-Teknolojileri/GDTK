/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Renderer.h"

#include "AABBOverrideComponent.h"
#include "Camera.h"
#include "DirectionComponent.h"
#include "Drawable.h"
#include "EngineSettings.h"
#include "EnvironmentComponent.h"
#include "ForwardSceneRenderPath.h"
#include "Framebuffer.h"
#include "GradientSky.h"
#include "LightmapComponent.h"
#include "Logger.h"
#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "Node.h"
#include "Pass.h"
#include "Profiler.h"
#include "RHI.h"
#include "RenderSystem.h"
#include "Scene.h"
#include "Shader.h"
#include "Skeleton.h"
#include "Stats.h"
#include "Surface.h"
#include "TKAssert.h"
#include "Texture.h"
#include "ToolKit.h"
#include "UIManager.h"
#include "Viewport.h"

#include <cstring>
#include <limits>

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    /** Share of the baked directional (L1) probe term the lookup applies: all of it. */
    constexpr float FullProbeDirectional = 1.0f;
  } // namespace

  Renderer::Renderer()
  {
    m_activePointLightIndices.fill(-1);
    m_activeSpotLightIndices.fill(-1);

    // Get global buffers.
    m_globalGpuBuffers = Main::GetInstance()->m_gpuBuffers;
  }

  void Renderer::BeginRenderFrame()
  {
    m_globalGpuBuffers->graphicConstantBuffer.Map();
    m_drawnFrameBufferStats.clear();

    m_backend->BeginFrame();
  }

  void Renderer::EndRenderFrame()
  {
    SetAmbientOcclusionTexture(nullptr);
    SetScreenReflectionTexture(nullptr);
    m_sky               = nullptr;
    m_lightmapIntensity = 1.0f;

    for (const auto& pair : m_drawnFrameBufferStats)
    {
      if (pair.second > 0)
      {
        Stats::IncrementStat(FrameStatType::RenderPass);
      }
    }

    FinishPass();
  }

  void Renderer::InvalidateGraphicsConstants()
  {
    const GraphicSettingsPtr graphics                 = GetEngineSettings().m_graphics;
    const ShadowSettingsPtr shadows                   = graphics->m_shadows;

    GraphicConstantsGpuBuffer& graphicConstantsBuffer = m_globalGpuBuffers->graphicConstantBuffer;
    graphicConstantsBuffer.m_data.shadowDistance      = shadows->GetShadowMaxDistance();
    graphicConstantsBuffer.m_data.cascadeCount        = shadows->GetCascadeCountVal();
    graphicConstantsBuffer.m_data.shadowAtlasSize     = (float) shadows->GetShadowAtlasResolution();
    graphicConstantsBuffer.m_data.iblMaxReflectionLod = RHIConstants::SpecularIBLLods - 1;
    graphicConstantsBuffer.m_data.cascadeDistances    = *((Vec4*) &shadows->GetCascadeDistancesVal());

    // The last cascade has no end, and neither have the ones past it. A shader built for more cascades than there
    // are (CascadeCount in lighting.shader) then still finds the right one.
    const int lastCascade                             = glm::max(shadows->GetCascadeCountVal() - 1, 0);
    for (int i = lastCascade; i < (int) RHIConstants::MaxCascadeCount; i++)
    {
      graphicConstantsBuffer.m_data.cascadeDistances[i] = TK_FLT_MAX;
    }

    graphicConstantsBuffer.m_data.specularAntiAliasing =
        Vec4(graphics->GetSpecularAAAmountVal(), graphics->GetSpecularAALimitVal(), 0.0f, 0.0f);

    // The shadows fade out over the last tenth of their distance.
    constexpr float fadeStart                          = 0.9f;
    const float shadowDistance                         = graphicConstantsBuffer.m_data.shadowDistance;
    graphicConstantsBuffer.m_data.shadowFadeStart      = shadowDistance * fadeStart;
    graphicConstantsBuffer.m_data.shadowFadeScale      = 1.0f / (shadowDistance * (1.0f - fadeStart));
    graphicConstantsBuffer.m_data.shadowAtlasTexelSize = 1.0f / graphicConstantsBuffer.m_data.shadowAtlasSize;
    graphicConstantsBuffer.Invalidate();
  }

  void Renderer::Init()
  {
    m_uiCamera                      = MakeNewPtr<Camera>();
    m_oneColorAttachmentFramebuffer = MakeNewPtr<Framebuffer>("RendererOneColorFB");
    m_dummyDrawCube                 = MakeNewPtr<Cube>();

    m_gpuProgramManager             = new GpuProgramManager();
    m_gpuProgramManager->SetBackend(m_backend);
    m_gpuProgramManager->SetGpuBuffers(m_globalGpuBuffers);

    String renderer = m_backend->GetBackendRendererString();
    GetLogger()->Log(String("Graphics Card ") + renderer);

    // The forward shader numbers its samplers up to slot 17 and declares 15 of them, while GL ES 3.0
    // only guarantees 16 per stage; the unit numbers are bounded by the combined range instead. The
    // probe grid stacks its z slices into a texture that can outgrow the device's largest 2D texture.
    // Logging all three makes the budget of the target visible on the device itself, which is the
    // only place the mobile numbers can be read. This goes through Log() rather than TK_LOG because
    // that is the path that reaches Log.txt as well as the console.
    GetLogger()->Log(LogType::Memo,
                     "Texture units: %d bindable, %d samplers per fragment shader (engine slot table %u), "
                     "largest texture %d.",
                     GetMaxTextureUnits(),
                     m_backend->GetMaxFragmentSamplers(),
                     (uint) RHIConstants::TextureSlotCount,
                     GetMaxTextureSize());

    // Validate sRGB automatic encoding on backbuffer if enabled.
    RenderSystem* rsys = GetRenderSystem();
    if (rsys && rsys->m_backbufferFormatIsSRGB)
    {
      if (!m_backend->ValidateBackbufferSrgbEncoding())
      {
        rsys->m_backbufferFormatIsSRGB = false;
      }
    }

    m_backend->SetSrgbAutoEncoding(GetRenderSystem()->m_backbufferFormatIsSRGB);
    m_backend->SetDefaultClearColor(Vec4(0.0f, 0.0f, 0.0f, 1.0f));
  }

  Renderer::~Renderer()
  {
    // Release all GPU resource references before destroying backend.

    m_oneColorAttachmentFramebuffer = nullptr;
    m_gaussianBlurMaterial          = nullptr;
    m_averageBlurMaterial           = nullptr;
    m_atlasBlurMaterial             = nullptr;
    m_atlasBlurQuads                = nullptr;
    m_copyFrameBuffers.clear();
    m_copyMaterial     = nullptr;
    m_framebuffer      = nullptr;
    m_shadowAtlas      = nullptr;
    m_brdfLut          = nullptr;
    m_aoTexture        = nullptr;
    m_tempQuad         = nullptr;
    m_tempQuadMaterial = nullptr;
    m_dummyDrawCube    = nullptr;
    m_uiCamera         = nullptr;
    m_sky              = nullptr;
    m_currentProgram   = nullptr;

    m_gaussianBlurBuffer.Destroy();
    m_gaussianBlurBufferInitialized = false;
    m_atlasBlurBuffer.Destroy();
    m_atlasBlurBufferInitialized = false;

    m_cubemapEquirectBuffer.Destroy();
    m_cubemapEquirectBufferInitialized = false;
    m_preFilterEnvMapBuffer.Destroy();
    m_preFilterEnvMapBufferInitialized = false;

    m_gradientSkyboxBuffer.Destroy();
    m_gradientSkyboxBufferInitialized = false;

    SafeDel(m_gpuProgramManager);

    SafeDel(m_backend);
  }

  void Renderer::SrgbAutoEncoding(bool enable) { m_backend->SetSrgbAutoEncoding(enable); }

  int Renderer::GetMaxArrayTextureLayers()
  {
    if (m_maxArrayTextureLayers == -1)
    {
      m_maxArrayTextureLayers = m_backend->GetMaxArrayTextureLayers();
    }
    return m_maxArrayTextureLayers;
  }

  int Renderer::GetMaxTextureUnits()
  {
    if (m_maxTextureUnits == -1)
    {
      m_maxTextureUnits = m_backend->GetMaxTextureUnits();
    }
    return m_maxTextureUnits;
  }

  int Renderer::GetMaxTextureSize()
  {
    if (m_maxTextureSize == -1)
    {
      m_maxTextureSize = m_backend->GetMaxTextureSize();
    }
    return m_maxTextureSize;
  }

  void Renderer::SetPassState(const RenderState& state)
  {
    // Copy only passive fields; active fields are sourced from the material at draw time.
    m_passiveState.depthTestEnabled  = state.depthTestEnabled;
    m_passiveState.depthWriteEnabled = state.depthWriteEnabled;
    m_passiveState.depthFunction     = state.depthFunction;
    m_passiveState.stencilOperation  = state.stencilOperation;
    m_passiveState.colorMaskEnabled  = state.colorMaskEnabled;
    m_passiveState.depthClampEnabled = state.depthClampEnabled;
    m_passiveState.blendOverride     = state.blendOverride;
    m_passiveState.blendOverrideFunc = state.blendOverrideFunc;
    m_passiveState.cullOverride      = state.cullOverride;
    m_passiveState.cullOverrideMode  = state.cullOverrideMode;
  }

  void Renderer::SetCamera(CameraPtr camera, bool setLens)
  {
    TK_PROFILE_FUNCTION();

    if (setLens)
    {
      if (camera->IsOrtographic())
      {
        float width     = m_viewportRect.x * 0.5f;
        float height    = m_viewportRect.y * 0.5f;

        float camWidth  = camera->Right();
        float camHeight = camera->Top();

        if (glm::notEqual(camWidth, width) || glm::notEqual(camHeight, height))
        {
          camera->SetLens(-width, width, -height, height, camera->Near(), camera->Far());
        }
      }
      else
      {
        float aspect    = (float) m_viewportRect.x / (float) m_viewportRect.y;
        float camAspect = camera->Aspect();
        if (glm::notEqual(aspect, camAspect))
        {
          camera->SetLens(camera->Fov(), aspect, camera->Near(), camera->Far());
        }
      }
    }

    const CameraCacheItem& cameraCacheItem  = camera->GetCacheItem();

    // Check if buffer update is needed.
    bool updateGpuBuffer                    = cameraCacheItem.id != m_cameraCacheItem.id;
    updateGpuBuffer                        |= cameraCacheItem.version != m_cameraCacheItem.version;

    if (updateGpuBuffer)
    {
      // The listed draws are the ones of the camera before.
      FlushDrawList();

      m_cameraCacheItem                = cameraCacheItem;

      // Update gpu buffer.
      CameraGpuBuffer& cameraGpuBuffer = m_globalGpuBuffers->cameraGpuBuffer;
      cameraGpuBuffer.m_data           = m_cameraCacheItem.data;
      cameraGpuBuffer.Invalidate();
      cameraGpuBuffer.Map();

      Stats::IncrementStat(FrameStatType::CameraUpdate);
    }
  }

  void Renderer::Render(const RenderJob& job)
  {
    TK_PROFILE_FUNCTION();

    // A program that failed to compile comes back as a null program, and every step below reads it: the
    // sampler slots, the uniforms, the pipeline. Drawing without one used to walk into a null pointer, so a
    // shader error took the process down instead of leaving the object out of the frame. The compile failure
    // itself is reported by CreateProgram.
    if (m_currentProgram == nullptr)
    {
      return;
    }

    // Skeleton Component is used by all meshes of an entity.
    const auto& updateAndBindSkinningTextures = [&]()
    {
      if (!job.Mesh->IsSkinned())
      {
        return;
      }

      const SkeletonPtr& skel = static_cast<SkinMesh*>(job.Mesh)->m_skeleton;
      if (skel == nullptr)
      {
        return;
      }

      if (job.animData.currentAnimation != nullptr)
      {
        // animation.
        AnimationPlayer* animPlayer = GetAnimationPlayer();
        DataTexturePtr animTexture =
            animPlayer->GetAnimationDataTexture(skel->GetIdVal(), job.animData.currentAnimation->GetIdVal());

        if (animTexture != nullptr)
        {
          if (int slot = m_currentProgram->GetTextureSlot("s_skinningPose"); slot != -1)
            SetTexture((ubyte) slot, animTexture);
        }

        // animation to blend.
        if (job.animData.blendAnimation != nullptr)
        {
          animTexture = animPlayer->GetAnimationDataTexture(skel->GetIdVal(), job.animData.blendAnimation->GetIdVal());
          if (int slot = m_currentProgram->GetTextureSlot("s_blendWeights"); slot != -1)
            SetTexture((ubyte) slot, animTexture);
        }
      }
      else
      {
        if (int slot = m_currentProgram->GetTextureSlot("s_skinningPose"); slot != -1)
          SetTexture((ubyte) slot, skel->m_bindPoseTexture);
      }
    };

    // Make sure render data is initialized.
    job.Mesh->Init();
    job.Material->Init();

    // CPU-side state   no backend calls here, all read later by FeedUniforms.
    SetTransforms(job.WorldTransform);
    // A program that reads the geometry head of the per draw block alone, a shadow map or the pre process pass, has no
    // use for lights, environment or probes.
    const bool geometryOnly = m_currentProgram->m_perDrawDataSize == sizeof(PerDrawGeometryLayout);
    if (!geometryOnly)
    {
      SetLights(job.lights);
    }
    m_model                 = job.WorldTransform;

    // Compose the draw-time rasterizer state: passive bits come from the per-pass state set via
    // SetPassState, active bits come from the material itself. RenderState is no longer stored
    // on the material - it's transient pipeline data assembled here.
    RenderState state       = m_passiveState;
    state.cullMode          = job.Material->cullMode;
    state.blendFunction     = job.Material->blendFunction;
    state.drawType          = job.Material->drawType;
    state.alphaMaskTreshold = job.Material->alphaMaskTreshold;
    state.lineWidth         = job.Material->lineWidth;

    // Pass-level overrides win over the material's active fields. Used by shadow casters
    // (force blend=NONE) and two-sided translucent two-pass draws (force cull=Front then Back).
    if (m_passiveState.blendOverride)
    {
      state.blendFunction = m_passiveState.blendOverrideFunc;
    }
    if (m_passiveState.cullOverride)
    {
      state.cullMode = m_passiveState.cullOverrideMode;
    }

    if (job.requireCullFlip)
    {
      switch (state.cullMode)
      {
        case CullingType::Front:
          state.cullMode = CullingType::Back;
          break;
        case CullingType::Back:
          state.cullMode = CullingType::Front;
          break;
      }
    }

    // From here on the draw is recorded, FlushDrawList makes it. A clipped draw can not wait: its scissor is not part
    // of what the list keeps.
    if (job.clipEnabled)
    {
      FlushDrawList();
    }
    m_recordingDraw = true;

    updateAndBindSkinningTextures();
    SetMaterial(job.Material);
    if (!geometryOnly)
    {
      SetDataTextures(job);
    }

    // Apply post-pipeline explicit binding for utility passes. Must happen AFTER
    // SetMaterial / SetDataTextures so it can't be overwritten, but BEFORE Draw()
    // where FlushDescriptorState reads the state.
    for (const auto& pair : m_postPipelineTextures)
    {
      if (int slot = m_currentProgram->GetTextureSlot(pair.first.c_str()); slot != -1)
        SetTexture((ubyte) slot, pair.second);
    }

    const size_t alignment  = m_backend->GetPerDrawDataAlignment();
    const size_t dataOffset = (m_listedDrawData.size() + alignment - 1) / alignment * alignment;
    m_listedDrawData.resize(dataOffset);

    FeedUniforms(m_currentProgram, job);
    m_recordingDraw  = false;

    const Mesh* mesh = job.Mesh;

    DrawDesc desc;
    desc.mesh          = mesh;
    desc.vertexLayout  = mesh->m_vertexLayout;
    desc.indexed       = mesh->m_indexCount != 0;
    desc.elementCount  = desc.indexed ? mesh->m_indexCount : mesh->m_vertexCount;
    desc.type          = state.drawType;
    desc.instanceCount = glm::max(1u, m_batchInstanceCount);

    ListedDraw draw;
    draw.program    = m_currentProgram;
    draw.state      = state;
    draw.desc       = desc;
    draw.textureEnd = m_listedTextures.size();
    draw.dataOffset = dataOffset;
    draw.dataSize   = m_listedDrawData.size() - dataOffset;
    m_listedDraws.push_back(std::move(draw));

    if (job.clipEnabled || m_drawListDepth == 0)
    {
      ApplyJobClip(job);
      FlushDrawList();
    }

    if (m_framebuffer)
    {
      m_drawnFrameBufferStats[m_framebuffer->GetIdVal()]++;
    }

    // The clip is this draw's only. Left on, it also limits whatever the pass does next without a job - a
    // framebuffer blit or resolve honors the scissor too, which copied just the clipped rectangle of the
    // frame and left the rest of the previous one on screen.
    ResetJobClip();

    Stats::IncrementStat(FrameStatType::DrawCall);
  }

  void Renderer::BeginDrawList() { m_drawListDepth++; }

  void Renderer::EndDrawList()
  {
    assert(m_drawListDepth > 0 && "EndDrawList without BeginDrawList.");
    if (--m_drawListDepth == 0)
    {
      FlushDrawList();
    }
  }

  void Renderer::FlushDrawList()
  {
    if (m_listedDraws.empty())
    {
      return;
    }

    TK_PROFILE_FUNCTION();

    m_backend->UploadPerDrawData(m_listedDrawData.data(), m_listedDrawData.size());

    size_t texture = 0;
    for (const ListedDraw& draw : m_listedDraws)
    {
      m_backend->BindPipeline(draw.program, &draw.state);

      // Textures come after BindPipeline: on Vulkan it resets the descriptor set of the draw, and what was written
      // before it would be lost.
      for (; texture < draw.textureEnd; texture++)
      {
        ListedTexture& listed = m_listedTextures[texture];
        m_backend->BindTexture(listed.slot, std::move(listed.texture));
      }

      m_backend->BindPerDrawData(draw.dataOffset, draw.dataSize);
      m_backend->Draw(draw.desc);
    }

    m_listedDraws.clear();
    m_listedTextures.clear();
    m_listedDrawData.clear();
  }

  void Renderer::ApplyJobClip(const RenderJob& job)
  {
    if (!job.clipEnabled)
    {
      return;
    }

    // Project the clip box to the screen. The box is flat for a ui element, its corners in x / y are enough.
    const Mat4& projectionView = m_cameraCacheItem.data.projectionView;
    const BoundingBox& box     = job.ClipBox;
    const float depth          = (box.min.z + box.max.z) * 0.5f;
    const Vec2 corners[4]      = {Vec2(box.min.x, box.min.y),
                                  Vec2(box.max.x, box.min.y),
                                  Vec2(box.min.x, box.max.y),
                                  Vec2(box.max.x, box.max.y)};

    Vec2 ndcMin(std::numeric_limits<float>::max());
    Vec2 ndcMax(std::numeric_limits<float>::lowest());
    for (const Vec2& corner : corners)
    {
      Vec4 clip = projectionView * Vec4(corner, depth, 1.0f);
      if (std::abs(clip.w) > 0.0f)
      {
        clip /= clip.w;
      }

      ndcMin = glm::min(ndcMin, Vec2(clip));
      ndcMax = glm::max(ndcMax, Vec2(clip));
    }

    // Scissor rectangles are in window coordinates with the origin at the bottom left; the backend converts
    // when its convention differs.
    const Vec2 size   = Vec2((float) m_viewportRect.x, (float) m_viewportRect.y);
    const Vec2 origin = Vec2((float) m_viewportRect.z, (float) m_viewportRect.w);
    const Vec2 lower  = glm::clamp((ndcMin * 0.5f + 0.5f) * size, Vec2(0.0f), size);
    const Vec2 upper  = glm::clamp((ndcMax * 0.5f + 0.5f) * size, Vec2(0.0f), size);

    const Vec2 start  = glm::round(lower);
    const Vec2 extent = glm::max(glm::round(upper) - start, Vec2(0.0f));

    m_backend->SetScissor((uint) (origin.x + start.x), (uint) (origin.y + start.y), (uint) extent.x, (uint) extent.y);
    m_backend->EnableScissorTest(true);
    m_jobClipActive = true;
  }

  void Renderer::ResetJobClip()
  {
    if (m_jobClipActive)
    {
      m_backend->EnableScissorTest(false);
      m_jobClipActive = false;
    }
  }

  void Renderer::RenderBatch(const RenderJob& job, uint instanceCount)
  {
    TK_PROFILE_FUNCTION();

    assert((m_currentProgram == nullptr || !m_currentProgram->m_perDrawInstances) &&
           "The program reads a matrix for every instance, draw it with RenderInstances.");

    if (instanceCount == 0)
    {
      return;
    }

    m_batchInstanceCount = instanceCount;

    if (instanceCount > 1)
    {
      Stats::IncrementStat(FrameStatType::InstancedBatch);
      Stats::AddStat(FrameStatType::InstancedObject, instanceCount);
    }

    Render(job);

    m_batchInstanceCount = 1;
  }

  void Renderer::RenderInstances(const RenderJob& job, const InstanceRows* instances, uint instanceCount)
  {
    TK_PROFILE_FUNCTION();

    assert((m_currentProgram == nullptr || m_currentProgram->m_perDrawInstances) &&
           "The program does not read its instances from the per draw block.");

    constexpr uint maxPerDraw = RHIConstants::MaxInstancesPerDraw;
    for (uint first = 0; first < instanceCount; first += maxPerDraw)
    {
      m_batchInstances     = instances + first;
      m_batchInstanceCount = glm::min(instanceCount - first, maxPerDraw);

      // A draw of one is not an instanced draw. The shadow maps make one for every caster that cannot share,
      // so counting those made the instancing switch look like it did nothing.
      if (m_batchInstanceCount > 1)
      {
        Stats::IncrementStat(FrameStatType::InstancedBatch);
        Stats::AddStat(FrameStatType::InstancedObject, m_batchInstanceCount);
      }

      Render(job);
    }

    m_batchInstances     = nullptr;
    m_batchInstanceCount = 1;
  }

  void Renderer::RenderWithProgramFromMaterial(const RenderJobArray& jobs)
  {
    TK_PROFILE_FUNCTION();

    for (int i = 0; i < jobs.size(); ++i)
    {
      RenderWithProgramFromMaterial(jobs[i]);
    }
  }

  void Renderer::RenderWithProgramFromMaterial(const RenderJob& job)
  {
    TK_PROFILE_FUNCTION();

    job.Material->Init();
    ShaderPtr vert        = job.Material->GetVertexShaderVal();
    ShaderPtr frag        = job.Material->GetFragmentShaderVal();

    GpuProgramPtr program = m_gpuProgramManager->CreateProgram(vert, frag);
    BindProgram(program);
    Render(job);
  }

  void Renderer::Render(const RenderJobArray& jobs)
  {
    TK_PROFILE_FUNCTION();

    for (const RenderJob& job : jobs)
    {
      Render(job);
    }
  }

  void Renderer::SetFramebuffer(FramebufferPtr frameBuffer,
                                GraphicBitFields attachmentsToClear,
                                const Vec4& clearColor,
                                GraphicBitFields discardBits)
  {
    TK_PROFILE_FUNCTION();

    FlushDrawList();

    // A scissor left on by a clipped job must neither clip this pass's clear nor its draws.
    ResetJobClip();

    PassDesc desc;
    desc.target      = frameBuffer;
    desc.clearBits   = attachmentsToClear;
    desc.clearColor  = clearColor;
    desc.discardBits = discardBits;
    m_backend->StartPass(desc);

    if (frameBuffer != nullptr)
    {
      const FramebufferSettings& fbSet = frameBuffer->GetSettings();
      SetViewportRect(0, 0, fbSet.width, fbSet.height);
    }
    else
    {
      SetViewportRect(0, 0, m_windowSize.x, m_windowSize.y);
    }

    m_framebuffer = frameBuffer;
  }

  void Renderer::FinishPass()
  {
    FlushDrawList();
    m_backend->FinishPass();
  }

  void Renderer::StartTimerQuery() { m_backend->StartTimerQuery(); }

  void Renderer::EndTimerQuery() { m_backend->EndTimerQuery(); }

  void Renderer::GetElapsedTime(float& cpu, float& gpu) { m_backend->GetElapsedTime(cpu, gpu); }

  FramebufferPtr Renderer::GetFrameBuffer() { return m_framebuffer; }

  void Renderer::ClearColorBuffer(const Vec4& color) { m_backend->ClearColorBuffer(color); }

  void Renderer::ClearBuffer(GraphicBitFields fields, const Vec4& value) { m_backend->ClearBuffer(fields, value); }

  uint64 Renderer::GetNativeTextureHandle(const TexturePtr& tex)
  {
    if (tex == nullptr)
    {
      return 0;
    }
    void* id = GetRenderSystem()->GetBackend()->GetNativeTextureHandle(tex.get());
    return static_cast<uint64>(reinterpret_cast<uintptr_t>(id));
  }

  void Renderer::CopyFrameBuffer(FramebufferPtr src, FramebufferPtr dest, GraphicBitFields fields)
  {
    TK_PROFILE_FUNCTION();

    m_backend->CopyFramebuffer(src, dest, fields);
  }

  void Renderer::ResolveFramebuffer(FramebufferPtr source, FramebufferPtr target, const IntArray& attachments)
  {
    TK_PROFILE_FUNCTION();

    assert(source->Initialized() && "Source framebuffer is not initialized.");
    assert(target->Initialized() && "Target framebuffer is not initialized.");

    if (!m_backend->UsesMultisampledRenderToTexture())
    {
      m_backend->ResolveFramebuffer(source, target, attachments);
      return;
    }

    // The attachments are plain textures the driver resolves when it writes the tile back, and a blit out
    // of one reads nothing. The image is copied with a draw instead - what the blit used to be for.
    for (int atc : attachments)
    {
      using Attachment      = Framebuffer::Attachment;
      Attachment atcEnum    = (Attachment) ((int) Attachment::ColorAttachment0 + atc);

      RenderTargetPtr srcRt = source->GetColorAttachment(atcEnum);
      if (srcRt == nullptr)
      {
        continue;
      }

      RenderTargetPtr dstRt = target->GetColorAttachment(atcEnum);
      if (dstRt == srcRt)
      {
        // The target draws into the very texture the driver resolves the source into.
        continue;
      }

      if (dstRt == nullptr)
      {
        TextureSettings settings = srcRt->Settings();
        settings.msaaCount       = MsaaSampleCount::x0;
        dstRt                    = MakeNewPtr<RenderTarget>();
        dstRt->ReconstructIfNeeded(srcRt->m_width, srcRt->m_height, &settings);
        target->SetColorAttachment(atcEnum, dstRt);
      }

      CopyTexture(srcRt, dstRt, false);
      srcRt->m_resolvedTexture = dstRt;
    }
  }

  void Renderer::SetViewport(Viewport* viewport) { SetFramebuffer(viewport->m_framebuffer, GraphicBitFields::AllBits); }

  void Renderer::SetViewportRect(uint x, uint y, uint width, uint height)
  {
    if (width == m_viewportRect.x && height == m_viewportRect.y && m_viewportRect.z == x && m_viewportRect.w == y)
    {
      return;
    }

    FlushDrawList();

    m_viewportRect = UVec4(width, height, x, y);
    m_backend->SetViewport(x, y, width, height);
  }

  void Renderer::SetScissor(uint x, uint y, uint width, uint height)
  {
    FlushDrawList();
    m_backend->SetScissor(x, y, width, height);
  }

  void Renderer::DrawFullQuad(ShaderPtr fragmentShader)
  {
    TK_PROFILE_FUNCTION();

    if (m_tempQuadMaterial == nullptr)
    {
      m_tempQuadMaterial = MakeNewPtr<Material>();
    }
    m_tempQuadMaterial->UnInit();

    ShaderPtr fullQuadVert = GetShaderManager()->Create<Shader>(ShaderPath("fullQuadVert.shader", true));
    m_tempQuadMaterial->SetVertexShaderVal(fullQuadVert);
    m_tempQuadMaterial->SetFragmentShaderVal(fragmentShader);
    m_tempQuadMaterial->Init();

    DrawFullQuad(m_tempQuadMaterial);
  }

  void Renderer::DrawFullQuad(MaterialPtr mat)
  {
    TK_PROFILE_FUNCTION();

    if (m_tempQuad == nullptr)
    {
      m_tempQuad = MakeNewPtr<Quad>();
    }
    m_tempQuad->GetMeshComponent()->GetMeshVal()->m_material = mat;

    RenderJobArray jobs;
    RenderJobProcessor::CreateRenderJobs(jobs, m_tempQuad);

    // Renderer is not a Pass, but uses the same passive-state pattern via a function-local
    // static. Initialized once on first call: write nothing to depth, accept every fragment.
    static const RenderState fullQuadPassState = []
    {
      RenderState s;
      s.depthTestEnabled  = false;
      s.depthWriteEnabled = false;
      s.depthFunction     = CompareFunctions::FuncAlways;
      return s;
    }();

    SetPassState(fullQuadPassState);
    RenderWithProgramFromMaterial(jobs);
  }

  void Renderer::DrawCube(CameraPtr cam, MaterialPtr mat, const Mat4& transform)
  {
    TK_PROFILE_FUNCTION();

    m_dummyDrawCube->m_node->SetTransform(transform);
    m_dummyDrawCube->GetMaterialComponent()->SetFirstMaterial(mat);
    SetCamera(cam, true);

    RenderJobArray jobs;
    RenderJobProcessor::CreateRenderJobs(jobs, m_dummyDrawCube);

    // Used for cubemap convolution / equirect baking: accept every fragment.
    static const RenderState drawCubePassState = []
    {
      RenderState s;
      s.depthFunction = CompareFunctions::FuncAlways;
      return s;
    }();

    SetPassState(drawCubePassState);
    RenderWithProgramFromMaterial(jobs);
  }

  void Renderer::CopyTexture(TexturePtr src, TexturePtr dst, bool alphaToOne)
  {
    TK_PROFILE_FUNCTION();

    Stats::BeginGpuScope("CopyTexture");

    assert(src->m_initiated && dst->m_initiated && "Texture is not initialized.");
    assert(src->m_width == dst->m_width && src->m_height == dst->m_height && "Sizes of the textures are not the same.");

    FramebufferSettings copyBuffer = {src->m_width, src->m_height, false, false, dst->Settings().msaaCount};

    FramebufferPtr copyFrameBuffer = nullptr;
    for (const FramebufferPtr& candidate : m_copyFrameBuffers)
    {
      if (candidate->Initialized() && candidate->GetSettings() == copyBuffer)
      {
        copyFrameBuffer = candidate;
        break;
      }
    }

    if (copyFrameBuffer == nullptr)
    {
      if (m_copyFrameBuffers.size() < CopyFrameBufferCacheSize)
      {
        m_copyFrameBuffers.push_back(MakeNewPtr<Framebuffer>("RendererCopyFB"));
        copyFrameBuffer = m_copyFrameBuffers.back();
      }
      else
      {
        copyFrameBuffer       = m_copyFrameBuffers[m_copyFrameBufferNext];
        m_copyFrameBufferNext = (m_copyFrameBufferNext + 1) % CopyFrameBufferCacheSize;
      }

      copyFrameBuffer->ReconstructIfNeeded(copyBuffer);
    }

    RenderTargetPtr rt = Cast<RenderTarget>(dst);
    copyFrameBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, rt);

    // The quad covers the target. The clear is what keeps a tile based gpu from loading the old content first.
    SetFramebuffer(copyFrameBuffer, GraphicBitFields::ColorBits);

    // Render to texture
    if (m_copyMaterial == nullptr)
    {
      m_copyMaterial = MakeNewPtr<Material>();
      ShaderPtr frag = GetShaderManager()->Create<Shader>(ShaderPath("copyTextureFrag.shader", true));
      ShaderPtr vert = GetShaderManager()->Create<Shader>(ShaderPath("copyTextureVert.shader", true));
      m_copyMaterial->SetVertexShaderVal(vert);
      m_copyMaterial->SetFragmentShaderVal(frag);
    }

    // A render target handed to the copy is usually never sampled on its own, so its settings can still ask
    // for mip filtering it does not have - an incomplete texture samples as zero, which is a black copy of a
    // perfectly good image.
    TextureSettings srcSettings = src->Settings();
    srcSettings.MinFilter       = GraphicTypes::SampleNearest;
    srcSettings.MagFilter       = GraphicTypes::SampleNearest;
    srcSettings.WarpS           = GraphicTypes::UVClampToEdge;
    srcSettings.WarpT           = GraphicTypes::UVClampToEdge;
    src->ApplyTextureSettings(srcSettings);

    m_copyMaterial->SetDiffuseTextureVal(src);
    m_copyMaterial->Init();

    // The copy shader exposes an ALPHA_TO_ONE define that forces the output alpha to 1.0
    // in the fragment stage. SetDefine on the shader recompiles the program (cached) only
    // when the value actually changes, so toggling per-call is cheap.
    ShaderPtr copyFrag = m_copyMaterial->GetFragmentShaderVal();
    copyFrag->SetDefine("ALPHA_TO_ONE", alphaToOne ? "1" : "0");

    DrawFullQuad(m_copyMaterial);
    FinishPass();

    Stats::EndGpuScope();
  }

  void Renderer::ApplyGaussianBlur(const TexturePtr src, RenderTargetPtr dst, const Vec3& axis, const float amount)
  {
    TK_PROFILE_FUNCTION();

    m_oneColorAttachmentFramebuffer->ReconstructIfNeeded({dst->m_width, dst->m_height, false, false});

    if (m_gaussianBlurMaterial == nullptr)
    {
      ShaderPtr vert         = GetShaderManager()->Create<Shader>(ShaderPath("gausBlurVert.shader", true));
      ShaderPtr frag         = GetShaderManager()->Create<Shader>(ShaderPath("gausBlurFrag.shader", true));

      m_gaussianBlurMaterial = MakeNewPtr<Material>();
      m_gaussianBlurMaterial->SetVertexShaderVal(vert);
      m_gaussianBlurMaterial->SetFragmentShaderVal(frag);
      m_gaussianBlurMaterial->SetDiffuseTextureVal(nullptr);
      m_gaussianBlurMaterial->Init();
    }
    if (!m_gaussianBlurBufferInitialized)
    {
      m_gaussianBlurBuffer.Init(7);
      m_gaussianBlurBufferInitialized = true;
    }

    m_gaussianBlurMaterial->SetDiffuseTextureVal(src);
    m_gaussianBlurBuffer.m_data.blurScaleAndLayer = Vec4(axis * amount, 0.0f);
    m_gaussianBlurBuffer.m_data.blurClampMinMax   = Vec4(0.0f);
    m_gaussianBlurBuffer.Invalidate();
    m_gaussianBlurBuffer.Map();

    m_oneColorAttachmentFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, dst);

    SetFramebuffer(m_oneColorAttachmentFramebuffer, GraphicBitFields::None);
    DrawFullQuad(m_gaussianBlurMaterial);
    FinishPass();
  }

  namespace
  {
    /**
     * Fills the taps of a binomial kernel of the given order: the kernel a k wide binomial run n times
     * becomes, with order (k - 1) * n. Returns the tap count written. With linearFilter, each pair of
     * neighbouring texels is read by one bilinear fetch placed between them at the weight ratio, which
     * reads the pair exactly; the centre tap stays on its texel.
     */
    int BuildBinomialTaps(int order, bool linearFilter, Vec4* taps, int maxTaps)
    {
      const int half = order / 2;

      // Weights of offsets 0..half, normalized over the whole kernel.
      std::vector<double> weights(half + 1);
      double binomial = 1.0;
      double total    = 0.0;
      for (int i = 0; i <= order; i++)
      {
        if (i >= half)
        {
          weights[i - half] = binomial;
        }
        total    += binomial;
        binomial  = binomial * double(order - i) / double(i + 1);
      }

      int count = 0;
      auto push = [&](double offset, double weight)
      {
        if (count < maxTaps)
        {
          taps[count++] = Vec4(float(offset), float(weight / total), 0.0f, 0.0f);
        }
      };

      push(0.0, weights[0]);

      const int step = linearFilter ? 2 : 1;
      for (int i = 1; i <= half; i += step)
      {
        double offset = double(i);
        double weight = weights[i];

        if (linearFilter && i + 1 <= half)
        {
          weight = weights[i] + weights[i + 1];
          offset = (double(i) * weights[i] + double(i + 1) * weights[i + 1]) / weight;
        }

        push(offset, weight);
        push(-offset, weight);
      }

      return count;
    }

    /** Passive state of the shadow atlas blur, the same as DrawFullQuad: no depth, every fragment accepted. */
    const RenderState& AtlasBlurPassState()
    {
      static const RenderState state = []
      {
        RenderState s;
        s.depthTestEnabled  = false;
        s.depthWriteEnabled = false;
        s.depthFunction     = CompareFunctions::FuncAlways;
        return s;
      }();

      return state;
    }
  } // namespace

  void Renderer::ApplyGaussianBlurToArrayLayerSlots(RenderTargetPtr srcArray,
                                                    RenderTargetPtr tempRT,
                                                    FramebufferPtr framebuffer,
                                                    int layer,
                                                    int kernelSize,
                                                    int passCount,
                                                    const Vec4Array& slotRects)
  {
    TK_PROFILE_FUNCTION();

    if (slotRects.empty() || passCount <= 0 || kernelSize < 3)
    {
      return;
    }

    using BlurData = ShadowAtlasBlurPassDataLayout;

    if (m_atlasBlurMaterial == nullptr)
    {
      ShaderPtr vert      = GetShaderManager()->Create<Shader>(ShaderPath("shadowAtlasBlurVert.shader", true));
      ShaderPtr frag      = GetShaderManager()->Create<Shader>(ShaderPath("shadowAtlasBlurFrag.shader", true));

      m_atlasBlurMaterial = MakeNewPtr<Material>();
      m_atlasBlurMaterial->SetVertexShaderVal(vert);
      m_atlasBlurMaterial->SetFragmentShaderVal(frag);
      m_atlasBlurMaterial->SetDiffuseTextureVal(nullptr);

      // The vertex shader flips y for Vulkan, which flips the winding as well; nothing here is a
      // back face.
      m_atlasBlurMaterial->cullMode = CullingType::TwoSided;
      m_atlasBlurMaterial->Init();
    }

    if (!m_atlasBlurBufferInitialized)
    {
      m_atlasBlurBuffer.Init(7);
      m_atlasBlurBufferInitialized = true;
    }

    if (m_atlasBlurQuads == nullptr)
    {
      // One unit quad per slot. The corner rides in pos.xy and the slot index in pos.z; the vertex
      // shader reads the slot's rectangle from the UBO and collapses the quads past the slot count.
      VertexArray vertices(4 * BlurData::MaxSlots);
      UIntArray indices;
      indices.reserve(6 * BlurData::MaxSlots);

      const Vec2 corners[4] = {Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), Vec2(1.0f, 1.0f), Vec2(0.0f, 1.0f)};
      for (int slot = 0; slot < BlurData::MaxSlots; slot++)
      {
        const uint base = uint(slot * 4);
        for (int c = 0; c < 4; c++)
        {
          Vertex& v = vertices[base + c];
          v.pos     = Vec3(corners[c], float(slot));
          v.tex     = corners[c];
          v.norm    = Vec3(0.0f, 0.0f, 1.0f);
          v.tan     = Vec4(0.0f, 1.0f, 0.0f, 1.0f);
        }

        indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
      }

      MeshPtr mesh               = MakeNewPtr<Mesh>();
      mesh->m_vertexCount        = (uint) vertices.size();
      mesh->m_clientSideVertices = std::move(vertices);
      mesh->m_indexCount         = (uint) indices.size();
      mesh->m_clientSideIndices  = std::move(indices);
      mesh->m_material           = m_atlasBlurMaterial;
      mesh->CalculateAABB();

      m_atlasBlurQuads = MakeNewPtr<Entity>();
      m_atlasBlurQuads->AddComponent<MeshComponent>()->SetMeshVal(mesh);
    }

    ShaderPtr frag          = m_atlasBlurMaterial->GetFragmentShaderVal();

    // Bilinear tap merging needs linear filtering on both textures the passes read.
    const bool linearFilter = m_backend->SupportsFloatTextureLinearFilter();

    BlurData& data          = m_atlasBlurBuffer.m_data;
    const int order         = (kernelSize - 1) * passCount;
    const int tapCount      = BuildBinomialTaps(order, linearFilter, data.taps, BlurData::MaxTaps);

    const int texSize       = srcArray->m_width;
    const float invSize     = 1.0f / (float) texSize;

    // The kernel is unrolled per tap count, see shadowAtlasBlurFrag.shader.
    frag->SetDefine("TapCount", std::to_string(tapCount));

    // Neither pass needs what its target held: the vertical one reads only what the horizontal one wrote, and it writes
    // every slot of the layer that is ever sampled. Clearing saves a tile based gpu the load, and the depth that comes
    // with the framebuffer is neither loaded nor stored. A layer with more slots than one round takes keeps its content
    // for the next round.
    const bool singleRound            = slotRects.size() <= (size_t) BlurData::MaxSlots;
    const GraphicBitFields tempClear  = GraphicBitFields::ColorDepthBits;
    const GraphicBitFields atlasClear = singleRound ? GraphicBitFields::ColorDepthBits : GraphicBitFields::DepthBits;

    for (size_t first = 0; first < slotRects.size(); first += BlurData::MaxSlots)
    {
      const int slotCount = (int) std::min(slotRects.size() - first, (size_t) BlurData::MaxSlots);
      for (int i = 0; i < slotCount; i++)
      {
        const Vec4& rect  = slotRects[first + i];
        data.slotRects[i] = Vec4(rect.x, rect.y, rect.x + rect.z, rect.y + rect.z) * invSize;
      }

      data.counts = Vec4((float) tapCount, (float) slotCount, 0.5f * invSize, 0.0f);

      // Horizontal pass: array texture layer -> temp 2D RT. The vertical pass only reads inside the
      // slots this pass writes, so the temp RT needs no clear.
      {
        frag->SetDefine("TextureArray", "1");

        framebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, tempRT, 0, -1);
        SetFramebuffer(framebuffer, tempClear, Vec4(0.0f), GraphicBitFields::DepthBits);
        SetViewportRect(0, 0, texSize, texSize);

        data.stepAndLayer = Vec4(invSize, 0.0f, 0.0f, (float) layer);

        BindProgramOfMaterial(m_atlasBlurMaterial.get());

        // Bind via the post-pipeline override. A direct m_backend->BindTexture here would be
        // wiped by VulkanBackend::BindPipeline underneath the draw, leaving the slot to fall
        // back to the dummy texture. Render(job) re-applies this AFTER BindPipeline so it survives.
        m_postPipelineTextures["s_sourceArray"] = srcArray;

        DrawAtlasBlurSlots();
        FinishPass();

        m_postPipelineTextures.clear();
      }

      // Vertical pass: temp 2D RT -> array texture layer.
      {
        frag->SetDefine("TextureArray", "0");

        framebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, srcArray, 0, layer);
        SetFramebuffer(framebuffer, atlasClear, Vec4(0.0f), GraphicBitFields::DepthBits);
        SetViewportRect(0, 0, texSize, texSize);

        m_atlasBlurMaterial->SetDiffuseTextureVal(tempRT);
        data.stepAndLayer = Vec4(0.0f, invSize, 0.0f, (float) layer);

        DrawAtlasBlurSlots();
        FinishPass();
      }
    }

    // Restore default define state.
    frag->SetDefine("TextureArray", "0");
  }

  void Renderer::DrawAtlasBlurSlots()
  {
    m_atlasBlurBuffer.Invalidate();
    m_atlasBlurBuffer.Map();

    RenderJobArray jobs;
    RenderJobProcessor::CreateRenderJobs(jobs, m_atlasBlurQuads);

    SetPassState(AtlasBlurPassState());
    RenderWithProgramFromMaterial(jobs);
  }

  void Renderer::GenerateBRDFLutTexture()
  {
    if (!GetTextureManager()->Exist(TKBrdfLutTexture))
    {
      FramebufferPtr prevFrameBuffer = GetFrameBuffer();

      TextureSettings set;
      set.InternalFormat = GraphicTypes::FormatRG16F;
      set.Format         = GraphicTypes::FormatRG;
      set.Type           = GraphicTypes::TypeFloat;
      set.MinFilter      = GraphicTypes::SampleLinear;
      set.MagFilter      = GraphicTypes::SampleLinear;
      set.WarpS = set.WarpT = GraphicTypes::UVClampToEdge;
      set.GenerateMipMap    = false;

      RenderTargetPtr brdfLut =
          MakeNewPtr<RenderTarget>(RHIConstants::BrdfLutTextureSize, RHIConstants::BrdfLutTextureSize, set);
      brdfLut->Init();

      FramebufferSettings fbSettings = {RHIConstants::BrdfLutTextureSize,
                                        RHIConstants::BrdfLutTextureSize,
                                        false,
                                        false};

      FramebufferPtr utilFramebuffer = MakeNewPtr<Framebuffer>(fbSettings, "RendererLUTFB");
      utilFramebuffer->Init();
      utilFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, brdfLut);

      MaterialPtr material = MakeNewPtr<Material>();
      ShaderPtr vert       = GetShaderManager()->Create<Shader>(ShaderPath("fullQuadVert.shader", true));
      ShaderPtr frag       = GetShaderManager()->Create<Shader>(ShaderPath("BRDFLutFrag.shader", true));

      material->SetVertexShaderVal(vert);
      material->SetFragmentShaderVal(frag);
      material->Init();

      SetFramebuffer(utilFramebuffer, GraphicBitFields::AllBits);
      DrawFullQuad(material);
      FinishPass();

      brdfLut->SetFile(TKBrdfLutTexture);
      GetTextureManager()->Manage(brdfLut);
      m_brdfLut = brdfLut;

      SetFramebuffer(prevFrameBuffer, GraphicBitFields::None);
    }
  }

  void Renderer::SetAmbientOcclusionTexture(TexturePtr aoTexture, float strength)
  {
    m_aoTexture              = aoTexture;
    m_ambientOcculusionInUse = (aoTexture != nullptr);
    m_drawCommand.SetAmbientOcclusionInUse(m_ambientOcculusionInUse);
    m_drawCommand.SetAmbientOcclusionStrength(strength);
  }

  void Renderer::SetScreenReflectionTexture(TexturePtr reflection) { m_reflectionTexture = reflection; }

  void Renderer::SetMaterial(Material* mat)
  {
    TK_PROFILE_FUNCTION();

    const MaterialCacheItem& cache = mat->GetCacheItem();
    if (cache.DiffuseTextureInUse())
    {
      if (int slot = m_currentProgram->m_materialSamplers.diffuse; slot != -1)
        SetTexture((ubyte) slot, mat->GetDiffuseTextureVal());
    }

    if (cache.EmissiveTextureInUse())
    {
      if (int slot = m_currentProgram->m_materialSamplers.emissive; slot != -1)
        SetTexture((ubyte) slot, mat->GetEmissiveTextureVal());
    }

    if (cache.MetallicRoughnessTextureInUse())
    {
      if (int slot = m_currentProgram->m_materialSamplers.metallicRoughness; slot != -1)
        SetTexture((ubyte) slot, mat->GetMetallicRoughnessTextureVal());
    }

    if (cache.NormalTextureInUse())
    {
      if (int slot = m_currentProgram->m_materialSamplers.normal; slot != -1)
        SetTexture((ubyte) slot, mat->GetNormalTextureVal());
    }

    if (mat->IsPBR())
    {
      if (int slot = m_currentProgram->m_materialSamplers.brdfLut; slot != -1)
        SetTexture((ubyte) slot, m_brdfLut);
    }
  }

  void Renderer::UploadDirtyLights(const LightRawPtrArray& lights)
  {
    TK_PROFILE_FUNCTION();

    SpotLightCache& spotCache   = m_globalGpuBuffers->spotLightBuffer;
    PointLightCache& pointCache = m_globalGpuBuffers->pointLighBuffer;

    bool pointDirty             = false;
    bool spotDirty              = false;

    for (Light* light : lights)
    {
      if (light == nullptr || !light->IsCacheItemDirty())
      {
        continue;
      }

      switch (light->GetLightType())
      {
        case Light::LightType::Point:
          pointCache.AddOrUpdateItem(static_cast<PointLight*>(light)->GetCacheItem());
          pointDirty = true;
          break;
        case Light::LightType::Spot:
          spotCache.AddOrUpdateItem(static_cast<SpotLight*>(light)->GetCacheItem());
          spotDirty = true;
          break;
        case Light::LightType::Directional:
          // The directional buffer is rebuilt from the frame's light list every frame.
          break;
      }
    }

    if (pointDirty && pointCache.Map())
    {
      Stats::IncrementStat(FrameStatType::LightCacheInvalidation);
    }

    if (spotDirty && spotCache.Map())
    {
      Stats::IncrementStat(FrameStatType::LightCacheInvalidation);
    }
  }

  void Renderer::SetLights(const LightRawPtrArray& lights)
  {
    TK_PROFILE_FUNCTION();

    SpotLightCache& spotCache   = m_globalGpuBuffers->spotLightBuffer;
    PointLightCache& pointCache = m_globalGpuBuffers->pointLighBuffer;

    // Update directional light cache.
    IDArray activePoint, activeSpot;
    for (Light* light : lights)
    {
      if (light->GetLightType() == Light::Point)
      {
        PointLight* pl                   = static_cast<PointLight*>(light);
        const PointLightCacheItem& cache = pl->GetCacheItem();
        pointCache.AddOrUpdateItem(cache);
        activePoint.push_back(cache.id);
      }
      else if (light->GetLightType() == Light::Spot)
      {
        SpotLight* sl                   = static_cast<SpotLight*>(light);
        const SpotLightCacheItem& cache = sl->GetCacheItem();
        spotCache.AddOrUpdateItem(cache);
        activeSpot.push_back(cache.id);
      }
    }

    if (pointCache.NeedsMap() || spotCache.NeedsMap())
    {
      // The listed draws look their lights up in the buffers as they are now.
      FlushDrawList();
    }

    if (pointCache.Map())
    {
      Stats::IncrementStat(FrameStatType::LightCacheInvalidation);
    }

    if (spotCache.Map())
    {
      Stats::IncrementStat(FrameStatType::LightCacheInvalidation);
    }

    // Look up indexes from cache.
    auto updateData = [](int& updateCount, IntArray& cpuIndex, int* gpuIndex) -> void
    {
      int limit   = (int) cpuIndex.size();
      updateCount = limit;

      for (int i = 0; i < limit; i++)
      {
        gpuIndex[i] = cpuIndex[i];
      }
    };

    IntArray indexes = pointCache.LookUp(activePoint, RHIConstants::MaxPointLightPerObject);
    updateData(m_activePointLightCount, indexes, m_activePointLightIndices.data());
    m_drawCommand.SetActivePointLightCount(m_activePointLightCount);

    indexes = spotCache.LookUp(activeSpot, RHIConstants::MaxSpotLightPerObject);
    updateData(m_activeSpotLightCount, indexes, m_activeSpotLightIndices.data());
    m_drawCommand.SetActiveSpotLightCount(m_activeSpotLightCount);
  }

  void Renderer::BindProgramOfMaterial(Material* material)
  {
    material->Init();
    ShaderPtr frag        = material->GetFragmentShaderVal();
    ShaderPtr vert        = material->GetVertexShaderVal();

    GpuProgramPtr program = m_gpuProgramManager->CreateProgram(vert, frag);
    BindProgram(program);
  }

  void Renderer::BindProgram(const GpuProgramPtr& program)
  {
    TK_PROFILE_FUNCTION();

    // BindProgram only stages the program - the actual VkPipeline / GL pipeline binding
    // happens inside Render(job) where the per-job RenderState is known. Standalone draws
    // (e.g. DrawFullQuad) all go through Render(job) too.
    m_currentProgram = program;
  }

  void Renderer::SetDirectionalLights(const LightRawPtrArray& lights)
  {
    m_globalGpuBuffers->directionalLightBuffer.Map(lights);
    m_drawCommand.SetActiveDirectionalLightCount((int) lights.size());
  }

  void Renderer::SetDataTextures(const RenderJob& job)
  {
    TK_PROFILE_FUNCTION();

    // Cube map data.
    Material* mat = job.Material;
    if (mat && mat->m_cubeMap)
    {
      if (int slot = m_currentProgram->m_materialSamplers.cubeMap; slot != -1)
        SetTexture((ubyte) slot, mat->m_cubeMap);
    }

    // Sky and Ibl data. Both volume slots are reset on every job so a stale slot from the
    // previous draw can never keep contributing.
    m_drawCommand.SetIblInUse(false);
    m_drawCommand.SetSkyIntensity(0.0f);
    m_drawCommand.SetVolumeIntensity(0, 0.0f);
    m_drawCommand.SetVolumeIntensity(1, 0.0f);
    m_drawCommand.SetVolumeFadeDistance(0, 0.0f);
    m_drawCommand.SetVolumeFadeDistance(1, 0.0f);

    // `perDraw._iblRotation` only rotates the sky IBL lookup. A local volume carries its own
    // orientation in the volume transform, so it must not clear the sky rotation here.
    m_iblRotation          = Mat4(1.0f);
    m_secondaryIblRotation = Mat4(1.0f);

    bool anyIbl            = false;

    // --- Sky (global fallback) ---
    if (m_sky != nullptr)
    {
      EnvironmentComponentPtr skyEnvCom = m_sky->GetComponent<EnvironmentComponent>();
      if (skyEnvCom != nullptr)
      {
        const HdriPtr& skyHdri = skyEnvCom->GetHdriVal();
        if (skyHdri != nullptr && skyHdri->m_diffuseEnvMap && skyHdri->m_specularEnvMap && m_brdfLut)
        {
          if (int slot = m_currentProgram->GetTextureSlot("s_skyIrradiance"); slot != -1)
            SetTexture((ubyte) slot, skyHdri->m_diffuseEnvMap);
          if (int slot = m_currentProgram->GetTextureSlot("s_skySpecular"); slot != -1)
            SetTexture((ubyte) slot, skyHdri->m_specularEnvMap);

          float skyIntensity = skyEnvCom->GetIlluminateVal() ? skyEnvCom->GetIntensityVal() : 0.0f;
          m_drawCommand.SetSkyIntensity(skyIntensity);
          m_iblRotation = Mat4(m_sky->m_node->GetOrientation());
          anyIbl        = true;
        }
      }
    }

    // --- Local volumes (per-object) ---
    // A volume whose Hdri was cleared may still be referenced by an in-flight job, so the Hdri
    // is checked before it is dereferenced (the sky branch below does the same).
    EnvironmentComponent* envCom = job.EnvironmentVolume;
    if (envCom && envCom->GetHdriVal() != nullptr)
    {
      const HdriPtr& hdriPtr     = envCom->GetHdriVal();
      CubeMapPtr& specularEnvMap = hdriPtr->m_specularEnvMap;

      // A local volume is a reflection source: its irradiance cache is not bound any
      // more, the baked probe volume owns the diffuse term.
      if (specularEnvMap && m_brdfLut)
      {
        if (int slot = m_currentProgram->GetTextureSlot("s_iblSpecular"); slot != -1)
          SetTexture((ubyte) slot, specularEnvMap);

        anyIbl = true;
        m_drawCommand.SetVolumeIntensity(0, envCom->GetIntensityVal());
        m_drawCommand.SetVolumeInterior(0, envCom->GetInteriorVal());

        // Pass primary volume local-space BB for OBB per-pixel blend and Parallax Corrected Cubemaps.
        Vec3 offset = envCom->GetPositionOffsetVal();
        Vec3 half   = envCom->GetSizeVal() * 0.5f;

        m_drawCommand.SetVolumeMin(0, offset - half);
        m_drawCommand.SetVolumeMax(0, offset + half);
        m_drawCommand.SetVolumePccEnabled(0, envCom->GetParallaxCorrectionVal());
        m_drawCommand.SetVolumeFadeDistance(0, glm::max(envCom->GetFadeVal(), 0.001f));

        // A local volume carries its orientation in its OBB transform, the IBL image itself stays
        // fixed, and the sky rotation in `m_iblRotation` is left untouched. Sky owned volumes
        // never reach this point: AssignEnvironment keeps them out of the two volume slots and
        // they contribute through the global sky instead.
        if (const EntityPtr& env = envCom->OwnerEntity())
        {
          Mat4 worldTransform = env->m_node->GetTransform(TransformationSpace::TS_WORLD);
          m_drawCommand.SetVolumeInverseTransform(0, glm::inverse(worldTransform));
          m_drawCommand.SetVolumeWorldTransform(0, worldTransform);
        }

        // Secondary IBL for per-pixel blending.
        EnvironmentComponent* secEnvCom = job.SecondaryEnvironmentVolume;
        if (secEnvCom && secEnvCom->GetHdriVal() != nullptr)
        {
          const HdriPtr& secHdri  = secEnvCom->GetHdriVal();
          CubeMapPtr& secSpecular = secHdri->m_specularEnvMap;

          if (secSpecular)
          {
            if (int slot = m_currentProgram->GetTextureSlot("s_secondarySpecular"); slot != -1)
              SetTexture((ubyte) slot, secSpecular);
            m_drawCommand.SetVolumeIntensity(1, secEnvCom->GetIntensityVal());

            Vec3 secOffset = secEnvCom->GetPositionOffsetVal();
            Vec3 secHalf   = secEnvCom->GetSizeVal() * 0.5f;
            m_drawCommand.SetVolumeMin(1, secOffset - secHalf);
            m_drawCommand.SetVolumeMax(1, secOffset + secHalf);
            m_drawCommand.SetVolumePccEnabled(1, secEnvCom->GetParallaxCorrectionVal());
            m_drawCommand.SetVolumeInterior(1, secEnvCom->GetInteriorVal());
            m_drawCommand.SetVolumeFadeDistance(1, glm::max(secEnvCom->GetFadeVal(), 0.001f));

            if (const EntityPtr& secEnv = secEnvCom->OwnerEntity())
            {
              Mat4 secWorldTransform = secEnv->m_node->GetTransform(TransformationSpace::TS_WORLD);
              m_drawCommand.SetVolumeInverseTransform(1, glm::inverse(secWorldTransform));
              m_drawCommand.SetVolumeWorldTransform(1, secWorldTransform);
            }
          }
        }
      }
    }

    // Mark IBL in use if sky or any local volume contributed.
    if (anyIbl)
    {
      m_drawCommand.SetIblInUse(true);
      if (int slot = m_currentProgram->m_materialSamplers.brdfLut; slot != -1)
        SetTexture((ubyte) slot, m_brdfLut);
    }

    // Probe volume, bound per job: the job carries the smallest baked volume containing it.
    m_drawCommand.SetProbeVolumeEnabled(false);
    m_drawCommand.SetProbeVolumeIntensity(0.0f);
    m_drawCommand.SetProbeVolumeDirectional(0.0f);

    LightProbeVolumeComponent* probeComp = job.ProbeVolume;
    if (probeComp != nullptr && probeComp->EnsureShaderTextures())
    {
      const int poolSlot            = m_currentProgram->GetTextureSlot("s_probePool");
      const int indirectionSlot     = m_currentProgram->GetTextureSlot("s_probeIndirection");
      const int l1Slot              = m_currentProgram->GetTextureSlot("s_probeL1");
      const int visibilitySlot      = m_currentProgram->GetTextureSlot("s_probeVisibility");
      DataTexturePtr poolTexture    = probeComp->GetPoolTexture();
      DataTexturePtr indirectionTex = probeComp->GetIndirectionTexture();
      DataTexturePtr l1Texture      = probeComp->GetL1Texture();
      DataTexturePtr visibilityTex  = probeComp->GetVisibilityTexture();

      if (poolSlot != -1 && indirectionSlot != -1 && l1Slot != -1 && visibilitySlot != -1 && poolTexture != nullptr &&
          indirectionTex != nullptr && l1Texture != nullptr && visibilityTex != nullptr)
      {
        // Pool first, then the table that addresses it: a frame that reads the indirection with a
        // new slot list must already have the bricks those slots name.
        SetTexture((ubyte) poolSlot, poolTexture);
        SetTexture((ubyte) l1Slot, l1Texture);
        SetTexture((ubyte) visibilitySlot, visibilityTex);
        SetTexture((ubyte) indirectionSlot, indirectionTex);

        const ProbeBrickPool& bricks = probeComp->GetBrickPool();
        const Vec3 half              = probeComp->GetSizeVal() * 0.5f;

        if (!m_loggedProbeBinding)
        {
          m_loggedProbeBinding = true;
          GetLogger()->Log(LogType::Memo,
                           "Light probe volume: bound %ux%ux%u probes as %zu bricks to slots %d and "
                           "%d.",
                           bricks.probeGrid.x,
                           bricks.probeGrid.y,
                           bricks.probeGrid.z,
                           bricks.SlottedBrickCount(),
                           poolSlot,
                           indirectionSlot);
        }

        m_drawCommand.SetProbeVolumeEnabled(true);
        m_drawCommand.SetProbeVolumeIntensity(probeComp->GetIntensityVal());
        // The baked L1 term is always applied in full: reading the DC term alone lights a wall
        // with an average that half sees the wall itself, so there is nothing to tune here.
        m_drawCommand.SetProbeVolumeDirectional(FullProbeDirectional);
        m_drawCommand.SetProbeVolumeResolution(Vec3(bricks.probeGrid));
        m_drawCommand.SetProbeZoneFilter(job.ProbeZones);

        // The grid is read in the box it was traced in, the same mapping the CPU lookup
        // (SampleProbeBrickPoolCPU) and the bake's own analysis use. Size and PositionOffset only
        // describe the next bake; a volume with no usable baked box falls back to them.
        Vec3 bakedMin, bakedMax;
        Mat4 bakedTransform;
        if (probeComp->GetBakedBox(bakedMin, bakedMax, bakedTransform))
        {
          m_drawCommand.SetProbeVolumeMin(bakedMin);
          m_drawCommand.SetProbeVolumeMax(bakedMax);
          m_drawCommand.SetProbeVolumeInverseTransform(glm::inverse(bakedTransform));
        }
        else
        {
          m_drawCommand.SetProbeVolumeMin(probeComp->GetPositionOffsetVal() - half);
          m_drawCommand.SetProbeVolumeMax(probeComp->GetPositionOffsetVal() + half);
          if (const EntityPtr& owner = probeComp->OwnerEntity())
          {
            m_drawCommand.SetProbeVolumeInverseTransform(
                glm::inverse(owner->m_node->GetTransform(TransformationSpace::TS_WORLD)));
          }
        }
      }
    }

    // Lightmap atlas. Unbound slots get the default black texture, and the per draw block tells the
    // shader not to read it.
    if (job.Lightmap != nullptr && job.Lightmap->GetAtlasTexture() != nullptr)
    {
      if (int slot = m_currentProgram->GetTextureSlot("s_lightmap"); slot != -1)
      {
        SetTexture((ubyte) slot, job.Lightmap->GetAtlasTexture());
      }
    }

    // AO texture.
    if (m_ambientOcculusionInUse)
    {
      if (int slot = m_currentProgram->GetTextureSlot("s_ambientOcclusion"); slot != -1)
        SetTexture((ubyte) slot, m_aoTexture);
    }

    // Screen space reflection.
    if (m_reflectionTexture != nullptr)
    {
      if (int slot = m_currentProgram->GetTextureSlot("s_screenReflection"); slot != -1)
      {
        SetTexture((ubyte) slot, m_reflectionTexture);
      }
    }

    // Bind shadow map if activated.
    if (m_shadowAtlas != nullptr)
    {
      if (int slot = m_currentProgram->GetTextureSlot("s_shadowAtlas"); slot != -1)
        SetTexture((ubyte) slot, m_shadowAtlas);
    }
  }

  void Renderer::SetTransforms(const Mat4& model)
  {
    m_model                       = model;
    m_inverseTransposeModel       = glm::transpose(glm::inverse(model));

    m_modelWithoutTranslate       = model;
    m_modelWithoutTranslate[0][3] = 0.0f;
    m_modelWithoutTranslate[1][3] = 0.0f;
    m_modelWithoutTranslate[2][3] = 0.0f;
    m_modelWithoutTranslate[3][3] = 1.0f;
    m_modelWithoutTranslate[3][0] = 0.0f;
    m_modelWithoutTranslate[3][1] = 0.0f;
    m_modelWithoutTranslate[3][2] = 0.0f;
  }

  void Renderer::FeedUniforms(const GpuProgramPtr& program, const RenderJob& job)
  {
    TK_PROFILE_FUNCTION();

    static_assert(RHIConstants::MaxPointLightPerObject == 24, "PerDrawUboLayout assumes 24 point indices");
    static_assert(RHIConstants::MaxSpotLightPerObject == 24, "PerDrawUboLayout assumes 24 spot indices");

    PerDrawUboLayout& ubo           = m_globalGpuBuffers->perDrawBuffer.m_data;
    PerDrawGeometryLayout& geometry = ubo.geometry;
    geometry.model                  = m_model;
    geometry.inverseTransposeModel  = m_inverseTransposeModel;

    // Animation / skinning
    Vec4 keyFrameData               = Vec4(0.0f);
    if (job.animData.currentAnimation != nullptr)
    {
      keyFrameData = Vec4(job.animData.firstKeyFrame,
                          job.animData.secondKeyFrame,
                          job.animData.keyFrameInterpolationTime,
                          job.animData.keyFrameCount);
    }
    geometry.keyFrameData = keyFrameData;

    Vec4 blendFrameData   = Vec4(0.0f);
    if (job.animData.blendAnimation != nullptr)
    {
      blendFrameData = Vec4(job.animData.blendFirstKeyFrame,
                            job.animData.blendSecondKeyFrame,
                            job.animData.blendKeyFrameInterpolationTime,
                            job.animData.blendKeyFrameCount);
    }
    geometry.blendFrameData = blendFrameData;

    Vec4 skinParams         = Vec4(0.0f);
    if (job.Mesh->IsSkinned())
    {
      const SkeletonPtr& skel = static_cast<const SkinMesh*>(job.Mesh)->m_skeleton;
      if (skel)
      {
        float boneCount  = (float) skel->m_bones.size();
        float isAnimated = (job.animData.currentAnimation != nullptr) ? 1.0f : 0.0f;
        float hasBlend   = (job.animData.blendAnimation != nullptr) ? 1.0f : 0.0f;
        skinParams       = Vec4(boneCount, 1.0f, isAnimated, hasBlend);
      }
    }
    geometry.skinParams            = skinParams;
    geometry.animBlendFactorAndPad = Vec4(job.animData.animationBlendFactor, 0.0f, 0.0f, 0.0f);
    geometry.materialData          = job.Material->GetCacheItem().data;

    // A depth only program reads the geometry head alone, so neither the rest is filled nor sent.
    if (program->m_perDrawDataSize == sizeof(PerDrawGeometryLayout))
    {
      AppendPerDrawData(program);
      return;
    }

    ubo.modelWithoutTranslate = m_modelWithoutTranslate;
    ubo.iblRotation           = m_iblRotation;
    ubo.iblSecondaryRotation  = m_secondaryIblRotation;
    ubo.viewportSizeAndPad    = Vec4((float) m_viewportRect.x, (float) m_viewportRect.y, 0.0f, 0.0f);
    ubo.drawCommand           = m_drawCommand;

    // Pack the 24 ints into 6 ivec4. std140 would otherwise grow each int to 16 bytes.
    std::memcpy(ubo.activePointLightIndices, m_activePointLightIndices.data(), sizeof(int) * 24);
    std::memcpy(ubo.activeSpotLightIndices, m_activeSpotLightIndices.data(), sizeof(int) * 24);
    ubo.lightCounts = IVec4(m_activePointLightCount, m_activeSpotLightCount, 0, 0);

    // A lightmapped job carries its rectangle in the atlas; SetDataTextures bound the atlas itself.
    if (job.Lightmap != nullptr && job.Lightmap->GetAtlasTexture() != nullptr)
    {
      ubo.lightmapScaleOffset = job.Lightmap->GetScaleOffsetVal();
      ubo.lightmapParams      = Vec4(1.0f, job.Lightmap->GetIntensityVal() * m_lightmapIntensity, 0.0f, 0.0f);
    }
    else
    {
      ubo.lightmapScaleOffset = Vec4(1.0f, 1.0f, 0.0f, 0.0f);
      ubo.lightmapParams      = Vec4(0.0f);
    }

    AppendPerDrawData(program);
  }

  void Renderer::AppendPerDrawData(const GpuProgramPtr& program)
  {
    const PerDrawUboLayout& ubo = m_globalGpuBuffers->perDrawBuffer.m_data;
    const auto append           = [this](const void* data, size_t size) -> void
    {
      const ubyte* bytes = static_cast<const ubyte*>(data);
      m_listedDrawData.insert(m_listedDrawData.end(), bytes, bytes + size);
    };

    append(&ubo, program->m_perDrawDataSize);

    if (program->m_perDrawInstances)
    {
      // The matrices go right behind what the program reads of the block. A draw that did not come through
      // RenderInstances has one instance, the job itself.
      const InstanceRows ownRows(m_model);
      const bool ownInstance = m_batchInstances == nullptr;
      append(ownInstance ? &ownRows : m_batchInstances,
             (ownInstance ? 1 : m_batchInstanceCount) * sizeof(InstanceRows));
    }
  }

  TexturePtr Renderer::GetDefaultTexture(int slot)
  {
    ShaderResource::ViewType viewType = ShaderResource::ViewType::Tex2D;
    if (m_currentProgram != nullptr)
    {
      for (const ShaderResource& res : m_currentProgram->m_resources)
      {
        if (res.slot == slot)
        {
          viewType = res.viewType;
          break;
        }
      }
    }

    // A 2D stand-in bound to a cube sampler is INVALID_OPERATION at the draw, worse than the
    // warning this exists to remove. Cube slots keep the old behaviour (unbound).
    if (viewType == ShaderResource::ViewType::TexCube)
    {
      return nullptr;
    }

    // An unsigned integer sampler needs an unsigned integer texture behind it: WebGL 2 refuses a
    // draw whose usampler3D unit holds a float or normalized texture, even one it never reads.
    if (viewType == ShaderResource::ViewType::Tex3DUint)
    {
      if (m_defaultTex3DUint == nullptr)
      {
        uint pixel[4] = {0, 0, 0, 0};

        TextureSettings settings;
        settings.Target         = GraphicTypes::Target3D;
        settings.WarpS          = GraphicTypes::UVClampToEdge;
        settings.WarpT          = GraphicTypes::UVClampToEdge;
        settings.WarpR          = GraphicTypes::UVClampToEdge;
        settings.MinFilter      = GraphicTypes::SampleNearest;
        settings.MagFilter      = GraphicTypes::SampleNearest;
        settings.InternalFormat = GraphicTypes::FormatRGBA32UI;
        settings.Format         = GraphicTypes::FormatRGBAInteger;
        settings.Type           = GraphicTypes::TypeUnsignedInt;
        settings.Depth          = 1;

        DataTexturePtr tex      = MakeNewPtr<DataTexture>();
        tex->NativeConstruct(1, 1, settings, "DefaultZero3DUint");
        tex->Init(pixel);
        m_defaultTex3DUint = tex;
      }

      return m_defaultTex3DUint;
    }

    const bool is3D    = viewType == ShaderResource::ViewType::Tex3D;
    const bool isArray = viewType == ShaderResource::ViewType::Tex2DArray;
    TexturePtr& target = is3D ? m_defaultTex3D : (isArray ? m_defaultTexArray : m_defaultTex2D);
    if (target == nullptr)
    {
      // Black opaque is what a sampler reads with nothing bound; matching that value keeps the
      // rendered picture identical while the unit becomes complete.
      uint8 pixel[4] = {0, 0, 0, 255};

      TextureSettings settings;
      settings.Target =
          is3D ? GraphicTypes::Target3D : (isArray ? GraphicTypes::Target2DArray : GraphicTypes::Target2D);
      settings.WarpS          = GraphicTypes::UVClampToEdge;
      settings.WarpT          = GraphicTypes::UVClampToEdge;
      settings.WarpR          = GraphicTypes::UVClampToEdge;
      settings.MinFilter      = GraphicTypes::SampleNearest;
      settings.MagFilter      = GraphicTypes::SampleNearest;
      settings.InternalFormat = GraphicTypes::FormatRGBA8;
      settings.Format         = GraphicTypes::FormatRGBA;
      settings.Type           = GraphicTypes::TypeUnsignedByte;
      settings.Layers         = isArray ? 1 : 0;
      settings.Depth          = is3D ? 1 : 0;

      DataTexturePtr tex      = MakeNewPtr<DataTexture>();
      tex->NativeConstruct(1, 1, settings, is3D ? "DefaultBlack3D" : (isArray ? "DefaultBlackArray" : "DefaultBlack"));
      tex->Init(pixel);
      target = tex;
    }

    return target;
  }

  void Renderer::SetTexture(ubyte slotIndx, TexturePtr texture)
  {
    assert(slotIndx < RHIConstants::TextureSlotCount && "You exceed texture slot count");

    // Every sampler a program declares above the device's unit count is a slot that can never be
    // bound. Dropping it here keeps the draw alive and names the budget once, instead of letting the
    // backend issue an invalid glActiveTexture for it on every draw.
    if (slotIndx >= GetMaxTextureUnits())
    {
      if (!m_loggedTextureUnitOverflow)
      {
        m_loggedTextureUnitOverflow = true;

        // Name the program and its declared samplers: the slot alone says nothing about which
        // shader is over budget, and on a device this is the only clue the log carries.
        String program              = "unknown";
        if (m_currentProgram != nullptr && m_currentProgram->m_shaders.size() > 1 &&
            m_currentProgram->m_shaders[1] != nullptr)
        {
          program = m_currentProgram->m_shaders[1]->GetFile();
        }

        String resources;
        if (m_currentProgram != nullptr)
        {
          for (const ShaderResource& res : m_currentProgram->m_resources)
          {
            if (res.type == ShaderResource::Type::Texture)
            {
              resources += res.name + "=" + std::to_string(res.slot) + " ";
            }
          }
        }

        GetLogger()->Log(LogType::Warning,
                         "Shader sampler slot %d exceeds the %d units this device exposes; the bind is "
                         "dropped. Fragment shader: %s. Texture resources: %s",
                         (int) slotIndx,
                         GetMaxTextureUnits(),
                         program.c_str(),
                         resources.c_str());
      }
      return;
    }

    // A slot left empty does not sample as "nothing": GL hands the shader black opaque and WebGL
    // logs a warning on every draw that samples it. Bind the black stand-in instead, which is the
    // same value with a complete unit.
    if (texture == nullptr)
    {
      texture = GetDefaultTexture(slotIndx);
    }

    if (m_recordingDraw)
    {
      m_listedTextures.push_back({std::move(texture), slotIndx});
      return;
    }
    m_backend->BindTexture(slotIndx, texture);
  }

  void Renderer::SetTexture(const char* semanticName, TexturePtr texture)
  {
    // The previous version silently no-op'd when m_currentProgram was null, which is exactly
    // what hid the SSAO bug: SetTexture("s_normalDepth", ...) ran before the program was
    // bound and the call vanished. Now we fail loudly - the new entry point is
    // PassRequirements::semanticTextures, which guarantees program-bind happens first.
    if (m_currentProgram == nullptr)
    {
      TK_ERR("Renderer::SetTexture(\"%s\") called with no current program. "
             "Use PassRequirements::semanticTextures or bind the program first.",
             semanticName);
      return;
    }
    int slot = m_currentProgram->GetTextureSlot(semanticName);
    if (slot == -1)
    {
      TK_WRN("Renderer::SetTexture: current program has no resource named \"%s\".", semanticName);
      return;
    }
    SetTexture((ubyte) slot, texture);
  }

  void Renderer::BindUniformBuffer(int slot, UniformBuffer* ubo)
  {
    assert(ubo != nullptr);
    assert(ubo->m_slot == slot && "UBO m_slot must match the requested binding slot");
    if (ubo->m_slot == ReservedUniformBufferSlots::PerDrawData)
    {
      // The per draw blocks go up with the draw list, see FlushDrawList.
      return;
    }
    m_backend->BindUniformBuffer(ubo, slot);
  }

  void Renderer::SetShadowAtlas(TexturePtr shadowAtlas) { m_shadowAtlas = shadowAtlas; }

  CubeMapPtr Renderer::GenerateCubemapFrom2DTexture(TexturePtr texture,
                                                    uint size,
                                                    float exposure,
                                                    GraphicTypes minFilter)
  {
    Stats::BeginGpuScope("GenerateCubemapFrom2DTexture");

    // Mip maps are generated for this cubemap on purpose. Every consumer that filters it needs the
    // mip chain: preFilterEnvMapFrag picks a source level per sample from the sample's solid angle,
    // and cubemapToEquirectFrag reads a level for the irradiance cache bake. Without the chain both
    // textureLod calls clamped to level 0, so the pre-filter sampled the full resolution source with
    // a filter footprint far smaller than one output texel. That is what produced the mottled
    // ("cloudy") irradiance, and it also made every fetch pull a high resolution texel instead of a
    // cache resident mip. See Hdri::GenerateIrradianceCaches.
    TextureSettings set = {
        GraphicTypes::TargetCubeMap,
        GraphicTypes::UVClampToEdge,
        GraphicTypes::UVClampToEdge,
        GraphicTypes::UVClampToEdge,
        GraphicTypes::SampleLinear,
        GraphicTypes::SampleLinear,
        GraphicTypes::FormatRGBA16F,
        GraphicTypes::FormatRGBA,
        GraphicTypes::TypeFloat,
        MsaaSampleCount::x0,
        0,   // Layers
        0,   // Depth (3D only)
        true // GenerateMipMap: the prefilter samples every level
    };

    // Assigning minFilter inside the brace list above would land it on WarpS: both are GraphicTypes,
    // so the mistake compiles. It left MinFilter at its UVRepeat default, i.e. GL_REPEAT on GL, which
    // is not a filter mode at all -- that made the cubemap texture incomplete and every textureLod
    // against it undefined.
    set.MinFilter             = minFilter;

    RenderTargetPtr cubeMapRt = MakeNewPtr<RenderTarget>(size, size, set, "EquirectToCubeMapRT");
    cubeMapRt->Init();

    // Create material
    MaterialPtr mat = MakeNewPtr<Material>();
    ShaderPtr vert  = GetShaderManager()->Create<Shader>(ShaderPath("equirectToCubeVert.shader", true));
    ShaderPtr frag  = GetShaderManager()->Create<Shader>(ShaderPath("equirectToCubeFrag.shader", true));

    mat->SetDiffuseTextureVal(texture);
    mat->SetVertexShaderVal(vert);
    mat->SetFragmentShaderVal(frag);
    mat->cullMode = CullingType::TwoSided;
    mat->Init();

    if (!m_cubemapEquirectBufferInitialized)
    {
      m_cubemapEquirectBuffer.Init(7);
      m_cubemapEquirectBufferInitialized = true;
    }
    m_cubemapEquirectBuffer.m_data.exposureAndPad = Vec4(exposure, 0.0f, 0.0f, 0.0f);
    m_cubemapEquirectBuffer.m_data.lodLevelAndPad = IVec4(0);
    m_cubemapEquirectBuffer.Invalidate();
    m_cubemapEquirectBuffer.Map();

    m_oneColorAttachmentFramebuffer->ReconstructIfNeeded({(int) size, (int) size, false, false});

    // Views for 6 different angles
    CameraPtr cam = MakeNewPtr<Camera>();
    cam->SetLens(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
#ifdef TK_VULKAN
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f))};
#else // opengl
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, -1.0f, 0.0f))};
#endif

    for (int i = 0; i < 6; i++)
    {
      Vec3 pos, sca;
      Quaternion rot;

      Mat4 invView = glm::inverse(views[i]);
      DecomposeMatrix(invView, &pos, &rot, &sca);

      cam->m_node->SetTranslation(ZERO, TransformationSpace::TS_WORLD);
      cam->m_node->SetOrientation(rot, TransformationSpace::TS_WORLD);
      cam->m_node->SetScale(sca);

      m_oneColorAttachmentFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                                          cubeMapRt,
                                                          0,
                                                          -1,
                                                          (Framebuffer::CubemapFace) i);

      SetFramebuffer(m_oneColorAttachmentFramebuffer, GraphicBitFields::None);
      DrawCube(cam, mat);
      FinishPass();
    }

    SetFramebuffer(nullptr, GraphicBitFields::None);
    FinishPass();

    // Fill the chain now that all six faces carry the rendered image. The chain was allocated at
    // creation time (render targets do not generate mips in Init -- see RenderTarget::Init), so its
    // upper levels held uninitialized storage until this point. Anything reading a non zero
    // textureLod level off this cubemap (preFilterEnvMapFrag) sampled that storage.
    cubeMapRt->GenerateMipMaps();

    CubeMapPtr cubeMap = MakeNewPtr<CubeMap>();
    cubeMap->Consume(cubeMapRt);

    Stats::EndGpuScope();

    return cubeMap;
  }

  TexturePtr Renderer::GenerateEquiRectengularProjection(CubeMapPtr cubemap, int level, float exposure, void** pixels)
  {
    UVec2 rectSize = cubemap->GetEquiRectengularMapSize();
    int mipWidth   = rectSize.x >> level;
    int mipHeight  = rectSize.y >> level;

    // Enlarge the cube map to a single texture.
    RenderTargetPtr euqiRectTexture =
        MakeNewPtr<RenderTarget>(mipWidth, mipHeight, TextureSettings(), "CubemapToEquiRectRT");
    euqiRectTexture->Init();

    // Store current frame buffer.
    FramebufferPtr prevBuffer = GetFrameBuffer();
    m_oneColorAttachmentFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, euqiRectTexture);
    SetFramebuffer(m_oneColorAttachmentFramebuffer, GraphicBitFields::AllBits);

    ShaderManager* shaderMan   = GetShaderManager();
    MaterialPtr cubeToEquiRect = MakeNewPtr<Material>();
    ShaderPtr frag             = shaderMan->Create<Shader>(ShaderPath("cubemapToEquirectFrag.shader", true));
    ShaderPtr vert             = shaderMan->Create<Shader>(ShaderPath("fullQuadVert.shader", true));
    cubeToEquiRect->SetFragmentShaderVal(frag);
    cubeToEquiRect->SetVertexShaderVal(vert);
    cubeToEquiRect->m_cubeMap = cubemap;
    cubeToEquiRect->Init();

    if (!m_cubemapEquirectBufferInitialized)
    {
      m_cubemapEquirectBuffer.Init(7);
      m_cubemapEquirectBufferInitialized = true;
    }
    m_cubemapEquirectBuffer.m_data.exposureAndPad = Vec4(exposure, 0.0f, 0.0f, 0.0f);
    m_cubemapEquirectBuffer.m_data.lodLevelAndPad = IVec4(level, 0, 0, 0);
    m_cubemapEquirectBuffer.Invalidate();
    m_cubemapEquirectBuffer.Map();

    DrawFullQuad(cubeToEquiRect);
    FinishPass();

    if (pixels != nullptr)
    {
      uint64 requiredSize = mipWidth * mipHeight * 4 * sizeof(float);
      *pixels             = new float[requiredSize];
      m_backend->ReadPixels(0, 0, mipWidth, mipHeight, GraphicTypes::FormatRGBA, GraphicTypes::TypeFloat, *pixels);
    }

    SetFramebuffer(prevBuffer, GraphicBitFields::None);
    FinishPass();

    return euqiRectTexture;
  }

  void Renderer::CopyCubeMapToMipLevel(CubeMapPtr src, CubeMapPtr dst, int mipLevel)
  {
    FramebufferSettings fbs;
    fbs.width                  = dst->m_width;
    fbs.height                 = dst->m_height;
    fbs.useDefaultDepth        = false;

    FramebufferPtr writeBuffer = MakeNewPtr<Framebuffer>(fbs);
    writeBuffer->Init();

    fbs.width                 = src->m_width;
    fbs.height                = src->m_height;

    FramebufferPtr readBuffer = MakeNewPtr<Framebuffer>(fbs);
    readBuffer->Init();

    for (int i = 0; i < 6; i++)
    {
      writeBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                      dst->m_consumedRT,
                                      mipLevel,
                                      -1,
                                      Framebuffer::CubemapFace(i));

      readBuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                     src->m_consumedRT,
                                     0,
                                     -1,
                                     Framebuffer::CubemapFace(i));

      m_backend->CopyCubemapFaceFromFramebuffer(dst.get(),
                                                i,
                                                mipLevel,
                                                src->m_width,
                                                src->m_height,
                                                readBuffer.get(),
                                                writeBuffer.get());
    }
  }

  CubeMapPtr Renderer::GenerateDiffuseEnvMap(CubeMapPtr cubemap, int size)
  {
    Stats::BeginGpuScope("GenerateDiffuseEnvMap");

    const TextureSettings set = {GraphicTypes::TargetCubeMap,
                                 GraphicTypes::UVClampToEdge,
                                 GraphicTypes::UVClampToEdge,
                                 GraphicTypes::UVClampToEdge,
                                 GraphicTypes::SampleNearest,
                                 GraphicTypes::SampleNearest,
                                 GraphicTypes::FormatRGBA16F,
                                 GraphicTypes::FormatRGBA,
                                 GraphicTypes::TypeFloat,
                                 MsaaSampleCount::x0,
                                 false};

    // Don't allow caches bigger than the actual image.
    size                      = glm::min(size, cubemap->m_width);

    RenderTargetPtr cubeMapRt = MakeNewPtr<RenderTarget>(size, size, set, "DiffuseIRCacheRT");
    cubeMapRt->Init();

    // Views for 6 different angles
    CameraPtr cam = MakeNewPtr<Camera>();
    cam->SetLens(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
#ifdef TK_VULKAN
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f))};
#else // opengl
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, -1.0f, 0.0f))};
#endif

    // Create material
    MaterialPtr mat = MakeNewPtr<Material>();
    ShaderPtr vert  = GetShaderManager()->Create<Shader>(ShaderPath("irradianceGenerateVert.shader", true));
    ShaderPtr frag  = GetShaderManager()->Create<Shader>(ShaderPath("irradianceGenerateFrag.shader", true));

    mat->m_cubeMap  = cubemap;
    mat->SetFragmentShaderVal(frag);
    mat->SetVertexShaderVal(vert);
    mat->cullMode = CullingType::TwoSided;
    mat->Init();

    m_oneColorAttachmentFramebuffer->ReconstructIfNeeded({size, size, false, false});

    for (int i = 0; i < 6; i++)
    {
      Vec3 pos;
      Quaternion rot;
      Vec3 sca;
      Mat4 invView = glm::inverse(views[i]);
      DecomposeMatrix(invView, &pos, &rot, &sca);

      cam->m_node->SetTranslation(ZERO, TransformationSpace::TS_WORLD);
      cam->m_node->SetOrientation(rot, TransformationSpace::TS_WORLD);
      cam->m_node->SetScale(sca);

      m_oneColorAttachmentFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                                          cubeMapRt,
                                                          0,
                                                          -1,
                                                          (Framebuffer::CubemapFace) i);

      SetFramebuffer(m_oneColorAttachmentFramebuffer, GraphicBitFields::None);
      DrawCube(cam, mat);
      FinishPass();
    }

    SetFramebuffer(nullptr, GraphicBitFields::None);
    FinishPass();

    CubeMapPtr newCubeMap = MakeNewPtr<CubeMap>();
    newCubeMap->Consume(cubeMapRt);

    Stats::EndGpuScope();

    return newCubeMap;
  }

  CubeMapPtr Renderer::GenerateSpecularEnvMap(CubeMapPtr cubemap, int size, int mipMaps)
  {
    Stats::BeginGpuScope("GenerateSpecularEnvMap");

    const TextureSettings set  = {GraphicTypes::TargetCubeMap,
                                  GraphicTypes::UVClampToEdge,
                                  GraphicTypes::UVClampToEdge,
                                  GraphicTypes::UVClampToEdge,
                                  GraphicTypes::SampleLinearMipmapLinear,
                                  GraphicTypes::SampleLinear,
                                  GraphicTypes::FormatRGBA16F,
                                  GraphicTypes::FormatRGBA,
                                  GraphicTypes::TypeFloat,
                                  MsaaSampleCount::x0,
                                  false};

    // Don't allow caches bigger than the actual image.
    size                       = glm::min(size, cubemap->m_width);

    TextureSettings cubemapSet = set;
    cubemapSet.GenerateMipMap  = true;
    RenderTargetPtr cubemapRt  = MakeNewPtr<RenderTarget>(size, size, cubemapSet);
    cubemapRt->Init();

    // Allocates the chain the pre-filter writes into one level at a time via
    // CopyCubemapFaceFromFramebuffer. Calling this is what keeps GenerateMipMaps from blurring the
    // already baked levels into each other.
    cubemapRt->GenerateMipMaps();

    // Views for 6 different angles
    CameraPtr cam = MakeNewPtr<Camera>();
    cam->SetLens(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
#ifdef TK_VULKAN
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f))};
#else
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, -1.0f, 0.0f))};
#endif

    // Create material
    MaterialPtr mat = MakeNewPtr<Material>();
    ShaderPtr vert  = GetShaderManager()->Create<Shader>(ShaderPath("positionVert.shader", true));
    ShaderPtr frag  = GetShaderManager()->Create<Shader>(ShaderPath("preFilterEnvMapFrag.shader", true));

    mat->m_cubeMap  = cubemap;
    mat->SetFragmentShaderVal(frag);
    mat->SetVertexShaderVal(vert);
    mat->cullMode = CullingType::TwoSided;
    mat->Init();

    assert(size >= 128 && "Due to RHIConstants::SpecularIBLLods, it can't be lower than this resolution.");
    for (int mip = 0; mip < mipMaps; mip++)
    {
      Stats::BeginGpuScope("SpecularEnvMapMip" + std::to_string(mip));

      int mipSize = (int) (size * std::powf(0.5f, (float) mip));

      m_oneColorAttachmentFramebuffer->ReconstructIfNeeded({mipSize, mipSize, false, false});

      // Create a temporary cubemap for each mipmap level
      RenderTargetPtr mipCubeRt = MakeNewPtr<RenderTarget>(mipSize, mipSize, set);
      mipCubeRt->Init();

      for (int i = 0; i < 6; ++i)
      {
        Vec3 pos;
        Quaternion rot;
        Vec3 sca;
        Mat4 invView = glm::inverse(views[i]);
        DecomposeMatrix(invView, &pos, &rot, &sca);

        cam->m_node->SetTranslation(ZERO, TransformationSpace::TS_WORLD);
        cam->m_node->SetOrientation(rot, TransformationSpace::TS_WORLD);
        cam->m_node->SetScale(sca);

        m_oneColorAttachmentFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                                            mipCubeRt,
                                                            0,
                                                            -1,
                                                            (Framebuffer::CubemapFace) i);

        SetFramebuffer(m_oneColorAttachmentFramebuffer, GraphicBitFields::None);

        if (!m_preFilterEnvMapBufferInitialized)
        {
          m_preFilterEnvMapBuffer.Init(7);
          m_preFilterEnvMapBufferInitialized = true;
        }
        // Each level stores the roughness it is prefiltred for. The lookup side reads the chain linearly
        // in roughness (RoughnessToLod in ibl.shader), so a level's roughness is its linear share of the
        // chain. The two are one rule: a level placed on a different curve would read back as a roughness
        // the material does not have, and a surface of roughness 0.044 would blur as if it were 0.086.
        const float levelRough                = (float) mip / (float) (mipMaps - 1);

        m_preFilterEnvMapBuffer.m_data.params = Vec4((float) mipSize, levelRough, 0.0f, 0.0f);
        m_preFilterEnvMapBuffer.Invalidate();
        m_preFilterEnvMapBuffer.Map();

        m_backend->BindTexture(0, cubemap);

        DrawCube(cam, mat);
        FinishPass();

        // Copy color attachment to cubemap's correct mip level and face.
        m_backend->CopyCubemapFaceFromFramebuffer(cubemapRt.get(),
                                                  i,
                                                  mip,
                                                  mipSize,
                                                  mipSize,
                                                  m_oneColorAttachmentFramebuffer.get(),
                                                  nullptr);
      }

      Stats::EndGpuScope();
    }

    SetFramebuffer(nullptr, GraphicBitFields::None);
    FinishPass();

    // Clamp texture max mip level to the last bake level.
    m_backend->SetTextureMaxMipLevel(cubemapRt.get(), mipMaps - 1);

    CubeMapPtr newCubeMap = MakeNewPtr<CubeMap>();
    newCubeMap->Consume(cubemapRt);

    Stats::EndGpuScope();

    return newCubeMap;
  }

  CubeMapPtr Renderer::RenderToCubeMap(ForwardSceneRenderPath* renderPath,
                                       const Mat4& worldTransform,
                                       const Vec3& originOffset,
                                       float near,
                                       float far,
                                       uint resolution,
                                       const float* perFaceClipDist)
  {
    TK_PROFILE_FUNCTION();

    Stats::BeginGpuScope("RenderToCubeMap");

    // Create cubemap render target.
    const TextureSettings cubeMapSettings = {GraphicTypes::TargetCubeMap,
                                             GraphicTypes::UVClampToEdge,
                                             GraphicTypes::UVClampToEdge,
                                             GraphicTypes::UVClampToEdge,
                                             GraphicTypes::SampleLinearMipmapLinear,
                                             GraphicTypes::SampleLinear,
                                             GraphicTypes::FormatRGBA16F,
                                             GraphicTypes::FormatRGBA,
                                             GraphicTypes::TypeFloat,
                                             MsaaSampleCount::x0,
                                             0,
                                             false};

    RenderTargetPtr cubeMapRt = MakeNewPtr<RenderTarget>(resolution, resolution, cubeMapSettings, "RenderToCubeMapRT");
    cubeMapRt->Init();

    // Create framebuffer for rendering each face.
    FramebufferPtr cubeFb = MakeNewPtr<Framebuffer>("RenderToCubeMapFB");
    cubeFb->ReconstructIfNeeded({(int) resolution, (int) resolution, false, true});

    // Create camera for cubemap capture.
    CameraPtr cam = MakeNewPtr<Camera>();
    cam->SetLens(glm::radians(90.0f), 1.0f, near, far);

    // 6 cubemap face view matrices.
#ifdef TK_VULKAN
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, 1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f))};
#else // opengl
    Mat4 views[] = {glm::lookAt(ZERO, Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(-1.0f, 0.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, -1.0f, 0.0f), Vec3(0.0f, 0.0f, -1.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, 1.0f), Vec3(0.0f, -1.0f, 0.0f)),
                    glm::lookAt(ZERO, Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, -1.0f, 0.0f))};
#endif
    // Save original render path params.
    CameraPtr origCam                    = renderPath->m_params.Cam;
    FramebufferPtr origFramebuffer       = renderPath->m_params.MainFramebuffer;

    // Disable all post-processing for cubemap capture.
    // Post-process passes (gamma/tonemap/FXAA, bloom, DoF, SSAO) are incompatible
    // with cubemap face render targets and would corrupt the output.
    PostProcessingSettingsPtr origPPS    = renderPath->m_params.postProcessSettings;
    PostProcessingSettingsPtr capturePPS = MakeNewPtr<PostProcessingSettings>();
    capturePPS->SetTonemappingEnabledVal(false);
    capturePPS->SetGammaCorrectionEnabledVal(false);
    capturePPS->SetFXAAEnabledVal(false);
    capturePPS->SetBloomEnabledVal(false);
    capturePPS->SetSSAOEnabledVal(false);
    capturePPS->SetDepthOfFieldEnabledVal(false);

    renderPath->m_params.postProcessSettings = capturePPS;

    // `ibl.shader` samples the captured cubemap in the volume's local frame, so a face has to be
    // the volume LOCAL axis of that face and not the world aligned one: the volume orientation is
    // composed on top of the canonical (per backend) face rotation. Without that composition a
    // rotated volume reads its own probe back rotated by the inverse of its orientation, because
    // the capture would be world aligned while the lookup is not.
    Quaternion volumeOrientation;
    DecomposeMatrix(worldTransform, nullptr, &volumeOrientation, nullptr);

    for (int i = 0; i < 6; i++)
    {
      Quaternion faceOrientation;
      Mat4 invView = glm::inverse(views[i]);
      DecomposeMatrix(invView, nullptr, &faceOrientation, nullptr);

      Vec3 capturePos = Vec3(worldTransform * Vec4(originOffset, 1.0f));
      cam->m_node->SetTranslation(capturePos);
      cam->m_node->SetOrientation(volumeOrientation * faceOrientation);

      // Set color attachment to the corresponding cubemap face.
      cubeFb->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0,
                                 cubeMapRt,
                                 0,
                                 -1,
                                 (Framebuffer::CubemapFace) i);

      // Set per-face far clip distance on the camera.
      if (perFaceClipDist != nullptr)
      {
        cam->SetLens(glm::radians(90.0f), 1.0f, near, perFaceClipDist[i]);
      }

      // Override render path params for this face.
      renderPath->m_params.Cam             = cam;
      renderPath->m_params.MainFramebuffer = cubeFb;

      // Render the scene for this face.
      renderPath->Render(this);
    }

    // Restore original render path params.
    renderPath->m_params.Cam                 = origCam;
    renderPath->m_params.MainFramebuffer     = origFramebuffer;
    renderPath->m_params.postProcessSettings = origPPS;

    // Create the cubemap from the render target.
    CubeMapPtr cubemap                       = MakeNewPtr<CubeMap>();
    cubemap->Consume(cubeMapRt);

    // Generate mip maps for the captured cubemap so that mipmap-filtered sampling
    // in irradiance generation shaders works correctly (incomplete mip chain causes black).
    cubemap->GenerateMipMaps();

    Stats::EndGpuScope();

    return cubemap;
  }

  // GlobalGpuBuffers
  //////////////////////////////////////////

  void GlobalGpuBuffers::InitGlobalGpuBuffers()
  {
    graphicConstantBuffer.Init();
    cameraGpuBuffer.Init();
    directionalLightBuffer.Init();
    pointLighBuffer.Init();
    spotLightBuffer.Init();
    perDrawBuffer.Init();

    // Set global buffers to reserved slots.
    cameraGpuBuffer.GetBuffer().m_slot               = ReservedUniformBufferSlots::CameraData;
    graphicConstantBuffer.GetBuffer().m_slot         = ReservedUniformBufferSlots::GraphicConstantsData;
    perDrawBuffer.GetBuffer().m_slot                 = ReservedUniformBufferSlots::PerDrawData;
    directionalLightBuffer.m_lightDataBuffer.m_slot  = ReservedUniformBufferSlots::DirectionalLightBuffer;
    directionalLightBuffer.m_shadowDataBuffer.m_slot = ReservedUniformBufferSlots::DirectionalShadowBuffer;
    pointLighBuffer.m_gpuBuffer.m_slot               = ReservedUniformBufferSlots::PointLightCache;
    spotLightBuffer.m_gpuBuffer.m_slot               = ReservedUniformBufferSlots::SpotLightCache;

    // Fill lookup table.
    m_bufferTable[0] = {"CameraData", ReservedUniformBufferSlots::CameraData, &cameraGpuBuffer.GetBuffer()};
    m_bufferTable[1] = {"GraphicConstatsData",
                        ReservedUniformBufferSlots::GraphicConstantsData,
                        &graphicConstantBuffer.GetBuffer()};
    m_bufferTable[2] = {"PerDrawData", ReservedUniformBufferSlots::PerDrawData, &perDrawBuffer.GetBuffer()};
    m_bufferTable[3] = {"DirectionalLightBuffer",
                        ReservedUniformBufferSlots::DirectionalLightBuffer,
                        &directionalLightBuffer.m_lightDataBuffer};
    m_bufferTable[4] = {"DirectionalShadowBuffer",
                        ReservedUniformBufferSlots::DirectionalShadowBuffer,
                        &directionalLightBuffer.m_shadowDataBuffer};
    m_bufferTable[5] = {"PointLightCache", ReservedUniformBufferSlots::PointLightCache, &pointLighBuffer.m_gpuBuffer};
    m_bufferTable[6] = {"SpotLightCache", ReservedUniformBufferSlots::SpotLightCache, &spotLightBuffer.m_gpuBuffer};

    // The vertex stage of an instanced program declares the per draw block under this name.
    m_bufferTable[7] = {"PerDrawInstanceData", ReservedUniformBufferSlots::PerDrawData, &perDrawBuffer.GetBuffer()};
  }

  const GlobalBufferInfo* GlobalGpuBuffers::FindGlobalBufferInfo(const char* blockName) const
  {
    for (int i = 0; i < BlockNameCount; ++i)
    {
      if (strcmp(blockName, m_bufferTable[i].name) == 0)
        return &m_bufferTable[i];
    }
    return nullptr;
  }

} // namespace ToolKit
