/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightmapSettingsComponent.h"

#include "Entity.h"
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
  } // namespace

  TKDefineClass(LightmapSettingsComponent, Component);

  LightmapSettingsComponent::LightmapSettingsComponent() {}

  LightmapSettingsComponent::~LightmapSettingsComponent() {}

  ComponentPtr LightmapSettingsComponent::Copy(EntityPtr ntt)
  {
    LightmapSettingsComponentPtr copy = MakeNewPtr<LightmapSettingsComponent>();
    copy->m_localData                 = m_localData;
    copy->m_entity                    = ntt;
    return copy;
  }

  void LightmapSettingsComponent::ParameterConstructor()
  {
    Super::ParameterConstructor();

    const String& category = LightmapSettingsCategory.Name;
    const int priority     = LightmapSettingsCategory.Priority;

    TexelsPerUnit_Define(DefaultTexelsPerUnit,
                         category,
                         priority,
                         true,
                         true,
                         {false, true, 0.05f, MaxTexelsPerUnit, 0.5f});
    AtlasSize_Define(DefaultAtlasSize,
                     category,
                     priority,
                     true,
                     true,
                     {false, true, (float) MinAtlasSize, (float) MaxAtlasSize, 128.0f});
    MaxAtlases_Define(DefaultMaxAtlases,
                      category,
                      priority,
                      true,
                      true,
                      {false, true, 1.0f, (float) MaxAtlasCount, 1.0f});
    BakeSamples_Define(DefaultSamples, category, priority, true, true, {false, true, 1.0f, (float) MaxSamples, 16.0f});
    BakeBounces_Define(DefaultBounces, category, priority, true, true, {false, true, 0.0f, (float) MaxBounces, 1.0f});
    BakeDenoise_Define(DefaultDenoise, category, priority, true, true, {false, true, 0.0f, (float) MaxDenoise, 1.0f});
    BakeFile_Define(String(""), category, priority, true, true);
    BakeOnGpu_Define(true, category, priority, true, true);
  }

  String LightmapSettingsComponent::ResolveBakeFile()
  {
    const String file = GetBakeFileVal();
    if (!file.empty())
    {
      return file;
    }

    String sceneName = "scene";
    if (EntityPtr owner = OwnerEntity())
    {
      if (ScenePtr scene = owner->m_scene.lock())
      {
        String name;
        DecomposePath(scene->GetFile(), nullptr, &name, nullptr);
        if (!name.empty())
        {
          sceneName = name;
        }
      }
    }

    return ConcatPaths({"Lightmaps", sceneName + ".lmp"});
  }

} // namespace ToolKit
