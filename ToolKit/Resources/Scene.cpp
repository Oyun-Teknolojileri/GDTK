/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Scene.h"

#include "AABBOverrideComponent.h"
#include "Component.h"
#include "EngineSettings.h"
#include "EnvironmentComponent.h"
#include "FileManager.h"
#include "Logger.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "Prefab.h"
#include "RenderSystem.h"
#include "ToolKit.h"
#include "Util.h"

#include "DebugNew.h"

namespace ToolKit
{
  TKDefineClass(Scene, Resource);

  Scene::Scene()
  {
    m_name     = "NewScene";
    m_isLayer  = false;
    m_isPrefab = false;
  }

  Scene::~Scene() { Destroy(false); }

  void Scene::NativeConstruct()
  {
    Super::NativeConstruct();
    m_postProcessSettings = MakeNewPtr<PostProcessingSettings>();
    m_lightmapSettings    = MakeNewPtr<LightmapSettings>();
  }

  void Scene::NativeConstruct(const String& file)
  {
    NativeConstruct();
    SetFile(file);
  }

  void Scene::Load()
  {
    if (!m_loaded)
    {
      String path = GetFile();
      m_isPrefab  = path.find("Prefabs") != String::npos;
      m_isLayer   = EndsWith(path, LAYER);

      ParseDocument(XmlSceneElement);

      m_loaded = true;
    }
  }

  bool Scene::IsLayerScene() { return m_isLayer; }

  void Scene::Save(bool onlyIfDirty)
  {
    // Get current post processing settings to be saved with scene.
    m_postProcessSettings = GetEngineSettings().m_postProcessing;

    String fullPath       = GetFile();
    if (fullPath.empty())
    {
      fullPath = ScenePath(m_name + SCENE);
    }

    // Create folder paths.
    NormalizePathInplace(fullPath);
    if (fullPath.find(GetPathSeparator()) != String::npos)
    {
      String path;
      DecomposePath(fullPath, &path, nullptr, nullptr);

      std::error_code err;
      std::filesystem::create_directories(path, err);

      if (err)
      {
        TK_ERR("Save scene failed: %s", err.message().c_str());
        return;
      }
    }

    std::ofstream file;
    file.open(fullPath.c_str(), std::ios::out);
    if (file.is_open())
    {
      XmlDocument doc;
      Serialize(&doc, nullptr);

      std::string xml;
      rapidxml::print(std::back_inserter(xml), doc, 0);

      file << xml;
      file.close();
      doc.clear();
    }
    else
    {
      TK_ERR("Save scene failed. File %s can't be opened.", fullPath.c_str());
    }
  }

  void Scene::Init(bool flushClientSideArray)
  {
    if (m_initiated)
    {
      return;
    }

    PrefabRawPtrArray prefabs;
    EnvironmentComponentPtrArray envCompsToInit;
    const EntityPtrArray& ntties = GetEntities();
    for (EntityPtr ntt : ntties)
    {
      if (Prefab* prefab = ntt->As<Prefab>())
      {
        prefab->Init(Self<Scene>());
        prefabs.push_back(prefab);
      }
      else if (ntt->IsDrawable())
      {
        // Mesh component.
        bool containsSkinMesh = false;
        MeshComponentPtrArray meshes;
        if (MeshComponentPtr meshComp = ntt->GetComponent<MeshComponent>())
        {
          meshComp->Init(flushClientSideArray);
          if (meshComp->GetMeshVal()->IsSkinned())
          {
            containsSkinMesh = true;
          }
        }

        if (containsSkinMesh)
        {
          if (ntt->GetComponent<AABBOverrideComponent>() == nullptr)
          {
            // Taken from the mesh: once the override is attached the entity answers with the override's
            // own default box, a unit cube at its feet.
            const BoundingBox meshBox = ntt->GetMeshComponent()->GetBoundingBox();
            if (meshBox.IsValid())
            {
              AABBOverrideComponentPtr aabbOverride = MakeNewPtr<AABBOverrideComponent>();
              ntt->AddComponent(aabbOverride);
              aabbOverride->SetBoundingBox(meshBox);
            }
          }
        }
      }

      if (EnvironmentComponentPtr envCom = ntt->GetComponent<EnvironmentComponent>())
      {
        if (SkyBase* sky = ntt->As<SkyBase>())
        {
          sky->Init();
        }
        else
        {
          envCompsToInit.push_back(envCom);
        }
      }
    }

    // Link all prefabs.
    for (Prefab* prefab : prefabs)
    {
      prefab->Link();
    }

    // Initialize environment components in order (sky first, then the rest)
    for (EnvironmentComponentPtr& envCom : envCompsToInit)
    {
      envCom->Init(true);
    }

    m_initiated = true;
  }

  void Scene::UnInit() { Destroy(false); }

  void Scene::Update(float deltaTime)
  {
    // Environment volume cache is maintained incrementally by UpdateEntityCaches
    // in AddEntity/RemoveEntity. No need to scan all entities every frame.
    for (const EnvironmentComponentPtr& envComp : m_environmentVolumeCache)
    {
      envComp->Init(true);
    }

    // A probe volume loads its bake once and then does nothing; the Init early outs. The Update is
    // where a host that runs work around the volume (the editor's bake) ticks.
    for (const LightProbeVolumeComponentPtr& probeComp : m_probeVolumeCache)
    {
      probeComp->Init(true);
      probeComp->Update();
    }

    for (Light* light : m_lightCache)
    {
      light->UpdateShadowCamera();
    }
  }

  void Scene::Merge(ScenePtr other)
  {
    ObjectRegistry* registry = GetObjectRegistry();
    for (EntityPtr otherNtt : other->GetEntities())
    {
      otherNtt->SetIdVal(registry->GenerateId());
      AddEntity(otherNtt);
    }

    other->RemoveAllEntities();
    GetSceneManager()->Remove(other->GetFile());
  }

  Scene::PickData Scene::PickObject(const Ray& ray,
                                    const IDArray& ignoreList,
                                    const EntityPtrArray& extraList,
                                    bool includeEditorOverlays)
  {
    // A plain scene has no editor overlays; only EditorScene adds them.
    (void) includeEditorOverlays;

    PickData pd;
    pd.pickPos                  = ray.position + ray.direction * 5.0f;

    float closestPickedDistance = TK_FLT_MAX;

    auto pickFn                 = [&](const EntityPtrArray& entities) -> void
    {
      for (EntityPtr ntt : entities)
      {
        if (!ntt->IsDrawable())
        {
          continue;
        }

        if (contains(ignoreList, ntt->GetIdVal()))
        {
          continue;
        }

        float dist = TK_FLT_MAX;
        if (RayEntityIntersection(ray, ntt, dist))
        {
          if (dist < closestPickedDistance && dist > 0.0f)
          {
            pd.entity             = ntt;
            pd.pickPos            = ray.position + ray.direction * dist;
            closestPickedDistance = dist;
          }
        }
      }
    };

    pickFn(extraList);

    float dist          = TK_FLT_MAX;
    EntityPtr pickedNtt = m_aabbTree.RayQuery(ray, true, &dist, ignoreList);

    if (dist < closestPickedDistance)
    {
      pd.entity  = pickedNtt;
      pd.pickPos = PointOnRay(ray, dist);
    }

    return pd;
  }

  void Scene::PickObject(const Frustum& frustum,
                         PickDataArray& pickedObjects,
                         const IDArray& ignoreList,
                         const EntityPtrArray& extraList)
  {
    // Create pick data for the  entities.
    auto pickFn = [&](const EntityPtrArray& entities, bool skipTest) -> void
    {
      for (EntityPtr ntt : entities)
      {
        assert(ntt != nullptr);

        if (!ntt->IsDrawable())
        {
          continue;
        }

        if (contains(ignoreList, ntt->GetIdVal()))
        {
          continue;
        }

        IntersectResult res    = IntersectResult::Inside;
        const BoundingBox& box = ntt->GetBoundingBox(true);

        if (!skipTest)
        {
          // If frustum test is applied via aabb tree this check can be skipped.
          res = FrustumBoxIntersection(frustum, box);
        }

        if (res != IntersectResult::Outside)
        {
          PickData pd;
          pd.pickPos = (box.max + box.min) * 0.5f;
          pd.entity  = ntt;

          pickedObjects.push_back(pd);
        }
      }
    };

    pickFn(extraList, false); // Test extra list with frustum.

    EntityRawPtrArray entitiesInTheFrustum = m_aabbTree.VolumeQuery(frustum);
    pickFn(ToEntityPtrArray(entitiesInTheFrustum), true); // Skip the frustum test.
  }

  EntityPtr Scene::GetEntity(ObjectId id, int* index) const
  {
    auto it = m_entityIdToIndex.find(id);
    if (it != m_entityIdToIndex.end())
    {
      if (index != nullptr)
      {
        *index = it->second;
      }
      return m_entities[it->second];
    }

    if (index != nullptr)
    {
      *index = -1;
    }

    return nullptr;
  }

  void Scene::AddEntity(EntityPtr entity, int index)
  {
    if (entity != nullptr)
    {
      bool isUnique = GetEntity(entity->GetIdVal()) == nullptr;
      assert(isUnique);

      if (isUnique)
      {
        if (m_loaded)
        {
          // Don't link prefabs if the scene is in loading phase.
          // Id conflicts may occur. Linking for prefabs separately handed on load.
          if (Prefab* prefab = entity->As<Prefab>())
          {
            prefab->Link();
          }
        }

        UpdateEntityCaches(entity, true);

        if (index < 0 || index >= (int) m_entities.size())
        {
          int newIndex = (int) m_entities.size();
          m_entities.push_back(entity);
          m_entityIdToIndex[entity->GetIdVal()] = newIndex;
        }
        else
        {
          m_entities.insert(m_entities.begin() + index, entity);
          for (int i = index; i < (int) m_entities.size(); ++i)
          {
            m_entityIdToIndex[m_entities[i]->GetIdVal()] = i;
          }
        }

        entity->m_scene = Self<Scene>();

        if (entity->m_partOfAABBTree)
        {
          m_aabbTree.CreateNode(entity.get(), entity->GetBoundingBox(true));
        }
      }
    }
  }

  void Scene::AddEntity(const EntityPtrArray& entities)
  {
    for (const EntityPtr& ntt : entities)
    {
      AddEntity(ntt);
    }
  }

  void Scene::_RemoveChildren(EntityPtr removed)
  {
    // Copy the child list: RemoveEntity now orphans each removed node, which
    // mutates m_children while we iterate it.
    NodeRawPtrArray children = removed->m_node->m_children;

    for (size_t i = 0; i < children.size(); i++)
    {
      if (EntityPtr childNtt = children[i]->OwnerEntity())
      {
        RemoveEntity(childNtt->GetIdVal());
      }
    }
  }

  EntityPtr Scene::RemoveEntity(ObjectId id, bool deep)
  {
    if (m_entities.empty())
    {
      return nullptr;
    }

    int indx          = -1;
    EntityPtr removed = GetEntity(id, &indx);
    if (removed == nullptr)
    {
      return nullptr;
    }

    if (Prefab* prefab = removed->As<Prefab>())
    {
      prefab->Unlink(); // This operation may alter the removed index.
      indx              = -1;
      EntityPtr removed = GetEntity(id, &indx);
    }

    UpdateEntityCaches(removed, false);
    m_entities.erase(m_entities.begin() + indx);

    m_entityIdToIndex.erase(id);
    for (int i = indx; i < (int) m_entities.size(); ++i)
    {
      m_entityIdToIndex[m_entities[i]->GetIdVal()] = i;
    }

    if (deep)
    {
      _RemoveChildren(removed);
    }
    else
    {
      removed->m_node->OrphanAllChildren(true);
    }

    if (removed->m_aabbTreeNodeProxy != AABBTree::nullNode)
    {
      m_aabbTree.RemoveNode(removed->m_aabbTreeNodeProxy);
      removed->m_scene.reset();
    }

    // Detach the removed entity from its parent so the hierarchy reflects the
    // removal immediately. Previously this relied on the entity being destroyed
    // (Node::~Node orphans), which never happens while another owner holds a
    // strong reference (e.g. the undo stack or a plugin), leaving the removed
    // node lingering under its parent.
    removed->m_node->OrphanSelf();

    return removed;
  }

  EntityPtr Scene::RemoveEntity(EntityPtr entity, bool deep) { return RemoveEntity(entity->GetIdVal(), deep); }

  void Scene::RemoveEntity(const EntityPtrArray& entities, bool deep)
  {
    for (size_t i = 0; i < entities.size(); i++)
    {
      RemoveEntity(entities[i]->GetIdVal(), deep);
    }
  }

  void Scene::RemoveAllEntities()
  {
    m_entities.clear();
    m_entityIdToIndex.clear();
  }

  const EntityPtrArray& Scene::GetEntities() const { return m_entities; }

  const LightRawPtrArray& Scene::GetLights() const { return m_lightCache; }

  const LightRawPtrArray& Scene::GetDirectionalLights() const { return m_directionalLightCache; }

  SkyBasePtr& Scene::GetSky() { return m_skyCache; }

  EnvironmentComponentPtrArray& Scene::GetEnvironmentVolumes() const { return m_environmentVolumeCache; }

  LightProbeVolumeComponentPtrArray& Scene::GetProbeVolumes() const { return m_probeVolumeCache; }

  EntityPtr Scene::GetFirstByName(const String& name)
  {
    for (EntityPtr ntt : m_entities)
    {
      if (ntt->GetNameVal() == name)
      {
        return ntt;
      }
    }
    return nullptr;
  }

  EntityPtrArray Scene::GetByTag(const String& tag)
  {
    EntityPtrArray arrayByTag;
    for (EntityPtr ntt : m_entities)
    {
      StringArray tokens;
      Split(ntt->GetTagVal(), ".", tokens);

      for (const String& token : tokens)
      {
        if (token == tag)
        {
          arrayByTag.push_back(ntt);
        }
      }
    }

    return arrayByTag;
  }

  EntityPtr Scene::GetFirstByTag(const String& tag)
  {
    EntityPtrArray res = GetByTag(tag);
    return res.empty() ? nullptr : res.front();
  }

  EntityPtrArray Scene::Filter(std::function<bool(EntityPtr)> filter)
  {
    EntityPtrArray filtered;
    std::copy_if(m_entities.begin(), m_entities.end(), std::back_inserter(filtered), filter);
    return filtered;
  }

  void Scene::LinkPrefab(const String& fullPath)
  {
    if (fullPath == GetFile())
    {
      TK_ERR("You can't prefab same scene.");
      return;
    }

    String path = GetRelativeResourcePath(fullPath);
    // Check if file is from Prefab folder
    {
      String folder     = fullPath.substr(0, fullPath.length() - path.length());
      String prefabPath = PrefabPath("");
      if (folder != PrefabPath(""))
      {
        TK_ERR("You can't use a prefab outside of Prefab folder.");
        return;
      }
    }

    PrefabPtr prefab = MakeNewPtr<Prefab>();
    prefab->SetPrefabPathVal(path);
    prefab->Load();
    prefab->Init(Self<Scene>());

    AddEntity(prefab);
  }

  void Scene::Destroy(bool removeResources)
  {
    PrefabRawPtrArray prefabs;
    for (EntityPtr ntt : m_entities)
    {
      if (Prefab* prefab = ntt->As<Prefab>())
      {
        prefabs.push_back(prefab);
      }
    }

    for (Prefab* prefab : prefabs)
    {
      prefab->UnInit();
    }

    int maxCnt = (int) m_entities.size() - 1;

    for (int i = maxCnt; i >= 0; i--)
    {
      EntityPtr ntt = m_entities[i];

      if (removeResources)
      {
        ntt->RemoveResources();
      }
    }

    m_aabbTree.Reset();
    m_entities.clear();
    m_entityIdToIndex.clear();

    m_lightCache.clear();
    m_directionalLightCache.clear();
    m_environmentVolumeCache.clear();

    // The probe volumes too. The editor reloads a scene into the same object (Stop after Play, a game
    // plugin reload), and a volume of the old entities left here kept its bake loaded and, listed
    // first, won the job assignment over the reloaded one: a new bake never reached the screen and
    // the old one stayed lit until the scene was reopened.
    m_probeVolumeCache.clear();
    m_probeZoneCache.clear();
    m_probeZoneBoxes.clear();
    m_probeZoneStates.clear();
    m_skyCache  = nullptr;

    m_loaded    = false;
    m_initiated = false;
  }

  void Scene::SavePrefab(EntityPtr entity, String name, String path)
  {
    // Assign a default node.
    Node* prevNode             = entity->m_node;
    entity->m_node             = new Node();
    entity->m_node->m_children = prevNode->m_children;

    // Construct prefab.
    ScenePtr prefab            = MakeNewPtr<Scene>();
    prefab->AddEntity(entity);
    GetChildren(entity, prefab->m_entities);
    String prefabName = name.empty() ? entity->GetNameVal() + SCENE : name + SCENE;
    String prefabPath = path.empty() ? prefabName : ConcatPaths({path, prefabName});
    String fullPath   = PrefabPath(prefabPath);
    prefab->SetFile(fullPath);
    prefab->m_name = name;
    prefab->Save(false);
    prefab->m_entities.clear();
    prefab->m_entityIdToIndex.clear();

    // Restore the old node.
    entity->m_node->m_children.clear();
    SafeDel(entity->m_node);
    entity->m_node = prevNode;
  }

  void Scene::ClearEntities()
  {
    m_aabbTree.Reset();
    m_entities.clear();
    m_entityIdToIndex.clear();
  }

  const BoundingBox& Scene::GetSceneBoundary() { return m_aabbTree.GetRootBoundingBox(); }

  void Scene::CopyTo(Resource* other)
  {
    Super::CopyTo(other);
    Scene* cpy  = static_cast<Scene*>(other);
    cpy->m_name = m_name + "_cpy";

    cpy->m_entities.reserve(m_entities.size());
    EntityPtrArray roots;
    GetRootEntities(m_entities, roots);

    for (EntityPtr ntt : roots)
    {
      DeepCopy(ntt, cpy->m_entities);
    }

    cpy->_RebuildEntityIdMap();
  }

  void Scene::UpdateEntityCaches(const EntityPtr& ntt, bool add)
  {
    // The entity set changed, so anything derived from it has to be rebuilt.
    BumpCacheVersion();

    if (!add)
    {
      m_probeZoneStates.erase(ntt->GetIdVal());
    }

    if (ProbeZone* zone = ntt->As<ProbeZone>())
    {
      if (add)
      {
        m_probeZoneCache.push_back(zone);
      }
      else
      {
        remove(m_probeZoneCache, zone);
      }
    }

    if (SkyBasePtr sky = SafeCast<SkyBase>(ntt))
    {
      if (add)
      {
        m_skyCache = sky;
      }
      else
      {
        m_skyCache = nullptr;
      }
    }
    else if (Light* light = ntt->As<Light>())
    {
      if (add)
      {
        m_lightCache.push_back(light);
        if (light->GetLightType() == Light::LightType::Directional)
        {
          m_directionalLightCache.push_back(light);
        }
      }
      else
      {
        remove(m_lightCache, light);
        if (light->GetLightType() == Light::LightType::Directional)
        {
          remove(m_directionalLightCache, light);
        }
      }
    }

    if (const EnvironmentComponentPtr& envComp = ntt->GetComponent<EnvironmentComponent>())
    {
      if (envComp->GetHdriVal() != nullptr)
      {
        if (add)
        {
          m_environmentVolumeCache.push_back(envComp);
        }
        else
        {
          remove(m_environmentVolumeCache, envComp);
        }
      }
    }

    if (const LightProbeVolumeComponentPtr& probeComp = ntt->GetComponent<LightProbeVolumeComponent>())
    {
      if (add)
      {
        // The component may already have registered itself from Init.
        AddProbeVolume(probeComp);
      }
      else
      {
        remove(m_probeVolumeCache, probeComp);
      }
    }
  }

  void Scene::AddProbeVolume(const LightProbeVolumeComponentPtr& probeComp)
  {
    if (probeComp == nullptr)
    {
      return;
    }

    if (std::find(m_probeVolumeCache.begin(), m_probeVolumeCache.end(), probeComp) == m_probeVolumeCache.end())
    {
      m_probeVolumeCache.push_back(probeComp);
    }
  }

  void Scene::RemoveProbeVolume(LightProbeVolumeComponent* probeComp)
  {
    if (probeComp == nullptr)
    {
      return;
    }

    auto itr = std::find_if(m_probeVolumeCache.begin(),
                            m_probeVolumeCache.end(),
                            [probeComp](const LightProbeVolumeComponentPtr& ptr)
                            { return ptr.get() == probeComp; });

    if (itr != m_probeVolumeCache.end())
    {
      m_probeVolumeCache.erase(itr);
    }
  }

  const ProbeZoneBoxArray& Scene::UpdateProbeZones()
  {
    m_probeZoneBoxes.clear();
    for (const ProbeZone* zone : m_probeZoneCache)
    {
      if (zone->IsVisible() && m_probeZoneBoxes.size() < MaxProbeZones)
      {
        m_probeZoneBoxes.push_back(zone->GetZoneBox());
      }
    }

    if (m_probeZoneBoxes.empty())
    {
      m_probeZoneStates.clear();
    }

    return m_probeZoneBoxes;
  }

  ProbeZoneFilter Scene::GetProbeZoneFilter(ObjectId objectId, const BoundingBox& worldBox)
  {
    // Long enough to hide the step in a doorway, short enough that the light keeps up with a run.
    constexpr float BlendMilliseconds = 300.0f;

    ProbeZoneFilter filter;
    if (m_probeZoneBoxes.empty() || IsTooLargeForProbeZones(m_probeZoneBoxes, worldBox.min, worldBox.max))
    {
      return filter;
    }

    const uint zone       = FindProbeZone(m_probeZoneBoxes, (worldBox.min + worldBox.max) * 0.5f);
    const float now       = Main::GetInstance()->TimeSinceStartup();
    const auto entry      = m_probeZoneStates.try_emplace(objectId);
    ProbeZoneState& state = entry.first->second;

    // An object seen for the first time, or again after a while, has no old light on screen to blend from.
    if (entry.second || now - state.lastSeen > BlendMilliseconds)
    {
      state.from       = zone;
      state.to         = zone;
      state.changeTime = now - BlendMilliseconds;
    }
    state.lastSeen = now;

    float blend    = glm::clamp((now - state.changeTime) / BlendMilliseconds, 0.0f, 1.0f);
    if (zone != state.to)
    {
      if (zone == state.from)
      {
        // Turned back in the doorway: run the same blend the other way from where it stands.
        std::swap(state.from, state.to);
        blend = 1.0f - blend;
      }
      else
      {
        state.from = blend >= 0.5f ? state.to : state.from;
        state.to   = zone;
        blend      = 0.0f;
      }
      state.changeTime = now - blend * BlendMilliseconds;
    }

    // A finished blend is written in one form, so objects of the same zone still share a draw.
    filter.enabled = true;
    filter.from    = blend >= 1.0f ? state.to : state.from;
    filter.to      = state.to;
    filter.blend   = blend;
    return filter;
  }

  void Scene::AddEnvironmentVolume(const EnvironmentComponentPtr& envComp)
  {
    if (envComp == nullptr || envComp->GetHdriVal() == nullptr)
    {
      return;
    }

    if (std::find(m_environmentVolumeCache.begin(), m_environmentVolumeCache.end(), envComp) ==
        m_environmentVolumeCache.end())
    {
      m_environmentVolumeCache.push_back(envComp);
    }
  }

  void Scene::RemoveEnvironmentVolume(EnvironmentComponent* envComp)
  {
    if (envComp == nullptr)
    {
      return;
    }

    auto it = std::find_if(m_environmentVolumeCache.begin(),
                           m_environmentVolumeCache.end(),
                           [envComp](const EnvironmentComponentPtr& ptr) { return ptr.get() == envComp; });

    if (it != m_environmentVolumeCache.end())
    {
      m_environmentVolumeCache.erase(it);
    }
  }

  XmlNode* Scene::SerializeImp(XmlDocument* doc, XmlNode* parent) const
  {
    XmlNode* scene = CreateXmlNode(doc, XmlSceneElement, parent);

    // Match scene name with saved file.
    String name;
    DecomposePath(GetFile(), nullptr, &name, nullptr);
    WriteAttr(scene, doc, "name", name.c_str());
    WriteAttr(scene, doc, XmlVersion, TKVersionStr);

    for (size_t listIndx = 0; listIndx < m_entities.size(); listIndx++)
    {
      EntityPtr ntt = m_entities[listIndx];

      // If entity isn't a prefab type but from a prefab, don't serialize it
      if (!ntt->IsA<Prefab>() && Prefab::GetPrefabRoot(ntt))
      {
        continue;
      }

      ntt->Serialize(doc, scene);
    }

    if (!m_isPrefab)
    {
      XmlNode* postProcessNode = CreateXmlNode(doc, PostProcessingSettings::StaticClass()->Name, scene);
      m_postProcessSettings->Serialize(doc, postProcessNode);

      XmlNode* lightmapNode = CreateXmlNode(doc, LightmapSettings::StaticClass()->Name, scene);
      m_lightmapSettings->Serialize(doc, lightmapNode);
    }

    return scene;
  }

  void Scene::PreDeserializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    Super::PreDeserializeImp(info, parent);

    // Count all Object nodes in the xml document
    int objectCount          = 0;
    const char* objClassName = Object::StaticClass()->Name.c_str();
    for (XmlNode* child = parent->first_node(); child; child = child->next_sibling())
    {
      if (strcmp(child->name(), objClassName) == 0)
      {
        objectCount++;
      }
    }

    m_numberOfThingsToLoad = glm::max(1, objectCount);
  }

  XmlNode* Scene::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    // Match scene name with file name.
    String path = GetSerializeFile();
    m_name      = GetFileName(path);

    TK_SYSLOG("Loading scene %s", GetRelativeResourcePath(path).c_str());

    if (m_version >= TKV045)
    {
      DeSerializeImpV045(info, parent);
      return nullptr;
    }

    // For old type of scenes, load the entities and find the parent-child relations
    const char* xmlRootObject = XmlEntityElement.c_str();
    const char* xmlObjectType = XmlEntityTypeAttr.c_str();

    EntityPtrArray prefabList;
    EntityPtrArray deserializedEntities;

    for (XmlNode* node = parent->first_node(xmlRootObject); node; node = node->next_sibling(xmlRootObject))
    {
      XmlAttribute* typeAttr      = node->first_attribute(xmlObjectType);
      EntityFactory::EntityType t = (EntityFactory::EntityType) std::atoi(typeAttr->value());
      EntityPtr ntt               = EntityFactory::CreateByType(t);
      ntt->m_version              = m_version;

      ntt->DeSerialize(info, node);
      UpdateProgress(1);

      if (ntt->IsA<Prefab>())
      {
        prefabList.push_back(ntt);
      }

      // Old file id trick.
      ObjectId id = 0;
      ReadAttr(node, XmlEntityIdAttr, id);

      // Temporary id. This will be regenerated later. Do not use this id until it is regenerated later.
      ntt->SetIdVal(id);
      deserializedEntities.push_back(ntt);
    }

    // Solve the parent-child relations
    for (EntityPtr ntt : deserializedEntities)
    {
      for (EntityPtr parentCandidate : deserializedEntities)
      {
        if (parentCandidate->GetIdVal() == ntt->_parentId)
        {
          parentCandidate->m_node->AddChild(ntt->m_node);
          break;
        }
      }
    }

    // Old file id trick.
    // Regenerate ids and add to scene
    // Solve the parent-child relations
    for (EntityPtr ntt : deserializedEntities)
    {
      // Generate new id for old version scene entities
      ntt->SetIdVal(GetObjectRegistry()->GenerateId());
      AddEntity(ntt);
    }

    // Do not serialize post processing settings if this is prefab.
    if (!m_isPrefab)
    {
      m_postProcessSettings->DeSerialize(info, parent);
    }

    for (EntityPtr ntt : prefabList)
    {
      Prefab* prefab = static_cast<Prefab*>(ntt.get());
      prefab->Init(Self<Scene>());
      prefab->Link();
    }

    return nullptr;
  }

  void Scene::DeSerializeImpV045(const SerializationFileInfo& info, XmlNode* parent)
  {
    XmlNode* root = nullptr;
    if (parent)
    {
      root = parent;
    }
    else
    {
      root = info.Document->first_node(XmlSceneElement.c_str());
    }

    if (!root)
    {
      TK_ERR("Scene root node not found in XML document.");
      return;
    }

    XmlNode* node = nullptr;

    EntityPtrArray prefabList;
    EntityPtrArray deserializedEntities;

    const char* xmlRootObject = Object::StaticClass()->Name.c_str();
    const char* xmlObjectType = XmlObjectClassAttr.data();

    for (node = root->first_node(xmlRootObject); node; node = node->next_sibling(xmlRootObject))
    {
      XmlAttribute* typeAttr = node->first_attribute(xmlObjectType);
      ObjectPtr obj          = MakeNewPtrCasted<Object>(typeAttr->value());
      if (obj == nullptr)
      {
        TK_ERR("Failed to create entity of class %s", typeAttr->value());
        EntityPtr nullEntity                = MakeNewPtr<Entity>();
        nullEntity->m_creationFailureFlags |= EntityCreateFailure::MissingEntityClass;
        obj                                 = nullEntity;
      }
      obj->m_version = m_version;

      if (EntityPtr ntt = SafeCast<Entity>(obj))
      {
        ntt->DeSerialize(info, node);
        UpdateProgress(1);

        if (Prefab* prefab = ntt->As<Prefab>())
        {
          prefab->Load();
          prefabList.push_back(ntt);
        }

        deserializedEntities.push_back(ntt);
      }
    }

    // Solve the parent-child relations
    m_entities.reserve(deserializedEntities.size());

    // The id every entity had in the file, for the parent lookup below. Searching the list for each child instead took
    // half a minute on a phone for a scene of twenty thousand entities. The first entity with an id keeps it.
    std::unordered_map<ObjectId, Entity*> entityOfFileId;
    entityOfFileId.reserve(deserializedEntities.size());
    for (const EntityPtr& ntt : deserializedEntities)
    {
      const ObjectId id = ntt->_idBeforeCollision != NullHandle ? ntt->_idBeforeCollision : ntt->GetIdVal();
      entityOfFileId.emplace(id, ntt.get());
    }

    for (const EntityPtr& ntt : deserializedEntities)
    {
      if (ntt->_parentId == NullHandle)
      {
        AddEntity(ntt);
        continue;
      }

      const auto parentItr = entityOfFileId.find(ntt->_parentId);
      if (parentItr != entityOfFileId.end())
      {
        parentItr->second->m_node->AddChild(ntt->m_node);
      }

      AddEntity(ntt);
    }

    if (XmlNode* postProcessNode = root->first_node(PostProcessingSettings::StaticClass()->Name.c_str()))
    {
      // Get the object.
      if (postProcessNode = postProcessNode->first_node())
      {
        m_postProcessSettings->DeSerialize(info, postProcessNode);
      }
    }

    if (XmlNode* lightmapNode = root->first_node(LightmapSettings::StaticClass()->Name.c_str()))
    {
      if (XmlNode* objectNode = lightmapNode->first_node())
      {
        m_lightmapSettings->DeSerialize(info, objectNode);
      }
    }
  }

  ObjectId Scene::GetBiggestEntityId()
  {
    ObjectId lastId = 0;
    for (EntityPtr ntt : m_entities)
    {
      lastId = glm::max(lastId, ntt->GetIdVal());
    }

    return lastId;
  }

  void Scene::_RebuildEntityIdMap()
  {
    m_entityIdToIndex.clear();
    m_entityIdToIndex.reserve(m_entities.size());
    for (int i = 0; i < (int) m_entities.size(); ++i)
    {
      m_entityIdToIndex[m_entities[i]->GetIdVal()] = i;
    }
  }

  SceneManager::SceneManager() { m_baseType = Scene::StaticClass(); }

  SceneManager::~SceneManager() {}

  void SceneManager::Init()
  {
    m_currentScene = nullptr;
    ResourceManager::Init();
  }

  void SceneManager::Uninit()
  {
    m_currentScene = nullptr;
    ResourceManager::Uninit();
  }

  bool SceneManager::CanStore(ClassMeta* Class) { return Class->IsSublcassOf(Scene::StaticClass()); }

  String SceneManager::GetDefaultResource(ClassMeta* Class) { return ScenePath("Sample.scene", true); }

  ScenePtr SceneManager::GetCurrentScene() { return m_currentScene; }

  void SceneManager::SetCurrentScene(const ScenePtr& scene)
  {
    // Keep the old scene alive until m_currentScene points to the new one.
    // Otherwise its destructor runs mid-assignment, calls GetCurrentScene()
    // from EditorScene::Destroy(), gets a fresh ref to itself, and re-enters
    // the destructor when that temporary drops -> infinite recursion.
    ScenePtr old   = m_currentScene;
    m_currentScene = scene;
    m_currentScene->Init();

    // Apply scene post processing effects.
    GetEngineSettings().m_postProcessing = m_currentScene->m_postProcessSettings;

    old.reset();
  }

  void SceneManager::Clear() { m_storage.clear(); }

} // namespace ToolKit
