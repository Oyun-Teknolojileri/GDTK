/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file BoxFit.h Fits a box to the room around a point.
 */

#include "Types.h"

namespace ToolKit
{

  constexpr int DefaultBoxFitSampleCount = 512;
  constexpr int MinBoxFitSampleCount     = 64;
  constexpr int MaxBoxFitSampleCount     = 16384;

  /** A box in world space. */
  struct OrientedBox
  {
    Vec3 centre = Vec3(0.0f);
    Vec3 size   = Vec3(0.0f);
    Mat3 axes   = Mat3(1.0f); //!< Unit directions of the box's sides.
  };

  struct BoxFitParams
  {
    ScenePtr scene;
    Vec3 origin = Vec3(0.0f); //!< A point in the room.
    OrientedBox current;      //!< Gives the faces no surface is found for, and the axes when not turning.
    bool turn         = true; //!< Turns the box about the up axis to the heading of the walls.
    int sampleCount   = DefaultBoxFitSampleCount;
    EntityPtr ignored = nullptr; //!< Its meshes and those below it are not surfaces of the room.
    String name;                 //!< Whose box it is, for the log.
  };

  /**
   * Fits a box to the room `origin` is in.
   *
   * Starts from the origin, pushed off the surface it stands on along that surface's normal, and casts
   * sampleCount rays all around. A ray passes through the back of a one sided surface, and the hits
   * much farther than the average, past a gap - what is seen through a door or a window - are left out. The
   * walls the rest lie on give the box its heading, if it may turn, and then its six faces. A face no
   * ray finds a surface for stays where it is.
   *
   * @return False, with `result` untouched, when the origin is inside geometry or no ray hits anything.
   */
  TK_API bool FitBoxToSurroundings(const BoxFitParams& params, OrientedBox& result);

} // namespace ToolKit
