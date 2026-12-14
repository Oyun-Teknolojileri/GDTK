/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "CollideAndSlide.h"

#include "ConvexCollision.h"
#include "Entity.h"
#include "MathUtil.h"
#include "PhysicsBodyComponent.h"
#include "PhysicsSnapshot.h"
#include "Scene.h"
#include "TriangleBvh.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** Most triangles recorded between two takes, so a debug view can not grow without bound. */
    constexpr size_t MaxRecordedTriangles = 8192;

    /**
     * Mesh collider triangles the gather handed to the narrow phase, for a debug view. A move can run on another
     * thread than the one that draws, so the state is behind a mutex; it is touched only while recording is on.
     * The triangles are world space edge pairs keyed by entity id, so nothing here holds an engine object.
     */
    struct TriangleRecorder
    {
      /** Read without the lock, so a gather pays nothing more than this load while recording is off. */
      std::atomic<bool> enabled {false};

      std::mutex lock;
      bool gathered = false; //!< A gather ran since the last take, even one that reached no triangle.
      size_t count  = 0;
      std::unordered_map<ObjectId, Vec3Array> current;
      std::unordered_map<ObjectId, Vec3Array> taken;
    };

    TriangleRecorder& GetTriangleRecorder()
    {
      static TriangleRecorder recorder;
      return recorder;
    }

    /** Shortest displacement that is swept. See MinSweepDistance in ConvexCollision.cpp for why it is not the skin. */
    constexpr float MinSweepDistance = 1e-6f;

    /** Earliest contact of one collider sweep. */
    struct SweepHit
    {
      bool hit       = false;
      float fraction = 1.0f;
      Vec3 normal    = Vec3(0.0f);
      Vec3 point     = Vec3(0.0f);
      Entity* entity = nullptr;
    };

    /** Classifies a contact normal against the up axis. */
    enum class SurfaceKind
    {
      Walkable,
      Wall,
      Ceiling
    };

    Vec3 NormalizedUp(const CollideAndSlideSettings& settings)
    {
      const float length = glm::length(settings.upAxis);
      return length > 1e-5f ? settings.upAxis / length : Y_AXIS;
    }

    float SlopeCosine(const CollideAndSlideSettings& settings)
    {
      const float angle = glm::clamp(settings.maxSlopeAngle, 0.0f, 89.0f);
      return glm::cos(glm::radians(angle));
    }

    SurfaceKind Classify(const Vec3& normal, const Vec3& up, float slopeCosine)
    {
      const float alongUp = glm::dot(normal, up);
      if (alongUp >= slopeCosine)
      {
        return SurfaceKind::Walkable;
      }

      if (alongUp <= -slopeCosine)
      {
        return SurfaceKind::Ceiling;
      }

      return SurfaceKind::Wall;
    }

    Mat4 ShapeTransform(const Mat4& orientation, const Vec3& position)
    {
      return glm::translate(Mat4(1.0f), position) * orientation;
    }

    ConvexShapeInstance MakeInstance(const ConvexShape& shape, const Mat4& orientation, const Vec3& position)
    {
      ConvexShapeInstance instance;
      instance.shape     = &shape;
      instance.transform = ShapeTransform(orientation, position);
      return instance;
    }

    /** World bounds of a collider, computed on demand when the gather did not fill them. */
    BoundingBox ColliderBounds(const Collider& collider)
    {
      if (collider.bounds.IsValid())
      {
        return collider.bounds;
      }

      BoundingBox bounds;
      if (collider.Shape() != nullptr)
      {
        ConvexShapeInstance instance;
        instance.shape     = collider.Shape();
        instance.transform = collider.transform;
        bounds             = instance.GetWorldBounds();
      }

      return bounds;
    }

    /** Sweeps the mover against every collider and keeps the earliest contact. */
    SweepHit SweepColliders(const ConvexShape& shape,
                            const Mat4& orientation,
                            const Vec3& position,
                            const Vec3& displacement,
                            const ColliderArray& colliders,
                            float tolerance)
    {
      SweepHit hit;

      if (glm::length(displacement) <= MinSweepDistance)
      {
        return hit;
      }

      const ConvexShapeInstance mover = MakeInstance(shape, orientation, position);
      BoundingBox swept               = mover.GetWorldBounds();
      ConvexShapeInstance movedMover  = mover;
      movedMover.transform            = glm::translate(Mat4(1.0f), displacement) * mover.transform;
      swept.UpdateBoundary(movedMover.GetWorldBounds());

      for (const Collider& collider : colliders)
      {
        if (collider.Shape() == nullptr)
        {
          continue;
        }

        if (BoxBoxIntersection(swept, ColliderBounds(collider)) == IntersectResult::Outside)
        {
          continue;
        }

        ConvexShapeInstance target;
        target.shape                = collider.Shape();
        target.transform            = collider.transform;

        const ConvexCastResult cast = ConvexSweep(mover, displacement, target, tolerance);
        if (cast.hit && cast.fraction < hit.fraction)
        {
          hit.hit      = true;
          hit.fraction = cast.fraction;
          hit.normal   = cast.normal;
          hit.point    = cast.point;
          hit.entity   = collider.entity;
        }
      }

      if (hit.hit && glm::dot(hit.normal, hit.normal) < 0.5f)
      {
        // A degenerate contact normal would make the slide direction useless, back off along
        // the motion instead.
        hit.normal = -glm::normalize(displacement);
      }

      return hit;
    }

    /**
     * Adds a collider per triangle of a mesh body that the world space query bounds reach.
     *
     * The tree is in the entity's local space, so the query box is taken there instead of moving
     * every triangle to world space: the box is pulled back through the inverse world transform and
     * the tree answers with the triangles whose local bounds overlap it. Pulling an axis aligned box
     * through a rotation grows it, which only adds candidates; each one is then checked against the
     * query in world space before it is kept.
     */
    void GatherMeshColliders(const TriangleBvh& bvh,
                             const Mat4& world,
                             Entity* entity,
                             const BoundingBox& bounds,
                             ColliderArray& colliders)
    {
      BoundingBox localQuery = bounds;
      TransformAABB(localQuery, glm::inverse(world));

      UIntArray triangles;
      bvh.TrianglesInBox(localQuery.min, localQuery.max, triangles);
      if (triangles.empty())
      {
        return;
      }

      TriangleRecorder& recorder = GetTriangleRecorder();
      const bool record          = recorder.enabled.load(std::memory_order_relaxed) && entity != nullptr;
      Vec3Array recorded;

      const BvhTriangleArray& source = bvh.Triangles();
      colliders.reserve(colliders.size() + triangles.size());
      for (uint index : triangles)
      {
        const BvhTriangle& tri = source[index];

        const Vec3 p0 = Vec3(world * Vec4(tri.p0, 1.0f));
        const Vec3 p1 = Vec3(world * Vec4(tri.p1, 1.0f));
        const Vec3 p2 = Vec3(world * Vec4(tri.p2, 1.0f));

        BoundingBox worldBounds;
        worldBounds.UpdateBoundary(p0);
        worldBounds.UpdateBoundary(p1);
        worldBounds.UpdateBoundary(p2);
        if (BoxBoxIntersection(bounds, worldBounds) == IntersectResult::Outside)
        {
          continue;
        }

        if (record)
        {
          recorded.insert(recorded.end(), {p0, p1, p1, p2, p2, p0});
        }

        Collider collider;
        collider.triangle    = ConvexShape::MakeTriangle(tri.p0, tri.p1, tri.p2);
        collider.hasTriangle = true;
        collider.transform   = world;
        collider.entity      = entity;
        collider.bounds      = worldBounds;
        colliders.push_back(collider);
      }

      if (!recorded.empty())
      {
        std::lock_guard<std::mutex> guard(recorder.lock);
        const size_t triangleCount = recorded.size() / 6;
        if (recorder.enabled.load(std::memory_order_relaxed) &&
            recorder.count + triangleCount <= MaxRecordedTriangles)
        {
          Vec3Array& target = recorder.current[entity->GetIdVal()];
          target.insert(target.end(), recorded.begin(), recorded.end());
          recorder.count += triangleCount;
        }
      }
    }

    /**
     * Tries to climb a ledge at the given pose.
     *
     * @param outPosition The pose after the step, written only on success.
     * @return True when the mover climbed onto a walkable surface.
     */
    bool TryStepUp(const CollideAndSlideMove& move,
                   const ColliderArray& colliders,
                   const CollideAndSlideSettings& settings,
                   const Vec3& position,
                   const Vec3& remaining,
                   const Vec3& up,
                   float slopeCosine,
                   float skin,
                   Vec3& outPosition)
    {
      const float stepHeight = settings.stepOffset;
      if (stepHeight <= 0.0f)
      {
        return false;
      }

      // The mover needs headroom to rise, otherwise the step would push it into the ceiling. The
      // rise clears the ledge top by the skin gap, so a step of exactly the step height climbs.
      const float riseDistance = stepHeight + skin;
      const SweepHit upHit =
          SweepColliders(*move.shape, move.orientation, position, up * riseDistance, colliders, skin);
      if (upHit.hit)
      {
        return false;
      }

      const Vec3 raised             = position + up * riseDistance;

      Vec3 sideways                 = remaining - up * glm::dot(remaining, up);

      // The forward probe has to reach past the ledge with the whole body, otherwise the drop
      // lands on the ledge corner and a rounded mover just tilts over it. A walker only moves a
      // few centimetres per frame, so the probe is stretched to the mover's own footprint.
      const BoundingBox moverBounds = MakeInstance(*move.shape, move.orientation, position).GetWorldBounds();
      const float probeDistance     = glm::max(moverBounds.GetWidth(), moverBounds.GetDepth()) * 0.5f + 2.0f * skin;

      const float sidewaysLength    = glm::length(sideways);
      if (sidewaysLength < settings.minMoveDistance)
      {
        Vec3 moveDirection = move.displacement - up * glm::dot(move.displacement, up);
        const float length = glm::length(moveDirection);
        if (length <= settings.minMoveDistance)
        {
          return false;
        }

        sideways = (moveDirection / length) * probeDistance;
      }
      else if (sidewaysLength < probeDistance)
      {
        sideways *= probeDistance / sidewaysLength;
      }

      const SweepHit forwardHit = SweepColliders(*move.shape, move.orientation, raised, sideways, colliders, skin);

      Vec3 forward              = sideways * forwardHit.fraction;
      const float length        = glm::length(forward);
      if (length <= settings.minMoveDistance)
      {
        return false;
      }

      if (length > skin)
      {
        forward -= glm::normalize(forward) * skin;
      }

      const Vec3 raisedForward = raised + forward;

      // Drop back onto the ledge. Looking no further than the step height keeps the mover from
      // stepping off a cliff or onto a surface it could not have walked to.
      const float dropDistance = stepHeight + 3.0f * skin;
      const SweepHit downHit =
          SweepColliders(*move.shape, move.orientation, raisedForward, -up * dropDistance, colliders, skin);
      if (!downHit.hit)
      {
        return false;
      }

      if (glm::dot(downHit.normal, up) < slopeCosine)
      {
        // The step tops out on a face too steep to stand on.
        return false;
      }

      Vec3 landed               = raisedForward - up * (dropDistance * downHit.fraction);
      landed                   += downHit.normal * skin;

      // A step is only a step when it gains height. Without this, a mover that walks into a plain
      // wall is lifted and dropped again onto the floor it came from, which reads as an unearned
      // slide along the wall. The threshold has to clear the skin gap the drop lands with.
      const float climbed       = glm::dot(landed - position, up);
      const float minimumClimb  = glm::max(3.0f * skin, settings.minMoveDistance);
      if (climbed <= minimumClimb)
      {
        return false;
      }

      outPosition = landed;
      return true;
    }

  } // namespace

  BoundingBox CollideAndSlide::GetShapeBounds(const ConvexShape& shape, const Mat4& orientation, const Vec3& position)
  {
    return MakeInstance(shape, orientation, position).GetWorldBounds();
  }

  BoundingBox CollideAndSlide::GetMoveBounds(const CollideAndSlideMove& move, const CollideAndSlideSettings& settings)
  {
    // Broad phase once for the whole move. The bounds cover the mover at both ends of the
    // displacement, the ground probe and the step up, so no collider is missed on the way. The step
    // reach matters for mesh colliders: a whole body is gathered as soon as its bounds touch, but a
    // mesh only hands over the triangles inside, and the step rises by the step offset and probes
    // forward by half the mover's footprint (TryStepUp), past what the displacement alone covers.
    const BoundingBox start = GetShapeBounds(*move.shape, move.orientation, move.position);
    const BoundingBox end   = GetShapeBounds(*move.shape, move.orientation, move.position + move.displacement);
    BoundingBox swept       = BoundingBox::Union(start, end);

    const float skin        = glm::max(settings.skinWidth, 1e-4f);
    float reach             = settings.skinWidth + settings.groundProbeDistance;
    if (settings.stepOffset > 0.0f)
    {
      const float footprint = glm::max(start.GetWidth(), start.GetDepth()) * 0.5f + 2.0f * skin;
      reach                 = glm::max(reach, settings.stepOffset + 3.0f * skin + footprint);
    }

    swept.min -= Vec3(reach);
    swept.max += Vec3(reach);

    return swept;
  }

  void CollideAndSlide::SetTriangleRecording(bool enabled)
  {
    TriangleRecorder& recorder = GetTriangleRecorder();
    std::lock_guard<std::mutex> guard(recorder.lock);
    if (recorder.enabled.load() == enabled)
    {
      return;
    }

    recorder.enabled.store(enabled);
    recorder.gathered = false;
    recorder.count    = 0;
    recorder.current.clear();
    recorder.taken.clear();
  }

  bool CollideAndSlide::IsTriangleRecording()
  {
    return GetTriangleRecorder().enabled.load(std::memory_order_relaxed);
  }

  void CollideAndSlide::TakeTestedTriangles()
  {
    TriangleRecorder& recorder = GetTriangleRecorder();
    std::lock_guard<std::mutex> guard(recorder.lock);
    if (!recorder.gathered)
    {
      return;
    }

    recorder.taken.swap(recorder.current);
    recorder.current.clear();
    recorder.gathered = false;
    recorder.count    = 0;
  }

  void CollideAndSlide::AppendTestedTriangles(ObjectId entityId, Vec3Array& segments)
  {
    TriangleRecorder& recorder = GetTriangleRecorder();
    std::lock_guard<std::mutex> guard(recorder.lock);
    auto found = recorder.taken.find(entityId);
    if (found != recorder.taken.end())
    {
      segments.insert(segments.end(), found->second.begin(), found->second.end());
    }
  }

  void CollideAndSlide::GatherColliders(Scene* scene,
                                        const BoundingBox& bounds,
                                        const IDArray& ignoreIds,
                                        ColliderArray& colliders)
  {
    if (scene == nullptr || !bounds.IsValid())
    {
      return;
    }

    TriangleRecorder& recorder = GetTriangleRecorder();
    if (recorder.enabled.load(std::memory_order_relaxed))
    {
      std::lock_guard<std::mutex> guard(recorder.lock);
      recorder.gathered = true;
    }

    // The scene's AABB tree is the broad phase: it answers with the entities whose bounds
    // overlap the sweep, and only those get a narrow phase test.
    const EntityRawPtrArray candidates = scene->m_aabbTree.VolumeQuery(bounds, false);

    for (Entity* entity : candidates)
    {
      if (entity == nullptr)
      {
        continue;
      }

      if (!ignoreIds.empty() && contains(ignoreIds, entity->GetIdVal()))
      {
        continue;
      }

      PhysicsBodyComponent* body = entity->GetComponentFast<PhysicsBodyComponent>();
      if (body == nullptr || !body->IsCollidable())
      {
        continue;
      }

      // A mesh collider is its triangles; its convex shape is only the fallback for a mesh that
      // has none on the CPU.
      if (const TriangleBvhPtr mesh = body->GetCollisionMesh())
      {
        GatherMeshColliders(*mesh, body->GetWorldTransform(), entity, bounds, colliders);
        continue;
      }

      const ConvexShapePtr shape = body->GetCollisionShape();
      if (shape == nullptr || !shape->IsValid())
      {
        continue;
      }

      Collider collider;
      collider.shape     = shape.get();
      collider.transform = body->GetWorldTransform();
      collider.entity    = entity;
      collider.bounds    = ColliderBounds(collider);

      if (BoxBoxIntersection(bounds, collider.bounds) == IntersectResult::Outside)
      {
        continue;
      }

      colliders.push_back(collider);
    }
  }

  Vec3 CollideAndSlide::Depenetrate(const CollideAndSlideMove& move,
                                    const ColliderArray& colliders,
                                    const CollideAndSlideSettings& settings)
  {
    if (move.shape == nullptr || !move.shape->IsValid())
    {
      return move.position;
    }

    const float skin    = glm::max(settings.skinWidth, 1e-4f);
    const int maxPasses = glm::max(settings.maxDepenetrationPasses, 0);
    Vec3 position       = move.position;

    for (int pass = 0; pass < maxPasses; ++pass)
    {
      const ConvexShapeInstance mover = MakeInstance(*move.shape, move.orientation, position);
      const BoundingBox moverBounds   = mover.GetWorldBounds();

      float worstDepth                = settings.depenetrationThreshold;
      Vec3 worstNormal(0.0f);
      bool found = false;

      for (const Collider& collider : colliders)
      {
        if (collider.Shape() == nullptr)
        {
          continue;
        }

        if (BoxBoxIntersection(moverBounds, ColliderBounds(collider)) == IntersectResult::Outside)
        {
          continue;
        }

        ConvexShapeInstance target;
        target.shape                              = collider.Shape();
        target.transform                          = collider.transform;

        const ConvexPenetrationResult penetration = ConvexPenetration(mover, target);
        if (penetration.hit && penetration.depth > worstDepth)
        {
          worstDepth  = penetration.depth;
          worstNormal = penetration.normal;
          found       = true;
        }
      }

      if (!found)
      {
        break;
      }

      position += worstNormal * (worstDepth + skin);
    }

    return position;
  }

  bool CollideAndSlide::ProbeGround(const CollideAndSlideMove& move,
                                    const ColliderArray& colliders,
                                    const CollideAndSlideSettings& settings,
                                    Vec3* normal,
                                    Entity** entity)
  {
    if (move.shape == nullptr || !move.shape->IsValid() || settings.groundProbeDistance <= 0.0f)
    {
      return false;
    }

    const Vec3 up                    = NormalizedUp(settings);
    const float slopeCosine          = SlopeCosine(settings);
    const float skin                 = glm::max(settings.skinWidth, 1e-4f);

    const ConvexShapeInstance mover  = MakeInstance(*move.shape, move.orientation, move.position);

    BoundingBox probeBounds          = mover.GetWorldBounds();
    probeBounds.min                 -= Vec3(settings.groundProbeDistance + skin);
    probeBounds.max                 += Vec3(settings.groundProbeDistance + skin);

    bool grounded                    = false;
    float bestAlongUp                = slopeCosine;
    Vec3 bestNormal(0.0f);
    Entity* bestEntity = nullptr;

    for (const Collider& collider : colliders)
    {
      if (collider.Shape() == nullptr)
      {
        continue;
      }

      if (BoxBoxIntersection(probeBounds, ColliderBounds(collider)) == IntersectResult::Outside)
      {
        continue;
      }

      ConvexShapeInstance target;
      target.shape                        = collider.Shape();
      target.transform                    = collider.transform;

      // A resting mover is touching its support, so both the touching and the overlapping case
      // count as ground. The direction is taken from the surface that faces the mover.
      const ConvexDistanceResult distance = ConvexDistance(mover, target);
      if (!distance.intersect && distance.distance > settings.groundProbeDistance + skin)
      {
        continue;
      }

      Vec3 contactNormal(0.0f);
      if (distance.intersect)
      {
        const ConvexPenetrationResult penetration = ConvexPenetration(mover, target);
        contactNormal                             = penetration.hit ? penetration.normal : Vec3(0.0f);
      }

      if (glm::length(contactNormal) < 0.5f)
      {
        contactNormal = -distance.normal;
      }

      // Ground always faces up: exact tangency can make the penetration direction ambiguous.
      if (glm::dot(contactNormal, up) < 0.0f)
      {
        contactNormal = -contactNormal;
      }

      const float alongUp = glm::dot(contactNormal, up);
      if (alongUp < slopeCosine)
      {
        continue;
      }

      if (!grounded || alongUp > bestAlongUp)
      {
        grounded    = true;
        bestAlongUp = alongUp;
        bestNormal  = contactNormal;
        bestEntity  = collider.entity;
      }
    }

    if (!grounded)
    {
      return false;
    }

    if (normal != nullptr)
    {
      *normal = bestNormal;
    }

    if (entity != nullptr)
    {
      *entity = bestEntity;
    }

    return true;
  }

  CollideAndSlideResult CollideAndSlide::Move(const CollideAndSlideMove& move,
                                              Scene* scene,
                                              const CollideAndSlideSettings& settings,
                                              const IDArray& ignoreIds)
  {
    CollideAndSlideResult result;
    result.position = move.position;

    if (scene == nullptr || move.shape == nullptr || !move.shape->IsValid())
    {
      return result;
    }

    // Broad phase once for the whole move (see GetMoveBounds).
    const BoundingBox swept = GetMoveBounds(move, settings);

    ColliderArray colliders;
    GatherColliders(scene, swept, ignoreIds, colliders);

    result = Move(move, colliders, settings);
    PhysicsSnapshot::RecordMove(move, settings, ignoreIds, colliders, result);
    return result;
  }

  CollideAndSlideResult CollideAndSlide::Move(const CollideAndSlideMove& move,
                                              const ColliderArray& colliders,
                                              const CollideAndSlideSettings& settings)
  {
    CollideAndSlideResult result;
    result.position = move.position;

    if (move.shape == nullptr || !move.shape->IsValid())
    {
      return result;
    }

    const Vec3 up            = NormalizedUp(settings);
    const float slopeCosine  = SlopeCosine(settings);
    const float skin         = glm::max(settings.skinWidth, 1e-4f);
    const int maxSlides      = glm::max(settings.maxSlides, 1);

    const Vec3 startPosition = move.position;
    Vec3 position            = move.position;

    // A mover that starts inside a surface can not slide anywhere, so the overlap is resolved
    // first and the corrected pose becomes the start of the move.
    if (settings.maxDepenetrationPasses > 0)
    {
      CollideAndSlideMove corrected = move;
      corrected.position            = position;
      position                      = Depenetrate(corrected, colliders, settings);
    }

    const Vec3 depenetration  = position - startPosition;

    CollideAndSlideMove probe = move;
    probe.position            = position;

    Vec3 probeNormal;
    Entity* probeEntity        = nullptr;
    const bool startedGrounded = ProbeGround(probe, colliders, settings, &probeNormal, &probeEntity);

    Vec3 remaining             = move.displacement;
    Vec3 normalSum             = Vec3(0.0f);
    Vec3 lastSlideNormal(0.0f);
    bool hasSlideNormal = false;
    int slides          = 0;

    for (; slides < maxSlides; ++slides)
    {
      if (glm::length(remaining) <= settings.minMoveDistance)
      {
        break;
      }

      const SweepHit hit = SweepColliders(*move.shape, move.orientation, position, remaining, colliders, skin);
      if (!hit.hit)
      {
        position  += remaining;
        remaining  = Vec3(0.0f);
        break;
      }

      const Vec3 normal      = hit.normal;
      const SurfaceKind kind = Classify(normal, up, slopeCosine);

      result.contacts++;
      result.lastContact.entity    = hit.entity;
      result.lastContact.normal    = normal;
      result.lastContact.point     = hit.point;
      result.lastContact.fraction  = hit.fraction;
      result.lastContact.walkable  = kind == SurfaceKind::Walkable;
      normalSum                   += normal;

      if (kind == SurfaceKind::Ceiling)
      {
        result.hitCeiling = true;
      }
      else if (kind == SurfaceKind::Wall)
      {
        result.hitWall = true;
      }

      // Advance to the contact but keep the skin gap. A contact at fraction zero means the mover
      // already touches, so the leftover is slid as is.
      Vec3 advance              = remaining * hit.fraction;
      const float advanceLength = glm::length(advance);
      if (advanceLength > skin)
      {
        advance -= glm::normalize(advance) * skin;
      }
      else
      {
        advance = Vec3(0.0f);
      }

      // A mover that hits the very same plane again without getting any closer to it would burn
      // the whole slide budget standing still, so that repeat ends the move. A repeat that made
      // progress is not one: two neighbouring triangles of a terrain are often within this angle
      // of each other, and ending the move at the crease between them stopped a character
      // walking up a gentle slope dead, frame after frame.
      if (hasSlideNormal && glm::dot(normal, lastSlideNormal) > 0.999f && glm::length(advance) <= 0.0f)
      {
        break;
      }

      if (kind == SurfaceKind::Wall && startedGrounded && settings.stepOffset > 0.0f)
      {
        Vec3 steppedPosition;
        if (TryStepUp(move, colliders, settings, position, remaining, up, slopeCosine, skin, steppedPosition))
        {
          const Vec3 stepAdvance  = steppedPosition - position;
          position                = steppedPosition;
          remaining              -= stepAdvance;
          result.stepped      = true;

          // The step consumed what it could, the rest of the move continues from the ledge.
          if (glm::length(remaining) <= settings.minMoveDistance)
          {
            remaining = Vec3(0.0f);
            break;
          }

          continue;
        }
      }

      position            += advance;

      const Vec3 leftover  = remaining - advance;
      Vec3 slid            = leftover - normal * glm::dot(leftover, normal);

      if (kind != SurfaceKind::Walkable)
      {
        // Sliding along a slope steeper than the limit would carry the mover up it, which is how
        // a character ends up walking on walls. Climbing is the step offset's job, so the part of
        // the slide that goes up is taken out and the mover slides along the wall instead.
        const float climbRate = glm::dot(slid, up);
        if (climbRate > 0.0f)
        {
          slid -= up * climbRate;
        }
      }

      lastSlideNormal = normal;
      hasSlideNormal  = true;

      if (glm::length(slid) <= settings.minMoveDistance)
      {
        // Wedged in a corner, nothing left to slide along.
        remaining = Vec3(0.0f);
        break;
      }

      remaining = slid;
    }

    result.position                 = position;
    result.displacement             = (position - startPosition) - depenetration;
    result.slides                   = slides;

    const float normalLength        = glm::length(normalSum);
    result.impactNormal             = normalLength > 1e-5f ? normalSum / normalLength : Vec3(0.0f);

    // Ground check. A move that went upwards can not end on the ground, so the probe is skipped
    // and a jump is free to leave the surface it took off from.
    CollideAndSlideMove groundProbe = move;
    groundProbe.position            = position;

    if (glm::dot(move.displacement, up) <= 1e-5f)
    {
      result.grounded = ProbeGround(groundProbe, colliders, settings, &result.groundNormal, &result.groundEntity);
    }

    return result;
  }

} // namespace ToolKit
