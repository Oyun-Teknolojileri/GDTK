/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeVoxels.h"

#include "Logger.h"
#include "Threads.h"

#include <algorithm>
#include <bitset>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <vector>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
      /** Z layers one surface job owns. Rows start on a word, so no two jobs write the same word. */
      constexpr uint SlabLayers        = 8;

      /**
       * How far the grid may rise over the box to put its top layer above the geometry there, in world
       * units. A tower far taller than this keeps its top in the grid's top layer, which only takes a
       * few seeds away from the fill.
       */
      constexpr float MaxSkyRaise      = 64.0f;

      /**
       * Fraction of the empty voxels the fill has to reach for the sky to count as open. Less than this
       * is a scene closed over its top - a dome mesh, a box drawn inside a sealed hall - where taking
       * the fill at its word would drop every probe in it.
       */
      constexpr double MinOpenFraction = 0.1;

      /** Growth of the voxel edge per step while the grid is over its voxel budget. */
      constexpr float CoarsenStep      = 1.05f;

      /** Box grown by this fraction of a voxel in the overlap test, so a face on a voxel boundary marks both. */
      constexpr float OverlapSlack     = 1.0e-3f;

      /**
       * Rings of voxels around a probe in a Surface voxel searched for an Open one it can see. Two
       * reach past a table top or a shelf a voxel thick on either side of the probe.
       */
      constexpr int ReachRings         = 2;

      /** Bits of one coordinate in a packed flood fill entry. */
      constexpr uint PackBits          = 21;
      constexpr uint64 PackMask        = (1ull << PackBits) - 1ull;

      double SecondsSince(std::chrono::steady_clock::time_point start)
      {
        return std::chrono::duration_cast<std::chrono::duration<double>>(std::chrono::steady_clock::now() - start)
            .count();
      }

      /** Separating axis test of a triangle, given relative to the box centre, against a box of `half`. */
      bool TriangleBoxOverlap(const Vec3& half, const Vec3& v0, const Vec3& v1, const Vec3& v2)
      {
        // The box's own axes: the triangle's bounds.
        for (int axis = 0; axis < 3; ++axis)
        {
          const float lo = glm::min(v0[axis], glm::min(v1[axis], v2[axis]));
          const float hi = glm::max(v0[axis], glm::max(v1[axis], v2[axis]));
          if (lo > half[axis] || hi < -half[axis])
          {
            return false;
          }
        }

        // The nine cross products of the triangle's edges with the box axes.
        const Vec3 edges[3] = {v1 - v0, v2 - v1, v0 - v2};
        for (const Vec3& edge : edges)
        {
          for (int axis = 0; axis < 3; ++axis)
          {
            Vec3 unit(0.0f);
            unit[axis]        = 1.0f;
            const Vec3 normal = glm::cross(unit, edge);
            const float p0    = glm::dot(normal, v0);
            const float p1    = glm::dot(normal, v1);
            const float p2    = glm::dot(normal, v2);
            const float r     = half.x * glm::abs(normal.x) + half.y * glm::abs(normal.y) + half.z * glm::abs(normal.z);
            if (glm::min(p0, glm::min(p1, p2)) > r || glm::max(p0, glm::max(p1, p2)) < -r)
            {
              return false;
            }
          }
        }

        // The triangle's plane.
        const Vec3 normal = glm::cross(edges[0], edges[1]);
        const float r     = half.x * glm::abs(normal.x) + half.y * glm::abs(normal.y) + half.z * glm::abs(normal.z);
        const float d     = glm::dot(normal, v0);
        return glm::abs(d) <= r;
      }

      uint64 Pack(uint x, uint y, uint z)
      {
        return (uint64) x | ((uint64) y << PackBits) | ((uint64) z << (2 * PackBits));
      }

      uint64 PopCount(const std::vector<uint64>& bits)
      {
        uint64 count = 0;
        for (const uint64 word : bits)
        {
          count += std::bitset<64>(word).count();
        }
        return count;
      }
    } // namespace

    bool ProbeVoxelGrid::Build(const BakeScene& scene, const Params& params, String& error)
    {
      const auto startTime = std::chrono::steady_clock::now();

      *this                = ProbeVoxelGrid {};

      if (glm::any(glm::lessThanEqual(params.boxMax - params.boxMin, Vec3(0.0f))) || params.voxelSize <= 0.0f)
      {
        error = "The voxel grid has an empty box or voxel size.";
        return false;
      }

      // The fill starts from the grid's top layer, so the grid rises over the geometry standing in the
      // box's footprint: a roof sticking out of the top of the box would otherwise seal what is under it.
      Vec3 boxMax       = params.boxMax;
      float geometryTop = -FLT_MAX;
      for (const Triangle& tri : scene.triangles)
      {
        const Vec3 lo = glm::min(tri.p0, glm::min(tri.p1, tri.p2));
        const Vec3 hi = glm::max(tri.p0, glm::max(tri.p1, tri.p2));
        if (hi.x < params.boxMin.x || lo.x > params.boxMax.x || hi.z < params.boxMin.z || lo.z > params.boxMax.z ||
            hi.y < params.boxMin.y)
        {
          continue;
        }
        geometryTop = glm::max(geometryTop, hi.y);
      }

      if (geometryTop > boxMax.y)
      {
        boxMax.y = glm::min(geometryTop, params.boxMax.y + MaxSkyRaise);
      }

      // One layer of air over all of it, for the seeds.
      boxMax.y           += params.voxelSize;

      const Vec3 size     = boxMax - params.boxMin;
      float voxel         = params.voxelSize;
      UVec3 dims          = UVec3(glm::ceil(size / voxel));
      const auto product  = [](const UVec3& d) { return (uint64) d.x * (uint64) d.y * (uint64) d.z; };
      while (product(dims) > params.maxVoxels || glm::any(glm::greaterThan(dims, UVec3((uint) PackMask))))
      {
        voxel *= CoarsenStep;
        dims   = UVec3(glm::ceil(size / voxel));
      }

      if (voxel != params.voxelSize)
      {
        TK_WRN("Probe voxels: %.2f x %.2f x %.2f at %.3f would be over %llu voxels; voxels grown to %.3f.",
               size.x,
               size.y,
               size.z,
               params.voxelSize,
               (unsigned long long) params.maxVoxels,
               voxel);
      }

      m_origin           = params.boxMin;
      m_dims             = glm::max(dims, UVec3(1));
      m_voxelSize        = voxel;
      m_rowWords         = (m_dims.x + 63u) / 64u;

      const size_t words = (size_t) m_rowWords * m_dims.y * m_dims.z;
      m_surface.assign(words, 0ull);
      m_open.assign(words, 0ull);

      const auto cancelled = [&params]() { return params.cancel != nullptr && params.cancel->load(); };

      // Surface: every triangle marks the voxels it overlaps. The triangles are binned into z slabs
      // first and each slab is one job, which keeps the jobs from writing the same words.
      const uint slabCount = (m_dims.z + SlabLayers - 1) / SlabLayers;
      std::vector<std::vector<uint>> slabs(slabCount);
      const Vec3 gridMax = m_origin + Vec3(m_dims) * voxel;
      for (size_t index = 0; index < scene.triangles.size(); ++index)
      {
        const Triangle& tri = scene.triangles[index];
        if (tri.material < scene.materialsPassingLight.size() && scene.materialsPassingLight[tri.material] != 0)
        {
          continue;
        }

        const Vec3 lo = glm::min(tri.p0, glm::min(tri.p1, tri.p2));
        const Vec3 hi = glm::max(tri.p0, glm::max(tri.p1, tri.p2));
        if (glm::any(glm::lessThan(hi, m_origin)) || glm::any(glm::greaterThan(lo, gridMax)))
        {
          continue;
        }

        const int z0 = glm::clamp((int) glm::floor((lo.z - m_origin.z) / voxel) - 1, 0, (int) m_dims.z - 1);
        const int z1 = glm::clamp((int) glm::floor((hi.z - m_origin.z) / voxel) + 1, 0, (int) m_dims.z - 1);
        for (int slab = z0 / (int) SlabLayers; slab <= z1 / (int) SlabLayers; ++slab)
        {
          slabs[slab].push_back((uint) index);
        }
      }

      {
        using poolstl::iota_iter;
        const Vec3 half = Vec3(voxel * 0.5f * (1.0f + OverlapSlack));

        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<uint>(0),
                      iota_iter<uint>(slabCount),
                      [&](uint slab)
                      {
                        if (cancelled())
                        {
                          return;
                        }

                        const int slabLo = (int) (slab * SlabLayers);
                        const int slabHi = glm::min(slabLo + (int) SlabLayers, (int) m_dims.z) - 1;

                        for (const uint index : slabs[slab])
                        {
                          const Triangle& tri = scene.triangles[index];
                          const Vec3 lo       = glm::min(tri.p0, glm::min(tri.p1, tri.p2));
                          const Vec3 hi       = glm::max(tri.p0, glm::max(tri.p1, tri.p2));

                          // A voxel's box is grown by the slack, so a face on a boundary reaches into the
                          // voxel on its other side too; the range is one voxel wider for it.
                          IVec4 from, to;
                          for (int axis = 0; axis < 3; ++axis)
                          {
                            from[axis] = (int) glm::floor((lo[axis] - m_origin[axis]) / voxel) - 1;
                            to[axis]   = (int) glm::floor((hi[axis] - m_origin[axis]) / voxel) + 1;
                            from[axis] = glm::clamp(from[axis], 0, (int) m_dims[axis] - 1);
                            to[axis]   = glm::clamp(to[axis], 0, (int) m_dims[axis] - 1);
                          }
                          from.z = glm::max(from.z, slabLo);
                          to.z   = glm::min(to.z, slabHi);

                          for (int z = from.z; z <= to.z; ++z)
                          {
                            for (int y = from.y; y <= to.y; ++y)
                            {
                              for (int x = from.x; x <= to.x; ++x)
                              {
                                uint64& word = m_surface[WordIndex(x, y, z)];
                                if ((word & Bit(x)) != 0)
                                {
                                  continue;
                                }

                                const Vec3 centre = Centre(x, y, z);
                                if (TriangleBoxOverlap(half, tri.p0 - centre, tri.p1 - centre, tri.p2 - centre))
                                {
                                  word |= Bit(x);
                                }
                              }
                            }
                          }
                        }
                      });
      }

      if (cancelled())
      {
        error = "The voxel grid build was cancelled.";
        return false;
      }

      const double surfaceSeconds = SecondsSince(startTime);

      // Open: a breadth first fill over the empty voxels from the top layer, one wavefront at a time.
      std::vector<uint64> front;
      std::vector<uint64> next;
      {
        const uint top = m_dims.y - 1;
        for (uint z = 0; z < m_dims.z; ++z)
        {
          for (uint x = 0; x < m_dims.x; ++x)
          {
            if (!Test(m_surface, x, top, z))
            {
              m_open[WordIndex(x, top, z)] |= Bit(x);
              front.push_back(Pack(x, top, z));
            }
          }
        }
      }

      const auto visit = [&](uint x, uint y, uint z)
      {
        const size_t word = WordIndex(x, y, z);
        const uint64 bit  = Bit(x);
        if (((m_surface[word] | m_open[word]) & bit) == 0)
        {
          m_open[word] |= bit;
          next.push_back(Pack(x, y, z));
        }
      };

      while (!front.empty())
      {
        if (cancelled())
        {
          error = "The voxel grid build was cancelled.";
          return false;
        }

        next.clear();
        for (const uint64 packed : front)
        {
          const uint x = (uint) (packed & PackMask);
          const uint y = (uint) ((packed >> PackBits) & PackMask);
          const uint z = (uint) ((packed >> (2 * PackBits)) & PackMask);

          if (x > 0)
          {
            visit(x - 1, y, z);
          }
          if (x + 1 < m_dims.x)
          {
            visit(x + 1, y, z);
          }
          if (y > 0)
          {
            visit(x, y - 1, z);
          }
          if (y + 1 < m_dims.y)
          {
            visit(x, y + 1, z);
          }
          if (z > 0)
          {
            visit(x, y, z - 1);
          }
          if (z + 1 < m_dims.z)
          {
            visit(x, y, z + 1);
          }
        }
        front.swap(next);
      }

      const uint64 total = (uint64) m_dims.x * m_dims.y * m_dims.z;
      m_surfaceCount     = PopCount(m_surface);
      m_openCount        = PopCount(m_open);

      const uint64 empty = total - m_surfaceCount;
      if (empty > 0 && (double) m_openCount < MinOpenFraction * (double) empty)
      {
        // The sky is closed over the scene; every empty voxel is taken as open instead.
        m_skyClosed         = true;
        const uint tailBits = m_dims.x & 63u;
        const uint64 tail   = tailBits == 0 ? ~0ull : (1ull << tailBits) - 1ull;
        for (size_t row = 0; row < (size_t) m_dims.y * m_dims.z; ++row)
        {
          for (uint w = 0; w < m_rowWords; ++w)
          {
            const size_t word = row * m_rowWords + w;
            const uint64 mask = w + 1 == m_rowWords ? tail : ~0ull;
            m_open[word]      = ~m_surface[word] & mask;
          }
        }
        m_openCount = empty;

        TK_WRN("Probe voxels: the fill from the top of the grid reached %.1f%% of the empty space, so the sky "
               "is taken to be closed over the scene and no voxel counts as inside geometry.",
               100.0 * (double) PopCount(m_open) / (double) empty);
      }

      m_interiorCount = total - m_surfaceCount - m_openCount;
      m_seconds       = SecondsSince(startTime);

      if (params.verbose)
      {
        TK_LOG("Probe voxels: %ux%ux%u at %.3f (%.1f MB), %llu surface, %llu open, %llu interior; surface %.2f s, "
               "fill %.2f s.",
               m_dims.x,
               m_dims.y,
               m_dims.z,
               m_voxelSize,
               (double) (2 * words * sizeof(uint64)) / (1024.0 * 1024.0),
               (unsigned long long) m_surfaceCount,
               (unsigned long long) m_openCount,
               (unsigned long long) m_interiorCount,
               surfaceSeconds,
               m_seconds - surfaceSeconds);
      }

      return true;
    }

    VoxelState ProbeVoxelGrid::Classify(const Vec3& world) const
    {
      if (Empty())
      {
        return VoxelState::Open;
      }

      const Vec3 local = (world - m_origin) / m_voxelSize;
      if (glm::any(glm::lessThan(local, Vec3(0.0f))) || glm::any(glm::greaterThanEqual(local, Vec3(m_dims))))
      {
        return VoxelState::Open;
      }

      const UVec3 cell = glm::min(UVec3(local), m_dims - UVec3(1));
      return At(cell.x, cell.y, cell.z);
    }

    VoxelState ProbeVoxelGrid::ClassifyProbe(const BakeScene& scene, const Vec3& position, float margin) const
    {
      const VoxelState coarse = Classify(position);
      if (coarse == VoxelState::Interior)
      {
        return VoxelState::Interior;
      }

      if (margin > 0.0f && scene.bvh.AnyWithin(position, margin))
      {
        return VoxelState::Surface;
      }

      if (coarse == VoxelState::Open)
      {
        return VoxelState::Open;
      }

      // A Surface voxel, and the probe is clear of its triangles: it stands on the side of them that
      // it can see an Open voxel from. Nearest ring first.
      const IVec4 cell  = IVec4(glm::floor((position - m_origin) / m_voxelSize), 0);
      const IVec4 limit = IVec4(m_dims.x, m_dims.y, m_dims.z, 1);
      for (int ring = 1; ring <= ReachRings; ++ring)
      {
        for (int dz = -ring; dz <= ring; ++dz)
        {
          for (int dy = -ring; dy <= ring; ++dy)
          {
            for (int dx = -ring; dx <= ring; ++dx)
            {
              if (glm::max(glm::abs(dx), glm::max(glm::abs(dy), glm::abs(dz))) != ring)
              {
                continue;
              }

              const IVec4 at = cell + IVec4(dx, dy, dz, 0);
              if (at.x < 0 || at.y < 0 || at.z < 0 || at.x >= limit.x || at.y >= limit.y || at.z >= limit.z)
              {
                continue;
              }

              if (At((uint) at.x, (uint) at.y, (uint) at.z) != VoxelState::Open)
              {
                continue;
              }

              const Vec3 toCentre  = Centre((uint) at.x, (uint) at.y, (uint) at.z) - position;
              const float distance = glm::length(toCentre);
              if (!scene.bvh.Occluded(position, toCentre / distance, distance, &scene.materialsPassingLight))
              {
                return VoxelState::Open;
              }
            }
          }
        }
      }

      return VoxelState::Interior;
    }

    VoxelPlacement ProbeVoxelGrid::Place(const BakeScene& scene,
                                         const Vec3& lattice,
                                         float margin,
                                         float contact,
                                         float maxOffset) const
    {
      VoxelPlacement placed;
      placed.position = lattice;
      placed.state    = ClassifyProbe(scene, lattice, margin);
      if (placed.state != VoxelState::Surface || margin <= 0.0f)
      {
        return placed;
      }

      // The 26 neighbour directions, the axes first: a floor or a wall on the lattice steps off along
      // its normal.
      std::vector<Vec3> directions;
      directions.reserve(26);
      for (int order = 1; order <= 3; ++order)
      {
        for (int dz = -1; dz <= 1; ++dz)
        {
          for (int dy = -1; dy <= 1; ++dy)
          {
            for (int dx = -1; dx <= 1; ++dx)
            {
              if (glm::abs(dx) + glm::abs(dy) + glm::abs(dz) == order)
              {
                directions.push_back(glm::normalize(Vec3((float) dx, (float) dy, (float) dz)));
              }
            }
          }
        }
      }

      const float nearest     = glm::min(margin + contact, maxOffset);
      const float distances[] = {nearest, maxOffset};
      for (int step = 0; step < 2; ++step)
      {
        if (step == 1 && distances[1] <= distances[0])
        {
          break;
        }

        for (const Vec3& direction : directions)
        {
          const Vec3 candidate = lattice + direction * distances[step];

          // The surface the lattice lies on may be passed; any other is a wall between the two.
          const float travel   = distances[step];
          if (travel > contact && scene.bvh.Occluded(lattice + direction * contact,
                                                     direction,
                                                     travel - contact,
                                                     &scene.materialsPassingLight))
          {
            continue;
          }

          if (ClassifyProbe(scene, candidate, margin) == VoxelState::Open)
          {
            placed.state    = VoxelState::Open;
            placed.position = candidate;
            placed.moved    = true;
            return placed;
          }
        }
      }

      return placed;
    }

    VoxelState ProbeVoxelGrid::At(uint x, uint y, uint z) const
    {
      if (Test(m_surface, x, y, z))
      {
        return VoxelState::Surface;
      }
      return Test(m_open, x, y, z) ? VoxelState::Open : VoxelState::Interior;
    }

    Vec3 ProbeVoxelGrid::Centre(uint x, uint y, uint z) const
    {
      return m_origin + (Vec3((float) x, (float) y, (float) z) + Vec3(0.5f)) * m_voxelSize;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
