/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Pass.h"

#include "AABBOverrideComponent.h"
#include "Camera.h"
#include "DirectionComponent.h"
#include "GpuProgram.h"
#include "LightmapComponent.h"
#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "MeshComponent.h"
#include "Profiler.h"
#include "Renderer.h"
#include "Scene.h"
#include "Shader.h"
#include "Threads.h"
#include "ToolKit.h"
#include "Viewport.h"

#include <tuple>

#include "DebugNew.h"

namespace ToolKit
{

  Pass::Pass(StringView name) : m_name(name) {}

  Pass::~Pass() {}

  void Pass::PreRender() {}

  void Pass::PostRender() {}

  void Pass::Execute(Renderer* renderer)
  {
    // The pass name is both a gpu debug group and a profiler scope, so a frame can be broken down to its
    // passes on either side: the gpu group carries the pass gpu timing, the profiler scope's inclusive time
    // is what preparing and submitting the pass cost on the cpu, where a stall on a queued gpu buffer shows
    // up first.
    Stats::BeginGpuScope(m_name);
    Profiler::BeginProfileScope(m_name, ProfileScopeKind::Pass);

    SetRenderer(renderer);
    PreRender();
    Render();
    PostRender();

    Profiler::EndProfileScope();
    Stats::EndGpuScope();
  }

  void Pass::RenderSubPass(const PassPtr& pass) { pass->Execute(GetRenderer()); }

  void Pass::GatherRequirements(PassRequirements& reqs)
  {
    // Default: no-op. Subclasses override to populate state specific to their draw.
    (void) reqs;
  }

  void Pass::ApplyRequirements(Renderer* renderer)
  {
    // Step 1: shader defines (before program build, so defines are baked into SPIR-V/GLSL).
    if (m_requirements.fragmentShader && !m_requirements.defines.empty())
    {
      for (const auto& [key, val] : m_requirements.defines)
      {
        m_requirements.fragmentShader->SetDefine(key, val);
      }
    }

    // Step 2: program - use the pre-built one or create from explicit vert+frag in
    // m_requirements. Caller MUST set either program OR (vertexShader + fragmentShader) in
    // m_requirements before calling ApplyRequirements. If neither is set, fail loudly -
    // implicit shader lookups (e.g. "any old m_program lying around") are exactly the bug
    // class we're killing.
    GpuProgramPtr program = m_requirements.program;
    if (program == nullptr)
    {
      ShaderPtr frag = m_requirements.fragmentShader;
      assert(frag != nullptr && "PassRequirements must supply a fragment shader or a program. "
                                "Set m_requirements.fragmentShader (or m_requirements.program) in PreRender().");

      ShaderPtr vert = m_requirements.vertexShader;
      assert(vert != nullptr && "PassRequirements must supply a vertex shader when no program is set. "
                                "Set m_requirements.vertexShader (or m_requirements.program) in PreRender().");

      program = renderer->GetGpuProgramManager()->CreateProgram(vert, frag);
    }
    m_program = program;
    renderer->BindProgram(program);

    // Step 3: framebuffer + clear, and what FinishPass may throw away.
    if (m_requirements.frameBuffer != nullptr)
    {
      renderer->SetFramebuffer(m_requirements.frameBuffer,
                               m_requirements.clearBits,
                               m_requirements.clearColor,
                               m_requirements.discardBits);
    }

    // Step 4: passive pipeline state.
    renderer->SetPassState(m_requirements.passState);

    // Step 5: scissor (optional).
    if (m_requirements.scissorEnabled)
    {
      renderer->SetScissor(m_requirements.scissor.x,
                           m_requirements.scissor.y,
                           m_requirements.scissor.z,
                           m_requirements.scissor.w);
    }

    // Step 6: custom UBOs (pass-specific). Mark m_invalid on backend side, then Map.
    for (auto& [slot, ubo] : m_requirements.customUbos)
    {
      if (ubo != nullptr)
      {
        renderer->BindUniformBuffer(slot, ubo);
      }
    }

    // Step 7a: textures bound by slot number directly.
    for (auto& [slot, tex] : m_requirements.textures)
    {
      if (tex != nullptr)
      {
        renderer->SetTexture((ubyte) slot, tex);
      }
    }

    // Step 7b: textures bound by semantic name. Program is already bound - slot lookup
    // is guaranteed to succeed. This is the path that fixes the SSAO bug: previously
    // SetTexture("s_normalDepth", ...) was called BEFORE the program was bound and
    // silently no-op'd because m_currentProgram was null.
    for (auto& [name, tex] : m_requirements.semanticTextures)
    {
      if (tex != nullptr)
      {
        renderer->SetTexture(name.c_str(), tex);
      }
    }
  }

  Renderer* Pass::GetRenderer() { return m_renderer; }

  void Pass::SetRenderer(Renderer* renderer) { m_renderer = renderer; }

  void RenderJobProcessor::CreateRenderJobs(RenderJobArray& jobArray,
                                            EntityRawPtrArray& entities,
                                            bool ignoreVisibility,
                                            int dirLightEndIndex,
                                            const LightRawPtrArray& lights,
                                            const EnvironmentComponentPtrArray& environments)
  {
    struct EntityRenderCache
    {
      Entity* entity                   = nullptr;
      MeshComponent* meshComp          = nullptr;
      MaterialComponent* matComp       = nullptr;
      SkeletonComponent* skelComp      = nullptr;
      LightmapComponent* lightmap      = nullptr;
      const MeshRawPtrArray* allMeshes = nullptr;
      MaterialPtrArray* materialList   = nullptr;
      Mat4 worldTransform;
      BoundingBox bbox;
      bool cullFlip     = false;
      bool shadowCaster = true;
      bool clipEnabled  = false;
      BoundingBox clipBox;
      bool hasAnimData = false;
      AnimData animData;
    };

    IntArray submeshIndexLookup;
    submeshIndexLookup.reserve(entities.size());

    std::vector<EntityRenderCache> cache;
    cache.reserve(entities.size());

    int size = 0;

    // Single-pass filter + component cache.
    // All component lookups and mesh queries happen here once per entity.
    for (Entity* ntt : entities)
    {
      if (!ntt->IsVisible() && !ignoreVisibility)
        continue;

      MeshComponent* meshComp = ntt->GetComponentFast<MeshComponent>();
      if (meshComp == nullptr)
        continue;

      meshComp->Init(false);

      const MeshPtr& parentMesh = meshComp->GetMeshVal();
      int meshCount             = parentMesh->GetMeshCount();
      if (meshCount == 0)
        continue;

      submeshIndexLookup.push_back(size);
      size += meshCount;

      EntityRenderCache rd;
      rd.entity         = ntt;
      rd.meshComp       = meshComp;
      rd.allMeshes      = &parentMesh->GetAllMeshes();
      rd.worldTransform = ntt->m_node->GetTransform();
      rd.bbox           = ntt->GetBoundingBox(true);
      rd.cullFlip       = ntt->m_node->RequireCullFlip();
      rd.shadowCaster   = meshComp->GetCastShadowVal();
      rd.clipEnabled    = ntt->GetRenderClipBox(rd.clipBox);

      if (MaterialComponent* matComp = ntt->GetComponentFast<MaterialComponent>())
      {
        rd.matComp      = matComp;
        rd.materialList = &matComp->GetMaterialList();
      }

      if (SkeletonComponent* skComp = ntt->GetComponentFast<SkeletonComponent>())
      {
        rd.skelComp    = skComp;
        rd.animData    = skComp->GetAnimData();
        rd.hasAnimData = true;
      }

      // Readied here, on the calling thread, because the first use uploads the atlas and builds the
      // lightmapped meshes; the workers below only read the result.
      if (LightmapComponent* lightmap = ntt->GetComponentFast<LightmapComponent>())
      {
        if (rd.skelComp == nullptr && lightmap->EnsureReady())
        {
          rd.lightmap = lightmap;
        }
      }

      cache.push_back(std::move(rd));
    }

    entities.clear();
    entities.reserve(cache.size());
    for (const EntityRenderCache& rd : cache)
    {
      entities.push_back(rd.entity);
    }

    if (entities.empty())
    {
      jobArray.clear();
      return;
    }

    if (jobArray.size() != size)
    {
      jobArray.clear();
      jobArray.resize(size);
    }
    else
    {
      for (RenderJob& job : jobArray)
      {
        job.lights.clear();
      }
    }

    using poolstl::iota_iter;
    std::for_each(TKExecByConditional(entities.size() > 1000, WorkerManager::FramePool),
                  iota_iter<size_t>(0),
                  iota_iter<size_t>(entities.size()),
                  [&](size_t nttIndex)
                  {
                    const EntityRenderCache& rd = cache[nttIndex];
                    Entity* ntt                 = rd.entity;

                    const int meshCount         = static_cast<int>(rd.allMeshes->size());
                    const int jobBase           = submeshIndexLookup[nttIndex];

                    // Lights and environment are identical for all submeshes of the same entity.
                    // The entity is set before the assignments: the probe volume lookup reads it
                    // to reach the scene's baked volumes, and the job array is reused across
                    // frames, so until this write the entry still holds last frame's entity.
                    RenderJob& firstJob         = jobArray[jobBase];
                    firstJob.Entity             = ntt;
                    firstJob.BoundingBox        = rd.bbox;
                    AssignLight(firstJob, lights, dirLightEndIndex);
                    AssignEnvironment(firstJob, environments);

                    for (int subMeshIndx = 0; subMeshIndx < meshCount; subMeshIndx++)
                    {
                      Mesh* mesh           = (*rd.allMeshes)[subMeshIndx];
                      MaterialPtr material = nullptr;

                      if (rd.materialList != nullptr && subMeshIndx < (int) rd.materialList->size())
                      {
                        material = (*rd.materialList)[subMeshIndx];
                      }

                      if (material == nullptr && mesh->m_material)
                      {
                        material = mesh->m_material;
                      }

                      if (material == nullptr)
                      {
                        material = GetMaterialManager()->GetDefaultMaterial();
                        TK_WRN("Material component for entity: \"%s\" has less material than mesh count. Default "
                               "material used for meshes with missing material.",
                               ntt->GetNameVal().c_str());
                      }

                      // A lightmapped entity draws the copy of the submesh that carries the lightmap uv
                      // set. Same positions, so every other pass (shadows, depth) is unaffected.
                      LightmapComponent* lightmap = nullptr;
                      if (rd.lightmap != nullptr)
                      {
                        if (Mesh* lightmapped = rd.lightmap->GetLightmapMesh((size_t) subMeshIndx))
                        {
                          mesh     = lightmapped;
                          lightmap = rd.lightmap;
                        }
                      }

                      RenderJob& job      = jobArray[jobBase + subMeshIndx];
                      job.Entity          = ntt;
                      job.Mesh            = mesh;
                      job.Lightmap        = lightmap;
                      job.Material        = material.get();
                      job.requireCullFlip = rd.cullFlip;
                      job.ShadowCaster    = rd.shadowCaster;
                      job.WorldTransform  = rd.worldTransform;
                      job.BoundingBox     = rd.bbox;
                      job.clipEnabled     = rd.clipEnabled;
                      job.ClipBox         = rd.clipBox;

                      if (rd.hasAnimData)
                      {
                        job.animData = rd.animData;
                      }

                      if (subMeshIndx > 0)
                      {
                        job.lights                     = firstJob.lights;
                        job.EnvironmentVolume          = firstJob.EnvironmentVolume;
                        job.SecondaryEnvironmentVolume = firstJob.SecondaryEnvironmentVolume;
                        job.ProbeVolume                = firstJob.ProbeVolume;
                      }
                    }
                  });
  }

  void RenderJobProcessor::MergeSkinnedDepthParts(RenderData& renderData)
  {
    TK_PROFILE_FUNCTION();

    RenderJobArray& jobs = renderData.jobs;
    const int begin      = renderData.forwardOpaqueStartIndex;
    const int end        = renderData.forwardAlphaMaskedJobsStartIndex;
    if (begin < 0 || end <= begin || end > (int) jobs.size())
    {
      return;
    }

    // The parts that may share a draw: same entity, same skinned mesh, and the same cull mode and
    // winding, which are the only things a depth draw takes from the material of an opaque part.
    struct Group
    {
      Entity* entity   = nullptr;
      SkinMesh* root   = nullptr;
      CullingType cull = CullingType::Back;
      bool flip        = false;
      IntArray jobIndices;
      MeshRawPtrArray parts;
    };

    std::vector<Group> groups;
    for (int i = begin; i < end; i++)
    {
      const RenderJob& job = jobs[i];
      if (job.Entity == nullptr || job.Mesh == nullptr || job.Material == nullptr || !job.Mesh->IsSkinned())
      {
        continue;
      }

      MeshComponent* meshComp = job.Entity->GetComponentFast<MeshComponent>();
      if (meshComp == nullptr || meshComp->GetMeshVal() == nullptr || !meshComp->GetMeshVal()->IsSkinned())
      {
        continue;
      }

      SkinMesh* root = static_cast<SkinMesh*>(meshComp->GetMeshVal().get());
      Group* group   = nullptr;
      for (Group& candidate : groups)
      {
        if (candidate.entity == job.Entity && candidate.root == root && candidate.cull == job.Material->cullMode &&
            candidate.flip == job.requireCullFlip)
        {
          group = &candidate;
          break;
        }
      }

      if (group == nullptr)
      {
        groups.push_back({job.Entity, root, job.Material->cullMode, job.requireCullFlip, {}, {}});
        group = &groups.back();
      }

      group->jobIndices.push_back(i);
      group->parts.push_back(job.Mesh);
    }

    std::vector<bool> drop(jobs.size(), false);
    RenderJobArray mergedJobs;
    for (Group& group : groups)
    {
      if (group.jobIndices.size() < 2)
      {
        continue;
      }

      SkinMesh* merged = group.root->GetMergedParts(group.parts);
      if (merged == nullptr)
      {
        continue;
      }

      // The first part stands for the group: its material carries the cull mode the group shares,
      // and every part of an entity has the same transform, bounds and animation.
      RenderJob job = jobs[group.jobIndices.front()];
      job.Mesh      = merged;
      mergedJobs.push_back(job);

      for (int index : group.jobIndices)
      {
        drop[index] = true;
      }
    }

    if (mergedJobs.empty())
    {
      return;
    }

    RenderJobArray rebuilt;
    rebuilt.reserve(jobs.size());
    for (int i = 0; i < end; i++)
    {
      if (!drop[i])
      {
        rebuilt.push_back(std::move(jobs[i]));
      }
    }

    for (RenderJob& job : mergedJobs)
    {
      rebuilt.push_back(std::move(job));
    }

    const int newEnd = (int) rebuilt.size();
    for (int i = end; i < (int) jobs.size(); i++)
    {
      rebuilt.push_back(std::move(jobs[i]));
    }

    jobs.swap(rebuilt);

    const int delta                              = newEnd - end;
    renderData.forwardAlphaMaskedJobsStartIndex += delta;
    renderData.forwardTranslucentStartIndex     += delta;
  }

  void RenderJobProcessor::CreateRenderJobs(RenderJobArray& jobArray, EntityPtr entity)
  {
    EntityRawPtrArray singleNtt = {entity.get()};
    CreateRenderJobs(jobArray, singleNtt, true);
  }

  void RenderJobProcessor::SeperateRenderData(RenderData& renderData, bool forwardOnly)
  {
    // Group culled.
    RenderJobItr beginItr   = renderData.jobs.begin();
    RenderJobItr forwardItr = beginItr;
    RenderJobItr translucentItr;
    RenderJobItr deferredAlphaMaskedItr;
    RenderJobItr forwardAlphaMaskedItr;

    if (!forwardOnly)
    {
      // Group opaque deferred - forward.
      forwardItr = std::partition(beginItr,
                                  renderData.jobs.end(),
                                  [](const RenderJob& job)
                                  { return !job.Material->IsShaderMaterial() && !job.Material->IsTranslucent(); });

      deferredAlphaMaskedItr =
          std::partition(beginItr, forwardItr, [](const RenderJob& job) { return !job.Material->IsAlphaMasked(); });
    }

    // Group translucent.
    translucentItr = std::partition(forwardItr,
                                    renderData.jobs.end(),
                                    [](const RenderJob& job) { return !job.Material->IsTranslucent(); });

    forwardAlphaMaskedItr =
        std::partition(forwardItr, translucentItr, [](const RenderJob& job) { return !job.Material->IsAlphaMasked(); });

    if (forwardOnly)
    {
      renderData.deferredJobsStartIndex            = -1;
      renderData.deferredAlphaMaskedJobsStartIndex = -1;
    }
    else
    {
      renderData.deferredJobsStartIndex = (int) std::distance(renderData.jobs.begin(), beginItr);
      renderData.deferredAlphaMaskedJobsStartIndex =
          (int) std::distance(renderData.jobs.begin(), deferredAlphaMaskedItr);
    }

    renderData.forwardOpaqueStartIndex          = (int) std::distance(renderData.jobs.begin(), forwardItr);
    renderData.forwardAlphaMaskedJobsStartIndex = (int) std::distance(renderData.jobs.begin(), forwardAlphaMaskedItr);
    renderData.forwardTranslucentStartIndex     = (int) std::distance(renderData.jobs.begin(), translucentItr);
  }

  void RenderJobProcessor::AssignLight(RenderJob& job, const LightRawPtrArray& lights, int startIndex)
  {
    // Add all directional lights.
    for (int i = 0; i < startIndex; i++)
    {
      job.lights.push_back(lights[i]);
      if (i >= RHIConstants::MaxLightsPerObject)
      {
        break;
      }
    }

    // No more lights to assign.
    if (lights.size() == job.lights.size())
    {
      // Possibly editor lighting. All directional lights assigned to job.
      return;
    }

    for (size_t i = startIndex; i < lights.size(); i++)
    {
      Light* light = lights[i];
      if (job.lights.size() >= RHIConstants::MaxLightsPerObject)
      {
        return;
      }

      if (light->GetLightType() == Light::LightType::Spot)
      {
        SpotLight* spot = static_cast<SpotLight*>(light);
        if (FrustumBoxIntersection(spot->m_frustumCache, job.BoundingBox) != IntersectResult::Outside)
        {
          job.lights.push_back(light);
        }
      }
      else
      {
        // The only light type that remains is point light.
        // lights must be presorted, check it.
        assert(light->IsA<PointLight>());
        PointLight* point = static_cast<PointLight*>(light);
        if (SphereBoxIntersection(point->m_boundingSphereCache, job.BoundingBox))
        {
          job.lights.push_back(light);
        }
      }
    }
  }

  int RenderJobProcessor::PreSortLights(LightRawPtrArray& lights)
  {
    // Stable on purpose. The lights arrive in whatever order the AABB tree query produced, and that
    // query is threaded, so the order is not guaranteed to be the same from frame to frame. The
    // order decides the shadow atlas layout, which makes an unstable sort here show up as shadows,
    // and through them screen space reflections, that flicker.
    auto dirEndItr = std::stable_partition(lights.begin(),
                                           lights.end(),
                                           [](Light* light) -> bool
                                           { return light->GetLightType() == Light::LightType::Directional; });

    return (int) std::distance(lights.begin(), dirEndItr);
  }

  void RenderJobProcessor::SortByDistanceToCamera(RenderJobItr begin, RenderJobItr end, const CameraPtr& cam)
  {
    Vec3 camLoc = cam->m_node->GetTranslation(TransformationSpace::TS_WORLD);

    std::function<bool(const RenderJob&, const RenderJob&)> sortFn = [&camLoc](const RenderJob& j1,
                                                                               const RenderJob& j2) -> bool
    {
      const BoundingBox& bb1 = j1.BoundingBox;
      const BoundingBox& bb2 = j2.BoundingBox;

      float first            = glm::length2(bb1.GetCenter() - camLoc);
      float second           = glm::length2(bb2.GetCenter() - camLoc);

      return second < first;
    };

    if (cam->IsOrtographic())
    {
      sortFn = [cam](const RenderJob& j1, const RenderJob& j2) -> bool
      {
        float first  = glm::column(j1.WorldTransform, 3).z;
        float second = glm::column(j2.WorldTransform, 3).z;
        return first < second;
      };
    }

    std::sort(begin, end, sortFn);
  }

  void RenderJobProcessor::SortByMaterial(RenderData& renderData)
  {
    // Behind the material comes what else keeps two jobs from sharing a draw, so equal jobs become neighbours. The
    // entity settles the rest: the scene query promises no order, and two surfaces at the same depth would swap winners
    // with it.
    const auto jobLess = [](const RenderJob& a, const RenderJob& b) -> bool
    {
      if (a.Material != b.Material)
      {
        return a.Material->GetIdVal() < b.Material->GetIdVal();
      }

      const auto key = [](const RenderJob& job)
      {
        return std::tie(job.Mesh,
                        job.requireCullFlip,
                        job.EnvironmentVolume,
                        job.SecondaryEnvironmentVolume,
                        job.ProbeVolume,
                        job.Entity);
      };
      return key(a) < key(b);
    };

    auto sortRangeFn = [&jobLess](RenderJobItr begin, RenderJobItr end) -> void { std::sort(begin, end, jobLess); };

    RenderJobItr begin, end;

    if (renderData.deferredJobsStartIndex != -1)
    {
      begin = renderData.GetDefferedBegin();
      end   = renderData.GetDeferredAlphaMaskedBegin();
      sortRangeFn(begin, end);

      begin = renderData.GetDeferredAlphaMaskedBegin();
      end   = renderData.GetForwardOpaqueBegin();
      sortRangeFn(begin, end);
    }

    begin = renderData.GetForwardOpaqueBegin();
    end   = renderData.GetForwardAlphaMaskedBegin();
    sortRangeFn(begin, end);

    begin = renderData.GetForwardAlphaMaskedBegin();
    end   = renderData.GetForwardTranslucentBegin();
    sortRangeFn(begin, end);

    begin = renderData.GetForwardTranslucentBegin();
    end   = renderData.jobs.end();
    sortRangeFn(begin, end);
  }

  void RenderJobProcessor::AssignEnvironment(RenderJob& job, const EnvironmentComponentPtrArray& environments)
  {
    BoundingBox bestBox;
    BoundingBox secondBestBox;
    job.EnvironmentVolume          = nullptr;
    job.SecondaryEnvironmentVolume = nullptr;

    // Assign the two smallest local (non-sky) volumes that intersect the object.
    for (const EnvironmentComponentPtr& volume : environments)
    {
      if (!volume->GetIlluminateVal())
      {
        continue;
      }

      // Sky is handled globally as fallback, skip it here.
      const EntityPtr& owner = volume->OwnerEntity();
      if (owner != nullptr && owner->IsA<SkyBase>())
      {
        continue;
      }

      const BoundingBox& vbb = volume->GetBoundingBox();
      if (BoxBoxIntersection(vbb, job.BoundingBox) != IntersectResult::Outside)
      {
        if (job.EnvironmentVolume == nullptr || vbb.Volume() < bestBox.Volume())
        {
          // Current best becomes secondary.
          if (job.EnvironmentVolume != nullptr)
          {
            secondBestBox                  = bestBox;
            job.SecondaryEnvironmentVolume = job.EnvironmentVolume;
          }

          bestBox               = vbb;
          job.EnvironmentVolume = volume.get();
        }
        else if (job.SecondaryEnvironmentVolume == nullptr || vbb.Volume() < secondBestBox.Volume())
        {
          secondBestBox                  = vbb;
          job.SecondaryEnvironmentVolume = volume.get();
        }
      }
    }

    // Probe volume: the smallest baked one that contains the object, the same rule. A scene
    // without any baked volume leaves the job with none and the shader contributes nothing.
    job.ProbeVolume = nullptr;
    if (job.Entity != nullptr)
    {
      if (ScenePtr scene = job.Entity->m_scene.lock())
      {
        float bestVolume = FLT_MAX;
        for (const LightProbeVolumeComponentPtr& probe : scene->GetProbeVolumes())
        {
          if (probe == nullptr || !probe->IsBaked())
          {
            continue;
          }

          // Only a volume whose entity is still in this scene lights it. A volume outliving its
          // entity is a leftover of a reload and holds a bake the scene no longer names.
          EntityPtr owner = probe->OwnerEntity();
          if (owner == nullptr || owner->m_scene.lock() != scene)
          {
            continue;
          }

          const BoundingBox vbb = probe->GetSampledBoundingBox();
          if (BoxBoxIntersection(vbb, job.BoundingBox) == IntersectResult::Outside)
          {
            continue;
          }

          const float volume = vbb.Volume();
          if (job.ProbeVolume == nullptr || volume < bestVolume)
          {
            bestVolume      = volume;
            job.ProbeVolume = probe.get();
          }
        }
      }
    }
  }

  void RenderJobProcessor::AssignProbeZones(RenderJobArray& jobs, Scene& scene)
  {
    const ProbeZoneBoxArray& zones = scene.UpdateProbeZones();
    for (const LightProbeVolumeComponentPtr& volume : scene.GetProbeVolumes())
    {
      if (volume != nullptr)
      {
        volume->SetProbeZones(zones);
      }
    }

    const Entity* lastEntity = nullptr;
    ProbeZoneFilter filter;
    for (RenderJob& job : jobs)
    {
      job.ProbeZones = ProbeZoneFilter();
      if (zones.empty() || job.Entity == nullptr || job.ProbeVolume == nullptr || job.Lightmap != nullptr)
      {
        continue;
      }

      // The submeshes of an entity follow each other and share its zone.
      if (job.Entity != lastEntity)
      {
        lastEntity = job.Entity;
        filter     = scene.GetProbeZoneFilter(job.Entity->GetIdVal(), job.BoundingBox);
      }
      job.ProbeZones = filter;
    }
  }

  void RenderJobProcessor::CalculateStdev(const RenderJobArray& rjVec, float& stdev, Vec3& mean)
  {
    int n = (int) rjVec.size();

    // Calculate mean position
    Vec3 sum(0.0f);
    for (int i = 0; i < n; i++)
    {
      Vec3 pos  = rjVec[i].WorldTransform[3];
      sum      += pos;
    }
    mean      = sum / (float) n;

    // Calculate standard deviation of position
    float ssd = 0.0f;
    for (int i = 0; i < n; i++)
    {
      Vec3 pos   = rjVec[i].WorldTransform[3];
      Vec3 diff  = pos - mean;
      ssd       += glm::dot(diff, diff);
    }
    stdev = std::sqrt(ssd / (float) n);
  }

  bool RenderJobProcessor::IsOutlier(const RenderJob& rj, float sigma, const float stdev, const Vec3& mean)
  {
    Vec3 pos   = rj.WorldTransform[3];
    Vec3 diff  = pos - mean;
    float dist = glm::length(diff) / stdev;

    return (dist > sigma);
  }

} // namespace ToolKit
