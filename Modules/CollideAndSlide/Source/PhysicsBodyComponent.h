/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file PhysicsBodyComponent.h Header for the physics body marker component.
 *
 * The component turns an entity into a collision body of the collide and slide module: it says
 * whether the entity is a static obstacle or a kinematic body that something else moves, and it
 * owns the shape the solver tests against. The shape is derived from the entity bounds, from the
 * convex hull of its mesh or from the mesh triangles themselves, so a level is marked for collision
 * by adding the component and nothing else.
 */

#include "Component.h"
#include "ConvexShape.h"

namespace ToolKit
{

  typedef std::shared_ptr<class PhysicsBodyComponent> PhysicsBodyComponentPtr;
  typedef std::vector<PhysicsBodyComponentPtr> PhysicsBodyComponentPtrArray;

  static VariantCategory PhysicsBodyCompCategory {"Physics Body Component", 90};

  /** How a body is moved. */
  enum class PhysicsMotion : uint8
  {
    Static = 0, //!< Never moves; blocks kinematic bodies.
    Kinematic   //!< Moved by code through CollideAndSlide / CharacterController.
  };

  /** The convex shape a body collides with. */
  enum class PhysicsShapeType : uint8
  {
    Bounds = 0, //!< Box that covers the owner's local bounding box. The safe default.
    Box,        //!< Box centered on PositionOffset with Size as its full extents.
    Sphere,     //!< Sphere at PositionOffset with Radius.
    Capsule,    //!< Capsule along the local Y axis, Radius and Height.
    MeshHull,   //!< Convex hull of the owner's mesh vertices.
    /**
     * The owner's mesh triangles, concave parts included. Queried through the mesh's TriangleBvh, so
     * only the triangles a move reaches are tested. An obstacle shape: it is what a level, a stair or
     * an arch should be, never the shape of a mover. Size, Radius, Height and PositionOffset do not
     * apply. Without client side triangles the body falls back to Bounds.
     */
    Mesh
  };

  /**
   * Marks an entity as a collision body of the collide and slide module.
   *
   * A body is either static, which is what a level, a pillar or a step is, or kinematic, which
   * is what a character controller drives. Only kinematic bodies are moved by the module: the
   * solver treats every body it does not move as an obstacle, so a static level needs no
   * simulation at all.
   */
  class TK_API PhysicsBodyComponent : public Component
  {
   public:
    TKDeclareClass(PhysicsBodyComponent, Component);

    PhysicsBodyComponent();
    virtual ~PhysicsBodyComponent();

    /**
     * Creates a copy of the component for another entity.
     * @param ntt Parent Entity of the component.
     */
    ComponentPtr Copy(EntityPtr ntt) override;

    void Init(bool flushClientSideArray);

    /** Owner entity moved, so the cached shape placement is stale. */
    void InvalidateSpatialCaches() override;

    /**
     * The convex shape of the body, in the owner entity's local space.
     *
     * The shape is built on demand and cached until the component parameters or the owner's
     * mesh change. Do not free it: the body owns it.
     * @return The shape, or null when the body has nothing to collide with.
     */
    ConvexShapePtr GetCollisionShape() const;

    /**
     * The triangle tree of the owner's mesh when the shape type is Mesh, in the owner's local space.
     * The tree is owned by the mesh and shared by every body that uses the same mesh.
     * @return The tree, or null for any other shape type and for a mesh without client side triangles.
     */
    TriangleBvhPtr GetCollisionMesh() const;

    /** World transform of the shape, i.e. the owner entity's world transform. */
    Mat4 GetWorldTransform() const;

    /** True when the body is enabled and has a usable shape. */
    bool IsCollidable() const { return GetEnabledVal() && GetCollisionShape() != nullptr; }

    /** Sets how the body is moved. */
    void SetMotion(PhysicsMotion motion);

    /** Sets the shape kind, which invalidates the cached shape. */
    void SetShapeType(PhysicsShapeType type);

    bool IsStatic() const { return GetMotionVal().GetEnum<PhysicsMotion>() == PhysicsMotion::Static; }

    bool IsKinematic() const { return GetMotionVal().GetEnum<PhysicsMotion>() == PhysicsMotion::Kinematic; }

    /** Drops the cached shape so the next query rebuilds it. */
    void InvalidateShape();

    /**
     * Appends the outline of the collision shape, in world space, for debug drawing.
     *
     * Every pair of points is one segment (DrawType::Line). The outline is the shape the solver tests,
     * placed with the same world transform, so a scaled or rotated body is drawn the way it collides.
     * The local outline is cached with the shape; only the transform runs per call.
     * @param segments Output, appended to so the outlines of several bodies can share one line batch.
     */
    void AppendDebugLines(Vec3Array& segments) const;

   protected:
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;
    XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;

   private:
    ConvexShapePtr BuildShape() const;

   private:
    TKDeclareParam(MultiChoiceVariant, Motion);
    TKDeclareParam(MultiChoiceVariant, Shape);
    TKDeclareParam(Vec3, Size);
    TKDeclareParam(float, Radius);
    TKDeclareParam(float, Height);
    TKDeclareParam(Vec3, PositionOffset);
    TKDeclareParam(bool, Enabled);

   private:
    /** Shape cache. Mutable because querying a body is a const operation that builds it once. */
    mutable ConvexShapePtr m_shape;
    mutable bool m_shapeDirty = true;

    /** Local space outline of m_shape, built on the first debug draw after the shape changes. */
    mutable Vec3Array m_debugLines;
    mutable bool m_debugLinesDirty = true;
  };

} // namespace ToolKit
