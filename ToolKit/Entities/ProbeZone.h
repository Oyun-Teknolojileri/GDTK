/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ProbeZone.h Header for ProbeZone
 */

#include "Entity.h"
#include "ProbeBrickPool.h"

namespace ToolKit
{

  class ProbeZone;
  typedef std::shared_ptr<ProbeZone> ProbeZonePtr;
  typedef std::weak_ptr<ProbeZone> ProbeZoneWeakPtr;
  typedef std::vector<ProbeZone*> ProbeZoneRawPtrArray;

  static VariantCategory ProbeZoneCategory {"Probe Zone", 94};

  /**
   * A box that keeps the light probes inside it apart from the ones outside.
   *
   * The probes in the box belong to the zone, every other probe to the outside. An object whose
   * centre is in the box reads the zone's probes only, and one outside reads none of them, so a dark
   * room next to a bright street does not take light through its wall. Where two zones overlap the
   * smaller one owns the overlap.
   *
   * It acts on objects lit by probes; a lightmapped mesh never reads them. The probes are assigned
   * when the pool is uploaded (StampProbeZones), so moving a zone needs no bake. A hidden zone is off.
   */
  class TK_API ProbeZone : public Entity
  {
   public:
    TKDeclareClass(ProbeZone, Entity);

    ProbeZone();
    ~ProbeZone() override;

    void NativeConstruct() override;

    /** The box in the form the pool stamp and the object lookup read. */
    ProbeZoneBox GetZoneBox() const;

    /**
     * Fits the box to the room the node stands in with SampleCount rays, direction included, see
     * FitBoxToSurroundings. The node keeps its place and takes the heading.
     *
     * @return False, with the zone untouched, when the node is inside geometry or no ray hits anything.
     */
    bool FitToSurroundings();

   public:
    TKDeclareParam(Vec3, Size);
    TKDeclareParam(Vec3, PositionOffset);

    /** Rays FitToSurroundings casts. */
    TKDeclareParam(int, SampleCount);

    /** Calls FitToSurroundings. */
    TKDeclareParam(VariantCallback, AutoFit);

   protected:
    void ParameterConstructor() override;
  };

} // namespace ToolKit
