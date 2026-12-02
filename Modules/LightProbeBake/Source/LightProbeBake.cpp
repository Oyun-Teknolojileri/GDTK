/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightProbeBake.h"

#include "PathTracer.h"
#include "ProbeValidity.h"
#include "Scene.h"
#include "Sh.h"
#include "Threads.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <numeric>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
      constexpr float Pi              = 3.14159265359f;

      /** How often the progress callback fires, in probes. */
      constexpr size_t ProgressStride = 16;

      /**
       * Shortens the fill's line of sight test, so the surface the neighbour sits on does not count
       * as blocking the value that neighbour already carries.
       */
      constexpr float FillRayShrink   = 1.0e-4f;

      /**
       * Marks the probes whose shortest way to a traced neighbour crosses geometry.
       *
       * The fill exists so the shader's trilinear interpolation cannot pull a surface next to a
       * skipped probe towards a hole, and a copy is the right answer as long as the value could
       * have reached the probe. It could not here: a probe in the four centimetre gap between two
       * wall boxes used to be handed the sky-lit air on the far side of a face, and the wall then
       * glowed from the inside out. One ray to the very neighbour the fill would copy decides it,
       * so the two agree on which neighbour "the" candidate is - the bake only records whether the
       * value can travel that far.
       */
      void MarkBlockedFills(const BakeScene& scene,
                            const std::vector<Vec3>& positions,
                            const std::vector<uint>& nearest,
                            ProbeVolumeData& data)
      {
        const size_t probeCount = data.ProbeCount();
        data.blocked.assign(probeCount, 0);

        for (size_t probe = 0; probe < probeCount; ++probe)
        {
          if (data.valid[probe] || probe >= positions.size() || nearest.size() != probeCount)
          {
            continue;
          }

          const uint source = nearest[probe];
          if (source == NoTracedProbe)
          {
            // No traced probe anywhere: the fill reports that as unfillable, not as walled off.
            continue;
          }

          const Vec3 from      = positions[probe];
          const Vec3 delta     = positions[(size_t) source] - from;
          const float distance = glm::length(delta);
          if (distance <= 0.0f)
          {
            continue;
          }

          RayHit hit;
          if (scene.bvh.Intersect(from, delta / distance, distance - FillRayShrink, hit))
          {
            data.blocked[probe] = 1;
          }
        }
      }

      /**
       * Dims a probe by how much more enclosed it is than the probes around it.
       *
       * A probe measures the light arriving at its own position, and a surface a few centimetres away
       * usually sees less of the room than the probe does - the grid is too coarse to tell, and the
       * surface comes out bright. Openness is what the validity rays already measured, so the pass
       * has one thing to add: take it relative to the six neighbours rather than absolute. A room
       * whose probes are all equally enclosed keeps every bit of the light it measured, which is the
       * difference between a contact term and a second, wrong occlusion pass over the bake.
       *
       * The two directions of an axis are averaged together, so a probe against a wall is compared to
       * the probes beside it and not to the ones behind the wall.
       */
      void ApplyProbeVisibility(ProbeVolumeData& data, const std::vector<float>& openness, float strength)
      {
        const UVec3 resolution  = data.resolution;
        const size_t probeCount = data.ProbeCount();
        const size_t stride     = (size_t) data.CoefficientCount() * 3;

        if (strength <= 0.0f || probeCount == 0 || openness.size() != probeCount ||
            data.coefficients.size() != probeCount * stride || data.valid.size() != probeCount)
        {
          return;
        }

        const float amount  = glm::clamp(strength, 0.0f, 1.0f);
        float* coefficients = data.coefficients.data();

        for (uint z = 0; z < resolution.z; ++z)
        {
          for (uint y = 0; y < resolution.y; ++y)
          {
            for (uint x = 0; x < resolution.x; ++x)
            {
              const size_t self = ((size_t) z * resolution.y + y) * resolution.x + x;
              if (!data.valid[self] || openness[self] < 0.0f)
              {
                continue;
              }

              const auto neighbourOpenness = [&](uint nz, uint ny, uint nx) -> bool
              {
                const size_t index = ((size_t) nz * resolution.y + ny) * resolution.x + nx;
                return data.valid[index] && openness[index] >= 0.0f;
              };

              float sum      = 0.0f;
              int counted    = 0;
              const auto add = [&](uint nz, uint ny, uint nx) -> void
              {
                if (!neighbourOpenness(nz, ny, nx))
                {
                  return;
                }

                sum += openness[((size_t) nz * resolution.y + ny) * resolution.x + nx];
                ++counted;
              };

              if (x > 0)
                add(z, y, x - 1);
              if (x + 1 < resolution.x)
                add(z, y, x + 1);
              if (y > 0)
                add(z, y - 1, x);
              if (y + 1 < resolution.y)
                add(z, y + 1, x);
              if (z > 0)
                add(z - 1, y, x);
              if (z + 1 < resolution.z)
                add(z + 1, y, x);

              if (counted == 0)
              {
                continue;
              }

              const float company = sum / (float) counted;
              if (company <= 1.0e-4f)
              {
                continue;
              }

              // Never brighter than the measurement: a probe more open than its company is what the
              // bake is supposed to hold there.
              const float relative = glm::clamp(openness[self] / company, 0.0f, 1.0f);
              const float factor   = glm::mix(1.0f, relative, amount);

              float* row           = &coefficients[self * stride];
              for (size_t entry = 0; entry < stride; ++entry)
              {
                row[entry] *= factor;
              }
            }
          }
        }
      }

      /**
       * Relaxes the grid: every probe moves halfway to the mean of its in range neighbours.
       *
       * Each probe is an independent Monte Carlo estimate, so neighbouring probes of a smooth
       * function disagree by the sampling error, and the shader's trilinear interpolation turns that
       * disagreement into clouds on the wall. Reading from a copy makes the pass symmetric, so it
       * does not drift the signal toward the low index corner.
       *
       * It relaxes the stored coefficients only, and each of them independently, so running it on
       * the grid the file keeps gives the same numbers the quadratic set gave for its first four.
       *
       * Only the probes the bake traced take part, on both sides of the average. A probe it skipped
       * holds no measurement of its own - it is filled from a neighbour afterwards - and letting it
       * into the mean let the light around the outside of a wall spread into the inside: a closed
       * box whose interior had traced to black came back grey after eight passes.
       *
       * A neighbour also has to be visible. The grid knows nothing about geometry and a cell can
       * straddle a surface - any face with no thickness, or a wall thinner than a cell, which is
       * most walls at a twenty five centimetre spacing - so an average across one carried the
       * brightness of the lit side into the dark side. `visible` is the six bit per probe record of
       * which neighbours a ray reaches, cast once for the whole bake and reused by every iteration.
       */
      void DenoiseProbes(ProbeVolumeData& data, int iterations, const std::vector<uint8>& visible)
      {
        const UVec3 resolution  = data.resolution;
        const size_t stride     = (size_t) data.CoefficientCount() * 3;
        const size_t probeCount = data.ProbeCount();

        if (iterations <= 0 || probeCount == 0 || data.coefficients.size() != probeCount * stride ||
            data.valid.size() != probeCount)
        {
          return;
        }

        // Without a visibility record the pass falls back to the geometry blind behaviour, which is
        // what a caller that has no scene to trace can ask for.
        const bool sighted         = visible.size() == probeCount;

        constexpr float Relaxation = 0.5f;
        std::vector<float> source(data.coefficients.size());
        std::vector<float> mean(stride, 0.0f);
        float* coefficients = data.coefficients.data();

        for (int iteration = 0; iteration < iterations; ++iteration)
        {
          source = data.coefficients;

          for (uint z = 0; z < resolution.z; ++z)
          {
            for (uint y = 0; y < resolution.y; ++y)
            {
              for (uint x = 0; x < resolution.x; ++x)
              {
                const size_t self = ((size_t) z * resolution.y + y) * resolution.x + x;
                if (!data.valid[self])
                {
                  continue;
                }

                std::fill(mean.begin(), mean.end(), 0.0f);
                int neighbours        = 0;

                const auto accumulate = [&](uint nz, uint ny, uint nx, int face) -> void
                {
                  const size_t index = ((size_t) nz * resolution.y + ny) * resolution.x + nx;
                  if (!data.valid[index])
                  {
                    return;
                  }

                  if (sighted && (visible[self] & (uint8) (1u << face)) == 0)
                  {
                    return;
                  }

                  const float* other = &source[index * stride];
                  for (size_t entry = 0; entry < stride; ++entry)
                  {
                    mean[entry] += other[entry];
                  }
                  ++neighbours;
                };

                if (x > 0)
                  accumulate(z, y, x - 1, 0);
                if (x + 1 < resolution.x)
                  accumulate(z, y, x + 1, 1);
                if (y > 0)
                  accumulate(z, y - 1, x, 2);
                if (y + 1 < resolution.y)
                  accumulate(z, y + 1, x, 3);
                if (z > 0)
                  accumulate(z - 1, y, x, 4);
                if (z + 1 < resolution.z)
                  accumulate(z + 1, y, x, 5);

                if (neighbours == 0)
                {
                  continue;
                }

                float* target   = &coefficients[self * stride];
                const float inv = 1.0f / (float) neighbours;
                for (size_t entry = 0; entry < stride; ++entry)
                {
                  target[entry] = glm::mix(target[entry], mean[entry] * inv, Relaxation);
                }
              }
            }
          }
        }
      }

      /**
       * Six bits per probe: which of its face neighbours a ray reaches.
       *
       * The bits are the -x, +x, -y, +y, -z, +z neighbours, in the order the denoise asks for them.
       * One ray per probe per direction, cast once for a whole bake, is what keeps a blur from
       * crossing the geometry a cell straddles.
       */
      std::vector<uint8> BuildNeighbourVisibility(const BakeScene& scene,
                                                  const std::vector<Vec3>& positions,
                                                  const UVec3& resolution)
      {
        constexpr float NeighbourShrink = 1.0e-3f;
        constexpr int Step[6][3]        = {
            {-1, 0,  0 },
            {1,  0,  0 },
            {0,  -1, 0 },
            {0,  1,  0 },
            {0,  0,  -1},
            {0,  0,  1 }
        };

        std::vector<uint8> visible(positions.size(), 0);

        for (uint z = 0; z < resolution.z; ++z)
        {
          for (uint y = 0; y < resolution.y; ++y)
          {
            for (uint x = 0; x < resolution.x; ++x)
            {
              const size_t index = ((size_t) z * resolution.y + y) * resolution.x + x;
              const Vec3 from    = positions[index];

              for (int face = 0; face < 6; ++face)
              {
                const int nx = (int) x + Step[face][0];
                const int ny = (int) y + Step[face][1];
                const int nz = (int) z + Step[face][2];
                if (nx < 0 || ny < 0 || nz < 0 || nx >= (int) resolution.x || ny >= (int) resolution.y ||
                    nz >= (int) resolution.z)
                {
                  // A neighbour outside the volume is not behind geometry: it does not exist. The
                  // bit stays set so the shader keeps a smooth blend up to the box edge, where its
                  // taps clamp to the edge probe anyway.
                  visible[index] |= (uint8) (1u << face);
                  continue;
                }

                const size_t other   = ((size_t) nz * resolution.y + ny) * resolution.x + nx;
                const Vec3 delta     = positions[other] - from;
                const float distance = glm::length(delta);
                if (distance <= NeighbourShrink)
                {
                  continue;
                }

                RayHit hit;
                if (!scene.bvh.Intersect(from, delta / distance, distance - NeighbourShrink, hit))
                {
                  visible[index] |= (uint8) (1u << face);
                }
              }
            }
          }
        }

        return visible;
      }

      /**
       * Where the first surface stands between each probe and its +x, +y and +z neighbours, as the
       * pool's wall fields (PackProbeWalls).
       *
       * The shader needs this, not only whether a wall is there: when a surface lies along an axis
       * (a floor beside a wall), the two probes of that axis are both in front of it and the pixel
       * belongs to whichever one is on its own side of the wall. Knowing only that a wall is
       * somewhere between them, it split the cell at its middle and lit the strip between the wall
       * and the middle from the far side.
       *
       * Cast along the lattice lines, from lattice point to lattice point, because the shader
       * compares the result with the pixel's fraction of the cell, which is measured on the
       * lattice. A probe the bake relocated keeps the walls of its lattice line.
       */
      std::vector<uint16> BuildProbeWalls(const BakeScene& scene,
                                          const std::vector<Vec3>& positions,
                                          const UVec3& resolution)
      {
        std::vector<uint16> walls(positions.size(), 0);

        using poolstl::iota_iter;
        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<size_t>(0),
                      iota_iter<size_t>(positions.size()),
                      [&](size_t index)
                      {
                        const uint x = (uint) (index % resolution.x);
                        const uint y = (uint) ((index / resolution.x) % resolution.y);
                        const uint z = (uint) (index / ((size_t) resolution.x * resolution.y));
                        const uint lattice[3] = {x, y, z};
                        const size_t step[3]  = {1, resolution.x, (size_t) resolution.x * resolution.y};

                        uint fields[3] = {0, 0, 0};
                        for (int axis = 0; axis < 3; ++axis)
                        {
                          if (lattice[axis] + 1 >= resolution[axis])
                          {
                            continue; // No neighbour to wall off: the box edge clamps the taps.
                          }

                          const Vec3 from      = positions[index];
                          const Vec3 delta     = positions[index + step[axis]] - from;
                          const float distance = glm::length(delta);
                          if (distance <= 0.0f)
                          {
                            continue;
                          }

                          RayHit hit;
                          if (scene.bvh.Intersect(from, delta / distance, distance, hit))
                          {
                            fields[axis] = ProbeWallFieldFromFraction(hit.t / distance);
                          }
                        }

                        walls[index] = PackProbeWalls(fields[0], fields[1], fields[2]);
                      });

        return walls;
      }

      /** Deterministic per probe stream, independent of how the pool split the work. */
      Pcg32 ProbeRng(size_t probeIndex, uint seed)
      {
        const uint64 mixed = (uint64) probeIndex * 0x9e3779b97f4a7c15ULL ^ ((uint64) seed << 32u);
        return Pcg32(mixed);
      }
    } // namespace

    bool Bake(const BakeRequest& request, BakeResult& result)
    {
      result = BakeResult {};

      if (request.scene == nullptr)
      {
        result.error = "No scene to bake.";
        return false;
      }

      const auto snapshotStart = std::chrono::steady_clock::now();

      BakeScene scene;
      if (!BuildBakeScene(request.scene, scene, result.error))
      {
        return false;
      }

      const double snapshotSeconds =
          std::chrono::duration_cast<std::chrono::duration<double>>(std::chrono::steady_clock::now() - snapshotStart)
              .count();

      // The snapshot reads engine objects, so it happens on the calling thread. A caller that wants
      // the tracing off the frame thread snapshots first and calls TraceBakeScene itself, which is
      // what the editor does: snapshotting from a worker raced the frame loop and wrote NaN
      // coefficients into the file.
      if (!TraceBakeScene(scene, request, result))
      {
        return false;
      }

      result.seconds += snapshotSeconds;
      return true;
    }

    bool TraceBakeScene(const BakeScene& bakeScene, const BakeRequest& request, BakeResult& result)
    {
      const auto startTime = std::chrono::steady_clock::now();

      result               = BakeResult {};

      if (bakeScene.Empty())
      {
        result.error = "No geometry to trace.";
        return false;
      }

      const BakeScene& scene = bakeScene;

      const uint brickProbes = ProbeBrickPool::BrickProbes;

      // The pool addresses probes through whole bricks, so the traced grid has to be a whole
      // number of bricks per axis. The box stays the same, which makes the spacing a little finer
      // than asked for rather than leaving the last cell reaching past the box.
      UVec3 resolution       = glm::max(request.resolution, UVec3(1));
      const UVec3 requested  = resolution;
      resolution.x           = ((resolution.x + brickProbes - 1) / brickProbes) * brickProbes;
      resolution.y           = ((resolution.y + brickProbes - 1) / brickProbes) * brickProbes;
      resolution.z           = ((resolution.z + brickProbes - 1) / brickProbes) * brickProbes;

      if (resolution != requested)
      {
        TK_LOG("Probe bake: rounded the %ux%ux%u grid up to %ux%ux%u so it divides into %u probe "
               "bricks.",
               requested.x,
               requested.y,
               requested.z,
               resolution.x,
               resolution.y,
               resolution.z,
               brickProbes);
      }

      const size_t probeCount = (size_t) resolution.x * resolution.y * resolution.z;

      if (probeCount == 0)
      {
        result.error = "The volume has an empty resolution.";
        return false;
      }

      // The bake holds the whole grid densely while it traces, so the probe count is bounded by the
      // memory of the machine baking it, whatever the pool ends up keeping.
      if (probeCount > MaxBakeProbes)
      {
        result.error = Format("The %ux%ux%u grid is %zu probes, over the %zu a bake can hold. Use a larger "
                              "ProbeSpacing or a smaller box.",
                              resolution.x,
                              resolution.y,
                              resolution.z,
                              probeCount,
                              MaxBakeProbes);
        return false;
      }

      const Vec3 boxSize = request.boxMax - request.boxMin;
      if (glm::any(glm::lessThanEqual(boxSize, Vec3(0.0f))))
      {
        result.error = "The volume box is empty.";
        return false;
      }

      TK_LOG("Probe bake: %zu probes (%ux%ux%u), %zu triangles, %zu lights, %d samples, %d bounces.",
             probeCount,
             resolution.x,
             resolution.y,
             resolution.z,
             scene.bvh.Triangles().size(),
             scene.lights.size(),
             request.samples,
             request.bounces);

      if (!scene.sky.enabled)
      {
        TK_LOG("Probe bake: the scene has no sky the baker can sample, so paths that miss "
               "contribute nothing.");
      }

      // World positions of the cell centres.
      std::vector<Vec3> positions(probeCount);
      for (uint z = 0; z < resolution.z; ++z)
      {
        for (uint y = 0; y < resolution.y; ++y)
        {
          for (uint x = 0; x < resolution.x; ++x)
          {
            const Vec3 uvw((x + 0.5f) / (float) resolution.x,
                           (y + 0.5f) / (float) resolution.y,
                           (z + 0.5f) / (float) resolution.z);
            const Vec3 local   = request.boxMin + uvw * boxSize;

            const size_t index = ((size_t) z * resolution.y + y) * resolution.x + x;
            positions[index]   = Vec3(request.volumeTransform * Vec4(local, 1.0f));
          }
        }
      }

      const Vec3 cellSize      = boxSize / Vec3(resolution);
      const float smallestCell = glm::min(glm::min(cellSize.x, cellSize.y), cellSize.z);

      // A surface reads the eight probes of the cell it is in, and those are at most a cell diagonal
      // away from it. A trace distance under that left a surface interpolating probes that were only
      // filled - at a fine spacing the whole middle of a room - so the distance never goes below it,
      // whatever was asked.
      const float cellDiagonal    = glm::length(cellSize);
      const float surfaceDistance =
          request.traceDistance > 0.0f ? glm::max(request.traceDistance, cellDiagonal) : 0.0f;

      if (surfaceDistance > 0.0f)
      {
        TK_LOG("Probe bake: tracing the probes within %.2f world units of a surface (asked %.2f, a cell "
               "diagonal is %.2f), filling the rest from a neighbour.",
               surfaceDistance,
               request.traceDistance,
               cellDiagonal);
      }

      // Which probes stand near a surface: a probe in open air only serves the interpolation of its
      // neighbours, nothing samples it directly and the field out there is smooth, so tracing it
      // spends the expensive part of the bake on a value a neighbour can stand in for. It is also the
      // whole answer to what the pool will keep - a brick with a surface probe earns a slot, one
      // without does not - so it runs first, and a bake over its memory budget is refused before the
      // path tracing, not after it.
      //
      // The distance is the true one to the nearest triangle. Six axis rays used to stand in for it,
      // and a small object sitting diagonally between the lattice lines - a lamp head on a pole - was
      // crossed by none of them: its bricks were left out of the pool and it read the sky.
      ProbeVolumeData& data = result.data;
      data.surface.assign(probeCount, 1);
      if (surfaceDistance > 0.0f)
      {
        using poolstl::iota_iter;

        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<size_t>(0),
                      iota_iter<size_t>(probeCount),
                      [&](size_t index)
                      { data.surface[index] = scene.bvh.AnyWithin(positions[index], surfaceDistance) ? 1 : 0; });
      }

      {
        const UVec3 brickGrid = resolution / brickProbes;
        size_t surfaceBricks  = 0;
        for (uint bz = 0; bz < brickGrid.z; ++bz)
        {
          for (uint by = 0; by < brickGrid.y; ++by)
          {
            for (uint bx = 0; bx < brickGrid.x; ++bx)
            {
              bool near = false;
              for (uint p = 0; p < brickProbes * brickProbes * brickProbes && !near; ++p)
              {
                const uint x = bx * brickProbes + p % brickProbes;
                const uint y = by * brickProbes + (p / brickProbes) % brickProbes;
                const uint z = bz * brickProbes + p / (brickProbes * brickProbes);
                near         = data.surface[((size_t) z * resolution.y + y) * resolution.x + x] != 0;
              }

              surfaceBricks += near ? 1 : 0;
            }
          }
        }

        result.estimatedPoolBytes = ProbeBrickPoolBytes(surfaceBricks);
        TK_LOG("Probe bake: %zu of %zu bricks are near a surface, %.1f MB of pool.",
               surfaceBricks,
               (size_t) brickGrid.x * brickGrid.y * brickGrid.z,
               (double) result.estimatedPoolBytes / (1024.0 * 1024.0));

        if (request.memoryBudgetBytes > 0 && result.estimatedPoolBytes > request.memoryBudgetBytes)
        {
          result.error = Format("The pool needs %.1f MB (%zu bricks near a surface at %.2f spacing), over the "
                                "%.1f MB budget. Use a larger ProbeSpacing, a smaller ProbeTraceDistance "
                                "or a smaller box, or raise MemoryBudget.",
                                (double) result.estimatedPoolBytes / (1024.0 * 1024.0),
                                surfaceBricks,
                                smallestCell,
                                (double) request.memoryBudgetBytes / (1024.0 * 1024.0));
          return false;
        }
      }

      const int samples = glm::max(1, request.samples);
      const TraceContext traceContext {&scene, glm::max(1, request.bounces)};

      const uint coefficientCount = (uint) request.quality;
      const size_t stride         = (size_t) coefficientCount * 3;

      // The trace writes the grid the file and the load are built on, not an intermediate set the
      // rest of the bake converts from: a quadratic projection is trimmed to the coefficients the
      // quality stores, and each of them is independent of the others, so the stored values are
      // the ones the full set would have given.
      data.resolution             = resolution;
      data.transform              = request.volumeTransform;
      data.boxMin                 = request.boxMin;
      data.boxMax                 = request.boxMax;
      data.quality                = request.quality;
      data.coefficients.assign(probeCount * stride, 0.0f);
      data.valid.assign(probeCount, 1);

      std::atomic<size_t> completed {0};
      std::atomic<uint> relocatedCount {0};
      std::atomic<uint> unplaceableCount {0};
      std::atomic<uint> buriedCount {0};

      // How much of its sphere each probe sees empty. Negative marks a probe the bake did not measure
      // (one skipped for being far from geometry), which has no opinion of its own.
      std::vector<float> openness(probeCount, -1.0f);

      // Probes that are still inside geometry after every move the bake was allowed to make. They are
      // not traced and they are not copied over either: the runtime drops a probe it has no value for
      // through the coverage layer, which is the standard answer - a zero read as black would darken
      // the cell, and a copy taken through the wall is the leak itself.
      std::vector<uint8> leftInvalid(probeCount, 0);

      // The lattice positions are the grid the runtime interpolates, but a relocated probe measures
      // light somewhere else. The neighbour visibility has to be cast from the position the probe
      // was actually traced at, or a probe pushed out of a solid keeps the all-blocked mask of its
      // buried lattice position and the shader snaps a face onto empty texels again.
      std::vector<Vec3> tracePositions = positions;

      {
        using poolstl::iota_iter;

        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<size_t>(0),
                      iota_iter<size_t>(probeCount),
                      [&](size_t index)
                      {
                        float* row = &data.coefficients[index * stride];

                        if (request.cancel != nullptr && request.cancel->load())
                        {
                          return;
                        }

                        // A probe farther than the trace distance from every surface (the pre-pass
                        // above) can not be inside anything, so it gets neither the validity rays nor
                        // the trace, and the fill gives it a neighbour's value.
                        const bool farFromGeometry = data.surface[index] == 0;

                        bool acceptable    = !farFromGeometry;

                        // Where this probe is traced. A rejected probe is pushed out to a nearby
                        // position light can be measured at and traced there, while its coefficients
                        // stay in this probe's own texel: the hardware filter interpolates lattice
                        // positions whatever the bake did, so maxRelocation bounds the error that
                        // costs.
                        Vec3 tracePosition = positions[index];

                        if (!farFromGeometry)
                        {
                          // One call decides the whole thing: the enclosure pre-check, the validity
                          // rays, and the moves that look for a position close enough to the cell.
                          const ProbePlacementResult placed =
                              PlaceProbe(scene, positions[index], request.leak, smallestCell);

                          openness[index] = placed.validity.openFraction;

                          switch (placed.placement)
                          {
                            case ProbePlacement::Valid:
                              break;
                            case ProbePlacement::Relocated:
                              if (placed.latticeBuried)
                              {
                                // The lattice cell is inside the solid, so the light measured at
                                // the pushed out position belongs to the OTHER side of the surface
                                // the probe crossed. Covering that cell hands the near side the far
                                // side's light: the shader picks the texel whenever its mask says a
                                // face sits between the two probes and the surface normal is
                                // perpendicular to the crossing axis, which is exactly a floor
                                // beside a wall thinner than a cell. Drop the probe instead, the way
                                // a blocked one is dropped - the side that was measured has a probe
                                // of its own to answer with.
                                acceptable         = false;
                                leftInvalid[index] = 1;
                                buriedCount.fetch_add(1);
                              }
                              else
                              {
                                tracePosition = placed.position;
                                relocatedCount.fetch_add(1);
                              }
                              break;
                            case ProbePlacement::Invalid:
                              // Still buried after every move it was allowed: no position here can be
                              // measured, so the probe holds no value at all. Nothing is traced for
                              // it.
                              acceptable         = false;
                              leftInvalid[index] = 1;
                              unplaceableCount.fetch_add(1);
                              break;
                          }
                        }

                        if (!acceptable)
                        {
                          data.valid[index] = 0;
                        }
                        else
                        {
                          tracePositions[index] = tracePosition;

                          Pcg32 rng = ProbeRng(index, request.seed);

                          for (int sample = 0; sample < samples; ++sample)
                          {
                            const Vec3 direction = rng.SampleUniformSphere();
                            const Vec3 radiance  = TraceRadiance(traceContext, tracePosition, direction, rng);

                            float basis[ShCoefficientCount];
                            ShBasis(direction, basis);

                            for (uint coefficient = 0; coefficient < coefficientCount; ++coefficient)
                            {
                              const Vec3 weighted       = radiance * basis[coefficient];
                              row[coefficient * 3 + 0] += weighted.x;
                              row[coefficient * 3 + 1] += weighted.y;
                              row[coefficient * 3 + 2] += weighted.z;
                            }
                          }

                          // 4 pi / N for the sphere integral, then the cosine convolution and
                          // the division by pi that the shader expects.
                          const float scale = 4.0f * Pi / (float) samples;
                          for (uint coefficient = 0; coefficient < coefficientCount; ++coefficient)
                          {
                            const float factor        = scale * ShBandFactor[coefficient];
                            row[coefficient * 3 + 0] *= factor;
                            row[coefficient * 3 + 1] *= factor;
                            row[coefficient * 3 + 2] *= factor;
                          }
                        }

                        const size_t done = completed.fetch_add(1) + 1;
                        if (request.onProgress != nullptr && (done % ProgressStride == 0 || done == probeCount))
                        {
                          request.onProgress((float) done / (float) probeCount);
                        }
                      });
      }

      if (request.cancel != nullptr && request.cancel->load())
      {
        result.error = "The bake was cancelled.";
        return false;
      }

      result.relocatedProbes     = relocatedCount.load();
      result.stillInvalidProbes  = unplaceableCount.load();
      result.buriedLatticeProbes = buriedCount.load();
      result.badProbes = result.relocatedProbes + result.stillInvalidProbes + result.buriedLatticeProbes;

      const auto percent         = [probeCount](uint count) -> double
      { return probeCount > 0 ? 100.0 * (double) count / (double) probeCount : 0.0; };

      TK_LOG("Probe bake: %u of %zu probes (%.1f%%) hold a position light can not be measured at: "
             "%d rays, back face threshold %.2f, front face distance %.2f cells.",
             result.badProbes,
             probeCount,
             percent(result.badProbes),
             request.leak.rayCount,
             request.leak.backfaceThreshold,
             request.leak.minFrontDistance);

      TK_LOG("Probe bake: pushed %u of them (%.1f%% of the grid) out of the geometry and traced them "
             "there; %u (%.1f%% of the grid) had no position light can be measured at and are left "
             "without a value, for the runtime to drop.",
             result.relocatedProbes,
             percent(result.relocatedProbes),
             result.stillInvalidProbes,
             percent(result.stillInvalidProbes));

      TK_LOG("Probe bake: %u of them (%.1f%% of the grid) sat inside geometry in a cell a solid "
             "thinner than a cell could not be pushed out of, so their far side measurement is "
             "dropped rather than written into the near side's cell.",
             result.buriedLatticeProbes,
             percent(result.buriedLatticeProbes));

      // The six bit neighbour record keeps the denoise and the visibility dimming from blending
      // across geometry. Cast it from the positions the probes were traced at (not the lattice),
      // before the fill touches the coefficients. The shader reads the walls instead
      // (BuildProbeWalls), which say where the geometry is and not only that it is there.
      std::vector<uint8> neighbourVisible = BuildNeighbourVisibility(scene, tracePositions, resolution);

      DenoiseProbes(data, request.denoiseIterations, neighbourVisible);
      if (request.denoiseIterations > 0)
      {
        TK_LOG("Probe bake: denoised the grid with %d passes over the traced probes.", request.denoiseIterations);
      }

      ApplyProbeVisibility(data, openness, request.leak.visibilityStrength);
      if (request.leak.visibilityStrength > 0.0f)
      {
        TK_LOG("Probe bake: dimmed the probes that see less than their neighbours do (strength %.2f).",
               request.leak.visibilityStrength);
      }

      // One walk over the grid answers "which traced probe is nearest" for every probe, and both
      // the blocked marking and the fill read it. Building it per probe was the whole cost of a
      // fine spaced bake.
      std::vector<uint> nearest;
      BuildNearestTracedMap(data, nearest);

      MarkBlockedFills(scene, positions, nearest, data);

      // A probe the push could not save holds nothing; record it as walled off so the pool writes
      // it uncovered and the shader drops it instead of blending a black value.
      for (size_t probe = 0; probe < probeCount; ++probe)
      {
        if (leftInvalid[probe])
        {
          data.blocked[probe] = 1;
        }
      }

      const ProbeVolumeFill fill = FillUntracedProbes(data, &nearest);

      result.validProbes         = (uint) data.TracedCount();
      result.filledProbes        = fill.filled;
      result.invalidProbes       = fill.blocked + fill.unfillable;

      // Pack the dense grid into the sparse bordered pool the runtime uploads. A brick with no
      // traced probe is not written at all; that is where the pool's sparsity comes from.
      String poolError;
      const std::vector<uint16> walls = BuildProbeWalls(scene, positions, resolution);
      if (!BuildProbeBrickPool(data, walls, result.bricks, poolError))
      {
        result.error = poolError;
        return false;
      }

      result.slottedBricks = (uint) result.bricks.SlottedBrickCount();
      result.emptyBricks   = (uint) result.bricks.EmptyBrickCount();

      const auto endTime   = std::chrono::steady_clock::now();
      result.seconds       = std::chrono::duration_cast<std::chrono::duration<double>>(endTime - startTime).count();

      TK_LOG("Probe bake: %u traced, %u filled from a neighbour, %u left zero (%u of them walled "
             "off from every traced neighbour, %u with nothing to copy from), %.2f seconds.",
             result.validProbes,
             result.filledProbes,
             result.invalidProbes,
             fill.blocked,
             fill.unfillable,
             result.seconds);

      TK_LOG("Probe bake: packed %u of %zu bricks into a %ux%ux%u pool (%u bricks left empty), "
             "%.1f KB dense grid, %.1f KB pool.",
             result.slottedBricks,
             result.bricks.BrickCount(),
             result.bricks.poolGrid.x,
             result.bricks.poolGrid.y,
             result.bricks.poolGrid.z,
             result.emptyBricks,
             (double) data.AllocatedBytes() / 1024.0,
             (double) result.bricks.StoredBytes() / 1024.0);

      return true;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
