/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightProbeVolumeComponent.h"

#include "Entity.h"
#include "IGraphicsBackend.h"
#include "MathUtil.h"
#include "RenderSystem.h"
#include "Scene.h"
#include "Texture.h"
#include "ToolKit.h"

#include <algorithm>
#include <filesystem>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /**
     * The spacing is kept exactly as typed and the box grows to a whole number of bricks at it, so
     * the probe count follows from the two. MaxBakeProbes (ProbeBrickPool.h) is what keeps a typo
     * from asking for a billion probes: a 5 km box at 5 cm spacing is 8000^3 cells.
     */
    constexpr float DefaultProbeSpacing = 1.0f;
    constexpr float MinProbeSpacing     = 0.05f;
    constexpr float MaxProbeSpacing     = 1000.0f;

    constexpr float DefaultMemoryBudget = 64.0f;
    constexpr float MaxMemoryBudget     = 4096.0f;

    constexpr int DefaultBakeSamples    = 512;
    constexpr int MinBakeSamples        = 1;
    constexpr int MaxBakeSamples        = 16384;
    constexpr int MinBakeBounces        = 1;
    constexpr int MaxBakeBounces        = 16;
    constexpr int DefaultBakeBounces    = 4;
  } // namespace

  TKDefineClass(LightProbeVolumeComponent, Component);

  LightProbeVolumeComponent::LightProbeVolumeComponent() {}

  LightProbeVolumeComponent::~LightProbeVolumeComponent()
  {
    UnInit();

    if (EntityPtr owner = OwnerEntity())
    {
      if (ScenePtr scene = owner->m_scene.lock())
      {
        scene->RemoveProbeVolume(this);
      }
    }
  }

  void LightProbeVolumeComponent::Init(bool flushClientSideArray)
  {
    if (m_initialized)
    {
      return;
    }

    UpdateBoundingBoxCache();
    m_initialized = true;

    if (EntityPtr owner = OwnerEntity())
    {
      if (ScenePtr scene = owner->m_scene.lock())
      {
        scene->AddProbeVolume(Self<LightProbeVolumeComponent>());
      }
    }

    if (IsBaked())
    {
      return;
    }

    // Nothing on disk is not an error: a scene that was never baked simply contributes nothing.
    if (!GetBakeFileVal().empty())
    {
      LoadBake();
    }
  }

  void LightProbeVolumeComponent::Update() {}

  void LightProbeVolumeComponent::UnInit()
  {
    if (m_poolTexture != nullptr)
    {
      m_poolTexture->UnInit();
      m_poolTexture = nullptr;
    }

    if (m_indirectionTexture != nullptr)
    {
      m_indirectionTexture->UnInit();
      m_indirectionTexture = nullptr;
    }

    if (m_l1Texture != nullptr)
    {
      m_l1Texture->UnInit();
      m_l1Texture = nullptr;
    }

    if (m_visibilityTexture != nullptr)
    {
      m_visibilityTexture->UnInit();
      m_visibilityTexture = nullptr;
    }

    m_texturesValid = false;
  }

  ComponentPtr LightProbeVolumeComponent::Copy(EntityPtr ntt)
  {
    LightProbeVolumeComponentPtr copy = MakeNewPtr<LightProbeVolumeComponent>();
    copy->m_localData                 = m_localData;
    copy->m_entity                    = ntt;
    copy->m_bricks                    = m_bricks;
    copy->m_baked                     = m_baked;
    copy->m_spatialCachesInvalidated  = m_spatialCachesInvalidated;

    return copy;
  }

  void DropRetiredProbeVolumeParams(ParameterBlock& block)
  {
    static const StringArray retired = {"BakeVisibility",
                                        "BakeSeed",
                                        "DirectionalStrength",
                                        "ProbeTraceDistance",
                                        "AmbientOcclusionStrength",
                                        "VisualiseProbe",
                                        "VisualiseProbeSize",
                                        "VisualiseProbeStatus",
                                        "VisualiseDensity",
                                        "VisualiseProbeDensity",
                                        "VisualiseVoxels",
                                        "VisualiseVoxelInterior",
                                        "VoxelPlacement"};

    for (int i = (int) block.m_variants.size() - 1; i >= 0; --i)
    {
      const ParameterVariant& var = block.m_variants[i];
      if (var.m_category.Name == CustomDataCategory.Name &&
          std::find(retired.begin(), retired.end(), var.m_name) != retired.end())
      {
        block.Remove(i);
      }
    }
  }

  XmlNode* LightProbeVolumeComponent::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    XmlNode* node = Super::DeSerializeImp(info, parent);
    DropRetiredProbeVolumeParams(m_localData);
    return node;
  }

  void LightProbeVolumeComponent::ParameterConstructor()
  {
    Super::ParameterConstructor();

    Size_Define(Vec3(10.0f),
                LightProbeVolumeCategory.Name,
                LightProbeVolumeCategory.Priority,
                true,
                true,
                {false, true, 0.01f, 100000.0f, 0.5f});

    PositionOffset_Define(Vec3(0.0f),
                          LightProbeVolumeCategory.Name,
                          LightProbeVolumeCategory.Priority,
                          true,
                          true,
                          {false, true, -100000.0f, 100000.0f, 0.1f});

    BakeFile_Define(String(""), LightProbeVolumeCategory.Name, LightProbeVolumeCategory.Priority, true, true);

    ProbeSpacing_Define(DefaultProbeSpacing,
                        LightProbeVolumeCategory.Name,
                        LightProbeVolumeCategory.Priority,
                        true,
                        true,
                        {false, true, MinProbeSpacing, MaxProbeSpacing, 0.5f});

    RefineLevels_Define(0,
                        LightProbeVolumeCategory.Name,
                        LightProbeVolumeCategory.Priority,
                        true,
                        true,
                        {false, true, 0.0f, (float) ProbeBrickPool::MaxLevels, 1.0f});

    MemoryBudget_Define(DefaultMemoryBudget,
                        LightProbeVolumeCategory.Name,
                        LightProbeVolumeCategory.Priority,
                        true,
                        true,
                        {false, true, 1.0f, MaxMemoryBudget, 1.0f});

    BakeSamples_Define(DefaultBakeSamples,
                       LightProbeVolumeCategory.Name,
                       LightProbeVolumeCategory.Priority,
                       true,
                       true,
                       {false, true, (float) MinBakeSamples, (float) MaxBakeSamples, 1.0f});

    BakeBounces_Define(DefaultBakeBounces,
                       LightProbeVolumeCategory.Name,
                       LightProbeVolumeCategory.Priority,
                       true,
                       true,
                       {false, true, (float) MinBakeBounces, (float) MaxBakeBounces, 1.0f});

    BakeDenoise_Define(2,
                       LightProbeVolumeCategory.Name,
                       LightProbeVolumeCategory.Priority,
                       true,
                       true,
                       {false, true, 0.0f, 8.0f, 1.0f});

    LightProbeVolumeComponentWeakPtr weakSelf = Self<LightProbeVolumeComponent>();
    FitToScene_Define(
        [weakSelf]() -> void
        {
          if (LightProbeVolumeComponentPtr self = weakSelf.lock())
          {
            self->FitToScene();
          }
        },
        LightProbeVolumeCategory.Name,
        LightProbeVolumeCategory.Priority,
        true,
        true);

    Intensity_Define(1.0f,
                     LightProbeVolumeCategory.Name,
                     LightProbeVolumeCategory.Priority,
                     true,
                     true,
                     {false, true, 0.0f, 100000.0f, 0.1f});
  }

  void LightProbeVolumeComponent::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    ParamSize().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { InvalidateSpatialCaches(); });

    ParamPositionOffset().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { InvalidateSpatialCaches(); });

    ParamBakeFile().m_onValueChangedFn.push_back(
        [this](Value&, Value&) -> void
        {
          if (m_suppressBakeFileReload)
          {
            return;
          }

          // A setter fires this whether or not the value changed and the entity mirrors every
          // parameter it owns into here on any edit, so without the guard a drag of the intensity
          // re-read the bake once per tick: two and a half million probes, plus the grid walk the
          // load does to put the skipped ones back.
          if (!m_loadedBakeFile.empty() && GetBakeFileVal() == m_loadedBakeFile)
          {
            return;
          }

          UnloadBake();

          // The editor adds a component to an entity that is already in the scene, so nothing
          // re-runs Scene::UpdateEntityCaches for it. Init is what registers the component with
          // the scene cache and loads the bake, so it is run again here.
          m_initialized = false;
          Init(true);
        });
  }

  bool LightProbeVolumeComponent::LoadBake()
  {
    UnloadBake();

    const String file = GetBakeFileVal();
    if (file.empty())
    {
      return false;
    }

    // Relative to the project's Resources folder, which is how the editor names every resource.
    // An absolute path is taken as it is, so a bake outside the project can still be previewed.
    String path = file;
    if (!std::filesystem::path(file).is_absolute())
    {
      path = ConcatPaths({ResourcePath(), file});
    }

    if (!LoadProbeBrickPool(path, m_bricks))
    {
      TK_WRN("Light probe volume '%s' could not load its bake '%s'.", StaticClass()->Name.c_str(), path.c_str());
      m_bricks = ProbeBrickPool {};
      m_baked  = false;
      return false;
    }

    m_texturesValid = false;
    m_baked         = m_bricks.SlottedBrickCount() > 0;

    // The box belongs to the bake: the probes only mean something inside the volume they were
    // traced in. Adopting the file's box removes the chance of an author sizing the box by hand and
    // sampling the grid where it has no data.
    //
    // The file stores the box in world space, the one the tracer covered, while Size and
    // PositionOffset are the node's local space. Writing the world box into them moved the volume
    // by the node's own transform - the box jumps the moment a bake lands and the probes then
    // sample where the geometry is not.
    BoundingBox fileBox;
    fileBox.min = m_bricks.boxMin;
    fileBox.max = m_bricks.boxMax;
    if (glm::all(glm::greaterThan(fileBox.max, fileBox.min)))
    {
      const BoundingBox local = WorldBoxToLocal(fileBox);

      // A box the author already sized wins: a bake is always traced from it, so the two agree,
      // and re-adopting on every load is what made a rotated node grow its box a little per bake
      // (the traced box is axis aligned, its local image is not). The file's box is only taken
      // when there is none yet, which is the "point a fresh volume at an existing bake" case.
      const Vec3 currentSize  = GetSizeVal();
      if (!glm::all(glm::greaterThan(currentSize, Vec3(MinProbeSpacing))))
      {
        SetPositionOffsetVal((local.min + local.max) * 0.5f);
        SetSizeVal(local.max - local.min);
      }
      else
      {
        // The grid covers whole bricks, so a bake spans the box grown to them, not Size itself.
        const Vec3 bakeSize = ComputeBakeSize();
        const Vec3 fileSize = fileBox.max - fileBox.min;
        const Vec3 drift    = glm::abs(fileSize - bakeSize) / glm::max(bakeSize, Vec3(MinProbeSpacing));
        if (glm::any(glm::greaterThan(drift, Vec3(0.05f))))
        {
          TK_WRN("Light probe volume: the bake '%s' was traced for a %.2f x %.2f x %.2f volume but "
                 "this one is %.2f x %.2f x %.2f. The probes stay where they were baked; re-bake "
                 "to cover the new box.",
                 path.c_str(),
                 fileSize.x,
                 fileSize.y,
                 fileSize.z,
                 bakeSize.x,
                 bakeSize.y,
                 bakeSize.z);
        }
      }
    }

    InvalidateSpatialCaches();

    // The render job cache holds the probe volume each job was assigned, so a bake that arrives
    // after the cache was built has to force a rebuild or the volume never reaches the shader.
    if (EntityPtr owner = OwnerEntity())
    {
      if (ScenePtr scene = owner->m_scene.lock())
      {
        scene->BumpCacheVersion();
      }
    }

    m_loadedBakeFile = file;

    TK_LOG("Light probe volume: loaded '%s' (%ux%ux%u probes, %zu of %zu bricks slotted, "
           "%u x %u x %u pool).",
           path.c_str(),
           m_bricks.probeGrid.x,
           m_bricks.probeGrid.y,
           m_bricks.probeGrid.z,
           m_bricks.SlottedBrickCount(),
           m_bricks.BrickCount(),
           m_bricks.PoolTextureSize().x,
           m_bricks.PoolTextureSize().y,
           m_bricks.PoolTextureSize().z);

    return true;
  }

  bool LightProbeVolumeComponent::GetBakedBox(Vec3& boxMin, Vec3& boxMax, Mat4& transform) const
  {
    if (!m_baked || !glm::all(glm::greaterThan(m_bricks.boxMax, m_bricks.boxMin)))
    {
      return false;
    }

    boxMin    = m_bricks.boxMin;
    boxMax    = m_bricks.boxMax;
    transform = m_bricks.transform;
    return true;
  }

  BoundingBox LightProbeVolumeComponent::GetSampledBoundingBox()
  {
    Vec3 bakedMin, bakedMax;
    Mat4 bakedTransform;
    if (!GetBakedBox(bakedMin, bakedMax, bakedTransform))
    {
      return GetBoundingBox();
    }

    BoundingBox local;
    local.min = bakedMin;
    local.max = bakedMax;

    Vec3Array corners;
    GetCorners(local, corners);

    BoundingBox world;
    world.min = Vec3(FLT_MAX);
    world.max = Vec3(-FLT_MAX);
    for (const Vec3& corner : corners)
    {
      const Vec3 worldCorner = Vec3(bakedTransform * Vec4(corner, 1.0f));
      world.min              = glm::min(world.min, worldCorner);
      world.max              = glm::max(world.max, worldCorner);
    }

    return world;
  }

  void LightProbeVolumeComponent::UnloadBake()
  {
    UnInit();
    m_bricks = ProbeBrickPool {};
    m_baked  = false;
    m_loadedBakeFile.clear();
  }

  void LightProbeVolumeComponent::ApplyBakeFile(const String& file)
  {
    m_suppressBakeFileReload = true;
    SetBakeFileVal(file);
    m_suppressBakeFileReload = false;
    LoadBake();

    // Upload at bake time rather than waiting for the next draw. The renderer would do it anyway,
    // but doing it here means a finished bake is on the GPU before the next frame and the editor
    // cannot show the previous pool for a frame because a lazy bind took the early out.
    EnsureShaderTextures();
  }

  void LightProbeVolumeComponent::SetProbeZones(const ProbeZoneBoxArray& zones)
  {
    if (m_probeZones != zones)
    {
      m_probeZones      = zones;
      m_probeZonesDirty = true;
    }
  }

  bool LightProbeVolumeComponent::EnsureShaderTextures()
  {
    if (m_texturesValid && m_poolTexture != nullptr && m_indirectionTexture != nullptr && m_l1Texture != nullptr &&
        m_visibilityTexture != nullptr)
    {
      if (m_probeZonesDirty)
      {
        std::vector<uint16> stamped;
        StampProbeZones(m_bricks, m_probeZones, stamped);
        m_poolTexture->Map(stamped.data());
        m_probeZonesDirty = false;
      }

      return true;
    }

    if (!IsBaked())
    {
      return false;
    }

    const ProbeBrickPool& bricks = m_bricks;
    const UVec3 poolSize         = bricks.PoolTextureSize();
    const UVec3 l1Size           = bricks.L1TextureSize();

    // The indirection is a linear table (base entries, then the levels' sub tables) laid into a
    // cube rounded 3D texture; see PackProbeIndirection.
    std::vector<float> slots;
    UVec3 brickGrid(0);
    if (!PackProbeIndirection(bricks, slots, brickGrid))
    {
      GetLogger()->Log(LogType::Error,
                       "Light probe volume: the indirection of %zu bricks and %zu level entries does not fit "
                       "exact floats.",
                       bricks.BrickCount(),
                       bricks.refinedTable.size());
      return false;
    }

    // The pool and the indirection are 3D textures now, so their sides are what has to fit. A pair
    // the device cannot hold would come back incomplete and sample black, so name the limit and
    // refuse instead of uploading it.
    int maxTextureSize = 0;
    if (RenderSystem* renderSystem = GetRenderSystem())
    {
      if (IGraphicsBackend* backend = renderSystem->GetBackend())
      {
        maxTextureSize = backend->GetMaxTextureSize();
      }
    }

    const uint neededSide =
        glm::max(glm::max(glm::max(poolSize.x, poolSize.y), glm::max(l1Size.x, l1Size.y)),
                 glm::max(glm::max(poolSize.z, l1Size.z), glm::max(brickGrid.x, glm::max(brickGrid.y, brickGrid.z))));

    if (maxTextureSize > 0 && neededSide > (uint) maxTextureSize)
    {
      GetLogger()->Log(LogType::Error,
                       "Light probe volume: the %ux%ux%u probe grid needs a %u texel 3D texture "
                       "side for its %ux%ux%u pool, over this device's limit of %d. That is %zu of "
                       "%zu bricks, up to %.1f MB of pool. Rebake it with a larger ProbeSpacing or a "
                       "smaller box, so fewer bricks are kept.",
                       bricks.probeGrid.x,
                       bricks.probeGrid.y,
                       bricks.probeGrid.z,
                       neededSide,
                       poolSize.x,
                       poolSize.y,
                       poolSize.z,
                       maxTextureSize,
                       bricks.SlottedBrickCount(),
                       bricks.BrickCount(),
                       (double) bricks.PoolBytes() / (1024.0 * 1024.0));
      return false;
    }

    // Pool first: a frame that reads the indirection must already see the bricks it names. The
    // alpha channel carries the coverage and the visibility mask, so the sampler is nearest.
    TextureSettings poolSettings;
    poolSettings.Target         = GraphicTypes::Target3D;
    poolSettings.Depth          = (int) poolSize.z;
    poolSettings.WarpS          = GraphicTypes::UVClampToEdge;
    poolSettings.WarpT          = GraphicTypes::UVClampToEdge;
    poolSettings.WarpR          = GraphicTypes::UVClampToEdge;
    poolSettings.MinFilter      = GraphicTypes::SampleNearest;
    poolSettings.MagFilter      = GraphicTypes::SampleNearest;
    poolSettings.InternalFormat = GraphicTypes::FormatRGBA16F;
    poolSettings.Format         = GraphicTypes::FormatRGBA;
    poolSettings.Type           = GraphicTypes::TypeHalfFloat;

    DataTexturePtr poolTexture = MakeNewPtr<DataTexture>((int) poolSize.x, (int) poolSize.y, poolSettings, "ProbePool");
    if (poolTexture == nullptr)
    {
      return false;
    }

    // Init takes a mutable pointer because it stages the upload through m_image; it copies the
    // bytes into the GPU resource and never writes through it.
    std::vector<uint16> stamped;
    StampProbeZones(bricks, m_probeZones, stamped);
    poolTexture->Init((void*) stamped.data());
    m_probeZonesDirty = false;

    // The indirection is R32F on purpose. A slot above 2048 does not survive a half float - it
    // rounds to the nearest even integer and the shader reads the neighbouring brick, which shows
    // up as a checkerboard exactly one brick wide.
    TextureSettings slotSettings;
    slotSettings.Target         = GraphicTypes::Target3D;
    slotSettings.Depth          = (int) brickGrid.z;
    slotSettings.WarpS          = GraphicTypes::UVClampToEdge;
    slotSettings.WarpT          = GraphicTypes::UVClampToEdge;
    slotSettings.WarpR          = GraphicTypes::UVClampToEdge;
    slotSettings.MinFilter      = GraphicTypes::SampleNearest;
    slotSettings.MagFilter      = GraphicTypes::SampleNearest;
    slotSettings.InternalFormat = GraphicTypes::FormatR32F;
    slotSettings.Format         = GraphicTypes::FormatRed;
    slotSettings.Type           = GraphicTypes::TypeFloat;

    DataTexturePtr slotTexture =
        MakeNewPtr<DataTexture>((int) brickGrid.x, (int) brickGrid.y, slotSettings, "ProbeIndirection");
    if (slotTexture == nullptr)
    {
      poolTexture->UnInit();
      return false;
    }

    slotTexture->Init(slots.data());

    // The directional term: RGBA8, three slabs per slot, read with texelFetch like the pool.
    TextureSettings l1Settings = poolSettings;
    l1Settings.Depth           = (int) l1Size.z;
    l1Settings.InternalFormat  = GraphicTypes::FormatRGBA8;
    l1Settings.Format          = GraphicTypes::FormatRGBA;
    l1Settings.Type            = GraphicTypes::TypeUnsignedByte;

    DataTexturePtr l1Texture   = MakeNewPtr<DataTexture>((int) l1Size.x, (int) l1Size.y, l1Settings, "ProbeL1");
    if (l1Texture == nullptr)
    {
      poolTexture->UnInit();
      slotTexture->UnInit();
      return false;
    }

    l1Texture->Init((void*) bricks.l1.data());

    // The neighbour visibility: RGBA32UI laid out like the pool, read with texelFetch through a
    // usampler3D. A pool that carries none (built in memory without it) uploads every direction open,
    // which reads as the plain trilinear lookup.
    TextureSettings visibilitySettings = poolSettings;
    visibilitySettings.InternalFormat  = GraphicTypes::FormatRGBA32UI;
    visibilitySettings.Format          = GraphicTypes::FormatRGBAInteger;
    visibilitySettings.Type            = GraphicTypes::TypeUnsignedInt;

    std::vector<uint> openVisibility;
    const uint* visibilityData = bricks.visibility.data();
    if (bricks.visibility.size() != bricks.PoolTexels() * ProbeBrickPool::VisibilityWords)
    {
      openVisibility.assign(bricks.PoolTexels() * ProbeBrickPool::VisibilityWords, ProbeVisibilityOpenWord);
      visibilityData = openVisibility.data();
    }

    DataTexturePtr visibilityTexture =
        MakeNewPtr<DataTexture>((int) poolSize.x, (int) poolSize.y, visibilitySettings, "ProbeVisibility");
    if (visibilityTexture == nullptr)
    {
      poolTexture->UnInit();
      slotTexture->UnInit();
      l1Texture->UnInit();
      return false;
    }

    visibilityTexture->Init((void*) visibilityData);

    m_poolTexture        = poolTexture;
    m_indirectionTexture = slotTexture;
    m_l1Texture          = l1Texture;
    m_visibilityTexture  = visibilityTexture;
    m_texturesValid      = true;

    // Log() rather than TK_LOG: this line is how a device build proves the 3D upload happened, so
    // it has to reach Log.txt and not only the editor console.
    GetLogger()->Log(
        LogType::Memo,
        "Light probe volume: uploaded %zu of %zu bricks and %zu level bricks as a %ux%ux%u RGBA16F pool with an "
        "RGBA32UI visibility texture of the same size, a %ux%ux%u RGBA8 L1 texture and a %ux%ux%u R32F "
        "indirection (%.1f MB).",
        bricks.SlottedBrickCount(),
        bricks.BrickCount(),
        bricks.UsedSlotCount() - bricks.SlottedBrickCount(),
        poolSize.x,
        poolSize.y,
        poolSize.z,
        l1Size.x,
        l1Size.y,
        l1Size.z,
        brickGrid.x,
        brickGrid.y,
        brickGrid.z,
        (double) (bricks.PoolBytes() + slots.size() * sizeof(float)) / (1024.0 * 1024.0));

    return true;
  }

  const BoundingBox& LightProbeVolumeComponent::GetBoundingBox()
  {
    if (m_spatialCachesInvalidated)
    {
      UpdateBoundingBoxCache();
    }

    return m_boundingBoxCache;
  }

  void LightProbeVolumeComponent::InvalidateSpatialCaches() { m_spatialCachesInvalidated = true; }

  BoundingBox LightProbeVolumeComponent::WorldBoxToLocal(const BoundingBox& worldBox)
  {
    BoundingBox local = worldBox;

    EntityPtr owner   = OwnerEntity();
    if (owner == nullptr)
    {
      return local;
    }

    const Mat4 toLocal = glm::inverse(owner->m_node->GetTransform(TransformationSpace::TS_WORLD));

    Vec3Array corners;
    GetCorners(worldBox, corners);

    local.min = Vec3(FLT_MAX);
    local.max = Vec3(-FLT_MAX);
    for (const Vec3& corner : corners)
    {
      const Vec3 localCorner = Vec3(toLocal * Vec4(corner, 1.0f));
      local.min              = glm::min(local.min, localCorner);
      local.max              = glm::max(local.max, localCorner);
    }

    return local;
  }

  void LightProbeVolumeComponent::FitToScene()
  {
    EntityPtr owner = OwnerEntity();
    if (owner == nullptr)
    {
      return;
    }

    ScenePtr scene = owner->m_scene.lock();
    if (scene == nullptr)
    {
      return;
    }

    BoundingBox bounds = scene->GetSceneBoundary();
    const Vec3 extent  = bounds.max - bounds.min;
    if (glm::any(glm::lessThanEqual(extent, Vec3(0.0f))))
    {
      return;
    }

    // Same padding the ProbeBake tool fits when it is given no box.
    const float padding      = glm::max(glm::max(extent.x, glm::max(extent.y, extent.z)) * 0.02f, 0.1f);
    bounds.min              -= Vec3(padding);
    bounds.max              += Vec3(padding);

    // The scene bound is world space; Size and PositionOffset are the node's local space.
    const BoundingBox local  = WorldBoxToLocal(bounds);
    SetSizeVal(local.max - local.min);
    SetPositionOffsetVal((local.min + local.max) * 0.5f);
  }

  UVec3 LightProbeVolumeComponent::GridForSpacing(float spacing) const
  {
    spacing = glm::clamp(spacing, MinProbeSpacing, MaxProbeSpacing);
    return ProbeLatticeFor(glm::max(ComputeWorldSize(), Vec3(MinProbeSpacing)), spacing);
  }

  Vec3 LightProbeVolumeComponent::ComputeWorldSize() const
  {
    const Vec3 size = GetSizeVal();
    EntityPtr owner = OwnerEntity();
    if (owner == nullptr)
    {
      return size;
    }

    const Mat3 world = Mat3(owner->m_node->GetTransform(TransformationSpace::TS_WORLD));
    return glm::abs(world[0]) * size.x + glm::abs(world[1]) * size.y + glm::abs(world[2]) * size.z;
  }

  UVec3 LightProbeVolumeComponent::ComputeBakeResolution() const { return GridForSpacing(GetProbeSpacingVal()); }

  Vec3 LightProbeVolumeComponent::ComputeBakeSize() const
  {
    const float spacing = glm::clamp(GetProbeSpacingVal(), MinProbeSpacing, MaxProbeSpacing);
    return Vec3(ComputeBakeResolution()) * spacing;
  }

  float LightProbeVolumeComponent::SmallestFittingSpacing() const
  {
    const float current = glm::clamp(GetProbeSpacingVal(), MinProbeSpacing, MaxProbeSpacing);
    if (ProbeGridFits(GridForSpacing(current)))
    {
      return current;
    }

    // The grid is a step function of the spacing - a ceiling and a round up to whole bricks - so
    // the fitting spacing is bisected over that same function. An estimate that ignores the steps
    // recommends a spacing that still does not fit, and the author ends up bisecting it by hand.
    if (!ProbeGridFits(GridForSpacing(MaxProbeSpacing)))
    {
      return -1.0f;
    }

    float low  = current;
    float high = MaxProbeSpacing;
    for (int iteration = 0; iteration < 48; ++iteration)
    {
      const float middle = (low + high) * 0.5f;
      if (ProbeGridFits(GridForSpacing(middle)))
      {
        high = middle;
      }
      else
      {
        low = middle;
      }
    }

    // Rounded up to the two decimals the inspector shows, so the number printed is the number that
    // works once it is typed in.
    return glm::min(std::ceil(high * 100.0f) / 100.0f, MaxProbeSpacing);
  }

  size_t LightProbeVolumeComponent::MemoryBudgetBytes() const
  {
    const float megabytes = glm::clamp(GetMemoryBudgetVal(), 1.0f, MaxMemoryBudget);
    return (size_t) ((double) megabytes * 1024.0 * 1024.0);
  }

  bool LightProbeVolumeComponent::ProbeGridFits(const UVec3& resolution) const
  {
    return (size_t) resolution.x * resolution.y * resolution.z <= MaxBakeProbes;
  }

  String LightProbeVolumeComponent::ProbeGridAdvice(const UVec3& resolution) const
  {
    const size_t probes = (size_t) resolution.x * resolution.y * resolution.z;
    const float current = glm::clamp(GetProbeSpacingVal(), MinProbeSpacing, MaxProbeSpacing);
    const float spacing = SmallestFittingSpacing();

    if (spacing > 0.0f)
    {
      // ProbeSpacing is the base level's spacing, and the base grid is the one the bake holds
      // densely. A spacing this fine usually means the author wants that detail near surfaces,
      // which is what the refinement levels give without holding it over the whole box: each
      // level divides the spacing by LevelSplit. So the advice first offers to keep the asked
      // spacing as the finest level, with the fewest levels whose base grid fits.
      float base = current;
      for (int levels = 1; levels <= (int) ProbeBrickPool::MaxLevels; ++levels)
      {
        base *= (float) ProbeBrickPool::LevelSplit;
        if (base >= spacing && base <= MaxProbeSpacing)
        {
          return Format("%ux%ux%u is %zu probes, over the %zu a bake can hold. ProbeSpacing is the base "
                        "level's spacing; to get %.2f near surfaces set ProbeSpacing to %.2f and "
                        "RefineLevels to %d, or raise ProbeSpacing to %.2f, or shrink Size.",
                        resolution.x,
                        resolution.y,
                        resolution.z,
                        probes,
                        MaxBakeProbes,
                        current,
                        base,
                        levels,
                        spacing);
        }
      }

      return Format("%ux%ux%u is %zu probes, over the %zu a bake can hold. ProbeSpacing is the base level's "
                    "spacing; raise it from %.2f to %.2f (RefineLevels refines it near surfaces), or shrink "
                    "Size.",
                    resolution.x,
                    resolution.y,
                    resolution.z,
                    probes,
                    MaxBakeProbes,
                    current,
                    spacing);
    }

    return Format("%ux%ux%u is %zu probes, over the %zu a bake can hold even at the coarsest ProbeSpacing "
                  "(%.2f). Shrink Size.",
                  resolution.x,
                  resolution.y,
                  resolution.z,
                  probes,
                  MaxBakeProbes,
                  MaxProbeSpacing);
  }

  String LightProbeVolumeComponent::ResolveBakeFile()
  {
    const String file = GetBakeFileVal();
    if (!file.empty())
    {
      return file;
    }

    // Nothing named yet: default next to the scene that owns the volume, so a bake started from the
    // editor lands where the pack step and a hand written path both look for it.
    String sceneName = "scene";
    if (EntityPtr owner = OwnerEntity())
    {
      if (ScenePtr scene = owner->m_scene.lock())
      {
        String name, ext;
        DecomposePath(scene->GetFile(), nullptr, &name, &ext);
        if (!name.empty())
        {
          sceneName = name;
        }
      }
    }

    return ConcatPaths({"LightProbes", sceneName + ".pbs"});
  }

  void LightProbeVolumeComponent::UpdateBoundingBoxCache()
  {
    const Vec3 offset = GetPositionOffsetVal();
    const Vec3 half   = GetSizeVal() * 0.5f;

    BoundingBox local;
    local.min = offset - half;
    local.max = offset + half;

    if (EntityPtr owner = OwnerEntity())
    {
      const Mat4 worldTransform = owner->m_node->GetTransform(TransformationSpace::TS_WORLD);

      Vec3Array corners;
      GetCorners(local, corners);

      m_boundingBoxCache.min = Vec3(FLT_MAX);
      m_boundingBoxCache.max = Vec3(-FLT_MAX);
      for (const Vec3& corner : corners)
      {
        const Vec3 worldCorner = Vec3(worldTransform * Vec4(corner, 1.0f));
        m_boundingBoxCache.min = glm::min(m_boundingBoxCache.min, worldCorner);
        m_boundingBoxCache.max = glm::max(m_boundingBoxCache.max, worldCorner);
      }
    }
    else
    {
      m_boundingBoxCache = local;
    }

    m_spatialCachesInvalidated = false;
  }

} // namespace ToolKit
