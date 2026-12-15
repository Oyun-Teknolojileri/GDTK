/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightmapSettings.h"

#include "Scene.h"
#include "ToolKit.h"

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    constexpr float DefaultTexelsPerUnit = 5.0f;
    constexpr float MaxTexelsPerUnit     = 1000.0f;
    constexpr int DefaultAtlasSize       = 1024;
    constexpr int MinAtlasSize           = 128;
    constexpr int MaxAtlasSize           = 8192;
    constexpr int DefaultMaxAtlases      = 16;
    constexpr int MaxAtlasCount          = 256;
    constexpr int DefaultSamples         = 128;
    constexpr int MaxSamples             = 65536;
    constexpr int DefaultBounces         = 3;
    constexpr int MaxBounces             = 16;
    constexpr int DefaultDenoise         = 2;
    constexpr int MaxDenoise             = 5;
    constexpr float DefaultIntensity     = 1.0f;
    constexpr float MaxIntensity         = 10.0f;
    constexpr float IntensityStep        = 0.01f;

    const String Category                = "Lightmap";
    constexpr int Priority               = 0;
  } // namespace

  TKDefineClass(LightmapSettings, Object);

  LightmapSettings::LightmapSettings() {}

  LightmapSettings::~LightmapSettings() {}

  void LightmapSettings::ParameterConstructor()
  {
    Super::ParameterConstructor();

    TexelsPerUnit_Define(DefaultTexelsPerUnit,
                         Category,
                         Priority,
                         true,
                         true,
                         {false, true, 0.05f, MaxTexelsPerUnit, 0.5f});
    AtlasSize_Define(DefaultAtlasSize,
                     Category,
                     Priority,
                     true,
                     true,
                     {false, true, (float) MinAtlasSize, (float) MaxAtlasSize, 128.0f});
    MaxAtlases_Define(DefaultMaxAtlases,
                      Category,
                      Priority,
                      true,
                      true,
                      {false, true, 1.0f, (float) MaxAtlasCount, 1.0f});
    BakeSamples_Define(DefaultSamples, Category, Priority, true, true, {false, true, 1.0f, (float) MaxSamples, 16.0f});
    BakeBounces_Define(DefaultBounces, Category, Priority, true, true, {false, true, 0.0f, (float) MaxBounces, 1.0f});
    BakeDenoise_Define(DefaultDenoise, Category, Priority, true, true, {false, true, 0.0f, (float) MaxDenoise, 1.0f});
    BakeFile_Define(String(""), Category, Priority, true, true);
    Intensity_Define(DefaultIntensity,
                     Category,
                     Priority,
                     true,
                     true,
                     {false, true, 0.0f, MaxIntensity, IntensityStep});
  }

  XmlNode* LightmapSettings::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    XmlNode* node = Super::DeSerializeImp(info, parent);

    // An unknown parameter is kept as custom data, so the retired switch would show up there.
    for (int i = (int) m_localData.m_variants.size() - 1; i >= 0; --i)
    {
      if (m_localData.m_variants[i].m_name == "BakeOnGpu")
      {
        m_localData.Remove(i);
      }
    }

    return node;
  }

  String LightmapSettings::ResolveBakeFile(const Scene* scene) const
  {
    const String file = GetBakeFileVal();
    if (!file.empty())
    {
      return file;
    }

    String sceneName = "scene";
    if (scene != nullptr)
    {
      String name;
      DecomposePath(scene->GetFile(), nullptr, &name, nullptr);
      if (!name.empty())
      {
        sceneName = name;
      }
    }

    return ConcatPaths({"Lightmaps", sceneName + ".lmp"});
  }

} // namespace ToolKit
