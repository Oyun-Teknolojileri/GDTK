/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightmapSettings.h
 *
 * The scene's lightmap bake settings. Every scene owns one (Scene::m_lightmapSettings) and writes
 * it into its file next to the post processing settings, so it needs no entity to live on; the
 * editor shows it under World Settings -> Lightmap. A game only stores it: the bake lives in
 * Modules/LightProbeBake, which the engine does not link. What each entity gets from a bake - its
 * atlas, scale and offset - stays on that entity's LightmapComponent.
 */

#include "Object.h"

namespace ToolKit
{

  typedef std::shared_ptr<class LightmapSettings> LightmapSettingsPtr;

  class TK_API LightmapSettings : public Object
  {
   public:
    TKDeclareClass(LightmapSettings, Object);

    LightmapSettings();
    ~LightmapSettings() override;

    /** BakeFile, or Lightmaps/<scene name>.lmp when it is empty. */
    String ResolveBakeFile(const class Scene* scene) const;

   protected:
    void ParameterConstructor() override;

    /** Drops BakeOnGpu, which an older scene still carries: the bake always takes the GPU it can get. */
    XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

   public:
    /** Texels per world unit along each axis; LightmapComponent::LightmapScale multiplies it. */
    TKDeclareParam(float, TexelsPerUnit);

    /** Side of an atlas in texels. */
    TKDeclareParam(int, AtlasSize);

    /** The density is lowered automatically before the bake needs more atlases than this. */
    TKDeclareParam(int, MaxAtlases);

    /** Paths traced per texel. */
    TKDeclareParam(int, BakeSamples);

    /** Surface bounces per path. */
    TKDeclareParam(int, BakeBounces);

    /** Edge aware denoise iterations; zero keeps the raw estimate. */
    TKDeclareParam(int, BakeDenoise);

    /** Output file relative to the Resources folder; empty picks Lightmaps/<scene>.lmp. */
    TKDeclareParam(String, BakeFile);

    /**
     * Multiplies the baked light of every lightmapped surface in the scene, on top of each entity's
     * LightmapComponent::Intensity. Read every frame, so it needs no re-bake.
     */
    TKDeclareParam(float, Intensity);
  };

} // namespace ToolKit
