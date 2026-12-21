/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeZone.h"

#include "BoxFit.h"
#include "MathUtil.h"
#include "Node.h"
#include "Scene.h"

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** About a room, standing on the node. */
    const Vec3 DefaultProbeZoneSize = Vec3(6.0f, 3.0f, 6.0f);

    /** Smallest node scale the box is divided by. */
    constexpr float MinNodeScale    = 1.0e-3f;
  } // namespace

  TKDefineClass(ProbeZone, Entity);

  ProbeZone::ProbeZone() {}

  ProbeZone::~ProbeZone() {}

  void ProbeZone::NativeConstruct()
  {
    Super::NativeConstruct();
    SetNameVal("ProbeZone");
  }

  ProbeZoneBox ProbeZone::GetZoneBox() const
  {
    const Vec3 halfSize = GetSizeVal() * 0.5f;
    return MakeProbeZoneBox(m_node->GetTransform(TransformationSpace::TS_WORLD),
                            GetPositionOffsetVal() - halfSize,
                            GetPositionOffsetVal() + halfSize);
  }

  bool ProbeZone::FitToSurroundings()
  {
    ScenePtr scene = m_scene.lock();
    if (scene == nullptr)
    {
      return false;
    }

    const Mat4 world = m_node->GetTransform(TransformationSpace::TS_WORLD);
    BoxFitParams params;
    params.scene          = scene;
    params.origin         = m_node->GetTranslation(TransformationSpace::TS_WORLD);
    params.sampleCount    = GetSampleCountVal();
    params.name           = GetNameVal();
    params.current.centre = Vec3(world * Vec4(GetPositionOffsetVal(), 1.0f));
    for (int i = 0; i < 3; ++i)
    {
      const float scale      = glm::max(glm::length(Vec3(world[i])), MinNodeScale);
      params.current.axes[i] = Vec3(world[i]) / scale;
      params.current.size[i] = GetSizeVal()[i] * scale;
    }

    OrientedBox box;
    if (!FitBoxToSurroundings(params, box))
    {
      return false;
    }

    m_node->SetOrientation(glm::quat_cast(box.axes), TransformationSpace::TS_WORLD);

    // The box parameters are in the node's space, which may be scaled.
    const Mat4 fitted = m_node->GetTransform(TransformationSpace::TS_WORLD);
    Vec3 size         = box.size;
    for (int i = 0; i < 3; ++i)
    {
      size[i] /= glm::max(glm::length(Vec3(fitted[i])), MinNodeScale);
    }
    SetSizeVal(size);
    SetPositionOffsetVal(Vec3(glm::inverse(fitted) * Vec4(box.centre, 1.0f)));
    return true;
  }

  void ProbeZone::ParameterConstructor()
  {
    Super::ParameterConstructor();

    Size_Define(DefaultProbeZoneSize,
                ProbeZoneCategory.Name,
                ProbeZoneCategory.Priority,
                true,
                true,
                {false, true, 0.01f, 100000.0f, 0.1f});

    PositionOffset_Define(Vec3(0.0f, DefaultProbeZoneSize.y * 0.5f, 0.0f),
                          ProbeZoneCategory.Name,
                          ProbeZoneCategory.Priority,
                          true,
                          true,
                          {false, true, -100000.0f, 100000.0f, 0.1f});

    SampleCount_Define(DefaultBoxFitSampleCount,
                       ProbeZoneCategory.Name,
                       ProbeZoneCategory.Priority,
                       true,
                       true,
                       {false, true, (float) MinBoxFitSampleCount, (float) MaxBoxFitSampleCount, 1.0f});

    ProbeZoneWeakPtr weakSelf = Self<ProbeZone>();
    AutoFit_Define(
        [weakSelf]() -> void
        {
          if (ProbeZonePtr self = weakSelf.lock())
          {
            self->FitToSurroundings();
          }
        },
        ProbeZoneCategory.Name,
        ProbeZoneCategory.Priority,
        true,
        true);
  }

} // namespace ToolKit
