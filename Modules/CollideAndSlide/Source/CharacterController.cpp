/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "CharacterController.h"

#include "MathUtil.h"
#include "Scene.h"

#include <cmath>

#include <DebugNew.h>

namespace ToolKit
{

  CharacterController::CharacterController() {}

  CharacterController::~CharacterController() {}

  void CharacterController::Init(const ConvexShapePtr& shape, Scene* scene)
  {
    m_shape            = shape;
    m_scene            = scene;
    m_position         = Vec3(0.0f);
    m_velocity         = Vec3(0.0f);
    m_grounded         = false;
    m_groundNormal     = Vec3(0.0f);
    m_groundEntity     = nullptr;
    m_orientation      = Mat4(1.0f);
    m_lastDisplacement = Vec3(0.0f);
  }

  void CharacterController::Release()
  {
    m_velocity         = Vec3(0.0f);
    m_grounded         = false;
    m_groundNormal     = Vec3(0.0f);
    m_groundEntity     = nullptr;
    m_lastDisplacement = Vec3(0.0f);
    m_scene            = nullptr;
  }

  void CharacterController::AddIgnoreId(ObjectId id)
  {
    if (!contains(m_ignoreIds, id))
    {
      m_ignoreIds.push_back(id);
    }
  }

  void CharacterController::SetPosition(const Vec3& position)
  {
    m_position     = position;
    m_grounded     = false;
    m_groundNormal = Vec3(0.0f);
    m_groundEntity = nullptr;
  }

  void CharacterController::SetPlanarVelocity(const Vec3& velocity)
  {
    const Vec3 up        = glm::length(m_settings.upAxis) > 1e-5f ? glm::normalize(m_settings.upAxis) : Y_AXIS;
    const float vertical = glm::dot(m_velocity, up);

    Vec3 planar          = velocity - up * glm::dot(velocity, up);
    m_velocity           = planar + up * vertical;
  }

  Vec3 CharacterController::GetPlanarVelocity() const
  {
    const Vec3 up = glm::length(m_settings.upAxis) > 1e-5f ? glm::normalize(m_settings.upAxis) : Y_AXIS;
    return m_velocity - up * glm::dot(m_velocity, up);
  }

  void CharacterController::Jump(float speed)
  {
    const Vec3 up     = glm::length(m_settings.upAxis) > 1e-5f ? glm::normalize(m_settings.upAxis) : Y_AXIS;

    // Replace the vertical speed so a jump from a fall always leaves with the same impulse.
    const Vec3 planar = GetPlanarVelocity();
    m_velocity        = planar + up * speed;
    m_grounded        = false;
  }

  bool CharacterController::IsStuck(float threshold) const { return glm::length(m_lastDisplacement) <= threshold; }

  CollideAndSlideResult CharacterController::RunMove(const Vec3& displacement)
  {
    CollideAndSlideResult result;
    result.position = m_position;

    if (m_shape == nullptr || m_scene == nullptr)
    {
      // Nothing to collide against, but the move still has to happen.
      m_position          += displacement;
      m_lastDisplacement   = displacement;
      result.position      = m_position;
      result.displacement  = displacement;
      return result;
    }

    CollideAndSlideMove move;
    move.shape         = m_shape.get();
    move.orientation   = m_orientation;
    move.position      = m_position;
    move.displacement  = displacement;

    result             = CollideAndSlide::Move(move, m_scene, m_settings, m_ignoreIds);

    m_lastDisplacement = result.displacement;
    m_position         = result.position;
    m_grounded         = result.grounded;
    m_groundNormal     = result.groundNormal;
    m_groundEntity     = result.groundEntity;

    return result;
  }

  CollideAndSlideResult CharacterController::MoveBy(const Vec3& displacement)
  {
    // A scripted move (a dash, root motion) does not come from the velocity, so the velocity is
    // left alone here. Whatever the move ran into is reported back for the caller to react to.
    return RunMove(displacement);
  }

  CollideAndSlideResult CharacterController::Update(float deltaTime)
  {
    if (deltaTime <= 0.0f)
    {
      CollideAndSlideResult empty;
      empty.position = m_position;
      return empty;
    }

    const Vec3 up             = glm::length(m_settings.upAxis) > 1e-5f ? glm::normalize(m_settings.upAxis) : Y_AXIS;
    const float verticalSpeed = glm::dot(m_velocity, up);

    // Gravity only pulls a body that is not resting on a walkable surface. A body on a slope
    // steeper than the slope limit is not grounded, so it accelerates down the slope, and the
    // slide loop turns that into the classic slide down an incline.
    if (m_gravityEnabled && (!m_grounded || verticalSpeed > 0.0f))
    {
      m_velocity -= up * (m_gravity * deltaTime);
    }

    const CollideAndSlideResult result = RunMove(m_velocity * deltaTime);

    // The velocity becomes what the move actually did. A wall takes the blocked component, a
    // slide keeps the tangential one, and a resting body loses its vertical speed instead of
    // accumulating it. A step is the exception: the body was placed on a ledge, so its gain is a
    // correction and not speed, and turning it into velocity would launch the character.
    if (!result.stepped)
    {
      m_velocity = result.displacement / deltaTime;
    }

    return result;
  }

} // namespace ToolKit
