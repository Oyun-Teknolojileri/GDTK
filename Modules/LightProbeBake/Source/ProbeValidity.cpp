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
      constexpr float ProbeRayFar = 1.0e7f;

      /** Angle between two consecutive points of a fibonacci sphere, in radians: pi * (3 - sqrt 5). */
      constexpr float GoldenAngle = 2.39996323f;

      /** How many blended surfaces one ray walks through before it gives up, as the tracer does. */
      constexpr int MaxPassThroughs = 16;

      /** Distance past a blended surface the ray restarts from, so it never hits it twice. */
      constexpr float WalkEpsilon = 1.0e-4f;

      /**
       * The hit's shading normal, interpolated the way the path tracer does it, with the geometric
       * normal as the fallback for a triangle whose vertex normals cancel out.
       */
      Vec3 HitNormal(const Triangle& triangle, const RayHit& hit)
      {
        Vec3 normal =
            triangle.n0 * (1.0f - hit.u - hit.v) + triangle.n1 * hit.u + triangle.n2 * hit.v;

        if (glm::length(normal) > 1.0e-6f)
        {
          return normal / glm::length(normal);
        }

        normal = glm::cross(triangle.p1 - triangle.p0, triangle.p2 - triangle.p0);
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
    } // namespace

    Vec3 FibonacciSphereDirection(int index, int count)
    {
      const int rays   = glm::max(count, 1);
      const float step = 2.0f / (float) rays;

      // Centre of the band each ray owns, so the two poles are not sampled twice.
      const float z = 1.0f - ((float) index + 0.5f) * step;
      const float r = std::sqrt(glm::max(0.0f, 1.0f - z * z));
      const float phi = (float) index * GoldenAngle;

      return Vec3(r * std::cos(phi), r * std::sin(phi), z);
    }

    ProbeValidity EvaluateProbeValidity(const BakeScene& scene,
                                        const Vec3& position,
                                        const ProbeLeakParams& params,
                                        float cell)
    {
      ProbeValidity validity;

      const int rayCount = glm::max(params.rayCount, 1);
      const float minimumFront = glm::max(params.minFrontDistance, 0.0f) * cell;

      for (int ray = 0; ray < rayCount; ++ray)
      {
        const Vec3 direction = FibonacciSphereDirection(ray, rayCount);

        // Distance from the probe to the current ray origin. It grows when the ray walks through a
        // blended surface, and every hit is reported from the probe, not from the restart point.
        float travelled = 0.0f;
        Vec3 origin     = position;

        for (int passThrough = 0; passThrough <= MaxPassThroughs; ++passThrough)
        {
          RayHit hit;
          if (!scene.bvh.Intersect(origin, direction, ProbeRayFar, hit))
          {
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

      validity.backfaceRatio = (float) validity.backfaceHits / (float) rayCount;

      // Buried: most of the sphere is the inside of some surface. Too close: the probe sits on top of
      // a face it was meant to measure the room from, so the surface fills its sphere and anything
      // interpolated with it is pulled towards the outside of that face.
      validity.bad = validity.backfaceRatio > params.backfaceThreshold ||
                     validity.nearestFrontDistance < minimumFront;

      return validity;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
