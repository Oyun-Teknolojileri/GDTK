/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "PhysicsBodyComponent.h"

#include "AABBOverrideComponent.h"
#include "Entity.h"
#include "Mesh.h"
#include "MeshComponent.h"

#include <cmath>

#include <DebugNew.h>

namespace ToolKit
{

  TKDefineClass(PhysicsBodyComponent, Component);

  namespace
  {
    /** Default box size of a body without geometry, in world units. */
    const Vec3 DefaultBodySize           = Vec3(1.0f);

    /** Default capsule height, a human sized body. */
    constexpr float DefaultCapsuleHeight = 1.8f;

    constexpr float DefaultCapsuleRadius = 0.35f;

    /** Drag range and step of the radius and height in the editor, in world units. The lower end of the
        radius stays above zero because a zero radius shape is not testable. */
    constexpr float MinDragRadius        = 0.001f;
    constexpr float MaxDragExtent        = 1000.0f;
    constexpr float DragExtentStep       = 0.01f;
  } // namespace

  PhysicsBodyComponent::PhysicsBodyComponent() {}

  PhysicsBodyComponent::~PhysicsBodyComponent() {}

  ComponentPtr PhysicsBodyComponent::Copy(EntityPtr ntt)
  {
    PhysicsBodyComponentPtr copy = MakeNewPtr<PhysicsBodyComponent>();
    copy->m_entity               = ntt;
    copy->m_localData            = m_localData;
    copy->InvalidateShape();
    return copy;
  }

  void PhysicsBodyComponent::Init(bool flushClientSideArray) { InvalidateShape(); }

  void PhysicsBodyComponent::InvalidateSpatialCaches()
  {
    Super::InvalidateSpatialCaches();
    InvalidateShape();
  }

  void PhysicsBodyComponent::InvalidateShape()
  {
    m_shape           = nullptr;
    m_shapeDirty      = true;
    m_debugLinesDirty = true;
  }

  void PhysicsBodyComponent::AppendDebugLines(Vec3Array& segments) const
  {
    ConvexShapePtr shape = GetCollisionShape();
    if (shape == nullptr)
    {
      return;
    }

    if (m_debugLinesDirty)
    {
      shape->GetWireframe(m_debugLines);
      m_debugLinesDirty = false;
    }

    const Mat4 world = GetWorldTransform();
    segments.reserve(segments.size() + m_debugLines.size());
    for (const Vec3& point : m_debugLines)
    {
      segments.push_back(Vec3(world * Vec4(point, 1.0f)));
    }
  }

  void PhysicsBodyComponent::SetMotion(PhysicsMotion motion)
  {
    ParamMotion().GetVar<MultiChoiceVariant>().SetEnum(motion);
  }

  void PhysicsBodyComponent::SetShapeType(PhysicsShapeType type)
  {
    ParamShape().GetVar<MultiChoiceVariant>().SetEnum(type);
    InvalidateShape();
  }

  ConvexShapePtr PhysicsBodyComponent::GetCollisionShape() const
  {
    if (!m_shapeDirty && m_shape != nullptr)
    {
      return m_shape;
    }

    m_shapeDirty = false;
    m_shape      = BuildShape();
    return m_shape;
  }

  TriangleBvhPtr PhysicsBodyComponent::GetCollisionMesh() const
  {
    if (GetShapeVal().GetEnum<PhysicsShapeType>() != PhysicsShapeType::Mesh)
    {
      return nullptr;
    }

    EntityPtr owner = OwnerEntity();
    if (owner == nullptr)
    {
      return nullptr;
    }

    MeshComponent* meshComp = owner->GetComponentFast<MeshComponent>();
    if (meshComp == nullptr || meshComp->GetMeshVal() == nullptr)
    {
      return nullptr;
    }

    // The mesh builds the tree once and caches it, so this is a lookup after the first call.
    return meshComp->GetMeshVal()->GetTriangleBvh();
  }

  Mat4 PhysicsBodyComponent::GetWorldTransform() const
  {
    EntityPtr owner = OwnerEntity();
    if (owner == nullptr || owner->m_node == nullptr)
    {
      return Mat4(1.0f);
    }

    return owner->m_node->GetTransform(TransformationSpace::TS_WORLD);
  }

  ConvexShapePtr PhysicsBodyComponent::BuildShape() const
  {
    const PhysicsShapeType shapeType = GetShapeVal().GetEnum<PhysicsShapeType>();
    const Vec3 offset                = GetPositionOffsetVal();

    switch (shapeType)
    {
      case PhysicsShapeType::Box:
        return ConvexShape::MakeBox(glm::max(GetSizeVal(), Vec3(1e-3f)) * 0.5f, offset);

      case PhysicsShapeType::Sphere:
        return ConvexShape::MakeSphere(GetRadiusVal(), offset);

      case PhysicsShapeType::Capsule:
        return ConvexShape::MakeCapsule(GetRadiusVal(), GetHeightVal(), offset);

      case PhysicsShapeType::MeshHull:
      {
        EntityPtr owner = OwnerEntity();
        if (owner == nullptr)
        {
          return nullptr;
        }

        MeshPtr mesh = nullptr;
        if (MeshComponent* meshComp = owner->GetComponentFast<MeshComponent>())
        {
          mesh = meshComp->GetMeshVal();
        }

        if (mesh == nullptr)
        {
          // Without geometry a hull has nothing to wrap, fall back to the bounds so the body is
          // still a body.
          return ConvexShape::MakeBoxFromBounds(
              BoundingBox(offset - GetSizeVal() * 0.5f, offset + GetSizeVal() * 0.5f));
        }

        ConvexShapePtr hull = ConvexShape::MakeHullFromMesh(mesh.get());
        if (hull == nullptr || offset == ZERO)
        {
          return hull;
        }

        // Shift the hull so the offset parameter works for every shape type.
        Vec3Array points = hull->GetHullPoints();
        for (Vec3& point : points)
        {
          point += offset;
        }

        return ConvexShape::MakeHull(points);
      }

      // A mesh collider is tested by its triangles (GetCollisionMesh). Its convex shape is the bounds
      // box: what the debug draw outlines, and what collides when the mesh has no client side triangles.
      case PhysicsShapeType::Mesh:
      case PhysicsShapeType::Bounds:
      default:
        break;
    }

    // Bounds: a box that covers the owner's own bounding box, so a mesh or a primitive is
    // collidable without any manual sizing.
    EntityPtr owner = OwnerEntity();
    if (owner == nullptr)
    {
      return ConvexShape::MakeBoxFromBounds(BoundingBox(offset - GetSizeVal() * 0.5f, offset + GetSizeVal() * 0.5f));
    }

    BoundingBox bounds = owner->GetBoundingBox(false);
    if (!bounds.IsValid())
    {
      bounds = BoundingBox(offset - GetSizeVal() * 0.5f, offset + GetSizeVal() * 0.5f);
    }

    bounds.min += offset;
    bounds.max += offset;
    return ConvexShape::MakeBoxFromBounds(bounds);
  }

  void PhysicsBodyComponent::ParameterConstructor()
  {
    Super::ParameterConstructor();

    MultiChoiceVariant motion = {
        {CreateMultiChoiceParameter("Static", (int) PhysicsMotion::Static),
         CreateMultiChoiceParameter("Kinematic", (int) PhysicsMotion::Kinematic)},
        0
    };
    Motion_Define(motion, PhysicsBodyCompCategory.Name, PhysicsBodyCompCategory.Priority, true, true);

    MultiChoiceVariant shape = {
        {CreateMultiChoiceParameter("Bounds", (int) PhysicsShapeType::Bounds),
         CreateMultiChoiceParameter("Box", (int) PhysicsShapeType::Box),
         CreateMultiChoiceParameter("Sphere", (int) PhysicsShapeType::Sphere),
         CreateMultiChoiceParameter("Capsule", (int) PhysicsShapeType::Capsule),
         CreateMultiChoiceParameter("Mesh Hull", (int) PhysicsShapeType::MeshHull),
         CreateMultiChoiceParameter("Mesh", (int) PhysicsShapeType::Mesh)},
        0
    };
    Shape_Define(shape, PhysicsBodyCompCategory.Name, PhysicsBodyCompCategory.Priority, true, true);

    Size_Define(DefaultBodySize, PhysicsBodyCompCategory.Name, PhysicsBodyCompCategory.Priority, true, true);
    Radius_Define(DefaultCapsuleRadius,
                  PhysicsBodyCompCategory.Name,
                  PhysicsBodyCompCategory.Priority,
                  true,
                  true,
                  {false, true, MinDragRadius, MaxDragExtent, DragExtentStep});
    Height_Define(DefaultCapsuleHeight,
                  PhysicsBodyCompCategory.Name,
                  PhysicsBodyCompCategory.Priority,
                  true,
                  true,
                  {false, true, 0.0f, MaxDragExtent, DragExtentStep});
    PositionOffset_Define(ZERO, PhysicsBodyCompCategory.Name, PhysicsBodyCompCategory.Priority, true, true);
    Enabled_Define(true, PhysicsBodyCompCategory.Name, PhysicsBodyCompCategory.Priority, true, true);
  }

  void PhysicsBodyComponent::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    auto invalidateFn = [this](Value& oldVal, Value& newVal) -> void { InvalidateShape(); };
    ParamMotion().m_onValueChangedFn.push_back(invalidateFn);
    ParamShape().m_onValueChangedFn.push_back(invalidateFn);
    ParamSize().m_onValueChangedFn.push_back(invalidateFn);
    ParamRadius().m_onValueChangedFn.push_back(invalidateFn);
    ParamHeight().m_onValueChangedFn.push_back(invalidateFn);
    ParamPositionOffset().m_onValueChangedFn.push_back(invalidateFn);
  }

  XmlNode* PhysicsBodyComponent::SerializeImp(XmlDocument* doc, XmlNode* parent) const
  {
    XmlNode* root = Super::SerializeImp(doc, parent);
    if (!m_serializableComponent)
    {
      return root;
    }

    return CreateXmlNode(doc, StaticClass()->Name, root);
  }

} // namespace ToolKit
