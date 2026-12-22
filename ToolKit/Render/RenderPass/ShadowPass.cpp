/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ShadowPass.h"

#include "Camera.h"
#include "DirectionComponent.h"
#include "Light.h"
#include "Logger.h"
#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "RHI.h"
#include "RenderSystem.h"
#include "Scene.h"
#include "SkeletonComponent.h"
#include "Profiler.h"
#include "Stats.h"
#include "ToolKit.h"

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    /**
     * Resolves the shadow map layout of a light.
     *
     * The project setting picks the algorithm for point lights, and a light can ask for the cube on
     * its own. Every other light type renders a single perspective map and answers false, which keeps
     * the callers free of a light type test.
     */
    bool UseCubeShadowMap(const Light* light)
    {
      if (light->GetLightType() != Light::LightType::Point)
      {
        return false;
      }

      const ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;
      return shadows->PointShadowUsesCubemap(static_cast<const PointLight*>(light)->GetForceCubemapShadowVal());
    }

    /**
     * Atlas slots a light's shadow map occupies.
     *
     * A point light needs one slot per map - six faces for a cube, two hemispheres for a paraboloid -
     * a directional light one per cascade, and a spot light the single map it renders.
     */
    int ShadowSlotCount(const Light* light, bool cube)
    {
      switch (light->GetLightType())
      {
        case Light::LightType::Point:
          return cube ? 6 : 2;
        case Light::LightType::Directional:
          return (int) GetEngineSettings().m_graphics->m_shadows->GetCascadeCountVal();
        case Light::LightType::Spot:
        default:
          return 1;
      }
    }

    /**
     * How far next to a texel the filters read a shadow map, in texels: the blur of the map, and what the lighting
     * shader adds when it samples it.
     */
    float ShadowFilterReach()
    {
      // The widest pcf kernel, the jitter, the bilinear tap and the half texel a caster is rasterized short of its
      // edge. See shadow.shader.
      constexpr float samplingReach   = 4.0f;

      // Every blur pass is a binomial kernel of its own, see Renderer::ApplyGaussianBlurToArrayLayerSlots.
      const ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;
      const int kernelSize            = shadows->GetVSMBlurKernelSizeVal().GetValue<int>();
      const int passCount             = shadows->GetVSMBlurTapCountVal().GetValue<int>();

      return samplingReach + float((kernelSize - 1) * passCount) * 0.5f;
    }
  } // namespace

  ShadowPass::ShadowPass() : Pass("ShadowPass")
  {
    // Order must match with TextureUtil.shader::UVWToUVLayer
    Mat4 views[CubemapFaceCount];
    GetCubemapViews(ZERO, views);

    for (int i = 0; i < CubemapFaceCount; i++)
    {
      DecomposeMatrix(views[i], nullptr, &m_cubeMapRotations[i], nullptr);
    }

    m_shadowAtlas               = MakeNewPtr<RenderTarget>("ShadowAtlassRT");
    m_shadowFramebuffer         = MakeNewPtr<Framebuffer>("ShadowPassFB");

    // Create shadow material
    auto createShadowMaterialFn = [](StringView vertexShader, StringView fragmentShader) -> MaterialPtr
    {
      ShaderPtr vert       = GetShaderManager()->Create<Shader>(ShaderPath(vertexShader.data(), true));
      ShaderPtr frag       = GetShaderManager()->Create<Shader>(ShaderPath(fragmentShader.data(), true));

      MaterialPtr material = MakeNewPtr<Material>();
      material->SetFragmentShaderVal(frag);
      material->SetVertexShaderVal(vert);
      material->blendFunction = BlendFunction::NONE;
      material->Init();

      return material;
    };

    m_shadowMatOrtho             = createShadowMaterialFn("orthogonalDepthVert.shader", "orthogonalDepthFrag.shader");
    m_shadowMatPersp             = createShadowMaterialFn("perspectiveDepthVert.shader", "perspectiveDepthFrag.shader");
    m_shadowMatParaboloid        = createShadowMaterialFn("paraboloidDepthVert.shader", "perspectiveDepthFrag.shader");

    // Pass-owned passive defaults. depthClampEnabled is refreshed per camera type before the
    // caster loop in RenderShadowCasters (true for directional, false otherwise).
    m_passState.depthTestEnabled = true;
    m_passState.depthWriteEnabled = true;

    // Shadow casters always render with blending off, regardless of what the material declares.
    // Pass-level override is the clean replacement for the old per-job blendFunction mutation.
    m_passState.blendOverride     = true;
    m_passState.blendOverrideFunc = BlendFunction::NONE;
  }

  ShadowPass::ShadowPass(const ShadowPassParams& params) : ShadowPass() { m_params = params; }

  ShadowPass::~ShadowPass() {}

  void ShadowPass::Render()
  {
    TK_PROFILE_FUNCTION();

    // The master switch. Off means no atlas render at all: the forward shader is built without the
    // CastShadow path in the same frame, so nothing would read what this pass wrote.
    if (!GetEngineSettings().m_graphics->m_shadows->GetCastShadowVal())
    {
      return;
    }

    if (m_lights.empty())
    {
      return;
    }

    Renderer* renderer        = GetRenderer();
    const Vec4 lastClearColor = renderer->m_clearColor;

    // Every shadow map is culled first so their instance tables go up in one upload, before any
    // shadow draw. An upload per cascade made the driver drain everything queued before it, four
    // times a frame, which showed up as frame time spikes and as GPU time spent on the copies.
    CullShadowViews();

    // Clear every atlas layer to the VSM neutral value. Per-layer FB + LOAD_OP_CLEAR variant
    // - each iteration opens an empty render pass for that layer's view, the GPU clears at RP
    // entry (free with HiZ/HiS), no SetColorAttachment churn.
    for (int layer = 0; layer < ShadowAtlas::LayerCount; ++layer)
    {
      renderer->SetFramebuffer(m_shadowFramebuffers[layer], GraphicBitFields::ColorBits, m_shadowClearColor);
      renderer->FinishPass();
    }

    // Main render loop, grouped by the first atlas layer each light occupies.
    for (int layerIndex = 0; layerIndex < (int) m_atlasLayerSwitchIndices.size(); layerIndex++)
    {
      int begin = m_atlasLayerSwitchIndices[layerIndex];
      int end   = (int) m_lights.size();
      if (layerIndex + 1 < (int) m_atlasLayerSwitchIndices.size())
      {
        end = m_atlasLayerSwitchIndices[layerIndex + 1];
      }

      // Open the pass at the first cascade's layer + clear the shared depth via LOAD_OP_CLEAR.
      // Subsequent cascades that live in a different layer trigger a pass switch inside
      // RenderShadowMaps (depth is preserved across switches via LOAD_OP_LOAD since the same
      // depth attachment is shared by every per-layer FB).
      const int firstLayer = m_lights[begin]->m_shadowAtlasLayers[0];
      renderer->SetFramebuffer(m_shadowFramebuffers[firstLayer], GraphicBitFields::DepthBits);
      m_currentRenderLayer = firstLayer;

      for (int i = begin; i < end; i++)
      {
        RenderShadowMaps(m_lights[i]);
      }

      renderer->FinishPass();
      m_currentRenderLayer = -1;
    }

    // Apply blur to the shadow atlas.
    BlurShadowAtlas();

    renderer->m_clearColor = lastClearColor;
  }

  void ShadowPass::PreRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PreRender();

    ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;

    // Same master switch as Render: with no shadow in the frame there is nothing to fit cascades to.
    if (!shadows->GetCastShadowVal())
    {
      m_lights.clear();
      return;
    }

    if (shadows->GetUseParallelSplitPartitioningVal())
    {
      float minDistance     = shadows->GetShadowMinDistanceVal();
      float maxDistance     = shadows->GetShadowMaxDistance();
      float lambda          = shadows->GetParallelSplitLambdaVal();

      float nearClip        = m_params.viewCamera->Near();
      float farClip         = m_params.viewCamera->Far();
      float clipRange       = farClip - nearClip;

      float minZ            = nearClip + minDistance * clipRange;
      float maxZ            = nearClip + maxDistance * clipRange;

      float range           = maxZ - minZ;
      float ratio           = maxZ / minZ;

      int cascadeCount      = shadows->GetCascadeCountVal();
      Vec4 cascadeDistances = shadows->GetCascadeDistancesVal();
      for (int i = 0; i < cascadeCount; i++)
      {
        float p             = (i + 1) / (float) (cascadeCount);
        float log           = minZ * std::pow(ratio, p);
        float uniform       = minZ + range * p;
        float d             = lambda * (log - uniform) + uniform;
        cascadeDistances[i] = (d - nearClip) / clipRange;
      }
      shadows->SetCascadeDistancesVal(cascadeDistances);
    }

    Renderer* renderer = GetRenderer();

    // Dropout non shadow casting lights.
    m_lights           = m_params.lights;
    erase_if(m_lights, [](Light* light) -> bool { return !light->GetCastShadowVal(); });

    InitShadowAtlas();

    erase_if(m_lights, [](Light* light) -> bool { return !light->HasValidShadowSlot(); });

    // Build the caster jobs once for the whole frame; every light and cascade reuses them. The array
    // belongs to PrepareShadowCasterJobs, which keeps it between frames, so it is not cleared here:
    // clearing it and then taking the cache's early out left an empty array behind while the batches
    // still indexed it, which read past the end and drew casters that were not in the scene.
    if (!m_lights.empty())
    {
      PrepareShadowCasterJobs();
    }
    else
    {
      m_shadowRenderData.jobs.clear();
      m_shadowBatches.clear();
      m_casterRanges.clear();
      m_casterVersion = ~0ull;
    }

    // Group lights by their first atlas layer and record layer switch indices.
    m_atlasLayerSwitchIndices.clear();
    auto it = m_lights.begin();
    for (int layer = 0; layer < ShadowAtlas::LayerCount; layer++)
    {
      auto next = std::partition(it, m_lights.end(), [layer](Light* l) { return l->m_shadowAtlasLayers[0] == layer; });
      if (next != it)
      {
        m_atlasLayerSwitchIndices.push_back((int) std::distance(m_lights.begin(), it));
      }
      it = next;
    }
  }

  void ShadowPass::PostRender()
  {
    TK_PROFILE_FUNCTION();

    Pass::PostRender();

    // Remap due to updated shadow matrices.
    LightRawPtrArray dlights;
    for (Light* l : m_params.lights)
    {
      if (l->GetLightType() == Light::Directional)
      {
        dlights.push_back(l);
      }
    }
    Renderer* renderer = GetRenderer();
    renderer->SetDirectionalLights(dlights);
    renderer->FinishPass();
  }

  RenderTargetPtr ShadowPass::GetShadowAtlas() { return m_shadowAtlas; }

  void ShadowPass::RenderShadowMaps(Light* light)
  {
    TK_PROFILE_FUNCTION();

    // Skip lights that didn't get valid atlas slots.
    if (!light->HasValidShadowSlot())
    {
      return;
    }

    Renderer* renderer        = GetRenderer();
    ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;
    uint resolution           = (uint) light->m_shadowResolution;

    // Switches the active pass to the per-layer framebuffer matching @p targetLayer if it isn't
    // already current. Depth attachment is shared across all per-layer FBs, so closing and
    // reopening preserves the in-progress depth content (LOAD_OP_LOAD).
    auto switchToLayer        = [&](int targetLayer)
    {
      if (targetLayer == m_currentRenderLayer)
      {
        return;
      }
      renderer->FinishPass();
      renderer->SetFramebuffer(m_shadowFramebuffers[targetLayer], GraphicBitFields::None);
      m_currentRenderLayer = targetLayer;
    };

    if (light->GetLightType() == Light::LightType::Directional)
    {
      Stats::BeginGpuScope("Directional Shadow Map");
      DirectionalLight* dLight = static_cast<DirectionalLight*>(light);

      // The cascade cameras were fitted by CullShadowViews.
      int cascadeCount         = shadows->GetCascadeCountVal();
      for (int i = 0; i < cascadeCount; i++)
      {
        switchToLayer(dLight->m_shadowAtlasLayers[i]);

        UVec2 coord = dLight->m_shadowAtlasCoords[i];
        renderer->SetViewportRect(coord.x, coord.y, resolution, resolution);

        RenderShadowCasters(light, dLight->m_cascadeShadowCameras[i]);
      }

      Stats::EndGpuScope();
    }
    else if (light->GetLightType() == Light::LightType::Point)
    {
      Stats::BeginGpuScope("Point Shadow Map");

      // The split the lighting shader mirrors when it samples is exactly this count and the
      // orientations SetPointShadowCamera sets, so the two must not drift apart.
      const bool cube    = UseCubeShadowMap(light);
      const int mapCount = ShadowSlotCount(light, cube);

      for (int i = 0; i < mapCount; i++)
      {
        switchToLayer(light->m_shadowAtlasLayers[i]);

        SetPointShadowCamera(light, i, cube);

        UVec2 coord = light->m_shadowAtlasCoords[i];
        renderer->SetViewportRect(coord.x, coord.y, resolution, resolution);

        RenderShadowCasters(light, light->m_shadowCamera);
      }
      Stats::EndGpuScope();
    }
    else
    {
      assert(light->GetLightType() == Light::LightType::Spot);

      Stats::BeginGpuScope("Spot Shadow Map");
      switchToLayer(light->m_shadowAtlasLayers[0]);

      UVec2 coord = light->m_shadowAtlasCoords[0];

      renderer->SetViewportRect(coord.x, coord.y, resolution, resolution);
      RenderShadowCasters(light, light->m_shadowCamera);
      Stats::EndGpuScope();
    }
  }

  void ShadowPass::PrepareShadowCasterJobs()
  {
    TK_PROFILE_FUNCTION();

    if (m_params.scene == nullptr)
    {
      m_shadowRenderData.jobs.clear();
      m_shadowBatches.clear();
      m_casterRanges.clear();
      m_casterVersion = ~0ull;
      return;
    }

    // Building the casters walks every entity in the scene and was 2.8 ms a frame, while the jobs
    // themselves only depend on the scene and on which lights can cast. They are kept until one of
    // those moves: the scene version covers entities added or removed, the light signature covers a
    // light that appears or disappears, and the render path raises castersDirty on a frame where an
    // entity changed without the version moving (a transform, a visibility change).
    uint64 lightSignature = 1469598103934665603ull;
    for (Light* light : m_params.lights)
    {
      lightSignature = (lightSignature ^ uint64(reinterpret_cast<uintptr_t>(light))) * 1099511628211ull;
    }

    const uint64 version = m_params.scene->GetCacheVersion();
    if (!m_params.castersDirty && m_animatedCasterEntities.empty() && version == m_casterVersion &&
        lightSignature == m_casterLightSignature && !m_shadowBatches.empty())
    {
      return;
    }

    const bool structural =
        version != m_casterVersion || lightSignature != m_casterLightSignature || m_casterRanges.empty();

    // Only the entities whose geometry changed are rebuilt. A scene with a handful of moving objects
    // used to rebuild every caster in it, which put three milliseconds of a frame into a scene where
    // the objects themselves answer for a fraction of that.
    if (!structural)
    {
      m_dirtyCasterEntities.clear();
      for (const auto& [entity, slot] : m_casterRanges)
      {
        if (entity->GetSpatialGeneration() != slot.generation)
        {
          m_dirtyCasterEntities.push_back(const_cast<Entity*>(entity));
        }
        else if (m_animatedCasterEntities.find(entity) != m_animatedCasterEntities.end())
        {
          // Only the pose moved: the jobs keep their meshes and materials, so the fields an
          // animation changes are refreshed in place. Recreating the jobs instead would also undo
          // the merge of skinned parts, which no longer matches the range and rebuilt every caster
          // in the scene on every frame.
          RefreshAnimatedCaster(const_cast<Entity*>(entity), slot);
        }
      }

      bool layoutChanged = m_dirtyCasterEntities.size() * 4 > m_casterRanges.size();
      if (!layoutChanged && !m_dirtyCasterEntities.empty())
      {
        m_dirtyCasterJobs.clear();
        RenderJobProcessor::CreateRenderJobs(m_dirtyCasterJobs, m_dirtyCasterEntities);

        uint job = 0;
        for (Entity* entity : m_dirtyCasterEntities)
        {
          const auto slotItr = m_casterRanges.find(entity);
          if (slotItr == m_casterRanges.end())
          {
            continue;
          }

          CasterSlot& slot    = slotItr->second;
          const uint expected = slot.end - slot.begin;
          uint count          = 0;
          while (job + count < (uint) m_dirtyCasterJobs.size() && m_dirtyCasterJobs[job + count].Entity == entity)
          {
            count++;
          }

          // The submesh count changed, so this range no longer fits where it was.
          if (count != expected || slot.end > (uint) m_shadowRenderData.jobs.size())
          {
            layoutChanged = true;
            break;
          }

          for (uint k = 0; k < count; k++)
          {
            m_shadowRenderData.jobs[slot.begin + k] = m_dirtyCasterJobs[job + k];
          }

          slot.generation  = entity->GetSpatialGeneration();
          job             += count;
        }
      }

      if (!layoutChanged)
      {
        m_casterVersion        = version;
        m_casterLightSignature = lightSignature;
        BuildShadowBatches();
        UpdateCasterRanges();
        return;
      }
    }

    m_casterVersion        = version;
    m_casterLightSignature = lightSignature;

    m_shadowRenderData.jobs.clear();
    m_casterRanges.clear();
    EntityRawPtrArray entities = ToEntityRawPtrArray(m_params.scene->GetEntities());

    // CreateRenderJobs drops everything that is not drawable on its own; the cast shadow
    // flag is the one filter it does not know about.
    erase_if(entities,
             [](Entity* ntt) -> bool
             {
               if (MeshComponent* mc = ntt->GetComponentFast<MeshComponent>())
               {
                 return !mc->GetCastShadowVal();
               }

               return false;
             });

    RenderJobProcessor::CreateRenderJobs(m_shadowRenderData.jobs, entities);
    RenderJobProcessor::SeperateRenderData(m_shadowRenderData, true);
    MergeSkinnedCasters();

    BuildShadowBatches();
    UpdateCasterRanges();
  }

  void ShadowPass::RefreshAnimatedCaster(Entity* entity, const CasterSlot& slot)
  {
    const Mat4 transform        = entity->m_node->GetTransform();
    const BoundingBox box       = entity->GetBoundingBox(true);
    const bool cullFlip         = entity->m_node->RequireCullFlip();

    SkeletonComponent* skeleton = entity->GetComponentFast<SkeletonComponent>();
    for (uint i = slot.begin; i < slot.end && i < (uint) m_shadowRenderData.jobs.size(); i++)
    {
      RenderJob& job      = m_shadowRenderData.jobs[i];
      job.WorldTransform  = transform;
      job.BoundingBox     = box;
      job.requireCullFlip = cullFlip;
      if (skeleton != nullptr)
      {
        job.animData = skeleton->GetAnimData();
      }
    }
  }

  void ShadowPass::MergeSkinnedCasters()
  {
    TK_PROFILE_FUNCTION();

    RenderJobProcessor::MergeSkinnedDepthParts(m_shadowRenderData);
  }

  void ShadowPass::UpdateCasterRanges()
  {
    m_casterRanges.clear();
    m_animatedCasterEntities.clear();

    const RenderJobArray& jobs = m_shadowRenderData.jobs;
    for (uint i = 0; i < (uint) jobs.size();)
    {
      const Entity* owner = jobs[i].Entity;
      uint end            = i + 1;
      while (end < (uint) jobs.size() && jobs[end].Entity == owner)
      {
        end++;
      }

      if (owner != nullptr)
      {
        m_casterRanges[owner] = {owner->GetSpatialGeneration(), i, end};

        // Their geometry moves while the entity stands still, so their ranges are rebuilt on every
        // frame rather than when a counter moves.
        for (uint k = i; k < end; k++)
        {
          if (jobs[k].Mesh->IsSkinned() || jobs[k].animData.currentAnimation != nullptr)
          {
            m_animatedCasterEntities.insert(owner);
            break;
          }
        }
      }

      i = end;
    }
  }

  void ShadowPass::BuildShadowBatches()
  {
    TK_PROFILE_FUNCTION();

    m_shadowBatches.clear();

    RenderJobArray& jobs       = m_shadowRenderData.jobs;
    const int opaqueBegin      = m_shadowRenderData.forwardOpaqueStartIndex;
    const int maskedBegin      = m_shadowRenderData.forwardAlphaMaskedJobsStartIndex;
    const int translucentBegin = m_shadowRenderData.forwardTranslucentStartIndex;

    // Equal casters have to become neighbours for a batch to be a contiguous range. Sorting
    // happens inside each partition so the opaque / masked split SeperateRenderData made is
    // preserved.
    const auto batchLess       = [](const RenderJob& a, const RenderJob& b) -> bool
    {
      if (a.Mesh != b.Mesh)
      {
        return a.Mesh < b.Mesh;
      }
      if (a.Material != b.Material)
      {
        return a.Material < b.Material;
      }
      // A mirrored transform flips the winding, so it needs its own batch.
      if (a.requireCullFlip != b.requireCullFlip)
      {
        return a.requireCullFlip < b.requireCullFlip;
      }
      // The entity ties the rest, so the submeshes of one entity stay adjacent however few distinct
      // meshes and materials the scene has. Without it, a scene of identical objects (the spawned
      // spheres share both) interleaves their submeshes and the per entity caster ranges the
      // incremental rebuild depends on stop lining up.
      return a.Entity < b.Entity;
    };

    std::sort(jobs.begin() + opaqueBegin, jobs.begin() + maskedBegin, batchLess);
    std::sort(jobs.begin() + maskedBegin, jobs.begin() + translucentBegin, batchLess);

    const bool mayBatch   = GetEngineSettings().m_graphics->GetInstancedBatchingVal();

    const auto addBatches = [this, &jobs, mayBatch](int begin, int end, bool masked) -> void
    {
      int i = begin;
      while (i < end)
      {
        ShadowBatch batch;
        batch.mesh     = jobs[i].Mesh;
        batch.material = jobs[i].Material;
        batch.masked   = masked;
        batch.skinned  = jobs[i].Mesh->IsSkinned();
        batch.firstJob = i;
        batch.bbox     = jobs[i].BoundingBox;

        int j          = i + 1;

        // A skinned mesh carries its own skeleton, and an instanced draw applies one bone set to every
        // instance in it. Batching skinned casters therefore drew them with the pose of whichever one
        // came first, or with the bind pose when the bones were not bound at all. The forward and the
        // prepass have always excluded them for the same reason; each skinned caster gets its own
        // batch, which is one instance and reads its own matrix out of the table.
        //
        // The batch groups are built the same way whether or not instanced batching is on, because the
        // group is also the granularity the culling works at: a per caster batch is a per caster box,
        // and a caster that stands behind the shadow camera still casts (the shader pancakes it), so
        // culling it one at a time loses shadows that the coarser box keeps.
        while (!batch.skinned && j < end && jobs[j].Mesh == batch.mesh && jobs[j].Material == batch.material &&
               jobs[j].requireCullFlip == jobs[i].requireCullFlip)
        {
          batch.bbox.min = glm::min(batch.bbox.min, jobs[j].BoundingBox.min);
          batch.bbox.max = glm::max(batch.bbox.max, jobs[j].BoundingBox.max);
          j++;
        }

        batch.jobCount = j - i;
        m_shadowBatches.push_back(batch);
        i = j;
      }
    };

    addBatches(opaqueBegin, maskedBegin, false);
    addBatches(maskedBegin, translucentBegin, true);

    // Instance table: eight texels per job, the model matrix and its inverse transpose, in the
    // layout the shader include declares. The depth shaders only need the model matrix, but the
    // stride is shared with the forward pass so there is one layout to keep right.
    const int jobCount   = (int) jobs.size();
    const int texelCount = jobCount * InstanceTexelsPerItem;
    const int rows       = glm::max(1, (texelCount + InstanceTexWidth - 1) / InstanceTexWidth);

    m_instanceData.assign(size_t(rows) * size_t(InstanceTexWidth) * 4, 0.0f);

    for (int i = 0; i < jobCount; i++)
    {
      const Mat4& m     = jobs[i].WorldTransform;
      const Mat4 normal = glm::transpose(glm::inverse(m));
      float* out        = m_instanceData.data() + size_t(i) * InstanceTexelsPerItem * 4;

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

  void ShadowPass::SetPointShadowCamera(Light* light, int map, bool cube)
  {
    light->m_shadowCamera->m_node->SetTranslation(light->m_node->GetTranslation());

    // Two layouts, same camera, different maps. A paraboloid light renders one map per hemisphere
    // and the camera looks along -Z for the half where a fragment's z is negative and is turned
    // around for the other half. A cube light renders the six face orientations instead, which is
    // the same camera one face at a time.
    if (cube)
    {
      light->m_shadowCamera->m_node->SetOrientation(m_cubeMapRotations[map]);
    }
    else
    {
      light->m_shadowCamera->m_node->SetOrientation(map == 0 ? Quaternion(1.0f, 0.0f, 0.0f, 0.0f)
                                                             : m_paraboloidBackRotation);
    }

    // The camera hands the renderer a cached view matrix and only rebuilds it once something has
    // invalidated the cache, which the node update does - but too late, after SetCamera has already
    // decided there is nothing new to upload. A light that moved, or the second hemisphere of the
    // same light, would then render with the previous view.
    light->m_shadowCamera->InvalidateCacheItem();
  }

  void ShadowPass::CullShadowViews()
  {
    TK_PROFILE_FUNCTION();

    m_shadowViewCount    = 0;
    m_nextShadowView     = 0;
    m_frameInstanceCount = 0;
    m_uploadedSegment    = -1;
    m_keptJobs.clear();
    m_segmentStarts.assign(1, 0);
    m_unseenCasterCount       = 0;

    ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;

    // The depth grid is taken once, by the first directional light that has a map.
    const bool depthKnown     = m_params.visibleDepth.depth != nullptr;
    bool depthTaken           = false;

    // The same lights, maps and order the render loop below walks; RenderShadowCasters takes the
    // views in the order they are recorded here.
    for (int layerIndex = 0; layerIndex < (int) m_atlasLayerSwitchIndices.size(); layerIndex++)
    {
      const int begin = m_atlasLayerSwitchIndices[layerIndex];
      int end         = (int) m_lights.size();
      if (layerIndex + 1 < (int) m_atlasLayerSwitchIndices.size())
      {
        end = m_atlasLayerSwitchIndices[layerIndex + 1];
      }

      for (int i = begin; i < end; i++)
      {
        Light* light = m_lights[i];
        light->UpdateShadowCamera();
        if (!light->HasValidShadowSlot())
        {
          continue;
        }

        if (light->GetLightType() == Light::LightType::Directional)
        {
          DirectionalLight* dLight = static_cast<DirectionalLight*>(light);
          dLight->UpdateShadowFrustum(m_params.viewCamera, m_params.scene);

          if (depthKnown && !depthTaken)
          {
            depthTaken = true;
            m_receiverMask.SetVisibleDepth(m_params.visibleDepth,
                                           m_params.viewCamera->GetViewMatrix(),
                                           m_params.viewCamera->GetProjectionMatrix());
          }

          const int cascadeCount = shadows->GetCascadeCountVal();
          for (int cascade = 0; cascade < cascadeCount; cascade++)
          {
            const CameraPtr& shadowCamera = dLight->m_cascadeShadowCameras[cascade];
            if (depthKnown)
            {
              const Vec2 range = DirectionalLight::GetCascadeViewRange(cascade);
              m_receiverMask.Build(shadowCamera->GetProjectViewMatrix(),
                                   shadowCamera->Direction(),
                                   range.x,
                                   range.y,
                                   ShadowFilterReach() / light->m_shadowResolution);
            }

            CullShadowCasters(light,
                              shadowCamera,
                              dLight->m_cascadeCullCameras[cascade],
                              depthKnown ? &m_receiverMask : nullptr);
          }
        }
        else if (light->GetLightType() == Light::LightType::Point)
        {
          const bool cube    = UseCubeShadowMap(light);
          const int mapCount = ShadowSlotCount(light, cube);
          for (int map = 0; map < mapCount; map++)
          {
            SetPointShadowCamera(light, map, cube);
            CullShadowCasters(light, light->m_shadowCamera, light->m_shadowCamera);
          }
        }
        else
        {
          CullShadowCasters(light, light->m_shadowCamera, light->m_shadowCamera);
        }
      }
    }

    m_segmentStarts.push_back(m_frameInstanceCount);

    Stats::AddStat(FrameStatType::DepthGridCulledShadowCaster, (uint64) m_unseenCasterCount);

    // The first segment goes up before the atlas pass opens, so no draw of this pass waits on it.
    if (GetEngineSettings().m_graphics->GetInstancedBatchingVal())
    {
      UploadShadowSegment(0);
    }
  }

  void ShadowPass::UploadShadowSegment(int segment)
  {
    if (segment == m_uploadedSegment || segment + 1 >= (int) m_segmentStarts.size())
    {
      return;
    }

    m_uploadedSegment     = segment;
    const int first       = m_segmentStarts[segment];
    const int count       = m_segmentStarts[segment + 1] - first;
    const int itemsPerRow = InstanceTexWidth / InstanceTexelsPerItem;
    const size_t itemSize = size_t(InstanceTexelsPerItem) * 4;
    const int rows        = glm::max(1, (count + itemsPerRow - 1) / itemsPerRow);

    // The table only grows, and with some headroom, so a camera that moves does not recreate it
    // every time a few casters more come into view.
    int tableRows         = m_instanceTable != nullptr ? m_instanceTable->m_height : 0;
    if (tableRows < rows)
    {
      tableRows = glm::min(rows + rows / 4 + 8, glm::max(rows, GetRenderer()->GetMaxTextureSize()));
    }

    // The whole table goes up, not only the rows this segment fills. A full upload lets the driver
    // give the texture fresh storage while the previous frame may still read the old one; a partial
    // one into a texture in use became a copy on the GPU, which cost the depth pass 0.1 ms on a
    // Radeon 660M. Init and Map read the whole table, so the source has to reach that far.
    const size_t needed = (size_t(first) + size_t(glm::max(rows, tableRows)) * itemsPerRow) * itemSize;
    if (m_frameInstanceData.size() < needed)
    {
      m_frameInstanceData.resize(needed, 0.0f);
    }

    float* data = m_frameInstanceData.data() + size_t(first) * itemSize;
    if (m_instanceTable == nullptr || m_instanceTable->m_height < rows)
    {
      TextureSettings settings;
      settings.Target         = GraphicTypes::Target2D;
      settings.WarpS          = GraphicTypes::UVClampToEdge;
      settings.WarpT          = GraphicTypes::UVClampToEdge;
      settings.InternalFormat = GraphicTypes::FormatRGBA32F;
      settings.Format         = GraphicTypes::FormatRGBA;
      settings.Type           = GraphicTypes::TypeFloat;

      m_instanceTable         = MakeNewPtr<DataTexture>(InstanceTexWidth, tableRows, settings, "ShadowInstanceTable");
      m_instanceTable->Init(data);
    }
    else
    {
      m_instanceTable->Map(data);
    }
  }

  void ShadowPass::CullShadowCasters(Light* light,
                                     CameraPtr shadowCamera,
                                     CameraPtr cullCamera,
                                     const ShadowReceiverMask* receivers)
  {
    TK_PROFILE_FUNCTION();

    Light::LightType lightType = light->GetLightType();
    if (lightType == Light::LightType::Directional)
    {
      // Here we will try to find a distance that covers all shadow casters.
      // Shadow camera placed at the outer bounds of the scene to find all shadow casters.
      // The frustum is only used to find potential shadow casters.
      // The tight bounds of the shadow camera which is used to create the shadow map is preserved.
      // The casters that will fall behind the camera will still cast shadows, this is why all the fuss for.
      // In the shader, the objects that fall behind the camera is "pancaked" to shadow camera's front plane.
      const BoundingBox& sceneBox = m_params.scene->GetSceneBoundary();
      Vec3 dir                    = cullCamera->Direction();
      Vec3 pos                    = cullCamera->Position(); // Backup pos.
      Vec3 outerPoint             = pos - dir * glm::distance(sceneBox.min, sceneBox.max) * 0.5f;

      cullCamera->m_node->SetTranslation(outerPoint); // Set the camera position.
      cullCamera->SetNearClipVal(0.0f);

      // New far clip is calculated. Its the distance newly calculated outer poi
      cullCamera->SetFarClipVal(glm::distance(outerPoint, pos) + cullCamera->Far());
    }

    // The caster jobs were built once for the whole frame in PrepareShadowCasterJobs; a
    // cascade only decides which of them it keeps. Rebuilding them here cost five full job
    // passes a frame (four directional cascades plus the spot) for data that does not
    // depend on the light.
    Frustum frustum                = ExtractFrustum(cullCamera->GetProjectViewMatrix(), false);

    // A directional light pancakes the casters that stand behind the shadow camera onto its near
    // plane, so they still cast a shadow. Culling them with the near plane throws away exactly those
    // casters, which loses shadows in the far cascades. The plane is pushed out of the way instead;
    // a point is inside a plane when dot(normal, point) + d >= 0, so a huge d admits everything.
    const bool orthogonalShadowMap = lightType == Light::LightType::Directional;
    if (orthogonalShadowMap)
    {
      frustum.planes[4].d = std::numeric_limits<float>::max();
    }

    // A point light does not cover a cone, it covers a sphere, so the light camera's 90 degree frustum
    // dropped the casters standing near the rim of its paraboloid map. The sphere is too generous in the
    // other direction though: each paraboloid map only holds one hemisphere, and a caster behind the light
    // projects into the other map through the stretched rim, where it occludes what the front half should
    // show. So the test is the box around the hemisphere this map covers, which is the sphere cut in half
    // along the axis the camera looks down.
    //
    // A cube light needs none of that: each map is a 90 degree face and the camera frustum is exactly the
    // volume that face covers, so the plain frustum test below is already correct for it.
    const bool cubeShadowMap  = UseCubeShadowMap(light);
    const bool hemisphereCull = lightType == Light::LightType::Point && !cubeShadowMap;
    BoundingBox hemisphereBox;
    if (hemisphereCull)
    {
      const Vec3 pos    = light->m_node->GetTranslation(TransformationSpace::TS_WORLD);
      const float reach = light->AffectDistance();
      const Vec3 fwd    = shadowCamera->Direction();

      hemisphereBox.min = pos - Vec3(reach);
      hemisphereBox.max = pos + Vec3(reach);

      // Cut the box in half along the dominant axis of the view. The equator disk has the full radius,
      // so only the axis component is clipped.
      const Vec3 absFwd = glm::abs(fwd);
      if (absFwd.x >= absFwd.y && absFwd.x >= absFwd.z)
      {
        (fwd.x > 0.0f ? hemisphereBox.min.x : hemisphereBox.max.x) = pos.x;
      }
      else if (absFwd.y >= absFwd.x && absFwd.y >= absFwd.z)
      {
        (fwd.y > 0.0f ? hemisphereBox.min.y : hemisphereBox.max.y) = pos.y;
      }
      else
      {
        (fwd.z > 0.0f ? hemisphereBox.min.z : hemisphereBox.max.z) = pos.z;
      }
    }

    // Inside means the box is entirely within the volume, which lets a batch skip the test of its casters.
    const auto classify = [&](const BoundingBox& box) -> IntersectResult
    {
      if (hemisphereCull)
      {
        return BoxBoxIntersection(hemisphereBox, box);
      }

      return FrustumBoxIntersection(frustum, box);
    };

    // Only the casters of a batch which survive this view are packed into the instance table.
    // Culling on the batch bounding box instead drew whole batches whose union box merely touched
    // the frustum, which was about seven times the geometry the per object path submitted.
    const RenderJobArray& jobs = m_shadowRenderData.jobs;
    const size_t itemFloats    = size_t(InstanceTexelsPerItem) * 4;

    // The batches index into the job array they were built from. A frame where that array shrank
    // (casters removed, the scene emptied) can leave a batch pointing past the end, and indexing
    // with it reads a transform that is not there. The index is checked against the array it
    // addresses, and nothing else.
    const int jobCount         = (int) jobs.size();

    if (m_shadowViewCount == (int) m_shadowViews.size())
    {
      m_shadowViews.emplace_back();
    }

    ShadowView& view = m_shadowViews[m_shadowViewCount++];
    view.opaqueRuns.clear();
    view.opaqueSkinnedRuns.clear();
    view.maskedRuns.clear();
    view.maskedSkinnedRuns.clear();

    // A view keeps at most every caster, so this is the most it can append.
    const int viewStart = m_frameInstanceCount;
    int instance        = viewStart;
    const size_t needed = size_t(viewStart + jobCount) * itemFloats;
    if (m_frameInstanceData.size() < needed)
    {
      m_frameInstanceData.resize(needed + needed / 2, 0.0f);
    }

    const auto cullBatches = [&](bool maskedPass, bool skinnedPass, std::vector<ShadowDrawRun>& runs) -> void
    {
      for (const ShadowBatch& batch : m_shadowBatches)
      {
        if (batch.masked != maskedPass || batch.skinned != skinnedPass)
        {
          continue;
        }

        const IntersectResult batchHit = classify(batch.bbox);
        if (batchHit == IntersectResult::Outside)
        {
          continue;
        }

        const int firstInstance = instance;

        for (int k = 0; k < batch.jobCount; k++)
        {
          const int jobIndex = batch.firstJob + k;
          if (jobIndex < 0 || jobIndex >= jobCount)
          {
            continue;
          }

          // A batch entirely inside the volume needs no per caster test.
          if (batchHit != IntersectResult::Inside && classify(jobs[jobIndex].BoundingBox) == IntersectResult::Outside)
          {
            continue;
          }

          // A skinned caster always stays: its pose moves without the box following it.
          if (receivers != nullptr && !skinnedPass && receivers->IsShadowUnseen(jobs[jobIndex].BoundingBox))
          {
            m_unseenCasterCount++;
            continue;
          }

          const float* src = m_instanceData.data() + size_t(jobIndex) * itemFloats;
          float* dst       = m_frameInstanceData.data() + size_t(instance) * itemFloats;
          std::memcpy(dst, src, itemFloats * sizeof(float));
          m_keptJobs.push_back(jobIndex);
          instance++;
        }

        const int count = instance - firstInstance;
        if (count > 0)
        {
          runs.push_back({batch.firstJob, firstInstance, int(m_keptJobs.size()) - count, count});
        }
      }
    };

    // The lists are filled in the order RenderShadowCasters draws them.
    cullBatches(false, false, view.opaqueRuns);
    cullBatches(false, true, view.opaqueSkinnedRuns);
    cullBatches(true, false, view.maskedRuns);
    cullBatches(true, true, view.maskedSkinnedRuns);
    m_frameInstanceCount  = instance;

    // The views share one table upload. A frame whose views together outgrow the largest texture the
    // device takes is split into segments, each uploaded before its first view draws; the run offsets
    // are kept relative to the segment they are uploaded with.
    const int itemsPerRow = InstanceTexWidth / InstanceTexelsPerItem;
    const int capacity    = GetRenderer()->GetMaxTextureSize() * itemsPerRow;
    int segmentStart      = m_segmentStarts.back();
    if (instance - segmentStart > capacity && viewStart > segmentStart)
    {
      m_segmentStarts.push_back(viewStart);
      segmentStart = viewStart;
    }

    view.segment = (int) m_segmentStarts.size() - 1;
    for (std::vector<ShadowDrawRun>* runs :
         {&view.opaqueRuns, &view.opaqueSkinnedRuns, &view.maskedRuns, &view.maskedSkinnedRuns})
    {
      for (ShadowDrawRun& run : *runs)
      {
        run.firstInstance -= segmentStart;
      }
    }
  }

  void ShadowPass::RenderShadowCasters(Light* light, CameraPtr shadowCamera)
  {
    TK_PROFILE_FUNCTION();

    // The views were culled in CullShadowViews, in the order this pass draws them.
    assert(m_nextShadowView < m_shadowViewCount && "Shadow map drawn that was not culled.");
    if (m_nextShadowView >= m_shadowViewCount)
    {
      return;
    }

    const ShadowView& view = m_shadowViews[m_nextShadowView++];

    Renderer* renderer     = GetRenderer();
    renderer->SetCamera(shadowCamera, false);

    const RenderJobArray& jobs     = m_shadowRenderData.jobs;
    const int jobCount             = (int) jobs.size();
    const bool mayBatch            = GetEngineSettings().m_graphics->GetInstancedBatchingVal();
    Light::LightType lightType     = light->GetLightType();
    const bool orthogonalShadowMap = lightType == Light::LightType::Directional;
    const bool cubeShadowMap       = UseCubeShadowMap(light);

    if (mayBatch)
    {
      UploadShadowSegment(view.segment);
    }

    // Set material and program.
    // A paraboloid point light projects each hemisphere rather than rendering six cube faces, and the
    // projection is not a matrix the camera could supply, so it takes its own vertex shader. A cube
    // point light is a plain perspective camera per face and uses the same material as a spot light.
    MaterialPtr shadowMaterial = m_shadowMatOrtho;
    if (lightType == Light::LightType::Point)
    {
      shadowMaterial = cubeShadowMap ? m_shadowMatPersp : m_shadowMatParaboloid;
    }
    else if (!orthogonalShadowMap)
    {
      shadowMaterial = m_shadowMatPersp;
    }

    ShaderPtr frag                       = shadowMaterial->GetFragmentShaderVal();
    ShaderPtr vert                       = shadowMaterial->GetVertexShaderVal();
    GpuProgramManager* gpuProgramManager = renderer->GetGpuProgramManager();

    // Pancake is set before any program of this view is built: it used to be set after the opaque
    // programs, which then took the value the previous directional view had left on the shader.
    if (orthogonalShadowMap)
    {
      const char* pancake = renderer->IsDepthClampSupported() ? "0" : "1";
      vert->SetDefine("Pancake", pancake);
      frag->SetDefine("Pancake", pancake);
    }

    // Builds and binds the programs of one caster list. Casters are drawn as instanced batches, so the
    // vertex shader takes the model matrix from the instance table instead of the per draw block. The
    // plain variant exists for the frames where the editor has instanced batching switched off: it
    // reads the per draw block again, which is the path the batching replaced.
    const auto bindVariant = [&](bool masked, bool skinned) -> void
    {
      frag->SetDefine("DrawAlphaMasked", masked ? "1" : "0");
      vert->SetDefine("DrawAlphaMasked", masked ? "1" : "0");
      vert->SetDefine("Skinned", skinned ? "1" : "0");

      vert->SetDefine("INSTANCE_TABLE", "1");
      m_program = gpuProgramManager->CreateProgram(vert, frag);
      vert->SetDefine("INSTANCE_TABLE", "0");
      m_plainProgram = gpuProgramManager->CreateProgram(vert, frag);
      vert->SetDefine("INSTANCE_TABLE", "1");

      renderer->BindProgram(m_program);
    };

    // The opaque program is bound even when the view has no opaque casters, as before.
    bindVariant(false, false);

    // Refresh the param-dependent passive field on the pass-owned state before the loop:
    // depth clamp is on only for orthogonal (directional) shadow cameras.
    m_passState.depthClampEnabled = orthogonalShadowMap;
    renderer->SetPassState(m_passState);

    const auto drawRuns = [&](const std::vector<ShadowDrawRun>& runs) -> void
    {
      if (runs.empty())
      {
        return;
      }

      // With instanced batching off the casters go out one draw each, with the plain program, which is
      // the path the batches replaced. The ones that survived the test above are drawn from the list
      // that recorded them: they are not a contiguous range of the job array, so drawing the first N
      // of the batch would submit the wrong casters.
      if (!mayBatch)
      {
        renderer->BindProgram(m_plainProgram);

        for (const ShadowDrawRun& run : runs)
        {
          for (int k = 0; k < run.count; k++)
          {
            const size_t kept = size_t(run.firstKept) + size_t(k);
            if (kept >= m_keptJobs.size())
            {
              continue;
            }

            const int jobIndex = m_keptJobs[kept];
            if (jobIndex < 0 || jobIndex >= jobCount)
            {
              continue;
            }

            renderer->Render(jobs[jobIndex]);
          }
        }

        return;
      }

      renderer->SetInstanceData(m_instanceTable);

      for (const ShadowDrawRun& run : runs)
      {
        if (run.firstJob < 0 || run.firstJob >= jobCount || run.count == 0)
        {
          continue;
        }

        renderer->RenderBatch(jobs[run.firstJob], (uint) run.count, (uint) run.firstInstance);
      }

      renderer->SetInstanceData(nullptr);
    };

    // Opaque first, then alpha masked; each with its skinned casters last.
    drawRuns(view.opaqueRuns);

    if (!view.opaqueSkinnedRuns.empty())
    {
      bindVariant(false, true);
      drawRuns(view.opaqueSkinnedRuns);
    }

    if (!view.maskedRuns.empty())
    {
      bindVariant(true, false);
      drawRuns(view.maskedRuns);
    }

    if (!view.maskedSkinnedRuns.empty())
    {
      bindVariant(true, true);
      drawRuns(view.maskedSkinnedRuns);
    }

    // Translucent shadow is not supported.
  }

  void ShadowPass::BlurShadowAtlas()
  {
    TK_PROFILE_FUNCTION();
    Stats::BeginGpuScope("Shadow Blur");

    Renderer* renderer = GetRenderer();

    // Note: depth-write is disabled per-fullscreen-quad inside DrawFullQuad, so no global
    // toggle is needed here.

    // Create temp RT for blur ping-pong if needed.
    if (m_shadowBlurTempRT == nullptr)
    {
      m_shadowBlurTempRT = MakeNewPtr<RenderTarget>("ShadowBlurTempRT");
    }

    GraphicTypes bufferComponents = GraphicTypes::FormatRG;
    GraphicTypes bufferFormat     = GraphicTypes::FormatRG16F;

    GraphicTypes sampler          = GraphicTypes::SampleLinear;
    if (!renderer->GetBackend()->SupportsFloatTextureLinearFilter())
    {
      sampler = GraphicTypes::SampleNearest;
    }

    const TextureSettings tempSet = {GraphicTypes::Target2D,
                                     GraphicTypes::UVClampToEdge,
                                     GraphicTypes::UVClampToEdge,
                                     GraphicTypes::UVClampToEdge,
                                     sampler,
                                     sampler,
                                     bufferFormat,
                                     bufferComponents,
                                     GraphicTypes::TypeFloat,
                                     MsaaSampleCount::x0,
                                     0,
                                     false};

    ShadowSettingsPtr shadows     = GetEngineSettings().m_graphics->m_shadows;
    const int shadowAtlasSize     = shadows->GetShadowAtlasResolution();

    m_shadowBlurTempRT->ReconstructIfNeeded(shadowAtlasSize, shadowAtlasSize, &tempSet);

    const int kernelSize = shadows->GetVSMBlurKernelSizeVal().GetValue<int>();
    const int tapCount   = shadows->GetVSMBlurTapCountVal().GetValue<int>();

    if (tapCount <= 0)
    {
      Stats::EndGpuScope();
      return;
    }

    // Collect every slot by the layer it sits in, then blur each layer with one horizontal and one
    // vertical draw. A light's slots can scatter over layers, so the slot's own layer decides, not
    // the layer the light was grouped under.
    for (Vec4Array& rects : m_blurSlotRects)
    {
      rects.clear();
    }

    for (Light* light : m_lights)
    {
      // Same slot count the map was rendered with, so a blur never walks past a light's own maps
      // into the next light's. Entries the atlas did not hand out read back as layer -1 and are
      // skipped below.
      int slotCount  = ShadowSlotCount(light, UseCubeShadowMap(light));
      int resolution = (int) light->m_shadowResolution;

      for (int s = 0; s < slotCount; s++)
      {
        int layer = light->m_shadowAtlasLayers[s];
        if (layer < 0 || layer >= ShadowAtlas::LayerCount)
        {
          continue;
        }

        Vec2 coord = light->m_shadowAtlasCoords[s];
        m_blurSlotRects[layer].push_back(Vec4(coord.x, coord.y, (float) resolution, 0.0f));
      }
    }

    for (int layer = 0; layer < ShadowAtlas::LayerCount; layer++)
    {
      renderer->ApplyGaussianBlurToArrayLayerSlots(m_shadowAtlas,
                                                   m_shadowBlurTempRT,
                                                   m_shadowFramebuffer,
                                                   layer,
                                                   kernelSize,
                                                   tapCount,
                                                   m_blurSlotRects[layer]);
    }

    Stats::EndGpuScope();
  }

  void ShadowPass::PlaceShadowMapsToShadowAtlas(const LightRawPtrArray& lights)
  {
    ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;
    const int cascadeCount    = shadows->GetCascadeCountVal();
    const int atlasSize       = shadows->GetShadowAtlasResolution();
    const int slotScale       = shadows->GetShadowAtlasSlotScale();

    // A slot index only means something within the grid it was allocated from, so a density change
    // drops the records instead of letting a light claim someone else's slot.
    if (m_atlasSlotScale != slotScale)
    {
      m_atlasSlotScale = slotScale;
      m_placedLights.clear();
    }

    m_atlas.Reset(slotScale);

    // Invalidate all lights' atlas slots first.
    for (Light* light : lights)
    {
      light->InvalidateShadowAtlasSlot();
    }

    // Step 1: Place directional lights into Layer 0 (Half slots). Always highest priority.
    for (Light* light : lights)
    {
      if (light->GetLightType() != Light::LightType::Directional)
      {
        continue;
      }

      // The cascades are one run of slots, because the shader finds cascade k by stepping the tier
      // grid from cascade 0. Allocated as a whole so a light that cannot fit keeps no slots instead
      // of a partial set that would sample the wrong row.
      ShadowAtlas::SlotInfo slots[RHIConstants::MaxCascadeCount];
      if (!m_atlas.AllocateRowRun(ShadowAtlas::SlotSize::Half, cascadeCount, atlasSize, slots))
      {
        continue;
      }

      for (int ii = 0; ii < cascadeCount; ii++)
      {
        light->m_shadowAtlasCoords[ii] = slots[ii].coordinate;
        light->m_shadowAtlasLayers[ii] = slots[ii].layer;
      }
      light->m_shadowResolution = (float) m_atlas.GetSlotResolution(ShadowAtlas::SlotSize::Half, atlasSize);
    }

    // Step 2: rate the local lights by how much of the picture they contribute, and place the biggest
    // ones first.
    //
    // The order used to be AffectDistance over the distance to the light's centre, which rates a large
    // light whose centre is far below a small one nearby, and says nothing about the area the light
    // covers. The score is now the area the light's volume projects onto the screen times its intensity,
    // quantised into power of two buckets. Quantising is what keeps the order still: a small camera move
    // changes the area by a few percent, the bucket does not move, and a light does not trade slots with
    // its neighbour every frame, which is what made the shadows jump between resolutions.
    const Vec3 camPos             = m_params.viewCamera->Position();
    const float maxShadowDistance = shadows->GetShadowMaxDistance();
    const float tanHalfFov        = glm::tan(glm::max(m_params.viewCamera->Fov() * 0.5f, 0.01f));

    UVec2 viewSize                = GetRenderer()->GetViewportSize();
    if (viewSize.x == 0 || viewSize.y == 0)
    {
      viewSize = UVec2(1280, 720);
    }

    const float screenArea               = float(viewSize.x) * float(viewSize.y);
    constexpr float kQuarterAreaFraction = 0.04f;

    // Closest a light is treated as being, so a camera sitting on a light's centre cannot divide the
    // score by zero.
    constexpr float kScoreMinDistance    = 0.25f;

    struct LocalCandidate
    {
      Light* light               = nullptr;
      int bucket                 = 0;
      int distBucket             = 0;
      ShadowAtlas::SlotSize tier = ShadowAtlas::SlotSize::Eighth;
    };

    std::vector<LocalCandidate> candidates;
    candidates.reserve(lights.size());

    for (Light* light : lights)
    {
      if (light->GetLightType() == Light::LightType::Directional || !light->GetCastShadowVal())
      {
        continue;
      }

      // Distance to the volume, not to the centre: a light whose centre sits behind the camera can still
      // cover the view, and a large radius reaches much closer than its centre suggests.
      const float radius     = light->AffectDistance();
      const Vec3 centre      = light->m_node->GetTranslation(TransformationSpace::TS_WORLD);
      const float centreDist = glm::distance(camPos, centre);
      const float dist       = glm::max(centreDist - radius, 0.01f);
      if (dist > maxShadowDistance)
      {
        continue;
      }

      const float radiusPx   = radius / (dist * tanHalfFov) * (float(viewSize.y) * 0.5f);
      const float rawArea    = glm::pi<float>() * radiusPx * radiusPx;

      // Three quantities that answer different questions.
      // - area: how much of the screen the light covers, capped at the screen because past that it cannot
      //   cover more. This decides the tier.
      // - irradiance: what the light delivers per texel, which falls with the square of the distance from
      //   its centre. Two lights can both cover the whole screen and still not matter equally.
      // - score: the light the picture is actually made of, coverage weighted by irradiance. It is not
      //   capped, and it is not the area alone: capping the area scored every light close to the camera
      //   the same and left the order to the light id.
      const float area       = glm::min(rawArea, screenArea);
      const float irradiance = glm::max(light->GetIntensityVal(), 1.0f) /
                               glm::max(centreDist * centreDist, kScoreMinDistance * kScoreMinDistance);
      const float score = glm::max(area * irradiance, 1.0f);

      LocalCandidate candidate;
      candidate.light      = light;

      // Doubling steps. Finer ones were tried and made the flicker worse, not better: with four steps per
      // doubling two lights sitting a few percent apart swap places every time the camera drifts, and
      // since they compete for the last free slots the shadow moves between them. The coarse bucket
      // keeps a light where it is; the tie it leaves is settled once per placement by distance and id,
      // which does not move.
      candidate.bucket     = int(glm::floor(glm::log2(score)));
      // Ranking inside a bucket needs something that does not saturate. The area does: a light the
      // camera stands inside covers the whole screen, and so do a dozen others around it, which left
      // the order to the light id. Distance to the volume separates them, quantised in powers of two so
      // a camera move does not reshuffle the ties.
      // Quarter steps, not doubling: the lights that cover the whole screen are separated by how close
      // they are, and doubling put three of them seven units out into the same bucket, where the id
      // decided which one got the last free slots.
      candidate.distBucket = int(glm::floor(glm::log(glm::max(dist, 0.05f)) / glm::log(1.25f)));
      candidate.tier =
          area >= screenArea * kQuarterAreaFraction ? ShadowAtlas::SlotSize::Quarter : ShadowAtlas::SlotSize::Eighth;
      candidates.push_back(candidate);
    }

    std::sort(candidates.begin(),
              candidates.end(),
              [](const LocalCandidate& a, const LocalCandidate& b)
              {
                if (a.bucket != b.bucket)
                {
                  return a.bucket > b.bucket;
                }

                if (a.distBucket != b.distBucket)
                {
                  return a.distBucket < b.distBucket; // Nearer to the camera first.
                }

                // Id keeps the order deterministic for equal scores, which the atlas needs.
                return a.light->GetIdVal() < b.light->GetIdVal();
              });

    // Step 3: place them, keeping the slots a light already holds so the layout survives a light
    // entering or leaving the view.
    std::unordered_map<uint64, PlacedLight> previousPlacement;
    previousPlacement.swap(m_placedLights);
    m_placedLights.reserve(candidates.size());

    for (const LocalCandidate& candidate : candidates)
    {
      Light* light     = candidate.light;

      // Six slots for a cube light, two for a paraboloid one. Either way they have to be one run,
      // because the shader finds a face or a hemisphere by stepping the slot grid from the first.
      const int needed = ShadowSlotCount(light, UseCubeShadowMap(light));
      const uint64 id  = light->GetIdVal();

      ShadowAtlas::SlotInfo slots[6];
      ShadowAtlas::SlotSize placedTier = candidate.tier;
      int indices[6]                   = {-1, -1, -1, -1, -1, -1};
      bool placed                      = false;

      const auto previous              = previousPlacement.find(id);
      const auto floorTier             = [](ShadowAtlas::SlotSize tier) -> ShadowAtlas::SlotSize
      { return tier == ShadowAtlas::SlotSize::Quarter ? ShadowAtlas::SlotSize::Eighth : tier; };

      // Same tier as last frame: take the exact slots back when they are still free and, for a light
      // that needs a run of slots, when they are still one run. A record that is not a run can only come
      // from an older build, so it is dropped and the light allocates again below.
      // previous belongs to previousPlacement, so it must be compared with that map's end.
      if (previous != previousPlacement.end() && previous->second.count == needed)
      {
        const PlacedLight& prev = previous->second;
        bool free               = true;
        for (int i = 0; i < needed && free; i++)
        {
          free = m_atlas.IsSlotFree(prev.tier, prev.slotIndices[i]) &&
                 (needed == 1 || prev.slotIndices[i] == prev.slotIndices[0] + i);
        }

        if (free)
        {
          for (int i = 0; i < needed; i++)
          {
            m_atlas.ReserveSlot(prev.tier, prev.slotIndices[i]);
            slots[i]   = m_atlas.GetSlotInfo(prev.tier, prev.slotIndices[i], atlasSize);
            indices[i] = prev.slotIndices[i];
          }
          placedTier = prev.tier;
          placed     = true;
        }
      }

      // A light that grew past the tier it held, or that is new: try the tier its area asks for, then
      // the one below it.
      if (!placed)
      {
        for (ShadowAtlas::SlotSize tier = candidate.tier; !placed; tier = floorTier(tier))
        {
          // Contiguous, because a point light's cube is sampled by walking the faces from face 0's slot.
          if (m_atlas.AllocateContiguous(tier, needed, atlasSize, slots))
          {
            for (int i = 0; i < needed; i++)
            {
              indices[i] = slots[i].slotIndex;
            }
            placedTier = tier;
            placed     = true;
          }

          if (tier == ShadowAtlas::SlotSize::Eighth)
          {
            break; // Nothing smaller to fall back to.
          }
        }
      }

      if (!placed)
      {
        // No room left. The light keeps its place in the table with no slots, so it does not push the
        // others around while it waits for one.
        m_placedLights[id] = PlacedLight();
        continue;
      }

      for (int i = 0; i < needed; i++)
      {
        light->m_shadowAtlasCoords[i] = slots[i].coordinate;
        light->m_shadowAtlasLayers[i] = slots[i].layer;
      }
      light->m_shadowResolution = (float) m_atlas.GetSlotResolution(placedTier, atlasSize);

      PlacedLight record;
      record.tier  = placedTier;
      record.count = needed;
      for (int i = 0; i < needed; i++)
      {
        record.slotIndices[i] = indices[i];
      }
      m_placedLights[id] = record;

      // The point light cube is sampled by deriving the slot of face 0 from its atlas coordinate and
      // stepping through the faces from there (see SampleShadowOmni), so the six slots have to be
      // consecutive. A gap means the shader reads a neighbouring light's map, which looks like a shadow
      // that comes and goes with the placement order. Reported once a second with the metric.
      if (needed > 1 && indices[0] >= 0)
      {
        for (int i = 1; i < needed; i++)
        {
          if (indices[i] != indices[0] + i)
          {
            TK_ERR("Shadow atlas: '%s' got non consecutive slots (%d, %d, %d, %d, %d, %d), its cube "
                   "cannot be sampled correctly.",
                   light->GetNameVal().c_str(),
                   indices[0],
                   indices[1],
                   indices[2],
                   indices[3],
                   indices[4],
                   indices[5]);
            break;
          }
        }
      }
    }

    // Invalidate cache for all lights to ensure GPU gets correct atlas data.
    for (Light* light : lights)
    {
      light->InvalidateCacheItem();
    }
  }

  void ShadowPass::InitShadowAtlas()
  {
    TK_PROFILE_FUNCTION();

    if (m_lights.empty())
    {
      return;
    }

    // Always place shadow maps each frame since light list can change.
    PlaceShadowMapsToShadowAtlas(m_lights);

    // Check if the shadow atlas texture needs to be reconstructed.
    bool needReconstruct      = m_shadowAtlas->m_gpuData == nullptr; // First time.
    ShadowSettingsPtr shadows = GetEngineSettings().m_graphics->m_shadows;
    if (m_activeCascadeCount != shadows->GetCascadeCountVal())
    {
      m_activeCascadeCount = shadows->GetCascadeCountVal();
      needReconstruct      = true;
    }

    if (m_atlasResolution != shadows->GetShadowAtlasResolution())
    {
      m_atlasResolution = shadows->GetShadowAtlasResolution();
      needReconstruct   = true;
    }

    if (needReconstruct)
    {
      // Update shadow clear color to match warped depth space.
      const float vsmExponent   = 5.54f;
      float warpedMax           = std::exp(vsmExponent);
      m_shadowClearColor        = Vec4(warpedMax, warpedMax * warpedMax, 0.0f, 0.0f);

      const TextureSettings set = {GraphicTypes::Target2DArray,
                                   GraphicTypes::UVClampToEdge,
                                   GraphicTypes::UVClampToEdge,
                                   GraphicTypes::UVClampToEdge,
                                   GraphicTypes::SampleLinear,
                                   GraphicTypes::SampleLinear,
                                   GraphicTypes::FormatRG16F,
                                   GraphicTypes::FormatRG,
                                   GraphicTypes::TypeFloat,
                                   MsaaSampleCount::x0,
                                   ShadowAtlas::LayerCount,
                                   false};

      const int shadowAtlasSize = shadows->GetShadowAtlasResolution();

      m_shadowAtlas->ReconstructIfNeeded(shadowAtlasSize, shadowAtlasSize, &set);

      // Scratch FB used only by BlurShadowAtlas - keeps the old "one FB + SetColorAttachment"
      // pattern intact for the blur path (backend FB cache absorbs that churn).
      FramebufferSettings scratchSettings = {shadowAtlasSize, shadowAtlasSize, false, true, MsaaSampleCount::x0};
      m_shadowFramebuffer->ReconstructIfNeeded(scratchSettings);
      m_shadowFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_shadowAtlas, 0, 0);

      // Per-layer FBs for the main render path. Share one depth attachment across all layers -
      // the original design relied on a single shared depth (cleared once per layer group, then
      // partitioned by viewport across cascades). We extract it from m_shadowFramebuffer and
      // attach the same DepthTexturePtr to every per-layer FB.
      DepthTexturePtr sharedDepth          = m_shadowFramebuffer->GetDepthTexture();
      FramebufferSettings perLayerSettings = {shadowAtlasSize, shadowAtlasSize, false, false, MsaaSampleCount::x0};
      for (int layer = 0; layer < ShadowAtlas::LayerCount; ++layer)
      {
        FramebufferPtr& fb = m_shadowFramebuffers[layer];
        if (fb == nullptr)
        {
          fb = MakeNewPtr<Framebuffer>(perLayerSettings, "ShadowFB_L" + std::to_string(layer));
        }
        fb->ReconstructIfNeeded(perLayerSettings);
        fb->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_shadowAtlas, 0, layer);
        if (sharedDepth != nullptr)
        {
          fb->AttachDepthTexture(sharedDepth);
        }
      }
    }
  }

} // namespace ToolKit
