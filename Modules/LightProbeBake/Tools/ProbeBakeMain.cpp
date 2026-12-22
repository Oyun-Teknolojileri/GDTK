/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

/**
 * @file ProbeBakeMain.cpp
 *
 * Headless front end for the light probe baker.
 *
 * Boots ToolKit with the null backend, loads one scene and writes one `.pbs` brick pool. This is the
 * path a CI box takes; the editor calls the library directly instead.
 */

#include "BakeScene.h"
#include "Common/PlatformHelper.h"
#include "FileManager.h"
#include "GpuPathTracer.h"
#include "Image.h"
#include "LightProbeBake.h"
#include "LightmapBake.h"
#include "Logger.h"
#include "PathTracer.h"
#include "ProbeRefine.h"
#include "ProbeValidity.h"
#include "RenderSystem.h"
#include "Scene.h"
#include "Sh.h"
#include "ToolKit.h"
#include "TriangleBvh.h"

#include <SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace ToolKit
{
  namespace
  {
    constexpr float Pi = 3.14159265359f;

    /**
     * Analytic checks for the pieces that would be invisible to break and wrong to ship: the
     * spherical harmonic projection, the path tracer's radiance hand off and the equirectangular
     * sky mapping.
     *
     * No engine, no resources: every scene is built in memory.
     */
    int RunSelfTest()
    {
      using namespace LightProbeBake;

      int failures = 0;

      auto project = [](const BakeScene& scene, const TraceContext& context, int samples, uint seed) -> Sh9
      {
        Sh9 sh {};
        Pcg32 rng(seed);

        for (int sample = 0; sample < samples; ++sample)
        {
          const Vec3 direction = rng.SampleUniformSphere();
          const Vec3 radiance  = TraceRadiance(context, Vec3(0.0f), direction, rng);

          float basis[ShCoefficientCount];
          ShBasis(direction, basis);

          for (int coefficient = 0; coefficient < ShCoefficientCount; ++coefficient)
          {
            sh.c[coefficient] += radiance * basis[coefficient];
          }
        }

        const float scale = 4.0f * Pi / (float) samples;
        for (int coefficient = 0; coefficient < ShCoefficientCount; ++coefficient)
        {
          sh.c[coefficient] *= scale * ShBandFactor[coefficient];
        }

        return sh;
      };

      // 1. A uniform environment of radiance 1 must evaluate to 1 in every direction.
      {
        BakeScene scene;
        scene.sky.enabled = true;
        scene.sky.top = scene.sky.middle = scene.sky.bottom = Vec3(1.0f);

        const TraceContext context {&scene, 0};
        const Sh9 sh          = project(scene, context, 8192, 11);

        const Vec3 normals[3] = {Vec3(0, 1, 0), Vec3(1, 0, 0), glm::normalize(Vec3(1, 1, 1))};
        for (const Vec3& normal : normals)
        {
          const Vec3 value = ShEvaluate(sh, normal);
          printf("[selftest] uniform sky, n=(%.2f %.2f %.2f) -> %.4f\n", normal.x, normal.y, normal.z, value.x);

          if (std::abs(value.x - 1.0f) > 0.05f)
          {
            printf("[selftest] FAIL: a uniform sky has to evaluate to its radiance.\n");
            failures++;
          }
        }
      }

      // 2. A bright surface above the probe must light the up normal and not the down one.
      {
        BakeScene scene;
        scene.sky.enabled = false;

        SurfaceMaterial emissive;
        emissive.albedo   = Vec3(0.0f);
        emissive.emissive = Vec3(1.0f);
        scene.materials.push_back(emissive);

        Triangle quad;
        quad.p0 = Vec3(-10.0f, 2.0f, -10.0f);
        quad.p1 = Vec3(10.0f, 2.0f, -10.0f);
        quad.p2 = Vec3(10.0f, 2.0f, 10.0f);
        quad.n0 = quad.n1 = quad.n2     = Vec3(0.0f, -1.0f, 0.0f);
        quad.material                   = 0;

        Triangle quad2                  = quad;
        quad2.p0                        = Vec3(10.0f, 2.0f, 10.0f);
        quad2.p2                        = Vec3(-10.0f, 2.0f, -10.0f);

        std::vector<Triangle> triangles = {quad, quad2};
        scene.SetTriangles(std::move(triangles));

        const TraceContext context {&scene, 1};
        const Sh9 sh    = project(scene, context, 8192, 23);

        const Vec3 up   = ShEvaluate(sh, Vec3(0.0f, 1.0f, 0.0f));
        const Vec3 down = ShEvaluate(sh, Vec3(0.0f, -1.0f, 0.0f));

        printf("[selftest] emissive ceiling: up %.4f, down %.4f\n", up.x, down.x);

        if (up.x < 0.5f)
        {
          printf("[selftest] FAIL: the ceiling above the probe did not light it.\n");
          failures++;
        }

        if (down.x > 0.02f)
        {
          printf("[selftest] FAIL: the down normal receives light through the ceiling.\n");
          failures++;
        }
      }

      // 3. The equirectangular sky: the top row of the image is up, and the sky node rotation turns
      // it. A constant row means the longitude does not enter the result, so a wrong row order is
      // the only thing this can fail on.
      {
        BakeScene scene;
        scene.sky.enabled    = true;
        scene.sky.hdriWidth  = 4;
        scene.sky.hdriHeight = 2;
        scene.sky.hdri.assign(4 * 2 * 3, 1.0f);

        for (size_t i = 12; i < 24; ++i) // Second row: the bottom of the image.
        {
          scene.sky.hdri[i] = 0.0f;
        }

        const Vec3 up      = scene.sky.Sample(Vec3(0.0f, 1.0f, 0.0f));
        const Vec3 down    = scene.sky.Sample(Vec3(0.0f, -1.0f, 0.0f));
        const Vec3 horizon = scene.sky.Sample(Vec3(0.0f, 0.0f, 1.0f));

        printf("[selftest] equirect sky: up %.3f, down %.3f, horizon %.3f\n", up.x, down.x, horizon.x);

        if (up.x < 0.99f || down.x > 0.01f || std::abs(horizon.x - 0.5f) > 0.01f)
        {
          printf("[selftest] FAIL: the equirect sky is upside down or does not interpolate.\n");
          failures++;
        }

        // Half a turn about X puts the bright row below the horizon.
        scene.sky.rotation = glm::mat3_cast(glm::angleAxis(Pi, Vec3(1.0f, 0.0f, 0.0f)));
        if (scene.sky.Sample(Vec3(0.0f, 1.0f, 0.0f)).x > 0.01f)
        {
          printf("[selftest] FAIL: the sky node rotation is not applied to the bake.\n");
          failures++;
        }
      }

      // 4. The pool alpha: a covered probe is a positive half the shader's `a > 0` keeps, an uncovered
      // one zero, which it drops.
      {
        const bool packed = ProbeAlphaCovered(PackProbeAlpha(true)) && !ProbeAlphaCovered(PackProbeAlpha(false)) &&
                            ProbeFloatFromHalf(PackProbeAlpha(true)) > 0.0f &&
                            ProbeFloatFromHalf(PackProbeAlpha(false)) <= 0.0f;
        printf("[selftest] probe alpha packing: %s\n", packed ? "passed" : "FAILED");
        if (!packed)
        {
          printf("[selftest] FAIL: the pool alpha does not carry the coverage.\n");
          failures++;
        }
      }

      // A synthetic grid whose DC term is the probe's lattice position, so a sample's expected value
      // is written out by hand: half floats hold these integers exactly.
      const auto makeGrid = [](const UVec3& resolution) -> ProbeVolumeData
      {
        ProbeVolumeData data;
        data.resolution    = resolution;
        data.quality       = ProbeVolumeQuality::L1;
        data.boxMin        = Vec3(0.0f);
        data.boxMax        = Vec3((float) resolution.x, (float) resolution.y, (float) resolution.z);

        const size_t count = data.ProbeCount();
        data.coefficients.assign(count * 12, 0.0f);
        data.valid.assign(count, 1);
        data.blocked.assign(count, 0);

        for (uint z = 0; z < resolution.z; ++z)
        {
          for (uint y = 0; y < resolution.y; ++y)
          {
            for (uint x = 0; x < resolution.x; ++x)
            {
              const size_t probe                = ((size_t) z * resolution.y + y) * resolution.x + x;
              data.coefficients[probe * 12 + 0] = (float) x + 0.5f;
              data.coefficients[probe * 12 + 1] = (float) y + 0.5f;
              data.coefficients[probe * 12 + 2] = (float) z + 0.5f;
            }
          }
        }

        return data;
      };

      const auto probeIndex = [](const UVec3& resolution, uint x, uint y, uint z) -> size_t
      { return ((size_t) z * resolution.y + y) * resolution.x + x; };

      const auto expectClose = [&](const char* name, float value, float expected, float tolerance) -> void
      {
        if (std::abs(value - expected) > tolerance)
        {
          printf("[selftest] FAIL: %s is %.4f, expected %.4f.\n", name, value, expected);
          failures++;
        }
      };

      // 5. Sparseness: a brick with no traced probe earns no slot, and its probes still reach a
      // neighbour's slab through the border.
      ProbeVolumeData sparseGrid = makeGrid(UVec3(16, 8, 8));
      for (size_t probe = 0; probe < sparseGrid.ProbeCount(); ++probe)
      {
        const uint x            = (uint) (probe % sparseGrid.resolution.x);
        sparseGrid.valid[probe] = x < 8 ? 1 : 0;
      }

      ProbeBrickPool sparsePool;
      String sparseError;
      {
        const size_t empty = CountEmptyProbeBricks(sparseGrid);
        const bool built   = BuildProbeBrickPool(sparseGrid, sparsePool, sparseError);

        printf("[selftest] empty bricks: %zu, build %s, %zu of %zu slotted, pool grid %ux%ux%u\n",
               empty,
               built ? "ok" : sparseError.c_str(),
               sparsePool.SlottedBrickCount(),
               sparsePool.BrickCount(),
               sparsePool.poolGrid.x,
               sparsePool.poolGrid.y,
               sparsePool.poolGrid.z);

        if (empty != 1 || !built || sparsePool.SlottedBrickCount() != 1 || sparsePool.BrickCount() != 2 ||
            sparsePool.indirection[1] != ProbeBrickPool::SlotNone || sparsePool.poolGrid != UVec3(1, 1, 1))
        {
          printf("[selftest] FAIL: a fully untraced brick must not own a pool slot.\n");
          failures++;
        }
      }

      // 6. Manual tap addressing: a sample at a probe centre reads that probe, and a sample between
      // two probes on a brick face reads the near slab's border, not a second slab.
      //
      // The samples sit ProbeNormalOffset under the y = 3 probe plane with the normal up, so the
      // normal offset lands them on that plane and the checks see x and z addressing only.
      {
        float weight        = 0.0f;
        const float onPlane = 3.5f - ProbeNormalOffset;
        const Vec3 center   = SampleProbeBrickPoolCPU(sparsePool, Vec3(4.5f, onPlane, 3.5f), Vec3(0, 1, 0), &weight);
        expectClose("probe centre tap", center.x, 4.5f * 0.282095f, 1.0e-4f);
        expectClose("probe centre tap y", center.y, 3.5f * 0.282095f, 1.0e-4f);
        if (weight <= 0.0f)
        {
          printf("[selftest] FAIL: a sample inside the box has to keep a volume weight.\n");
          failures++;
        }

        // World 7.9 is 0.4 of the way from probe 7 to probe 8, which is the first probe of the
        // untraced brick. The right border of brick 0 has to carry probe 8's value.
        const Vec3 across = SampleProbeBrickPoolCPU(sparsePool, Vec3(7.9f, onPlane, 3.5f), Vec3(0, 1, 0));
        expectClose("brick border tap", across.x, (0.6f * 7.5f + 0.4f * 8.5f) * 0.282095f, 1.0e-4f);
      }

      // 6b. A cell that straddles a brick face reads the slotted side even when its nearest probe is
      // in the empty brick. World 8.2 is 0.7 of the way from probe 7 to probe 8: the nearest probe is
      // 8, whose brick has no slot, and the sample used to go to the sky with weight zero. Probe 7's
      // brick holds both taps, probe 8 through its border.
      {
        float weight = 0.0f;
        const Vec3 crossed =
            SampleProbeBrickPoolCPU(sparsePool, Vec3(8.2f, 3.5f - ProbeNormalOffset, 3.5f), Vec3(0, 1, 0), &weight);
        expectClose("empty nearest brick", crossed.x, (0.3f * 7.5f + 0.7f * 8.5f) * 0.282095f, 1.0e-4f);
        if (weight <= 0.0f)
        {
          printf("[selftest] FAIL: a cell with a slotted corner must not hand the sample to the sky.\n");
          failures++;
        }
      }

      // 6c. A brick none of whose probes were traced still earns a slot when one of them was dropped
      // against geometry: there is a surface in it, and that surface samples the brick.
      {
        ProbeVolumeData grid = makeGrid(UVec3(16, 8, 8));
        for (size_t probe = 0; probe < grid.ProbeCount(); ++probe)
        {
          grid.valid[probe] = (probe % grid.resolution.x) < 8 ? 1 : 0;
        }

        grid.blocked[probeIndex(grid.resolution, 12, 3, 3)] = 1;

        ProbeBrickPool pool;
        String error;
        const bool built = BuildProbeBrickPool(grid, pool, error);
        if (!built || pool.SlottedBrickCount() != 2 || CountEmptyProbeBricks(grid) != 0)
        {
          printf("[selftest] FAIL: a brick with a probe dropped against geometry must own a pool slot.\n");
          failures++;
        }
      }

      // 6d. The lattice keeps the spacing it is given and grows the box to whole bricks at it. A box
      // that already is that size - the one a previous bake grew it to - gets the same grid back, so
      // baking twice does not grow it twice, float rounding included.
      {
        const UVec3 grown = ProbeLatticeFor(Vec3(10.0f, 2.5f, 3.0f), 0.5f);
        const UVec3 again = ProbeLatticeFor(Vec3(grown) * 0.5f, 0.5f);
        const UVec3 fine  = ProbeLatticeFor(Vec3(24.0f, 8.0f, 8.0f) * 0.1f, 0.1f);
        if (grown != UVec3(24, 8, 8) || again != grown || fine != UVec3(24, 8, 8) ||
            ProbeBrickPoolBytes(1) !=
                (size_t) 10 * 10 * 10 * (4 * sizeof(uint16) + ProbeBrickPool::VisibilityWords * sizeof(uint)) +
                    (size_t) PackProbeBrickPoolGrid(3).x * PackProbeBrickPoolGrid(3).y * PackProbeBrickPoolGrid(3).z *
                        10 * 10 * 10 * 4 ||
            ProbeBrickPoolBytes(0) != 0)
        {
          printf("[selftest] FAIL: lattice %ux%ux%u, again %ux%ux%u, fine %ux%ux%u.\n",
                 grown.x,
                 grown.y,
                 grown.z,
                 again.x,
                 again.y,
                 again.z,
                 fine.x,
                 fine.y,
                 fine.z);
          failures++;
        }
      }

      // 6f. The surface test is the true distance to a triangle. A small triangle diagonally off a
      // probe is crossed by none of the six axis rays the bake used to ask, and was left in open air.
      {
        TriangleBvh bvh;
        BvhTriangleArray triangles(1);
        triangles[0].p0 = Vec3(0.30f, 0.30f, 0.30f);
        triangles[0].p1 = Vec3(0.40f, 0.30f, 0.30f);
        triangles[0].p2 = Vec3(0.30f, 0.40f, 0.30f);
        bvh.Build(std::move(triangles));

        const Vec3 probe(0.0f);
        bool axisHit = false;
        for (int axis = 0; axis < 3; ++axis)
        {
          Vec3 direction(0.0f);
          direction[axis] = 1.0f;
          axisHit         = axisHit || bvh.Occluded(probe, direction, 1.0f) || bvh.Occluded(probe, -direction, 1.0f);
        }

        if (axisHit || !bvh.AnyWithin(probe, 0.53f) || bvh.AnyWithin(probe, 0.51f) ||
            !bvh.AnyWithin(Vec3(0.35f, 0.32f, 0.5f), 0.21f))
        {
          printf("[selftest] FAIL: the surface test has to measure the distance to a triangle.\n");
          failures++;
        }
      }

      // 6e. With the box mask recorded, it decides the slots: a brick with a probe in the drawn box
      // is kept even when nothing in it was traced, and a brick whose only mark is a probe walled
      // off out in open air is not - that would be a brick of zeros paid for out of the budget.
      {
        ProbeVolumeData grid = makeGrid(UVec3(24, 8, 8));
        grid.inBox.assign(grid.ProbeCount(), 0);
        for (size_t probe = 0; probe < grid.ProbeCount(); ++probe)
        {
          const uint x      = (uint) (probe % grid.resolution.x);
          grid.valid[probe] = x < 8 ? 1 : 0;
          grid.inBox[probe] = x < 8 ? 1 : 0;
        }

        grid.inBox[probeIndex(grid.resolution, 12, 3, 3)]   = 1;
        grid.blocked[probeIndex(grid.resolution, 20, 3, 3)] = 1;

        ProbeBrickPool pool;
        String error;
        const bool built = BuildProbeBrickPool(grid, pool, error);
        if (!built || pool.SlottedBrickCount() != 2 || CountEmptyProbeBricks(grid) != 1 ||
            pool.indirection[2] != ProbeBrickPool::SlotNone)
        {
          printf("[selftest] FAIL: the box mask has to decide which bricks own a pool slot.\n");
          failures++;
        }
      }

      // 7. Coverage renormalisation: an uncovered tap contributes nothing and the rest divide by
      // the weight that is left, not by the full trilinear weight.
      {
        ProbeVolumeData grid                               = makeGrid(UVec3(8, 8, 8));
        grid.blocked[probeIndex(grid.resolution, 3, 3, 3)] = 1;

        ProbeBrickPool pool;
        String error;
        if (!BuildProbeBrickPool(grid, pool, error))
        {
          printf("[selftest] FAIL: the renormalisation grid did not pack: %s\n", error.c_str());
          failures++;
        }
        else
        {
          // World 3.9 is 0.4 from probe 3 to probe 4; probe 3 is uncovered. The sample is placed so
          // that, after the normal offset, it reads at y 3.5: the y = 3 layer alone, the one probe 3
          // is in.
          const Vec3 value = SampleProbeBrickPoolCPU(pool, Vec3(3.9f, 3.5f - ProbeNormalOffset, 3.5f), Vec3(0, 1, 0));
          expectClose("coverage renormalisation", value.x, 4.5f * 0.282095f, 1.0e-4f);

          // The eight taps of a cell, one of them uncovered: the expected value is the weighted mean
          // of the remaining seven, written out here rather than read back from the sampler. The
          // sample reads at y 3.75 after the normal offset, a quarter of the way up the cell.
          ProbeVolumeData full                               = makeGrid(UVec3(8, 8, 8));
          full.blocked[probeIndex(full.resolution, 3, 4, 3)] = 1;

          ProbeBrickPool fullPool;
          if (BuildProbeBrickPool(full, fullPool, error))
          {
            const Vec3 p =
                SampleProbeBrickPoolCPU(fullPool, Vec3(3.75f, 3.75f - ProbeNormalOffset, 3.75f), Vec3(0, 1, 0));

            Vec3 sum(0.0f);
            float weightSum = 0.0f;
            for (int tap = 0; tap < 8; ++tap)
            {
              const int bx = tap & 1;
              const int by = (tap >> 1) & 1;
              const int bz = (tap >> 2) & 1;
              if (bx == 0 && by == 1 && bz == 0)
              {
                continue; // The probed texel at (3, 4, 3) is uncovered.
              }

              const float w  = (bx ? 0.25f : 0.75f) * (by ? 0.25f : 0.75f) * (bz ? 0.25f : 0.75f);
              sum.x         += ((float) (3 + bx) + 0.5f) * w;
              weightSum     += w;
            }

            expectClose("four tap renormalisation", p.x, (sum.x / weightSum) * 0.282095f, 1.0e-4f);
          }
          else
          {
            printf("[selftest] FAIL: the eight tap grid did not pack: %s\n", error.c_str());
            failures++;
          }
        }
      }

      // 8. The normal offset: the lookup moves ProbeNormalOffset cells along the geometric normal
      // before it samples. The grid's value is linear in x, so a face looking +x at x 4.2 reads the
      // value at 4.2 + ProbeNormalOffset.
      {
        ProbeVolumeData grid = makeGrid(UVec3(8, 8, 8));
        ProbeBrickPool pool;
        String error;
        if (!BuildProbeBrickPool(grid, pool, error))
        {
          printf("[selftest] FAIL: the normal offset grid did not pack: %s\n", error.c_str());
          failures++;
        }
        else
        {
          const Vec3 lit = SampleProbeBrickPoolCPU(pool, Vec3(4.2f, 3.5f, 3.5f), Vec3(1, 0, 0));
          expectClose("normal offset", lit.x, (4.2f + ProbeNormalOffset) * 0.282095f, 1.0e-4f);
        }
      }

      // 9. An empty brick and a brick whose taps are all uncovered both hand the pixel back to the
      // sky: the pool has no light to give there, and the caller's own sky is the reference it was
      // baked against.
      {
        float weight     = -1.0f;
        const Vec3 empty = SampleProbeBrickPoolCPU(sparsePool, Vec3(10.5f, 3.5f, 3.5f), Vec3(0, 1, 0), &weight);
        expectClose("empty brick value", empty.x, 0.0f, 1.0e-6f);
        expectClose("empty brick weight", weight, 0.0f, 1.0e-6f);

        ProbeVolumeData grid = makeGrid(UVec3(8, 8, 8));
        for (size_t probe = 0; probe < grid.ProbeCount(); ++probe)
        {
          grid.blocked[probe] = 1; // traced, so the brick is slotted, but nothing carries a value
        }

        ProbeBrickPool pool;
        String error;
        if (!BuildProbeBrickPool(grid, pool, error))
        {
          printf("[selftest] FAIL: the coverage hole grid did not pack: %s\n", error.c_str());
          failures++;
        }
        else
        {
          weight          = -1.0f;
          const Vec3 hole = SampleProbeBrickPoolCPU(pool, Vec3(3.5f, 3.5f, 3.5f), Vec3(0, 1, 0), &weight);
          expectClose("coverage hole value", hole.x, 0.0f, 1.0e-6f);
          expectClose("coverage hole weight", weight, 0.0f, 1.0e-6f);
        }
      }

      // 10. A lattice point lying on a face is on the surface, not inside the solid behind it: it is
      // moved out to the side the face looks at and kept, not dropped as buried. A point a quarter
      // of a cell inside still crosses the face on its way out and stays buried. A 1.2 x 3 x 1.2
      // box on a 0.4 grid puts lattice points exactly on its faces - Lucy's pillars.
      {
        const Vec3 lo(0.0f, 0.0f, 0.0f);
        const Vec3 hi(1.2f, 3.0f, 1.2f);
        std::vector<Triangle> triangles;
        const auto addQuad = [&](const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, const Vec3& n)
        {
          Triangle t;
          t.p0 = a;
          t.p1 = b;
          t.p2 = c;
          t.n0 = t.n1 = t.n2 = n;
          triangles.push_back(t);
          t.p1 = c;
          t.p2 = d;
          triangles.push_back(t);
        };

        addQuad(Vec3(hi.x, lo.y, lo.z),
                Vec3(hi.x, hi.y, lo.z),
                Vec3(hi.x, hi.y, hi.z),
                Vec3(hi.x, lo.y, hi.z),
                Vec3(1, 0, 0));
        addQuad(Vec3(lo.x, lo.y, lo.z),
                Vec3(lo.x, lo.y, hi.z),
                Vec3(lo.x, hi.y, hi.z),
                Vec3(lo.x, hi.y, lo.z),
                Vec3(-1, 0, 0));
        addQuad(Vec3(lo.x, hi.y, lo.z),
                Vec3(lo.x, hi.y, hi.z),
                Vec3(hi.x, hi.y, hi.z),
                Vec3(hi.x, hi.y, lo.z),
                Vec3(0, 1, 0));
        addQuad(Vec3(lo.x, lo.y, lo.z),
                Vec3(hi.x, lo.y, lo.z),
                Vec3(hi.x, lo.y, hi.z),
                Vec3(lo.x, lo.y, hi.z),
                Vec3(0, -1, 0));
        addQuad(Vec3(lo.x, lo.y, hi.z),
                Vec3(hi.x, lo.y, hi.z),
                Vec3(hi.x, hi.y, hi.z),
                Vec3(lo.x, hi.y, hi.z),
                Vec3(0, 0, 1));
        addQuad(Vec3(lo.x, lo.y, lo.z),
                Vec3(lo.x, hi.y, lo.z),
                Vec3(hi.x, hi.y, lo.z),
                Vec3(hi.x, lo.y, lo.z),
                Vec3(0, 0, -1));

        BakeScene scene;
        scene.materials.push_back(SurfaceMaterial());
        scene.SetTriangles(std::move(triangles));

        const float cell = 0.4f;
        const ProbeLeakParams params;

        const struct
        {
          const char* name;
          Vec3 position;
          bool buried;
        } cases[] = {
            {"on the face",            Vec3(1.2f,           1.5f, 0.6f), false},
            {"a hair inside the face", Vec3(1.2f - 1.0e-4f, 1.5f, 0.6f), false},
            {"a quarter cell inside",  Vec3(1.1f,           1.5f, 0.6f), true },
        };

        for (const auto& test : cases)
        {
          const ProbePlacementResult placed = PlaceProbe(scene, test.position, params, cell);
          const bool kept                   = placed.placement == ProbePlacement::Relocated && !placed.latticeBuried;
          const bool ok                     = test.buried ? placed.latticeBuried : kept;
          printf("[selftest] surface contact, %s: placement %d, buried %d, moved to %.3f %.3f %.3f\n",
                 test.name,
                 (int) placed.placement,
                 placed.latticeBuried ? 1 : 0,
                 placed.position.x,
                 placed.position.y,
                 placed.position.z);
          if (!ok)
          {
            printf("[selftest] FAIL: %s should %sbe dropped as buried.\n", test.name, test.buried ? "" : "not ");
            failures++;
          }
        }
      }

      // 10b. The voxel placement's push. A probe in a solid floor comes out on top of it, one in the air
      // beside a wall stays on its side, and one inside a wall with air on both sides is not moved.
      {
        std::vector<Triangle> triangles;
        const auto addBox = [&](const Vec3& lo, const Vec3& hi)
        {
          for (int axis = 0; axis < 3; ++axis)
          {
            for (int side = 0; side < 2; ++side)
            {
              const int u = (axis + 1) % 3;
              const int w = (axis + 2) % 3;
              Vec3 corners[4];
              for (int i = 0; i < 4; ++i)
              {
                corners[i][axis] = side == 0 ? lo[axis] : hi[axis];
                corners[i][u]    = (i == 1 || i == 2) ? hi[u] : lo[u];
                corners[i][w]    = i >= 2 ? hi[w] : lo[w];
              }

              Triangle tri;
              tri.n0       = Vec3(0.0f);
              tri.n0[axis] = side == 0 ? -1.0f : 1.0f;
              tri.n1       = tri.n0;
              tri.n2       = tri.n0;
              tri.p0       = corners[0];
              tri.p1       = corners[1];
              tri.p2       = corners[2];
              triangles.push_back(tri);
              tri.p1 = corners[2];
              tri.p2 = corners[3];
              triangles.push_back(tri);
            }
          }
        };

        // A 2 m thick floor with its top at 0, and a 0.1 m wall standing on it at x = 0.
        addBox(Vec3(-4.0f, -2.0f, -4.0f), Vec3(4.0f, 0.0f, 4.0f));
        addBox(Vec3(-0.05f, 0.0f, -4.0f), Vec3(0.05f, 3.0f, 4.0f));

        BakeScene scene;
        scene.materials.push_back(SurfaceMaterial());
        scene.SetTriangles(std::move(triangles));

        ProbeVoxelGrid grid;
        ProbeVoxelGrid::Params gridParams;
        gridParams.boxMin   = Vec3(-4.03f, -2.03f, -4.03f);
        gridParams.boxMax   = Vec3(4.03f, 4.0f, 4.03f);
        gridParams.verbose  = false;
        gridParams.parallel = false;
        String error;
        const bool built  = grid.Build(scene, gridParams, error);

        using Kind        = ProbeVoxelGrid::PushResult::Kind;
        const float reach = 0.5f;

        const struct
        {
          const char* name;
          Vec3 position;
          Kind kind;
          int axis;
          float least;
        } cases[] = {
            {"in the floor",               Vec3(2.0f,  -0.2f, 0.3f), Kind::Buried,   1, 0.0f },
            {"deep in the floor",          Vec3(2.0f,  -1.0f, 0.3f), Kind::None,     1, 0.0f },
            {"in the air beside the wall", Vec3(0.07f, 1.5f,  0.3f), Kind::SameSide, 0, 0.07f},
            {"inside the wall",            Vec3(0.01f, 1.5f,  0.3f), Kind::None,     0, 0.0f },
        };

        for (const auto& test : cases)
        {
          const ProbeVoxelGrid::PushResult push = grid.FindPush(scene, test.position, reach);
          const bool placed = push.kind == Kind::None || (push.position[test.axis] > test.least &&
                                                          grid.Classify(push.position) == VoxelState::Open &&
                                                          glm::distance(push.position, test.position) <= reach);
          if (!built || push.kind != test.kind || !placed)
          {
            printf("[selftest] FAIL: push, %s: kind %d (want %d) at %.3f %.3f %.3f\n",
                   test.name,
                   (int) push.kind,
                   (int) test.kind,
                   push.position.x,
                   push.position.y,
                   push.position.z);
            failures++;
          }
        }
      }

      // 10c. Closed rooms. The sky does not reach into any of them; one with a point light in it and one
      // lit by an emissive panel on its ceiling are open, one with no light stays interior, and so does a
      // solid block whose faces glow outwards, a building with lit windows, and the ground its glowing base
      // lies on.
      {
        std::vector<Triangle> triangles;
        const auto addBox = [&](const Vec3& lo, const Vec3& hi, uint material)
        {
          for (int axis = 0; axis < 3; ++axis)
          {
            for (int side = 0; side < 2; ++side)
            {
              const int u = (axis + 1) % 3;
              const int w = (axis + 2) % 3;
              Vec3 corners[4];
              for (int i = 0; i < 4; ++i)
              {
                corners[i][axis] = side == 0 ? lo[axis] : hi[axis];
                corners[i][u]    = (i == 1 || i == 2) ? hi[u] : lo[u];
                corners[i][w]    = i >= 2 ? hi[w] : lo[w];
              }

              Triangle tri;
              tri.n0       = Vec3(0.0f);
              tri.n0[axis] = side == 0 ? -1.0f : 1.0f;
              tri.n1       = tri.n0;
              tri.n2       = tri.n0;
              tri.material = material;
              tri.p0       = corners[0];
              tri.p1       = corners[1];
              tri.p2       = corners[2];
              triangles.push_back(tri);
              tri.p1 = corners[2];
              tri.p2 = corners[3];
              triangles.push_back(tri);
            }
          }
        };

        constexpr uint Plain    = 0;
        constexpr uint Glowing  = 1;
        constexpr float Wall    = 0.1f;
        constexpr float RoomTop = 2.2f;

        // A room of 2 m inside, walls and a roof of Wall on the ground, its inside starting at `x`, `z`.
        const auto addRoom      = [&](float x, float z)
        {
          const Vec3 lo(x - Wall, 0.0f, z - Wall);
          const Vec3 hi(x + 2.0f + Wall, RoomTop + Wall, z + 2.0f + Wall);
          addBox(lo, Vec3(hi.x, hi.y, lo.z + Wall), Plain);
          addBox(Vec3(lo.x, lo.y, hi.z - Wall), hi, Plain);
          addBox(lo, Vec3(lo.x + Wall, hi.y, hi.z), Plain);
          addBox(Vec3(hi.x - Wall, lo.y, lo.z), hi, Plain);
          addBox(Vec3(lo.x, hi.y - Wall, lo.z), hi, Plain);
        };

        addBox(Vec3(-6.0f, -1.0f, -6.0f), Vec3(6.0f, 0.0f, 6.0f), Plain);
        addRoom(-5.0f, -5.0f);
        addRoom(2.0f, -5.0f);
        addRoom(-5.0f, 2.0f);
        // The panel hangs right under the second room's roof.
        addBox(Vec3(2.8f, RoomTop - 0.05f, -4.2f), Vec3(3.2f, RoomTop, -3.8f), Glowing);
        addBox(Vec3(2.0f, 0.0f, 2.0f), Vec3(4.0f, 2.0f, 4.0f), Glowing);

        BakeScene scene;
        scene.materials.push_back(SurfaceMaterial());
        SurfaceMaterial glow;
        glow.emissive = Vec3(2.0f);
        scene.materials.push_back(glow);
        scene.SetTriangles(std::move(triangles));

        SceneLight lamp;
        lamp.kind     = LightKind::Point;
        lamp.position = Vec3(-4.0f, 1.5f, -4.0f);
        lamp.radius   = 5.0f;
        scene.lights.push_back(lamp);

        SceneLight sun;
        sun.kind = LightKind::Directional;
        scene.lights.push_back(sun);

        ProbeVoxelGrid grid;
        ProbeVoxelGrid::Params gridParams;
        gridParams.boxMin   = Vec3(-6.03f, -1.03f, -6.03f);
        gridParams.boxMax   = Vec3(6.03f, 4.0f, 6.03f);
        gridParams.verbose  = false;
        gridParams.parallel = false;
        String error;
        const bool built = grid.Build(scene, gridParams, error);

        const struct
        {
          const char* name;
          Vec3 position;
          VoxelState state;
        } cases[] = {
            {"a closed room with a point light",     Vec3(-4.0f, 0.5f,  -4.0f), VoxelState::Open    },
            {"a closed room with a glowing ceiling", Vec3(3.0f,  0.5f,  -4.0f), VoxelState::Open    },
            {"a closed room with no light",          Vec3(-4.0f, 0.5f,  3.0f),  VoxelState::Interior},
            {"inside a block that glows outwards",   Vec3(3.0f,  1.0f,  3.0f),  VoxelState::Interior},
            {"in the ground under that block",       Vec3(3.0f,  -0.5f, 3.0f),  VoxelState::Interior},
            {"in the street",                        Vec3(0.0f,  1.0f,  0.0f),  VoxelState::Open    },
        };

        for (const auto& test : cases)
        {
          const VoxelState state = grid.Classify(test.position);
          if (!built || grid.m_skyClosed || state != test.state)
          {
            printf("[selftest] FAIL: lit rooms, %s: state %d (want %d)%s\n",
                   test.name,
                   (int) state,
                   (int) test.state,
                   built ? "" : " - the grid did not build");
            failures++;
          }
        }

        if (built && grid.m_litSeeds != 2)
        {
          printf("[selftest] FAIL: lit rooms: %llu lights opened a room the sky does not reach (want 2).\n",
                 (unsigned long long) grid.m_litSeeds);
          failures++;
        }
      }

      // 11. The directional term. Every probe carries the same light, with a red L1 pointing down +x
      // at a quarter of the largest a non negative light can have. A face looking +x has to read
      // 1 + 2 * 0.25 of the DC term, one looking -x 1 - 2 * 0.25, and green, which has no L1, the DC
      // term either way. The ratio travels as a byte, so a step of 1/127 is the tolerance.
      {
        ProbeVolumeData grid = makeGrid(UVec3(8, 8, 8));
        for (size_t probe = 0; probe < grid.ProbeCount(); ++probe)
        {
          float* row = &grid.coefficients[probe * 12];
          row[0]     = 1.0f;
          row[1]     = 1.0f;
          row[2]     = 1.0f;
          row[3 * 3] = 0.25f * ProbeL1RatioMax;
        }

        ProbeBrickPool pool;
        String error;
        if (!BuildProbeBrickPool(grid, pool, error))
        {
          printf("[selftest] FAIL: the L1 grid did not pack: %s\n", error.c_str());
          failures++;
        }
        else
        {
          const Vec3 facing     = SampleProbeBrickPoolCPU(pool, Vec3(4.0f, 3.5f, 3.5f), Vec3(1, 0, 0));
          const Vec3 away       = SampleProbeBrickPoolCPU(pool, Vec3(4.0f, 3.5f, 3.5f), Vec3(-1, 0, 0));
          const float tolerance = 2.0f * 0.282095f / 127.0f;
          expectClose("L1 facing the light", facing.x, 1.5f * 0.282095f, tolerance);
          expectClose("L1 facing away", away.x, 0.5f * 0.282095f, tolerance);
          expectClose("L1 channel without a term", facing.y, 0.282095f, 1.0e-4f);

          // Every byte decodes into [-1, 1] and zero is exact, so a probe with no L1 stays as it was.
          if (DecodeProbeL1(EncodeProbeL1(0.0f)) != 0.0f || DecodeProbeL1(EncodeProbeL1(5.0f)) != 1.0f ||
              DecodeProbeL1(EncodeProbeL1(-5.0f)) != -1.0f)
          {
            printf("[selftest] FAIL: the L1 byte encoding does not keep zero and its bounds.\n");
            failures++;
          }
        }
      }

      // 12. The .pbs round trip: every byte of the indirection and the pool has to come back.
      {
        const std::filesystem::path path =
            std::filesystem::temp_directory_path() / "gdtk_probe_brick_pool_selftest.pbs";

        ProbeBrickPool reloaded;
        const bool saved  = SaveProbeBrickPool(path.string(), sparsePool);
        const bool loaded = saved && LoadProbeBrickPool(path.string(), reloaded);

        std::error_code removeError;
        std::filesystem::remove(path, removeError);

        const bool same = loaded && reloaded.probeGrid == sparsePool.probeGrid &&
                          reloaded.brickGrid == sparsePool.brickGrid && reloaded.poolGrid == sparsePool.poolGrid &&
                          reloaded.indirection == sparsePool.indirection && reloaded.pool == sparsePool.pool &&
                          reloaded.l1Grid == sparsePool.l1Grid && reloaded.l1 == sparsePool.l1 &&
                          !reloaded.visibility.empty() && reloaded.visibility == sparsePool.visibility;

        printf("[selftest] .pbs round trip: %s\n", same ? "passed" : "FAILED");
        if (!same)
        {
          printf("[selftest] FAIL: the brick pool did not round trip through '%s'.\n", path.string().c_str());
          failures++;
        }
      }

      // 13. Levels: a finer brick answers the cells it covers through the two level table, the base
      // brick everything else, and both survive the .pbs round trip. The base DC term is the probe's
      // position (cell 1); the level 1 brick's is a hundred times its own probe's position, so the x
      // channel tells which brick answered and that its lattice is a third of the base one.
      {
        ProbeBrickPool levelPool;
        String levelError;
        bool ok               = BuildProbeBrickPool(makeGrid(UVec3(8, 8, 8)), levelPool, levelError);

        const float fineScale = 100.0f;
        const float fineCell  = 1.0f / (float) ProbeBrickPool::LevelSplit;
        ProbeLevelBrick fine;
        fine.level        = 1;
        fine.brick        = UVec3(1, 1, 1);
        const int slab    = (int) ProbeBrickPool::SlabSize;
        const size_t size = (size_t) slab * slab * slab;
        fine.texels.assign(size * 4, 0);
        fine.l1.assign(size * 4 * ProbeBrickPool::L1Channels, 128);
        for (int z = 0; z < slab; ++z)
        {
          for (int y = 0; y < slab; ++y)
          {
            for (int x = 0; x < slab; ++x)
            {
              const Vec3 probe    = Vec3(fine.brick * ProbeBrickPool::BrickProbes) +
                                    Vec3((float) x, (float) y, (float) z) - Vec3((float) ProbeBrickPool::BrickBorder);
              const Vec3 position = (probe + Vec3(0.5f)) * fineCell;
              const size_t at     = (((size_t) z * slab + y) * slab + x) * 4;
              fine.texels[at + 0] = ProbeHalfFromFloat(position.x * fineScale);
              fine.texels[at + 1] = ProbeHalfFromFloat(position.y * fineScale);
              fine.texels[at + 2] = ProbeHalfFromFloat(position.z * fineScale);
              fine.texels[at + 3] = PackProbeAlpha(true);
            }
          }
        }

        ok = ok && AddProbeBrickLevels(levelPool, {fine}, levelError);
        if (!ok)
        {
          printf("[selftest] FAIL: levels: %s\n", levelError.c_str());
          failures++;
        }
        else
        {
          // Y00 times the interpolated position; any normal offset moves the samples along y only.
          const float y00 = 0.282095f;
          const Vec3 normal(0.0f, 1.0f, 0.0f);
          const Vec3 inside(4.1f, 4.3f, 4.2f);
          const Vec3 nearEdge(5.25f, 4.3f, 4.2f);
          const Vec3 outside(1.2f, 4.3f, 4.2f);
          expectClose("levels: x inside the level 1 brick",
                      SampleProbeBrickPoolCPU(levelPool, inside, normal).x,
                      inside.x * fineScale * y00,
                      0.5f);
          // Within half a fine cell of the face the level is stitched to the base: its outer probes
          // and border hold the base lattice's reading, so the light meets the base without a step.
          expectClose("levels: x at the level 1 brick's face, stitched to the base",
                      SampleProbeBrickPoolCPU(levelPool, nearEdge, normal).x,
                      nearEdge.x * y00,
                      0.01f);
          expectClose("levels: x outside the level 1 brick",
                      SampleProbeBrickPoolCPU(levelPool, outside, normal).x,
                      outside.x * y00,
                      0.01f);

          const std::filesystem::path path = std::filesystem::temp_directory_path() / "gdtk_probe_levels_selftest.pbs";
          ProbeBrickPool reloaded;
          const bool roundTrip =
              SaveProbeBrickPool(path.string(), levelPool) && LoadProbeBrickPool(path.string(), reloaded) &&
              reloaded.refinedOf == levelPool.refinedOf && reloaded.refinedTable == levelPool.refinedTable &&
              reloaded.pool == levelPool.pool && reloaded.l1 == levelPool.l1 && reloaded.levelCount == 1 &&
              reloaded.visibility == levelPool.visibility;
          std::error_code removeError;
          std::filesystem::remove(path, removeError);

          std::vector<float> table;
          UVec3 tableSize;
          const bool packed = PackProbeIndirection(levelPool, table, tableSize) && table[0] == (float) (1 * 4 + 1) &&
                              table[1] == (float) (1 * 4);
          const std::vector<ProbeLevelBrickRef> listed = ListProbeLevelBricks(levelPool);
          if (listed.size() != 1 || listed[0].level != 1 || listed[0].brick != UVec3(1, 1, 1) || listed[0].slot != 2)
          {
            printf("[selftest] FAIL: the level bricks do not list back (%zu).\n", listed.size());
            failures++;
          }
          printf("[selftest] levels: %s\n", roundTrip && packed ? "passed" : "FAILED");
          if (!roundTrip || !packed)
          {
            printf("[selftest] FAIL: the levels did not round trip or pack (%d %d).\n",
                   roundTrip ? 1 : 0,
                   packed ? 1 : 0);
            failures++;
          }
        }
      }

      // 14. Neighbour visibility, the encoding and the weight. Every step has its own index and
      // comes back from it, a code survives its 4 bits, and a floor half a cell below a probe hides
      // what is under it and nothing above it - read through the bilinear blend of the four steps
      // around the point, which has to be exact for a plane.
      {
        bool indicesOk = true;
        std::vector<int> seen(ProbeVisibilityDirections, 0);
        for (int z = -1; z <= 1; ++z)
        {
          for (int y = -1; y <= 1; ++y)
          {
            for (int x = -1; x <= 1; ++x)
            {
              if (x == 0 && y == 0 && z == 0)
              {
                continue;
              }

              const glm::ivec3 step(x, y, z);
              const uint direction = ProbeVisibilityDirection(step);
              if (direction >= ProbeVisibilityDirections || ProbeVisibilityStep(direction) != step)
              {
                indicesOk = false;
                continue;
              }
              seen[direction]++;
            }
          }
        }

        for (int count : seen)
        {
          indicesOk = indicesOk && count == 1;
        }

        uint words[ProbeBrickPool::VisibilityWords] = {ProbeVisibilityOpenWord,
                                                       ProbeVisibilityOpenWord,
                                                       ProbeVisibilityOpenWord,
                                                       ProbeVisibilityOpenWord};
        for (uint direction = 0; direction < ProbeVisibilityDirections; ++direction)
        {
          SetProbeVisibilityCode(words, direction, direction % 16u);
        }
        for (uint direction = 0; direction < ProbeVisibilityDirections; ++direction)
        {
          indicesOk = indicesOk && ProbeVisibilityCode(words, direction) == direction % 16u;
        }

        indicesOk = indicesOk && EncodeProbeVisibility(1.0f) == ProbeVisibilityOpen &&
                    EncodeProbeVisibility(0.5f) == 7u && EncodeProbeVisibility(0.0f) == 0u &&
                    EncodeProbeVisibility(0.999f) == ProbeVisibilitySteps - 1u;

        printf("[selftest] visibility encoding: %s\n", indicesOk ? "passed" : "FAILED");
        if (!indicesOk)
        {
          printf("[selftest] FAIL: the visibility directions or codes do not round trip.\n");
          failures++;
        }

        // A floor half a cell below the probe: every downward step hits it at half its length.
        uint floorWords[ProbeBrickPool::VisibilityWords] = {ProbeVisibilityOpenWord,
                                                            ProbeVisibilityOpenWord,
                                                            ProbeVisibilityOpenWord,
                                                            ProbeVisibilityOpenWord};
        for (uint direction = 0; direction < ProbeVisibilityDirections; ++direction)
        {
          if (ProbeVisibilityStep(direction).y < 0)
          {
            SetProbeVisibilityCode(floorWords, direction, EncodeProbeVisibility(0.5f));
          }
        }

        expectClose("visibility: floor surface below and to the side",
                    ProbeVisibilityWeight(floorWords, Vec3(0.5f, -0.3f, 0.0f)),
                    1.0f,
                    1.0e-4f);
        expectClose("visibility: floor surface straight below",
                    ProbeVisibilityWeight(floorWords, Vec3(0.1f, -0.3f, 0.2f)),
                    1.0f,
                    1.0e-4f);
        expectClose("visibility: under the floor",
                    ProbeVisibilityWeight(floorWords, Vec3(0.5f, -0.7f, 0.0f)),
                    0.0f,
                    1.0e-4f);
        expectClose("visibility: under the floor, diagonal",
                    ProbeVisibilityWeight(floorWords, Vec3(-0.9f, -0.8f, 0.6f)),
                    0.0f,
                    1.0e-4f);
        // On the far face of the octant the plane is hit exactly at the step's end: t = 1 along
        // (1, -0.5, 0.67), a point at 0.9 of it is in front.
        expectClose("visibility: grazing the floor, in front",
                    ProbeVisibilityWeight(floorWords, Vec3(0.9f, -0.45f, 0.6f)),
                    1.0f,
                    1.0e-4f);
        expectClose("visibility: above the probe",
                    ProbeVisibilityWeight(floorWords, Vec3(0.7f, 0.9f, -0.4f)),
                    1.0f,
                    1.0e-4f);
      }

      // 15. A wall thinner than a cell, through the pool. Probes left of x = 4 carry 1, those right
      // of it 0, and the wall stands between the probe columns at 3.5 and 4.5. A face a twentieth of
      // a cell from the wall reads the probe across it at 0.45 with plain trilinear; with the
      // visibility it reads its own side.
      {
        ProbeVolumeData grid = makeGrid(UVec3(8, 8, 8));
        grid.visibility.assign(grid.ProbeCount() * ProbeBrickPool::VisibilityWords, ProbeVisibilityOpenWord);

        // The bake status shares the words with the directions: neither may disturb the other.
        uint statusWords[ProbeBrickPool::VisibilityWords] = {ProbeVisibilityOpenWord,
                                                             ProbeVisibilityOpenWord,
                                                             ProbeVisibilityOpenWord,
                                                             ProbeVisibilityOpenWord};
        bool statusOk                                     = GetProbeBakeStatus(statusWords) == ProbeBakeStatus::Unknown;
        for (uint value = 0; value <= (uint) ProbeBakeStatus::DroppedWalledOff; ++value)
        {
          SetProbeBakeStatus(statusWords, (ProbeBakeStatus) value);
          statusOk = statusOk && GetProbeBakeStatus(statusWords) == (ProbeBakeStatus) value;
          for (uint direction = 0; direction < ProbeVisibilityDirections; ++direction)
          {
            statusOk = statusOk && ProbeVisibilityCode(statusWords, direction) == ProbeVisibilityOpen;
          }
        }
        for (uint direction = 0; direction < ProbeVisibilityDirections; ++direction)
        {
          SetProbeVisibilityCode(statusWords, direction, 0);
        }
        statusOk = statusOk && GetProbeBakeStatus(statusWords) == ProbeBakeStatus::DroppedWalledOff;
        printf("[selftest] probe bake status: %s\n", statusOk ? "passed" : "FAILED");
        failures         += statusOk ? 0 : 1;

        const float wall  = 4.0f;
        for (uint z = 0; z < 8; ++z)
        {
          for (uint y = 0; y < 8; ++y)
          {
            for (uint x = 0; x < 8; ++x)
            {
              const size_t probe = probeIndex(grid.resolution, x, y, z);
              const float px     = (float) x + 0.5f;
              float* row         = &grid.coefficients[probe * 12];
              const float value  = px < wall ? 1.0f : 0.0f;
              row[0] = row[1] = row[2] = value;

              uint* words              = &grid.visibility[probe * ProbeBrickPool::VisibilityWords];
              for (uint direction = 0; direction < ProbeVisibilityDirections; ++direction)
              {
                const glm::ivec3 step = ProbeVisibilityStep(direction);
                if (step.x != 0 && (wall - px) * (float) step.x > 0.0f && std::abs(wall - px) < 1.0f)
                {
                  SetProbeVisibilityCode(words, direction, EncodeProbeVisibility(std::abs(wall - px)));
                }
              }
            }
          }
        }

        ProbeBrickPool pool;
        String error;
        if (!BuildProbeBrickPool(grid, pool, error))
        {
          printf("[selftest] FAIL: the wall grid did not pack: %s\n", error.c_str());
          failures++;
        }
        else
        {
          const float y00     = 0.282095f;
          const Vec3 litFace  = Vec3(3.95f, 3.5f, 3.5f);
          const Vec3 darkFace = Vec3(4.05f, 3.5f, 3.5f);
          const Vec3 lit      = SampleProbeBrickPoolCPU(pool, litFace, Vec3(-1, 0, 0), nullptr, 0.0f);
          const Vec3 dark     = SampleProbeBrickPoolCPU(pool, darkFace, Vec3(1, 0, 0), nullptr, 0.0f);
          const Vec3 litPlain = SampleProbeBrickPoolCPU(pool, litFace, Vec3(-1, 0, 0), nullptr, 0.0f, nullptr, false);
          printf("[selftest] thin wall: lit face %.4f (plain trilinear %.4f), dark face %.4f\n",
                 lit.x / y00,
                 litPlain.x / y00,
                 dark.x / y00);
          expectClose("thin wall: lit face reads its own side", lit.x / y00, 1.0f, 0.01f);
          expectClose("thin wall: dark face reads its own side", dark.x / y00, 0.0f, 0.01f);
          expectClose("thin wall: plain trilinear still leaks (control)", litPlain.x / y00, 0.55f, 0.01f);

          // A face in open space, a cell from the wall, is untouched: every tap sees it.
          const Vec3 open = SampleProbeBrickPoolCPU(pool, Vec3(2.2f, 3.5f, 3.5f), Vec3(0, 1, 0), nullptr, 0.0f);
          expectClose("thin wall: open space unchanged", open.x / y00, 1.0f, 1.0e-4f);

          // 16. Probe zones on the same wall, without the visibility so the zone alone decides. The
          // zone holds the dark side. An object in it reads none of the lit side however close to the
          // wall it stands, one outside reads none of the dark side, and halfway through a change of
          // zone it reads both. The file's own texels stay as they were.
          const ProbeZoneBoxArray zones = {MakeProbeZoneBox(Mat4(1.0f), Vec3(wall, 0.0f, 0.0f), Vec3(8.0f))};
          ProbeBrickPool stamped        = pool;
          StampProbeZones(pool, zones, stamped.pool);

          const auto zoned = [&](const Vec3& at, uint from, uint to, float blend) -> float
          {
            ProbeZoneFilter filter;
            filter.enabled = true;
            filter.from    = from;
            filter.to      = to;
            filter.blend   = blend;
            return SampleProbeBrickPoolCPU(stamped, at, Vec3(1, 0, 0), nullptr, 0.0f, nullptr, false, filter).x / y00;
          };

          const uint darkZone = FindProbeZone(zones, darkFace);
          expectClose("zone: id of a point inside", (float) darkZone, 1.0f, 0.0f);
          expectClose("zone: id of a point outside", (float) FindProbeZone(zones, litFace), 0.0f, 0.0f);
          expectClose("zone: inside, against the wall", zoned(darkFace, darkZone, darkZone, 1.0f), 0.0f, 1.0e-4f);
          expectClose("zone: outside, against the wall",
                      zoned(litFace, ProbeZoneOutside, ProbeZoneOutside, 1.0f),
                      1.0f,
                      1.0e-4f);
          expectClose("zone: halfway through a door",
                      zoned(Vec3(4.0f, 3.5f, 3.5f), ProbeZoneOutside, darkZone, 0.5f),
                      0.5f,
                      1.0e-3f);
          expectClose("zone: a cell without a probe of the zone reads every probe",
                      zoned(Vec3(2.0f, 3.5f, 3.5f), darkZone, darkZone, 1.0f),
                      1.0f,
                      1.0e-4f);
          expectClose("zone: a disabled filter reads the stamped pool as before",
                      SampleProbeBrickPoolCPU(stamped, litFace, Vec3(-1, 0, 0), nullptr, 0.0f, nullptr, false).x / y00,
                      litPlain.x / y00,
                      1.0e-6f);
          expectClose("zone: a building over the zone is not filtered",
                      IsTooLargeForProbeZones(zones, Vec3(0.0f), Vec3(9.0f)) ? 1.0f : 0.0f,
                      1.0f,
                      0.0f);
        }
      }

      printf("[selftest] %s\n", failures == 0 ? "passed" : "FAILED");
      return failures == 0 ? 0 : 1;
    }

    void PrintUsage()
    {
      printf("Usage: ProbeBake --root <resources> --scene <file> --out <file.pbs> [options]\n");
      printf("\n");
      printf("  --root <dir>       Resource root of the project (its Resources folder).\n");
      printf("  --scene <path>     Scene file, relative to the resource root.\n");
      printf("  --out <path>       Output .pbs brick pool path, relative to the resource root.\n");
      printf("  --lightmap <path>  Bake the scene's lightmaps into this .lmp instead of a probe volume.\n");
      printf("  --tpu <n>          Lightmap texels per world unit. Default 5.\n");
      printf("  --lm-atlas <n>     Lightmap atlas side. Default 1024.\n");
      printf("  --lm-samples <n>   Paths per lightmap texel. Default 128.\n");
      printf("  --lm-bounces <n>   Bounces per lightmap path. Default 3.\n");
      printf("  --lm-denoise <n>   Lightmap denoise iterations. Default 2.\n");
      printf("  --lm-png <prefix>  Also write each atlas as <prefix><index>.png, tone mapped.\n");
      printf("  --lm-apply         Link the entities to the bake and save the scene.\n");
      printf("  --cpu              Trace the probes and the lightmaps on the CPU. By default a compute\n");
      printf("                     tracer runs the paths on the GPU: Vulkan on the most capable, least busy\n");
      printf("                     GPU, else OpenGL 4.3, else the CPU. TK_GPUBAKE_API=gl|vulkan forces an\n");
      printf("                     API, TK_GPUBAKE_DEVICE=<name part or index> a Vulkan GPU.\n");
      printf("  --res <x,y,z>      Probes per axis, rounded up to whole 8 probe bricks. Default 8,4,8.\n");
      printf("  --spacing <m>      Probe spacing in world units, kept exactly: the box grows around its\n");
      printf("                     centre to whole 8 probe bricks at it. Overrides --res.\n");
      printf("  --samples <n>      Paths per probe. Default 512.\n");
      printf("  --bounces <n>      Surface bounces per path. Default 4.\n");
      printf("  --box <minx,miny,minz,maxx,maxy,maxz>\n");
      printf("                     World space volume box. Default: the scene bounds, padded.\n");
      printf("  --placement <voxels|rays>\n");
      printf("                     How the probes are placed. voxels (default) drops a probe in a voxel a\n");
      printf("                     triangle touches or in empty space the sky does not reach; rays runs the\n");
      printf("                     validity rays with relocation.\n");
      printf("  --voxel-size <m>   Edge of a placement voxel. Default 0.1, grown on a box too large for it.\n");
      printf("  --voxel-push <c>   Furthest a probe in a wall or right beside one is moved into the open, in\n");
      printf("                     cells. Default 0.5, 0 drops it.\n");
      printf("  --visibility <0|1> Whether the bake casts the probes' 26 direction neighbour visibility and\n");
      printf("                     --inspect / --pick weigh taps by it, as the runtime does (1, default).\n");
      printf("                     0 bakes and reads plain trilinear, to measure what it buys; a\n");
      printf("                     --refine-reference keeps its own.\n");
      printf("  --directional <s>  L1 strength --inspect and --pick sample with, 0 to 1. 0 reads the DC term\n");
      printf("                     alone, for comparison; the runtime always applies it in full. Default 1.\n");
      printf("  --hide <name>      Leave the entity with this name out of the bake, e.g. a marker cube.\n");
      printf("                     May repeat.\n");
      printf("  --pick <x,y,z,dx,dy,dz>\n");
      printf("                     Cast a ray into the scene instead of baking and print the surface it hits:\n");
      printf("                     point and geometric normal. With --inspect, inspect the pool there too.\n");
      printf("                     Needs --root and --scene, not --out. May repeat.\n");
      printf("  --place <x,y,z,cell>\n");
      printf("                     Run the bake's probe placement at a lattice position for a cell size and\n");
      printf("                     print the verdict. Needs --root and --scene. May repeat.\n");
      printf("  --level-seams <file>\n");
      printf("                     Read a baked .pbs and report how much the light steps across the faces of\n");
      printf("                     its level bricks.\n");
      printf("  --inspect <file>   Read a baked .pbs instead of baking, and for every --sample print the\n");
      printf("                     value and the 4x4x4 probes around its cell: coverage, value.\n");
      printf("                     Needs only --sample; --sample may repeat.\n");
      printf("  --sample <x,y,z,nx,ny,nz>\n");
      printf("                     After the round trip, sample the loaded pool at that point and\n");
      printf("                     print the value and the volume weight.\n");
      printf("  --quality <l1|l2>  Coefficients the bake projects. The pool uploads DC and L1. Default l1.\n");
      printf("  --seed <n>         Sampling seed. Default 0.\n");
      printf("  --denoise <n>      Grid relaxation passes after tracing. Default 2, 0 keeps raw.\n");
      printf("  --budget <MB>      Largest pool the bake may produce. Refused before tracing when the\n");
      printf("                     bricks in the box need more; with --refine the levels get what the\n");
      printf("                     base left, most wrong surface first. Default 0, no limit.\n");
      printf("  --refine <levels>  After the bake, work out where finer levels (1 / split the spacing each)\n");
      printf("                     are needed and report what they would hold and cost. The pool is\n");
      printf("                     written at the base level only. Default 0, no analysis.\n");
      printf("  --refine-samples <n>\n");
      printf(
          "                     Paths per probe the --refine verification traces. Default 128, 0 is as --samples.\n");
      printf("  --refine-split <n> Children per axis a brick splits into, 2 or 3. Default 3.\n");
      printf("  --refine-placement feature|geometry|error\n");
      printf("                     feature (default): keep the children next to a solid, sheet or gap\n");
      printf("                     thinner than the parent spacing, decided over the whole tree before\n");
      printf("                     anything is traced; a budget goes to the thinnest features first.\n");
      printf("                     geometry: keep every child a triangle reaches into, as Unity's APV\n");
      printf("                     places bricks. error: keep the children the level above reads wrong\n");
      printf("                     against a finer trace; the area / share / weight flags tune it.\n");
      printf("  --refine-feature <cells>\n");
      printf("                     feature placement: face area, in child cells, next to such a feature\n");
      printf("                     that keeps a child. Default 1.\n");
      printf("  --refine-area <m2> Wrong face area that keeps a finer octant. Default 0.25.\n");
      printf("  --refine-share <s> Share of an octant's faces read wrong that keeps it too. Default 0.2.\n");
      printf("  --refine-occluded  Verify only the octants whose lookup reads a probe it can not see.\n");
      printf("  --refine-reference <file>\n");
      printf("                     A .pbs of the same volume at a fine spacing: grade the base and the levels\n");
      printf("                     against it and report the face area each reads wrong.\n");
      printf("  --refine-wrong <path>\n");
      printf("                     With --refine-reference, list the points the levels read wrong: level,\n");
      printf("                     position, normal, the value read, the reference's.\n");
      printf("  --refine-budget <MB>\n");
      printf("                     Most pool the levels may add; the octants that read the most surface\n");
      printf("                     wrong are kept first. Default 0, no limit.\n");
      printf("  --refine-report <path>\n");
      printf("  --refine-weight <w>  most a wrong point weighs by its contrast (default 4, 1 = unweighted)\n");
      printf("  --refine-concurrent <n>  regions the verification traces at once (default 4)\n");
      printf("  --refine-verified <path>  every octant the verification measured, kept or not\n");
      printf("                     Write the regions --refine keeps, one per line: level, box min,\n");
      printf("                     box max (volume space), points, wrong points, wrong area.\n");
    }

    /**
     * Prints what the lookup sees at a point of a baked pool: the sample, the probes it read with
     * their weights, and every probe of the base lattice's 4x4x4 block around the cell with its
     * coverage and value, so a band or a leak can be read probe by probe instead of guessed at from
     * the frame.
     */
    /** --directional: the L1 strength --inspect and --pick sample with; the runtime uses 1. */
    float g_inspectDirectional = 1.0f;

    /**
     * --visibility: whether a bake casts the neighbour visibility, and whether --inspect and --pick
     * weigh the taps by it, as the runtime does.
     */
    bool g_inspectVisibility   = true;

    /**
     * --level-seams: reads the pool on both sides of every face of every level brick, a hair apart,
     * and reports how much the light steps there. The normal lies in the face, so the lookup's shift
     * moves both reads alike and the step is the pool's own.
     */
    int MeasureLevelSeams(const ProbeBrickPool& pool)
    {
      constexpr int FacePoints                     = 6;
      constexpr float GapCells                     = 0.02f;
      constexpr float MinMean                      = 0.02f;
      constexpr float VisibleStep                  = 0.1f;
      constexpr float MinVolumeWeight              = 0.5f;

      const std::vector<ProbeLevelBrickRef> bricks = ListProbeLevelBricks(pool);
      const Vec3 size                              = pool.boxMax - pool.boxMin;
      size_t pairs                                 = 0;
      size_t visible                               = 0;
      double sumStep                               = 0.0;
      float maxStep                                = 0.0f;
      for (const ProbeLevelBrickRef& brick : bricks)
      {
        const float scale    = (float) std::pow((float) ProbeBrickPool::LevelSplit, (float) brick.level);
        const Vec3 cell      = size / (Vec3(pool.probeGrid) * scale);
        const Vec3 brickSize = cell * (float) ProbeBrickPool::BrickProbes;
        const Vec3 boxMin    = pool.boxMin + Vec3(brick.brick) * brickSize;

        for (int axis = 0; axis < 3; ++axis)
        {
          const int u = (axis + 1) % 3;
          const int v = (axis + 2) % 3;
          for (int side = 0; side < 2; ++side)
          {
            for (int a = 0; a < FacePoints; ++a)
            {
              for (int b = 0; b < FacePoints; ++b)
              {
                Vec3 point   = boxMin;
                point[axis] += side * brickSize[axis];
                point[u]    += (a + 0.5f) / FacePoints * brickSize[u];
                point[v]    += (b + 0.5f) / FacePoints * brickSize[v];

                Vec3 gap(0.0f);
                gap[axis] = GapCells * cell[axis];
                Vec3 normal(0.0f);
                normal[u]           = 1.0f;

                const Vec3 inside   = Vec3(pool.transform * Vec4(point - gap * (side ? 1.0f : -1.0f), 1.0f));
                const Vec3 outside  = Vec3(pool.transform * Vec4(point + gap * (side ? 1.0f : -1.0f), 1.0f));
                const Vec3 worldN   = glm::normalize(Vec3(pool.transform * Vec4(normal, 0.0f)));

                float insideWeight  = 0.0f;
                float outsideWeight = 0.0f;
                const Vec3 in       = SampleProbeBrickPoolCPU(pool, inside, worldN, &insideWeight);
                const Vec3 out      = SampleProbeBrickPoolCPU(pool, outside, worldN, &outsideWeight);
                if (insideWeight < MinVolumeWeight || outsideWeight < MinVolumeWeight)
                {
                  continue;
                }

                const float a0   = (in.x + in.y + in.z) / 3.0f;
                const float a1   = (out.x + out.y + out.z) / 3.0f;
                const float mean = 0.5f * (a0 + a1);
                if (mean < MinMean)
                {
                  continue;
                }

                const float step  = std::fabs(a0 - a1) / mean;
                sumStep          += step;
                maxStep           = std::max(maxStep, step);
                visible          += step > VisibleStep ? 1 : 0;
                ++pairs;
              }
            }
          }
        }
      }

      printf("Level seams: %zu level bricks, %zu pairs across their faces, mean step %.2f%%, max %.1f%%, "
             "%zu pairs (%.2f%%) step more than %.0f%%.\n",
             bricks.size(),
             pairs,
             pairs > 0 ? 100.0 * sumStep / (double) pairs : 0.0,
             100.0f * maxStep,
             visible,
             pairs > 0 ? 100.0 * (double) visible / (double) pairs : 0.0,
             100.0f * VisibleStep);
      return 0;
    }

    void InspectProbeBrickPool(const ProbeBrickPool& pool, const Vec3& position, const Vec3& normal)
    {
      float weight = 0.0f;
      ProbeSampleTaps taps;
      const Vec3 lit =
          SampleProbeBrickPoolCPU(pool, position, normal, &weight, g_inspectDirectional, &taps, g_inspectVisibility);
      printf("Sample (%.3f %.3f %.3f) n (%.2f %.2f %.2f): %.4f %.4f %.4f (weight %.3f).\n",
             position.x,
             position.y,
             position.z,
             normal.x,
             normal.y,
             normal.z,
             lit.x,
             lit.y,
             lit.z,
             weight);

      const Vec3 size       = pool.boxMax - pool.boxMin;
      const Vec3 grid       = Vec3(pool.probeGrid);
      const Vec3 local      = Vec3(glm::inverse(pool.transform) * Vec4(position, 1.0f));
      const Vec3 q          = glm::clamp((local - pool.boxMin) / size * grid - 0.5f, Vec3(0.0f), grid - 1.0f);
      const glm::ivec3 cell = glm::ivec3(glm::floor(q));
      const Vec3 frac       = q - Vec3(cell);
      const Vec3 localN     = glm::normalize(Vec3(glm::inverse(pool.transform) * Vec4(normal, 0.0f)));

      for (int i = 0; i < taps.count; ++i)
      {
        printf("  read (%7.3f %7.3f %7.3f) weight %.4f, visibility %.3f\n",
               taps.positions[i].x,
               taps.positions[i].y,
               taps.positions[i].z,
               taps.weights[i],
               taps.visibility[i]);
      }

      printf("  base cell %d %d %d, frac %.3f %.3f %.3f.\n", cell.x, cell.y, cell.z, frac.x, frac.y, frac.z);

      for (int i = 0; i < 64; ++i)
      {
        const glm::ivec3 probe = cell + glm::ivec3(i & 3, (i >> 2) & 3, (i >> 4) & 3) - 1;
        if (glm::any(glm::lessThan(probe, glm::ivec3(0))) ||
            glm::any(glm::greaterThanEqual(probe, glm::ivec3(pool.probeGrid))))
        {
          continue;
        }

        Vec3 dc(0.0f);
        bool coverage         = false;
        const bool slotted    = ReadProbeBrickPoolProbe(pool, UVec3(probe), dc, coverage);

        const Vec3 probeLocal = pool.boxMin + (Vec3(probe) + 0.5f) / grid * size;
        const Vec3 probeWorld = Vec3(pool.transform * Vec4(probeLocal, 1.0f));
        const float side      = glm::dot(probeLocal - local, localN);
        const bool corner =
            glm::all(glm::greaterThanEqual(probe, cell)) && glm::all(glm::lessThanEqual(probe, cell + glm::ivec3(1)));

        printf("  %s %3d %3d %3d at (%7.3f %7.3f %7.3f) side %+.3f  %s  %.4f %.4f %.4f\n",
               corner ? "*" : " ",
               probe.x,
               probe.y,
               probe.z,
               probeWorld.x,
               probeWorld.y,
               probeWorld.z,
               side,
               !slotted ? "no brick " : (coverage ? "covered  " : "uncovered"),
               dc.x * 0.282095f,
               dc.y * 0.282095f,
               dc.z * 0.282095f);
      }
    }

    bool ParseFloat3(const char* text, Vec3& out)
    {
      float x = 0.0f;
      float y = 0.0f;
      float z = 0.0f;
      if (sscanf(text, "%f,%f,%f", &x, &y, &z) != 3)
      {
        return false;
      }
      out = Vec3(x, y, z);
      return true;
    }

    bool ParseUInt3(const char* text, UVec3& out)
    {
      unsigned x = 0;
      unsigned y = 0;
      unsigned z = 0;
      if (sscanf(text, "%u,%u,%u", &x, &y, &z) != 3)
      {
        return false;
      }
      out = UVec3(x, y, z);
      return true;
    }

    bool ParseFloat6(const char* text, Vec3& min, Vec3& max)
    {
      float values[6] = {};
      if (sscanf(text, "%f,%f,%f,%f,%f,%f", &values[0], &values[1], &values[2], &values[3], &values[4], &values[5]) !=
          6)
      {
        return false;
      }
      min = Vec3(values[0], values[1], values[2]);
      max = Vec3(values[3], values[4], values[5]);
      return true;
    }
  } // namespace

  /** Writes atlas `index` of `data` as a tone mapped PNG, for a look at the bake without the editor. */
  void WriteLightmapPreview(const LightmapData& data, size_t index, const String& file)
  {
    const size_t texels = data.AtlasTexels();
    std::vector<ubyte> rgb(texels * 3);
    for (size_t i = 0; i < texels; ++i)
    {
      for (int c = 0; c < 3; ++c)
      {
        // Reinhard and the sRGB curve: the stored value is E / pi, which for a white surface is
        // the reflected radiance the frame would show before exposure.
        const float linear = ProbeFloatFromHalf(data.atlases[index][i * 4 + c]);
        const float mapped = linear / (1.0f + linear);
        const float srgb   = mapped <= 0.0031308f ? mapped * 12.92f : 1.055f * std::pow(mapped, 1.0f / 2.4f) - 0.055f;
        rgb[i * 3 + c]     = (ubyte) glm::clamp(srgb * 255.0f + 0.5f, 0.0f, 255.0f);
      }
    }

    WritePNG(file, (int) data.atlasWidth, (int) data.atlasHeight, 3, rgb.data(), (int) data.atlasWidth * 3);
  }

  int RunLightmapBake(const LightProbeBake::LightmapBakeRequest& baseRequest,
                      const String& resourceRoot,
                      const String& file,
                      const String& pngPrefix,
                      bool apply,
                      bool useGpu,
                      const ScenePtr& scene)
  {
    LightProbeBake::LightmapBakeRequest request = baseRequest;

    // Without Vulkan the GPU tracer needs a real GL 4.3 context. The engine itself runs on the null
    // backend with SDL's dummy video driver, which has no GL, so the hint is lifted for this context; an
    // SDL_VIDEODRIVER set in the environment still wins (offscreen, for a box without a display).
    LightProbeBake::GpuBakeContext gpuContext;
    if (useGpu)
    {
      SDL_SetHint(SDL_HINT_VIDEODRIVER, nullptr);

      String gpuError;
      if (gpuContext.Create(gpuError))
      {
        request.gpu = &gpuContext;
      }
      else
      {
        printf("[ProbeBake] no GPU tracer (%s), tracing on the CPU.\n", gpuError.c_str());
      }
    }
    request.onProgress = [](float progress, const char* step) -> void
    {
      static int lastPercent = -1;
      const int percent      = (int) (progress * 100.0f);
      if (percent != lastPercent && percent % 10 == 0)
      {
        lastPercent = percent;
        printf("[ProbeBake] %s %d%%\n", step, percent);
      }
    };

    LightProbeBake::LightmapBakeJob job;
    String error;
    if (!LightProbeBake::PrepareLightmapBake(request, job, error))
    {
      printf("[ProbeBake] lightmap bake refused: %s\n", error.c_str());
      return 1;
    }

    printf("[ProbeBake] lightmapping %zu entities over %zu meshes (%u prefab entities skipped)\n",
           job.instances.size(),
           job.meshes.size(),
           job.skippedPrefabEntities);

    LightmapData data;
    LightProbeBake::LightmapBakeStats stats;
    if (!LightProbeBake::BakeLightmaps(job, request, data, stats, error))
    {
      printf("[ProbeBake] lightmap bake failed: %s\n", error.c_str());
      return 1;
    }

    const String absolute = std::filesystem::path(file).is_absolute() ? file : ConcatPaths({resourceRoot, file});
    if (!SaveLightmapData(absolute, data))
    {
      printf("[ProbeBake] '%s' could not be written.\n", absolute.c_str());
      return 1;
    }

    printf("[ProbeBake] wrote '%s': %u atlases of %ux%u, %zu texels, %.2f texels per unit, %.1f s on %s\n",
           absolute.c_str(),
           stats.atlases,
           stats.atlasSize.x,
           stats.atlasSize.y,
           stats.coveredTexels,
           stats.texelsPerUnit,
           stats.seconds,
           stats.device.c_str());

    if (!pngPrefix.empty())
    {
      for (size_t a = 0; a < data.atlases.size(); ++a)
      {
        const String png = pngPrefix + std::to_string(a) + ".png";
        WriteLightmapPreview(data, a, png);
        printf("[ProbeBake] preview '%s'\n", png.c_str());
      }
    }

    // Round trip: what the runtime will read.
    LightmapData reread;
    if (!LoadLightmapData(absolute, reread) || reread.atlases.size() != data.atlases.size() ||
        reread.unwraps.size() != data.unwraps.size())
    {
      printf("[ProbeBake] the written lightmap does not read back.\n");
      return 1;
    }

    if (apply)
    {
      // The component stores the path relative to the Resources folder when it is inside it.
      String stored = absolute;
      String root   = resourceRoot;
      NormalizePathInplace(stored);
      NormalizePathInplace(root);
      if (stored.rfind(root, 0) == 0)
      {
        stored = stored.substr(root.size());
        while (!stored.empty() && (stored[0] == '/' || stored[0] == '\\'))
        {
          stored.erase(0, 1);
        }
      }

      LightProbeBake::ApplyLightmapBake(job, stored);
      scene->Save(false);
      printf("[ProbeBake] linked %zu entities to '%s' and saved the scene.\n", job.instances.size(), stored.c_str());
    }

    return 0;
  }

  int ProbeBakeMain(int argc, char* argv[])
  {
    String resourceRoot;
    String sceneFile;
    String outFile;
    String qualityArg = "l1";

    LightProbeBake::BakeRequest request;
    bool boxGiven         = false;

    /** --refine: levels the refinement analysis looks at, and where its regions are written. */
    int refineLevels      = 0;
    int refineSamples     = 128;
    int refineSplit       = 3;
    double refineBudgetMB = 0.0;
    String refineReference;
    String refineWrongFile;
    String listLevelsFile;
    bool refineOnlyOccluded                         = false;
    LightProbeBake::RefinePlacement refinePlacement = LightProbeBake::RefinePlacement::Feature;
    float refineArea                                = -1.0f;
    float refineFeatureCells                        = -1.0f;
    float refineShare                               = -1.0f;
    String refineReportFile;
    String refineVerifiedFile;
    Vec3 refineProbePoint   = Vec3(0.0f);
    float refineProbeRadius = 0.0f;
    float refineWeight      = -1.0f;
    int refineConcurrent    = 0;

    Vec3 samplePosition(0.0f);
    Vec3 sampleNormal(0.0f, 1.0f, 0.0f);
    bool sampleGiven = false;

    /** --inspect reads this file instead of baking, and dumps every --sample given. */
    String inspectFile;
    String seamFile;
    std::vector<std::pair<Vec3, Vec3>> inspectSamples;

    /** --hide: entities left out of the bake. --pick: rays cast into the scene instead of a bake. */
    StringArray hiddenEntities;

    /** --voxel-probes: points and radii around which the pool's probes are listed with their voxel. */
    std::vector<Vec4> voxelProbes;
    Vec3 voxelBoxMin(0.0f);
    Vec3 voxelBoxMax(0.0f);

    /** --where: names whose world bounds to print, every entity whose name contains it. */
    StringArray whereNames;
    std::vector<std::pair<Vec3, Vec3>> picks;

    /** --place: lattice positions to run the bake's probe placement on, x,y,z,cell each. */
    std::vector<std::pair<Vec3, float>> placements;

    /** Probe spacing to bake at; zero keeps --res. */
    float spacing = 0.0f;

    /** --lightmap: bakes the scene's lightmaps into this file instead of a probe volume. */
    String lightmapFile;
    String lightmapPng;
    bool lightmapApply = false;
    bool lightmapGpu   = true;
    LightProbeBake::LightmapBakeRequest lightmapRequest;

    for (int i = 1; i < argc; ++i)
    {
      const String flag = argv[i];
      auto next         = [&](const char* name) -> const char*
      {
        if (i + 1 >= argc)
        {
          printf("%s needs a value.\n", name);
          return nullptr;
        }
        return argv[++i];
      };

      if (flag == "--help" || flag == "-h")
      {
        PrintUsage();
        return 0;
      }
      else if (flag == "--selftest")
      {
        return RunSelfTest();
      }
      else if (flag == "--root")
      {
        const char* value = next("--root");
        if (value == nullptr)
        {
          return 1;
        }
        resourceRoot = value;
      }
      else if (flag == "--scene")
      {
        const char* value = next("--scene");
        if (value == nullptr)
        {
          return 1;
        }
        sceneFile = value;
      }
      else if (flag == "--out")
      {
        const char* value = next("--out");
        if (value == nullptr)
        {
          return 1;
        }
        outFile = value;
      }
      else if (flag == "--res")
      {
        const char* value = next("--res");
        if (value == nullptr || !ParseUInt3(value, request.resolution))
        {
          printf("--res expects x,y,z.\n");
          return 1;
        }
      }
      else if (flag == "--refine")
      {
        const char* value = next("--refine");
        if (value == nullptr)
        {
          return 1;
        }
        refineLevels = std::max(0, std::atoi(value));
      }
      else if (flag == "--refine-samples")
      {
        const char* value = next("--refine-samples");
        if (value == nullptr)
        {
          return 1;
        }
        refineSamples = std::max(0, std::atoi(value));
      }
      else if (flag == "--refine-split")
      {
        const char* value = next("--refine-split");
        if (value == nullptr)
        {
          return 1;
        }
        refineSplit = std::max(2, std::atoi(value));
      }
      else if (flag == "--refine-area" || flag == "--refine-share")
      {
        const char* value = next(flag.c_str());
        if (value == nullptr)
        {
          return 1;
        }
        (flag == "--refine-area" ? refineArea : refineShare) = std::max(0.0f, (float) std::atof(value));
      }
      else if (flag == "--refine-placement")
      {
        const char* value = next("--refine-placement");
        if (value == nullptr)
        {
          return 1;
        }
        const String placement = value;
        if (placement == "geometry")
        {
          refinePlacement = LightProbeBake::RefinePlacement::Geometry;
        }
        else if (placement == "error")
        {
          refinePlacement = LightProbeBake::RefinePlacement::Error;
        }
        else if (placement == "feature")
        {
          refinePlacement = LightProbeBake::RefinePlacement::Feature;
        }
        else
        {
          printf("--refine-placement takes geometry, error or feature.\n");
          return 1;
        }
      }
      else if (flag == "--refine-feature")
      {
        const char* value = next("--refine-feature");
        if (value == nullptr)
        {
          return 1;
        }
        refineFeatureCells = std::max(0.0f, (float) std::atof(value));
      }
      else if (flag == "--refine-occluded")
      {
        refineOnlyOccluded = true;
      }
      else if (flag == "--refine-wrong")
      {
        const char* value = next("--refine-wrong");
        if (value == nullptr)
        {
          return 1;
        }
        refineWrongFile = value;
      }
      else if (flag == "--refine-reference")
      {
        const char* value = next("--refine-reference");
        if (value == nullptr)
        {
          return 1;
        }
        refineReference = value;
      }
      else if (flag == "--refine-budget")
      {
        const char* value = next("--refine-budget");
        if (value == nullptr)
        {
          return 1;
        }
        refineBudgetMB = std::max(0.0, std::atof(value));
      }
      else if (flag == "--refine-concurrent")
      {
        const char* value = next("--refine-concurrent");
        if (value == nullptr)
        {
          return 1;
        }
        refineConcurrent = std::atoi(value);
      }
      else if (flag == "--refine-weight")
      {
        const char* value = next("--refine-weight");
        if (value == nullptr)
        {
          return 1;
        }
        refineWeight = (float) std::atof(value);
      }
      else if (flag == "--refine-probe")
      {
        const char* value = next("--refine-probe");
        if (value == nullptr)
        {
          return 1;
        }
        float x = 0.0f, y = 0.0f, z = 0.0f, r = 0.0f;
        if (std::sscanf(value, "%f,%f,%f,%f", &x, &y, &z, &r) != 4)
        {
          printf("--refine-probe takes x,y,z,radius.\n");
          return 1;
        }
        refineProbePoint  = Vec3(x, y, z);
        refineProbeRadius = r;
      }
      else if (flag == "--refine-verified")
      {
        const char* value = next("--refine-verified");
        if (value == nullptr)
        {
          return 1;
        }
        refineVerifiedFile = value;
      }
      else if (flag == "--refine-report")
      {
        const char* value = next("--refine-report");
        if (value == nullptr)
        {
          return 1;
        }
        refineReportFile = value;
      }
      else if (flag == "--budget")
      {
        const char* value = next("--budget");
        if (value == nullptr)
        {
          return 1;
        }
        request.memoryBudgetBytes = (size_t) (std::max(0.0, std::atof(value)) * 1024.0 * 1024.0);
      }
      else if (flag == "--spacing")
      {
        const char* value = next("--spacing");
        if (value == nullptr)
        {
          return 1;
        }
        spacing = std::max(0.0f, (float) std::atof(value));
      }
      else if (flag == "--samples")
      {
        const char* value = next("--samples");
        if (value == nullptr)
        {
          return 1;
        }
        request.samples = std::max(1, std::atoi(value));
      }
      else if (flag == "--bounces")
      {
        const char* value = next("--bounces");
        if (value == nullptr)
        {
          return 1;
        }
        request.bounces = std::max(1, std::atoi(value));
      }
      else if (flag == "--seed")
      {
        const char* value = next("--seed");
        if (value == nullptr)
        {
          return 1;
        }
        request.seed = (uint) std::strtoul(value, nullptr, 10);
      }
      else if (flag == "--denoise")
      {
        const char* value = next("--denoise");
        if (value == nullptr)
        {
          return 1;
        }
        request.denoiseIterations = std::max(0, std::atoi(value));
      }
      else if (flag == "--quality")
      {
        const char* value = next("--quality");
        if (value == nullptr)
        {
          return 1;
        }
        qualityArg = value;
      }
      else if (flag == "--box")
      {
        const char* value = next("--box");
        if (value == nullptr || !ParseFloat6(value, request.boxMin, request.boxMax))
        {
          printf("--box expects minx,miny,minz,maxx,maxy,maxz.\n");
          return 1;
        }
        boxGiven = true;
      }
      else if (flag == "--sample")
      {
        const char* value = next("--sample");
        if (value == nullptr || !ParseFloat6(value, samplePosition, sampleNormal))
        {
          printf("--sample expects x,y,z,nx,ny,nz.\n");
          return 1;
        }
        sampleGiven = true;
        inspectSamples.push_back({samplePosition, sampleNormal});
      }
      else if (flag == "--directional")
      {
        const char* value = next("--directional");
        if (value == nullptr)
        {
          return 1;
        }
        g_inspectDirectional = glm::clamp((float) std::atof(value), 0.0f, 1.0f);
      }
      else if (flag == "--placement")
      {
        const char* value = next("--placement");
        if (value == nullptr)
        {
          return 1;
        }

        const String mode = value;
        if (mode == "voxels")
        {
          request.leak.placement = LightProbeBake::ProbePlacementMode::Voxels;
        }
        else if (mode == "rays")
        {
          request.leak.placement = LightProbeBake::ProbePlacementMode::Rays;
        }
        else
        {
          printf("--placement takes voxels or rays.\n");
          return 1;
        }
      }
      else if (flag == "--voxel-size")
      {
        const char* value = next("--voxel-size");
        if (value == nullptr)
        {
          return 1;
        }

        const float size = (float) std::atof(value);
        if (size <= 0.0f)
        {
          printf("--voxel-size takes a positive size in world units.\n");
          return 1;
        }
        request.leak.voxelSize = size;
      }
      else if (flag == "--voxel-push")
      {
        const char* value = next("--voxel-push");
        if (value == nullptr)
        {
          return 1;
        }
        request.leak.voxelPush = (float) std::atof(value);
      }
      else if (flag == "--voxel-probes")
      {
        const char* value = next("--voxel-probes");
        if (value == nullptr)
        {
          return 1;
        }

        Vec4 probe;
        if (std::sscanf(value, "%f,%f,%f,%f", &probe.x, &probe.y, &probe.z, &probe.w) != 4 || probe.w <= 0.0f)
        {
          printf("--voxel-probes takes x,y,z,radius.\n");
          return 1;
        }
        voxelProbes.push_back(probe);
      }
      else if (flag == "--report-probes")
      {
        const char* value = next("--report-probes");
        if (value == nullptr)
        {
          return 1;
        }

        Vec4 point;
        if (std::sscanf(value, "%f,%f,%f,%f", &point.x, &point.y, &point.z, &point.w) != 4 || point.w <= 0.0f)
        {
          printf("--report-probes takes x,y,z,radius.\n");
          return 1;
        }
        request.reportPoints.push_back(point);
      }
      else if (flag == "--voxel-box")
      {
        const char* value = next("--voxel-box");
        if (value == nullptr)
        {
          return 1;
        }

        if (std::sscanf(value,
                        "%f,%f,%f,%f,%f,%f",
                        &voxelBoxMin.x,
                        &voxelBoxMin.y,
                        &voxelBoxMin.z,
                        &voxelBoxMax.x,
                        &voxelBoxMax.y,
                        &voxelBoxMax.z) != 6)
        {
          printf("--voxel-box takes minx,miny,minz,maxx,maxy,maxz.\n");
          return 1;
        }
      }
      else if (flag == "--visibility")
      {
        const char* value = next("--visibility");
        if (value == nullptr)
        {
          return 1;
        }
        g_inspectVisibility         = std::atoi(value) != 0;
        request.neighbourVisibility = g_inspectVisibility;
      }
      else if (flag == "--hide")
      {
        const char* value = next("--hide");
        if (value == nullptr)
        {
          return 1;
        }
        hiddenEntities.push_back(value);
      }
      else if (flag == "--pick")
      {
        const char* value = next("--pick");
        Vec3 origin(0.0f);
        Vec3 direction(0.0f);
        if (value == nullptr || !ParseFloat6(value, origin, direction) || glm::length(direction) <= 0.0f)
        {
          printf("--pick expects x,y,z,dx,dy,dz with a non zero direction.\n");
          return 1;
        }
        picks.push_back({origin, glm::normalize(direction)});
      }
      else if (flag == "--place")
      {
        const char* value = next("--place");
        Vec3 position(0.0f);
        float cell = 0.0f;
        if (value == nullptr || std::sscanf(value, "%f,%f,%f,%f", &position.x, &position.y, &position.z, &cell) != 4 ||
            cell <= 0.0f)
        {
          printf("--place expects x,y,z,cell with a positive cell.\n");
          return 1;
        }
        placements.push_back({position, cell});
      }
      else if (flag == "--where")
      {
        const char* value = next("--where");
        if (value == nullptr)
        {
          return 1;
        }
        whereNames.push_back(value);
      }
      else if (flag == "--list-levels")
      {
        const char* value = next("--list-levels");
        if (value == nullptr)
        {
          return 1;
        }
        listLevelsFile = value;
      }
      else if (flag == "--level-seams")
      {
        const char* value = next("--level-seams");
        if (value == nullptr)
        {
          return 1;
        }
        seamFile = value;
      }
      else if (flag == "--inspect")
      {
        const char* value = next("--inspect");
        if (value == nullptr)
        {
          return 1;
        }
        inspectFile = value;
      }
      else if (flag == "--lightmap")
      {
        const char* value = next("--lightmap");
        if (value == nullptr)
        {
          return 1;
        }
        lightmapFile = value;
      }
      else if (flag == "--tpu" || flag == "--lm-atlas" || flag == "--lm-samples" || flag == "--lm-bounces" ||
               flag == "--lm-denoise")
      {
        const char* value = next(flag.c_str());
        if (value == nullptr)
        {
          return 1;
        }

        if (flag == "--tpu")
        {
          lightmapRequest.texelsPerUnit = (float) std::atof(value);
        }
        else if (flag == "--lm-atlas")
        {
          lightmapRequest.atlasSize = (uint) std::atoi(value);
        }
        else if (flag == "--lm-samples")
        {
          lightmapRequest.samples = std::atoi(value);
        }
        else if (flag == "--lm-bounces")
        {
          lightmapRequest.bounces = std::atoi(value);
        }
        else
        {
          lightmapRequest.denoise = std::atoi(value);
        }
      }
      else if (flag == "--lm-png")
      {
        const char* value = next("--lm-png");
        if (value == nullptr)
        {
          return 1;
        }
        lightmapPng = value;
      }
      else if (flag == "--lm-apply")
      {
        lightmapApply = true;
      }
      else if (flag == "--cpu")
      {
        lightmapGpu = false;
      }
      else
      {
        printf("Unknown argument '%s'.\n", flag.c_str());
        PrintUsage();
        return 1;
      }
    }

    if (!seamFile.empty())
    {
      ProbeBrickPool pool;
      if (!LoadProbeBrickPool(seamFile, pool))
      {
        printf("'%s' does not load as a probe brick pool.\n", seamFile.c_str());
        return 1;
      }

      return MeasureLevelSeams(pool);
    }

    if (!inspectFile.empty() && picks.empty() && placements.empty() && voxelProbes.empty())
    {
      ProbeBrickPool pool;
      if (!LoadProbeBrickPool(inspectFile, pool))
      {
        printf("'%s' does not load as a probe brick pool.\n", inspectFile.c_str());
        return 1;
      }

      printf("%s: %ux%ux%u probes, box (%.3f %.3f %.3f) to (%.3f %.3f %.3f) in the volume's space.\n",
             inspectFile.c_str(),
             pool.probeGrid.x,
             pool.probeGrid.y,
             pool.probeGrid.z,
             pool.boxMin.x,
             pool.boxMin.y,
             pool.boxMin.z,
             pool.boxMax.x,
             pool.boxMax.y,
             pool.boxMax.z);

      // The levels: how many bricks each holds and how many of their probes carry a value. With
      // --list-levels, every level brick's box and its uncovered probes, one line each.
      const std::vector<ProbeLevelBrickRef> levelBricks = ListProbeLevelBricks(pool);
      if (!levelBricks.empty())
      {
        FILE* list = listLevelsFile.empty() ? nullptr : std::fopen(listLevelsFile.c_str(), "w");
        std::vector<size_t> bricksByLevel(ProbeBrickPool::MaxLevels + 1, 0);
        std::vector<size_t> uncoveredByLevel(ProbeBrickPool::MaxLevels + 1, 0);
        const Vec3 size = pool.boxMax - pool.boxMin;
        for (const ProbeLevelBrickRef& brick : levelBricks)
        {
          uint scale = 1;
          for (uint i = 0; i < brick.level; ++i)
          {
            scale *= ProbeBrickPool::LevelSplit;
          }

          const Vec3 resolution(pool.probeGrid * scale);
          const UVec3 first = brick.brick * ProbeBrickPool::BrickProbes;
          size_t uncovered  = 0;
          for (uint i = 0; i < ProbeBrickPool::BrickProbes * ProbeBrickPool::BrickProbes * ProbeBrickPool::BrickProbes;
               ++i)
          {
            const UVec3 local(i % ProbeBrickPool::BrickProbes,
                              (i / ProbeBrickPool::BrickProbes) % ProbeBrickPool::BrickProbes,
                              i / (ProbeBrickPool::BrickProbes * ProbeBrickPool::BrickProbes));
            Vec3 dc(0.0f);
            bool coverage = false;
            ReadProbeBrickPoolSlab(pool, brick.slot, local, dc, coverage);
            if (!coverage)
            {
              ++uncovered;
              if (list != nullptr)
              {
                const Vec3 position = pool.boxMin + (Vec3(first + local) + Vec3(0.5f)) / resolution * size;
                std::fprintf(list, "u %u %.4f %.4f %.4f\n", brick.level, position.x, position.y, position.z);
              }
            }
          }

          bricksByLevel[brick.level]    += 1;
          uncoveredByLevel[brick.level] += uncovered;
          if (list != nullptr)
          {
            const Vec3 lo = pool.boxMin + Vec3(first) / resolution * size;
            const Vec3 hi = pool.boxMin + Vec3(first + UVec3(ProbeBrickPool::BrickProbes)) / resolution * size;
            std::fprintf(list,
                         "b %u %.4f %.4f %.4f %.4f %.4f %.4f %zu\n",
                         brick.level,
                         lo.x,
                         lo.y,
                         lo.z,
                         hi.x,
                         hi.y,
                         hi.z,
                         uncovered);
          }
        }

        if (list != nullptr)
        {
          std::fclose(list);
        }

        for (uint level = 1; level <= ProbeBrickPool::MaxLevels; ++level)
        {
          if (bricksByLevel[level] > 0)
          {
            printf("  level %u: %zu bricks, %zu of %zu probes uncovered.\n",
                   level,
                   bricksByLevel[level],
                   uncoveredByLevel[level],
                   bricksByLevel[level] * 512);
          }
        }
      }

      for (const std::pair<Vec3, Vec3>& sample : inspectSamples)
      {
        InspectProbeBrickPool(pool, sample.first, glm::normalize(sample.second));
      }
      return 0;
    }

    if (resourceRoot.empty() || sceneFile.empty() ||
        (outFile.empty() && lightmapFile.empty() && picks.empty() && placements.empty() && whereNames.empty() &&
         voxelProbes.empty()))
    {
      PrintUsage();
      return 1;
    }

    request.quality = qualityArg == "l1" ? ProbeVolumeQuality::L1 : ProbeVolumeQuality::L2;

    // Unbuffered, so a failure inside the engine still leaves a trail of what was reached.
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("[ProbeBake] booting the engine (null backend)\n");

    // Boot the engine headless. Same sequence the Packer uses: no window, no GL context.
    Main* g_proxy = new Main();
    Main::SetProxy(g_proxy);

    SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    RenderSystem::UseNullBackend();

    g_proxy->PreInit();
    printf("[ProbeBake] PreInit done\n");

    String configDir = PlatformHelpers::GetUserConfigDir();
    String toolkitPath;
    if (!configDir.empty())
    {
      const String pathFile = ConcatPaths({configDir, "ToolKit", "Config", "Path.txt"});
      toolkitPath           = GetFileManager()->ReadAllText(pathFile);
      NormalizePathInplace(toolkitPath);
    }

    if (!toolkitPath.empty())
    {
      g_proxy->SetConfigPath(ConcatPaths({toolkitPath, "Config"}));

      // Engine defaults (shaders, fonts, the fallback textures) live next to the engine checkout,
      // not inside every project. A project with a MinResources.pak carries them in the pak; one
      // without it - the acceptance scenes used here - needs this path or the engine fails to
      // create its default resources before the scene loads.
      g_proxy->SetDefaultPath(ConcatPaths({toolkitPath, "Resources", "Engine"}));
    }

    NormalizePathInplace(resourceRoot);
    g_proxy->m_resourceRoot = resourceRoot;

    // A relative scene path is relative to the resource root, which is how the editor names a
    // scene. An absolute path is taken as it is.
    if (!std::filesystem::path(sceneFile).is_absolute())
    {
      sceneFile = ConcatPaths({resourceRoot, sceneFile});
    }
    NormalizePathInplace(sceneFile);

    GetLogger()->SetWriteConsoleFn([](LogType, String message) -> void { printf("%s", message.c_str()); });

    SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER);
    g_proxy->m_renderSys->SetPresentCallback([]() { /* headless, nothing to present */ });
    g_proxy->Init();

    // The files on disk, as the editor reads them, not the project's resource pak: the pak is a
    // publish snapshot and may be days old, which baked a stale scene and read a stale pool.
    GetFileManager()->m_ignorePakFile = true;
    printf("[ProbeBake] engine initialized, loading scene '%s'\n", sceneFile.c_str());

    ScenePtr scene = MakeNewPtr<Scene>();
    try
    {
      scene->SetFile(sceneFile);
      scene->Load();
      GetSceneManager()->SetCurrentScene(scene);
    }
    catch (const std::exception& exception)
    {
      printf("[ProbeBake] the scene failed to load: %s\n", exception.what());
      return 1;
    }
    catch (...)
    {
      printf("[ProbeBake] the scene failed to load with an unknown exception.\n");
      return 1;
    }
    printf("[ProbeBake] scene loaded, %zu entities\n", scene->GetEntities().size());

    for (const String& name : hiddenEntities)
    {
      EntityPtr hidden = scene->GetFirstByName(name);
      if (hidden == nullptr)
      {
        printf("--hide: no entity named '%s'.\n", name.c_str());
        return 1;
      }

      hidden->SetVisibility(false, true);
      printf("[ProbeBake] left '%s' out of the bake.\n", name.c_str());
    }

    if (!lightmapFile.empty())
    {
      lightmapRequest.scene = scene.get();
      return RunLightmapBake(lightmapRequest,
                             resourceRoot,
                             lightmapFile,
                             lightmapPng,
                             lightmapApply,
                             lightmapGpu,
                             scene);
    }

    if (!whereNames.empty())
    {
      for (const EntityPtr& entity : scene->GetEntities())
      {
        for (const String& name : whereNames)
        {
          if (entity->GetNameVal().find(name) == String::npos)
          {
            continue;
          }

          const BoundingBox box = entity->GetBoundingBox(true);
          printf("Where '%s': (%.3f %.3f %.3f) to (%.3f %.3f %.3f).\n",
                 entity->GetNameVal().c_str(),
                 box.min.x,
                 box.min.y,
                 box.min.z,
                 box.max.x,
                 box.max.y,
                 box.max.z);
        }
      }

      if (placements.empty())
      {
        return 0;
      }
    }

    if (!placements.empty())
    {
      LightProbeBake::BakeScene bakeScene;
      String error;
      if (!LightProbeBake::BuildBakeScene(scene.get(), bakeScene, error))
      {
        printf("The scene does not flatten: %s\n", error.c_str());
        return 1;
      }

      const LightProbeBake::ProbeLeakParams leak;
      for (const std::pair<Vec3, float>& placement : placements)
      {
        const LightProbeBake::ProbePlacementResult placed =
            LightProbeBake::PlaceProbe(bakeScene, placement.first, leak, placement.second);
        const LightProbeBake::ProbeValidity& validity = placed.validity;
        const char* verdict = placed.placement == LightProbeBake::ProbePlacement::Valid       ? "valid"
                              : placed.placement == LightProbeBake::ProbePlacement::Relocated ? "relocated"
                                                                                              : "invalid";
        printf("Place (%.3f %.3f %.3f) cell %.3f: %s%s, moved %.3f in %d moves to (%.3f %.3f %.3f). Validity there: "
               "back face ratio %.2f, enclosed %d, nearest front %.3f, nearest back %.3f, open %.2f.\n",
               placement.first.x,
               placement.first.y,
               placement.first.z,
               placement.second,
               verdict,
               placed.latticeBuried ? " (lattice buried, dropped)" : "",
               glm::length(placed.offset),
               placed.moves,
               placed.position.x,
               placed.position.y,
               placed.position.z,
               validity.backfaceRatio,
               validity.enclosed ? 1 : 0,
               validity.nearestFrontDistance,
               validity.nearestBackfaceDistance,
               validity.openFraction);
      }

      return 0;
    }

    if (!voxelProbes.empty())
    {
      // Every probe of the --inspect pool near the points, base and levels, with the voxel it falls in
      // on a grid built over --voxel-box exactly as the bake builds it.
      LightProbeBake::BakeScene bakeScene;
      String error;
      if (!LightProbeBake::BuildBakeScene(scene.get(), bakeScene, error))
      {
        printf("The scene does not flatten: %s\n", error.c_str());
        return 1;
      }

      ProbeBrickPool pool;
      if (inspectFile.empty() || !LoadProbeBrickPool(inspectFile, pool))
      {
        printf("--voxel-probes needs an --inspect pool that loads.\n");
        return 1;
      }

      LightProbeBake::ProbeVoxelGrid grid;
      LightProbeBake::ProbeVoxelGrid::Params params;
      params.boxMin    = voxelBoxMin;
      params.boxMax    = voxelBoxMax;
      params.voxelSize = request.leak.voxelSize;
      if (!grid.Build(bakeScene, params, error))
      {
        printf("Voxel grid: %s\n", error.c_str());
        return 1;
      }

      const char* stateNames[] = {"open", "surface", "interior"};
      const Vec3 baseCell      = (pool.boxMax - pool.boxMin) / Vec3(pool.probeGrid);
      printf("Pool box (%.3f %.3f %.3f), cell (%.4f %.4f %.4f), translation (%.3f %.3f %.3f).\n",
             pool.boxMin.x,
             pool.boxMin.y,
             pool.boxMin.z,
             baseCell.x,
             baseCell.y,
             baseCell.z,
             pool.transform[3].x,
             pool.transform[3].y,
             pool.transform[3].z);

      const auto report = [&](int level, const Vec3& local, bool covered, const Vec3& dc)
      {
        const Vec3 world = Vec3(pool.transform * Vec4(local, 1.0f));
        for (const Vec4& point : voxelProbes)
        {
          if (glm::distance(world, Vec3(point)) <= point.w)
          {
            printf("  level %d probe (%.3f %.3f %.3f) %-9s voxel %-8s %.4f %.4f %.4f\n",
                   level,
                   world.x,
                   world.y,
                   world.z,
                   covered ? "covered" : "uncovered",
                   stateNames[(int) grid.Classify(world)],
                   dc.x,
                   dc.y,
                   dc.z);
            return;
          }
        }
      };

      for (uint z = 0; z < pool.probeGrid.z; ++z)
      {
        for (uint y = 0; y < pool.probeGrid.y; ++y)
        {
          for (uint x = 0; x < pool.probeGrid.x; ++x)
          {
            Vec3 dc(0.0f);
            bool covered = false;
            if (ReadProbeBrickPoolProbe(pool, UVec3(x, y, z), dc, covered))
            {
              report(0, pool.boxMin + (Vec3(x, y, z) + Vec3(0.5f)) * baseCell, covered, dc);
            }
          }
        }
      }

      for (const ProbeLevelBrickRef& brick : ListProbeLevelBricks(pool))
      {
        const Vec3 cell = baseCell / std::pow((float) ProbeBrickPool::LevelSplit, (float) brick.level);
        for (uint p = 0; p < ProbeBrickPool::BrickProbes * ProbeBrickPool::BrickProbes * ProbeBrickPool::BrickProbes;
             ++p)
        {
          const UVec3 local(p % ProbeBrickPool::BrickProbes,
                            (p / ProbeBrickPool::BrickProbes) % ProbeBrickPool::BrickProbes,
                            p / (ProbeBrickPool::BrickProbes * ProbeBrickPool::BrickProbes));
          Vec3 dc(0.0f);
          bool covered = false;
          if (ReadProbeBrickPoolSlab(pool, brick.slot, local, dc, covered))
          {
            const Vec3 position =
                pool.boxMin + (Vec3(brick.brick * ProbeBrickPool::BrickProbes + local) + Vec3(0.5f)) * cell;
            report((int) brick.level, position, covered, dc);
          }
        }
      }

      return 0;
    }

    if (!picks.empty())
    {
      LightProbeBake::BakeScene bakeScene;
      String error;
      if (!LightProbeBake::BuildBakeScene(scene.get(), bakeScene, error))
      {
        printf("The scene does not flatten: %s\n", error.c_str());
        return 1;
      }

      ProbeBrickPool pool;
      const bool havePool = !inspectFile.empty() && LoadProbeBrickPool(inspectFile, pool);
      if (!inspectFile.empty() && !havePool)
      {
        printf("'%s' does not load as a probe brick pool.\n", inspectFile.c_str());
        return 1;
      }

      for (const std::pair<Vec3, Vec3>& pick : picks)
      {
        LightProbeBake::RayHit hit;
        if (!bakeScene.bvh.Intersect(pick.first, pick.second, 1.0e4f, hit))
        {
          printf("Pick (%.3f %.3f %.3f) toward (%.2f %.2f %.2f): no hit.\n",
                 pick.first.x,
                 pick.first.y,
                 pick.first.z,
                 pick.second.x,
                 pick.second.y,
                 pick.second.z);
          continue;
        }

        // The geometric normal, turned to face the ray: the side the pick looked at.
        const LightProbeBake::Triangle& tri = bakeScene.triangles[hit.triangle];
        Vec3 normal                         = glm::normalize(glm::cross(tri.p1 - tri.p0, tri.p2 - tri.p0));
        if (glm::dot(normal, pick.second) > 0.0f)
        {
          normal = -normal;
        }

        const Vec3 point = pick.first + pick.second * hit.t;
        printf("Pick (%.3f %.3f %.3f) toward (%.2f %.2f %.2f): hit at %.3f, point %.3f,%.3f,%.3f normal "
               "%.3f,%.3f,%.3f, material %u.\n",
               pick.first.x,
               pick.first.y,
               pick.first.z,
               pick.second.x,
               pick.second.y,
               pick.second.z,
               hit.t,
               point.x,
               point.y,
               point.z,
               normal.x,
               normal.y,
               normal.z,
               tri.material);

        if (havePool)
        {
          InspectProbeBrickPool(pool, point, normal);
        }
      }

      return 0;
    }

    if (!boxGiven)
    {
      const BoundingBox& bounds = scene->GetSceneBoundary();
      const Vec3 extent         = bounds.max - bounds.min;
      const float padding       = glm::max(glm::max(extent.x, glm::max(extent.y, extent.z)) * 0.02f, 0.1f);

      request.boxMin            = Vec3(bounds.min) - Vec3(padding);
      request.boxMax            = Vec3(bounds.max) + Vec3(padding);

      TK_LOG("Probe bake: fitted the volume to the scene bounds, %.2f x %.2f x %.2f.",
             request.boxMax.x - request.boxMin.x,
             request.boxMax.y - request.boxMin.y,
             request.boxMax.z - request.boxMin.z);
    }

    // The same rule the editor applies: the spacing is kept and the box grows around its centre to
    // the whole bricks it gives.
    if (spacing > 0.0f)
    {
      const Vec3 size    = request.boxMax - request.boxMin;
      const Vec3 centre  = (request.boxMin + request.boxMax) * 0.5f;
      // The grown margin only completes the bricks: nothing is traced or refined there.
      request.focusMin   = request.boxMin;
      request.focusMax   = request.boxMax;
      request.resolution = ProbeLatticeFor(size, spacing);
      const Vec3 grown   = Vec3(request.resolution) * spacing;
      request.boxMin     = centre - grown * 0.5f;
      request.boxMax     = centre + grown * 0.5f;

      TK_LOG("Probe bake: %ux%ux%u probes at %.2f spacing, box grown to %.2f x %.2f x %.2f.",
             request.resolution.x,
             request.resolution.y,
             request.resolution.z,
             spacing,
             grown.x,
             grown.y,
             grown.z);
    }

    request.scene = scene.get();

    // The probe paths trace on the GPU too, as the lightmaps do. The context is released from this
    // thread at once: every trace makes it current around itself, and the refinement traces from
    // several threads, so it may be current on none of them in between.
    LightProbeBake::GpuBakeContext probeGpuContext;
    if (lightmapGpu)
    {
      SDL_SetHint(SDL_HINT_VIDEODRIVER, nullptr);

      String gpuError;
      if (probeGpuContext.Create(gpuError))
      {
        probeGpuContext.ReleaseCurrent();
        request.gpu = &probeGpuContext;
      }
      else
      {
        printf("[ProbeBake] no GPU tracer (%s), tracing the probes on the CPU.\n", gpuError.c_str());
      }
    }

    LightProbeBake::BakeResult result;
    if (refineLevels == 0)
    {
      if (!LightProbeBake::Bake(request, result))
      {
        printf("Bake failed: %s\n", result.error.c_str());
        return 1;
      }
    }
    else
    {
      // The analysis traces the same snapshot again at finer spacings, so it is taken once here
      // rather than inside Bake.
      LightProbeBake::BakeScene bakeScene;
      String error;
      if (!LightProbeBake::BuildBakeScene(scene.get(), bakeScene, error))
      {
        printf("The scene does not flatten: %s\n", error.c_str());
        return 1;
      }

      if (!LightProbeBake::TraceBakeScene(bakeScene, request, result))
      {
        printf("Bake failed: %s\n", result.error.c_str());
        return 1;
      }

      LightProbeBake::ProbeRefineParams refineParams;
      refineParams.levels        = refineLevels;
      refineParams.verifySamples = refineSamples;
      refineParams.split         = refineSplit;
      refineParams.onlyOccluded  = refineOnlyOccluded;
      refineParams.placement     = refinePlacement;
      if (refineFeatureCells >= 0.0f)
      {
        refineParams.minFeatureCells = refineFeatureCells;
      }
      if (refineArea >= 0.0f)
      {
        refineParams.minWrongArea = refineArea;
      }
      if (refineShare >= 0.0f)
      {
        refineParams.minWrongShare = refineShare;
      }

      ProbeBrickPool referencePool;
      if (!refineReference.empty())
      {
        if (!LoadProbeBrickPool(refineReference, referencePool))
        {
          printf("'%s' does not load as a probe brick pool.\n", refineReference.c_str());
          return 1;
        }
        refineParams.reference       = &referencePool;
        refineParams.keepWrongPoints = !refineWrongFile.empty();
      }
      refineParams.keepVerified = !refineVerifiedFile.empty();
      refineParams.probePoint   = refineProbePoint;
      refineParams.probeRadius  = refineProbeRadius;
      if (refineWeight > 0.0f)
      {
        refineParams.maxErrorWeight = refineWeight;
      }
      if (refineConcurrent > 0)
      {
        refineParams.concurrentVerifies = refineConcurrent;
      }
      if (refineBudgetMB > 0.0)
      {
        // Bytes to bricks through the pool's own packing, so the budget is in the unit an author reads.
        const size_t budgetBytes    = (size_t) (refineBudgetMB * 1024.0 * 1024.0);
        refineParams.maxAddedBricks = std::max<size_t>(ProbeBrickPoolBricksWithin(budgetBytes), 1);
      }
      else if (request.memoryBudgetBytes > 0)
      {
        // --budget bounds the whole pool the way MemoryBudget does in the editor: the levels get
        // what the base left.
        const size_t fitting = ProbeBrickPoolBricksWithin(request.memoryBudgetBytes);
        if (fitting <= result.slottedBricks)
        {
          printf("The base pool fills --budget; no level is traced.\n");
          refineParams.levels = 0;
        }
        refineParams.maxAddedBricks = fitting > result.slottedBricks ? fitting - result.slottedBricks : 0;
      }

      // The pool keeps the levels when the split and depth are the ones it stores; another split is
      // the analysis alone and the file holds the base level.
      ProbeBrickPool refinedPool;
      const bool writeLevels =
          refineSplit == (int) ProbeBrickPool::LevelSplit && refineLevels <= (int) ProbeBrickPool::MaxLevels;
      refineParams.output = writeLevels ? &refinedPool : nullptr;

      LightProbeBake::ProbeRefineReport report;
      if (!LightProbeBake::AnalyzeProbeRefinement(bakeScene, request, result, refineParams, report, error))
      {
        printf("Refinement failed: %s\n", error.c_str());
        return 1;
      }

      if (writeLevels)
      {
        result.bricks = std::move(refinedPool);
      }

      printf("Refinement over %u base bricks (%.1f MB of pool), %.1f s:\n",
             result.slottedBricks,
             (double) ProbeBrickPoolBytes(result.slottedBricks) / (1024.0 * 1024.0),
             report.seconds);
      for (size_t level = 0; level < report.levels.size(); ++level)
      {
        const LightProbeBake::ProbeRefineLevel& stats = report.levels[level];
        printf("  level %zu at %.3f: %u bricks split into %u octants, %zu surface points (%zu read a probe "
               "they can not see), %u candidates, %u read enough wrong, %u kept, %u left out empty (%.1f m2 wrong, "
               "%.1f m2 surface), "
               "%.1f m2 by a thin feature, %zu probes traced, "
               "scan %.1f s, verify %.1f s.\n",
               level + 1,
               stats.spacing,
               stats.units,
               stats.octants,
               stats.points,
               stats.flaggedPoints,
               stats.candidates,
               stats.passed,
               stats.kept,
               stats.emptyDropped,
               stats.wrongArea,
               stats.surfaceArea,
               stats.featureArea,
               stats.tracedProbes,
               stats.scanSeconds,
               stats.verifySeconds);
      }
      if (refineParams.reference != nullptr)
      {
        printf("  graded %.0f m2 of faces against the reference: base reads %.1f m2 wrong (%.2f%%), with the "
               "levels %.1f m2 (%.2f%%).\n",
               report.gradedArea,
               report.baseWrongArea,
               100.0 * report.baseWrongArea / std::max(report.gradedArea, 1.0e-6f),
               report.compositeWrongArea,
               100.0 * report.compositeWrongArea / std::max(report.gradedArea, 1.0e-6f));
        if (report.outputWrongArea >= 0.0f)
        {
          printf("    the written pool reads %.1f m2 wrong (%.2f%%).\n",
                 report.outputWrongArea,
                 100.0 * report.outputWrongArea / std::max(report.gradedArea, 1.0e-6f));
        }
        if (report.volumeSamples > 0)
        {
          printf("  graded %zu air samples (0.5 / 1.2 / 1.8 above upward faces, six axes): base %.2f%% wrong, "
                 "mean |ln| %.3f; with the levels %.2f%% wrong, mean |ln| %.3f.\n",
                 report.volumeSamples,
                 100.0 * (double) report.volumeBaseWrong / (double) report.volumeSamples,
                 report.volumeBaseLogError,
                 100.0 * (double) report.volumeLevelsWrong / (double) report.volumeSamples,
                 report.volumeLevelsLogError);
        }
        for (size_t level = 0; level < report.gradedAreaByLevel.size(); ++level)
        {
          printf("    answered by level %zu: %.0f m2, %.1f m2 of it wrong (%.2f%%).\n",
                 level,
                 report.gradedAreaByLevel[level],
                 report.wrongAreaByLevel[level],
                 100.0 * report.wrongAreaByLevel[level] / std::max(report.gradedAreaByLevel[level], 1.0e-6f));
        }
      }
      printf("  adds %zu bricks, %.1f MB on their own; base plus levels %.1f MB.\n",
             report.addedBricks,
             (double) report.addedBytes / (1024.0 * 1024.0),
             (double) ProbeBrickPoolBytes(result.slottedBricks + report.addedBricks) / (1024.0 * 1024.0));

      if (!refineWrongFile.empty())
      {
        FILE* file = std::fopen(refineWrongFile.c_str(), "w");
        if (file == nullptr)
        {
          printf("Could not write '%s'.\n", refineWrongFile.c_str());
          return 1;
        }

        for (const LightProbeBake::ProbeGradedPoint& point : report.wrongPoints)
        {
          std::fprintf(file,
                       "%d %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
                       point.level,
                       point.position.x,
                       point.position.y,
                       point.position.z,
                       point.normal.x,
                       point.normal.y,
                       point.normal.z,
                       point.read,
                       point.truth);
        }
        std::fclose(file);
      }

      if (!refineVerifiedFile.empty())
      {
        FILE* file = std::fopen(refineVerifiedFile.c_str(), "w");
        if (file == nullptr)
        {
          printf("Could not write '%s'.\n", refineVerifiedFile.c_str());
          return 1;
        }

        for (const LightProbeBake::ProbeRefinedRegion& region : report.verified)
        {
          std::fprintf(file,
                       "%d %.4f %.4f %.4f %.4f %.4f %.4f %u %u %u %.3f %d\n",
                       region.level,
                       region.boxMin.x,
                       region.boxMin.y,
                       region.boxMin.z,
                       region.boxMax.x,
                       region.boxMax.y,
                       region.boxMax.z,
                       region.points,
                       region.wrongPoints,
                       region.occludedWrongPoints,
                       region.wrongArea,
                       region.kept ? 1 : 0);
        }
        std::fclose(file);
      }

      if (!refineReportFile.empty())
      {
        FILE* file = std::fopen(refineReportFile.c_str(), "w");
        if (file == nullptr)
        {
          printf("Could not write '%s'.\n", refineReportFile.c_str());
          return 1;
        }

        for (const LightProbeBake::ProbeRefinedRegion& region : report.regions)
        {
          std::fprintf(file,
                       "%d %.4f %.4f %.4f %.4f %.4f %.4f %u %u %.3f %.3f %.3f\n",
                       region.level,
                       region.boxMin.x,
                       region.boxMin.y,
                       region.boxMin.z,
                       region.boxMax.x,
                       region.boxMax.y,
                       region.boxMax.z,
                       region.points,
                       region.wrongPoints,
                       region.wrongArea,
                       region.surfaceArea,
                       region.featureArea);
        }
        std::fclose(file);
      }
    }

    // A relative output path is relative to the resource root, the same folder the scene was named
    // against and the folder the component's BakeFile resolves to. Left relative to the process
    // working directory it would land outside the project and the scene would never find it.
    if (!std::filesystem::path(outFile).is_absolute())
    {
      outFile = ConcatPaths({resourceRoot, outFile});
    }
    NormalizePathInplace(outFile);

    if (!SaveProbeBrickPool(outFile, result.bricks))
    {
      printf("Could not write '%s'.\n", outFile.c_str());
      return 1;
    }

    // The file size rather than the pool's: the writer stores one indirection table and the slabs
    // of the bricks that earned a slot, and the number a project actually carries is the one on disk.
    std::error_code sizeError;
    const auto fileBytes = std::filesystem::file_size(outFile, sizeError);

    printf("Wrote %s: %ux%ux%u probes, %u bricks (%u slotted, %u empty), %zu level bricks down to level %u, "
           "%u traced, %u filled, %u left zero, %.2f s, %.1f KB.\n",
           outFile.c_str(),
           result.bricks.probeGrid.x,
           result.bricks.probeGrid.y,
           result.bricks.probeGrid.z,
           (uint) result.bricks.BrickCount(),
           result.slottedBricks,
           result.emptyBricks,
           result.bricks.UsedSlotCount() - result.bricks.SlottedBrickCount(),
           result.bricks.levelCount,
           result.validProbes,
           result.filledProbes,
           result.invalidProbes,
           result.seconds,
           sizeError ? 0.0 : (double) fileBytes / 1024.0);

    // Round trip check: the runtime reads what this writes, so a file that does not load back is a
    // failure worth catching here and not in the editor. The payload is compared byte for byte,
    // not only the extents: the pool is half floats and the indirection decides which slab a
    // brick reads, so a single wrong entry is exactly the kind of bug the shader would hide.
    ProbeBrickPool reloaded;
    if (!LoadProbeBrickPool(outFile, reloaded))
    {
      printf("The written file does not load back.\n");
      return 1;
    }

    const bool sameGrid = reloaded.probeGrid == result.bricks.probeGrid &&
                          reloaded.brickGrid == result.bricks.brickGrid && reloaded.poolGrid == result.bricks.poolGrid;
    if (!sameGrid)
    {
      printf("The written file loads back with a different grid.\n");
      return 1;
    }

    if (reloaded.indirection != result.bricks.indirection)
    {
      printf("The written file loads back with a different indirection table.\n");
      return 1;
    }

    if (reloaded.pool != result.bricks.pool || reloaded.l1 != result.bricks.l1)
    {
      printf("The written file loads back with different pool bytes.\n");
      return 1;
    }

    if (reloaded.refinedOf != result.bricks.refinedOf || reloaded.refinedTable != result.bricks.refinedTable ||
        reloaded.levelCount != result.bricks.levelCount)
    {
      printf("The written file loads back with different levels.\n");
      return 1;
    }

    if (std::memcmp(glm::value_ptr(reloaded.transform), glm::value_ptr(result.bricks.transform), sizeof(float) * 16) !=
            0 ||
        std::memcmp(glm::value_ptr(reloaded.boxMin), glm::value_ptr(result.bricks.boxMin), sizeof(float) * 3) != 0 ||
        std::memcmp(glm::value_ptr(reloaded.boxMax), glm::value_ptr(result.bricks.boxMax), sizeof(float) * 3) != 0)
    {
      printf("The written file loads back with a different box.\n");
      return 1;
    }

    printf("Round trip check passed.\n");

    // Sample the file that was just read back, not the in-memory bake: this is the end to end
    // check that the .pbs bytes, the indirection, the slab borders and the CPU mirror of the
    // shader agree.
    if (sampleGiven)
    {
      float weight   = 0.0f;
      const Vec3 lit = SampleProbeBrickPoolCPU(reloaded, samplePosition, sampleNormal, &weight);

      printf("Sample (%.3f %.3f %.3f) n (%.2f %.2f %.2f): %.4f %.4f %.4f (weight %.3f).\n",
             samplePosition.x,
             samplePosition.y,
             samplePosition.z,
             sampleNormal.x,
             sampleNormal.y,
             sampleNormal.z,
             lit.x,
             lit.y,
             lit.z,
             weight);
    }

    return 0;
  }

} // namespace ToolKit

int main(int argc, char* argv[]) { return ToolKit::ProbeBakeMain(argc, argv); }
