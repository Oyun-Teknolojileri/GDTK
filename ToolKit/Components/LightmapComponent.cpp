/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightmapComponent.h"

#include "Entity.h"
#include "Mesh.h"
#include "MeshComponent.h"
#include "Texture.h"
#include "ToolKit.h"

#include <filesystem>
#include <unordered_map>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    constexpr float MaxLightmapScale = 64.0f;
    constexpr float MaxIntensity     = 100000.0f;

    /**
     * Loaded bakes by absolute path. Weak on purpose: the components own the data, so a bake lives
     * exactly as long as some entity uses it and nothing here outlives the engine (AGENTS.md,
     * "Object Lifetime & Shutdown Order"). Only touched on the render thread.
     */
    std::unordered_map<String, std::weak_ptr<LightmapBakeData>>& BakeCache()
    {
      static std::unordered_map<String, std::weak_ptr<LightmapBakeData>> cache;
      return cache;
    }

    String AbsoluteBakePath(const String& file)
    {
      String path = file;
      if (!std::filesystem::path(file).is_absolute())
      {
        path = ConcatPaths({ResourcePath(), file});
      }
      NormalizePathInplace(path);
      return path;
    }

    LightmapBakeDataPtr AcquireBake(const String& file)
    {
      const String path                       = AbsoluteBakePath(file);
      std::weak_ptr<LightmapBakeData>& cached = BakeCache()[path];
      if (LightmapBakeDataPtr alive = cached.lock())
      {
        return alive;
      }

      LightmapBakeDataPtr bake = std::make_shared<LightmapBakeData>();
      if (!LoadLightmapData(path, bake->data) || bake->data.Empty())
      {
        BakeCache().erase(path);
        return nullptr;
      }

      bake->meshes.resize(bake->data.unwraps.size());
      cached = bake;
      return bake;
    }

    bool UploadAtlases(LightmapBakeData& bake)
    {
      if (bake.texturesUploaded)
      {
        return true;
      }

      TextureSettings settings;
      settings.Target         = GraphicTypes::Target2D;
      settings.WarpS          = GraphicTypes::UVClampToEdge;
      settings.WarpT          = GraphicTypes::UVClampToEdge;
      settings.MinFilter      = GraphicTypes::SampleLinear;
      settings.MagFilter      = GraphicTypes::SampleLinear;
      settings.InternalFormat = GraphicTypes::FormatRGBA16F;
      settings.Format         = GraphicTypes::FormatRGBA;
      settings.Type           = GraphicTypes::TypeHalfFloat;

      bake.atlases.clear();
      for (std::vector<uint16>& pixels : bake.data.atlases)
      {
        DataTexturePtr texture =
            MakeNewPtr<DataTexture>((int) bake.data.atlasWidth, (int) bake.data.atlasHeight, settings, "Lightmap");
        texture->Init(pixels.data());
        bake.atlases.push_back(texture);
      }

      bake.texturesUploaded = true;
      return true;
    }

    /** Builds the lightmapped copies of `source`'s submeshes, or nothing when the unwrap is stale. */
    bool BuildMeshes(const LightmapMeshUnwrap& unwrap, const MeshPtr& source, std::vector<LightmapMeshPtr>& out)
    {
      out.clear();

      const MeshRawPtrArray& subMeshes = source->GetAllMeshes();
      if (subMeshes.size() != unwrap.subMeshes.size())
      {
        return false;
      }

      for (size_t i = 0; i < subMeshes.size(); ++i)
      {
        const Mesh* src                   = subMeshes[i];
        const LightmapSubMeshUnwrap& sub  = unwrap.subMeshes[i];
        const VertexArray& sourceVertices = src->m_clientSideVertices;
        if (sourceVertices.size() != sub.sourceVertexCount || sub.xref.size() != sub.uv.size())
        {
          out.clear();
          return false;
        }

        LightmapMeshPtr mesh = MakeNewPtr<LightmapMesh>();
        mesh->m_lightmapVertices.resize(sub.xref.size());
        mesh->m_clientSideVertices.resize(sub.xref.size());

        for (size_t v = 0; v < sub.xref.size(); ++v)
        {
          const uint index = sub.xref[v];
          if (index >= sourceVertices.size())
          {
            out.clear();
            return false;
          }

          const Vertex& vertex          = sourceVertices[index];
          LightmapVertex& dst           = mesh->m_lightmapVertices[v];
          dst.pos                       = vertex.pos;
          dst.norm                      = vertex.norm;
          dst.tex                       = vertex.tex;
          dst.tan                       = vertex.tan;
          dst.lightmapUV                = sub.uv[v];

          mesh->m_clientSideVertices[v] = vertex;
        }

        for (uint index : sub.indices)
        {
          if (index >= sub.xref.size())
          {
            out.clear();
            return false;
          }
        }

        mesh->m_clientSideIndices = sub.indices;
        mesh->m_material          = src->m_material;
        mesh->m_boundingBox       = src->m_boundingBox;
        mesh->m_loaded            = true;
        mesh->Init(false);

        out.push_back(mesh);
      }

      return true;
    }
  } // namespace

  TKDefineClass(LightmapComponent, Component);

  LightmapComponent::LightmapComponent() {}

  LightmapComponent::~LightmapComponent() {}

  ComponentPtr LightmapComponent::Copy(EntityPtr ntt)
  {
    LightmapComponentPtr copy = MakeNewPtr<LightmapComponent>();
    copy->m_localData         = m_localData;
    copy->m_entity            = ntt;
    return copy;
  }

  void LightmapComponent::ParameterConstructor()
  {
    Super::ParameterConstructor();

    LightmapScale_Define(1.0f,
                         LightmapCategory.Name,
                         LightmapCategory.Priority,
                         true,
                         true,
                         {false, true, 0.0f, MaxLightmapScale, 0.1f});

    Intensity_Define(1.0f,
                     LightmapCategory.Name,
                     LightmapCategory.Priority,
                     true,
                     true,
                     {false, true, 0.0f, MaxIntensity, 0.1f});

    // Written by the bake. Shown so a broken link can be read off the inspector, not edited.
    BakeFile_Define(String(""), LightmapCategory.Name, LightmapCategory.Priority, true, false);
    UnwrapIndex_Define(-1, LightmapCategory.Name, LightmapCategory.Priority, true, false);
    AtlasIndex_Define(-1, LightmapCategory.Name, LightmapCategory.Priority, true, false);
    ScaleOffset_Define(Vec4(1.0f, 1.0f, 0.0f, 0.0f), LightmapCategory.Name, LightmapCategory.Priority, true, false);
  }

  void LightmapComponent::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    // Any change of where the texels are drops what was built from the old values; the next draw
    // builds it again. Intensity and LightmapScale are read live or only by the next bake.
    ParamBakeFile().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { Invalidate(); });
    ParamUnwrapIndex().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { Invalidate(); });
    ParamAtlasIndex().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { Invalidate(); });
  }

  void LightmapComponent::Invalidate()
  {
    m_ready  = false;
    m_failed = false;
    m_data   = nullptr;
    m_atlas  = nullptr;
    m_meshes.clear();

    // The owner's cached render jobs point at the meshes and the atlas just released; rebuild them,
    // which also picks up the new bake instead of drawing the old one until the scene changes.
    if (EntityPtr owner = OwnerEntity())
    {
      owner->InvalidateSpatialCaches();
    }
  }

  bool LightmapComponent::EnsureReady()
  {
    if (m_ready)
    {
      return true;
    }

    if (m_failed)
    {
      return false;
    }

    const String file = GetBakeFileVal();
    const int unwrap  = GetUnwrapIndexVal();
    const int atlas   = GetAtlasIndexVal();
    if (file.empty() || unwrap < 0 || atlas < 0)
    {
      m_failed = true;
      return false;
    }

    EntityPtr owner         = OwnerEntity();
    MeshComponent* meshComp = owner != nullptr ? owner->GetComponentFast<MeshComponent>() : nullptr;
    if (meshComp == nullptr || meshComp->GetMeshVal() == nullptr)
    {
      m_failed = true;
      return false;
    }

    m_data = AcquireBake(file);
    if (m_data == nullptr)
    {
      TK_WRN("Lightmap: '%s' could not load its bake '%s'.", owner->GetNameVal().c_str(), file.c_str());
      m_failed = true;
      return false;
    }

    if ((size_t) unwrap >= m_data->data.unwraps.size() || (size_t) atlas >= m_data->data.atlases.size())
    {
      TK_WRN("Lightmap: '%s' points past its bake '%s'; bake again.", owner->GetNameVal().c_str(), file.c_str());
      m_data   = nullptr;
      m_failed = true;
      return false;
    }

    UploadAtlases(*m_data);
    m_atlas                              = m_data->atlases[atlas];

    std::vector<LightmapMeshPtr>& meshes = m_data->meshes[unwrap];
    if (meshes.empty())
    {
      if (!BuildMeshes(m_data->data.unwraps[unwrap], meshComp->GetMeshVal(), meshes))
      {
        TK_WRN("Lightmap: the mesh of '%s' changed since the bake; it is drawn without its lightmap until the "
               "next bake.",
               owner->GetNameVal().c_str());
        m_data   = nullptr;
        m_atlas  = nullptr;
        m_failed = true;
        return false;
      }
    }

    m_meshes = meshes;
    m_ready  = true;
    return true;
  }

  Mesh* LightmapComponent::GetLightmapMesh(size_t index) const
  {
    return index < m_meshes.size() ? m_meshes[index].get() : nullptr;
  }

  void LightmapComponent::ApplyBake(const String& file, int unwrapIndex, int atlasIndex, const Vec4& scaleOffset)
  {
    SetBakeFileVal(file);
    SetUnwrapIndexVal(unwrapIndex);
    SetAtlasIndexVal(atlasIndex);
    SetScaleOffsetVal(scaleOffset);
    Invalidate();
  }

  void LightmapComponent::ClearBake()
  {
    SetBakeFileVal(String(""));
    SetUnwrapIndexVal(-1);
    SetAtlasIndexVal(-1);
    SetScaleOffsetVal(Vec4(1.0f, 1.0f, 0.0f, 0.0f));
    Invalidate();
  }

  void LightmapComponent::ForgetCachedBake(const String& file) { BakeCache().erase(AbsoluteBakePath(file)); }

} // namespace ToolKit
