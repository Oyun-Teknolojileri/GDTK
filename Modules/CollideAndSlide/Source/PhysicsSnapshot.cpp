/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "PhysicsSnapshot.h"

#include "ConvexCollision.h"
#include "Entity.h"
#include "MathUtil.h"
#include "PhysicsBodyComponent.h"
#include "Scene.h"
#include "TriangleBvh.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** First token of a snapshot file. */
    const char* const SnapshotMagic = "TKPhysicsSnapshot";

    /** Format version. Bump it when the layout changes, Load refuses any other. */
    constexpr int SnapshotVersion   = 2;

    /** Significant digits that read a float back to the same bits. */
    constexpr int FloatDigits       = 9;

    /**
     * Moves the solver ran, latest last. A move can run on another thread than the one that takes the snapshot, so
     * the state is behind a mutex; it is touched only while recording is on. Nothing here holds an engine object.
     */
    struct MoveRecorder
    {
      /** Read without the lock, so a move pays nothing more than this load while recording is off. */
      std::atomic<bool> enabled {false};

      std::mutex lock;
      uint64 nextSequence = 0;
      std::deque<PhysicsSnapshotMove> moves; //!< Time is seconds on RecorderClock, rebased when captured.
    };

    /** Seconds on a monotonic clock. */
    double RecorderClock()
    {
      using Seconds = std::chrono::duration<double>;
      return std::chrono::duration_cast<Seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    MoveRecorder& GetMoveRecorder()
    {
      static MoveRecorder recorder;
      return recorder;
    }

    // Writing
    //////////////////////////////////////////

    void WriteVec3(std::ostream& out, const Vec3& v) { out << ' ' << v.x << ' ' << v.y << ' ' << v.z; }

    void WriteMat4(std::ostream& out, const Mat4& m)
    {
      for (int column = 0; column < 4; column++)
      {
        for (int row = 0; row < 4; row++)
        {
          out << ' ' << m[column][row];
        }
      }
    }

    void WriteIds(std::ostream& out, const IDArray& ids)
    {
      out << ' ' << ids.size();
      for (ObjectId id : ids)
      {
        out << ' ' << id;
      }
    }

    void WriteSettings(std::ostream& out, const CollideAndSlideSettings& s)
    {
      out << "settings " << s.skinWidth << ' ' << s.maxSlopeAngle << ' ' << s.stepOffset << ' ' << s.maxSlides << ' '
          << s.minMoveDistance << ' ' << s.groundProbeDistance;
      WriteVec3(out, s.upAxis);
      out << ' ' << s.maxDepenetrationPasses << ' ' << s.depenetrationThreshold << '\n';
    }

    void WriteResult(std::ostream& out, const CollideAndSlideResult& r)
    {
      out << "result";
      WriteVec3(out, r.position);
      WriteVec3(out, r.displacement);
      WriteVec3(out, r.impactNormal);
      WriteVec3(out, r.groundNormal);
      out << ' ' << r.grounded << ' ' << r.hitWall << ' ' << r.hitCeiling << ' ' << r.stepped << ' ' << r.slides << ' '
          << r.contacts << '\n';
    }

    // Reading. Every reader leaves the stream failed on a malformed file, which Load checks once at the end.
    //////////////////////////////////////////

    bool Expect(std::istream& in, const char* token)
    {
      String word;
      in >> word;
      if (word != token)
      {
        in.setstate(std::ios::failbit);
        return false;
      }

      return true;
    }

    Vec3 ReadVec3(std::istream& in)
    {
      Vec3 v(0.0f);
      in >> v.x >> v.y >> v.z;
      return v;
    }

    Mat4 ReadMat4(std::istream& in)
    {
      Mat4 m(1.0f);
      for (int column = 0; column < 4; column++)
      {
        for (int row = 0; row < 4; row++)
        {
          in >> m[column][row];
        }
      }

      return m;
    }

    IDArray ReadIds(std::istream& in)
    {
      size_t count = 0;
      in >> count;
      IDArray ids;
      for (size_t i = 0; i < count && in; i++)
      {
        ObjectId id = 0;
        in >> id;
        ids.push_back(id);
      }

      return ids;
    }

    CollideAndSlideSettings ReadSettings(std::istream& in)
    {
      CollideAndSlideSettings s;
      Expect(in, "settings");
      in >> s.skinWidth >> s.maxSlopeAngle >> s.stepOffset >> s.maxSlides >> s.minMoveDistance >> s.groundProbeDistance;
      s.upAxis = ReadVec3(in);
      in >> s.maxDepenetrationPasses >> s.depenetrationThreshold;
      return s;
    }

    CollideAndSlideResult ReadResult(std::istream& in)
    {
      CollideAndSlideResult r;
      Expect(in, "result");
      r.position     = ReadVec3(in);
      r.displacement = ReadVec3(in);
      r.impactNormal = ReadVec3(in);
      r.groundNormal = ReadVec3(in);
      in >> r.grounded >> r.hitWall >> r.hitCeiling >> r.stepped >> r.slides >> r.contacts;
      return r;
    }

    /** Same flags and an end position within the tolerance. */
    bool SameOutcome(const CollideAndSlideResult& a, const CollideAndSlideResult& b, float* error)
    {
      *error = glm::length(a.position - b.position);
      return *error <= PhysicsSnapshot::ReplayTolerance && a.grounded == b.grounded && a.hitWall == b.hitWall &&
             a.hitCeiling == b.hitCeiling && a.stepped == b.stepped && a.contacts == b.contacts;
    }
  } // namespace

  // Recording
  //////////////////////////////////////////

  void PhysicsSnapshot::SetRecording(bool enabled)
  {
    MoveRecorder& recorder = GetMoveRecorder();
    std::lock_guard<std::mutex> guard(recorder.lock);
    recorder.enabled.store(enabled);
    if (!enabled)
    {
      recorder.moves.clear();
    }
  }

  bool PhysicsSnapshot::IsRecording() { return GetMoveRecorder().enabled.load(std::memory_order_relaxed); }

  void PhysicsSnapshot::RecordMove(const CollideAndSlideMove& move,
                                   const CollideAndSlideSettings& settings,
                                   const IDArray& ignoreIds,
                                   const ColliderArray& colliders,
                                   const CollideAndSlideResult& result)
  {
    MoveRecorder& recorder = GetMoveRecorder();
    if (!recorder.enabled.load(std::memory_order_relaxed) || move.shape == nullptr)
    {
      return;
    }

    // Everything that reads the scene happens before the lock: the kinematic colliders the move was tested
    // against, copied where they are now. Consecutive colliders usually belong to one entity (a mesh hands over its
    // triangles in a row), so its body is looked up once per run.
    std::vector<PhysicsSnapshotCollider> kinematics;
    const Entity* lastEntity = nullptr;
    bool lastKinematic       = false;
    for (const Collider& collider : colliders)
    {
      if (collider.entity == nullptr || collider.Shape() == nullptr)
      {
        continue;
      }

      if (collider.entity != lastEntity)
      {
        lastEntity                       = collider.entity;
        const PhysicsBodyComponent* body = collider.entity->GetComponentFast<PhysicsBodyComponent>();
        lastKinematic                    = body != nullptr && body->IsKinematic();
      }

      if (lastKinematic)
      {
        PhysicsSnapshotCollider kinematic;
        kinematic.entityId  = collider.entity->GetIdVal();
        kinematic.transform = collider.transform;
        kinematic.shape     = *collider.Shape();
        kinematics.push_back(std::move(kinematic));
      }
    }

    PhysicsSnapshotMove record;
    record.time         = RecorderClock();
    record.shape        = *move.shape;
    record.orientation  = move.orientation;
    record.position     = move.position;
    record.displacement = move.displacement;
    record.settings     = settings;
    record.ignoreIds    = ignoreIds;
    record.result       = result;

    record.kinematics   = std::move(kinematics);

    // The entity pointers of a result do not survive the moment, a replay can not compare them.
    record.result.groundEntity       = nullptr;
    record.result.lastContact.entity = nullptr;

    std::lock_guard<std::mutex> guard(recorder.lock);
    record.sequence  = recorder.nextSequence++;
    const double now = record.time;
    recorder.moves.push_back(std::move(record));

    // The window is counted back from the latest move, not from the clock: nothing is dropped while nothing moves,
    // so pausing the game keeps the moments before the pause.
    while (!recorder.moves.empty() &&
           (recorder.moves.front().time < now - WindowSeconds || recorder.moves.size() > MaxRecordedMoves))
    {
      recorder.moves.pop_front();
    }
  }

  void PhysicsSnapshot::ClearRecordedMoves()
  {
    MoveRecorder& recorder = GetMoveRecorder();
    std::lock_guard<std::mutex> guard(recorder.lock);
    recorder.moves.clear();
  }

  // Capture
  //////////////////////////////////////////

  bool PhysicsSnapshot::Capture(Scene* scene)
  {
    m_bodies.clear();
    m_moves.clear();
    if (scene == nullptr)
    {
      return false;
    }

    m_sceneName = scene->GetFile();

    for (const EntityPtr& entity : scene->GetEntities())
    {
      const PhysicsBodyComponent* body = entity->GetComponentFast<PhysicsBodyComponent>();
      if (body == nullptr || !body->IsCollidable())
      {
        continue;
      }

      PhysicsSnapshotBody record;
      record.entityId  = entity->GetIdVal();
      record.name      = entity->GetNameVal();
      record.kinematic = body->IsKinematic();
      record.transform = body->GetWorldTransform();
      record.shape     = *body->GetCollisionShape();

      if (const TriangleBvhPtr mesh = body->GetCollisionMesh())
      {
        const BvhTriangleArray& triangles = mesh->Triangles();
        record.triangles.reserve(triangles.size() * 3);
        for (const BvhTriangle& tri : triangles)
        {
          record.triangles.push_back(tri.p0);
          record.triangles.push_back(tri.p1);
          record.triangles.push_back(tri.p2);
        }
      }

      m_bodies.push_back(std::move(record));
    }

    MoveRecorder& recorder = GetMoveRecorder();
    {
      std::lock_guard<std::mutex> guard(recorder.lock);
      m_moves.assign(recorder.moves.begin(), recorder.moves.end());
    }

    // Times in the file count from the first move of the snapshot.
    const double start = m_moves.empty() ? 0.0 : m_moves.front().time;
    for (PhysicsSnapshotMove& move : m_moves)
    {
      move.time -= start;
    }

    return true;
  }

  // File
  //////////////////////////////////////////

  bool PhysicsSnapshot::Save(const String& path) const
  {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out)
    {
      return false;
    }

    out << std::setprecision(FloatDigits);

    auto writeShape = [&out](const ConvexShape& shape)
    {
      out << "shape " << int(shape.m_type);
      WriteVec3(out, shape.m_halfExtents);
      WriteVec3(out, shape.m_center);
      out << ' ' << shape.m_radius << ' ' << shape.m_halfHeight;
      WriteVec3(out, shape.m_triangle[0]);
      WriteVec3(out, shape.m_triangle[1]);
      WriteVec3(out, shape.m_triangle[2]);
      out << ' ' << shape.m_hullPoints.size();
      for (const Vec3& point : shape.m_hullPoints)
      {
        WriteVec3(out, point);
      }
      out << '\n';
    };

    out << SnapshotMagic << ' ' << SnapshotVersion << '\n';
    out << "scene " << std::quoted(m_sceneName) << '\n';

    out << "bodies " << m_bodies.size() << '\n';
    for (const PhysicsSnapshotBody& body : m_bodies)
    {
      out << "body " << body.entityId << ' ' << body.kinematic << ' ' << std::quoted(body.name) << '\n';
      out << "transform";
      WriteMat4(out, body.transform);
      out << '\n';
      writeShape(body.shape);
      out << "triangles " << body.triangles.size() / 3 << '\n';
      for (size_t i = 0; i + 2 < body.triangles.size(); i += 3)
      {
        out << "t";
        WriteVec3(out, body.triangles[i]);
        WriteVec3(out, body.triangles[i + 1]);
        WriteVec3(out, body.triangles[i + 2]);
        out << '\n';
      }
    }

    out << "moves " << m_moves.size() << '\n';
    for (const PhysicsSnapshotMove& move : m_moves)
    {
      out << "move " << move.sequence << ' ' << move.time << '\n';
      writeShape(move.shape);
      out << "orientation";
      WriteMat4(out, move.orientation);
      out << "\npose";
      WriteVec3(out, move.position);
      WriteVec3(out, move.displacement);
      out << "\nignore";
      WriteIds(out, move.ignoreIds);
      out << '\n';
      WriteSettings(out, move.settings);
      WriteResult(out, move.result);
      out << "kinematics " << move.kinematics.size() << '\n';
      for (const PhysicsSnapshotCollider& kinematic : move.kinematics)
      {
        out << "k " << kinematic.entityId;
        WriteMat4(out, kinematic.transform);
        out << '\n';
        writeShape(kinematic.shape);
      }
    }

    return bool(out);
  }

  bool PhysicsSnapshot::Load(const String& path)
  {
    m_sceneName.clear();
    m_bodies.clear();
    m_moves.clear();

    std::ifstream in(path);
    if (!in)
    {
      return false;
    }

    int version = 0;
    if (!Expect(in, SnapshotMagic) || !(in >> version) || version != SnapshotVersion)
    {
      return false;
    }

    auto readShape = [&in]()
    {
      ConvexShape shape;
      Expect(in, "shape");
      int type = 0;
      in >> type;
      shape.m_type        = ConvexShapeType(type);
      shape.m_halfExtents = ReadVec3(in);
      shape.m_center      = ReadVec3(in);
      in >> shape.m_radius >> shape.m_halfHeight;
      shape.m_triangle[0] = ReadVec3(in);
      shape.m_triangle[1] = ReadVec3(in);
      shape.m_triangle[2] = ReadVec3(in);
      size_t points       = 0;
      in >> points;
      for (size_t i = 0; i < points && in; i++)
      {
        shape.m_hullPoints.push_back(ReadVec3(in));
      }

      shape.UpdateBounds();
      return shape;
    };

    Expect(in, "scene");
    in >> std::quoted(m_sceneName);

    size_t bodyCount = 0;
    Expect(in, "bodies");
    in >> bodyCount;
    for (size_t b = 0; b < bodyCount && in; b++)
    {
      PhysicsSnapshotBody body;
      Expect(in, "body");
      in >> body.entityId >> body.kinematic >> std::quoted(body.name);
      Expect(in, "transform");
      body.transform = ReadMat4(in);
      body.shape     = readShape();

      size_t triangles = 0;
      Expect(in, "triangles");
      in >> triangles;
      body.triangles.reserve(triangles * 3);
      for (size_t t = 0; t < triangles && in; t++)
      {
        Expect(in, "t");
        body.triangles.push_back(ReadVec3(in));
        body.triangles.push_back(ReadVec3(in));
        body.triangles.push_back(ReadVec3(in));
      }

      m_bodies.push_back(std::move(body));
    }

    size_t moveCount = 0;
    Expect(in, "moves");
    in >> moveCount;
    for (size_t m = 0; m < moveCount && in; m++)
    {
      PhysicsSnapshotMove move;
      Expect(in, "move");
      in >> move.sequence >> move.time;
      move.shape = readShape();
      Expect(in, "orientation");
      move.orientation = ReadMat4(in);
      Expect(in, "pose");
      move.position     = ReadVec3(in);
      move.displacement = ReadVec3(in);
      Expect(in, "ignore");
      move.ignoreIds = ReadIds(in);
      move.settings  = ReadSettings(in);
      move.result    = ReadResult(in);

      size_t kinematics = 0;
      Expect(in, "kinematics");
      in >> kinematics;
      for (size_t k = 0; k < kinematics && in; k++)
      {
        PhysicsSnapshotCollider kinematic;
        Expect(in, "k");
        in >> kinematic.entityId;
        kinematic.transform = ReadMat4(in);
        kinematic.shape     = readShape();
        move.kinematics.push_back(std::move(kinematic));
      }

      m_moves.push_back(std::move(move));
    }

    if (!in)
    {
      m_bodies.clear();
      m_moves.clear();
      return false;
    }

    return true;
  }

  // Replay
  //////////////////////////////////////////

  void PhysicsSnapshot::GatherColliders(const PhysicsSnapshotMove& move, ColliderArray& colliders) const
  {
    CollideAndSlideMove query;
    query.shape              = &move.shape;
    query.orientation        = move.orientation;
    query.position           = move.position;
    query.displacement       = move.displacement;
    const BoundingBox bounds = CollideAndSlide::GetMoveBounds(query, move.settings);

    // Static bodies by the rules of CollideAndSlide::GatherColliders: an ignored body is skipped, a mesh collider
    // hands over the triangles whose world bounds reach the query, any other body its shape when its world bounds
    // do. The order is the snapshot's body order, not the scene tree's. A kinematic body was somewhere else at the
    // time of the move; its colliders come from the move itself, below.
    for (const PhysicsSnapshotBody& body : m_bodies)
    {
      if (body.kinematic || (!move.ignoreIds.empty() && contains(move.ignoreIds, body.entityId)))
      {
        continue;
      }

      if (!body.triangles.empty())
      {
        for (size_t i = 0; i + 2 < body.triangles.size(); i += 3)
        {
          const Vec3 p0 = Vec3(body.transform * Vec4(body.triangles[i], 1.0f));
          const Vec3 p1 = Vec3(body.transform * Vec4(body.triangles[i + 1], 1.0f));
          const Vec3 p2 = Vec3(body.transform * Vec4(body.triangles[i + 2], 1.0f));

          BoundingBox worldBounds;
          worldBounds.UpdateBoundary(p0);
          worldBounds.UpdateBoundary(p1);
          worldBounds.UpdateBoundary(p2);
          if (BoxBoxIntersection(bounds, worldBounds) == IntersectResult::Outside)
          {
            continue;
          }

          Collider collider;
          const Vec3* local    = &body.triangles[i];
          collider.triangle    = ConvexShape::MakeTriangle(local[0], local[1], local[2]);
          collider.hasTriangle = true;
          collider.transform   = body.transform;
          collider.bounds      = worldBounds;
          colliders.push_back(collider);
        }

        continue;
      }

      if (!body.shape.IsValid())
      {
        continue;
      }

      ConvexShapeInstance instance;
      instance.shape     = &body.shape;
      instance.transform = body.transform;

      Collider collider;
      collider.shape     = &body.shape;
      collider.transform = body.transform;
      collider.bounds    = instance.GetWorldBounds();
      if (BoxBoxIntersection(bounds, collider.bounds) == IntersectResult::Outside)
      {
        continue;
      }

      colliders.push_back(collider);
    }

    // The kinematic colliders the move recorded already passed the gather's bounds and ignore list.
    for (const PhysicsSnapshotCollider& kinematic : move.kinematics)
    {
      ConvexShapeInstance instance;
      instance.shape     = &kinematic.shape;
      instance.transform = kinematic.transform;

      Collider collider;
      if (kinematic.shape.GetType() == ConvexShapeType::Triangle)
      {
        collider.triangle    = kinematic.shape;
        collider.hasTriangle = true;
      }
      else
      {
        collider.shape = &kinematic.shape;
      }

      collider.transform = kinematic.transform;
      collider.bounds    = instance.GetWorldBounds();
      colliders.push_back(collider);
    }
  }

  PhysicsReplayResult PhysicsSnapshot::ReplayMove(size_t index) const
  {
    PhysicsReplayResult replay;
    if (index >= m_moves.size())
    {
      return replay;
    }

    const PhysicsSnapshotMove& recorded = m_moves[index];

    ColliderArray colliders;
    GatherColliders(recorded, colliders);

    CollideAndSlideMove move;
    move.shape        = &recorded.shape;
    move.orientation  = recorded.orientation;
    move.position     = recorded.position;
    move.displacement = recorded.displacement;

    replay.replayed   = CollideAndSlide::Move(move, colliders, recorded.settings);
    replay.matches    = SameOutcome(recorded.result, replay.replayed, &replay.positionError);
    return replay;
  }

  int PhysicsSnapshot::Replay(StringArray* report, bool onlyDiffering) const
  {
    int mismatches = 0;
    for (size_t i = 0; i < m_moves.size(); i++)
    {
      const PhysicsSnapshotMove& recorded = m_moves[i];
      const PhysicsReplayResult replay    = ReplayMove(i);
      mismatches                         += replay.matches ? 0 : 1;

      if (report != nullptr && !(onlyDiffering && replay.matches))
      {
        const CollideAndSlideResult& r = replay.replayed;
        std::ostringstream line;
        line << std::setprecision(5) << "move " << recorded.sequence << (replay.matches ? " ok" : " DIFFERS")
             << " from (" << recorded.position.x << ", " << recorded.position.y << ", " << recorded.position.z
             << ") by (" << recorded.displacement.x << ", " << recorded.displacement.y << ", "
             << recorded.displacement.z << ") -> (" << r.position.x << ", " << r.position.y << ", " << r.position.z
             << ") error " << replay.positionError << " contacts " << r.contacts << "/" << recorded.result.contacts
             << " grounded " << r.grounded << "/" << recorded.result.grounded << " wall " << r.hitWall << "/"
             << recorded.result.hitWall;
        report->push_back(line.str());
      }
    }

    return mismatches;
  }

} // namespace ToolKit
