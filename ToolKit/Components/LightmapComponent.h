/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightmapComponent.h
 *
 * Per entity link to a baked lightmap. The lightmap bake adds one to every static mesh entity it
 * covers and fills in where that entity's texels are; at runtime the component swaps the entity's
 * meshes for their lightmapped copies and hands the renderer the atlas and the rectangle in it.
 *
 * What the lightmap holds is the indirect light (bounces, emissive surfaces, the sky), the same
 * term the probe volume carries. Direct lights and their shadows stay realtime, so a lightmapped
 * object still reacts to its lights moving; only the bounce light is frozen.
 */

#include "Component.h"
#include "LightmapData.h"

namespace ToolKit
{

  typedef std::shared_ptr<class LightmapComponent> LightmapComponentPtr;

  static VariantCategory LightmapCategory {"Lightmap", 92};

  /**
   * A loaded bake, shared by every component that names the same file.
   *
   * Plain data plus the GPU textures and the lightmapped meshes built from it. Components own it
   * through shared pointers; the only process wide reference is a weak one (see
   * LightmapComponent.cpp), so the whole thing dies with the scene that uses it.
   */
  class TK_API LightmapBakeData
  {
   public:
    LightmapData data;

    /** One per atlas, uploaded on first use. */
    std::vector<DataTexturePtr> atlases;

    /** Per unwrap, the lightmapped copy of each submesh; built from the first entity that asks. */
    std::vector<std::vector<LightmapMeshPtr>> meshes;

    bool texturesUploaded = false;
  };

  typedef std::shared_ptr<LightmapBakeData> LightmapBakeDataPtr;

  class TK_API LightmapComponent : public Component
  {
   public:
    TKDeclareClass(LightmapComponent, Component);

    LightmapComponent();
    ~LightmapComponent() override;

    ComponentPtr Copy(EntityPtr ntt) override;

    /**
     * Loads the bake, uploads the atlas and builds the lightmapped meshes when they are not yet.
     * GPU work, so call it on the render thread; render job creation does.
     * @return True when the entity can be drawn lightmapped.
     */
    bool EnsureReady();

    /** True after a successful EnsureReady. Cheap, safe from the job workers. */
    bool IsReady() const { return m_ready; }

    /** The lightmapped copy of submesh `index`, or null. Valid after EnsureReady. */
    Mesh* GetLightmapMesh(size_t index) const;

    /** The atlas this entity's texels are in. Valid after EnsureReady. */
    const DataTexturePtr& GetAtlasTexture() const { return m_atlas; }

    /**
     * Points the component at a new bake. The bake writes every lightmapped entity through this,
     * so a re-bake to the same file is read again instead of served from the shared cache.
     */
    void ApplyBake(const String& file, int unwrapIndex, int atlasIndex, const Vec4& scaleOffset);

    /** Drops the link: the entity is drawn with its own meshes again. */
    void ClearBake();

    /**
     * Forgets the shared copy of `file`, so the next component that loads it reads the disk. Called
     * once by the bake before it re-applies every entity.
     */
    static void ForgetCachedBake(const String& file);

   protected:
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;

   private:
    void Invalidate();

   public:
    /**
     * Texel density multiplier for this entity: 2 gives it twice the texels per meter of the bake's
     * setting along each axis, 0 leaves it out of the next bake.
     */
    TKDeclareParam(float, LightmapScale);

    /** Scales the baked light. */
    TKDeclareParam(float, Intensity);

    /** The bake file, relative to the project's Resources folder. Written by the bake. */
    TKDeclareParam(String, BakeFile);

    /** Index of this entity's mesh unwrap in the bake. Written by the bake. */
    TKDeclareParam(int, UnwrapIndex);

    /** Atlas the entity's texels are in. Written by the bake. */
    TKDeclareParam(int, AtlasIndex);

    /** xy scale and zw offset from the mesh's lightmap square into the atlas. Written by the bake. */
    TKDeclareParam(Vec4, ScaleOffset);

   private:
    LightmapBakeDataPtr m_data;
    DataTexturePtr m_atlas;
    std::vector<LightmapMeshPtr> m_meshes;
    bool m_ready  = false;

    /** Set when a load or a build failed, so it is not retried every frame. Cleared by any edit. */
    bool m_failed = false;
  };

} // namespace ToolKit
