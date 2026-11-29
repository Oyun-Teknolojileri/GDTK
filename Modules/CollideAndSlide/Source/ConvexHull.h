/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ConvexHull.h Header for the convex hull builder that turns a mesh or a
 * point cloud into the vertex set of its convex hull.
 */

#include "GeometryTypes.h"

namespace ToolKit
{

  /**
   * Builds the convex hull of a point cloud with an incremental (gift wrapping) hull.
   *
   * The input may contain duplicates, interior points and unordered vertices. The hull is
   * built from an initial tetrahedron and every remaining point is inserted only when it lies
   * strictly outside one of the current faces, so interior points cost one face scan and add
   * nothing.
   *
   * The result is the unique hull vertex set. Faces are not returned because every collision
   * query in the physics module works on support mappings, which only need the vertices.
   *
   * Faces, when asked for, come back as index triples into hullPoints, wound counter clockwise
   * as seen from outside the hull.
   *
   * @param points Input point cloud, in any coordinate space.
   * @param hullPoints Output hull vertices. Cleared and filled. A degenerate input copies the
   *                   deduplicated points into it, so the caller can still test against them.
   * @param tolerance Points closer than this collapse to one vertex. Also the plane epsilon that
   *                  decides whether a point is outside a face.
   * @param faceIndices Optional output, three hullPoints indices per face. The EPA initialization
   *                    needs the faces, every other caller works with the vertices alone.
   * @return True if a closed hull with at least four faces was built, false if the input is
   *         degenerate (fewer than four unique points, collinear or coplanar).
   */
  TK_API bool ComputeConvexHull(const Vec3Array& points,
                                Vec3Array& hullPoints,
                                float tolerance       = 1e-4f,
                                IntArray* faceIndices = nullptr);

  /**
   * Collects every unique vertex of a mesh, including its sub meshes, as one point cloud.
   *
   * The client side vertex arrays are used. A mesh that has been initialized with
   * flushClientSideArray keeps no CPU data, in which case the mesh bounding box corners are
   * returned instead, which keeps the caller working with a conservative shape.
   *
   * @param mesh The mesh to read. Geometry is read as authored, in mesh local space.
   * @param points Output point cloud.
   */
  TK_API void GetMeshPoints(const class Mesh* mesh, Vec3Array& points);

} // namespace ToolKit
