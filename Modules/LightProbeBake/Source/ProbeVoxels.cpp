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

      /**
       * Emission below this, in any channel, does not count as a light: a material with a trace of glow
       * does not light a closed room.
       */
      constexpr float MinSeedEmission  = 1.0e-3f;

      /**
       * Voxels a fill from a light may start away from it: one in the surface voxel of the lamp it hangs
       * in, or of the panel that glows, starts from the first empty voxel along the way it shines.
       */
      constexpr int MaxSeedSteps       = 3;

      /** Growth of the voxel edge per step while the grid is over its voxel budget. */
      constexpr float CoarsenStep      = 1.05f;

      /** Box grown by this fraction of a voxel in the overlap test, so a face on a voxel boundary marks both. */
      constexpr float OverlapSlack     = 1.0e-3f;

      /** Most voxels along one axis, so a voxel coordinate stays far inside an int. */
      constexpr uint MaxGridDim        = 1u << 20;

      /** Blocks flooded between two looks at the cancel flag. */
      constexpr size_t FloodCancelStep = 1u << 16;

      /** The lowest and the highest x of every row of a block's layer. */
      constexpr uint64 FirstColumn     = 0x0101010101010101ull;
      constexpr uint64 LastColumn      = FirstColumn << 7;

      constexpr uint64 RowMask         = 0xffull;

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

      uint64 PopCount(const uint64 (&words)[ProbeVoxelGrid::BlockSize])
      {
        uint64 count = 0;
        for (const uint64 word : words)
        {
          count += std::bitset<64>(word).count();
        }
        return count;
      }

      /**
       * One face of a block's mask as 64 bits. Faces are -x, +x, -y, +y, -z, +z. The bit order inside a
       * face is the same on both sides of it, so one block's face lands on its neighbour's.
       */
      uint64 ReadFace(const uint64 (&words)[ProbeVoxelGrid::BlockSize], int face)
      {
        constexpr uint Size = ProbeVoxelGrid::BlockSize;
        const uint side     = (face & 1) != 0 ? Size - 1 : 0;
        if (face >= 4)
        {
          return words[side];
        }

        uint64 bits = 0;
        for (uint z = 0; z < Size; ++z)
        {
          if (face >= 2)
          {
            bits |= ((words[z] >> (side * Size)) & RowMask) << (z * Size);
            continue;
          }

          for (uint y = 0; y < Size; ++y)
          {
            bits |= ((words[z] >> (y * Size + side)) & 1ull) << (z * Size + y);
          }
        }
        return bits;
      }

      /** Sets the voxels of a face from bits in the order ReadFace gives them. */
      void OrFace(uint64 (&words)[ProbeVoxelGrid::BlockSize], int face, uint64 bits)
      {
        constexpr uint Size = ProbeVoxelGrid::BlockSize;
        const uint side     = (face & 1) != 0 ? Size - 1 : 0;
        if (face >= 4)
        {
          words[side] |= bits;
          return;
        }

        for (uint z = 0; z < Size; ++z)
        {
          if (face >= 2)
          {
            words[z] |= ((bits >> (z * Size)) & RowMask) << (side * Size);
            continue;
          }

          for (uint y = 0; y < Size; ++y)
          {
            words[z] |= ((bits >> (z * Size + y)) & 1ull) << (y * Size + side);
          }
        }
      }

      /** Voxels past the reach of a push in which open space may still join up around geometry. */
      constexpr int PushJoinVoxels    = 2;

      /** Nearest open voxels a probe looks for a clear line to before it counts as buried. */
      constexpr size_t PushSightTests = 32;

      /** How close to the probe, in voxels, a hit is the face the probe itself lies on. */
      constexpr float PushFaceSlack   = 0.01f;
    } // namespace

    bool SegmentIsClear(const BakeScene& scene, const Vec3& from, const Vec3& to, float endSlack)
    {
      constexpr int MaxWalkSteps = 16;
      constexpr float WalkStep   = 1.0e-4f;

      const float length         = glm::distance(from, to) - endSlack;
      if (length <= 0.0f)
      {
        return true;
      }

      const Vec3 direction = glm::normalize(to - from);
      float start          = 0.0f;
      for (int walk = 0; walk < MaxWalkSteps && start < length; ++walk)
      {
        RayHit hit;
        if (!scene.bvh.Intersect(from + direction * start, direction, length - start, hit))
        {
          return true;
        }

        const uint group = scene.bvh.Triangles()[hit.triangle].group;
        if (group >= scene.materialsPassingLight.size() || scene.materialsPassingLight[group] == 0)
        {
          return false;
        }
        start += hit.t + WalkStep;
      }

      return true;
    }

    namespace
    {
      /** The way a triangle faces: its winding, turned to agree with its vertex normals. */
      Vec3 FacingOf(const Triangle& tri)
      {
        const Vec3 facing = glm::cross(tri.p1 - tri.p0, tri.p2 - tri.p0);
        return glm::dot(facing, tri.n0 + tri.n1 + tri.n2) < 0.0f ? -facing : facing;
      }

      /**
       * True when one of the six axis rays from `point` first meets the back of a face: the point is
       * inside a solid, whatever the voxels say. Surfaces that pass light are walked through.
       */
      bool InsideSolid(const BakeScene& scene, const Vec3& point)
      {
        constexpr int AxisRays     = 6;
        constexpr int MaxWalkSteps = 16;
        constexpr float WalkStep   = 1.0e-4f;

        for (int ray = 0; ray < AxisRays; ++ray)
        {
          Vec3 direction(0.0f);
          direction[ray / 2] = (ray & 1) != 0 ? 1.0f : -1.0f;

          float start        = 0.0f;
          for (int walk = 0; walk < MaxWalkSteps; ++walk)
          {
            RayHit hit;
            if (!scene.bvh.Intersect(point + direction * start, direction, FLT_MAX, hit))
            {
              break;
            }

            const Triangle& tri = scene.triangles[hit.triangle];
            if (tri.material < scene.materialsPassingLight.size() && scene.materialsPassingLight[tri.material] != 0)
            {
              start += hit.t + WalkStep;
              continue;
            }

            if (glm::dot(FacingOf(tri), direction) > 0.0f)
            {
              return true;
            }
            break;
          }
        }

        return false;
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
      boxMax.y                += params.voxelSize;

      const Vec3 size          = boxMax - params.boxMin;
      const size_t maxEntries  = (size_t) (params.maxBytes / 2 / sizeof(uint));
      const size_t maxBlocks   = (size_t) (params.maxBytes / 2 / sizeof(Block));
      const auto cancelled     = [&params]() { return params.cancel != nullptr && params.cancel->load(); };

      m_origin                 = params.boxMin;
      m_voxelSize              = params.voxelSize;
      while (true)
      {
        // Whole blocks: the last ones reach a little past the box, which is only more of the scene.
        m_dims               = glm::max(UVec3(glm::ceil(size / m_voxelSize)), UVec3(1));
        m_blockDims          = (m_dims + UVec3(BlockSize - 1)) / BlockSize;
        m_dims               = m_blockDims * BlockSize;

        const uint64 entries = (uint64) m_blockDims.x * m_blockDims.y * m_blockDims.z;
        const bool fits      = entries <= maxEntries && glm::all(glm::lessThanEqual(m_dims, UVec3(MaxGridDim)));
        const bool marked    = fits && MarkSurfaces(scene, params, maxBlocks);
        if (cancelled())
        {
          error = "The voxel grid build was cancelled.";
          return false;
        }

        if (marked)
        {
          break;
        }
        m_voxelSize *= CoarsenStep;
      }

      if (m_voxelSize != params.voxelSize)
      {
        TK_WRN("Probe voxels: %.2f x %.2f x %.2f at %.3f would take over %.0f MB; voxels grown to %.3f.",
               size.x,
               size.y,
               size.z,
               params.voxelSize,
               (double) params.maxBytes / (1024.0 * 1024.0),
               m_voxelSize);
      }

      const double surfaceSeconds = SecondsSince(startTime);

      if (!FloodOpen(params) || !FloodFromLights(scene, params))
      {
        error = "The voxel grid build was cancelled.";
        return false;
      }

      CountStates();

      const uint64 empty = m_openCount + m_interiorCount;
      if (empty > 0 && (double) m_openCount < MinOpenFraction * (double) empty)
      {
        // The sky is closed over the scene; every empty voxel is taken as open instead.
        const double reached = 100.0 * (double) m_openCount / (double) empty;
        m_skyClosed          = true;
        std::replace(m_table.begin(), m_table.end(), InteriorBlock, OpenBlock);
        for (Block& block : m_blocks)
        {
          for (uint z = 0; z < BlockSize; ++z)
          {
            block.open[z] = ~block.surface[z];
          }
        }
        CountStates();

        TK_WRN("Probe voxels: the fill from the top of the grid reached %.1f%% of the empty space, so the sky "
               "is taken to be closed over the scene and no voxel counts as inside geometry.",
               reached);
      }

      m_seconds = SecondsSince(startTime);

      if (params.verbose)
      {
        TK_LOG("Probe voxels: %ux%ux%u at %.3f (%.1f MB, %zu of %zu blocks hold a surface), %llu surface, %llu open, "
               "%llu interior, %llu lights open space the sky does not reach; surface %.2f s, fill %.2f s.",
               m_dims.x,
               m_dims.y,
               m_dims.z,
               m_voxelSize,
               (double) MemoryUsage() / (1024.0 * 1024.0),
               m_blocks.size(),
               m_table.size(),
               (unsigned long long) m_surfaceCount,
               (unsigned long long) m_openCount,
               (unsigned long long) m_interiorCount,
               (unsigned long long) m_litSeeds,
               surfaceSeconds,
               m_seconds - surfaceSeconds);
      }

      return true;
    }

    void ProbeVoxelGrid::CountStates()
    {
      constexpr uint64 BlockVoxels = (uint64) BlockSize * BlockSize * BlockSize;

      m_openCount                  = BlockVoxels * (uint64) std::count(m_table.begin(), m_table.end(), OpenBlock);
      m_surfaceCount               = 0;
      for (const Block& block : m_blocks)
      {
        m_openCount    += PopCount(block.open);
        m_surfaceCount += PopCount(block.surface);
      }
      m_interiorCount = BlockVoxels * (uint64) m_table.size() - m_surfaceCount - m_openCount;
    }

    bool ProbeVoxelGrid::BuildRegion(const BakeScene& scene,
                                     const Params& params,
                                     const ProbeVoxelGrid& coarse,
                                     String& error)
    {
      const auto startTime = std::chrono::steady_clock::now();

      *this                = ProbeVoxelGrid {};

      if (glm::any(glm::lessThanEqual(params.boxMax - params.boxMin, Vec3(0.0f))) || params.voxelSize <= 0.0f)
      {
        error = "The voxel region has an empty box or voxel size.";
        return false;
      }

      // The voxels a push looks at around a probe on the edge of the box.
      const Vec3 margin       = Vec3(params.voxelSize * (float) (PushJoinVoxels + 1));
      const Vec3 size         = params.boxMax - params.boxMin + margin * 2.0f;
      const Vec3 dims         = glm::ceil(size / params.voxelSize);
      const double tableBytes = (double) dims.x * dims.y * dims.z / (double) (BlockSize * BlockSize * BlockSize) *
                                (double) (sizeof(Block) + sizeof(uint));
      if (glm::any(glm::greaterThan(dims, Vec3((float) MaxGridDim))) || tableBytes > (double) params.maxBytes)
      {
        error = "The voxel region is too large for its voxel size.";
        return false;
      }

      m_origin    = params.boxMin - margin;
      m_voxelSize = params.voxelSize;
      m_blockDims = (UVec3(dims) + UVec3(BlockSize - 1)) / BlockSize;
      m_dims      = m_blockDims * BlockSize;

      UIntArray candidates;
      const Vec3 slack = Vec3(m_voxelSize);
      scene.bvh.TrianglesInBox(m_origin - slack, m_origin + Vec3(m_dims) * m_voxelSize + slack, candidates);

      Params serial   = params;
      serial.parallel = false;
      if (!MarkSurfaces(scene, serial, m_table.max_size(), &candidates) ||
          (params.cancel != nullptr && params.cancel->load()))
      {
        error = "The voxel region build was cancelled.";
        return false;
      }

      // The coarse voxel each layer of voxel centres falls in, per axis; -1 outside the coarse grid.
      std::vector<int> coarseOf[3];
      for (int axis = 0; axis < 3; ++axis)
      {
        coarseOf[axis].resize(m_dims[axis]);
        for (uint i = 0; i < m_dims[axis]; ++i)
        {
          const float world = m_origin[axis] + ((float) i + 0.5f) * m_voxelSize;
          const int at      = (int) glm::floor((world - coarse.m_origin[axis]) / coarse.m_voxelSize);
          coarseOf[axis][i] = at >= 0 && at < (int) coarse.m_dims[axis] ? at : -1;
        }
      }

      // Space past the coarse grid is unknown: the fill may enter it but does not start there.
      const auto coarseAt = [&](uint x, uint y, uint z) -> VoxelState
      {
        const int cx = coarseOf[0][x];
        const int cy = coarseOf[1][y];
        const int cz = coarseOf[2][z];
        return cx < 0 || cy < 0 || cz < 0 ? VoxelState::Surface : coarse.At((uint) cx, (uint) cy, (uint) cz);
      };

      // What the coarse grid holds interior is marked as surface while the fill runs, which walls it off.
      struct Barrier
      {
        size_t block;
        uint64 words[BlockSize];
      };

      std::vector<Barrier> barriers;
      std::vector<UVec3> queue;
      for (uint bz = 0; bz < m_blockDims.z; ++bz)
      {
        for (uint by = 0; by < m_blockDims.y; ++by)
        {
          for (uint bx = 0; bx < m_blockDims.x; ++bx)
          {
            const UVec3 at             = UVec3(bx, by, bz);
            const UVec3 first          = at * BlockSize;
            uint64 open[BlockSize]     = {};
            uint64 interior[BlockSize] = {};
            for (uint z = 0; z < BlockSize; ++z)
            {
              for (uint y = 0; y < BlockSize; ++y)
              {
                for (uint x = 0; x < BlockSize; ++x)
                {
                  const VoxelState state  = coarseAt(first.x + x, first.y + y, first.z + z);
                  const uint64 bit        = 1ull << (y * BlockSize + x);
                  open[z]                |= state == VoxelState::Open ? bit : 0ull;
                  interior[z]            |= state == VoxelState::Interior ? bit : 0ull;
                }
              }
            }

            uint& entry           = m_table[BlockIndex(at)];
            const bool anyOpen    = PopCount(open) > 0;
            const bool anyBarrier = PopCount(interior) > 0;
            if (entry == InteriorBlock)
            {
              if (!anyBarrier)
              {
                // Empty through and through: any open voxel opens all of it.
                if (anyOpen)
                {
                  entry = OpenBlock;
                  queue.push_back(at);
                }
                continue;
              }

              entry = (uint) m_blocks.size() + FirstMixedBlock;
              m_blocks.emplace_back();
            }

            const size_t blockIndex = entry - FirstMixedBlock;
            Block& block            = m_blocks[blockIndex];
            Barrier barrier         = {blockIndex, {}};
            for (uint z = 0; z < BlockSize; ++z)
            {
              barrier.words[z]  = interior[z] & ~block.surface[z];
              block.surface[z] |= barrier.words[z];
              block.open[z]     = open[z] & ~block.surface[z];
            }

            if (anyBarrier)
            {
              barriers.push_back(barrier);
            }

            if (anyOpen)
            {
              FloodBlock(block);
              queue.push_back(at);
            }
          }
        }
      }

      if (!Spread(queue, params))
      {
        error = "The voxel region build was cancelled.";
        return false;
      }

      for (const Barrier& barrier : barriers)
      {
        for (uint z = 0; z < BlockSize; ++z)
        {
          m_blocks[barrier.block].surface[z] &= ~barrier.words[z];
        }
      }

      CountStates();
      m_skyClosed = coarse.m_skyClosed;
      m_seconds   = SecondsSince(startTime);
      return true;
    }

    bool ProbeVoxelGrid::MarkSurfaces(const BakeScene& scene,
                                      const Params& params,
                                      size_t maxBlocks,
                                      const UIntArray* candidates)
    {
      m_blocks.clear();
      m_table.assign((size_t) m_blockDims.x * m_blockDims.y * m_blockDims.z, InteriorBlock);

      // The triangles are binned into the block layers along z they reach. A layer is one job, which
      // makes its own blocks, so no two jobs write the same block or table entry.
      const uint layerCount = m_blockDims.z;
      const float voxel     = m_voxelSize;
      const float blockEdge = voxel * (float) BlockSize;
      const Vec3 gridMax    = m_origin + Vec3(m_dims) * voxel;
      std::vector<std::vector<uint>> layers(layerCount);
      const size_t triangleCount = candidates != nullptr ? candidates->size() : scene.triangles.size();
      for (size_t i = 0; i < triangleCount; ++i)
      {
        const size_t index  = candidates != nullptr ? (*candidates)[i] : i;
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

        const int last = (int) m_dims.z - 1;
        const int z0   = glm::clamp((int) glm::floor((lo.z - m_origin.z) / voxel) - 1, 0, last) / (int) BlockSize;
        const int z1   = glm::clamp((int) glm::floor((hi.z - m_origin.z) / voxel) + 1, 0, last) / (int) BlockSize;
        for (int layer = z0; layer <= z1; ++layer)
        {
          layers[layer].push_back((uint) index);
        }
      }

      const Vec3 voxelHalf = Vec3(voxel * 0.5f * (1.0f + OverlapSlack));
      const Vec3 blockHalf = Vec3(blockEdge * 0.5f + voxel * OverlapSlack);
      std::vector<std::vector<Block>> layerBlocks(layerCount);
      std::atomic<size_t> blockCount {0};

      const auto markLayer = [&](uint layer)
      {
        std::vector<Block>& blocks = layerBlocks[layer];
        for (const uint index : layers[layer])
        {
          if (blockCount.load(std::memory_order_relaxed) > maxBlocks ||
              (params.cancel != nullptr && params.cancel->load()))
          {
            return;
          }

          const Triangle& tri = scene.triangles[index];
          const Vec3 lo       = glm::min(tri.p0, glm::min(tri.p1, tri.p2));
          const Vec3 hi       = glm::max(tri.p0, glm::max(tri.p1, tri.p2));

          // A voxel's box is grown by the slack, so a face on a boundary reaches into the voxel on its
          // other side too; the range is one voxel wider for it.
          glm::ivec3 from, to;
          for (int axis = 0; axis < 3; ++axis)
          {
            const int last = (int) m_dims[axis] - 1;
            from[axis]     = glm::clamp((int) glm::floor((lo[axis] - m_origin[axis]) / voxel) - 1, 0, last);
            to[axis]       = glm::clamp((int) glm::floor((hi[axis] - m_origin[axis]) / voxel) + 1, 0, last);
          }

          // Whole blocks are ruled out first: a large slanted triangle passes few of its box's voxels.
          for (int by = from.y / (int) BlockSize; by <= to.y / (int) BlockSize; ++by)
          {
            for (int bx = from.x / (int) BlockSize; bx <= to.x / (int) BlockSize; ++bx)
            {
              const glm::ivec3 first = glm::ivec3(bx, by, (int) layer) * (int) BlockSize;
              const Vec3 blockCentre = m_origin + Vec3(first) * voxel + Vec3(blockEdge * 0.5f);
              if (!TriangleBoxOverlap(blockHalf, tri.p0 - blockCentre, tri.p1 - blockCentre, tri.p2 - blockCentre))
              {
                continue;
              }

              uint& entry         = m_table[BlockIndex(UVec3((uint) bx, (uint) by, layer))];
              const glm::ivec3 v0 = glm::max(from, first);
              const glm::ivec3 v1 = glm::min(to, first + (int) BlockSize - 1);
              for (int z = v0.z; z <= v1.z; ++z)
              {
                for (int y = v0.y; y <= v1.y; ++y)
                {
                  for (int x = v0.x; x <= v1.x; ++x)
                  {
                    const uint word  = (uint) (z - first.z);
                    const uint64 bit = 1ull << ((uint) (y - first.y) * BlockSize + (uint) (x - first.x));
                    if (entry >= FirstMixedBlock && (blocks[entry - FirstMixedBlock].surface[word] & bit) != 0)
                    {
                      continue;
                    }

                    const Vec3 centre = Centre((uint) x, (uint) y, (uint) z);
                    if (!TriangleBoxOverlap(voxelHalf, tri.p0 - centre, tri.p1 - centre, tri.p2 - centre))
                    {
                      continue;
                    }

                    if (entry < FirstMixedBlock)
                    {
                      // An index into the layer's own blocks until the layers are joined below.
                      entry = (uint) blocks.size() + FirstMixedBlock;
                      blocks.emplace_back();
                      blockCount.fetch_add(1, std::memory_order_relaxed);
                    }
                    blocks[entry - FirstMixedBlock].surface[word] |= bit;
                  }
                }
              }
            }
          }
        }
      };

      using poolstl::iota_iter;
      if (params.parallel)
      {
        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<uint>(0),
                      iota_iter<uint>(layerCount),
                      markLayer);
      }
      else
      {
        std::for_each(iota_iter<uint>(0), iota_iter<uint>(layerCount), markLayer);
      }

      if (blockCount.load() > maxBlocks)
      {
        return false;
      }

      m_blocks.reserve(blockCount.load());
      const size_t layerEntries = (size_t) m_blockDims.x * m_blockDims.y;
      for (uint layer = 0; layer < layerCount; ++layer)
      {
        const uint offset = (uint) m_blocks.size();
        for (size_t i = 0; i < layerEntries; ++i)
        {
          uint& entry = m_table[(size_t) layer * layerEntries + i];
          if (entry >= FirstMixedBlock)
          {
            entry += offset;
          }
        }
        m_blocks.insert(m_blocks.end(), layerBlocks[layer].begin(), layerBlocks[layer].end());
        layerBlocks[layer] = std::vector<Block>();
      }

      return true;
    }

    void ProbeVoxelGrid::FloodBlock(Block& block)
    {
      bool changed = true;
      while (changed)
      {
        changed = false;
        for (uint z = 0; z < BlockSize; ++z)
        {
          const uint64 open  = block.open[z];
          uint64 grown       = open | ((open & ~LastColumn) << 1) | ((open & ~FirstColumn) >> 1);
          grown             |= (open << BlockSize) | (open >> BlockSize);
          grown             |= z > 0 ? block.open[z - 1] : 0ull;
          grown             |= z + 1 < BlockSize ? block.open[z + 1] : 0ull;
          grown             &= ~block.surface[z];
          if (grown != open)
          {
            block.open[z] = grown;
            changed       = true;
          }
        }
      }
    }

    void ProbeVoxelGrid::EnterBlock(const UVec3& at, int face, uint64 light, std::vector<UVec3>& queue)
    {
      // Light entering a block through a face opens what it can reach there; a block that gained open
      // voxels is queued to pass them on. An empty block opens whole from any voxel of it.
      uint& entry = m_table[BlockIndex(at)];
      if (light == 0 || entry == OpenBlock)
      {
        return;
      }

      if (entry == InteriorBlock)
      {
        entry = OpenBlock;
        queue.push_back(at);
        return;
      }

      Block& block        = m_blocks[entry - FirstMixedBlock];
      const uint64 gained = light & ~ReadFace(block.surface, face) & ~ReadFace(block.open, face);
      if (gained != 0)
      {
        OrFace(block.open, face, gained);
        FloodBlock(block);
        queue.push_back(at);
      }
    }

    bool ProbeVoxelGrid::OpenVoxel(const UVec3& voxel, std::vector<UVec3>& queue)
    {
      if (At(voxel.x, voxel.y, voxel.z) != VoxelState::Interior)
      {
        return false;
      }

      const UVec3 at = voxel / BlockSize;
      uint& entry    = m_table[BlockIndex(at)];
      if (entry == InteriorBlock)
      {
        entry = OpenBlock;
      }
      else
      {
        Block& block                     = m_blocks[entry - FirstMixedBlock];
        block.open[voxel.z % BlockSize] |= 1ull << ((voxel.y % BlockSize) * BlockSize + voxel.x % BlockSize);
        FloodBlock(block);
      }
      queue.push_back(at);
      return true;
    }

    bool ProbeVoxelGrid::Spread(std::vector<UVec3>& queue, const Params& params)
    {
      constexpr int FaceCount = 6;

      size_t steps            = 0;
      while (!queue.empty())
      {
        if (++steps % FloodCancelStep == 0 && params.cancel != nullptr && params.cancel->load())
        {
          return false;
        }

        const UVec3 at = queue.back();
        queue.pop_back();
        const uint entry = m_table[BlockIndex(at)];
        for (int face = 0; face < FaceCount; ++face)
        {
          const int axis = face / 2;
          const bool up  = (face & 1) != 0;
          if (up ? at[axis] + 1 >= m_blockDims[axis] : at[axis] == 0)
          {
            continue;
          }

          UVec3 next = at;
          next[axis] = up ? at[axis] + 1 : at[axis] - 1;
          EnterBlock(next,
                     face ^ 1,
                     entry == OpenBlock ? ~0ull : ReadFace(m_blocks[entry - FirstMixedBlock].open, face),
                     queue);
        }
      }

      return true;
    }

    bool ProbeVoxelGrid::FloodOpen(const Params& params)
    {
      constexpr int TopFace = 3;

      std::vector<UVec3> queue;
      for (uint z = 0; z < m_blockDims.z; ++z)
      {
        for (uint x = 0; x < m_blockDims.x; ++x)
        {
          EnterBlock(UVec3(x, m_blockDims.y - 1, z), TopFace, ~0ull, queue);
        }
      }

      return Spread(queue, params);
    }

    bool ProbeVoxelGrid::FloodFromLights(const BakeScene& scene, const Params& params)
    {
      // A room the sky does not reach is still a room when a light is in it: the bake lights it and a
      // character walks in it. Each light opens the empty space around it the way the sky opens the
      // space under it. A light with no empty voxel next to it, sealed in a lamp, opens nothing.
      std::vector<UVec3> queue;
      const Vec3 gridMax = m_origin + Vec3(m_dims) * m_voxelSize;

      const auto voxelOf = [&](const Vec3& world, UVec3& voxel) -> bool
      {
        if (glm::any(glm::lessThan(world, m_origin)) || glm::any(glm::greaterThanEqual(world, gridMax)))
        {
          return false;
        }
        voxel = glm::min(UVec3((world - m_origin) / m_voxelSize), m_dims - UVec3(1));
        return true;
      };

      // Starts a fill at the first empty voxel `from` reaches along `direction`, or around it when the
      // direction is zero, within MaxSeedSteps voxels and in sight of `from`. The voxel has to stand in
      // air: a sign flush on a wall faces into the wall with its back, a lamp sunk into the ceiling sits
      // in it, and neither may open the inside of what it touches.
      const auto seed = [&](const Vec3& from, const Vec3& direction) -> void
      {
        UVec3 voxel;
        if (!voxelOf(from, voxel))
        {
          return;
        }

        VoxelState state = At(voxel.x, voxel.y, voxel.z);
        if (state == VoxelState::Open)
        {
          return;
        }

        if (state == VoxelState::Interior)
        {
          if (!InsideSolid(scene, Centre(voxel.x, voxel.y, voxel.z)))
          {
            m_litSeeds += OpenVoxel(voxel, queue) && Spread(queue, params) ? 1 : 0;
          }
          return;
        }

        std::vector<Vec3> candidates;
        if (glm::dot(direction, direction) > 0.0f)
        {
          for (int step = 1; step <= MaxSeedSteps; ++step)
          {
            candidates.push_back(from + direction * (m_voxelSize * (float) step));
          }
        }
        else
        {
          for (int step = 1; step <= MaxSeedSteps; ++step)
          {
            for (int z = -1; z <= 1; ++z)
            {
              for (int y = -1; y <= 1; ++y)
              {
                for (int x = -1; x <= 1; ++x)
                {
                  if (x != 0 || y != 0 || z != 0)
                  {
                    candidates.push_back(from + Vec3((float) x, (float) y, (float) z) * (m_voxelSize * (float) step));
                  }
                }
              }
            }
          }
        }

        for (const Vec3& candidate : candidates)
        {
          if (!voxelOf(candidate, voxel))
          {
            continue;
          }

          // An open voxel needs no ray: the space it is in is open already, which is the common case for a
          // face out in the street.
          state = At(voxel.x, voxel.y, voxel.z);
          if (state == VoxelState::Open)
          {
            return;
          }

          const Vec3 centre = Centre(voxel.x, voxel.y, voxel.z);
          if (state == VoxelState::Surface || !SegmentIsClear(scene, from, centre, 0.0f) || InsideSolid(scene, centre))
          {
            continue;
          }

          m_litSeeds += OpenVoxel(voxel, queue) && Spread(queue, params) ? 1 : 0;
          return;
        }
      };

      for (const SceneLight& light : scene.lights)
      {
        if (light.kind != LightKind::Directional)
        {
          seed(light.position, Vec3(0.0f));
        }
      }

      // An emissive face lights the side it looks at. Its back is the inside of the mesh it bounds, and a
      // building with lit windows in its texture is still solid inside.
      for (const Triangle& tri : scene.triangles)
      {
        if (tri.material >= scene.materials.size() ||
            glm::all(glm::lessThan(scene.materials[tri.material].emissive, Vec3(MinSeedEmission))))
        {
          continue;
        }

        const Vec3 facing  = FacingOf(tri);
        const float length = glm::length(facing);
        if (length > 0.0f)
        {
          seed(tri.Centroid(), facing / length);
        }
      }

      return params.cancel == nullptr || !params.cancel->load();
    }

    bool ProbeVoxelGrid::IsUniformBlock(const UVec3& block, VoxelState& state) const
    {
      const uint entry = m_table[BlockIndex(block)];
      state            = entry == OpenBlock ? VoxelState::Open : VoxelState::Interior;
      return entry < FirstMixedBlock;
    }

    uint64 ProbeVoxelGrid::MemoryUsage() const
    {
      return (uint64) m_table.size() * sizeof(uint) + (uint64) m_blocks.size() * sizeof(Block);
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

    VoxelState ProbeVoxelGrid::At(uint x, uint y, uint z) const
    {
      const uint entry = m_table[BlockIndex(UVec3(x, y, z) / BlockSize)];
      if (entry < FirstMixedBlock)
      {
        return entry == OpenBlock ? VoxelState::Open : VoxelState::Interior;
      }

      const Block& block = m_blocks[entry - FirstMixedBlock];
      const uint64 bit   = 1ull << ((y % BlockSize) * BlockSize + x % BlockSize);
      if ((block.surface[z % BlockSize] & bit) != 0)
      {
        return VoxelState::Surface;
      }
      return (block.open[z % BlockSize] & bit) != 0 ? VoxelState::Open : VoxelState::Interior;
    }

    ProbeVoxelGrid::PushResult ProbeVoxelGrid::FindPush(const BakeScene& scene, const Vec3& world, float reach) const
    {
      PushResult result;
      const Vec3 local = (world - m_origin) / m_voxelSize;
      if (Empty() || reach <= 0.0f || glm::any(glm::lessThan(local, Vec3(0.0f))) ||
          glm::any(glm::greaterThanEqual(local, Vec3(m_dims))))
      {
        return result;
      }

      // The block of voxels around the probe. It is wider than the reach so that open space which joins
      // around the end of a wall or a post counts as one.
      const int radius      = (int) glm::ceil(reach / m_voxelSize) + PushJoinVoxels;
      const glm::ivec3 cell = glm::ivec3(local);
      const glm::ivec3 lo   = glm::max(cell - radius, glm::ivec3(0));
      const glm::ivec3 hi   = glm::min(cell + radius, glm::ivec3(m_dims) - 1);
      const glm::ivec3 size = hi - lo + 1;
      const auto indexOf    = [&](const glm::ivec3& p)
      { return ((p.z - lo.z) * size.y + p.y - lo.y) * size.x + p.x - lo.x; };

      struct Candidate
      {
        float distance;
        glm::ivec3 voxel;
      };

      std::vector<Candidate> candidates;
      for (int z = lo.z; z <= hi.z; ++z)
      {
        for (int y = lo.y; y <= hi.y; ++y)
        {
          for (int x = lo.x; x <= hi.x; ++x)
          {
            const float distance = glm::distance(Centre(x, y, z), world);
            if (distance <= reach && At(x, y, z) == VoxelState::Open)
            {
              candidates.push_back({distance, glm::ivec3(x, y, z)});
            }
          }
        }
      }

      if (candidates.empty())
      {
        return result;
      }

      // Stable, so probes at equal distances take the same voxel in every bake.
      std::stable_sort(candidates.begin(),
                       candidates.end(),
                       [](const Candidate& a, const Candidate& b) { return a.distance < b.distance; });

      const size_t sightTests = glm::min(candidates.size(), PushSightTests);
      for (size_t i = 0; i < sightTests; ++i)
      {
        // Cast from the open end: a probe lying on a face starts on it and a ray may miss that hit.
        const glm::ivec3& v = candidates[i].voxel;
        const Vec3 centre   = Centre(v.x, v.y, v.z);
        if (SegmentIsClear(scene, centre, world, PushFaceSlack * m_voxelSize))
        {
          result.kind     = PushResult::Kind::SameSide;
          result.position = centre;
          return result;
        }
      }

      // Buried. Walk the open voxels of the block from the nearest candidate; one it does not reach is
      // on another side of the geometry.
      std::vector<uint8> reached((size_t) size.x * size.y * size.z, 0);
      std::vector<glm::ivec3> stack  = {candidates.front().voxel};
      reached[indexOf(stack.back())] = 1;
      while (!stack.empty())
      {
        const glm::ivec3 from = stack.back();
        stack.pop_back();
        for (int face = 0; face < 6; ++face)
        {
          glm::ivec3 to  = from;
          to[face / 2]  += (face & 1) != 0 ? 1 : -1;
          if (glm::any(glm::lessThan(to, lo)) || glm::any(glm::greaterThan(to, hi)) || reached[indexOf(to)] != 0 ||
              At(to.x, to.y, to.z) != VoxelState::Open)
          {
            continue;
          }
          reached[indexOf(to)] = 1;
          stack.push_back(to);
        }
      }

      for (const Candidate& candidate : candidates)
      {
        if (reached[indexOf(candidate.voxel)] == 0)
        {
          return result;
        }
      }

      const glm::ivec3& nearest = candidates.front().voxel;
      result.kind               = PushResult::Kind::Buried;
      result.position           = Centre(nearest.x, nearest.y, nearest.z);
      return result;
    }

    Vec3 ProbeVoxelGrid::Centre(uint x, uint y, uint z) const
    {
      return m_origin + (Vec3((float) x, (float) y, (float) z) + Vec3(0.5f)) * m_voxelSize;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
