/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeZone.h"

#include "Node.h"

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** About a room, standing on the node. */
    const Vec3 DefaultProbeZoneSize = Vec3(6.0f, 3.0f, 6.0f);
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
  }

} // namespace ToolKit
