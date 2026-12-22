/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeRefine.h"

#include "GpuPathTracer.h"
#include "Logger.h"
#include "Threads.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <memory>
#include <queue>
#include <thread>
#include <unordered_map>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
      /** Corners of a box. */
      constexpr int BoxCorners           = 8;

      /**
       * Cells of the finer level the verification grid reaches past its brick on every side. The
       * trace fills, denoises and borders its slabs from neighbours, and a grid that stopped at the
       * brick's faces would read the edge of nothing there instead of the scene.
       */
      constexpr uint VerifyMarginCells   = 4;

      /** How far off the surface the visibility ray to a probe starts, in cells of the level. */
      constexpr float SurfaceOffsetCells = 0.02f;

      /** Surface points sampled per cell sized patch of a face, about four by four. */
      constexpr float PointsPerCellArea  = 16.0f;

      /** Most points one triangle takes, so a ground triangle many cells wide stays affordable. */
      constexpr uint MaxTriangleSamples  = 4096;

      /** Most points one octant keeps. */
      constexpr size_t MaxOctantPoints   = 2048;

      /**
       * How far, in world units, a face has to see into open space along at least one of a few
       * directions over its hemisphere to count as visible. A face pressed against another, or the
       * inside of a slit a couple of centimetres wide - a ceiling above the top of a beam that
       * nearly touches it - is not on screen, and the dark it reads must not vote or grade.
       */
      constexpr float ExposedDistance    = 0.1f;

      /** Tilt of the side rays of the exposure test off the normal. */
      constexpr float ExposedTilt        = 0.7071f;

      /** Volume weight a lookup needs for its value to count: below it the sky decides the pixel. */
      constexpr float MinLookupWeight    = 0.5f;

      struct SurfacePoint
      {
        Vec3 position = Vec3(0.0f);
        /** Geometric normal, turned to face the lattice point the surface was found from. */
        Vec3 normal   = Vec3(0.0f, 1.0f, 0.0f);
        /** Mean irradiance the level being split gives the point. */
        float coarse  = 0.0f;
        /** The level being split had no value here and handed the point to the sky. */
        bool missing  = false;
        /** The lookup puts occludedTapShare or more of its weight on probes the point can not see. */
        bool occluded = false;
      };

      struct OctantScan
      {
        Vec3 boxMin = Vec3(0.0f);
        Vec3 boxMax = Vec3(0.0f);
        std::vector<SurfacePoint> points;
        /** Face area each point stands for. */
        float areaPerPoint    = 0.0f;
        uint flagged          = 0;
        /** RefinePlacement::Geometry: a triangle reaches into the box, and about how much of it. */
        bool geometry         = false;
        float surfaceArea     = 0.0f;
        /** RefinePlacement::Feature: visible face area next to a feature smaller than the parent spacing. */
        float featureArea     = 0.0f;
        /** The child's cell area, the unit of ProbeRefineParams::minFeatureCells. */
        float featureCellArea = 0.0f;
        /** RefinePlacement::Feature with a plan: 1 when the plan keeps the octant, 0 when not, -1 no plan. */
        int planned           = -1;
      };

      /** A brick of the level being split, and the pool that holds that level's probes around it. */
      struct Unit
      {
        Vec3 boxMin = Vec3(0.0f);
        Vec3 boxMax = Vec3(0.0f);
        std::shared_ptr<const ProbeBrickPool> pool;
      };

      /** An octant that read enough wrong, waiting for the budget to decide. */
      struct Passed
      {
        ProbeRefinedRegion region;
        Unit next;
        /** With ProbeRefineParams::output: the octant's slab, border included. */
        std::shared_ptr<ProbeLevelBrick> slab;
      };

      /**
       * Cuts an octant's slab, border included, out of the dense grid of the trace that verified it.
       *
       * The dense grid, not the pool that trace built: that pool leaves out the bricks with no measured
       * probe, and its bricks do not line up with the octants (the trace has a margin), so a
       * level brick standing on a floor read its upper half - probes filled from the ones below, with
       * a value - as uncovered, and a character in front of it read the sky from the waist up.
       */
      std::shared_ptr<ProbeLevelBrick> CutLevelSlab(const ProbeVolumeData& dense,
                                                    const Vec3& octantMin,
                                                    const Vec3& poolBoxMin,
                                                    float baseBrickSize,
                                                    int level)
      {
        auto out              = std::make_shared<ProbeLevelBrick>();
        const float scale     = (float) std::pow((float) ProbeBrickPool::LevelSplit, (float) level);
        const float brickSize = baseBrickSize / scale;
        const float fineCell  = brickSize / (float) ProbeBrickPool::BrickProbes;

        out->level            = (uint) level;
        const Vec3 brick      = glm::round((octantMin - poolBoxMin) / brickSize);
        out->brick            = UVec3((uint) brick.x, (uint) brick.y, (uint) brick.z);

        const Vec3 offset     = glm::round((octantMin - dense.boxMin) / fineCell);
        const glm::ivec3 first((int) offset.x, (int) offset.y, (int) offset.z);

        const int slab      = (int) ProbeBrickPool::SlabSize;
        const size_t texels = (size_t) slab * slab * slab;
        out->texels.assign(texels * 4, 0);
        out->l1.assign(texels * 4 * ProbeBrickPool::L1Channels, 128);
        out->visibility.assign(texels * ProbeBrickPool::VisibilityWords, ProbeVisibilityOpenWord);
        for (int z = 0; z < slab; ++z)
        {
          for (int y = 0; y < slab; ++y)
          {
            for (int x = 0; x < slab; ++x)
            {
              uint16 texel[4];
              ubyte l1[ProbeBrickPool::L1Channels][4];
              const glm::ivec3 probe = first + glm::ivec3(x, y, z) - (int) ProbeBrickPool::BrickBorder;
              ReadProbeVolumeTexels(dense, probe, texel, l1);

              const size_t at = ((size_t) z * slab + y) * slab + x;
              ReadProbeVolumeVisibility(dense, probe, &out->visibility[at * ProbeBrickPool::VisibilityWords]);
              for (int c = 0; c < 4; ++c)
              {
                out->texels[at * 4 + c] = texel[c];
                for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
                {
                  out->l1[(channel * texels + at) * 4 + c] = l1[channel][c];
                }
              }
            }
          }
        }

        return out;
      }

      /**
       * Whether a level slab holds a probe with a value, its border included. One that does not is
       * nothing the shader can read: every tap it would answer with is dropped.
       */
      bool SlabHasValue(const ProbeLevelBrick& slab)
      {
        constexpr uint16 HalfSign = 0x8000u;
        for (size_t texel = 3; texel < slab.texels.size(); texel += 4)
        {
          const uint16 alpha = slab.texels[texel];
          if (alpha != 0 && (alpha & HalfSign) == 0)
          {
            return true;
          }
        }
        return false;
      }

      float MeanIrradiance(const Vec3& value) { return (value.x + value.y + value.z) / 3.0f; }

      /** The shading normal the path tracer and the validity test use, geometric when it cancels out. */
      Vec3 ShadingNormal(const Triangle& triangle, const RayHit& hit)
      {
        Vec3 normal = triangle.n0 * (1.0f - hit.u - hit.v) + triangle.n1 * hit.u + triangle.n2 * hit.v;
        if (glm::length(normal) > 1.0e-6f)
        {
          return glm::normalize(normal);
        }

        normal = glm::cross(triangle.p1 - triangle.p0, triangle.p2 - triangle.p0);
        return glm::length(normal) > 1.0e-6f ? glm::normalize(normal) : Vec3(0.0f, 1.0f, 0.0f);
      }

      /** How far the exposure rays look for the back of a face, in world units. */
      constexpr float EnclosedSearchDistance = 10.0f;

      /**
       * Whether a face point can be on screen: it sees open space, ExposedDistance far, along its
       * normal or tilted off it, and it is not inside a solid. The second matters for a face another
       * object covers without touching it - a wall behind a crate modelled without its back - whose
       * rays run a long way, but into the inside of the crate, where they meet the backs of its faces.
       */
      bool IsExposed(const BakeScene& scene, const Vec3& origin, const Vec3& normal)
      {
        const Vec3 helper       = std::fabs(normal.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f);
        const Vec3 tangent      = glm::normalize(glm::cross(normal, helper));
        const Vec3 bitangent    = glm::cross(normal, tangent);
        const Vec3 directions[] = {normal,
                                   glm::normalize(normal * ExposedTilt + tangent * ExposedTilt),
                                   glm::normalize(normal * ExposedTilt - tangent * ExposedTilt),
                                   glm::normalize(normal * ExposedTilt + bitangent * ExposedTilt),
                                   glm::normalize(normal * ExposedTilt - bitangent * ExposedTilt)};

        const std::vector<Triangle>& triangles = scene.triangles;
        bool open                              = false;
        int backHits                           = 0;
        for (const Vec3& direction : directions)
        {
          RayHit hit;
          if (!scene.bvh.Intersect(origin, direction, EnclosedSearchDistance, hit))
          {
            open = true;
            continue;
          }

          open = open || hit.t > ExposedDistance;
          if (glm::dot(ShadingNormal(triangles[hit.triangle], hit), direction) > 0.0f)
          {
            ++backHits;
          }
        }

        // Most of the hemisphere ending on the backs of faces is the inside of a solid.
        constexpr int EnclosedBackHits = 3;
        return open && backHits < EnclosedBackHits;
      }

      /**
       * The faces in the octant, sampled directly: area uniform points on every triangle that reaches
       * into it, on the side its shading normal faces.
       *
       * Rays cast from the lattice used to find them, and they found what a lattice can see - the
       * very thing the refinement is looking past. A window sill a few centimetres deep sat behind
       * the recess's back wall for every ray from the probes outside it and was never sampled, so the
       * one place the coarse lattice read wrong was the one place the scan did not look.
       *
       * A face pressed against another surface (a crate standing on the floor, a board against a
       * wall) or at the bottom of a slit is never on screen and is skipped, or the dark it reads
       * would vote for a refinement no pixel needs.
       *
       * @return The face area each point stands for.
       */
      float FindSurfacePoints(const BakeScene& scene,
                              const Mat4& transform,
                              const Mat4& inverse,
                              const OctantScan& octant,
                              float cell,
                              std::vector<SurfacePoint>& out)
      {
        // The octant's world bounds, for the triangle query.
        Vec3 worldMin(FLT_MAX);
        Vec3 worldMax(-FLT_MAX);
        for (int corner = 0; corner < BoxCorners; ++corner)
        {
          const Vec3 local(corner & 1 ? octant.boxMax.x : octant.boxMin.x,
                           corner & 2 ? octant.boxMax.y : octant.boxMin.y,
                           corner & 4 ? octant.boxMax.z : octant.boxMin.z);
          const Vec3 world = Vec3(transform * Vec4(local, 1.0f));
          worldMin         = glm::min(worldMin, world);
          worldMax         = glm::max(worldMax, world);
        }

        std::vector<uint> triangleIndices;
        scene.bvh.TrianglesInBox(worldMin, worldMax, triangleIndices);

        const std::vector<Triangle>& triangles = scene.triangles;
        const float density                    = PointsPerCellArea / (cell * cell);
        float areaPerPoint                     = 1.0f / density;
        const glm::ivec3 octantKey(glm::floor(octant.boxMin / cell));
        const uint64 octantSeed = ((uint64) (uint) octantKey.x * 73856093ULL) ^
                                  ((uint64) (uint) octantKey.y * 19349663ULL) ^
                                  ((uint64) (uint) octantKey.z * 83492791ULL);

        for (const uint index : triangleIndices)
        {
          const Triangle& triangle = triangles[index];
          const Vec3 cross         = glm::cross(triangle.p1 - triangle.p0, triangle.p2 - triangle.p0);
          const float doubleArea   = glm::length(cross);
          if (doubleArea <= 1.0e-10f)
          {
            continue;
          }

          const Vec3 geometric = cross / doubleArea;
          const uint count =
              (uint) glm::clamp(std::ceil(0.5f * doubleArea * density), 1.0f, (float) MaxTriangleSamples);

          // Seeded by the triangle and the octant, so a rerun samples the same points.
          Pcg32 rng(((uint64) index * 0x9e3779b97f4a7c15ULL) ^ octantSeed);

          for (uint sample = 0; sample < count; ++sample)
          {
            const float root = std::sqrt(rng.NextFloat());
            const float r2   = rng.NextFloat();

            RayHit at;
            at.u                  = root * (1.0f - r2);
            at.v                  = root * r2;
            const Vec3 position   = triangle.p0 * (1.0f - at.u - at.v) + triangle.p1 * at.u + triangle.p2 * at.v;
            const Vec3 pointLocal = Vec3(inverse * Vec4(position, 1.0f));
            if (glm::any(glm::lessThan(pointLocal, octant.boxMin)) ||
                glm::any(glm::greaterThan(pointLocal, octant.boxMax)))
            {
              continue;
            }

            const Vec3 normal = glm::dot(geometric, ShadingNormal(triangle, at)) < 0.0f ? -geometric : geometric;

            if (!IsExposed(scene, position + normal * (SurfaceOffsetCells * cell), normal))
            {
              continue;
            }

            SurfacePoint point;
            point.position = position;
            point.normal   = normal;
            out.push_back(point);
          }
        }

        // An even subset when a cluttered octant gives more than the scan needs.
        if (out.size() > MaxOctantPoints)
        {
          std::vector<SurfacePoint> subset;
          subset.reserve(MaxOctantPoints);
          for (size_t i = 0; i < MaxOctantPoints; ++i)
          {
            subset.push_back(out[i * out.size() / MaxOctantPoints]);
          }
          areaPerPoint *= (float) out.size() / (float) MaxOctantPoints;
          out           = std::move(subset);
        }

        return areaPerPoint;
      }

      /** Whether the interval [min, max] of the three projections misses [-radius, radius]. */
      bool Separated(float a, float b, float c, float radius)
      {
        return glm::min(a, glm::min(b, c)) > radius || glm::max(a, glm::max(b, c)) < -radius;
      }

      /**
       * Exact triangle against box test by separating axes (Akenine-Moller): the box's three axes,
       * the triangle's plane and the nine cross products of the edges with the box axes.
       */
      bool TriangleOverlapsBox(const Vec3& center, const Vec3& half, Vec3 v0, Vec3 v1, Vec3 v2)
      {
        v0              = v0 - center;
        v1              = v1 - center;
        v2              = v2 - center;

        const Vec3 tmin = glm::min(v0, glm::min(v1, v2));
        const Vec3 tmax = glm::max(v0, glm::max(v1, v2));
        if (glm::any(glm::greaterThan(tmin, half)) || glm::any(glm::lessThan(tmax, -half)))
        {
          return false;
        }

        const Vec3 edges[3] = {v1 - v0, v2 - v1, v0 - v2};
        for (const Vec3& edge : edges)
        {
          for (int axis = 0; axis < 3; ++axis)
          {
            Vec3 unit(0.0f);
            unit[axis]         = 1.0f;
            const Vec3 normal  = glm::cross(unit, edge);
            const float radius = glm::dot(half, glm::abs(normal));
            if (Separated(glm::dot(v0, normal), glm::dot(v1, normal), glm::dot(v2, normal), radius))
            {
              return false;
            }
          }
        }

        const Vec3 normal = glm::cross(edges[0], edges[1]);
        return std::fabs(glm::dot(normal, v0)) <= glm::dot(half, glm::abs(normal));
      }

      /**
       * RefinePlacement::Geometry's test: whether a triangle reaches into the octant, every triangle
       * of the scene counted the way APV voxelizes every contributing renderer. The area is the
       * octant's share of each such triangle, estimated by how much of the triangle's bounds the box
       * covers on each axis the triangle spans; it only orders the octants for a budget.
       */
      void FindOctantGeometry(const BakeScene& scene, const Mat4& transform, const Mat4& inverse, OctantScan& octant)
      {
        Vec3 worldMin(FLT_MAX);
        Vec3 worldMax(-FLT_MAX);
        for (int corner = 0; corner < BoxCorners; ++corner)
        {
          const Vec3 local(corner & 1 ? octant.boxMax.x : octant.boxMin.x,
                           corner & 2 ? octant.boxMax.y : octant.boxMin.y,
                           corner & 4 ? octant.boxMax.z : octant.boxMin.z);
          const Vec3 world = Vec3(transform * Vec4(local, 1.0f));
          worldMin         = glm::min(worldMin, world);
          worldMax         = glm::max(worldMax, world);
        }

        std::vector<uint> triangleIndices;
        scene.bvh.TrianglesInBox(worldMin, worldMax, triangleIndices);

        const std::vector<Triangle>& triangles = scene.triangles;
        const Vec3 center                      = 0.5f * (octant.boxMin + octant.boxMax);
        const Vec3 half                        = 0.5f * (octant.boxMax - octant.boxMin);
        for (const uint index : triangleIndices)
        {
          const Triangle& triangle = triangles[index];
          const Vec3 p0            = Vec3(inverse * Vec4(triangle.p0, 1.0f));
          const Vec3 p1            = Vec3(inverse * Vec4(triangle.p1, 1.0f));
          const Vec3 p2            = Vec3(inverse * Vec4(triangle.p2, 1.0f));
          if (!TriangleOverlapsBox(center, half, p0, p1, p2))
          {
            continue;
          }

          octant.geometry        = true;

          const Vec3 triangleMin = glm::min(p0, glm::min(p1, p2));
          const Vec3 triangleMax = glm::max(p0, glm::max(p1, p2));
          const Vec3 extent      = triangleMax - triangleMin;
          const Vec3 inside      = glm::min(triangleMax, octant.boxMax) - glm::max(triangleMin, octant.boxMin);
          float share            = 1.0f;
          for (int axis = 0; axis < 3; ++axis)
          {
            if (extent[axis] > 1.0e-6f)
            {
              share *= glm::clamp(inside[axis] / extent[axis], 0.0f, 1.0f);
            }
          }

          const float area    = 0.5f * glm::length(glm::cross(triangle.p1 - triangle.p0, triangle.p2 - triangle.p0));
          octant.surfaceArea += area * share;
        }
      }

      /** A face turned at least this far up is ground: with nothing under it, it is not a sheet. */
      constexpr float GroundNormalY     = 0.7f;

      /** Offset of the feature rays off the face, in world units. */
      constexpr float FeatureRayOffset  = 1.0e-3f;

      /**
       * Feature points are sampled at this many cells of the child's spacing per point side: a
       * quarter of the verification density, which is plenty to measure an area of a cell or more.
       */
      constexpr float FeaturePointCells = 2.0f;

      /**
       * RefinePlacement::Feature's measure: the visible face area in the octant that stands next to
       * a feature smaller than `coarseCell`, the spacing of the level being split. Two rays a point:
       *
       * - behind the face (-n), the solid's thickness: a back face hit is the far side of a solid;
       *   a front face hit, or nothing for a face that is not ground, is a sheet with no inside -
       *   a plane wall, a fence, a roof, a bridge deck - and counts as thickness zero. A lattice of
       *   coarseCell puts probes on both sides of anything thinner and interpolates through it.
       * - in front of it (+n), the gap: the free space before the next surface, a ceiling over a
       *   floor, the underside of a container over the ground. A gap narrower than a cell has no
       *   probe of its own.
       *
       * Open ground and the face of a large solid have neither, so they stay at the coarser level.
       */
      void MeasureFeatures(const BakeScene& scene,
                           const Mat4& transform,
                           const Mat4& inverse,
                           float coarseCell,
                           float fineCell,
                           OctantScan& octant)
      {
        Vec3 worldMin(FLT_MAX);
        Vec3 worldMax(-FLT_MAX);
        for (int corner = 0; corner < BoxCorners; ++corner)
        {
          const Vec3 local(corner & 1 ? octant.boxMax.x : octant.boxMin.x,
                           corner & 2 ? octant.boxMax.y : octant.boxMin.y,
                           corner & 4 ? octant.boxMax.z : octant.boxMin.z);
          const Vec3 world = Vec3(transform * Vec4(local, 1.0f));
          worldMin         = glm::min(worldMin, world);
          worldMax         = glm::max(worldMax, world);
        }

        std::vector<uint> triangleIndices;
        scene.bvh.TrianglesInBox(worldMin, worldMax, triangleIndices);

        // Each point stands for its own triangle's share: a small triangle takes one point for its
        // own small area, not the area a point stands for on a large one.
        const float pointCell                  = fineCell * FeaturePointCells;
        const float density                    = 1.0f / (pointCell * pointCell);
        const std::vector<Triangle>& triangles = scene.triangles;
        float featureArea                      = 0.0f;
        for (const uint index : triangleIndices)
        {
          const Triangle& triangle = triangles[index];
          const Vec3 cross         = glm::cross(triangle.p1 - triangle.p0, triangle.p2 - triangle.p0);
          const float doubleArea   = glm::length(cross);
          if (doubleArea <= 1.0e-10f)
          {
            continue;
          }

          const Vec3 geometric = cross / doubleArea;
          const float area     = 0.5f * doubleArea;
          const uint count     = (uint) glm::clamp(std::ceil(area * density), 1.0f, (float) MaxTriangleSamples);
          const float share    = area / (float) count;
          Pcg32 rng((uint64) index * 0x9e3779b97f4a7c15ULL);

          for (uint sample = 0; sample < count; ++sample)
          {
            const float root = std::sqrt(rng.NextFloat());
            const float r2   = rng.NextFloat();
            RayHit at;
            at.u                  = root * (1.0f - r2);
            at.v                  = root * r2;
            const Vec3 position   = triangle.p0 * (1.0f - at.u - at.v) + triangle.p1 * at.u + triangle.p2 * at.v;
            const Vec3 pointLocal = Vec3(inverse * Vec4(position, 1.0f));
            if (glm::any(glm::lessThan(pointLocal, octant.boxMin)) ||
                glm::any(glm::greaterThan(pointLocal, octant.boxMax)))
            {
              continue;
            }

            const Vec3 n = glm::dot(geometric, ShadingNormal(triangle, at)) < 0.0f ? -geometric : geometric;
            if (!IsExposed(scene, position + n * (SurfaceOffsetCells * fineCell), n))
            {
              continue;
            }

            float gap = FLT_MAX;
            RayHit front;
            if (scene.bvh.Intersect(position + n * FeatureRayOffset, n, coarseCell, front))
            {
              gap = front.t;
            }

            float thickness = FLT_MAX;
            RayHit back;
            if (scene.bvh.Intersect(position - n * FeatureRayOffset, -n, coarseCell, back))
            {
              const bool farSide = glm::dot(ShadingNormal(triangles[back.triangle], back), -n) > 0.0f;
              if (farSide)
              {
                thickness = back.t;
              }
              else if (back.t > fineCell)
              {
                // A sheet with open space behind it, wider than a child cell: a roof, a deck, a plane wall.
                thickness = 0.0f;
              }
              // Otherwise a sheet laid on another surface - a road, a slab, a decal on the ground - with
              // no room for a probe between the two: no feature of its own.
            }
            else if (n.y < GroundNormalY)
            {
              thickness = 0.0f;
            }

            if (glm::min(gap, thickness) < coarseCell)
            {
              featureArea += share;
            }
          }
        }

        octant.featureArea = featureArea;
      }

      /**
       * Looks the octant's points up in the level being split and counts those whose lookup leans on
       * probes they can not see, or that the level hands to the sky.
       */
      void ScanOctant(const BakeScene& scene,
                      const ProbeBrickPool& pool,
                      const ProbeRefineParams& params,
                      float cell,
                      OctantScan& octant)
      {
        std::vector<SurfacePoint> kept;
        kept.reserve(octant.points.size());

        for (SurfacePoint point : octant.points)
        {
          ProbeSampleTaps taps;
          float weight     = 0.0f;
          const Vec3 value = SampleProbeBrickPoolCPU(pool, point.position, point.normal, &weight, 1.0f, &taps);
          // A point the level hands to the sky is kept: it is the worst read there is - the sky's
          // light on a ceiling in a gap the lattice has no probe in - and the next level may have one.
          // Dropping it left the octant without the very points that made it wrong.
          if (weight < MinLookupWeight)
          {
            point.missing = true;
            ++octant.flagged;
            kept.push_back(point);
            continue;
          }

          point.coarse      = MeanIrradiance(value);

          const Vec3 origin = point.position + point.normal * (SurfaceOffsetCells * cell);
          float total       = 0.0f;
          float hidden      = 0.0f;
          for (int tap = 0; tap < taps.count; ++tap)
          {
            total                += taps.weights[tap];

            const Vec3 toProbe    = taps.positions[tap] - origin;
            const float distance  = glm::length(toProbe);
            if (distance > 1.0e-4f &&
                scene.bvh.Occluded(origin, toProbe / distance, distance, &scene.materialsPassingLight))
            {
              hidden += taps.weights[tap];
            }
          }

          if (total > 0.0f && hidden > params.occludedTapShare * total)
          {
            point.occluded = true;
            ++octant.flagged;
          }

          kept.push_back(point);
        }

        octant.points = std::move(kept);
      }

      /** Side of the boxes the grading samples the volume's faces in, and the spacing its points stand for. */
      constexpr float GradeBoxSize   = 2.4f;
      constexpr float GradePointCell = 0.3f;

      /** Whether the verification measures the octant. */
      bool IsCandidate(const OctantScan& scan, const ProbeRefineParams& params)
      {
        if (params.placement == RefinePlacement::Geometry)
        {
          return scan.geometry;
        }

        if (params.placement == RefinePlacement::Feature)
        {
          if (scan.planned >= 0)
          {
            return scan.planned == 1;
          }
          return scan.featureArea > 0.0f && scan.featureArea >= params.minFeatureCells * scan.featureCellArea;
        }

        return params.onlyOccluded ? scan.flagged > 0 : !scan.points.empty();
      }

      bool Wrong(float coarse, float fine, const ProbeRefineParams& params)
      {
        const float low  = glm::min(coarse, fine);
        const float high = glm::max(coarse, fine);
        return high - low > params.errorAbsolute && high > params.errorRatio * low;
      }

      /**
       * How many times the smallest error a wrong read counts: the contrast between the two reads in
       * steps of errorRatio, so a corner read twelve times too bright weighs about four times a patch
       * read twice too bright. The eye judges a change in light by its ratio, which is why the log;
       * without the weight a narrow corner leaking the sun never reached minWrongArea, however bright.
       */
      float ErrorWeight(float coarse, float fine, bool missing, const ProbeRefineParams& params)
      {
        const float maxWeight = glm::max(params.maxErrorWeight, 1.0f);
        if (missing)
        {
          return maxWeight;
        }

        const float low   = glm::max(glm::min(coarse, fine), 1.0e-4f);
        const float high  = glm::max(coarse, fine);
        const float steps = std::log(high / low) / std::log(glm::max(params.errorRatio, 1.01f));
        return glm::clamp(steps, 1.0f, maxWeight);
      }

      double SecondsSince(const std::chrono::steady_clock::time_point& start)
      {
        return std::chrono::duration_cast<std::chrono::duration<double>>(std::chrono::steady_clock::now() - start)
            .count();
      }
    } // namespace

    namespace
    {
      /** Reads a point from the finest level that holds a brick around it, the base when none does. */
      Vec3 SampleComposite(const std::vector<std::vector<Unit>>& levelUnits,
                           const ProbeBrickPool& basePool,
                           const Vec3& local,
                           const Vec3& position,
                           const Vec3& normal,
                           float* weight,
                           size_t& answered)
      {
        for (size_t level = levelUnits.size(); level-- > 1;)
        {
          for (const Unit& unit : levelUnits[level])
          {
            if (glm::all(glm::greaterThanEqual(local, unit.boxMin)) && glm::all(glm::lessThanEqual(local, unit.boxMax)))
            {
              answered = level;
              return SampleProbeBrickPoolCPU(*unit.pool, position, normal, weight);
            }
          }
        }

        answered = 0;
        return SampleProbeBrickPoolCPU(basePool, position, normal, weight);
      }

      void GradeComposite(const BakeScene& scene,
                          const ProbeBrickPool& basePool,
                          const std::vector<std::vector<Unit>>& levelUnits,
                          const ProbeBrickPool& reference,
                          const ProbeRefineParams& params,
                          const ProbeBrickPool* output,
                          ProbeRefineReport& report)
      {
        const Mat4 transform = basePool.transform;
        const Mat4 inverse   = glm::inverse(transform);
        const glm::ivec3 boxes(glm::ceil((basePool.boxMax - basePool.boxMin) / GradeBoxSize));
        const size_t boxCount = (size_t) boxes.x * boxes.y * boxes.z;

        std::vector<float> graded(boxCount, 0.0f);
        std::vector<float> baseWrong(boxCount, 0.0f);
        std::vector<float> compositeWrong(boxCount, 0.0f);
        std::vector<float> outputWrong(boxCount, 0.0f);

        const size_t levels = levelUnits.size();
        std::vector<float> gradedByLevel(boxCount * levels, 0.0f);
        std::vector<float> wrongByLevel(boxCount * levels, 0.0f);
        std::vector<std::vector<ProbeGradedPoint>> wrongPoints(boxCount);

        // The volume grading's per box sums: samples, base wrong, levels wrong, the two log errors.
        struct VolumeSums
        {
          size_t samples     = 0;
          size_t baseWrong   = 0;
          size_t levelsWrong = 0;
          double baseLog     = 0.0;
          double levelsLog   = 0.0;
        };

        std::vector<VolumeSums> volumeSums(boxCount);

        // Only the boxes the reference covers can be graded; the rest would sample faces for nothing.
        Vec3 referenceMin(FLT_MAX);
        Vec3 referenceMax(-FLT_MAX);
        for (int corner = 0; corner < BoxCorners; ++corner)
        {
          const Vec3 local(corner & 1 ? reference.boxMax.x : reference.boxMin.x,
                           corner & 2 ? reference.boxMax.y : reference.boxMin.y,
                           corner & 4 ? reference.boxMax.z : reference.boxMin.z);
          const Vec3 world = Vec3(reference.transform * Vec4(local, 1.0f));
          referenceMin     = glm::min(referenceMin, world);
          referenceMax     = glm::max(referenceMax, world);
        }

        using poolstl::iota_iter;
        std::for_each(
            TKExecByConditional(true, WorkerManager::BulkPool),
            iota_iter<size_t>(0),
            iota_iter<size_t>(boxCount),
            [&](size_t index)
            {
              const glm::ivec3 b((int) (index % boxes.x),
                                 (int) ((index / boxes.x) % boxes.y),
                                 (int) (index / ((size_t) boxes.x * boxes.y)));
              OctantScan box;
              box.boxMin = basePool.boxMin + Vec3(b) * GradeBoxSize;
              box.boxMax = glm::min(box.boxMin + Vec3(GradeBoxSize), basePool.boxMax);

              {
                const Vec3 worldA = Vec3(transform * Vec4(box.boxMin, 1.0f));
                const Vec3 worldB = Vec3(transform * Vec4(box.boxMax, 1.0f));
                const Vec3 lo     = glm::min(worldA, worldB);
                const Vec3 hi     = glm::max(worldA, worldB);
                if (glm::any(glm::greaterThan(lo, referenceMax)) || glm::any(glm::lessThan(hi, referenceMin)))
                {
                  return;
                }
              }

              std::vector<SurfacePoint> points;
              const float area = FindSurfacePoints(scene, transform, inverse, box, GradePointCell, points);

              for (const SurfacePoint& point : points)
              {
                float truthWeight = 0.0f;
                const float truth =
                    MeanIrradiance(SampleProbeBrickPoolCPU(reference, point.position, point.normal, &truthWeight));
                if (truthWeight < MinLookupWeight)
                {
                  continue;
                }

                const Vec3 local = Vec3(inverse * Vec4(point.position, 1.0f));
                float baseWeight = 0.0f;
                const float base =
                    MeanIrradiance(SampleProbeBrickPoolCPU(basePool, point.position, point.normal, &baseWeight));
                float levelWeight = 0.0f;
                size_t answered   = 0;
                const float level = MeanIrradiance(
                    SampleComposite(levelUnits, basePool, local, point.position, point.normal, &levelWeight, answered));
                gradedByLevel[index * levels + answered] += area;

                if (output != nullptr)
                {
                  float outputWeight = 0.0f;
                  const float read =
                      MeanIrradiance(SampleProbeBrickPoolCPU(*output, point.position, point.normal, &outputWeight));
                  if (outputWeight < MinLookupWeight || Wrong(read, truth, params))
                  {
                    outputWrong[index] += area;
                  }
                }

                // The air above an upward face, where a character stands and reads the volume.
                if (point.normal.y >= GroundNormalY)
                {
                  const float heights[] = {0.5f, 1.2f, 1.8f};
                  const Vec3 axes[]     = {Vec3(1.0f, 0.0f, 0.0f),
                                           Vec3(-1.0f, 0.0f, 0.0f),
                                           Vec3(0.0f, 1.0f, 0.0f),
                                           Vec3(0.0f, -1.0f, 0.0f),
                                           Vec3(0.0f, 0.0f, 1.0f),
                                           Vec3(0.0f, 0.0f, -1.0f)};
                  const Vec3 up(0.0f, 1.0f, 0.0f);
                  for (const float height : heights)
                  {
                    if (scene.bvh.Occluded(point.position + up * FeatureRayOffset, up, height))
                    {
                      break;
                    }

                    const Vec3 air = point.position + up * height;
                    for (const Vec3& axis : axes)
                    {
                      float tw             = 0.0f;
                      const float truthAir = MeanIrradiance(SampleProbeBrickPoolCPU(reference, air, axis, &tw));
                      if (tw < MinLookupWeight)
                      {
                        continue;
                      }

                      float bw              = 0.0f;
                      const float baseAir   = MeanIrradiance(SampleProbeBrickPoolCPU(basePool, air, axis, &bw));
                      float lw              = 0.0f;
                      size_t airLevel       = 0;
                      const float levelsAir = output != nullptr
                                                  ? MeanIrradiance(SampleProbeBrickPoolCPU(*output, air, axis, &lw))
                                                  : MeanIrradiance(SampleComposite(levelUnits,
                                                                                   basePool,
                                                                                   Vec3(inverse * Vec4(air, 1.0f)),
                                                                                   air,
                                                                                   axis,
                                                                                   &lw,
                                                                                   airLevel));
                      VolumeSums& sums      = volumeSums[index];
                      ++sums.samples;
                      const float floorValue = 1.0e-3f;
                      const double truthLog  = std::log(glm::max(truthAir, floorValue));
                      sums.baseLog +=
                          std::fabs(std::log(glm::max(bw < MinLookupWeight ? 0.0f : baseAir, floorValue)) - truthLog);
                      sums.levelsLog +=
                          std::fabs(std::log(glm::max(lw < MinLookupWeight ? 0.0f : levelsAir, floorValue)) - truthLog);
                      sums.baseWrong   += (bw < MinLookupWeight || Wrong(baseAir, truthAir, params)) ? 1 : 0;
                      sums.levelsWrong += (lw < MinLookupWeight || Wrong(levelsAir, truthAir, params)) ? 1 : 0;
                    }
                  }
                }

                graded[index] += area;
                // A point the volume hands to the sky is as wrong as a wrong read.
                if (baseWeight < MinLookupWeight || Wrong(base, truth, params))
                {
                  baseWrong[index] += area;
                }
                if (levelWeight < MinLookupWeight || Wrong(level, truth, params))
                {
                  compositeWrong[index]                   += area;
                  wrongByLevel[index * levels + answered] += area;
                  if (params.keepWrongPoints)
                  {
                    ProbeGradedPoint graded;
                    graded.position = point.position;
                    graded.normal   = point.normal;
                    graded.level    = (int) answered;
                    graded.read     = level;
                    graded.truth    = truth;
                    wrongPoints[index].push_back(graded);
                  }
                }
              }
            });

        report.gradedAreaByLevel.assign(levels, 0.0f);
        report.wrongAreaByLevel.assign(levels, 0.0f);
        for (size_t index = 0; index < boxCount; ++index)
        {
          for (size_t level = 0; level < levels; ++level)
          {
            report.gradedAreaByLevel[level] += gradedByLevel[index * levels + level];
            report.wrongAreaByLevel[level]  += wrongByLevel[index * levels + level];
          }

          report.wrongPoints.insert(report.wrongPoints.end(), wrongPoints[index].begin(), wrongPoints[index].end());
          report.gradedArea           += graded[index];
          report.volumeSamples        += volumeSums[index].samples;
          report.volumeBaseWrong      += volumeSums[index].baseWrong;
          report.volumeLevelsWrong    += volumeSums[index].levelsWrong;
          report.volumeBaseLogError   += volumeSums[index].baseLog;
          report.volumeLevelsLogError += volumeSums[index].levelsLog;
          report.baseWrongArea        += baseWrong[index];
          report.compositeWrongArea   += compositeWrong[index];
          report.outputWrongArea       = (output != nullptr ? glm::max(report.outputWrongArea, 0.0f) : -1.0f) +
                                         (output != nullptr ? outputWrong[index] : 0.0f);
        }
      }
    } // namespace

    namespace
    {
      /** Whether an octant reaches into the box the author drew; true when the request has none. */
      bool InFocus(const BakeRequest& request, const Vec3& boxMin, const Vec3& boxMax)
      {
        if (!request.HasFocus())
        {
          return true;
        }

        return glm::all(glm::lessThan(boxMin, request.focusMax)) &&
               glm::all(glm::greaterThan(boxMax, request.focusMin));
      }

      /** An octant's lattice position at its level, packed: 21 bits an axis. */
      uint64 OctantKey(const Vec3& boxMin, const Vec3& poolMin, float size)
      {
        const glm::ivec3 k(glm::round((boxMin - poolMin) / size));
        return ((uint64) (uint) k.x & 0x1fffffULL) | (((uint64) (uint) k.y & 0x1fffffULL) << 21) |
               (((uint64) (uint) k.z & 0x1fffffULL) << 42);
      }

      /** The octants RefinePlacement::Feature keeps, per level (index 0 is level 1), with their feature area. */
      using FeaturePlan = std::vector<std::unordered_map<uint64, float>>;

      /**
       * RefinePlacement::Feature's first pass: the whole octree is built from the geometry alone,
       * nothing traced. Every level splits the octants the level above passed (a feature thinner
       * than the parent spacing over minFeatureCells), down to params.levels.
       *
       * Then the bricks are handed out over the whole tree at once, not a level at a time: a budget
       * spent coarse first filled the middle level everywhere and never reached the finest level at a
       * thin wall. An octant can only be kept after its parent, so the greedy pick ranks each octant
       * by the best mean feature area a brick along a path down from it buys - a parent with little
       * of its own still goes early when it opens the way to a child holding a fence.
       */
      FeaturePlan BuildFeaturePlan(const BakeScene& scene,
                                   const BakeRequest& request,
                                   const Mat4& transform,
                                   const Mat4& inverse,
                                   const std::vector<Vec3>& baseMins,
                                   const Vec3& poolMin,
                                   float baseCell,
                                   const ProbeRefineParams& params)
      {
        struct Node
        {
          Vec3 boxMin       = Vec3(0.0f);
          int level         = 0;
          int parent        = -1;
          float featureArea = 0.0f;
          std::vector<int> children;
          /** Best path down from the node: feature area summed and bricks on it. */
          float bestSum  = 0.0f;
          int bestLength = 1;
        };

        const int split      = (int) ProbeBrickPool::LevelSplit;
        const int childCount = split * split * split;
        std::vector<Node> nodes;
        std::vector<int> frontier;
        std::vector<Vec3> frontierMins = baseMins;
        std::vector<int> frontierIds(baseMins.size(), -1);

        float cell = baseCell;
        for (int level = 1; level <= params.levels && !frontierMins.empty(); ++level)
        {
          const float fineCell  = cell / (float) split;
          const float childSize = fineCell * ProbeBrickPool::BrickProbes;
          std::vector<OctantScan> scans(frontierMins.size() * childCount);

          using poolstl::iota_iter;
          std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                        iota_iter<size_t>(0),
                        iota_iter<size_t>(scans.size()),
                        [&](size_t index)
                        {
                          const int child  = (int) (index % childCount);
                          OctantScan& scan = scans[index];
                          const Vec3 corner((float) (child % split),
                                            (float) ((child / split) % split),
                                            (float) (child / (split * split)));
                          scan.boxMin          = frontierMins[index / childCount] + corner * childSize;
                          scan.boxMax          = scan.boxMin + Vec3(childSize);
                          scan.featureCellArea = fineCell * fineCell;
                          if (!InFocus(request, scan.boxMin, scan.boxMax))
                          {
                            return;
                          }
                          FindOctantGeometry(scene, transform, inverse, scan);
                          if (scan.geometry)
                          {
                            MeasureFeatures(scene, transform, inverse, cell, fineCell, scan);
                          }
                        });

          std::vector<Vec3> nextMins;
          std::vector<int> nextIds;
          for (size_t index = 0; index < scans.size(); ++index)
          {
            const OctantScan& scan = scans[index];
            if (!IsCandidate(scan, params))
            {
              continue;
            }

            Node node;
            node.boxMin      = scan.boxMin;
            node.level       = level;
            node.parent      = frontierIds[index / childCount];
            node.featureArea = scan.featureArea;
            const int id     = (int) nodes.size();
            if (node.parent >= 0)
            {
              nodes[node.parent].children.push_back(id);
            }
            nodes.push_back(node);
            nextMins.push_back(scan.boxMin);
            nextIds.push_back(id);
          }

          frontierMins = std::move(nextMins);
          frontierIds  = std::move(nextIds);
          cell         = fineCell;
        }

        // Best mean along a path down, children before parents (they were appended after them).
        for (size_t i = nodes.size(); i-- > 0;)
        {
          Node& node      = nodes[i];
          node.bestSum    = node.featureArea;
          node.bestLength = 1;
          for (const int child : node.children)
          {
            const float sum  = node.featureArea + nodes[child].bestSum;
            const int length = 1 + nodes[child].bestLength;
            if (sum / (float) length > node.bestSum / (float) node.bestLength)
            {
              node.bestSum    = sum;
              node.bestLength = length;
            }
          }
        }

        FeaturePlan plan(params.levels);
        const size_t budget = params.maxAddedBricks > 0 ? params.maxAddedBricks : nodes.size();

        using Entry         = std::pair<float, int>;
        std::priority_queue<Entry> open;
        for (size_t i = 0; i < nodes.size(); ++i)
        {
          if (nodes[i].parent < 0)
          {
            open.push({nodes[i].bestSum / (float) nodes[i].bestLength, (int) i});
          }
        }

        size_t taken = 0;
        while (!open.empty() && taken < budget)
        {
          const int id = open.top().second;
          open.pop();
          const Node& node = nodes[id];
          const float size = baseCell * ProbeBrickPool::BrickProbes / std::pow((float) split, (float) node.level);
          plan[node.level - 1][OctantKey(node.boxMin, poolMin, size)] = node.featureArea;
          ++taken;
          for (const int child : node.children)
          {
            open.push({nodes[child].bestSum / (float) nodes[child].bestLength, child});
          }
        }

        TK_LOG("Probe refine: feature plan holds %zu octants over %d levels, %zu taken.",
               nodes.size(),
               params.levels,
               taken);
        return plan;
      }
    } // namespace

    namespace
    {
      /** Heights above the ground a character is lit at. The grading reads the same ones. */
      constexpr float StandingHeights[]  = {0.5f, 1.2f, 1.8f};

      /** The directions a standing point is read along. */
      const Vec3 StandingAxes[]          = {Vec3(1.0f, 0.0f, 0.0f),
                                            Vec3(-1.0f, 0.0f, 0.0f),
                                            Vec3(0.0f, 1.0f, 0.0f),
                                            Vec3(0.0f, -1.0f, 0.0f),
                                            Vec3(0.0f, 0.0f, 1.0f),
                                            Vec3(0.0f, 0.0f, -1.0f)};

      constexpr size_t StandingAxisCount = 6;

      /**
       * Points in the box a character can stand at: over a grid of columns `step` apart, StandingHeights
       * above every upward face with clear air over it. World space. Columns rather than points on the
       * triangles, so a ground triangle as large as the map is sampled as densely as a stair.
       */
      void FindStandingPoints(const BakeScene& scene,
                              const Mat4& transform,
                              const Vec3& boxMin,
                              const Vec3& boxMax,
                              float step,
                              std::vector<Vec3>& out)
      {
        // Floors met on the way down a column, and how far past a face the walk goes on.
        constexpr int MaxFloors  = 32;
        constexpr float WalkStep = 1.0e-3f;

        const Mat4 inverse       = glm::inverse(transform);
        const Vec3 up(0.0f, 1.0f, 0.0f);
        const float tallest = StandingHeights[std::size(StandingHeights) - 1];
        const int columnsX  = glm::max(1, (int) glm::round((boxMax.x - boxMin.x) / step));
        const int columnsZ  = glm::max(1, (int) glm::round((boxMax.z - boxMin.z) / step));
        const float length  = boxMax.y - StandingHeights[0] - (boxMin.y - tallest);
        for (int column = 0; column < columnsX * columnsZ; ++column)
        {
          const Vec3 topLocal(boxMin.x + ((float) (column % columnsX) + 0.5f) * step,
                              boxMax.y - StandingHeights[0],
                              boxMin.z + ((float) (column / columnsX) + 0.5f) * step);
          const Vec3 top = Vec3(transform * Vec4(topLocal, 1.0f));

          float start    = 0.0f;
          for (int floor = 0; floor < MaxFloors && start < length; ++floor)
          {
            RayHit hit;
            if (!scene.bvh.Intersect(top - up * start, -up, length - start, hit))
            {
              break;
            }

            const Vec3 ground       = top - up * (start + hit.t);
            start                  += hit.t + WalkStep;

            const Triangle& tri     = scene.triangles[hit.triangle];
            const Vec3 cross        = glm::cross(tri.p1 - tri.p0, tri.p2 - tri.p0);
            const float doubleArea  = glm::length(cross);
            if (doubleArea <= 1.0e-10f || glm::abs(cross.y) < GroundNormalY * doubleArea ||
                ShadingNormal(tri, hit).y <= 0.0f || !IsExposed(scene, ground + up * WalkStep, up))
            {
              continue;
            }

            for (const float height : StandingHeights)
            {
              if (scene.bvh.Occluded(ground + up * WalkStep, up, height, &scene.materialsPassingLight))
              {
                break;
              }

              const Vec3 point = ground + up * height;
              const Vec3 local = Vec3(inverse * Vec4(point, 1.0f));
              if (glm::all(glm::greaterThanEqual(local, boxMin)) && glm::all(glm::lessThan(local, boxMax)))
              {
                out.push_back(point);
              }
            }
          }
        }
      }

      /** RefinePlacement::Light's choice among the bricks the levels traced. */
      struct LightChoice
      {
        /** Per brick, every level's after another from level 1 on: whether the budget takes it. */
        std::vector<uint8> kept;
        /** Per brick: the error in the air it takes away from the level above. */
        std::vector<float> gain;
      };

      /**
       * Spends `budget` bricks where they correct the light characters stand in.
       *
       * Every standing point is read at each level that covers it and compared with the finest one. What
       * a level reads better than the one above it is credited to its brick. A level is never compared
       * with its neighbour alone: two coarse levels that both see none of their probes agree, both wrong.
       *
       * A brick needs its parent, so the pick is of the best mean gain over a brick and the part of its
       * tree that raises the mean (Horn's rule for a tree of precedences), not of the best brick.
       */
      LightChoice ChooseByLight(const BakeScene& scene,
                                const Mat4& transform,
                                const ProbeBrickPool& basePool,
                                const std::vector<std::vector<Unit>>& levelUnits,
                                const std::vector<float>& featureAreas,
                                float baseBrickSize,
                                size_t budget,
                                const ProbeRefineParams& params)
      {
        // Columns of standing points per cell of the finest level around, along an axis.
        constexpr float ColumnsPerCell   = 2.0f;
        // Bricks that correct nothing are taken last, by their feature area.
        constexpr float FeatureTieWeight = 1.0e-6f;
        // Contrast steps past which a wrong read counts no more.
        constexpr float MaxSeveritySteps = 6.0f;
        // Light below which a contrast is not worth telling apart.
        constexpr float DarkFloor        = 1.0e-3f;

        struct Node
        {
          const Unit* unit = nullptr;
          size_t level     = 0;
          int parent       = -1;
          std::vector<int> children;
        };

        std::vector<Node> nodes;
        std::vector<std::unordered_map<uint64, int>> byKey(levelUnits.size());
        const auto sizeOf = [&](size_t level)
        { return baseBrickSize / std::pow((float) ProbeBrickPool::LevelSplit, (float) level); };
        const auto brickAt = [&](size_t level, const Vec3& local) -> int
        {
          if (level >= levelUnits.size())
          {
            return -1;
          }
          const float size = sizeOf(level);
          const Vec3 min   = basePool.boxMin + glm::floor((local - basePool.boxMin) / size) * size;
          const auto found = byKey[level].find(OctantKey(min, basePool.boxMin, size));
          return found != byKey[level].end() ? found->second : -1;
        };

        for (size_t level = 1; level < levelUnits.size(); ++level)
        {
          for (const Unit& unit : levelUnits[level])
          {
            Node node;
            node.unit    = &unit;
            node.level   = level;
            node.parent  = level > 1 ? brickAt(level - 1, 0.5f * (unit.boxMin + unit.boxMax)) : -1;
            const int id = (int) nodes.size();
            if (node.parent >= 0)
            {
              nodes[node.parent].children.push_back(id);
            }
            byKey[level][OctantKey(unit.boxMin, basePool.boxMin, sizeOf(level))] = id;
            nodes.push_back(node);
          }
        }

        const auto errorOf = [&](float read, float weight, float truth) -> float
        {
          float steps = MaxSeveritySteps;
          if (weight >= MinLookupWeight)
          {
            if (!Wrong(read, truth, params))
            {
              return 0.0f;
            }
            const float low  = glm::max(glm::min(read, truth), DarkFloor);
            const float high = glm::max(glm::max(read, truth), DarkFloor);
            steps            = std::log(high / low) / std::log(glm::max(params.errorRatio, 1.01f));
            steps            = glm::clamp(steps, 1.0f, MaxSeveritySteps);
          }
          return std::pow(steps, params.lightSeverity);
        };

        // Each brick measures the points no finer brick covers, and credits its parents along with itself.
        using Chain = std::array<float, ProbeBrickPool::MaxLevels + 1>;
        std::vector<Chain> credits(nodes.size(), Chain {});
        const Mat4 inverse = glm::inverse(transform);

        using poolstl::iota_iter;
        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<size_t>(0),
                      iota_iter<size_t>(nodes.size()),
                      [&](size_t index)
                      {
                        if (params.cancel != nullptr && params.cancel->load())
                        {
                          return;
                        }

                        const Node& node                                           = nodes[index];
                        const ProbeBrickPool* pools[ProbeBrickPool::MaxLevels + 1] = {&basePool};
                        for (int at = (int) index; at >= 0; at = nodes[at].parent)
                        {
                          pools[nodes[at].level] = nodes[at].unit->pool.get();
                        }

                        const float step = sizeOf(node.level) / ((float) ProbeBrickPool::BrickProbes * ColumnsPerCell);
                        std::vector<Vec3> points;
                        FindStandingPoints(scene, transform, node.unit->boxMin, node.unit->boxMax, step, points);

                        const float share = step * step / (float) StandingAxisCount;
                        for (const Vec3& point : points)
                        {
                          if (brickAt(node.level + 1, Vec3(inverse * Vec4(point, 1.0f))) >= 0)
                          {
                            continue;
                          }

                          for (const Vec3& axis : StandingAxes)
                          {
                            float weight = 0.0f;
                            const float truth =
                                MeanIrradiance(SampleProbeBrickPoolCPU(*pools[node.level], point, axis, &weight));
                            if (weight < MinLookupWeight)
                            {
                              continue;
                            }

                            float above = 0.0f;
                            for (size_t level = 0; level <= node.level; ++level)
                            {
                              float error = 0.0f;
                              if (level < node.level)
                              {
                                float readWeight = 0.0f;
                                const float read =
                                    MeanIrradiance(SampleProbeBrickPoolCPU(*pools[level], point, axis, &readWeight));
                                error = errorOf(read, readWeight, truth);
                              }
                              if (level > 0)
                              {
                                credits[index][level] += (above - error) * share;
                              }
                              above = error;
                            }
                          }
                        }
                      });

        LightChoice choice;
        choice.kept.assign(nodes.size(), 0);
        choice.gain.assign(nodes.size(), 0.0f);
        for (size_t index = 0; index < nodes.size(); ++index)
        {
          for (int at = (int) index; at >= 0; at = nodes[at].parent)
          {
            choice.gain[at] += credits[index][nodes[at].level];
          }
        }

        // A bundle is a brick and the bundles under it that raise its mean, parents first in `members`.
        struct Bundle
        {
          double gain = 0.0;
          std::vector<int> members;
          std::vector<int> waiting;

          double Mean() const { return gain / (double) members.size(); }
        };

        std::vector<Bundle> bundles(nodes.size());
        const auto lower = [&](int a, int b) { return bundles[a].Mean() < bundles[b].Mean(); };
        for (size_t i = nodes.size(); i-- > 0;)
        {
          Bundle& bundle = bundles[i];
          bundle.gain    = (double) choice.gain[i] + (double) (FeatureTieWeight * featureAreas[i]);
          bundle.members = {(int) i};
          bundle.waiting = nodes[i].children;
          while (!bundle.waiting.empty())
          {
            const auto best = std::max_element(bundle.waiting.begin(), bundle.waiting.end(), lower);
            Bundle& child   = bundles[*best];
            if (child.Mean() <= bundle.Mean())
            {
              break;
            }

            bundle.waiting.erase(best);
            bundle.gain += child.gain;
            bundle.members.insert(bundle.members.end(), child.members.begin(), child.members.end());
            bundle.waiting.insert(bundle.waiting.end(), child.waiting.begin(), child.waiting.end());
          }
        }

        using Entry = std::pair<double, int>;
        std::priority_queue<Entry> open;
        for (size_t i = 0; i < nodes.size(); ++i)
        {
          if (nodes[i].parent < 0)
          {
            open.push({bundles[i].Mean(), (int) i});
          }
        }

        size_t taken = 0;
        while (!open.empty() && taken < budget)
        {
          const Bundle& bundle = bundles[open.top().second];
          open.pop();
          for (size_t i = 0; i < bundle.members.size() && taken < budget; ++i, ++taken)
          {
            choice.kept[bundle.members[i]] = 1;
          }
          for (const int child : bundle.waiting)
          {
            open.push({bundles[child].Mean(), child});
          }
        }

        return choice;
      }
    } // namespace

    bool AnalyzeProbeRefinement(const BakeScene& scene,
                                const BakeRequest& request,
                                const BakeResult& base,
                                const ProbeRefineParams& callerParams,
                                ProbeRefineReport& report,
                                String& error)
    {
      const auto startTime         = std::chrono::steady_clock::now();
      report                       = ProbeRefineReport {};

      // Light traces what Feature would place under a larger budget, then hands the real one out.
      ProbeRefineParams params     = callerParams;
      ProbeRefineParams planParams = callerParams;
      size_t lightBudget           = 0;
      if (callerParams.placement == RefinePlacement::Light)
      {
        lightBudget               = callerParams.maxAddedBricks;
        params.placement          = RefinePlacement::Feature;
        params.maxAddedBricks     = 0;
        planParams.placement      = RefinePlacement::Feature;
        planParams.maxAddedBricks = lightBudget * glm::max<size_t>(callerParams.lightCandidates, 1);
      }

      const ProbeBrickPool& basePool = base.bricks;
      if (basePool.Empty() || basePool.indirection.size() != basePool.BrickCount())
      {
        error = "The base bake holds no bricks to refine.";
        return false;
      }

      // Every region traces the same snapshot, so on the GPU it is uploaded once and the regions
      // take turns on the tracer; their probe placement still runs side by side on the CPU.
      std::unique_ptr<SharedGpuTracer> sharedTracer;
      SharedGpuTracer* gpuTracer = request.gpuTracer;
      if (gpuTracer == nullptr && request.gpu != nullptr)
      {
        sharedTracer = std::make_unique<SharedGpuTracer>();
        String gpuError;
        if (sharedTracer->Start(request.gpu, scene, gpuError))
        {
          gpuTracer = sharedTracer.get();
        }
        else
        {
          TK_WRN("Probe refine: GPU tracer unavailable (%s), tracing on the CPU.", gpuError.c_str());
          sharedTracer = nullptr;
        }
      }

      // The octants are cubes of the lattice, so the cells have to be.
      const Vec3 cellSize  = (basePool.boxMax - basePool.boxMin) / Vec3(basePool.probeGrid);
      const float baseCell = cellSize.x;
      if (glm::abs(cellSize.y - baseCell) > 1.0e-3f * baseCell || glm::abs(cellSize.z - baseCell) > 1.0e-3f * baseCell)
      {
        error = Format("The base lattice is not cubic (%.4f x %.4f x %.4f cells); refinement splits cubes.",
                       cellSize.x,
                       cellSize.y,
                       cellSize.z);
        return false;
      }

      if (params.output != nullptr &&
          (params.split != (int) ProbeBrickPool::LevelSplit || params.levels > (int) ProbeBrickPool::MaxLevels))
      {
        error = Format("The pool stores levels of %u children per axis, at most %u deep; asked for %d and %d.",
                       ProbeBrickPool::LevelSplit,
                       ProbeBrickPool::MaxLevels,
                       params.split,
                       params.levels);
        return false;
      }

      const float baseBrickSize = baseCell * ProbeBrickPool::BrickProbes;

      // The kept bricks, for the output pool.
      struct KeptBrick
      {
        int level = 0;
        std::shared_ptr<ProbeLevelBrick> slab;
      };

      std::vector<KeptBrick> keptBricks;

      const Mat4 transform = basePool.transform;
      const Mat4 inverse   = glm::inverse(transform);

      // The base pool belongs to the caller; the units only borrow it.
      const std::shared_ptr<const ProbeBrickPool> basePoolRef(std::shared_ptr<const ProbeBrickPool>(), &basePool);

      std::vector<Unit> units;

      // Every level's kept bricks, the base first, for the grading at the end.
      std::vector<std::vector<Unit>> levelUnits;
      for (uint z = 0; z < basePool.brickGrid.z; ++z)
      {
        for (uint y = 0; y < basePool.brickGrid.y; ++y)
        {
          for (uint x = 0; x < basePool.brickGrid.x; ++x)
          {
            const size_t index = ((size_t) z * basePool.brickGrid.y + y) * basePool.brickGrid.x + x;
            if (basePool.indirection[index] == ProbeBrickPool::SlotNone)
            {
              continue;
            }

            Unit unit;
            unit.boxMin =
                basePool.boxMin + Vec3((float) x, (float) y, (float) z) * (baseCell * ProbeBrickPool::BrickProbes);
            unit.boxMax = unit.boxMin + Vec3(baseCell * ProbeBrickPool::BrickProbes);
            unit.pool   = basePoolRef;
            units.push_back(unit);
          }
        }
      }

      FeaturePlan featurePlan;
      if (params.placement == RefinePlacement::Feature)
      {
        std::vector<Vec3> baseMins;
        for (const Unit& unit : units)
        {
          baseMins.push_back(unit.boxMin);
        }
        featurePlan =
            BuildFeaturePlan(scene, request, transform, inverse, baseMins, basePool.boxMin, baseCell, planParams);
      }

      float cell = baseCell;
      for (int level = 1; level <= params.levels && !units.empty() && !report.budgetReached; ++level)
      {
        ProbeRefineLevel stats;
        const int split           = glm::max(2, params.split);
        const int childCount      = split * split * split;
        const float fineCell      = cell / (float) split;
        const float childSize     = fineCell * ProbeBrickPool::BrickProbes;

        stats.spacing             = fineCell;
        stats.units               = (uint) units.size();
        stats.octants             = stats.units * childCount;

        const auto reportProgress = [&](ProbeRefineStage stage, size_t done, size_t total, float within)
        {
          if (params.onProgress == nullptr)
          {
            return;
          }

          ProbeRefineProgress progress;
          progress.stage    = stage;
          progress.level    = level;
          progress.levels   = params.levels;
          progress.spacing  = fineCell;
          progress.done     = done;
          progress.total    = total;
          progress.progress = total > 0 ? glm::clamp(((float) done + within) / (float) total, 0.0f, 1.0f) : 1.0f;
          params.onProgress(progress);
        };

        // Scan: every unit's octants, in parallel; nothing here traces a path.
        const auto scanStart = std::chrono::steady_clock::now();
        std::atomic<size_t> scannedUnits {0};
        reportProgress(ProbeRefineStage::Scan, 0, units.size(), 0.0f);
        std::vector<std::vector<OctantScan>> scans(units.size(), std::vector<OctantScan>(childCount));

        {
          using poolstl::iota_iter;
          std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                        iota_iter<size_t>(0),
                        iota_iter<size_t>(units.size()),
                        [&](size_t index)
                        {
                          const Unit& unit = units[index];
                          for (int child = 0; child < childCount; ++child)
                          {
                            OctantScan& scan = scans[index][child];
                            const Vec3 corner((float) (child % split),
                                              (float) ((child / split) % split),
                                              (float) (child / (split * split)));
                            scan.boxMin = unit.boxMin + corner * childSize;
                            scan.boxMax = scan.boxMin + Vec3(childSize);

                            // Nothing is refined outside the box the author drew.
                            if (!InFocus(request, scan.boxMin, scan.boxMax))
                            {
                              scan.planned = 0;
                              continue;
                            }

                            if (params.placement == RefinePlacement::Geometry)
                            {
                              FindOctantGeometry(scene, transform, inverse, scan);
                              continue;
                            }

                            if (params.placement == RefinePlacement::Feature)
                            {
                              // The plan measured every octant already and decided over the whole tree.
                              scan.featureCellArea = fineCell * fineCell;
                              const auto& planned  = featurePlan[level - 1];
                              const auto found     = planned.find(OctantKey(scan.boxMin, basePool.boxMin, childSize));
                              scan.planned         = found != planned.end() ? 1 : 0;
                              scan.geometry        = scan.planned == 1;
                              scan.featureArea     = scan.planned == 1 ? found->second : 0.0f;
                              continue;
                            }

                            // Points as dense as the level they decide, so a fine level's small
                            // octant still holds enough of them to measure an area.
                            scan.areaPerPoint =
                                FindSurfacePoints(scene, transform, inverse, scan, fineCell, scan.points);
                            ScanOctant(scene, *unit.pool, params, cell, scan);
                          }

                          reportProgress(ProbeRefineStage::Scan, ++scannedUnits, units.size(), 0.0f);
                        });
        }

        for (const std::vector<OctantScan>& unitScans : scans)
        {
          for (const OctantScan& scan : unitScans)
          {
            stats.points        += scan.points.size();
            stats.flaggedPoints += scan.flagged;
            stats.candidates    += IsCandidate(scan, params) ? 1 : 0;
          }
        }

        stats.scanSeconds      = SecondsSince(scanStart);

        // Verify: one trace at the finer spacing per unit with a candidate. A unit's trace is small
        // (32^3 probes, most of them in open air) and its serial steps and the comparison after it
        // left most of the machine idle - 22 percent of 32 threads on battle-min - so several units
        // are verified at once, each trace still spreading over the bulk pool. The verdicts are
        // merged in unit order, so the result does not depend on which finished first.
        const auto verifyStart = std::chrono::steady_clock::now();
        std::vector<Passed> passed;

        std::vector<size_t> verifyUnits;
        for (size_t index = 0; index < units.size(); ++index)
        {
          const std::vector<OctantScan>& unitScans = scans[index];
          if (std::any_of(unitScans.begin(),
                          unitScans.end(),
                          [&](const OctantScan& s) { return IsCandidate(s, params); }))
          {
            verifyUnits.push_back(index);
          }
        }

        struct UnitVerdict
        {
          std::vector<Passed> passed;
          std::vector<ProbeRefinedRegion> verified;
          size_t tracedProbes = 0;
          size_t wrongPoints  = 0;
          String error;
        };

        const size_t verifyTotal = verifyUnits.size();
        std::vector<UnitVerdict> verdicts(verifyTotal);
        std::atomic<size_t> nextVerify {0};
        std::atomic<size_t> verifiedCount {0};
        std::atomic<bool> verifyFailed {false};

        const auto verifyUnit = [&](size_t order)
        {
          UnitVerdict& verdict               = verdicts[order];
          const size_t index                 = verifyUnits[order];
          std::vector<OctantScan>& unitScans = scans[index];
          const Unit& unit                   = units[index];

          BakeRequest fineRequest            = request;
          fineRequest.boxMin                 = unit.boxMin - Vec3(fineCell * VerifyMarginCells);
          fineRequest.boxMax                 = unit.boxMax + Vec3(fineCell * VerifyMarginCells);
          fineRequest.resolution             = UVec3(ProbeBrickPool::BrickProbes * split + 2 * VerifyMarginCells);
          fineRequest.memoryBudgetBytes      = 0;
          fineRequest.samples                = params.verifySamples > 0 ? params.verifySamples : request.samples;
          fineRequest.verbose                = false;
          fineRequest.onProgress             = nullptr;
          fineRequest.cancel                 = params.cancel;
          fineRequest.gpuTracer              = gpuTracer;
          // The base bake's placement grid spans the drawn box every region lies in.
          fineRequest.voxels                 = request.voxels != nullptr ? request.voxels : base.voxels;
          fineRequest.gpu                    = nullptr;
          // The kept octants are already inside the focus; their margin is traced whole.
          fineRequest.focusMin               = Vec3(0.0f);
          fineRequest.focusMax               = Vec3(0.0f);

          BakeResult fineResult;
          if (!TraceBakeScene(scene, fineRequest, fineResult))
          {
            verdict.error = Format("Tracing a level %d region failed: %s", level, fineResult.error.c_str());
            verifyFailed  = true;
            return;
          }

          verdict.tracedProbes = fineResult.validProbes;

          // Only the pool outlives this unit, and only when an octant is kept and splits again.
          std::shared_ptr<const ProbeBrickPool> finePool =
              std::make_shared<const ProbeBrickPool>(std::move(fineResult.bricks));

          for (OctantScan& scan : unitScans)
          {
            if (!IsCandidate(scan, params))
            {
              continue;
            }

            if (params.placement == RefinePlacement::Geometry || params.placement == RefinePlacement::Feature)
            {
              // Geometry decides alone; the trace above only fills the brick.
              Passed entry;
              entry.region.boxMin      = scan.boxMin;
              entry.region.boxMax      = scan.boxMax;
              entry.region.level       = level;
              entry.region.surfaceArea = scan.surfaceArea;
              entry.region.featureArea = scan.featureArea;
              if (params.keepVerified)
              {
                verdict.verified.push_back(entry.region);
              }

              entry.next.boxMin = scan.boxMin;
              entry.next.boxMax = scan.boxMax;
              entry.next.pool   = finePool;
              if (params.output != nullptr)
              {
                entry.slab = CutLevelSlab(fineResult.data, scan.boxMin, basePool.boxMin, baseBrickSize, level);
              }
              verdict.passed.push_back(entry);
              continue;
            }

            uint wrong          = 0;
            uint counted        = 0;
            uint occludedWrong  = 0;
            float weightedWrong = 0.0f;
            for (const SurfacePoint& point : scan.points)
            {
              float weight     = 0.0f;
              const Vec3 value = SampleProbeBrickPoolCPU(*finePool, point.position, point.normal, &weight);
              if (params.probeRadius > 0.0f && glm::distance(point.position, params.probePoint) < params.probeRadius)
              {
                std::printf(
                    "Probe refine point: level %d octant (%.2f %.2f %.2f) at (%.3f %.3f %.3f) n (%.2f %.2f %.2f) "
                    "coarse %.3f fine %.3f weight %.2f missing %d occluded %d\n",
                    level,
                    scan.boxMin.x,
                    scan.boxMin.y,
                    scan.boxMin.z,
                    point.position.x,
                    point.position.y,
                    point.position.z,
                    point.normal.x,
                    point.normal.y,
                    point.normal.z,
                    point.coarse,
                    MeanIrradiance(value),
                    weight,
                    point.missing ? 1 : 0,
                    point.occluded ? 1 : 0);
              }

              if (weight < MinLookupWeight)
              {
                // Neither level has a value: nothing here for a finer level to fix.
                continue;
              }

              ++counted;
              const float fine   = MeanIrradiance(value);
              const bool isWrong = point.missing || Wrong(point.coarse, fine, params);
              if (!isWrong)
              {
                continue;
              }

              ++wrong;
              occludedWrong += (point.occluded || point.missing) ? 1 : 0;
              weightedWrong += ErrorWeight(point.coarse, fine, point.missing, params);
            }

            verdict.wrongPoints   += wrong;
            const float wrongArea  = weightedWrong * scan.areaPerPoint;
            const bool largeArea   = wrongArea >= params.minWrongArea;
            const bool largeShare  = counted > 0 && wrong >= params.minWrongPointsForShare &&
                                     (float) wrong >= params.minWrongShare * (float) counted;

            Passed entry;
            entry.region.boxMin              = scan.boxMin;
            entry.region.boxMax              = scan.boxMax;
            entry.region.level               = level;
            entry.region.points              = counted;
            entry.region.wrongPoints         = wrong;
            entry.region.wrongArea           = wrongArea;
            entry.region.occludedWrongPoints = occludedWrong;
            entry.region.kept                = largeArea || largeShare;
            if (params.keepVerified)
            {
              verdict.verified.push_back(entry.region);
            }

            if (!entry.region.kept)
            {
              continue;
            }

            entry.next.boxMin = scan.boxMin;
            entry.next.boxMax = scan.boxMax;
            entry.next.pool   = finePool;
            if (params.output != nullptr)
            {
              entry.slab = CutLevelSlab(fineResult.data, scan.boxMin, basePool.boxMin, baseBrickSize, level);
            }
            verdict.passed.push_back(entry);
          }

          reportProgress(ProbeRefineStage::Verify, ++verifiedCount, verifyTotal, 0.0f);
        };

        reportProgress(ProbeRefineStage::Verify, 0, verifyTotal, 0.0f);
        {
          const auto verifyWorker = [&]()
          {
            for (;;)
            {
              if (verifyFailed.load() || (params.cancel != nullptr && params.cancel->load()))
              {
                return;
              }

              const size_t order = nextVerify.fetch_add(1);
              if (order >= verifyTotal)
              {
                return;
              }

              verifyUnit(order);
            }
          };

          const size_t workerCount =
              glm::clamp(verifyTotal, (size_t) 1, (size_t) glm::max(params.concurrentVerifies, 1));
          std::vector<std::thread> workers;
          workers.reserve(workerCount);
          for (size_t worker = 0; worker < workerCount; ++worker)
          {
            workers.emplace_back(verifyWorker);
          }

          for (std::thread& worker : workers)
          {
            worker.join();
          }
        }

        if (params.cancel != nullptr && params.cancel->load())
        {
          error = "The refinement was cancelled.";
          return false;
        }

        for (const UnitVerdict& verdict : verdicts)
        {
          if (!verdict.error.empty())
          {
            error = verdict.error;
            return false;
          }

          stats.tracedProbes += verdict.tracedProbes;
          stats.wrongPoints  += verdict.wrongPoints;
          passed.insert(passed.end(), verdict.passed.begin(), verdict.passed.end());
          report.verified.insert(report.verified.end(), verdict.verified.begin(), verdict.verified.end());
        }

        TK_LOG("Probe refine: level %d verified %zu regions, %zu octants passed.", level, verifyTotal, passed.size());

        stats.verifySeconds = SecondsSince(verifyStart);
        stats.passed        = (uint) passed.size();

        // The budget takes the octants that read the most surface wrong first, or with Geometry
        // placement those that hold the most surface.
        std::stable_sort(passed.begin(),
                         passed.end(),
                         [](const Passed& a, const Passed& b)
                         {
                           if (a.region.wrongArea != b.region.wrongArea)
                           {
                             return a.region.wrongArea > b.region.wrongArea;
                           }
                           if (a.region.featureArea != b.region.featureArea)
                           {
                             return a.region.featureArea > b.region.featureArea;
                           }
                           return a.region.surfaceArea > b.region.surfaceArea;
                         });

        std::vector<Unit> nextUnits;
        for (const Passed& entry : passed)
        {
          if (params.maxAddedBricks > 0 && report.addedBricks >= params.maxAddedBricks)
          {
            // A full budget ends the refinement here: a finer level could only split the bricks
            // just kept, and there is no room left to keep what it would find.
            report.budgetReached = true;
            break;
          }

          // An octant in a solid or under the ground: no probe of it holds a value, so a brick for it
          // would only spend the budget, and its children would be as empty.
          if (entry.slab != nullptr && !SlabHasValue(*entry.slab))
          {
            ++stats.emptyDropped;
            continue;
          }

          ++stats.kept;
          ++report.addedBricks;
          stats.wrongArea   += entry.region.wrongArea;
          stats.surfaceArea += entry.region.surfaceArea;
          stats.featureArea += entry.region.featureArea;
          report.regions.push_back(entry.region);
          nextUnits.push_back(entry.next);
          if (params.output != nullptr)
          {
            keptBricks.push_back({level, entry.slab});
          }
        }

        // Filled exactly by this level's last octant: the next level has nothing it could keep.
        if (params.maxAddedBricks > 0 && report.addedBricks >= params.maxAddedBricks)
        {
          report.budgetReached = true;
        }

        report.levels.push_back(stats);

        levelUnits.push_back(units);
        units = std::move(nextUnits);
        cell  = fineCell;
      }
      levelUnits.push_back(units);

      if (lightBudget > 0 && report.addedBricks > lightBudget)
      {
        std::vector<float> featureAreas;
        for (const ProbeRefinedRegion& region : report.regions)
        {
          featureAreas.push_back(region.featureArea);
        }

        const LightChoice choice =
            ChooseByLight(scene, transform, basePool, levelUnits, featureAreas, baseBrickSize, lightBudget, params);
        if (params.cancel != nullptr && params.cancel->load())
        {
          error = "The refinement was cancelled.";
          return false;
        }

        // The regions, the output bricks and the units after the base all hold the bricks in one order.
        std::vector<ProbeRefinedRegion> regions;
        std::vector<KeptBrick> bricks;
        size_t index = 0;
        for (size_t level = 1; level < levelUnits.size(); ++level)
        {
          ProbeRefineLevel& stats = report.levels[level - 1];
          stats.kept              = 0;
          stats.featureArea       = 0.0f;
          std::vector<Unit> chosen;
          for (const Unit& unit : levelUnits[level])
          {
            const size_t brick = index++;
            if (choice.kept[brick] == 0)
            {
              continue;
            }

            ProbeRefinedRegion region  = report.regions[brick];
            region.wrongArea           = choice.gain[brick];
            stats.wrongArea           += region.wrongArea;
            stats.featureArea         += region.featureArea;
            ++stats.kept;
            regions.push_back(region);
            chosen.push_back(unit);
            if (params.output != nullptr)
            {
              bricks.push_back(keptBricks[brick]);
            }
          }
          levelUnits[level] = std::move(chosen);
        }

        TK_LOG("Probe refine: the light in the air chose %zu of %zu traced bricks.", regions.size(), index);
        report.regions       = std::move(regions);
        report.addedBricks   = report.regions.size();
        report.budgetReached = true;
        keptBricks           = std::move(bricks);
      }

      if (params.output != nullptr)
      {
        if (params.onProgress != nullptr)
        {
          ProbeRefineProgress progress;
          progress.stage  = ProbeRefineStage::Write;
          progress.levels = params.levels;
          progress.total  = keptBricks.size();
          params.onProgress(progress);
        }

        std::vector<ProbeLevelBrick> levelBricks;
        levelBricks.reserve(keptBricks.size());
        for (KeptBrick& kept : keptBricks)
        {
          levelBricks.push_back(std::move(*kept.slab));
          kept.slab = nullptr;
        }

        *params.output = basePool;
        if (!AddProbeBrickLevels(*params.output, levelBricks, error))
        {
          error = "Writing the levels into the pool failed: " + error;
          return false;
        }
      }

      if (params.reference != nullptr)
      {
        GradeComposite(scene, basePool, levelUnits, *params.reference, params, params.output, report);
        if (report.volumeSamples > 0)
        {
          report.volumeBaseLogError   /= (double) report.volumeSamples;
          report.volumeLevelsLogError /= (double) report.volumeSamples;
        }
      }

      report.addedBytes = ProbeBrickPoolBytes(report.addedBricks);
      report.seconds    = SecondsSince(startTime);
      return true;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
