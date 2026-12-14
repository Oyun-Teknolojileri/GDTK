/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file CollideAndSlide.h Header for the collide and slide solver.
 *
 * The solver moves a convex shape through the scene by sweeping it against the convex collision
 * shapes of the physics bodies around it, stopping at the first contact and projecting what is
 * left of the displacement onto the contact plane. Repeated until the displacement is used up or
 * the slide budget runs out, that is the classic collide and slide.
 *
 * It is the movement half of the module: PhysicsBodyComponent marks what blocks, this header
 * moves a body that is marked kinematic, and CharacterController adds velocity and gravity on
 * top of it.
 */

#include "ConvexShape.h"

namespace ToolKit
{

  class Entity;
  class Scene;
  class PhysicsBodyComponent;

  /**
   * A convex collider the solver can hit, already placed in world space.
   *
   * A body's convex shape is referenced through `shape`. A mesh collider contributes one collider
   * per triangle the query reaches instead, and that triangle is stored inline in `triangle`, so
   * the gather allocates nothing per triangle and a collider array can grow without leaving a
   * dangling pointer. Read the shape through Shape(), which picks the right one.
   */
  struct TK_API Collider
  {
    const ConvexShape* shape = nullptr;
    Mat4 transform           = Mat4(1.0f);
    Entity* entity           = nullptr;

    /** World space bounding box of the collider, filled in by the collider gather. */
    BoundingBox bounds;

    /** Mesh collider triangle, in the entity's local space. Only used when hasTriangle is set. */
    ConvexShape triangle;
    bool hasTriangle = false;

    /** The shape to test: the inline triangle of a mesh collider, the referenced shape otherwise. */
    const ConvexShape* Shape() const { return hasTriangle ? &triangle : shape; }
  };

  typedef std::vector<Collider> ColliderArray;

  /** Contact reported by a collide and slide move. */
  struct TK_API SlideContact
  {
    Entity* entity = nullptr;    //!< Entity that was hit, null for a collider without one.
    Vec3 normal    = Vec3(0.0f); //!< Surface normal at the contact, facing the mover.
    Vec3 point     = Vec3(0.0f); //!< World space contact point.
    float fraction = 0.0f;       //!< Where along the swept displacement the contact happened.
    bool walkable  = false;      //!< True when the surface is shallow enough to stand on.
  };

  /** Tunables of a collide and slide move. */
  struct TK_API CollideAndSlideSettings
  {
    /** Gap the mover keeps to the surfaces it touches. Also the sweep tolerance. */
    float skinWidth              = 0.01f;

    /** Surfaces steeper than this angle, in degrees, are not walkable. */
    float maxSlopeAngle          = 50.0f;

    /** Ledge height the mover climbs instead of stopping. Zero disables stepping. */
    float stepOffset             = 0.35f;

    /** Slide iterations per move. Each one consumes one contact. */
    int maxSlides                = 4;

    /** Displacements shorter than this are not attempted. */
    float minMoveDistance        = 1e-4f;

    /** How far below the mover the solver looks for ground. Zero disables the probe. */
    float groundProbeDistance    = 0.08f;

    /** Up axis of the world, the reference for slope and ground tests. */
    Vec3 upAxis                  = Vec3(0.0f, 1.0f, 0.0f);

    /** Maximum depenetration passes for a mover that starts inside a surface. */
    int maxDepenetrationPasses   = 4;

    /** Overlaps shallower than this are left alone, so a resting mover does not jitter. */
    float depenetrationThreshold = 1e-3f;
  };

  /** Result of a collide and slide move. */
  struct TK_API CollideAndSlideResult
  {
    /** Where the mover ended up. */
    Vec3 position        = Vec3(0.0f);

    /**
     * Displacement the slide produced. The depenetration push a move starts with is not part of
     * it, so a controller can turn this into a velocity without gaining speed from being pushed
     * out of a surface.
     */
    Vec3 displacement    = Vec3(0.0f);

    /** Average normal of every contact of the move, zero when nothing was touched. */
    Vec3 impactNormal    = Vec3(0.0f);

    /** Normal of the surface the mover stands on. Only meaningful when grounded. */
    Vec3 groundNormal    = Vec3(0.0f);

    /** Entity the mover stands on. */
    Entity* groundEntity = nullptr;

    /** True when a walkable surface is directly under the mover. */
    bool grounded        = false;

    /** True when a contact was too steep to climb, which is what a wall is. */
    bool hitWall         = false;

    /** True when a contact pushed the mover down, which is what a ceiling is. */
    bool hitCeiling      = false;

    /**
     * True when the move climbed a ledge with the step offset. The vertical gain of a step is a
     * placement correction, not speed, and a controller must not turn it into vertical velocity.
     */
    bool stepped         = false;

    /** Number of slide iterations that were spent. */
    int slides           = 0;

    /** Number of contacts the move ran into. */
    int contacts         = 0;

    /** The last contact of the move. */
    SlideContact lastContact;
  };

  /** Everything the solver needs to know about the mover. */
  struct TK_API CollideAndSlideMove
  {
    /** Convex shape of the mover, in its own local space. */
    const ConvexShape* shape = nullptr;

    /** Rotation of the mover in world space. Translation comes from `position`. */
    Mat4 orientation         = Mat4(1.0f);

    /** World position of the shape's local origin. */
    Vec3 position            = Vec3(0.0f);

    /** Displacement to apply, in world space. */
    Vec3 displacement        = Vec3(0.0f);
  };

  /**
   * The collide and slide solver.
   *
   * Shapes come from ConvexShape, contacts from the GJK / EPA kernel, and broad phase from the
   * scene's AABB tree, so a move only tests the bodies whose bounds the sweep can reach.
   */
  class TK_API CollideAndSlide
  {
   public:
    /**
     * Gathers the collision shapes of the physics bodies that the given bounds reach.
     *
     * Only entities that carry a PhysicsBodyComponent with a valid shape are considered, which
     * is how a scene marks what blocks movement. A mesh collider adds one collider per triangle
     * whose bounds reach `bounds`, found through the mesh's triangle tree. Entities in ignoreIds are skipped, which is
     * how a mover excludes itself and anything it rides.
     *
     * @param scene Scene whose AABB tree does the broad phase.
     * @param bounds World bounds the move can touch.
     * @param ignoreIds Entity ids to leave out.
     * @param colliders Output collider array, appended to.
     */
    static void GatherColliders(Scene* scene,
                                const BoundingBox& bounds,
                                const IDArray& ignoreIds,
                                ColliderArray& colliders);

    /**
     * Pushes a shape out of the colliders it overlaps.
     *
     * A mover that ends up inside a surface (a door closed on it, a teleport into geometry)
     * can not slide anywhere, so the overlap is resolved before the move instead.
     *
     * @return The corrected position, unchanged when nothing had to be resolved.
     */
    static Vec3 Depenetrate(const CollideAndSlideMove& move,
                            const ColliderArray& colliders,
                            const CollideAndSlideSettings& settings);

    /** Moves the shape against a prepared collider array. */
    static CollideAndSlideResult Move(const CollideAndSlideMove& move,
                                      const ColliderArray& colliders,
                                      const CollideAndSlideSettings& settings);

    /**
     * Moves the shape against the scene.
     *
     * Gathers the colliders the swept bounds reach, depenetrates if needed and then runs the
     * slide loop. This is the entry point a character controller uses.
     */
    static CollideAndSlideResult Move(const CollideAndSlideMove& move,
                                      Scene* scene,
                                      const CollideAndSlideSettings& settings,
                                      const IDArray& ignoreIds = {});

    /**
     * Looks for ground under the given pose.
     *
     * @param normal Output, surface normal of the ground.
     * @param entity Output, entity the mover would stand on.
     * @return True when a walkable surface is within the probe distance.
     */
    static bool ProbeGround(const CollideAndSlideMove& move,
                            const ColliderArray& colliders,
                            const CollideAndSlideSettings& settings,
                            Vec3* normal    = nullptr,
                            Entity** entity = nullptr);

    /** World bounds a shape occupies at the given pose. */
    static BoundingBox GetShapeBounds(const ConvexShape& shape, const Mat4& orientation, const Vec3& position);

    /**
     * World bounds a move against a scene gathers its colliders in: the mover at both ends of the displacement,
     * grown by the ground probe and the step reach.
     */
    static BoundingBox GetMoveBounds(const CollideAndSlideMove& move, const CollideAndSlideSettings& settings);

    /**
     * Turns the recording of mesh collider triangles on or off. While it is on, every triangle the collider gather
     * hands to the narrow phase is kept, in world space, for a debug view to draw. Off by default, so a game pays
     * nothing for it; the editor turns it on while it draws physics bodies.
     */
    static void SetTriangleRecording(bool enabled);

    /** True while mesh collider triangles are being recorded. */
    static bool IsTriangleRecording();

    /**
     * The mesh collider triangles the solver tested, as line segment pairs (three edges a triangle), for the given
     * entity. The set is the one recorded since the previous call that saw any gather: a frame in which nothing
     * moved keeps showing the last tested set, and a frame whose moves reached no triangle clears it.
     *
     * Call TakeTestedTriangles once a frame, then read it per entity with AppendTestedTriangles.
     */
    static void TakeTestedTriangles();

    /** Appends the edges of the triangles taken by TakeTestedTriangles for the entity with the given id. */
    static void AppendTestedTriangles(ObjectId entityId, Vec3Array& segments);
  };

} // namespace ToolKit
