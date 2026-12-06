/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightmapSettingsComponent.h
 *
 * The scene's lightmap bake settings. One per scene, on any entity; the editor's "Lightmap Baker"
 * entity carries it. A game only stores it: the bake lives in Modules/LightProbeBake, which the
 * engine does not link, so the editor overrides this class with one that has the Bake button.
 */

#include "Component.h"

namespace ToolKit
{

  typedef std::shared_ptr<class LightmapSettingsComponent> LightmapSettingsComponentPtr;

  static VariantCategory LightmapSettingsCategory {"Lightmap Bake", 93};

  class TK_API LightmapSettingsComponent : public Component
  {
   public:
    TKDeclareClass(LightmapSettingsComponent, Component);

    LightmapSettingsComponent();
    ~LightmapSettingsComponent() override;

    ComponentPtr Copy(EntityPtr ntt) override;

    /** BakeFile, or Lightmaps/<scene name>.lmp when it is empty. */
    String ResolveBakeFile();

   protected:
    void ParameterConstructor() override;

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

    /** Trace on the GPU through an OpenGL 4.3 compute context; the CPU takes over when there is none. */
    TKDeclareParam(bool, BakeOnGpu);
  };

} // namespace ToolKit
