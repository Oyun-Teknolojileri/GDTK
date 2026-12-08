/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file TriangleBvh.h Static bounding volume hierarchy over triangles.
 *
 * AABBTree is the scene's entity tree: it is dynamic, it holds one leaf per entity and it answers
 * "which entities". This tree answers "which triangles": it is built once, top down with a binned
 * SAH, over a triangle set that never changes, and it is stored flat so a query walks an array.
 * The two stack, the way a ray tracer's top and bottom level structures do: the scene tree finds
 * the entities, the triangle tree of each finds its triangles.
 */

#include "Types.h"

namespace ToolKit
{

  /** A triangle of a TriangleBvh. */
  struct TK_API BvhTriangle
  {
    Vec3 p0    = Vec3(0.0f);
    Vec3 p1    = Vec3(0.0f);
    Vec3 p2    = Vec3(0.0f);

    /**
     * Caller defined group of the triangle: a material, a sub mesh. The tree does not interpret it,
     * it only lets TriangleBvh::Occluded skip the groups a ray passes through.
     */
    uint group = 0;

    Vec3 Centroid() const { return (p0 + p1 + p2) * (1.0f / 3.0f); }
  };

  typedef std::vector<BvhTriangle> BvhTriangleArray;

  /** Nearest hit of a ray against a TriangleBvh. */
  struct TK_API BvhRayHit
  {
    float t       = TK_FLT_MAX; //!< Distance along the ray.
    uint triangle = 0;          //!< Index of the hit triangle in TriangleBvh::Triangles().
    float u       = 0.0f;       //!< Barycentric weight of p1.
    float v       = 0.0f;       //!< Barycentric weight of p2.
  };

  /**
   * Static triangle BVH, built once with a binned SAH.
   *
   * Triangles keep the index they were given: a leaf addresses them through Indices(), so a caller
   * that keeps more data per triangle (normals, materials) can store it in a parallel array and
   * look it up by BvhRayHit::triangle.
   *
   * Every query is const and touches no shared state, so a built tree can be queried from any
   * number of threads at once. Build is not thread safe.
   */
  class TK_API TriangleBvh
  {
   public:
    /** A node of the flattened tree. */
    struct Node
    {
      Vec3 bmin  = Vec3(0.0f);
      Vec3 bmax  = Vec3(0.0f);
      /** Interior: index of the right child (left is nodeIndex + 1). Leaf: first entry in Indices(). */
      uint first = 0;
      /** Zero for an interior node. */
      uint count = 0;
    };

   public:
    /** Builds the tree over the given triangles, replacing any previous content. */
    void Build(BvhTriangleArray&& triangles);

    /** Drops the tree and its triangles. */
    void Clear();

    /** Nearest hit along the ray within `tMax`. The test is two sided. */
    bool Intersect(const Vec3& origin, const Vec3& direction, float tMax, BvhRayHit& hit) const;

    /**
     * Any hit along the ray within `tMax`.
     * @param passingGroups One byte per BvhTriangle::group, non zero where the ray passes through.
     * Such a triangle does not block, so a ray walks past glass instead of stopping on it. Null
     * treats every triangle as blocking.
     */
    bool Occluded(const Vec3& origin,
                  const Vec3& direction,
                  float tMax,
                  const std::vector<ubyte>* passingGroups = nullptr) const;

    /** True when some triangle comes within `distance` of `point`, by the true point to triangle distance. */
    bool AnyWithin(const Vec3& point, float distance) const;

    /**
     * Appends to `out` the index of every triangle whose bounds overlap the box. Conservative: a
     * triangle whose bounds touch the box without the triangle itself reaching into it is listed
     * too, and the caller rejects what it does not want.
     */
    void TrianglesInBox(const Vec3& boxMin, const Vec3& boxMax, UIntArray& out) const;

    const BvhTriangleArray& Triangles() const { return m_triangles; }

    bool Empty() const { return m_triangles.empty(); }

    const Vec3& BoundsMin() const { return m_boundsMin; }

    const Vec3& BoundsMax() const { return m_boundsMax; }

    /** The flattened tree, depth first, root at 0. A GPU tracer can upload it as is. */
    const std::vector<Node>& Nodes() const { return m_nodes; }

    /** Triangle index per leaf slot: a leaf covers Indices()[first, first + count). */
    const UIntArray& Indices() const { return m_indices; }

    /** Bytes the tree and its triangles occupy. */
    size_t MemoryUsage() const;

   private:
    uint BuildNode(uint begin, uint end, int depth);
    bool IntersectTriangle(uint triangle, const Vec3& origin, const Vec3& direction, float& t, float& u, float& v)
        const;

   private:
    BvhTriangleArray m_triangles;
    /** Build order. Leaves address this array, not m_triangles, so a build never moves triangles. */
    UIntArray m_indices;
    /** Only alive during Build. */
    Vec3Array m_centroids;
    std::vector<Node> m_nodes;
    Vec3 m_boundsMin = Vec3(0.0f);
    Vec3 m_boundsMax = Vec3(0.0f);
  };

} // namespace ToolKit
