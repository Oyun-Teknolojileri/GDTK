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

} // namespace ToolKit
