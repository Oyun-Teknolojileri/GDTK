/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeValidity.h"

#include <algorithm>
#include <cmath>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
      /** Longest distance a validity ray looks for a surface. Mirrors PathTracer's RayFar. */
      constexpr float ProbeRayFar   = 1.0e7f;

      /** Angle between two consecutive points of a fibonacci sphere, in radians: pi * (3 - sqrt 5). */
      constexpr float GoldenAngle   = 2.39996323f;

      /** How many blended surfaces one ray walks through before it gives up, as the tracer does. */
      constexpr int MaxPassThroughs = 16;

      /** Distance past a blended surface the ray restarts from, so it never hits it twice. */
      constexpr float WalkEpsilon   = 1.0e-4f;

      /**
       * The hit's shading normal, interpolated the way the path tracer does it, with the geometric
       * normal as the fallback for a triangle whose vertex normals cancel out.
       */
      Vec3 HitNormal(const Triangle& triangle, const RayHit& hit)
      {
        Vec3 normal = triangle.n0 * (1.0f - hit.u - hit.v) + triangle.n1 * hit.u + triangle.n2 * hit.v;

        if (glm::length(normal) > 1.0e-6f)
        {
          return normal / glm::length(normal);
        }

        normal             = glm::cross(triangle.p1 - triangle.p0, triangle.p2 - triangle.p0);
        const float length = glm::length(normal);
        return length > 1.0e-6f ? normal / length : Vec3(0.0f, 1.0f, 0.0f);
      }

      /** True when the material of `triangle` lets light pass, so the ray should not stop on it. */
      bool PassesLight(const BakeScene& scene, const Triangle& triangle)
      {
        if (scene.materials.empty())
        {
          return false;
        }

        const size_t material = glm::min((size_t) triangle.material, scene.materials.size() - 1);
        return scene.materials[material].passesLight;
      }

      /** The verdict of a test whose hits are counted, shared by the CPU and the GPU test. */
      void Classify(ProbeValidity& validity, const ProbeLeakParams& params, float cell, int rayCount)
      {
        const float minimumFront = glm::max(params.minFrontDistance, 0.0f) * cell;

        validity.backfaceRatio   = (float) validity.backfaceHits / (float) rayCount;
        validity.openFraction    = (float) validity.openHits / (float) rayCount;

        // Buried: most of the sphere is the inside of some surface, or the enclosure pre-check found a
        // surface on both sides of one axis. Too close: the probe sits on top of a face it was meant to
        // measure the room from, so the surface fills its sphere and anything interpolated with it is
        // pulled towards the outside of that face.
        validity.bad             = validity.enclosed || validity.backfaceRatio > params.backfaceThreshold ||
                                   validity.nearestFrontDistance < minimumFront;
      }

      /** Fraction of the smallest cell a surface has to be within on both sides of an axis. */
      constexpr float EnclosureFraction = 0.25f;

      /** One candidate relocation move, relative to the position it was computed at. */
      struct ProbeMove
      {
        /** False when the rejection the case answers did not fire. */
        bool present = false;
        Vec3 delta   = Vec3(0.0f);
      };

      /**
       * The move for a probe buried in geometry: cross the nearest back face, which leaves the probe
       * on the open side of the surface it was inside.
       */
      ProbeMove BackfaceMove(const ProbeValidity& validity, const ProbeLeakParams& params, float cell)
      {
        ProbeMove move;

        if (validity.backfaceRatio <= params.backfaceThreshold || validity.nearestBackfaceDistance >= FLT_MAX)
        {
          return move;
        }

        const float distance = validity.nearestBackfaceDistance + glm::max(params.relocationEpsilon, 0.0f) * cell;

        move.delta           = validity.nearestBackfaceDirection * distance;
        move.present         = true;
        return move;
      }

      /**
       * Whether a probe moved from `from` to `to` passed through a surface other than one it was
       * touching: a hit within `contact` of the start is the face the probe lay on, not a crossing.
       */
      bool MoveCrossesSurface(const BakeScene& scene, const Vec3& from, const Vec3& to, float contact)
      {
        const Vec3 move    = to - from;
        const float length = glm::length(move);
        if (length <= contact)
        {
          return false;
        }

        const Vec3 direction = move / length;
        return scene.bvh.Occluded(from + direction * contact,
                                  direction,
                                  length - contact,
                                  &scene.materialsPassingLight);
      }

      /**
       * The move for a probe too close to a surface: back off along that face's normal by exactly
       * the distance it is short of.
       */
      ProbeMove FrontFaceMove(const ProbeValidity& validity, const ProbeLeakParams& params, float cell)
      {
        ProbeMove move;

        const float minimum = glm::max(params.minFrontDistance, 0.0f) * cell;
        if (validity.nearestFrontDistance >= minimum)
        {
          return move;
        }

        move.delta   = validity.nearestFrontNormal * (minimum - validity.nearestFrontDistance);
        move.present = true;
        return move;
      }
    } // namespace

    float EnclosureDistance(float cell) { return cell * EnclosureFraction; }

    bool IsProbeEnclosed(const BakeScene& scene, const Vec3& position, float enclosureDistance)
    {
      for (int axis = 0; axis < 3; ++axis)
      {
        Vec3 direction(0.0f);
        direction[axis]   = 1.0f;

        const Vec3 origin = position + direction * 1e-4f;
        const bool positive =
            scene.bvh.Occluded(origin, direction, enclosureDistance + 1e-4f, &scene.materialsPassingLight);

        const Vec3 negativeOrigin = position - direction * 1e-4f;
        const bool negative =
            scene.bvh.Occluded(negativeOrigin, -direction, enclosureDistance + 1e-4f, &scene.materialsPassingLight);

        if (positive && negative)
        {
          return true;
        }
      }

      return false;
    }

    Vec3 FibonacciSphereDirection(int index, int count)
    {
      const int rays   = glm::max(count, 1);
      const float step = 2.0f / (float) rays;

      // Centre of the band each ray owns, so the two poles are not sampled twice.
      const float z    = 1.0f - ((float) index + 0.5f) * step;
      const float r    = std::sqrt(glm::max(0.0f, 1.0f - z * z));
      const float phi  = (float) index * GoldenAngle;

      return Vec3(r * std::cos(phi), r * std::sin(phi), z);
    }

    ProbeValidity EvaluateProbeValidity(const BakeScene& scene,
                                        const Vec3& position,
                                        const ProbeLeakParams& params,
                                        float cell)
    {
      ProbeValidity validity;

      // Six axis rays, and unlike the sample below it can not miss a wall thinner than a cell: the
      // wall fills a sliver of the sphere but both of these rays hit it.
      validity.enclosed        = IsProbeEnclosed(scene, position, EnclosureDistance(cell));

      const int rayCount       = glm::max(params.rayCount, 1);
      const float openDistance = glm::max(params.visibilityDistance, 0.0f) * cell;

      for (int ray = 0; ray < rayCount; ++ray)
      {
        const Vec3 direction = FibonacciSphereDirection(ray, rayCount);

        // Distance from the probe to the current ray origin. It grows when the ray walks through a
        // blended surface, and every hit is reported from the probe, not from the restart point.
        float travelled      = 0.0f;
        Vec3 origin          = position;

        for (int passThrough = 0; passThrough <= MaxPassThroughs; ++passThrough)
        {
          RayHit hit;
          if (!scene.bvh.Intersect(origin, direction, ProbeRayFar, hit))
          {
            // Nothing there at all: the ray left the probe's surroundings, so this direction is open.
            ++validity.openHits;
            break;
          }

          const Triangle& triangle = scene.bvh.Triangles()[hit.triangle];
          const float distance     = travelled + hit.t;

          if (PassesLight(scene, triangle))
          {
            travelled = distance + WalkEpsilon;
            origin    = position + direction * travelled;
            continue;
          }

          if (distance > openDistance)
          {
            // Far enough that whatever it is does not belong to the space the probe sits in.
            ++validity.openHits;
          }

          const Vec3 normal = HitNormal(triangle, hit);

          // The ray runs away from the probe, so a normal that agrees with it is the back of the
          // surface: the probe is on the side the geometry encloses.
          if (glm::dot(normal, direction) > 0.0f)
          {
            ++validity.backfaceHits;
            if (distance < validity.nearestBackfaceDistance)
            {
              validity.nearestBackfaceDistance  = distance;
              validity.nearestBackfaceDirection = direction;
            }
          }
          else
          {
            ++validity.frontHits;
            if (distance < validity.nearestFrontDistance)
            {
              validity.nearestFrontDistance = distance;
              validity.nearestFrontNormal   = normal;
            }
          }

          break;
        }
      }

      Classify(validity, params, cell, rayCount);
      return validity;
    }

    ProbeValidity ProbeValidityFromGpu(const float* row, const ProbeLeakParams& params, float cell)
    {
      // The shader's "no hit" distance is a large finite number; the CPU test uses FLT_MAX.
      constexpr float NoHit = 1.0e38f;

      ProbeValidity validity;
      validity.backfaceHits             = (int) row[0];
      validity.frontHits                = (int) row[1];
      validity.openHits                 = (int) row[2];
      validity.enclosed                 = row[3] > 0.5f;
      validity.nearestFrontDistance     = row[4] >= NoHit ? FLT_MAX : row[4];
      validity.nearestFrontNormal       = Vec3(row[5], row[6], row[7]);
      validity.nearestBackfaceDistance  = row[8] >= NoHit ? FLT_MAX : row[8];
      validity.nearestBackfaceDirection = Vec3(row[9], row[10], row[11]);

      Classify(validity, params, cell, glm::max(params.rayCount, 1));
      return validity;
    }

    namespace
    {
      /** The relocation clamp: a sphere around the lattice position, in world units. */
      float MaxOffset(const ProbeLeakParams& params, float cell)
      {
        return glm::max(glm::max(params.maxRelocation, 0.0f) * cell, glm::max(params.maxRelocationWorld, 0.0f));
      }

      /**
       * Nowhere acceptable within the clamp. The probe keeps its lattice position and holds no
       * measurement of its own until the fill gives it a neighbour's value.
       */
      void FinishInvalid(ProbePlacementState& state)
      {
        state.result.placement = ProbePlacement::Invalid;
        state.result.position  = state.latticePosition;
        state.result.offset    = Vec3(0.0f);
        state.result.validity  = state.latticeValidity;
        state.stage            = ProbePlacementState::Stage::Done;
      }
    } // namespace

    void BeginPlacement(ProbePlacementState& state,
                        const Vec3& latticePosition,
                        const ProbeValidity& validity,
                        const ProbeLeakParams& params)
    {
      state                 = ProbePlacementState();
      state.latticePosition = latticePosition;
      state.result.position = latticePosition;
      state.result.validity = validity;

      if (!validity.bad)
      {
        state.result.placement = ProbePlacement::Valid;
        state.stage            = ProbePlacementState::Stage::Done;
        return;
      }

      state.latticeValidity      = validity;

      // Whether the LATTICE cell is inside geometry, which decides what the bake may do with the
      // texel afterwards: a buried lattice position measures the far side of the surface the probe
      // is pushed through, and storing that in the cell makes the near side read it.
      state.result.latticeBuried = validity.enclosed || validity.backfaceRatio > params.backfaceThreshold;

      state.stage =
          params.relocationIterations > 0 ? ProbePlacementState::Stage::Relocate : ProbePlacementState::Stage::Contact;
    }

    bool NextRelocation(ProbePlacementState& state, const ProbeLeakParams& params, float cell, Vec3& position)
    {
      const ProbePlacementResult& result = state.result;

      // The case that fired comes first. The other is still tried, because crossing a thin wall
      // leaves the probe next to the face it just came through, which the front face move is what
      // fixes - the two are a pair, not alternatives.
      const bool backfaced = result.validity.backfaceRatio > params.backfaceThreshold || result.validity.enclosed;

      const ProbeMove primary =
          backfaced ? BackfaceMove(result.validity, params, cell) : FrontFaceMove(result.validity, params, cell);
      const ProbeMove alternate =
          backfaced ? FrontFaceMove(result.validity, params, cell) : BackfaceMove(result.validity, params, cell);

      // A move that would take the probe farther from its cell than the clamp allows is skipped:
      // the hardware filter interpolates lattice positions whatever the bake did, so the error a
      // relocation trades for a better position has to stay bounded.
      const float maxOffset  = MaxOffset(params, cell);
      const auto withinClamp = [&](const ProbeMove& move) -> bool
      { return move.present && glm::length(result.offset + move.delta) <= maxOffset; };

      const ProbeMove* chosen = nullptr;
      if (withinClamp(primary))
      {
        chosen = &primary;
      }
      else if (withinClamp(alternate))
      {
        chosen = &alternate;
      }

      if (chosen == nullptr)
      {
        state.stage = ProbePlacementState::Stage::Contact;
        return false;
      }

      state.pendingOffset = result.offset + chosen->delta;
      position            = state.latticePosition + state.pendingOffset;
      return true;
    }

    void ApplyRelocation(const BakeScene& scene,
                         ProbePlacementState& state,
                         const ProbeValidity& candidate,
                         const ProbeLeakParams& params,
                         float cell)
    {
      ProbePlacementResult& result = state.result;
      result.position              = state.latticePosition + state.pendingOffset;
      result.offset                = state.pendingOffset;
      result.validity              = candidate;
      result.moves                 = state.iteration + 1;

      if (!candidate.bad)
      {
        result.placement = ProbePlacement::Relocated;

        // A lattice position that only sat on a surface (within the contact distance of it) left
        // through that surface and nothing else: the side it landed on is the side the face looks
        // at, so it measured the right light. One that was inside crosses a face farther in.
        if (result.latticeBuried)
        {
          const float contact  = glm::max(params.surfaceContact, 0.0f) * cell;
          result.latticeBuried = MoveCrossesSurface(scene, state.latticePosition, result.position, contact);
        }

        state.stage = ProbePlacementState::Stage::Done;
        return;
      }

      if (++state.iteration >= params.relocationIterations)
      {
        state.stage = ProbePlacementState::Stage::Contact;
      }
    }

    void ContactCandidates(const BakeScene& scene,
                           ProbePlacementState& state,
                           const ProbeLeakParams& params,
                           float cell,
                           std::vector<Vec3>& positions)
    {
      positions.clear();

      // A lattice position lying on a surface may have had no move at all: the rays do not see the
      // face they start on, the back of the solid is farther than the clamp, and no front face is
      // near. Step off it along each axis by the front face clearance and keep the most open
      // position that did not pass through anything but the face it touched.
      const float contact = glm::max(params.surfaceContact, 0.0f) * cell;
      if (contact > 0.0f && scene.bvh.AnyWithin(state.latticePosition, contact))
      {
        const float step = glm::min(glm::max(params.minFrontDistance, params.relocationEpsilon) * cell + contact,
                                    MaxOffset(params, cell));

        for (int direction = 0; direction < 6; ++direction)
        {
          Vec3 axis(0.0f);
          axis[direction / 2]          = (direction % 2 == 0) ? 1.0f : -1.0f;
          const Vec3 candidatePosition = state.latticePosition + axis * step;
          if (!MoveCrossesSurface(scene, state.latticePosition, candidatePosition, contact))
          {
            positions.push_back(candidatePosition);
          }
        }
      }

      if (positions.empty())
      {
        FinishInvalid(state);
      }
    }

    void ApplyContact(ProbePlacementState& state, const std::vector<Vec3>& positions, const ProbeValidity* validities)
    {
      bool found = false;
      ProbeValidity best;
      Vec3 bestPosition(0.0f);
      for (size_t i = 0; i < positions.size(); ++i)
      {
        const ProbeValidity& candidate = validities[i];
        if (!candidate.bad && (!found || candidate.openFraction > best.openFraction))
        {
          found        = true;
          best         = candidate;
          bestPosition = positions[i];
        }
      }

      if (!found)
      {
        FinishInvalid(state);
        return;
      }

      ProbePlacementResult& result = state.result;
      result.placement             = ProbePlacement::Relocated;
      result.position              = bestPosition;
      result.offset                = bestPosition - state.latticePosition;
      result.validity              = best;
      result.latticeBuried         = false;
      state.stage                  = ProbePlacementState::Stage::Done;
    }

    ProbePlacementResult PlaceProbe(const BakeScene& scene,
                                    const Vec3& latticePosition,
                                    const ProbeLeakParams& params,
                                    float cell)
    {
      ProbePlacementState state;
      BeginPlacement(state, latticePosition, EvaluateProbeValidity(scene, latticePosition, params, cell), params);

      Vec3 position(0.0f);
      while (state.stage == ProbePlacementState::Stage::Relocate)
      {
        if (NextRelocation(state, params, cell, position))
        {
          ApplyRelocation(scene, state, EvaluateProbeValidity(scene, position, params, cell), params, cell);
        }
      }

      if (state.stage == ProbePlacementState::Stage::Contact)
      {
        std::vector<Vec3> positions;
        ContactCandidates(scene, state, params, cell, positions);
        if (state.stage == ProbePlacementState::Stage::Contact)
        {
          std::vector<ProbeValidity> validities;
          validities.reserve(positions.size());
          for (const Vec3& candidate : positions)
          {
            validities.push_back(EvaluateProbeValidity(scene, candidate, params, cell));
          }
          ApplyContact(state, positions, validities.data());
        }
      }

      return state.result;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
