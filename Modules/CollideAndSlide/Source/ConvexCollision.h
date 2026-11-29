/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ConvexCollision.h Header for the narrow phase kernel of the physics module:
 * GJK distance, EPA penetration and the conservative advancement shape sweep.
 *
 * All three queries take ConvexShapeInstance pairs, so they work with any mix of boxes,
 * spheres, capsules and hulls without per pair code.
 */

#include "ConvexShape.h"

namespace ToolKit
{

  /** Result of a distance query. Separated does not mean disjoint: touching reports distance 0. */
  struct TK_API ConvexDistanceResult
  {
    bool intersect = false;      //!< True when the shapes overlap, distance is 0 then.
    float distance = 0.0f;       //!< Separation along the normal, 0 for overlapping shapes.
    Vec3 normal    = Vec3(0.0f); //!< Unit vector pointing from A towards B.
    Vec3 pointA    = Vec3(0.0f); //!< Witness point on A, in world space.
    Vec3 pointB    = Vec3(0.0f); //!< Witness point on B, in world space.
  };

  /** Result of a penetration query. */
  struct TK_API ConvexPenetrationResult
  {
    bool hit    = false;
    float depth = 0.0f;       //!< Translation length that separates the shapes.
    Vec3 normal = Vec3(0.0f); //!< Unit push out direction for A, i.e. B to A.
    Vec3 point  = Vec3(0.0f); //!< Approximate contact point, in world space.
  };

  /** Result of a convex sweep. */
  struct TK_API ConvexCastResult
  {
    bool hit       = false;
    float fraction = 0.0f;       //!< Hit fraction of the swept displacement, in [0, 1].
    Vec3 normal    = Vec3(0.0f); //!< Surface normal at the contact, facing the mover.
    Vec3 point     = Vec3(0.0f); //!< Contact point on the target, in world space.
    float distance = 0.0f;       //!< Swept distance at the contact.
  };

  /**
   * Signed distance between two convex shapes with GJK.
   *
   * The result also carries the witness points, which is all the shape sweep needs to advance
   * a mover up to (but never through) the first contact.
   */
  TK_API ConvexDistanceResult ConvexDistance(const ConvexShapeInstance& a, const ConvexShapeInstance& b);

  /** True when the two shapes overlap. Cheaper than ConvexPenetration(). */
  TK_API bool ConvexIntersect(const ConvexShapeInstance& a, const ConvexShapeInstance& b);

  /**
   * Penetration depth and push out direction between two overlapping shapes with EPA.
   *
   * The returned normal translates A out of B when A is moved by normal * depth. Overlapping
   * shapes make ConvexDistance() report zero distance and no usable direction, which is what
   * this query is for.
   */
  TK_API ConvexPenetrationResult ConvexPenetration(const ConvexShapeInstance& a, const ConvexShapeInstance& b);

  /**
   * Sweeps shape A along the given displacement against shape B.
   *
   * Uses conservative advancement on top of the GJK distance, which can not tunnel: every step
   * advances by at most the current separation divided by the approach speed along the
   * separating axis. A mover that starts in contact reports a hit at fraction 0.
   *
   * @param a The moving shape, in its start pose.
   * @param displacement Full sweep vector in world space.
   * @param b The target shape.
   * @param tolerance Separation that counts as touching.
   */
  TK_API ConvexCastResult ConvexSweep(const ConvexShapeInstance& a,
                                      const Vec3& displacement,
                                      const ConvexShapeInstance& b,
                                      float tolerance = 1e-4f);

} // namespace ToolKit
