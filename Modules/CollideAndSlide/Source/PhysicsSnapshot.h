/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file PhysicsSnapshot.h Records the physics world and the latest moves, and replays them.
 *
 * A snapshot is what a collision bug needs to be looked at away from the game that hit it: the moves the solver ran
 * in the last WindowSeconds, each with its start pose, displacement, settings and the result it produced, and the
 * world they ran in. A body's transform alone does not say where it was going, the move does.
 *
 * The world is split by what moves. Static bodies - their shape, world transform and the triangles of a mesh
 * collider - are written once, as they are when the snapshot is taken. A kinematic body moves during the window, so
 * every move carries the kinematic colliders it was tested against, placed where they were at that move.
 *
 * Replay needs no scene and no entity: each move is gathered against the static bodies with the same broad phase
 * bounds the solver uses, joined by its own kinematic colliders, and run again through CollideAndSlide::Move. The
 * result is compared with the recorded one, so a replay that reproduces the bug can be stepped through in a debugger
 * or kept as a test.
 *
 * The file is plain text, floats written with nine significant digits, which reads back to the same float.
 */

#include "CollideAndSlide.h"

namespace ToolKit
{

  /** A kinematic collider a move was tested against, where it was at that move. */
  struct TK_API PhysicsSnapshotCollider
  {
    ObjectId entityId = 0;
    Mat4 transform    = Mat4(1.0f);
    ConvexShape shape; //!< The body's shape, or one triangle of a kinematic mesh collider.
  };

  /** A collider of the world, as the snapshot saw it. */
  struct TK_API PhysicsSnapshotBody
  {
    ObjectId entityId = 0;
    String name;
    bool kinematic = false;
    Mat4 transform = Mat4(1.0f);

    /** The body's convex shape. For a mesh collider it is the fallback, the triangles are what is tested. */
    ConvexShape shape;

    /** Local space triangles of a mesh collider, three points each, in the order of the mesh's triangle tree. */
    Vec3Array triangles;
  };

  /** One solver move, as the solver received it and what it answered. */
  struct TK_API PhysicsSnapshotMove
  {
    uint64 sequence = 0;    //!< Order of the move since recording started.
    double time     = 0.0;  //!< Seconds since the first move of the snapshot.
    ConvexShape shape;      //!< The mover.
    Mat4 orientation  = Mat4(1.0f);
    Vec3 position     = Vec3(0.0f);
    Vec3 displacement = Vec3(0.0f);
    CollideAndSlideSettings settings;
    IDArray ignoreIds;

    /** What the solver answered when the move was recorded. Entity pointers are not kept. */
    CollideAndSlideResult result;

    /** The kinematic colliders the move was tested against. Static ones come from the snapshot's bodies. */
    std::vector<PhysicsSnapshotCollider> kinematics;
  };

  /** How a replayed move compares to the recorded one. */
  struct TK_API PhysicsReplayResult
  {
    CollideAndSlideResult replayed;
    float positionError = 0.0f; //!< Distance between the recorded and the replayed end position.
    bool matches        = false; //!< Same end position within the tolerance and the same contact flags.
  };

  class TK_API PhysicsSnapshot
  {
   public:
    /**
     * Turns the recording of solver moves on or off. While it is on, the moves CollideAndSlide::Move runs against a
     * scene are kept for WindowSeconds, so a snapshot can carry them. Off by default, and a move then pays one atomic
     * load for it; the editor turns it on, a game never does unless its own code asks.
     */
    static void SetRecording(bool enabled);

    /** True while moves are recorded. */
    static bool IsRecording();

    /**
     * Called by the solver after a move against a scene, with the colliders the move was tested against. Does
     * nothing while recording is off.
     */
    static void RecordMove(const CollideAndSlideMove& move,
                           const CollideAndSlideSettings& settings,
                           const IDArray& ignoreIds,
                           const ColliderArray& colliders,
                           const CollideAndSlideResult& result);

    /** Forgets the recorded moves. */
    static void ClearRecordedMoves();

    /**
     * Takes a snapshot: the scene's active colliders as they are now and the moves of the last WindowSeconds.
     * @return False when there is no scene.
     */
    bool Capture(Scene* scene);

    /** Writes the snapshot to a file. @return False when the file can not be written. */
    bool Save(const String& path) const;

    /** Reads a snapshot written by Save. @return False when the file can not be read or is not a snapshot. */
    bool Load(const String& path);

    /**
     * The colliders a move is tested against: the static bodies its bounds reach, gathered with the bounds the solver
     * uses for a scene move (CollideAndSlide::GetMoveBounds), and the kinematic colliders it recorded. The colliders
     * point into this snapshot, so it has to outlive them.
     */
    void GatherColliders(const PhysicsSnapshotMove& move, ColliderArray& colliders) const;

    /** Runs a recorded move again against the snapshot's colliders and compares it with the recorded result. */
    PhysicsReplayResult ReplayMove(size_t index) const;

    /**
     * Replays every move.
     * @param report Optional, one line per move.
     * @param onlyDiffering Puts only the moves that do not match into the report.
     * @return Number of moves whose replay does not match the recording.
     */
    int Replay(StringArray* report = nullptr, bool onlyDiffering = false) const;

   public:
    /**
     * Seconds of moves a snapshot holds, counted back from the latest move rather than from the clock, so a game
     * paused in the editor still has the moments before the pause when the snapshot is taken.
     */
    static constexpr double WindowSeconds    = 5.0;

    /** Hard cap on the moves kept, so a scene with many movers can not grow the buffer without bound. */
    static constexpr size_t MaxRecordedMoves = 32768;

    /** End positions closer than this count as the same. */
    static constexpr float ReplayTolerance   = 1e-5f;

    String m_sceneName;
    std::vector<PhysicsSnapshotBody> m_bodies;
    std::vector<PhysicsSnapshotMove> m_moves;
  };

} // namespace ToolKit
