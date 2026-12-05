/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeBrickPool.h"

#include "FileManager.h"
#include "Logger.h"
#include "ToolKit.h"
#include "Util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ToolKit
{
  namespace
  {
    constexpr char ProbeBrickPoolMagic[4] = {'P', 'B', 'S', '1'};

    /** A corrupt file must not be able to ask for a multi gigabyte allocation. */
    constexpr size_t MaxPoolTexels        = (size_t) 1 << 27;

    /**
     * Reports a pool file error. The pool is also read and written by tools that run without the
     * engine (ProbeBake --inspect), where the logger does not exist and TK_ERR would take the
     * process down instead of saying what is wrong with the file.
     */
    template <typename... Args>
    void PoolError(const char* format, Args... args)
    {
      if (Main::GetInstance_noexcep() != nullptr)
      {
        TK_ERR(format, args...);
        return;
      }

      std::fprintf(stderr, format, args...);
      std::fputc('\n', stderr);
    }

    template <typename T>
    void WritePod(std::ofstream& stream, const T& value)
    {
      stream.write(reinterpret_cast<const char*>(&value), sizeof(T));
    }

    /**
     * Cursor over the bytes of a `.pbs` file. The file is read whole, because the same bytes have
     * to come out of the resource pak and out of a loose file.
     */
    struct ByteReader
    {
      const ubyte* data = nullptr;
      size_t size       = 0;
      size_t offset     = 0;

      bool Read(void* out, size_t bytes)
      {
        if (data == nullptr || offset + bytes > size)
        {
          return false;
        }

        std::memcpy(out, data + offset, bytes);
        offset += bytes;
        return true;
      }

      template <typename T>
      bool Pod(T& value)
      {
        return Read(&value, sizeof(T));
      }
    };

    /** Packs pool bricks into a cube rounded 3D grid; the last row may stay partly unused. */
    UVec3 PackPoolGrid(size_t brickCount)
    {
      brickCount      = glm::max<size_t>(brickCount, 1);

      const uint side = (uint) std::ceil(std::cbrt((double) brickCount));
      const uint x    = (uint) glm::min<size_t>(brickCount, side);
      const uint y    = (uint) glm::min<size_t>(side, (brickCount + x - 1) / x);
      const uint z    = (uint) ((brickCount + (size_t) x * y - 1) / ((size_t) x * y));

      return UVec3(glm::max(x, 1u), glm::max(y, 1u), glm::max(z, 1u));
    }

    /**
     * Whether a probe at `offset` from the cell's lower corner lies on the side each axis snapped
     * to: at or below the lower probe for 0, at or above the upper one for 1. An axis that did not
     * snap (-1) lets every probe through.
     */
    bool OnSnappedSide(const glm::ivec3& snapSide, const glm::ivec3& offset)
    {
      for (int axis = 0; axis < 3; ++axis)
      {
        if ((snapSide[axis] == 0 && offset[axis] > 0) || (snapSide[axis] == 1 && offset[axis] < 1))
        {
          return false;
        }
      }

      return true;
    }

    size_t BrickIndex(const UVec3& brickGrid, uint x, uint y, uint z)
    {
      return ((size_t) z * brickGrid.y + y) * brickGrid.x + x;
    }

    size_t TexelIndex(const UVec3& poolTextureSize, const glm::ivec3& texel)
    {
      return (((size_t) texel.z * poolTextureSize.y) + (size_t) texel.y) * poolTextureSize.x + (size_t) texel.x;
    }

    void WritePoolTexel(std::vector<uint16>& pool,
                        const UVec3& poolTextureSize,
                        const glm::ivec3& texel,
                        const Vec3& dc,
                        bool coverage,
                        uint16 walls)
    {
      const size_t index = TexelIndex(poolTextureSize, texel) * 4;
      pool[index + 0]    = ProbeHalfFromFloat(dc.x);
      pool[index + 1]    = ProbeHalfFromFloat(dc.y);
      pool[index + 2]    = ProbeHalfFromFloat(dc.z);
      pool[index + 3]    = PackProbeAlpha(coverage, walls);
    }

    void ReadPoolTexel(const std::vector<uint16>& pool,
                       const UVec3& poolTextureSize,
                       const glm::ivec3& texel,
                       Vec3& dc,
                       uint16& alpha)
    {
      const size_t index = TexelIndex(poolTextureSize, texel) * 4;
      dc                 = Vec3(ProbeFloatFromHalf(pool[index + 0]),
                                ProbeFloatFromHalf(pool[index + 1]),
                                ProbeFloatFromHalf(pool[index + 2]));
      alpha              = pool[index + 3];
    }

    /** Origin texel of a slotted brick's L1 slab for one colour channel. */
    glm::ivec3 L1SlabOrigin(const UVec3& l1Grid, size_t slotIndex, uint channel)
    {
      const size_t slab = slotIndex * ProbeBrickPool::L1Channels + channel;
      return glm::ivec3((int) (slab % l1Grid.x),
                        (int) ((slab / l1Grid.x) % l1Grid.y),
                        (int) (slab / ((size_t) l1Grid.x * l1Grid.y))) *
             (int) ProbeBrickPool::SlabSize;
    }

    /**
     * What a probe's L1 does to its DC term for a surface facing `normal`, per channel:
     * 1 + 2 * dot(s, n), with `slabTexel` the probe's texel inside its slab (border included).
     */
    Vec3 ProbeL1Factor(const ProbeBrickPool& pool,
                       size_t slotIndex,
                       const glm::ivec3& slabTexel,
                       const Vec3& normal,
                       float strength)
    {
      if (strength <= 0.0f)
      {
        return Vec3(1.0f);
      }

      const UVec3 size = pool.L1TextureSize();
      Vec3 factor(1.0f);
      for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
      {
        const glm::ivec3 texel = L1SlabOrigin(pool.l1Grid, slotIndex, channel) + slabTexel;
        const size_t index     = TexelIndex(size, texel) * 4;
        const Vec3 ratio(DecodeProbeL1(pool.l1[index + 0]),
                         DecodeProbeL1(pool.l1[index + 1]),
                         DecodeProbeL1(pool.l1[index + 2]));
        factor[channel] = 1.0f + 2.0f * strength * glm::dot(ratio, normal);
      }

      return factor;
    }

    /** LevelSplit to the power `exponent`: the cells of a level along one axis of a base brick. */
    uint LevelScale(uint exponent)
    {
      uint scale = 1;
      for (uint i = 0; i < exponent; ++i)
      {
        scale *= ProbeBrickPool::LevelSplit;
      }

      return scale;
    }

    /** Origin texel of a slot's slab in a pool texture packed as `grid` slabs. */
    glm::ivec3 SlabOrigin(const UVec3& grid, size_t slotIndex)
    {
      return glm::ivec3((int) (slotIndex % grid.x),
                        (int) ((slotIndex / grid.x) % grid.y),
                        (int) (slotIndex / ((size_t) grid.x * grid.y))) *
             (int) ProbeBrickPool::SlabSize;
    }

    /**
     * Copies a slab between two textures of `channels` components per texel. `texel` maps a slab
     * texel to its index in the source; the destination is the slab at `dstOrigin` of `dstSize`.
     */
    template <typename T, typename SourceIndex>
    void CopySlab(const std::vector<T>& src,
                  SourceIndex sourceIndex,
                  std::vector<T>& dst,
                  const UVec3& dstSize,
                  const glm::ivec3& dstOrigin)
    {
      constexpr int Channels = 4;
      const int slab         = (int) ProbeBrickPool::SlabSize;
      for (int z = 0; z < slab; ++z)
      {
        for (int y = 0; y < slab; ++y)
        {
          for (int x = 0; x < slab; ++x)
          {
            const size_t from = sourceIndex(glm::ivec3(x, y, z)) * Channels;
            const size_t to   = TexelIndex(dstSize, dstOrigin + glm::ivec3(x, y, z)) * Channels;
            for (int c = 0; c < Channels; ++c)
            {
              dst[to + c] = src[from + c];
            }
          }
        }
      }
    }

    /**
     * Which slab and level answer a point, given the base brick the lookup picked. Mirrors the
     * shader: a base brick that is not refined is its own slab at level 0; a refined one is looked up
     * in its sub table at the cell the point falls in. A brick reached through the corner fallback is
     * read at level 0, since the point is outside it.
     *
     * @param baseBricks The point in base brick units: clamped uvw * probeGrid / BrickProbes.
     * @param slot In: the base table's slot + 1. Out: the answering slab's slot + 1.
     * @param brick In: the base brick. Out: the answering brick on its level's lattice.
     */
    uint ResolveProbeLevel(const ProbeBrickPool& pool,
                           const Vec3& baseBricks,
                           bool viaCorner,
                           uint& slot,
                           glm::ivec3& brick)
    {
      if (pool.refinedOf.empty() || viaCorner)
      {
        return 0;
      }

      const size_t index = BrickIndex(pool.brickGrid, (uint) brick.x, (uint) brick.y, (uint) brick.z);
      const uint code    = index < pool.refinedOf.size() ? pool.refinedOf[index] : 0u;
      if (code == 0)
      {
        return 0;
      }

      const uint depth  = code & 3u;
      const size_t base = (size_t) (code >> 2) + 1;
      const int n       = (int) LevelScale(depth);

      const Vec3 t      = (baseBricks - Vec3(brick)) * (float) n;
      const glm::ivec3 cell =
          glm::clamp(glm::ivec3((int) std::floor(t.x), (int) std::floor(t.y), (int) std::floor(t.z)),
                     glm::ivec3(0),
                     glm::ivec3(n - 1));
      const size_t entryIndex = base + ((size_t) cell.z * n + cell.y) * n + cell.x;
      if (entryIndex >= pool.refinedTable.size())
      {
        return 0;
      }

      const uint entry = pool.refinedTable[entryIndex];
      const uint level = entry & 3u;
      slot             = entry >> 2;
      if (level > 0)
      {
        const int scale = (int) LevelScale(level);
        brick           = brick * scale + cell / (n / scale);
      }

      return level;
    }

    /** Mirror of GLSL smoothstep. */
    float SmoothStep(float edge0, float edge1, float x)
    {
      const float t = glm::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
      return t * t * (3.0f - 2.0f * t);
    }
  } // namespace

  UVec3 PackProbeBrickPoolGrid(size_t brickCount) { return PackPoolGrid(brickCount); }

  size_t ProbeBrickPoolBytes(size_t slottedBricks)
  {
    if (slottedBricks == 0)
    {
      return 0;
    }

    const UVec3 grid        = PackPoolGrid(slottedBricks);
    const UVec3 l1Grid      = PackPoolGrid(slottedBricks * ProbeBrickPool::L1Channels);
    const size_t slabTexels = (size_t) ProbeBrickPool::SlabSize * ProbeBrickPool::SlabSize * ProbeBrickPool::SlabSize;
    const size_t texels     = (size_t) grid.x * grid.y * grid.z * slabTexels;
    const size_t l1Texels   = (size_t) l1Grid.x * l1Grid.y * l1Grid.z * slabTexels;
    return texels * 4 * sizeof(uint16) + l1Texels * 4;
  }

  size_t ProbeBrickPoolBricksWithin(size_t budgetBytes)
  {
    // The packing makes the bytes a step function of the count, so the count is walked up rather
    // than divided out: a division by the bytes of one brick lands past the budget whenever the
    // next brick opens a new row of the pool texture.
    size_t bricks = 0;
    while (ProbeBrickPoolBytes(bricks + 1) <= budgetBytes)
    {
      ++bricks;
    }
    return bricks;
  }

  UVec3 ProbeLatticeFor(const Vec3& size, float spacing)
  {
    const uint brickProbes = ProbeBrickPool::BrickProbes;
    spacing                = glm::max(spacing, 1.0e-4f);

    UVec3 resolution;
    for (int axis = 0; axis < 3; ++axis)
    {
      // Enough cells to cover the box at exactly this spacing. The small tolerance keeps a box that
      // is already a whole number of cells (the lattice a previous bake grew it to) from gaining a
      // cell to float rounding.
      const double cells = std::ceil((double) glm::max(size[axis], 0.0f) / (double) spacing - 1.0e-3);
      const uint probes  = (uint) glm::max(cells, 1.0);
      resolution[axis]   = ((probes + brickProbes - 1) / brickProbes) * brickProbes;
    }

    return resolution;
  }

  uint16 ProbeHalfFromFloat(float value)
  {
    uint bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));

    const uint sign     = (bits >> 16) & 0x8000u;
    const uint exponent = (bits >> 23) & 0xffu;
    const uint mantissa = bits & 0x7fffffu;

    if (exponent == 0xffu)
    {
      // Inf stays inf, a NaN keeps enough of its mantissa to stay a NaN.
      return (uint16) (sign | 0x7c00u | (mantissa != 0 ? 0x200u : 0u));
    }

    const int halfExponent = (int) exponent - 127 + 15;
    if (halfExponent >= 31)
    {
      return (uint16) (sign | 0x7c00u);
    }

    if (halfExponent <= 0)
    {
      // Subnormal half, or a float small enough to round to zero.
      if (halfExponent < -10)
      {
        return (uint16) sign;
      }

      const uint shifted   = (mantissa | 0x800000u) >> (uint) (1 - halfExponent);
      uint half            = sign | (shifted >> 13);
      const uint remainder = shifted & 0x1fffu;
      if (remainder > 0x1000u || (remainder == 0x1000u && (half & 1u) != 0))
      {
        ++half;
      }
      return (uint16) half;
    }

    uint half            = sign | ((uint) halfExponent << 10) | (mantissa >> 13);
    const uint remainder = mantissa & 0x1fffu;
    if (remainder > 0x1000u || (remainder == 0x1000u && (half & 1u) != 0))
    {
      ++half;
    }

    return (uint16) half;
  }

  float ProbeFloatFromHalf(uint16 value)
  {
    const uint sign = (uint) (value & 0x8000u) << 16;
    uint exponent   = (uint) (value >> 10) & 0x1fu;
    uint mantissa   = (uint) value & 0x3ffu;
    uint bits       = 0;

    if (exponent == 0)
    {
      if (mantissa == 0)
      {
        bits = sign;
      }
      else
      {
        // Normalise the subnormal into a float with an implicit leading one.
        exponent = 127 - 15 + 1;
        while ((mantissa & 0x400u) == 0)
        {
          mantissa <<= 1;
          --exponent;
        }

        mantissa &= 0x3ffu;
        bits      = sign | (exponent << 23) | (mantissa << 13);
      }
    }
    else if (exponent == 31)
    {
      bits = sign | 0x7f800000u | (mantissa << 13);
    }
    else
    {
      bits = sign | ((exponent - 15 + 127) << 23) | (mantissa << 13);
    }

    float result = 0.0f;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
  }

  uint ProbeWallFieldFromFraction(float fraction)
  {
    if (!(fraction < 1.0f))
    {
      return 0;
    }

    const int slice = (int) std::floor(glm::max(fraction, 0.0f) * (float) ProbeWallSteps);
    return 1u + (uint) glm::clamp(slice, 0, (int) ProbeWallSteps - 1);
  }

  float ProbeWallFraction(uint field) { return ((float) field - 0.5f) / (float) ProbeWallSteps; }

  uint16 PackProbeWalls(uint x, uint y, uint z)
  {
    return (uint16) ((glm::min(x, 31u)) | (glm::min(y, 31u) << 5) | (glm::min(z, 31u) << 10));
  }

  uint ProbeWallField(uint16 walls, int axis) { return ((uint) walls >> (5 * axis)) & 31u; }

  uint16 PackProbeAlpha(bool coverage, uint16 walls)
  {
    const uint number = glm::min(ProbeWallField(walls, 0), ProbeWallSteps) +
                        31u * glm::min(ProbeWallField(walls, 1), ProbeWallSteps) +
                        961u * glm::min(ProbeWallField(walls, 2), ProbeWallSteps);

    // Exponent 1 + number / 1024 stays within 1..30 for the 31^3 combinations: a normal number.
    const uint bits   = ((1u + number / 1024u) << 10) | (number % 1024u);
    return (uint16) (coverage ? bits : (bits | 0x8000u));
  }

  ubyte EncodeProbeL1(float ratio)
  {
    const float clamped = glm::clamp(ratio, -1.0f, 1.0f);
    return (ubyte) (128 + (int) std::lround(clamped * 127.0f));
  }

  float DecodeProbeL1(ubyte value) { return ((float) value - 128.0f) / 127.0f; }

  bool ProbeAlphaCovered(uint16 alpha) { return (alpha & 0x8000u) == 0 && (alpha & 0x7fffu) != 0; }

  bool UnpackProbeAlpha(uint16 alpha, uint16& walls)
  {
    const uint bits = (uint) alpha & 0x7fffu;
    if (bits == 0)
    {
      walls = 0;
      return false;
    }

    const uint number = ((bits >> 10) - 1u) * 1024u + (bits & 1023u);
    walls             = PackProbeWalls(number % 31u, (number / 31u) % 31u, number / 961u);
    return ProbeAlphaCovered(alpha);
  }

  bool ReadProbeBrickPoolProbe(const ProbeBrickPool& pool, const UVec3& probe, Vec3& dc, bool& coverage, uint16& walls)
  {
    dc       = Vec3(0.0f);
    coverage = false;
    walls    = 0;

    if (probe.x >= pool.probeGrid.x || probe.y >= pool.probeGrid.y || probe.z >= pool.probeGrid.z)
    {
      return false;
    }

    const glm::ivec3 brick = glm::ivec3(probe) / glm::ivec3((int) ProbeBrickPool::BrickProbes);
    if (brick.x >= (int) pool.brickGrid.x || brick.y >= (int) pool.brickGrid.y || brick.z >= (int) pool.brickGrid.z)
    {
      return false;
    }

    const size_t brickIndex = BrickIndex(pool.brickGrid, (uint) brick.x, (uint) brick.y, (uint) brick.z);
    if (brickIndex >= pool.indirection.size())
    {
      return false;
    }

    const uint slot = pool.indirection[brickIndex];
    if (slot == ProbeBrickPool::SlotNone)
    {
      return false;
    }

    const size_t slotIndex  = (size_t) slot - 1;
    const size_t poolBricks = (size_t) pool.poolGrid.x * pool.poolGrid.y * pool.poolGrid.z;
    if (slotIndex >= poolBricks)
    {
      return false;
    }

    const glm::ivec3 local = glm::ivec3(probe) - brick * (int) ProbeBrickPool::BrickProbes;
    const glm::ivec3 poolBrick((int) (slotIndex % pool.poolGrid.x),
                               (int) ((slotIndex / pool.poolGrid.x) % pool.poolGrid.y),
                               (int) (slotIndex / ((size_t) pool.poolGrid.x * pool.poolGrid.y)));
    const glm::ivec3 texel = poolBrick * (int) ProbeBrickPool::SlabSize + local + (int) ProbeBrickPool::BrickBorder;

    uint16 alpha           = 0;
    ReadPoolTexel(pool.pool, pool.PoolTextureSize(), texel, dc, alpha);
    coverage = UnpackProbeAlpha(alpha, walls);
    return true;
  }

  size_t ProbeBrickPool::UsedSlotCount() const
  {
    size_t highest = 0;
    for (uint slot : indirection)
    {
      highest = glm::max(highest, (size_t) slot);
    }

    for (uint entry : refinedTable)
    {
      highest = glm::max(highest, (size_t) (entry >> 2));
    }

    return highest;
  }

  bool PackProbeIndirection(const ProbeBrickPool& pool, std::vector<float>& values, UVec3& size)
  {
    const size_t bricks              = pool.indirection.size();
    const size_t count               = bricks + pool.refinedTable.size();

    // Every value is an index or a slot times four plus two bits; a float holds integers exactly
    // up to 2^24.
    constexpr size_t ExactFloatLimit = (size_t) 1 << 24;
    if ((count + 1) * 4 >= ExactFloatLimit || (pool.UsedSlotCount() + 1) * 4 >= ExactFloatLimit)
    {
      return false;
    }

    const uint side = (uint) glm::max(1.0, std::ceil(std::cbrt((double) glm::max<size_t>(count, 1))));
    size = UVec3(side, side, (uint) ((glm::max<size_t>(count, 1) + (size_t) side * side - 1) / ((size_t) side * side)));
    values.assign((size_t) size.x * size.y * size.z, 0.0f);

    const bool refined = pool.refinedOf.size() == bricks;
    for (size_t index = 0; index < bricks; ++index)
    {
      const uint code = refined ? pool.refinedOf[index] : 0u;
      values[index] = code != 0 ? (float) ((size_t) code + bricks * 4) : (float) ((size_t) pool.indirection[index] * 4);
    }

    for (size_t index = 0; index < pool.refinedTable.size(); ++index)
    {
      values[bricks + index] = (float) pool.refinedTable[index];
    }

    return true;
  }

  bool ReadProbeBrickPoolTexels(const ProbeBrickPool& pool,
                                const glm::ivec3& probe,
                                uint16 texel[4],
                                ubyte l1[ProbeBrickPool::L1Channels][4])
  {
    for (int c = 0; c < 4; ++c)
    {
      texel[c] = 0;
      for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
      {
        l1[channel][c] = 128;
      }
    }

    if (pool.Empty())
    {
      return false;
    }

    const glm::ivec3 clamped = glm::clamp(probe, glm::ivec3(0), glm::ivec3(pool.probeGrid) - 1);
    const glm::ivec3 brick   = clamped / (int) ProbeBrickPool::BrickProbes;
    const size_t brickIndex  = BrickIndex(pool.brickGrid, (uint) brick.x, (uint) brick.y, (uint) brick.z);
    const uint slot          = brickIndex < pool.indirection.size() ? pool.indirection[brickIndex] : 0u;
    if (slot == ProbeBrickPool::SlotNone)
    {
      return false;
    }

    const size_t slotIndex  = (size_t) slot - 1;
    const glm::ivec3 inSlab = clamped - brick * (int) ProbeBrickPool::BrickProbes + (int) ProbeBrickPool::BrickBorder;

    const size_t index      = TexelIndex(pool.PoolTextureSize(), SlabOrigin(pool.poolGrid, slotIndex) + inSlab) * 4;
    for (int c = 0; c < 4; ++c)
    {
      texel[c] = pool.pool[index + c];
    }

    for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
    {
      const size_t l1Index =
          TexelIndex(pool.L1TextureSize(), L1SlabOrigin(pool.l1Grid, slotIndex, channel) + inSlab) * 4;
      for (int c = 0; c < 4; ++c)
      {
        l1[channel][c] = pool.l1[l1Index + c];
      }
    }

    return true;
  }

  std::vector<ProbeLevelBrickRef> ListProbeLevelBricks(const ProbeBrickPool& pool)
  {
    std::vector<ProbeLevelBrickRef> bricks;
    if (pool.refinedOf.size() != pool.BrickCount())
    {
      return bricks;
    }

    std::vector<bool> seen(pool.UsedSlotCount() + 1, false);
    for (uint bz = 0; bz < pool.brickGrid.z; ++bz)
    {
      for (uint by = 0; by < pool.brickGrid.y; ++by)
      {
        for (uint bx = 0; bx < pool.brickGrid.x; ++bx)
        {
          const uint code = pool.refinedOf[BrickIndex(pool.brickGrid, bx, by, bz)];
          if (code == 0)
          {
            continue;
          }

          const uint depth   = code & 3u;
          const size_t table = (size_t) (code >> 2) + 1;
          const uint n       = LevelScale(depth);
          for (uint z = 0; z < n; ++z)
          {
            for (uint y = 0; y < n; ++y)
            {
              for (uint x = 0; x < n; ++x)
              {
                const size_t index = table + ((size_t) z * n + y) * n + x;
                if (index >= pool.refinedTable.size())
                {
                  continue;
                }

                const uint entry = pool.refinedTable[index];
                const uint level = entry & 3u;
                const uint slot  = entry >> 2;
                if (level == 0 || slot >= seen.size() || seen[slot])
                {
                  continue;
                }

                seen[slot]       = true;
                const uint scale = LevelScale(level);
                ProbeLevelBrickRef brick;
                brick.slot  = slot;
                brick.level = level;
                brick.brick = UVec3(bx, by, bz) * scale + UVec3(x, y, z) / (n / scale);
                bricks.push_back(brick);
              }
            }
          }
        }
      }
    }

    return bricks;
  }

  bool ReadProbeBrickPoolSlab(const ProbeBrickPool& pool,
                              uint slot,
                              const UVec3& local,
                              Vec3& dc,
                              bool& coverage,
                              uint16& walls)
  {
    dc                      = Vec3(0.0f);
    coverage                = false;
    walls                   = 0;

    const size_t poolBricks = (size_t) pool.poolGrid.x * pool.poolGrid.y * pool.poolGrid.z;
    if (slot == ProbeBrickPool::SlotNone || (size_t) slot > poolBricks ||
        glm::any(glm::greaterThanEqual(local, UVec3(ProbeBrickPool::BrickProbes))))
    {
      return false;
    }

    const glm::ivec3 texel =
        SlabOrigin(pool.poolGrid, (size_t) slot - 1) + glm::ivec3(local) + (int) ProbeBrickPool::BrickBorder;
    uint16 alpha = 0;
    ReadPoolTexel(pool.pool, pool.PoolTextureSize(), texel, dc, alpha);
    coverage = UnpackProbeAlpha(alpha, walls);
    return true;
  }

  bool AddProbeBrickLevels(ProbeBrickPool& pool, const std::vector<ProbeLevelBrick>& bricks, String& error)
  {
    error.clear();
    if (bricks.empty())
    {
      return true;
    }

    if (pool.Empty() || pool.indirection.size() != pool.BrickCount())
    {
      error = "The base pool is empty.";
      return false;
    }

    if (!pool.refinedOf.empty())
    {
      error = "The pool already holds levels.";
      return false;
    }

    constexpr size_t SlabTexels =
        (size_t) ProbeBrickPool::SlabSize * ProbeBrickPool::SlabSize * ProbeBrickPool::SlabSize;

    // Where every brick goes, and the depth of every base brick's sub table.
    std::vector<uint> depthOf(pool.BrickCount(), 0);
    std::vector<size_t> baseOf(bricks.size(), 0);
    for (size_t index = 0; index < bricks.size(); ++index)
    {
      const ProbeLevelBrick& brick = bricks[index];
      if (brick.level < 1 || brick.level > ProbeBrickPool::MaxLevels)
      {
        error = Format("A brick is at level %u; levels run from 1 to %u.", brick.level, ProbeBrickPool::MaxLevels);
        return false;
      }

      if (brick.texels.size() != SlabTexels * 4 || brick.l1.size() != SlabTexels * 4 * ProbeBrickPool::L1Channels)
      {
        error = "A brick's slab has the wrong size.";
        return false;
      }

      const uint scale = LevelScale(brick.level);
      if (glm::any(glm::greaterThanEqual(brick.brick, pool.brickGrid * scale)))
      {
        error = Format("A level %u brick at %u %u %u is outside the volume.",
                       brick.level,
                       brick.brick.x,
                       brick.brick.y,
                       brick.brick.z);
        return false;
      }

      const UVec3 parent = brick.brick / scale;
      baseOf[index]      = BrickIndex(pool.brickGrid, parent.x, parent.y, parent.z);
      if (pool.indirection[baseOf[index]] == ProbeBrickPool::SlotNone)
      {
        error = Format("A level %u brick at %u %u %u has no base brick.",
                       brick.level,
                       brick.brick.x,
                       brick.brick.y,
                       brick.brick.z);
        return false;
      }

      depthOf[baseOf[index]] = glm::max(depthOf[baseOf[index]], brick.level);
    }

    // The pool and L1 textures repacked for the new slot count; base slots keep their numbers.
    const size_t baseSlots = pool.UsedSlotCount();
    const size_t slots     = baseSlots + bricks.size();
    const UVec3 poolGrid   = PackPoolGrid(slots);
    const UVec3 l1Grid     = PackPoolGrid(slots * ProbeBrickPool::L1Channels);
    const UVec3 poolSize   = poolGrid * ProbeBrickPool::SlabSize;
    const UVec3 l1Size     = l1Grid * ProbeBrickPool::SlabSize;

    std::vector<uint16> newPool((size_t) poolSize.x * poolSize.y * poolSize.z * 4, 0);
    std::vector<ubyte> newL1((size_t) l1Size.x * l1Size.y * l1Size.z * 4, 128);

    const UVec3 oldPoolSize = pool.PoolTextureSize();
    const UVec3 oldL1Size   = pool.L1TextureSize();
    for (size_t slot = 0; slot < baseSlots; ++slot)
    {
      const glm::ivec3 from = SlabOrigin(pool.poolGrid, slot);
      CopySlab(
          pool.pool,
          [&](const glm::ivec3& t) { return TexelIndex(oldPoolSize, from + t); },
          newPool,
          poolSize,
          SlabOrigin(poolGrid, slot));

      for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
      {
        const glm::ivec3 l1From = L1SlabOrigin(pool.l1Grid, slot, channel);
        CopySlab(
            pool.l1,
            [&](const glm::ivec3& t) { return TexelIndex(oldL1Size, l1From + t); },
            newL1,
            l1Size,
            L1SlabOrigin(l1Grid, slot, channel));
      }
    }

    const auto slabIndex = [](const glm::ivec3& t)
    {
      const size_t side = ProbeBrickPool::SlabSize;
      return ((size_t) t.z * side + (size_t) t.y) * side + (size_t) t.x;
    };

    for (size_t index = 0; index < bricks.size(); ++index)
    {
      const size_t slot = baseSlots + index;
      CopySlab(bricks[index].texels, slabIndex, newPool, poolSize, SlabOrigin(poolGrid, slot));
      for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
      {
        const size_t channelOffset = SlabTexels * channel;
        CopySlab(
            bricks[index].l1,
            [&](const glm::ivec3& t) { return channelOffset + slabIndex(t); },
            newL1,
            l1Size,
            L1SlabOrigin(l1Grid, slot, channel));
      }
    }

    // The sub tables: every cell starts at the base brick's own slab, then each level writes its
    // bricks over the cells they cover, coarse first, so a cell ends up at the finest brick.
    pool.refinedOf.assign(pool.BrickCount(), 0);
    pool.refinedTable.clear();
    for (size_t base = 0; base < depthOf.size(); ++base)
    {
      if (depthOf[base] == 0)
      {
        continue;
      }

      const size_t n       = LevelScale(depthOf[base]);
      const uint header    = pool.indirection[base] * 4;
      pool.refinedOf[base] = (uint) (pool.refinedTable.size() * 4 + depthOf[base]);
      pool.refinedTable.push_back(header);
      pool.refinedTable.insert(pool.refinedTable.end(), n * n * n, header);
    }

    std::vector<size_t> order(bricks.size());
    for (size_t index = 0; index < order.size(); ++index)
    {
      order[index] = index;
    }

    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return bricks[a].level < bricks[b].level; });

    uint levelCount = 0;
    for (size_t index : order)
    {
      const ProbeLevelBrick& brick = bricks[index];
      const size_t base            = baseOf[index];
      const uint depth             = depthOf[base];
      const uint scale             = LevelScale(brick.level);
      const uint n                 = LevelScale(depth);
      const uint cells             = n / scale;
      const UVec3 local            = brick.brick - (brick.brick / scale) * scale;
      const size_t table           = (size_t) (pool.refinedOf[base] >> 2) + 1;
      const uint entry             = (uint) ((baseSlots + index + 1) * 4 + brick.level);

      for (uint z = local.z * cells; z < (local.z + 1) * cells; ++z)
      {
        for (uint y = local.y * cells; y < (local.y + 1) * cells; ++y)
        {
          for (uint x = local.x * cells; x < (local.x + 1) * cells; ++x)
          {
            pool.refinedTable[table + ((size_t) z * n + y) * n + x] = entry;
          }
        }
      }

      levelCount = glm::max(levelCount, brick.level);
    }

    pool.poolGrid   = poolGrid;
    pool.l1Grid     = l1Grid;
    pool.pool       = std::move(newPool);
    pool.l1         = std::move(newL1);
    pool.levelCount = levelCount;
    return true;
  }

  size_t ProbeBrickPool::SlottedBrickCount() const
  {
    size_t count = 0;
    for (uint slot : indirection)
    {
      count += slot != SlotNone ? 1 : 0;
    }

    return count;
  }

  namespace
  {
    /**
     * Whether a probe earns its brick a pool slot.
     *
     * When the bake recorded which probes stand near a surface, that is the rule: a surface in the
     * brick samples it, whether the probe was then traced or dropped for being inside the geometry.
     * Leaving such a brick out because none of its probes ended up traced - a building's corner whose
     * probes are all in the wall or pushed out as buried - sent every pixel whose nearest probe is in
     * it to the sky. The surface mask is known before anything is traced, which is what lets the bake
     * hold its memory budget up front, and a probe walled off far out in open air does not add a
     * brick of zeros.
     *
     * Without that mask, a traced probe or one dropped against geometry (the blocked mask) decides.
     */
    bool ProbeNeedsSlot(const ProbeVolumeData& data, size_t probe)
    {
      if (data.valid[probe] != 0)
      {
        return true;
      }

      if (data.surface.size() == data.valid.size())
      {
        return data.surface[probe] != 0;
      }

      return data.blocked.size() == data.valid.size() && data.blocked[probe] != 0;
    }
  } // namespace

  size_t CountEmptyProbeBricks(const ProbeVolumeData& data)
  {
    const UVec3 resolution  = data.resolution;
    const size_t probeCount = data.ProbeCount();

    if (resolution.x == 0 || resolution.y == 0 || resolution.z == 0 ||
        resolution.x % ProbeBrickPool::BrickProbes != 0 || resolution.y % ProbeBrickPool::BrickProbes != 0 ||
        resolution.z % ProbeBrickPool::BrickProbes != 0 || data.valid.size() != probeCount)
    {
      return 0;
    }

    const UVec3 brickGrid = resolution / ProbeBrickPool::BrickProbes;
    size_t empty          = 0;

    for (uint bz = 0; bz < brickGrid.z; ++bz)
    {
      for (uint by = 0; by < brickGrid.y; ++by)
      {
        for (uint bx = 0; bx < brickGrid.x; ++bx)
        {
          bool traced = false;
          for (uint pz = 0; pz < ProbeBrickPool::BrickProbes && !traced; ++pz)
          {
            for (uint py = 0; py < ProbeBrickPool::BrickProbes && !traced; ++py)
            {
              for (uint px = 0; px < ProbeBrickPool::BrickProbes && !traced; ++px)
              {
                const uint x   = bx * ProbeBrickPool::BrickProbes + px;
                const uint y   = by * ProbeBrickPool::BrickProbes + py;
                const uint z   = bz * ProbeBrickPool::BrickProbes + pz;
                const size_t p = ((size_t) z * resolution.y + y) * resolution.x + x;
                traced         = ProbeNeedsSlot(data, p);
              }
            }
          }

          empty += traced ? 0 : 1;
        }
      }
    }

    return empty;
  }

  bool BuildProbeBrickPool(const ProbeVolumeData& data,
                           const std::vector<uint16>& walls,
                           ProbeBrickPool& out,
                           String& error)
  {
    out = ProbeBrickPool {};
    error.clear();

    const UVec3 resolution = data.resolution;
    if (resolution.x == 0 || resolution.y == 0 || resolution.z == 0)
    {
      error = "The bake has an empty probe grid.";
      return false;
    }

    const uint brickProbes = ProbeBrickPool::BrickProbes;
    if (resolution.x % brickProbes != 0 || resolution.y % brickProbes != 0 || resolution.z % brickProbes != 0)
    {
      error = Format("The %ux%ux%u probe grid does not divide into %u probe bricks.",
                     resolution.x,
                     resolution.y,
                     resolution.z,
                     brickProbes);
      return false;
    }

    const Vec3 boxSize = data.boxMax - data.boxMin;
    if (glm::any(glm::lessThanEqual(boxSize, Vec3(0.0f))))
    {
      error = "The bake has an empty volume box.";
      return false;
    }

    const size_t probeCount = data.ProbeCount();
    const size_t stride     = (size_t) data.CoefficientCount() * 3;
    if (data.coefficients.size() != probeCount * stride || data.valid.size() != probeCount)
    {
      error = "The bake grid and its validity mask disagree on the probe count.";
      return false;
    }

    const bool blockedKnown = data.blocked.size() == probeCount;

    out.transform           = data.transform;
    out.boxMin              = data.boxMin;
    out.boxMax              = data.boxMax;
    out.probeGrid           = resolution;
    out.brickGrid           = resolution / brickProbes;

    const size_t brickCount = out.BrickCount();
    out.indirection.assign(brickCount, ProbeBrickPool::SlotNone);

    // A slot is spent on a brick only when the bake measured a probe in it or dropped one against
    // geometry (ProbeNeedsSlot). A brick whose probes were all filled from a neighbour across open
    // air carries light that another brick already owns; its values still reach the neighbouring
    // slabs through their borders, so no seam opens, but the brick itself costs no VRAM.
    uint nextSlot = 1;
    for (uint bz = 0; bz < out.brickGrid.z; ++bz)
    {
      for (uint by = 0; by < out.brickGrid.y; ++by)
      {
        for (uint bx = 0; bx < out.brickGrid.x; ++bx)
        {
          bool traced = false;
          for (uint pz = 0; pz < brickProbes && !traced; ++pz)
          {
            for (uint py = 0; py < brickProbes && !traced; ++py)
            {
              for (uint px = 0; px < brickProbes && !traced; ++px)
              {
                const uint x   = bx * brickProbes + px;
                const uint y   = by * brickProbes + py;
                const uint z   = bz * brickProbes + pz;
                const size_t p = ((size_t) z * resolution.y + y) * resolution.x + x;
                traced         = ProbeNeedsSlot(data, p);
              }
            }
          }

          if (traced)
          {
            out.indirection[BrickIndex(out.brickGrid, bx, by, bz)] = nextSlot++;
          }
        }
      }
    }

    const size_t slotted = (size_t) nextSlot - 1;
    out.poolGrid         = PackProbeBrickPoolGrid(slotted);
    out.pool.assign(out.PoolTexels() * 4, 0);
    out.l1Grid = PackProbeBrickPoolGrid(slotted * ProbeBrickPool::L1Channels);
    out.l1.assign(out.L1Texels() * 4, 128);
    const UVec3 l1TextureSize   = out.L1TextureSize();
    const bool hasL1            = data.CoefficientCount() >= 4;

    const UVec3 poolTextureSize = out.PoolTextureSize();
    const glm::ivec3 probeGrid((int) resolution.x, (int) resolution.y, (int) resolution.z);
    const bool hasWalls = walls.size() == probeCount;

    for (uint bz = 0; bz < out.brickGrid.z; ++bz)
    {
      for (uint by = 0; by < out.brickGrid.y; ++by)
      {
        for (uint bx = 0; bx < out.brickGrid.x; ++bx)
        {
          const size_t brickIndex = BrickIndex(out.brickGrid, bx, by, bz);
          const uint slot         = out.indirection[brickIndex];
          if (slot == ProbeBrickPool::SlotNone)
          {
            continue;
          }

          const size_t slotIndex = (size_t) slot - 1;
          const glm::ivec3 poolBrick((int) (slotIndex % out.poolGrid.x),
                                     (int) ((slotIndex / out.poolGrid.x) % out.poolGrid.y),
                                     (int) (slotIndex / ((size_t) out.poolGrid.x * out.poolGrid.y)));
          const glm::ivec3 origin = poolBrick * (int) ProbeBrickPool::SlabSize;

          // The border is the neighbouring brick's real edge probe, clamped to the volume edge so
          // a boundary slab repeats its own edge. -1..SlabSize-2 walks the slab, and the offset
          // back into the grid is what makes the border belong to the neighbour.
          for (uint sz = 0; sz < ProbeBrickPool::SlabSize; ++sz)
          {
            for (uint sy = 0; sy < ProbeBrickPool::SlabSize; ++sy)
            {
              for (uint sx = 0; sx < ProbeBrickPool::SlabSize; ++sx)
              {
                const glm::ivec3 slabProbe = glm::ivec3((int) (bx * brickProbes + sx),
                                                        (int) (by * brickProbes + sy),
                                                        (int) (bz * brickProbes + sz)) -
                                             glm::ivec3((int) ProbeBrickPool::BrickBorder);
                const glm::ivec3 clamped   = glm::clamp(slabProbe, glm::ivec3(0), probeGrid - glm::ivec3(1));

                const size_t probe =
                    ((size_t) clamped.z * resolution.y + (uint) clamped.y) * resolution.x + (uint) clamped.x;

                const Vec3 dc(data.coefficients[probe * stride + 0],
                              data.coefficients[probe * stride + 1],
                              data.coefficients[probe * stride + 2]);

                const bool coverage     = !blockedKnown || data.blocked[probe] == 0;
                const uint16 probeWalls = hasWalls ? walls[probe] : (uint16) 0;

                const glm::ivec3 texel  = origin + glm::ivec3((int) sx, (int) sy, (int) sz);
                WritePoolTexel(out.pool, poolTextureSize, texel, dc, coverage, probeWalls);

                // L1 over DC per channel, in the basis order y, z, x stored as x, y, z. A probe with
                // no light keeps the neutral 128 the texture was cleared to.
                for (uint channel = 0; channel < ProbeBrickPool::L1Channels && hasL1; ++channel)
                {
                  const float* row = &data.coefficients[probe * stride + channel];
                  const float c0   = row[0];
                  if (!(c0 > 1.0e-8f))
                  {
                    continue;
                  }

                  const float scale = 1.0f / (c0 * ProbeL1RatioMax);
                  const glm::ivec3 l1Texel =
                      L1SlabOrigin(out.l1Grid, slotIndex, channel) + glm::ivec3((int) sx, (int) sy, (int) sz);
                  const size_t index = TexelIndex(l1TextureSize, l1Texel) * 4;
                  out.l1[index + 0]  = EncodeProbeL1(row[3 * 3] * scale);
                  out.l1[index + 1]  = EncodeProbeL1(row[1 * 3] * scale);
                  out.l1[index + 2]  = EncodeProbeL1(row[2 * 3] * scale);
                }
              }
            }
          }
        }
      }
    }

    return true;
  }

  bool SaveProbeBrickPool(const String& path, const ProbeBrickPool& pool)
  {
    if (pool.probeGrid.x == 0 || pool.brickGrid.x == 0 || pool.PoolTexels() == 0 ||
        pool.indirection.size() != pool.BrickCount() || pool.pool.size() != pool.PoolTexels() * 4 ||
        pool.l1.size() != pool.L1Texels() * 4 ||
        (!pool.refinedOf.empty() && pool.refinedOf.size() != pool.BrickCount()))
    {
      PoolError("Probe brick pool: refusing to write '%s', the pool is inconsistent.", path.c_str());
      return false;
    }

    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.is_open())
    {
      std::error_code error;
      const std::filesystem::path parent = std::filesystem::path(path).parent_path();
      if (!parent.empty())
      {
        std::filesystem::create_directories(parent, error);
        stream.open(path, std::ios::binary | std::ios::trunc);
      }
    }

    if (!stream.is_open())
    {
      PoolError("Probe brick pool '%s' can not be opened for writing.", path.c_str());
      return false;
    }

    stream.write(ProbeBrickPoolMagic, sizeof(ProbeBrickPoolMagic));

    WritePod(stream, ProbeBrickPool::CurrentVersion);
    WritePod(stream, ProbeBrickPool::BrickProbes);
    WritePod(stream, ProbeBrickPool::SlabSize);

    const uint grid[6] =
        {pool.probeGrid.x, pool.probeGrid.y, pool.probeGrid.z, pool.brickGrid.x, pool.brickGrid.y, pool.brickGrid.z};
    stream.write(reinterpret_cast<const char*>(grid), sizeof(grid));

    const uint poolDims[3] = {pool.poolGrid.x, pool.poolGrid.y, pool.poolGrid.z};
    stream.write(reinterpret_cast<const char*>(poolDims), sizeof(poolDims));

    stream.write(reinterpret_cast<const char*>(glm::value_ptr(pool.transform)), sizeof(float) * 16);
    stream.write(reinterpret_cast<const char*>(glm::value_ptr(pool.boxMin)), sizeof(float) * 3);
    stream.write(reinterpret_cast<const char*>(glm::value_ptr(pool.boxMax)), sizeof(float) * 3);

    const uint64 brickCount = (uint64) pool.indirection.size();
    WritePod(stream, brickCount);
    stream.write(reinterpret_cast<const char*>(pool.indirection.data()),
                 (std::streamsize) (pool.indirection.size() * sizeof(uint)));

    const uint64 poolTexels = (uint64) pool.PoolTexels();
    WritePod(stream, poolTexels);
    stream.write(reinterpret_cast<const char*>(pool.pool.data()),
                 (std::streamsize) (pool.pool.size() * sizeof(uint16)));

    const uint l1Dims[3] = {pool.l1Grid.x, pool.l1Grid.y, pool.l1Grid.z};
    stream.write(reinterpret_cast<const char*>(l1Dims), sizeof(l1Dims));
    stream.write(reinterpret_cast<const char*>(pool.l1.data()), (std::streamsize) pool.l1.size());

    // Version 4: the levels. A pool without them writes empty tables.
    WritePod(stream, ProbeBrickPool::LevelSplit);
    WritePod(stream, pool.levelCount);
    const uint64 refinedCount = (uint64) pool.refinedOf.size();
    WritePod(stream, refinedCount);
    stream.write(reinterpret_cast<const char*>(pool.refinedOf.data()),
                 (std::streamsize) (pool.refinedOf.size() * sizeof(uint)));
    const uint64 tableCount = (uint64) pool.refinedTable.size();
    WritePod(stream, tableCount);
    stream.write(reinterpret_cast<const char*>(pool.refinedTable.data()),
                 (std::streamsize) (pool.refinedTable.size() * sizeof(uint)));

    if (!stream.good())
    {
      PoolError("Probe brick pool '%s' failed while writing.", path.c_str());
      return false;
    }

    return true;
  }

  bool LoadProbeBrickPool(const String& path, ProbeBrickPool& pool)
  {
    pool = ProbeBrickPool {};

    std::vector<ubyte> bytes;
    {
      // Through the FileManager when the engine is up, because a published build carries its .pbs
      // inside the resource pak and an ifstream would never find it.
      bool read = false;
      if (Main::GetInstance_noexcep() != nullptr)
      {
        read = GetFileManager()->ReadFileBuffer(path, bytes);
      }

      if (!read)
      {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        if (!stream.is_open())
        {
          PoolError("Probe brick pool '%s' does not exist.", path.c_str());
          return false;
        }

        const std::streamoff size = stream.tellg();
        if (size <= 0)
        {
          PoolError("Probe brick pool '%s' is empty.", path.c_str());
          return false;
        }

        bytes.resize((size_t) size);
        stream.seekg(0, std::ios::beg);
        stream.read(reinterpret_cast<char*>(bytes.data()), (std::streamsize) size);
        if (!stream.good())
        {
          PoolError("Probe brick pool '%s' failed while reading.", path.c_str());
          return false;
        }
      }
    }

    ByteReader reader {bytes.data(), bytes.size(), 0};

    char magic[sizeof(ProbeBrickPoolMagic)] = {0};
    if (!reader.Read(magic, sizeof(magic)) || std::memcmp(magic, ProbeBrickPoolMagic, sizeof(magic)) != 0)
    {
      PoolError("Probe brick pool '%s' is not a .pbs file.", path.c_str());
      return false;
    }

    uint version     = 0;
    uint brickProbes = 0;
    uint slabSize    = 0;
    if (!reader.Pod(version) || !reader.Pod(brickProbes) || !reader.Pod(slabSize))
    {
      PoolError("Probe brick pool '%s' ended in its header.", path.c_str());
      return false;
    }

    constexpr uint OldestReadableVersion = 3;
    if (version < OldestReadableVersion || version > ProbeBrickPool::CurrentVersion ||
        brickProbes != ProbeBrickPool::BrickProbes || slabSize != ProbeBrickPool::SlabSize)
    {
      PoolError("Probe brick pool '%s' is version %u with %u probe bricks and %u texel slabs; this "
                "build reads versions 3 to %u with %u and %u.",
                path.c_str(),
                version,
                brickProbes,
                slabSize,
                ProbeBrickPool::CurrentVersion,
                ProbeBrickPool::BrickProbes,
                ProbeBrickPool::SlabSize);
      return false;
    }

    uint grid[6] = {};
    if (!reader.Read(grid, sizeof(grid)))
    {
      PoolError("Probe brick pool '%s' ended in its grid.", path.c_str());
      return false;
    }

    uint poolDims[3] = {};
    if (!reader.Read(poolDims, sizeof(poolDims)))
    {
      PoolError("Probe brick pool '%s' ended in its pool size.", path.c_str());
      return false;
    }

    pool.version   = version;
    pool.probeGrid = UVec3(grid[0], grid[1], grid[2]);
    pool.brickGrid = UVec3(grid[3], grid[4], grid[5]);
    pool.poolGrid  = UVec3(poolDims[0], poolDims[1], poolDims[2]);

    if (!reader.Read(glm::value_ptr(pool.transform), sizeof(float) * 16) ||
        !reader.Read(glm::value_ptr(pool.boxMin), sizeof(float) * 3) ||
        !reader.Read(glm::value_ptr(pool.boxMax), sizeof(float) * 3))
    {
      PoolError("Probe brick pool '%s' ended in its transform.", path.c_str());
      return false;
    }

    if (pool.probeGrid.x == 0 || pool.probeGrid.y == 0 || pool.probeGrid.z == 0 ||
        pool.probeGrid != pool.brickGrid * brickProbes)
    {
      PoolError("Probe brick pool '%s' has a %ux%ux%u grid over a %ux%ux%u brick grid.",
                path.c_str(),
                pool.probeGrid.x,
                pool.probeGrid.y,
                pool.probeGrid.z,
                pool.brickGrid.x,
                pool.brickGrid.y,
                pool.brickGrid.z);
      return false;
    }

    if (pool.poolGrid.x == 0 || pool.poolGrid.y == 0 || pool.poolGrid.z == 0 || pool.PoolTexels() > MaxPoolTexels)
    {
      PoolError("Probe brick pool '%s' has an unusable %ux%ux%u pool grid.",
                path.c_str(),
                pool.poolGrid.x,
                pool.poolGrid.y,
                pool.poolGrid.z);
      return false;
    }

    uint64 brickCount = 0;
    if (!reader.Pod(brickCount) || brickCount != (uint64) pool.BrickCount())
    {
      PoolError("Probe brick pool '%s' declares %llu bricks for a %ux%ux%u brick grid.",
                path.c_str(),
                (unsigned long long) brickCount,
                pool.brickGrid.x,
                pool.brickGrid.y,
                pool.brickGrid.z);
      return false;
    }

    pool.indirection.resize((size_t) brickCount);
    if (!reader.Read(pool.indirection.data(), (size_t) brickCount * sizeof(uint)))
    {
      PoolError("Probe brick pool '%s' ended in its indirection table.", path.c_str());
      return false;
    }

    const size_t poolBricks = (size_t) pool.poolGrid.x * pool.poolGrid.y * pool.poolGrid.z;

    uint64 poolTexels       = 0;
    if (!reader.Pod(poolTexels) || poolTexels != (uint64) pool.PoolTexels())
    {
      PoolError("Probe brick pool '%s' declares %llu pool texels, expected %zu.",
                path.c_str(),
                (unsigned long long) poolTexels,
                pool.PoolTexels());
      return false;
    }

    pool.pool.resize(pool.PoolTexels() * 4);
    if (!reader.Read(pool.pool.data(), pool.pool.size() * sizeof(uint16)))
    {
      PoolError("Probe brick pool '%s' ended in its pool.", path.c_str());
      return false;
    }

    uint l1Dims[3] = {};
    if (!reader.Read(l1Dims, sizeof(l1Dims)))
    {
      PoolError("Probe brick pool '%s' ended before its L1 texture.", path.c_str());
      return false;
    }

    pool.l1Grid = UVec3(l1Dims[0], l1Dims[1], l1Dims[2]);
    if (pool.l1Grid.x == 0 || pool.l1Grid.y == 0 || pool.l1Grid.z == 0 ||
        pool.L1Texels() > MaxPoolTexels * ProbeBrickPool::L1Channels)
    {
      PoolError("Probe brick pool '%s' has a %ux%ux%u L1 grid for a %zu brick pool.",
                path.c_str(),
                pool.l1Grid.x,
                pool.l1Grid.y,
                pool.l1Grid.z,
                poolBricks);
      return false;
    }

    pool.l1.resize(pool.L1Texels() * 4);
    if (!reader.Read(pool.l1.data(), pool.l1.size()))
    {
      PoolError("Probe brick pool '%s' ended in its L1 texture.", path.c_str());
      return false;
    }

    if (version >= 4)
    {
      uint split          = 0;
      uint levelCount     = 0;
      uint64 refinedCount = 0;
      if (!reader.Pod(split) || !reader.Pod(levelCount) || !reader.Pod(refinedCount) ||
          split != ProbeBrickPool::LevelSplit || levelCount > ProbeBrickPool::MaxLevels ||
          (refinedCount != 0 && refinedCount != (uint64) pool.BrickCount()))
      {
        PoolError("Probe brick pool '%s' has unusable levels.", path.c_str());
        return false;
      }

      pool.levelCount = levelCount;
      pool.refinedOf.resize((size_t) refinedCount);
      uint64 tableCount = 0;
      if (!reader.Read(pool.refinedOf.data(), pool.refinedOf.size() * sizeof(uint)) || !reader.Pod(tableCount) ||
          tableCount > (uint64) MaxPoolTexels)
      {
        PoolError("Probe brick pool '%s' ended in its level tables.", path.c_str());
        return false;
      }

      pool.refinedTable.resize((size_t) tableCount);
      if (!reader.Read(pool.refinedTable.data(), pool.refinedTable.size() * sizeof(uint)))
      {
        PoolError("Probe brick pool '%s' ended in its level tables.", path.c_str());
        return false;
      }

      for (uint code : pool.refinedOf)
      {
        const uint depth = code & 3u;
        if (code != 0 &&
            (depth == 0 || depth > levelCount ||
             (size_t) (code >> 2) + 1 + (size_t) LevelScale(depth) * LevelScale(depth) * LevelScale(depth) >
                 pool.refinedTable.size()))
        {
          PoolError("Probe brick pool '%s' has a sub table outside its level table.", path.c_str());
          return false;
        }
      }
    }

    // The textures are packed for the slots in use, not for the grids' spare capacity.
    const size_t usedSlots = pool.UsedSlotCount();
    if (usedSlots > poolBricks ||
        (size_t) pool.l1Grid.x * pool.l1Grid.y * pool.l1Grid.z < usedSlots * ProbeBrickPool::L1Channels)
    {
      PoolError("Probe brick pool '%s' names slot %zu of a %zu brick pool.", path.c_str(), usedSlots, poolBricks);
      return false;
    }

    pool.version = ProbeBrickPool::CurrentVersion;
    return true;
  }

  Vec3 SampleProbeBrickPoolCPU(const ProbeBrickPool& pool,
                               const Vec3& worldPos,
                               const Vec3& geoNormal,
                               float* weightOut,
                               float directional,
                               ProbeSampleTaps* tapsOut)
  {
    if (weightOut != nullptr)
    {
      *weightOut = 0.0f;
    }

    if (tapsOut != nullptr)
    {
      tapsOut->count = 0;
    }

    // Records a probe the lookup read, for a caller that asked which ones.
    const auto recordTap = [&](const Vec3& probeLocal, float tapWeight)
    {
      if (tapsOut != nullptr && tapsOut->count < ProbeSampleTaps::MaxTaps)
      {
        tapsOut->positions[tapsOut->count] = Vec3(pool.transform * Vec4(probeLocal, 1.0f));
        tapsOut->weights[tapsOut->count]   = tapWeight;
        ++tapsOut->count;
      }
    };

    if (pool.Empty() || pool.indirection.size() != pool.BrickCount())
    {
      return Vec3(0.0f);
    }

    const Vec3 size = pool.boxMax - pool.boxMin;
    if (glm::any(glm::lessThanEqual(size, Vec3(0.0f))))
    {
      return Vec3(0.0f);
    }

    Vec3 grid(pool.probeGrid);
    const Mat4 invTransform = glm::inverse(pool.transform);
    const Vec3 local        = Vec3(invTransform * Vec4(worldPos, 1.0f));
    const Vec3 uvw          = (local - pool.boxMin) / size;

    // The hand off to the sky fades over half a cell at the volume boundary, in cells of the axis
    // it belongs to. This is also the weight the forward shader blends the probe against the sky
    // with, so zero outside the box.
    const Vec3 edgeCells    = glm::min(uvw, Vec3(1.0f) - uvw) * grid;
    const float weight      = glm::clamp(2.0f * glm::min(edgeCells.x, glm::min(edgeCells.y, edgeCells.z)), 0.0f, 1.0f);

    if (weightOut != nullptr)
    {
      *weightOut = weight;
    }

    if (weight <= 0.0f)
    {
      return Vec3(0.0f);
    }

    const Vec3 nLocal  = glm::normalize(Vec3(invTransform * Vec4(geoNormal, 0.0f)));
    Vec3 cellSize      = size / grid;
    float cell         = glm::min(cellSize.x, glm::min(cellSize.y, cellSize.z));

    // The lookup is not shifted along the normal: the per tap side test below decides what stands
    // between the surface and a probe, which the shift could only approximate.
    const Vec3 clamped = glm::clamp(uvw, Vec3(0.0f), Vec3(1.0f));
    glm::ivec3 baseGrid(glm::ivec3(pool.probeGrid) - 1);
    Vec3 q = glm::clamp(clamped * grid - Vec3(0.5f), Vec3(0.0f), Vec3(baseGrid));
    glm::ivec3 cellIndex(std::floor(q.x), std::floor(q.y), std::floor(q.z));
    Vec3 frac                = q - Vec3(cellIndex);

    // The slab is chosen by the nearest probe, so a two tap block that straddles a brick face is
    // read entirely from the slab that owns the near side; the far tap is the slab's border.
    const glm::ivec3 nearest = glm::clamp(glm::ivec3(glm::round(q)), glm::ivec3(0), baseGrid);
    const auto slotOf        = [&](const glm::ivec3& b) -> uint
    {
      const size_t index = BrickIndex(pool.brickGrid, (uint) b.x, (uint) b.y, (uint) b.z);
      return index < pool.indirection.size() ? pool.indirection[index] : ProbeBrickPool::SlotNone;
    };

    glm::ivec3 brick = nearest / glm::ivec3((int) ProbeBrickPool::BrickProbes);
    uint slot        = slotOf(brick);
    bool viaCorner   = false;

    // The nearest probe's brick can be empty while the cell straddles a face into one the pool
    // holds. Any corner's brick serves: the other corners are one probe away from it, inside that
    // slab's border, so the eight taps read the same values whichever slab they come from.
    for (int i = 0; i < 8 && slot == ProbeBrickPool::SlotNone; ++i)
    {
      const glm::ivec3 corner =
          glm::clamp(cellIndex + glm::ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), glm::ivec3(0), baseGrid);
      const glm::ivec3 cornerBrick = corner / glm::ivec3((int) ProbeBrickPool::BrickProbes);
      const uint cornerSlot        = slotOf(cornerBrick);
      if (cornerSlot != ProbeBrickPool::SlotNone)
      {
        brick     = cornerBrick;
        slot      = cornerSlot;
        viaCorner = true;
      }
    }

    if (slot == ProbeBrickPool::SlotNone)
    {
      // No brick here: the pixel falls back to the sky, so the volume weight goes with it.
      if (weightOut != nullptr)
      {
        *weightOut = 0.0f;
      }

      return Vec3(0.0f);
    }

    // A refined base brick hands the point to the finest brick that covers it. The rest of the
    // lookup is the same on every level, on that level's lattice: the slab's border holds the
    // probes one cell past the brick, so the eight taps stay inside it.
    const uint level =
        ResolveProbeLevel(pool, clamped * grid / (float) ProbeBrickPool::BrickProbes, viaCorner, slot, brick);
    if (level > 0)
    {
      const float scale       = (float) LevelScale(level);
      grid                   *= scale;
      baseGrid                = glm::ivec3(grid) - 1;
      cellSize               /= scale;
      cell                   /= scale;

      const glm::ivec3 first  = brick * (int) ProbeBrickPool::BrickProbes;
      q                       = glm::clamp(clamped * grid - Vec3(0.5f), Vec3(0.0f), Vec3(baseGrid));
      cellIndex               = glm::clamp(glm::ivec3(std::floor(q.x), std::floor(q.y), std::floor(q.z)),
                                           first - 1,
                                           first + (int) ProbeBrickPool::BrickProbes - 1);
      frac                    = glm::clamp(q - Vec3(cellIndex), Vec3(0.0f), Vec3(1.0f));
    }

    const size_t slotIndex = (size_t) slot - 1;
    const glm::ivec3 poolBrick((int) (slotIndex % pool.poolGrid.x),
                               (int) ((slotIndex / pool.poolGrid.x) % pool.poolGrid.y),
                               (int) (slotIndex / ((size_t) pool.poolGrid.x * pool.poolGrid.y)));
    const glm::ivec3 origin      = poolBrick * (int) ProbeBrickPool::SlabSize;
    const glm::ivec3 brickOrigin = brick * (int) ProbeBrickPool::BrickProbes;
    const UVec3 poolTextureSize  = pool.PoolTextureSize();

    Vec3 taps[8];
    uint16 alphas[8] = {};

    for (int i = 0; i < 8; ++i)
    {
      const glm::ivec3 bit(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      const glm::ivec3 probe = glm::clamp(cellIndex + bit, glm::ivec3(0), baseGrid);
      const glm::ivec3 rel   = probe - brickOrigin;
      const glm::ivec3 texel = origin + rel + (int) ProbeBrickPool::BrickBorder;

      ReadPoolTexel(pool.pool, poolTextureSize, texel, taps[i], alphas[i]);
      taps[i] *= ProbeL1Factor(pool, slotIndex, rel + (int) ProbeBrickPool::BrickBorder, geoNormal, directional);
    }

    // The fraction before any axis snaps, for the fallback below.
    const Vec3 fracRaw = frac;

    // The side each axis snapped to when the face itself is the wall (its normal separates the
    // pair): 0 lower, 1 upper, -1 otherwise. The fallbacks below keep to it, since that wall is
    // still there when the taps on its side turn out empty. A snap by wall position is not kept: a
    // lattice line grazing the face finds walls on it that a fallback has to be free to read past.
    glm::ivec3 snapSide(-1);

    {
      const glm::ivec3 chosenBit(nLocal.x > 0.0f ? 1 : 0, nLocal.y > 0.0f ? 1 : 0, nLocal.z > 0.0f ? 1 : 0);

      // Side the surface reads on each axis: the probe in front of it along the normal, which is the
      // slab the side test keeps. An axis that snaps may replace its own bit.
      uint chosen = (uint) (chosenBit.x | (chosenBit.y << 1) | (chosenBit.z << 2));

      for (int axis = 0; axis < 3; ++axis)
      {
        const uint tapBit   = 1u << axis;

        // Where the first surface stands between the pair, read from the lower probe of each of the
        // cell's four pairs along this axis that the pixel draws on, whether or not the probe carries
        // a value - the geometry is there either way. An axis the face separates keeps the column in
        // front of the face; an axis the surface runs along takes every column the pixel blends.
        //
        // The pixel goes to the upper probe only past the farthest of those walls. One column, picked
        // by the normal's sign, read a sloped roof's height at the probe's line rather than at the
        // pixel, and the side test stepped across the slope in whole cells, handing a gable's top
        // the light outside. Averaging the columns does not help where they hit different surfaces -
        // the roof in one row, the end wall in the next, a ladder rail in front of a wall - and places
        // a wall where there is none.
        const bool faceAxis = std::fabs(nLocal[axis]) >= ProbeFaceAxisMin;
        float walledWeight  = 0.0f;
        float wallFraction  = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
          if ((i & (int) tapBit) != 0)
          {
            continue;
          }

          float weight = 1.0f;
          for (int other = 0; other < 3; ++other)
          {
            if (other == axis)
            {
              continue;
            }

            const int bit = (i >> other) & 1;
            if (std::fabs(nLocal[other]) >= ProbeFaceAxisMin)
            {
              weight *= bit == (int) ((chosen >> other) & 1u) ? 1.0f : 0.0f;
            }
            else
            {
              weight *= bit ? frac[other] : 1.0f - frac[other];
            }
          }

          uint16 columnWalls = 0;
          UnpackProbeAlpha(alphas[i], columnWalls);
          const uint field = ProbeWallField(columnWalls, axis);
          if (weight > 0.0f && field != 0)
          {
            walledWeight += weight;
            wallFraction  = glm::max(wallFraction, ProbeWallFraction(field));
          }
        }

        // A face on this axis crosses the pair at the pixel, so any wall in the cell is its own. A
        // surface running along the axis only has a wall to respect where most of the pixel's
        // columns find one: past the end of a slope the pair is on one side of it.
        if (walledWeight <= 0.0f || (!faceAxis && walledWeight < 0.5f))
        {
          continue;
        }

        // A face whose normal separates the two probes belongs to the one in front of it. It must
        // not snap onto the probe behind it: that probe is inside the solid (covered only because
        // the bake relocated it), the side test drops it, and every tap ends up rejected.
        const glm::ivec3 axisStep(axis == 0 ? 1 : 0, axis == 1 ? 1 : 0, axis == 2 ? 1 : 0);
        const glm::ivec3 lowerProbe = glm::clamp(cellIndex, glm::ivec3(0), baseGrid);
        const glm::ivec3 upperProbe = glm::clamp(lowerProbe + axisStep, glm::ivec3(0), baseGrid);
        const Vec3 lowerLocal       = pool.boxMin + (Vec3(lowerProbe) + Vec3(0.5f)) / grid * size;
        const Vec3 upperLocal       = pool.boxMin + (Vec3(upperProbe) + Vec3(0.5f)) / grid * size;
        const bool lowerFront       = glm::dot(lowerLocal - local, nLocal) > 0.0f;
        const bool upperFront       = glm::dot(upperLocal - local, nLocal) > 0.0f;

        if (lowerFront != upperFront)
        {
          frac[axis] = upperFront ? 1.0f : 0.0f;
          if (faceAxis)
          {
            snapSide[axis] = upperFront ? 1 : 0;
          }
        }
        else if (faceAxis)
        {
          // The face separates the pair, but its plane, carried to the probes, puts both on one
          // side: a ridge or a crease, where the plane is not the surface a cell away. The probe the
          // normal points to is the one in front of the face; the wall test read the far slope's
          // height and handed a roof's underside the light above it.
          frac[axis]     = nLocal[axis] > 0.0f ? 1.0f : 0.0f;
          snapSide[axis] = nLocal[axis] > 0.0f ? 1 : 0;
        }
        else
        {
          // Both probes stand on the same side of the surface - a floor beside a wall, a wall above
          // a floor - so the wall between them crosses the surface, and the pixel belongs to the
          // probe on its own side of it. That side used to be decided at the middle of the cell, which
          // handed the strip between the wall and the middle the light of the far side: a flat band
          // up to half a cell wide along every wall's foot, ending in a hard edge.
          const float pixel = frac[axis] + nLocal[axis] * ProbeWallBias;
          frac[axis]        = pixel < wallFraction ? 0.0f : 1.0f;
        }

        // Record the side this axis took, so an axis decided after it reads the pair the surface
        // samples rather than the base corner of the cell.
        chosen = (frac[axis] >= 0.5f) ? (chosen | tapBit) : (chosen & ~tapBit);
      }
    }

    Vec3 sum(0.0f);
    float weightSum = 0.0f;

    for (int i = 0; i < 8; ++i)
    {
      const glm::ivec3 bit(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      const float trilinear =
          (bit.x ? frac.x : 1.0f - frac.x) * (bit.y ? frac.y : 1.0f - frac.y) * (bit.z ? frac.z : 1.0f - frac.z);

      const bool coverage = ProbeAlphaCovered(alphas[i]);
      if (!coverage || trilinear <= 0.0f)
      {
        continue;
      }

      // In volume local space, against the offset-less surface point and the geometric normal.
      const glm::ivec3 probe = glm::clamp(cellIndex + bit, glm::ivec3(0), baseGrid);
      const Vec3 probeLocal  = pool.boxMin + (Vec3(probe) + Vec3(0.5f)) / grid * size;
      const float side       = glm::dot(probeLocal - local, nLocal);
      const float tapWeight  = side <= 0.0f ? 0.0f : trilinear * SmoothStep(0.0f, 0.25f * cell, side);
      if (tapWeight <= 0.0f)
      {
        continue;
      }

      sum       += taps[i] * tapWeight;
      weightSum += tapWeight;
      recordTap(probeLocal, tapWeight);
    }

    // Weight of a probe in front of the surface against one behind it in the fallbacks below: the
    // front one wins whenever there is one, the back one only fills in when nothing else is left.
    const auto frontPreference = [&](const glm::ivec3& probe) -> float
    {
      const Vec3 probeLocal = pool.boxMin + (Vec3(probe) + Vec3(0.5f)) / grid * size;
      return glm::dot(probeLocal - local, nLocal) > 0.0f ? 1.0f : 1.0e-3f;
    };

    // Dividing by the sum of the weights renormalises what is left, so a probe the pool drops
    // behaves as an absent probe rather than as a black one. The test is for an exactly empty sum,
    // not a small one: a floor just under a lattice plane gives its front probes a side taper near
    // zero, and an absolute cut there handed whole patches of an indoor floor to the sky.
    if (weightSum <= 0.0f)
    {
      // Every tap was dropped by the snap, the side test or coverage, yet the cell has a brick: the
      // pixel is inside the volume and the sky is the wrong answer for it. Fall back to the covered
      // taps with the unsnapped fraction, strongly preferring those in front of the surface. The
      // small floor on the trilinear term keeps a covered corner the fraction zeroes in play.
      for (int i = 0; i < 8; ++i)
      {
        const glm::ivec3 bit(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        if (!ProbeAlphaCovered(alphas[i]) || !OnSnappedSide(snapSide, bit))
        {
          continue;
        }

        const float trilinear   = (bit.x ? fracRaw.x : 1.0f - fracRaw.x) * (bit.y ? fracRaw.y : 1.0f - fracRaw.y) *
                                  (bit.z ? fracRaw.z : 1.0f - fracRaw.z);
        const glm::ivec3 probe  = glm::clamp(cellIndex + bit, glm::ivec3(0), baseGrid);
        const float tapWeight   = (trilinear + 1.0e-4f) * frontPreference(probe);

        sum                    += taps[i] * tapWeight;
        weightSum              += tapWeight;
        recordTap(pool.boxMin + (Vec3(probe) + Vec3(0.5f)) / grid * size, tapWeight);
      }
    }

    if (weightSum <= 0.0f)
    {
      // No covered probe in the whole cell: typical under a car body or on a hood, where every
      // corner of the cell sits inside or against the mesh and the bake left it untraced. Widen to
      // the ring around the cell (4x4x4) before giving up, weighting by inverse squared distance and
      // again preferring probes in front of the surface. Only what the slab holds is read: its
      // border reaches one probe past the brick on each side, and that is enough for the ring
      // except where it crosses a brick face, which is skipped rather than looked up again.
      const glm::ivec3 slabLo = glm::max(brickOrigin - (int) ProbeBrickPool::BrickBorder, glm::ivec3(0));
      const glm::ivec3 slabHi =
          glm::min(brickOrigin + (int) ProbeBrickPool::BrickProbes - 1 + (int) ProbeBrickPool::BrickBorder, baseGrid);

      for (int i = 0; i < 64; ++i)
      {
        const glm::ivec3 probe = cellIndex + glm::ivec3(i & 3, (i >> 2) & 3, (i >> 4) & 3) - 1;
        if (glm::any(glm::lessThan(probe, slabLo)) || glm::any(glm::greaterThan(probe, slabHi)) ||
            !OnSnappedSide(snapSide, probe - cellIndex))
        {
          continue;
        }

        const glm::ivec3 texel = origin + (probe - brickOrigin) + (int) ProbeBrickPool::BrickBorder;
        Vec3 tap(0.0f);
        uint16 alpha = 0;
        ReadPoolTexel(pool.pool, poolTextureSize, texel, tap, alpha);

        if (!ProbeAlphaCovered(alpha))
        {
          continue;
        }

        tap                   *= ProbeL1Factor(pool,
                                               slotIndex,
                                               probe - brickOrigin + (int) ProbeBrickPool::BrickBorder,
                                               geoNormal,
                                               directional);

        const Vec3 probeLocal  = pool.boxMin + (Vec3(probe) + Vec3(0.5f)) / grid * size;
        const Vec3 toProbe     = (probeLocal - local) / cell;
        const float tapWeight  = frontPreference(probe) / (glm::dot(toProbe, toProbe) + 1.0e-2f);

        sum                   += tap * tapWeight;
        weightSum             += tapWeight;
        recordTap(probeLocal, tapWeight);
      }
    }

    // Nothing covered within a cell of the pixel either: nothing to read, so the sky keeps it.
    if (weightSum <= 0.0f)
    {
      if (weightOut != nullptr)
      {
        *weightOut = 0.0f;
      }

      return Vec3(0.0f);
    }

    // The taps already carry their L1 factor, so this is the DC evaluation: 0.282095 is Y00. An L1
    // term can undershoot zero for a direction that sees no light, and negative light subtracts.
    return glm::max((sum / weightSum) * 0.282095f, Vec3(0.0f));
  }

} // namespace ToolKit
