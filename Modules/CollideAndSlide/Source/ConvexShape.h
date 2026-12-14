/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ConvexShape.h Header for the convex collision shape used by the collide and slide
 * module. A shape is a support mapping: a box, a sphere, a capsule or the convex hull of a
 * mesh, all of which answer "which point of you is farthest along this direction".
 */

#include "GeometryTypes.h"

namespace ToolKit
{

  class ConvexShape;
  class Mesh;
  struct ConvexShapeInstance;

  typedef std::shared_ptr<ConvexShape> ConvexShapePtr;
  typedef std::vector<ConvexShapePtr> ConvexShapePtrArray;

  /** The primitive a convex shape was built from. */
  enum class ConvexShapeType : uint8
  {
    Box = 0, //!< Oriented box, half extents in local space.
    Sphere,  //!< Sphere around its center.
    Capsule, //!< Capsule along the local Y axis.
    Hull,    //!< Convex hull of a point cloud, usually a mesh.
    Triangle //!< Single triangle, the element of a mesh collider. Flat: it has no volume.
  };

  /**
   * A convex collision shape in its own local space.
   *
   * Shapes are immutable once built and are shared through ConvexShapePtr, so a body and the
   * collision queries that test against it never copy geometry. Placement lives in
   * ConvexShapeInstance, which pairs a shape with the world transform it occupies.
   *
   * Every query in the module works on the support mapping, Support(), which is why the four
   * shape kinds need no kind specific intersection code.
   */
  class TK_API ConvexShape
  {
   public:
    ConvexShape() = default;

    /**
     * Box.
     * @param halfExtents Half size along the local axes.
     * @param center Center of the box in local space. Lets a shape cover an off center
     *               bounding box without moving the body origin.
     */
    static ConvexShapePtr MakeBox(const Vec3& halfExtents, const Vec3& center = Vec3(0.0f));

    /** Box that exactly covers the given local space bounding box. */
    static ConvexShapePtr MakeBoxFromBounds(const BoundingBox& localBounds);

    /** Sphere. */
    static ConvexShapePtr MakeSphere(float radius, const Vec3& center = Vec3(0.0f));

    /**
     * Capsule along the local Y axis.
     * @param radius Radius of the caps and of the cylinder.
     * @param height Total height including both caps. Clamped to at least two radii.
     * @param center Center of the capsule's center segment in local space.
     */
    static ConvexShapePtr MakeCapsule(float radius, float height, const Vec3& center = Vec3(0.0f));

    /** Convex hull of a point cloud. Falls back to the cloud's bounding box when it is degenerate. */
    static ConvexShapePtr MakeHull(const Vec3Array& points);

    /**
     * Triangle. Returned by value rather than shared: a mesh collider makes one per triangle a query
     * reaches, and a value keeps that free of allocations.
     */
    static ConvexShape MakeTriangle(const Vec3& p0, const Vec3& p1, const Vec3& p2);

    /** Convex hull of a mesh, in mesh local space. Uses the mesh bounding box when it has no CPU vertices. */
    static ConvexShapePtr MakeHullFromMesh(const Mesh* mesh);

    /**
     * Support mapping of the shape.
     * @param direction Direction in shape local space. Does not need to be normalized.
     * @return The point of the shape that is farthest along the direction.
     */
    Vec3 Support(const Vec3& direction) const;

    /** Local space bounding box of the shape. */
    const BoundingBox& GetBounds() const { return m_bounds; }

    /** Volume of the shape, used by hosts to sanity check a generated shape. */
    float GetVolume() const;

    ConvexShapeType GetType() const { return m_type; }

    /** False for a shape that can not be tested, a NaN or a zero sized primitive. */
    bool IsValid() const;

    // Primitive accessors. Only the ones that belong to the shape type carry a value.

    /** Half extents of a box shape. */
    const Vec3& GetHalfExtents() const { return m_halfExtents; }

    /** Radius of a sphere or a capsule. */
    float GetRadius() const { return m_radius; }

    /** Total height of a capsule, both caps included. */
    float GetHeight() const { return 2.0f * (m_halfHeight + m_radius); }

    /** Center offset of a primitive shape, in local space. */
    const Vec3& GetCenter() const { return m_center; }

    /** Hull vertices for a hull shape. */
    const Vec3Array& GetHullPoints() const { return m_hullPoints; }

    /** Corners of a triangle shape. */
    const Vec3* GetTrianglePoints() const { return m_triangle; }

    /**
     * Line segments that outline the shape, for debug drawing.
     *
     * Every pair of points is one segment, in shape local space, so the result draws with DrawType::Line
     * after the caller moves it into world space. What is outlined is the shape the solver tests: a box
     * gives its twelve edges, a sphere three great circles, a capsule its two rings, four side lines and
     * the arcs of both caps, and a hull the edges of its faces.
     * @param segments Output, cleared and filled.
     * @param circleSegments Segments per full circle of a sphere or a capsule.
     */
    void GetWireframe(Vec3Array& segments, int circleSegments = 32) const;

   private:
    /** A snapshot restores a shape member by member, so a replay tests the very same shape. */
    friend class PhysicsSnapshot;

    void UpdateBounds();

   private:
    ConvexShapeType m_type = ConvexShapeType::Box;
    Vec3 m_halfExtents     = Vec3(0.5f);
    Vec3 m_center          = Vec3(0.0f);
    float m_radius         = 0.5f;
    float m_halfHeight     = 0.5f; //!< Half length of a capsule's center segment.
    Vec3Array m_hullPoints;
    Vec3 m_triangle[3] = {Vec3(0.0f), Vec3(0.0f), Vec3(0.0f)}; //!< Corners of a triangle shape.
    BoundingBox m_bounds;
  };

  /**
   * A convex shape placed in world space.
   *
   * The transform may carry rotation and translation, and a scale is supported as well: the
   * support direction is pulled back with the transpose of the linear part, which is exact for
   * any affine transform.
   */
  struct TK_API ConvexShapeInstance
  {
    const ConvexShape* shape = nullptr;
    Mat4 transform           = Mat4(1.0f);

    /** Support mapping in world space. */
    Vec3 Support(const Vec3& worldDirection) const;

    /** World space bounding box of the placed shape. */
    BoundingBox GetWorldBounds() const;

    /** True when the instance has a valid shape and a finite transform. */
    bool IsValid() const;
  };

} // namespace ToolKit
