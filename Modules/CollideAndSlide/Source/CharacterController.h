/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file CharacterController.h Header for the kinematic character controller.
 *
 * The controller is the stateful layer on top of CollideAndSlide: it owns a convex body, a
 * velocity and gravity, and turns a per frame update into a swept, sliding move. A character
 * walks on walkable surfaces, slides down the ones that are too steep, steps over small ledges
 * and stops at walls, without any rigid body simulation.
 */

#include "CollideAndSlide.h"

namespace ToolKit
{

  class Scene;
  class Entity;

  /**
   * Kinematic character controller.
   *
   * Usage is one call per frame:
   * @code
   * controller.SetPlanarVelocity(desiredVelocity);
   * if (jumpPressed) controller.Jump(6.0f);
   * controller.Update(deltaTime);
   * entity->m_node->SetTranslation(controller.GetPosition(), TS_WORLD);
   * @endcode
   *
   * The velocity the controller ends up with is the one that actually happened: a wall takes the
   * blocked component away, a slide keeps the tangential one, and a resting body has no vertical
   * speed. That is what makes the controller stable without any damping.
   */
  class TK_API CharacterController
  {
   public:
    CharacterController();
    virtual ~CharacterController();

    /**
     * Sets up the controller.
     * @param shape Convex shape of the body, in its own local space.
     * @param scene Scene whose physics bodies block the character. May be set later.
     */
    void Init(const ConvexShapePtr& shape, Scene* scene);

    /** Releases the controller state, keeping the shape and the scene. */
    void Release();

    void SetScene(Scene* scene) { m_scene = scene; }

    Scene* GetScene() const { return m_scene; }

    void SetShape(const ConvexShapePtr& shape) { m_shape = shape; }

    ConvexShapePtr GetShape() const { return m_shape; }

    void SetSettings(const CollideAndSlideSettings& settings) { m_settings = settings; }

    const CollideAndSlideSettings& GetSettings() const { return m_settings; }

    /** Entities the controller ignores, its own body included. */
    void SetIgnoreIds(const IDArray& ids) { m_ignoreIds = ids; }

    void AddIgnoreId(ObjectId id);

    /** Rotation of the body in world space, identity for a capsule. */
    void SetOrientation(const Quaternion& orientation) { m_orientation = glm::mat4_cast(orientation); }

    Mat4 GetOrientation() const { return m_orientation; }

    /** Places the body without sweeping. Use it for a spawn or a teleport. */
    void SetPosition(const Vec3& position);

    Vec3 GetPosition() const { return m_position; }

    void SetVelocity(const Vec3& velocity) { m_velocity = velocity; }

    const Vec3& GetVelocity() const { return m_velocity; }

    /** Replaces the horizontal velocity and keeps the vertical one. */
    void SetPlanarVelocity(const Vec3& velocity);

    /** Horizontal part of the velocity, in world space. */
    Vec3 GetPlanarVelocity() const;

    /** Adds an upward impulse and leaves the ground. */
    void Jump(float speed);

    /** Acceleration applied along the down axis while the body is not on the ground. */
    void SetGravity(float gravity) { m_gravity = gravity; }

    float GetGravity() const { return m_gravity; }

    void SetGravityEnabled(bool enabled) { m_gravityEnabled = enabled; }

    bool IsGravityEnabled() const { return m_gravityEnabled; }

    /**
     * Applies gravity, integrates the velocity and resolves collisions.
     * @param deltaTime Frame time in seconds.
     * @return What the move ran into, including the resolved position and the ground state.
     */
    CollideAndSlideResult Update(float deltaTime);

    /** Moves the body by an explicit displacement, e.g. a scripted dash or root motion. */
    CollideAndSlideResult MoveBy(const Vec3& displacement);

    bool IsGrounded() const { return m_grounded; }

    Vec3 GetGroundNormal() const { return m_groundNormal; }

    Entity* GetGroundEntity() const { return m_groundEntity; }

    /** Displacement of the last move, in world space. */
    Vec3 GetLastDisplacement() const { return m_lastDisplacement; }

    /** True when the body moved less than the given distance in the last update. */
    bool IsStuck(float threshold = 1e-3f) const;

   private:
    CollideAndSlideResult RunMove(const Vec3& displacement);

   private:
    Scene* m_scene         = nullptr;
    ConvexShapePtr m_shape = nullptr;
    CollideAndSlideSettings m_settings;
    IDArray m_ignoreIds;

    Mat4 m_orientation      = Mat4(1.0f);
    Vec3 m_position         = Vec3(0.0f);
    Vec3 m_velocity         = Vec3(0.0f);
    Vec3 m_lastDisplacement = Vec3(0.0f);

    Vec3 m_groundNormal     = Vec3(0.0f);
    Entity* m_groundEntity  = nullptr;
    bool m_grounded         = false;

    float m_gravity         = 9.81f;
    bool m_gravityEnabled   = true;
  };

} // namespace ToolKit
