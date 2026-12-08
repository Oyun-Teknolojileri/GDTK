/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ConvexShape.h"

#include "ConvexHull.h"
#include "MathUtil.h"
#include "Mesh.h"

#include <algorithm>
#include <cmath>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** Shapes with a smaller extent than this are rejected as unusable. */
    constexpr float MinShapeExtent = 1e-5f;

    /** Returns a unit direction, or the given fallback when the input has no length. */
    Vec3 SafeDirection(const Vec3& direction, const Vec3& fallback)
    {
      const float length = glm::length(direction);
      if (length < 1e-8f || !std::isfinite(length))
      {
        return fallback;
      }

      return direction / length;
    }
  } // namespace

  ConvexShapePtr ConvexShape::MakeBox(const Vec3& halfExtents, const Vec3& center)
  {
    ConvexShapePtr shape = std::make_shared<ConvexShape>();
    shape->m_type        = ConvexShapeType::Box;
    shape->m_halfExtents = glm::max(glm::abs(halfExtents), Vec3(MinShapeExtent));
    shape->m_center      = center;
    shape->UpdateBounds();
    return shape;
  }

  ConvexShapePtr ConvexShape::MakeBoxFromBounds(const BoundingBox& localBounds)
  {
    if (!localBounds.IsValid())
    {
      return MakeBox(Vec3(0.5f));
    }

    const Vec3 halfExtents = (localBounds.max - localBounds.min) * 0.5f;
    return MakeBox(halfExtents, localBounds.GetCenter());
  }

  ConvexShapePtr ConvexShape::MakeSphere(float radius, const Vec3& center)
  {
    ConvexShapePtr shape = std::make_shared<ConvexShape>();
    shape->m_type        = ConvexShapeType::Sphere;
    shape->m_radius      = glm::max(std::abs(radius), MinShapeExtent);
    shape->m_halfHeight  = 0.0f;
    shape->m_center      = center;
    shape->UpdateBounds();
    return shape;
  }

  ConvexShapePtr ConvexShape::MakeCapsule(float radius, float height, const Vec3& center)
  {
    ConvexShapePtr shape = std::make_shared<ConvexShape>();
    shape->m_type        = ConvexShapeType::Capsule;
    shape->m_radius      = glm::max(std::abs(radius), MinShapeExtent);
    shape->m_halfHeight  = glm::max(0.0f, std::abs(height) * 0.5f - shape->m_radius);
    shape->m_center      = center;
    shape->UpdateBounds();
    return shape;
  }

  ConvexShapePtr ConvexShape::MakeHull(const Vec3Array& points)
  {
    ConvexShapePtr shape = std::make_shared<ConvexShape>();
    shape->m_type        = ConvexShapeType::Hull;

    Vec3Array hullPoints;
    const bool closedHull = ComputeConvexHull(points, hullPoints, 1e-4f);

    if (!closedHull || hullPoints.size() < 4)
    {
      // A point, a line or a plane can not be a volume, use its bounds instead so the shape
      // still answers a support query.
      BoundingBox bounds;
      for (const Vec3& point : points)
      {
        bounds.UpdateBoundary(point);
      }

      if (!bounds.IsValid())
      {
        bounds = BoundingBox(Vec3(-0.5f), Vec3(0.5f));
      }

      return MakeBoxFromBounds(bounds);
    }

    shape->m_hullPoints = std::move(hullPoints);
    shape->UpdateBounds();
    return shape;
  }

  ConvexShape ConvexShape::MakeTriangle(const Vec3& p0, const Vec3& p1, const Vec3& p2)
  {
    ConvexShape shape;
    shape.m_type        = ConvexShapeType::Triangle;
    shape.m_triangle[0] = p0;
    shape.m_triangle[1] = p1;
    shape.m_triangle[2] = p2;
    shape.m_center      = (p0 + p1 + p2) * (1.0f / 3.0f);
    shape.UpdateBounds();
    return shape;
  }

  ConvexShapePtr ConvexShape::MakeHullFromMesh(const Mesh* mesh)
  {
    Vec3Array points;
    GetMeshPoints(mesh, points);
    return MakeHull(points);
  }

  Vec3 ConvexShape::Support(const Vec3& direction) const
  {
    switch (m_type)
    {
      case ConvexShapeType::Box:
      {
        const Vec3 dir = SafeDirection(direction, Y_AXIS);
        return m_center + Vec3(dir.x >= 0.0f ? m_halfExtents.x : -m_halfExtents.x,
                               dir.y >= 0.0f ? m_halfExtents.y : -m_halfExtents.y,
                               dir.z >= 0.0f ? m_halfExtents.z : -m_halfExtents.z);
      }
      case ConvexShapeType::Sphere:
        return m_center + SafeDirection(direction, Y_AXIS) * m_radius;
      case ConvexShapeType::Capsule:
      {
        const Vec3 dir        = SafeDirection(direction, Y_AXIS);
        const float capOffset = dir.y >= 0.0f ? m_halfHeight : -m_halfHeight;
        return m_center + Vec3(0.0f, capOffset, 0.0f) + dir * m_radius;
      }
      case ConvexShapeType::Triangle:
      {
        const float d0 = glm::dot(m_triangle[0], direction);
        const float d1 = glm::dot(m_triangle[1], direction);
        const float d2 = glm::dot(m_triangle[2], direction);
        if (d0 >= d1 && d0 >= d2)
        {
          return m_triangle[0];
        }
        return d1 >= d2 ? m_triangle[1] : m_triangle[2];
      }
      case ConvexShapeType::Hull:
      {
        if (m_hullPoints.empty())
        {
          return m_center;
        }

        float best    = -TK_FLT_MAX;
        Vec3 farthest = m_hullPoints[0];
        for (const Vec3& point : m_hullPoints)
        {
          const float projection = glm::dot(point, direction);
          if (projection > best)
          {
            best     = projection;
            farthest = point;
          }
        }

        return farthest;
      }
      default:
        break;
    }

    return m_center;
  }

  float ConvexShape::GetVolume() const
  {
    switch (m_type)
    {
      case ConvexShapeType::Box:
        return 8.0f * m_halfExtents.x * m_halfExtents.y * m_halfExtents.z;
      case ConvexShapeType::Sphere:
        return (4.0f / 3.0f) * glm::pi<float>() * m_radius * m_radius * m_radius;
      case ConvexShapeType::Capsule:
      {
        const float cylinder = glm::pi<float>() * m_radius * m_radius * (2.0f * m_halfHeight);
        const float caps     = (4.0f / 3.0f) * glm::pi<float>() * m_radius * m_radius * m_radius;
        return cylinder + caps;
      }
      case ConvexShapeType::Hull:
        // The hull is not re-measured, its bounding box over-estimates it on purpose.
        return m_bounds.Volume();
      case ConvexShapeType::Triangle:
        return 0.0f;
      default:
        break;
    }

    return 0.0f;
  }

  bool ConvexShape::IsValid() const
  {
    if (!m_bounds.IsValid())
    {
      return false;
    }

    if (m_type == ConvexShapeType::Triangle)
    {
      // A triangle is flat by definition, often along an axis (a floor), so its bounds may have no
      // depth. It is usable as long as it has an area and finite corners.
      const Vec3 normal = glm::cross(m_triangle[1] - m_triangle[0], m_triangle[2] - m_triangle[0]);
      const float area2 = glm::dot(normal, normal);
      return area2 > 0.0f && std::isfinite(area2);
    }

    const Vec3 extent = m_bounds.max - m_bounds.min;
    return extent.x > 0.0f && extent.y > 0.0f && extent.z > 0.0f && std::isfinite(m_bounds.Volume());
  }

  void ConvexShape::UpdateBounds()
  {
    switch (m_type)
    {
      case ConvexShapeType::Box:
        m_bounds = BoundingBox(m_center - m_halfExtents, m_center + m_halfExtents);
        return;
      case ConvexShapeType::Sphere:
        m_bounds = BoundingBox(m_center - Vec3(m_radius), m_center + Vec3(m_radius));
        return;
      case ConvexShapeType::Capsule:
        m_bounds = BoundingBox(m_center + Vec3(-m_radius, -m_halfHeight - m_radius, -m_radius),
                               m_center + Vec3(m_radius, m_halfHeight + m_radius, m_radius));
        return;
      case ConvexShapeType::Hull:
      {
        m_bounds = BoundingBox();
        for (const Vec3& point : m_hullPoints)
        {
          m_bounds.UpdateBoundary(point);
        }
        return;
      }
      case ConvexShapeType::Triangle:
        m_bounds = BoundingBox();
        m_bounds.UpdateBoundary(m_triangle[0]);
        m_bounds.UpdateBoundary(m_triangle[1]);
        m_bounds.UpdateBoundary(m_triangle[2]);
        return;
      default:
        break;
    }
  }

  Vec3 ConvexShapeInstance::Support(const Vec3& worldDirection) const
  {
    if (shape == nullptr)
    {
      return Vec3(0.0f);
    }

    // For an affine transform the farthest local point along a world direction is the farthest
    // point along the direction pulled back with the transposed linear part.
    const Mat3 linear     = Mat3(transform);
    const Vec3 localDir   = glm::transpose(linear) * worldDirection;
    const Vec3 localPoint = shape->Support(localDir);
    return Vec3(transform * Vec4(localPoint, 1.0f));
  }

  BoundingBox ConvexShapeInstance::GetWorldBounds() const
  {
    if (shape == nullptr)
    {
      return BoundingBox();
    }

    BoundingBox bounds = shape->GetBounds();
    TransformAABB(bounds, transform);
    return bounds;
  }

  bool ConvexShapeInstance::IsValid() const
  {
    if (shape == nullptr || !shape->IsValid())
    {
      return false;
    }

    for (int i = 0; i < 4; ++i)
    {
      for (int j = 0; j < 4; ++j)
      {
        if (!std::isfinite(transform[i][j]))
        {
          return false;
        }
      }
    }

    return true;
  }

  namespace
  {
    /** Fewest segments a debug circle is drawn with, so a caller can not ask for a polygon. */
    constexpr int MinWireCircleSegments = 8;

    /**
     * Appends an arc around center, in the plane spanned by the unit axes u and v, as segment pairs.
     * The arc runs from startAngle over sweep radians.
     */
    void AppendArc(Vec3Array& segments,
                   const Vec3& center,
                   const Vec3& u,
                   const Vec3& v,
                   float radius,
                   float startAngle,
                   float sweep,
                   int count)
    {
      Vec3 prev = center + radius * (std::cos(startAngle) * u + std::sin(startAngle) * v);
      for (int i = 1; i <= count; ++i)
      {
        const float angle = startAngle + sweep * float(i) / float(count);
        const Vec3 next   = center + radius * (std::cos(angle) * u + std::sin(angle) * v);
        segments.push_back(prev);
        segments.push_back(next);
        prev = next;
      }
    }
  } // namespace

  void ConvexShape::GetWireframe(Vec3Array& segments, int circleSegments) const
  {
    segments.clear();

    const int full     = glm::max(circleSegments, MinWireCircleSegments);
    const int half     = full / 2;
    const Vec3 xAxis   = Vec3(1.0f, 0.0f, 0.0f);
    const Vec3 yAxis   = Vec3(0.0f, 1.0f, 0.0f);
    const Vec3 zAxis   = Vec3(0.0f, 0.0f, 1.0f);
    const float twoPi  = glm::two_pi<float>();

    switch (m_type)
    {
      case ConvexShapeType::Box:
      {
        const Vec3& e = m_halfExtents;
        for (int axis = 0; axis < 3; ++axis)
        {
          // The four edges parallel to this axis, at every sign combination of the other two.
          const int a = (axis + 1) % 3;
          const int b = (axis + 2) % 3;
          for (int corner = 0; corner < 4; ++corner)
          {
            Vec3 p0 = m_center;
            p0[a]  += (corner & 1) ? e[a] : -e[a];
            p0[b]  += (corner & 2) ? e[b] : -e[b];

            Vec3 p1 = p0;
            p0[axis] -= e[axis];
            p1[axis] += e[axis];
            segments.push_back(p0);
            segments.push_back(p1);
          }
        }
        break;
      }

      case ConvexShapeType::Sphere:
        AppendArc(segments, m_center, xAxis, yAxis, m_radius, 0.0f, twoPi, full);
        AppendArc(segments, m_center, yAxis, zAxis, m_radius, 0.0f, twoPi, full);
        AppendArc(segments, m_center, zAxis, xAxis, m_radius, 0.0f, twoPi, full);
        break;

      case ConvexShapeType::Capsule:
      {
        const Vec3 top    = m_center + yAxis * m_halfHeight;
        const Vec3 bottom = m_center - yAxis * m_halfHeight;

        // Rings where the cylinder meets the caps.
        AppendArc(segments, top, xAxis, zAxis, m_radius, 0.0f, twoPi, full);
        AppendArc(segments, bottom, xAxis, zAxis, m_radius, 0.0f, twoPi, full);

        // Side lines.
        const Vec3 sides[] = {xAxis, -xAxis, zAxis, -zAxis};
        for (const Vec3& side : sides)
        {
          segments.push_back(top + side * m_radius);
          segments.push_back(bottom + side * m_radius);
        }

        // Cap arcs in the XY and ZY planes: the upper half circle over the top ring, the lower one
        // under the bottom ring.
        AppendArc(segments, top, xAxis, yAxis, m_radius, 0.0f, glm::pi<float>(), half);
        AppendArc(segments, top, zAxis, yAxis, m_radius, 0.0f, glm::pi<float>(), half);
        AppendArc(segments, bottom, xAxis, yAxis, m_radius, glm::pi<float>(), glm::pi<float>(), half);
        AppendArc(segments, bottom, zAxis, yAxis, m_radius, glm::pi<float>(), glm::pi<float>(), half);
        break;
      }

      case ConvexShapeType::Hull:
      {
        Vec3Array hullPoints;
        IntArray faces;
        if (!ComputeConvexHull(m_hullPoints, hullPoints, 1e-4f, &faces) || faces.empty())
        {
          // A degenerate hull is tested as its points; outline their bounds so it is still visible.
          ConvexShapePtr box = MakeBoxFromBounds(m_bounds);
          box->GetWireframe(segments, circleSegments);
          break;
        }

        // Every edge is shared by two faces, so keep each one once: the pair is stored low index first.
        std::vector<std::pair<int, int>> edges;
        edges.reserve(faces.size());
        for (size_t f = 0; f + 2 < faces.size(); f += 3)
        {
          for (int k = 0; k < 3; ++k)
          {
            const int i0 = faces[f + k];
            const int i1 = faces[f + (k + 1) % 3];
            edges.emplace_back(glm::min(i0, i1), glm::max(i0, i1));
          }
        }

        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());

        segments.reserve(edges.size() * 2);
        for (const std::pair<int, int>& edge : edges)
        {
          segments.push_back(hullPoints[edge.first]);
          segments.push_back(hullPoints[edge.second]);
        }
        break;
      }

      case ConvexShapeType::Triangle:
        for (int k = 0; k < 3; ++k)
        {
          segments.push_back(m_triangle[k]);
          segments.push_back(m_triangle[(k + 1) % 3]);
        }
        break;

      default:
        break;
    }
  }

} // namespace ToolKit
