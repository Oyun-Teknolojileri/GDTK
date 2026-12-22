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
#include <unordered_map>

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
                        bool coverage)
    {
      const size_t index = TexelIndex(poolTextureSize, texel) * 4;
      pool[index + 0]    = ProbeHalfFromFloat(dc.x);
      pool[index + 1]    = ProbeHalfFromFloat(dc.y);
      pool[index + 2]    = ProbeHalfFromFloat(dc.z);
      pool[index + 3]    = PackProbeAlpha(coverage);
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
    return texels * (4 * sizeof(uint16) + ProbeBrickPool::VisibilityWords * sizeof(uint)) + l1Texels * 4;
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

  uint16 PackProbeAlpha(bool coverage) { return coverage ? ProbeAlphaCoveredBits : (uint16) 0; }

  ubyte EncodeProbeL1(float ratio)
  {
    const float clamped = glm::clamp(ratio, -1.0f, 1.0f);
    return (ubyte) (128 + (int) std::lround(clamped * 127.0f));
  }

  float DecodeProbeL1(ubyte value) { return ((float) value - 128.0f) / 127.0f; }

  bool ProbeAlphaCovered(uint16 alpha) { return (alpha & 0x8000u) == 0 && (alpha & 0x7fffu) != 0; }

  uint ProbeVisibilityDirection(const glm::ivec3& step)
  {
    // The 27 steps of a 3x3x3 block in x, y, z order, the centre (13) left out.
    const uint index = (uint) ((step.x + 1) + 3 * (step.y + 1) + 9 * (step.z + 1));
    return index > 13u ? index - 1u : index;
  }

  glm::ivec3 ProbeVisibilityStep(uint direction)
  {
    const int index = (int) (direction >= 13u ? direction + 1u : direction);
    return glm::ivec3(index % 3 - 1, (index / 3) % 3 - 1, index / 9 - 1);
  }

  uint EncodeProbeVisibility(float fraction)
  {
    // NaN and anything at or past the neighbour read as open.
    if (!(fraction < 1.0f))
    {
      return ProbeVisibilityOpen;
    }

    const int code = (int) std::floor(glm::max(fraction, 0.0f) * (float) ProbeVisibilitySteps);
    return (uint) glm::clamp(code, 0, (int) ProbeVisibilitySteps - 1);
  }

  uint ProbeVisibilityCode(const uint words[ProbeBrickPool::VisibilityWords], uint direction)
  {
    return (words[direction >> 3u] >> ((direction & 7u) * 4u)) & 15u;
  }

  void SetProbeVisibilityCode(uint words[ProbeBrickPool::VisibilityWords], uint direction, uint code)
  {
    const uint shift       = (direction & 7u) * 4u;
    words[direction >> 3u] = (words[direction >> 3u] & ~(15u << shift)) | ((code & 15u) << shift);
  }

  namespace
  {
    /** Where the bake status sits in the visibility words: right after the last direction. */
    constexpr uint StatusWord    = ProbeVisibilityDirections >> 3u;
    constexpr uint StatusShift   = (ProbeVisibilityDirections & 7u) * 4u;
    constexpr uint StatusMask    = 15u;

    /**
     * The push follows the status, PushAxisBits an axis. PushZeroCode is no push and the codes to either
     * side of it reach ProbePushRange; PushUnsetCode is what the open word leaves in an older bake.
     */
    constexpr uint PushShift     = StatusShift + 4u;
    constexpr uint PushAxisBits  = 6u;
    constexpr uint PushAxisMask  = (1u << PushAxisBits) - 1u;
    constexpr uint PushUnsetCode = PushAxisMask;
    constexpr int PushZeroCode   = 31;

    static_assert(PushShift + PushAxisBits * 3u <= 32u, "The push does not fit beside the status.");

    /** What the bake recorded of a pool texel; Unknown and no push for a pool without visibility words. */
    void ReadPoolBakeRecord(const ProbeBrickPool& pool, size_t texelIndex, ProbeBakeStatus* status, Vec3* push)
    {
      const bool recorded         = pool.visibility.size() == pool.PoolTexels() * ProbeBrickPool::VisibilityWords;
      const uint* words           = recorded ? &pool.visibility[texelIndex * ProbeBrickPool::VisibilityWords] : nullptr;
      const ProbeBakeStatus state = recorded ? GetProbeBakeStatus(words) : ProbeBakeStatus::Unknown;
      if (status != nullptr)
      {
        *status = state;
      }

      if (push != nullptr)
      {
        *push = state == ProbeBakeStatus::Pushed ? GetProbePushOffset(words) : Vec3(0.0f);
      }
    }
  } // namespace

  ProbeBakeStatus GetProbeBakeStatus(const uint words[ProbeBrickPool::VisibilityWords])
  {
    const uint status = (words[StatusWord] >> StatusShift) & StatusMask;
    return status <= (uint) ProbeBakeStatus::DroppedWalledOff ? (ProbeBakeStatus) status : ProbeBakeStatus::Unknown;
  }

  void SetProbeBakeStatus(uint words[ProbeBrickPool::VisibilityWords], ProbeBakeStatus status)
  {
    words[StatusWord] = (words[StatusWord] & ~(StatusMask << StatusShift)) | ((uint) status << StatusShift);
  }

  Vec3 GetProbePushOffset(const uint words[ProbeBrickPool::VisibilityWords])
  {
    Vec3 offset(0.0f);
    for (int axis = 0; axis < 3; ++axis)
    {
      const uint code = (words[StatusWord] >> (PushShift + (uint) axis * PushAxisBits)) & PushAxisMask;
      if (code != PushUnsetCode)
      {
        offset[axis] = (float) ((int) code - PushZeroCode) / (float) PushZeroCode * ProbePushRange;
      }
    }

    return offset;
  }

  void SetProbePushOffset(uint words[ProbeBrickPool::VisibilityWords], const Vec3& offset)
  {
    for (int axis = 0; axis < 3; ++axis)
    {
      const float share = glm::clamp(offset[axis] / ProbePushRange, -1.0f, 1.0f);
      const uint code   = (uint) (PushZeroCode + (int) std::lround(share * (float) PushZeroCode));
      const uint shift  = PushShift + (uint) axis * PushAxisBits;
      words[StatusWord] = (words[StatusWord] & ~(PushAxisMask << shift)) | (code << shift);
    }
  }

  namespace
  {
    /**
     * Inverse hit distance of a code, in steps: a hit is read at the middle of its 1/15 bin, and an
     * open direction is zero (a hit infinitely far away), which is what blends right with a plane
     * that only some of the four steps reach.
     */
    float ProbeVisibilityInverse(uint code)
    {
      return code >= ProbeVisibilityOpen ? 0.0f : (float) ProbeVisibilitySteps / ((float) code + 0.5f);
    }
  } // namespace

  float ProbeVisibilityWeight(const uint words[ProbeBrickPool::VisibilityWords], const Vec3& offset)
  {
    const Vec3 a       = glm::abs(offset);
    const float extent = glm::max(a.x, glm::max(a.y, a.z));
    if (extent <= 1.0e-5f)
    {
      return 1.0f;
    }

    // The cube face the point projects onto, and its place on that face in the octant: u and v run
    // 0..1 from the axis step to the diagonal ones.
    const int major = (a.x >= a.y && a.x >= a.z) ? 0 : (a.y >= a.z ? 1 : 2);
    const int i     = (major + 1) % 3;
    const int j     = (major + 2) % 3;
    const glm::ivec3 sign(offset.x < 0.0f ? -1 : 1, offset.y < 0.0f ? -1 : 1, offset.z < 0.0f ? -1 : 1);

    glm::ivec3 axis(0), stepI(0), stepJ(0);
    axis[major]      = sign[major];
    stepI[i]         = sign[i];
    stepJ[j]         = sign[j];

    const float u    = a[i] / extent;
    const float v    = a[j] / extent;

    const auto invOf = [&](const glm::ivec3& step)
    { return ProbeVisibilityInverse(ProbeVisibilityCode(words, ProbeVisibilityDirection(step))); };

    const float inv = glm::mix(glm::mix(invOf(axis), invOf(axis + stepI), u),
                               glm::mix(invOf(axis + stepJ), invOf(axis + stepI + stepJ), u),
                               v);

    // Both distances are in steps along the same cube point, so they compare directly.
    const float hit = inv > 1.0e-6f ? 1.0f / inv : 1.0e6f;
    return glm::clamp((hit - extent) / ProbeVisibilityBand + 0.5f, 0.0f, 1.0f);
  }

  bool ReadProbeBrickPoolProbe(const ProbeBrickPool& pool,
                               const UVec3& probe,
                               Vec3& dc,
                               bool& coverage,
                               ProbeBakeStatus* status,
                               Vec3* push)
  {
    dc       = Vec3(0.0f);
    coverage = false;
    if (status != nullptr)
    {
      *status = ProbeBakeStatus::Unknown;
    }

    if (push != nullptr)
    {
      *push = Vec3(0.0f);
    }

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
    coverage = ProbeAlphaCovered(alpha);
    ReadPoolBakeRecord(pool, TexelIndex(pool.PoolTextureSize(), texel), status, push);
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

  void ReadProbeVolumeTexels(const ProbeVolumeData& data,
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

    const UVec3 resolution  = data.resolution;
    const size_t probeCount = data.ProbeCount();
    const size_t stride     = (size_t) data.CoefficientCount() * 3;
    if (probeCount == 0 || data.coefficients.size() != probeCount * stride)
    {
      return;
    }

    const glm::ivec3 clamped = glm::clamp(probe, glm::ivec3(0), glm::ivec3(resolution) - 1);
    const size_t index       = ((size_t) clamped.z * resolution.y + (uint) clamped.y) * resolution.x + (uint) clamped.x;

    const float* row         = &data.coefficients[index * stride];
    const bool covered       = data.blocked.size() != probeCount || data.blocked[index] == 0;
    texel[0]                 = ProbeHalfFromFloat(row[0]);
    texel[1]                 = ProbeHalfFromFloat(row[1]);
    texel[2]                 = ProbeHalfFromFloat(row[2]);
    texel[3]                 = PackProbeAlpha(covered);

    // L1 over DC per channel, in the basis order y, z, x stored as x, y, z, as BuildProbeBrickPool
    // writes it.
    if (data.CoefficientCount() < 4)
    {
      return;
    }

    for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
    {
      const float* coefficients = row + channel;
      const float c0            = coefficients[0];
      if (!(c0 > 1.0e-8f))
      {
        continue;
      }

      const float scale = 1.0f / (c0 * ProbeL1RatioMax);
      l1[channel][0]    = EncodeProbeL1(coefficients[3 * 3] * scale);
      l1[channel][1]    = EncodeProbeL1(coefficients[1 * 3] * scale);
      l1[channel][2]    = EncodeProbeL1(coefficients[2 * 3] * scale);
    }
  }

  void ReadProbeVolumeVisibility(const ProbeVolumeData& data,
                                 const glm::ivec3& probe,
                                 uint words[ProbeBrickPool::VisibilityWords])
  {
    for (uint w = 0; w < ProbeBrickPool::VisibilityWords; ++w)
    {
      words[w] = ProbeVisibilityOpenWord;
    }

    const size_t probeCount = data.ProbeCount();
    if (probeCount == 0 || data.visibility.size() != probeCount * ProbeBrickPool::VisibilityWords)
    {
      return;
    }

    const UVec3 resolution   = data.resolution;
    const glm::ivec3 clamped = glm::clamp(probe, glm::ivec3(0), glm::ivec3(resolution) - 1);
    const size_t index       = ((size_t) clamped.z * resolution.y + (uint) clamped.y) * resolution.x + (uint) clamped.x;
    for (uint w = 0; w < ProbeBrickPool::VisibilityWords; ++w)
    {
      words[w] = data.visibility[index * ProbeBrickPool::VisibilityWords + w];
    }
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
                              ProbeBakeStatus* status,
                              Vec3* push)
  {
    dc       = Vec3(0.0f);
    coverage = false;
    if (status != nullptr)
    {
      *status = ProbeBakeStatus::Unknown;
    }

    if (push != nullptr)
    {
      *push = Vec3(0.0f);
    }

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
    coverage = ProbeAlphaCovered(alpha);
    ReadPoolBakeRecord(pool, TexelIndex(pool.PoolTextureSize(), texel), status, push);
    return true;
  }

  namespace
  {
    /** One probe as the pool stores it: DC, coverage, and per channel the L1 over DC ratio. */
    struct StitchProbe
    {
      Vec3 dc      = Vec3(0.0f);
      bool covered = false;
      Vec3 ratio[ProbeBrickPool::L1Channels];
    };

    /**
     * Makes the levels of a pool meet without a step.
     *
     * The lookup reads one level per pixel. Across the face of a finer brick whose neighbour is
     * answered by a coarser level, the two sides used to read lattices traced apart, and the light
     * stepped at the face. The fix rewrites, on such a face, the finer brick's outermost probes and
     * its border with the coarser level's own trilinear reading at their positions. The coarser field
     * is linear inside a coarse cell, so the finer lattice reproduces it exactly there and both sides
     * agree at the face; only the outer layer of the finer brick gives up its own measurement.
     *
     * A border probe whose position has a brick of the same level copies that brick's probe, which
     * is the base pool's rule and keeps two traces of one level from meeting at a seam of their own.
     *
     * Levels are processed coarse first, so a level reads coarser levels that are already final.
     */
    class LevelStitcher
    {
     public:
      /**
       * @param bricks Every level brick, in slot order after `baseSlots`. The sub tables name only
       *               the finest brick of a cell, so a brick its children cover whole is not in them,
       *               yet its slab is the coarser lattice next to theirs.
       */
      LevelStitcher(ProbeBrickPool& pool, const std::vector<ProbeLevelBrick>& bricks, size_t baseSlots) : m_pool(pool)
      {
        for (size_t index = 0; index < bricks.size(); ++index)
        {
          ProbeLevelBrickRef brick;
          brick.slot                                         = (uint) (baseSlots + index + 1);
          brick.level                                        = bricks[index].level;
          brick.brick                                        = bricks[index].brick;
          m_slots[Key(brick.level, glm::ivec3(brick.brick))] = brick.slot;
          m_bricks.push_back(brick);
        }
      }

      void Run()
      {
        for (uint level = 1; level <= m_pool.levelCount; ++level)
        {
          StitchToCoarser(level);
          CopySameLevelBorders(level);
        }
      }

     private:
      static constexpr int Probes = (int) ProbeBrickPool::BrickProbes;
      static constexpr int Slab   = (int) ProbeBrickPool::SlabSize;

      static uint64 Key(uint level, const glm::ivec3& brick)
      {
        return ((uint64) level << 60) | ((uint64) (uint) brick.z << 40) | ((uint64) (uint) brick.y << 20) |
               (uint64) (uint) brick.x;
      }

      glm::ivec3 Grid(uint level) const { return glm::ivec3(m_pool.probeGrid * LevelScale(level)); }

      /** Table value (slot + 1) of the brick at `brick` on `level`'s lattice; SlotNone when there is none. */
      uint SlotAt(uint level, const glm::ivec3& brick) const
      {
        const glm::ivec3 bricks = Grid(level) / Probes;
        if (glm::any(glm::lessThan(brick, glm::ivec3(0))) || glm::any(glm::greaterThanEqual(brick, bricks)))
        {
          return ProbeBrickPool::SlotNone;
        }

        if (level == 0)
        {
          return m_pool.indirection[BrickIndex(m_pool.brickGrid, (uint) brick.x, (uint) brick.y, (uint) brick.z)];
        }

        const auto found = m_slots.find(Key(level, brick));
        return found == m_slots.end() ? ProbeBrickPool::SlotNone : found->second;
      }

      /** The finest level below `below` holding a brick around `probe` of level `probeLevel`; -1 for none. */
      int CoarserAnswer(uint below, uint probeLevel, const glm::ivec3& probe) const
      {
        for (int level = (int) below - 1; level >= 0; --level)
        {
          const int scale = (int) LevelScale(probeLevel - (uint) level);
          if (SlotAt((uint) level, (probe / scale) / Probes) != ProbeBrickPool::SlotNone)
          {
            return level;
          }
        }

        return -1;
      }

      StitchProbe Read(uint slot, const glm::ivec3& slabTexel) const
      {
        StitchProbe probe;
        uint16 alpha           = 0;
        const size_t slotIndex = (size_t) slot - 1;
        ReadPoolTexel(m_pool.pool,
                      m_pool.PoolTextureSize(),
                      SlabOrigin(m_pool.poolGrid, slotIndex) + slabTexel,
                      probe.dc,
                      alpha);
        probe.covered = ProbeAlphaCovered(alpha);
        for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
        {
          const size_t index =
              TexelIndex(m_pool.L1TextureSize(), L1SlabOrigin(m_pool.l1Grid, slotIndex, channel) + slabTexel) * 4;
          probe.ratio[channel] = Vec3(DecodeProbeL1(m_pool.l1[index + 0]),
                                      DecodeProbeL1(m_pool.l1[index + 1]),
                                      DecodeProbeL1(m_pool.l1[index + 2]));
        }

        return probe;
      }

      void Write(uint slot, const glm::ivec3& slabTexel, const StitchProbe& probe)
      {
        const size_t slotIndex = (size_t) slot - 1;
        WritePoolTexel(m_pool.pool,
                       m_pool.PoolTextureSize(),
                       SlabOrigin(m_pool.poolGrid, slotIndex) + slabTexel,
                       probe.covered ? probe.dc : Vec3(0.0f),
                       probe.covered);
        for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
        {
          const size_t index =
              TexelIndex(m_pool.L1TextureSize(), L1SlabOrigin(m_pool.l1Grid, slotIndex, channel) + slabTexel) * 4;
          const Vec3 ratio     = probe.covered ? probe.ratio[channel] : Vec3(0.0f);
          m_pool.l1[index + 0] = EncodeProbeL1(ratio.x);
          m_pool.l1[index + 1] = EncodeProbeL1(ratio.y);
          m_pool.l1[index + 2] = EncodeProbeL1(ratio.z);
        }
      }

      /**
       * What the lookup reads at a point of `level`'s lattice from the brick `brick` of that level:
       * the same eight taps, dropped and renormalised the same way and weighed by how much each
       * probe sees of the point, folded into one probe. The L1 term is carried as DC times ratio,
       * which is what the taps sum, so the probe evaluates to the same light for every normal.
       *
       * Without the visibility a coarse cell spanning a wall handed the lit side's light to a fine
       * probe on the dark side, which the bake had measured dark. A point no tap sees comes back
       * uncovered, and the caller then keeps the probe's own measurement.
       * @param q The point in probe units of the level, 0 at the centre of its first probe.
       */
      StitchProbe Field(uint level, const glm::ivec3& brick, const Vec3& q) const
      {
        StitchProbe out;
        const uint slot = SlotAt(level, brick);
        if (slot == ProbeBrickPool::SlotNone)
        {
          return out;
        }

        const glm::ivec3 last   = Grid(level) - 1;
        const glm::ivec3 origin = brick * Probes;
        const Vec3 clampedQ     = glm::clamp(q, Vec3(0.0f), Vec3(last));
        glm::ivec3 cellIndex(std::floor(clampedQ.x), std::floor(clampedQ.y), std::floor(clampedQ.z));
        cellIndex       = glm::clamp(cellIndex, origin - 1, origin + Probes - 1);
        const Vec3 frac = glm::clamp(clampedQ - Vec3(cellIndex), Vec3(0.0f), Vec3(1.0f));

        Vec3 sum(0.0f);
        Vec3 sumL1[ProbeBrickPool::L1Channels] = {Vec3(0.0f), Vec3(0.0f), Vec3(0.0f)};
        float weightSum                        = 0.0f;
        for (int i = 0; i < BoxCornerCount; ++i)
        {
          const glm::ivec3 bit(i & 1, (i >> 1) & 1, (i >> 2) & 1);
          const glm::ivec3 probe = glm::clamp(cellIndex + bit, glm::ivec3(0), last);
          const float trilinear =
              (bit.x ? frac.x : 1.0f - frac.x) * (bit.y ? frac.y : 1.0f - frac.y) * (bit.z ? frac.z : 1.0f - frac.z);
          if (trilinear <= 0.0f)
          {
            continue;
          }

          const glm::ivec3 slabTexel = probe - origin + (int) ProbeBrickPool::BrickBorder;
          const StitchProbe tap      = Read(slot, slabTexel);
          if (!tap.covered)
          {
            continue;
          }

          const float weight = trilinear * Seen(slot, slabTexel, q - Vec3(probe));
          if (weight <= 0.0f)
          {
            continue;
          }

          sum       += tap.dc * weight;
          weightSum += weight;
          for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
          {
            sumL1[channel] += tap.ratio[channel] * (tap.dc[channel] * weight);
          }
        }

        if (weightSum <= ProbeVisibilityMinWeight)
        {
          return out;
        }

        out.covered = true;
        out.dc      = sum / weightSum;
        for (uint channel = 0; channel < ProbeBrickPool::L1Channels; ++channel)
        {
          out.ratio[channel] = sum[channel] > 1.0e-8f ? sumL1[channel] / sum[channel] : Vec3(0.0f);
        }

        return out;
      }

      /**
       * How much the probe at `slabTexel` of `slot` sees of a point `offset` lattice cells away, as
       * ProbeVisibilityWeight answers it; 1 for a pool without visibility.
       */
      float Seen(uint slot, const glm::ivec3& slabTexel, const Vec3& offset) const
      {
        if (m_pool.visibility.size() != m_pool.PoolTexels() * ProbeBrickPool::VisibilityWords)
        {
          return 1.0f;
        }

        const size_t index =
            TexelIndex(m_pool.PoolTextureSize(), SlabOrigin(m_pool.poolGrid, (size_t) slot - 1) + slabTexel) *
            ProbeBrickPool::VisibilityWords;
        return ProbeVisibilityWeight(&m_pool.visibility[index], offset);
      }

      /** A probe of level `fine` at `probe`, in probe units of the coarser `level`. */
      static Vec3 InLevel(uint fine, uint level, const glm::ivec3& probe)
      {
        return (Vec3(probe) + Vec3(0.5f)) / (float) LevelScale(fine - level) - Vec3(0.5f);
      }

      void StitchToCoarser(uint level)
      {
        struct Pending
        {
          uint slot = 0;
          glm::ivec3 texel;
          StitchProbe probe;
        };

        std::vector<Pending> writes;
        const glm::ivec3 grid = Grid(level);
        for (const ProbeLevelBrickRef& brick : m_bricks)
        {
          if (brick.level != level)
          {
            continue;
          }

          const glm::ivec3 origin = glm::ivec3(brick.brick) * Probes;
          for (int z = 0; z < Slab; ++z)
          {
            for (int y = 0; y < Slab; ++y)
            {
              for (int x = 0; x < Slab; ++x)
              {
                const glm::ivec3 texel(x, y, z);
                const glm::ivec3 probe = origin + texel - (int) ProbeBrickPool::BrickBorder;
                const bool border =
                    glm::any(glm::equal(texel, glm::ivec3(0))) || glm::any(glm::equal(texel, glm::ivec3(Slab - 1)));

                if (border)
                {
                  // Outside the brick: a coarser answer there is read from that level's brick there.
                  if (glm::any(glm::lessThan(probe, glm::ivec3(0))) || glm::any(glm::greaterThanEqual(probe, grid)) ||
                      SlotAt(level, probe / Probes) != ProbeBrickPool::SlotNone)
                  {
                    continue;
                  }

                  const int coarse = CoarserAnswer(level, level, probe);
                  if (coarse < 0)
                  {
                    continue;
                  }

                  const int scale = (int) LevelScale(level - (uint) coarse);
                  writes.push_back({brick.slot,
                                    texel,
                                    Field((uint) coarse, (probe / scale) / Probes, InLevel(level, coarse, probe))});
                  continue;
                }

                // Inside: the outer layer gives up its value when a neighbour across the brick's
                // surface is answered by a coarser level. The coarsest such neighbour decides.
                int coarse = -1;
                glm::ivec3 coarseBrick(0);
                for (int i = 0; i < 27; ++i)
                {
                  const glm::ivec3 offset(i % 3 - 1, (i / 3) % 3 - 1, i / 9 - 1);
                  const glm::ivec3 neighbour = probe + offset;
                  const glm::ivec3 inBrick   = neighbour - origin;
                  if (glm::all(glm::greaterThanEqual(inBrick, glm::ivec3(0))) &&
                      glm::all(glm::lessThan(inBrick, glm::ivec3(Probes))))
                  {
                    continue;
                  }

                  if (glm::any(glm::lessThan(neighbour, glm::ivec3(0))) ||
                      glm::any(glm::greaterThanEqual(neighbour, grid)) ||
                      SlotAt(level, neighbour / Probes) != ProbeBrickPool::SlotNone)
                  {
                    continue;
                  }

                  const int answer = CoarserAnswer(level, level, neighbour);
                  if (answer >= 0 && (coarse < 0 || answer < coarse))
                  {
                    coarse      = answer;
                    coarseBrick = (neighbour / (int) LevelScale(level - (uint) answer)) / Probes;
                  }
                }

                if (coarse < 0)
                {
                  continue;
                }

                // Read from the brick that answers across the face, the lattice the other side
                // shows; the point is within its border, a fraction of a coarse cell away.
                writes.push_back({brick.slot, texel, Field((uint) coarse, coarseBrick, InLevel(level, coarse, probe))});
              }
            }
          }
        }

        for (const Pending& write : writes)
        {
          // A probe the bake dropped - inside a wall, or too close to one - stays dropped: the seam
          // takes only the light of probes that were measured. Writing the coarser field into it
          // carried the lit side of a wall into the wall, and from there onto whatever stands at
          // the dark side. And a measured probe no coarse probe sees keeps its measurement.
          if (!write.probe.covered || !Read(write.slot, write.texel).covered)
          {
            continue;
          }

          Write(write.slot, write.texel, write.probe);
          MarkBlended(write.slot, write.texel);
        }
      }

      /** Records that a probe's own measurement gave way to the coarser level's. */
      void MarkBlended(uint slot, const glm::ivec3& slabTexel)
      {
        if (m_pool.visibility.size() != m_pool.PoolTexels() * ProbeBrickPool::VisibilityWords)
        {
          return;
        }

        const size_t index =
            TexelIndex(m_pool.PoolTextureSize(), SlabOrigin(m_pool.poolGrid, (size_t) slot - 1) + slabTexel) *
            ProbeBrickPool::VisibilityWords;
        SetProbeBakeStatus(&m_pool.visibility[index], ProbeBakeStatus::Blended);
      }

      void CopySameLevelBorders(uint level)
      {
        const glm::ivec3 grid = Grid(level);
        for (const ProbeLevelBrickRef& brick : m_bricks)
        {
          if (brick.level != level)
          {
            continue;
          }

          const glm::ivec3 origin = glm::ivec3(brick.brick) * Probes;
          for (int z = 0; z < Slab; ++z)
          {
            for (int y = 0; y < Slab; ++y)
            {
              for (int x = 0; x < Slab; ++x)
              {
                const glm::ivec3 texel(x, y, z);
                const bool border =
                    glm::any(glm::equal(texel, glm::ivec3(0))) || glm::any(glm::equal(texel, glm::ivec3(Slab - 1)));
                const glm::ivec3 probe = origin + texel - (int) ProbeBrickPool::BrickBorder;
                if (!border || glm::any(glm::lessThan(probe, glm::ivec3(0))) ||
                    glm::any(glm::greaterThanEqual(probe, grid)))
                {
                  continue;
                }

                const glm::ivec3 neighbour = probe / Probes;
                const uint slot            = SlotAt(level, neighbour);
                if (slot == ProbeBrickPool::SlotNone)
                {
                  continue;
                }

                Write(brick.slot, texel, Read(slot, probe - neighbour * Probes + (int) ProbeBrickPool::BrickBorder));
              }
            }
          }
        }
      }

      static constexpr int BoxCornerCount = 8;

      ProbeBrickPool& m_pool;
      std::unordered_map<uint64, uint> m_slots;
      std::vector<ProbeLevelBrickRef> m_bricks;
    };
  } // namespace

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

      if (brick.texels.size() != SlabTexels * 4 || brick.l1.size() != SlabTexels * 4 * ProbeBrickPool::L1Channels ||
          (!brick.visibility.empty() && brick.visibility.size() != SlabTexels * ProbeBrickPool::VisibilityWords))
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
    std::vector<uint> newVisibility((size_t) poolSize.x * poolSize.y * poolSize.z * ProbeBrickPool::VisibilityWords,
                                    ProbeVisibilityOpenWord);
    const bool oldVisibility = pool.visibility.size() == pool.PoolTexels() * ProbeBrickPool::VisibilityWords;

    const UVec3 oldPoolSize  = pool.PoolTextureSize();
    const UVec3 oldL1Size    = pool.L1TextureSize();
    for (size_t slot = 0; slot < baseSlots; ++slot)
    {
      const glm::ivec3 from = SlabOrigin(pool.poolGrid, slot);
      CopySlab(
          pool.pool,
          [&](const glm::ivec3& t) { return TexelIndex(oldPoolSize, from + t); },
          newPool,
          poolSize,
          SlabOrigin(poolGrid, slot));

      if (oldVisibility)
      {
        CopySlab(
            pool.visibility,
            [&](const glm::ivec3& t) { return TexelIndex(oldPoolSize, from + t); },
            newVisibility,
            poolSize,
            SlabOrigin(poolGrid, slot));
      }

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
      if (!bricks[index].visibility.empty())
      {
        CopySlab(bricks[index].visibility, slabIndex, newVisibility, poolSize, SlabOrigin(poolGrid, slot));
      }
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
    pool.visibility = std::move(newVisibility);
    pool.levelCount = levelCount;

    LevelStitcher(pool, bricks, baseSlots).Run();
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
     * Whether a brick earns a pool slot.
     *
     * When the bake recorded which probes lie in the drawn box, a brick earns one when one of its own
     * probes does and a probe the bake measured lies in its slab, its own probes or the one probe border
     * around them. A brick whose every probe is in a wall, inside a closed mesh or under the ground holds
     * nothing a pixel can read: the shader drops every tap that carries no value, so a cell of such probes
     * weighs zero with a slot or without one. The border is what keeps the slot where it does matter: a
     * face lying just inside such a brick reads the cell that reaches across to the measured probes on its
     * open side, and those arrive through the brick's border.
     *
     * Without that mask, a traced probe or one dropped against geometry (the blocked mask) in the
     * brick decides.
     */
    bool BrickNeedsSlot(const ProbeVolumeData& data, uint bx, uint by, uint bz)
    {
      const UVec3 resolution = data.resolution;
      const int brickProbes  = (int) ProbeBrickPool::BrickProbes;
      const bool maskKnown   = data.inBox.size() == data.valid.size();
      const bool blockKnown  = data.blocked.size() == data.valid.size();
      const glm::ivec3 own   = glm::ivec3((int) bx, (int) by, (int) bz) * brickProbes;

      const auto probeIndex  = [&](int x, int y, int z) { return ((size_t) z * resolution.y + y) * resolution.x + x; };

      if (!maskKnown)
      {
        for (int z = own.z; z < own.z + brickProbes; ++z)
        {
          for (int y = own.y; y < own.y + brickProbes; ++y)
          {
            for (int x = own.x; x < own.x + brickProbes; ++x)
            {
              const size_t p = probeIndex(x, y, z);
              if (data.valid[p] != 0 || (blockKnown && data.blocked[p] != 0))
              {
                return true;
              }
            }
          }
        }
        return false;
      }

      bool anyInBox = false;
      for (int z = own.z; z < own.z + brickProbes && !anyInBox; ++z)
      {
        for (int y = own.y; y < own.y + brickProbes && !anyInBox; ++y)
        {
          for (int x = own.x; x < own.x + brickProbes && !anyInBox; ++x)
          {
            anyInBox = data.inBox[probeIndex(x, y, z)] != 0;
          }
        }
      }

      if (!anyInBox)
      {
        return false;
      }

      const int border       = (int) ProbeBrickPool::BrickBorder;
      const glm::ivec3 first = glm::max(own - border, glm::ivec3(0));
      const glm::ivec3 last  = glm::min(own + brickProbes - 1 + border, glm::ivec3(resolution) - 1);
      for (int z = first.z; z <= last.z; ++z)
      {
        for (int y = first.y; y <= last.y; ++y)
        {
          for (int x = first.x; x <= last.x; ++x)
          {
            if (data.valid[probeIndex(x, y, z)] != 0)
            {
              return true;
            }
          }
        }
      }

      return false;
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
          empty += BrickNeedsSlot(data, bx, by, bz) ? 0 : 1;
        }
      }
    }

    return empty;
  }

  bool BuildProbeBrickPool(const ProbeVolumeData& data, ProbeBrickPool& out, String& error)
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

    // A slot is spent on a brick only when the bake measured a probe in its slab (BrickNeedsSlot). A brick whose probes
    // were all filled from a neighbour across open air carries light that another brick already owns; its values still
    // reach the neighbouring slabs through their borders, so no seam opens, but the brick itself costs no VRAM.
    uint nextSlot = 1;
    for (uint bz = 0; bz < out.brickGrid.z; ++bz)
    {
      for (uint by = 0; by < out.brickGrid.y; ++by)
      {
        for (uint bx = 0; bx < out.brickGrid.x; ++bx)
        {
          if (BrickNeedsSlot(data, bx, by, bz))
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
    out.visibility.assign(out.PoolTexels() * ProbeBrickPool::VisibilityWords, ProbeVisibilityOpenWord);
    const UVec3 l1TextureSize   = out.L1TextureSize();
    const bool hasL1            = data.CoefficientCount() >= 4;
    const bool hasVisibility    = data.visibility.size() == probeCount * ProbeBrickPool::VisibilityWords;

    const UVec3 poolTextureSize = out.PoolTextureSize();
    const glm::ivec3 probeGrid((int) resolution.x, (int) resolution.y, (int) resolution.z);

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

                const bool coverage    = !blockedKnown || data.blocked[probe] == 0;
                const glm::ivec3 texel = origin + glm::ivec3((int) sx, (int) sy, (int) sz);
                WritePoolTexel(out.pool, poolTextureSize, texel, dc, coverage);

                // Visibility is the clamped probe's own: a border texel at the volume edge stands for
                // the edge probe, and the lookup measures its offset from that probe too.
                if (hasVisibility)
                {
                  const size_t to   = TexelIndex(poolTextureSize, texel) * ProbeBrickPool::VisibilityWords;
                  const size_t from = probe * ProbeBrickPool::VisibilityWords;
                  for (uint w = 0; w < ProbeBrickPool::VisibilityWords; ++w)
                  {
                    out.visibility[to + w] = data.visibility[from + w];
                  }
                }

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
        (!pool.visibility.empty() && pool.visibility.size() != pool.PoolTexels() * ProbeBrickPool::VisibilityWords) ||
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

    // Version 5: the visibility words, laid out like the pool. A pool built without them writes
    // every direction open, so the file always carries the texture the shader binds.
    const uint64 visibilityCount = (uint64) pool.PoolTexels() * ProbeBrickPool::VisibilityWords;
    WritePod(stream, visibilityCount);
    if (pool.visibility.empty())
    {
      const std::vector<uint> open((size_t) visibilityCount, ProbeVisibilityOpenWord);
      stream.write(reinterpret_cast<const char*>(open.data()), (std::streamsize) (open.size() * sizeof(uint)));
    }
    else
    {
      stream.write(reinterpret_cast<const char*>(pool.visibility.data()),
                   (std::streamsize) (pool.visibility.size() * sizeof(uint)));
    }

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

    // Version 5 carries the visibility words; an older pool reads with every direction open, which
    // is the plain trilinear lookup it was baked for.
    if (version >= 5)
    {
      uint64 visibilityCount = 0;
      if (!reader.Pod(visibilityCount) ||
          visibilityCount != (uint64) pool.PoolTexels() * ProbeBrickPool::VisibilityWords)
      {
        PoolError("Probe brick pool '%s' has a visibility block of the wrong size.", path.c_str());
        return false;
      }

      pool.visibility.resize((size_t) visibilityCount);
      if (!reader.Read(pool.visibility.data(), pool.visibility.size() * sizeof(uint)))
      {
        PoolError("Probe brick pool '%s' ended in its visibility block.", path.c_str());
        return false;
      }
    }
    else
    {
      pool.visibility.assign(pool.PoolTexels() * ProbeBrickPool::VisibilityWords, ProbeVisibilityOpenWord);
    }

    pool.version = ProbeBrickPool::CurrentVersion;
    return true;
  }

  namespace
  {
    /** Where a lookup at `clamped` (uvw in the volume box) reads: the slab, its level and brick. */
    struct ProbeLookupCell
    {
      uint slot        = ProbeBrickPool::SlotNone;
      uint level       = 0;
      glm::ivec3 brick = glm::ivec3(0);
    };

    /**
     * Mirror of ProbeLocate in probeGI.shader. The slab is picked by the nearest probe, so a two tap
     * block that straddles a brick face is read from the slab that owns the near side; the far tap
     * is that slab's border. When the nearest probe's brick is empty any corner's brick serves, the
     * other corners being one probe away and inside its border. A refined base brick then hands
     * the point to the finest brick covering it.
     * @return False when no brick around the point holds a slot.
     */
    bool LocateProbeCell(const ProbeBrickPool& pool, const Vec3& clamped, ProbeLookupCell& out)
    {
      const Vec3 grid(pool.probeGrid);
      const glm::ivec3 last(glm::ivec3(pool.probeGrid) - 1);
      const Vec3 q = glm::clamp(clamped * grid - Vec3(0.5f), Vec3(0.0f), Vec3(last));
      const glm::ivec3 cellIndex(std::floor(q.x), std::floor(q.y), std::floor(q.z));
      const glm::ivec3 nearest = glm::clamp(glm::ivec3(glm::round(q)), glm::ivec3(0), last);

      const auto slotOf        = [&](const glm::ivec3& b) -> uint
      {
        const size_t index = BrickIndex(pool.brickGrid, (uint) b.x, (uint) b.y, (uint) b.z);
        return index < pool.indirection.size() ? pool.indirection[index] : ProbeBrickPool::SlotNone;
      };

      out.brick      = nearest / glm::ivec3((int) ProbeBrickPool::BrickProbes);
      out.slot       = slotOf(out.brick);
      bool viaCorner = false;
      for (int i = 0; i < 8 && out.slot == ProbeBrickPool::SlotNone; ++i)
      {
        const glm::ivec3 corner =
            glm::clamp(cellIndex + glm::ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), glm::ivec3(0), last);
        const glm::ivec3 cornerBrick = corner / glm::ivec3((int) ProbeBrickPool::BrickProbes);
        const uint cornerSlot        = slotOf(cornerBrick);
        if (cornerSlot != ProbeBrickPool::SlotNone)
        {
          out.brick = cornerBrick;
          out.slot  = cornerSlot;
          viaCorner = true;
        }
      }

      if (out.slot == ProbeBrickPool::SlotNone)
      {
        return false;
      }

      out.level =
          ResolveProbeLevel(pool, clamped * grid / (float) ProbeBrickPool::BrickProbes, viaCorner, out.slot, out.brick);
      return out.slot != ProbeBrickPool::SlotNone;
    }
  } // namespace

  // Probe zones
  //////////////////////////////////////////

  ProbeZoneBox MakeProbeZoneBox(const Mat4& localToWorld, const Vec3& localMin, const Vec3& localMax)
  {
    ProbeZoneBox zone;
    zone.worldToLocal = glm::inverse(localToWorld);
    zone.localMin     = localMin;
    zone.localMax     = localMax;
    zone.worldMin     = Vec3(FLT_MAX);
    zone.worldMax     = Vec3(-FLT_MAX);

    for (int i = 0; i < 8; ++i)
    {
      const Vec3 corner((i & 1) ? localMax.x : localMin.x,
                        (i & 2) ? localMax.y : localMin.y,
                        (i & 4) ? localMax.z : localMin.z);
      const Vec3 world = Vec3(localToWorld * Vec4(corner, 1.0f));
      zone.worldMin    = glm::min(zone.worldMin, world);
      zone.worldMax    = glm::max(zone.worldMax, world);
    }

    const Vec3 size = localMax - localMin;
    const Vec3 sides(glm::length(Vec3(localToWorld[0])) * size.x,
                     glm::length(Vec3(localToWorld[1])) * size.y,
                     glm::length(Vec3(localToWorld[2])) * size.z);
    zone.volume      = sides.x * sides.y * sides.z;
    zone.longestSide = glm::max(sides.x, glm::max(sides.y, sides.z));
    return zone;
  }

  uint FindProbeZone(const ProbeZoneBoxArray& zones, const Vec3& worldPos)
  {
    uint found         = ProbeZoneOutside;
    float smallest     = FLT_MAX;
    const size_t count = glm::min(zones.size(), (size_t) MaxProbeZones);
    for (size_t i = 0; i < count; ++i)
    {
      const ProbeZoneBox& zone = zones[i];
      if (zone.volume >= smallest || glm::any(glm::lessThan(worldPos, zone.worldMin)) ||
          glm::any(glm::greaterThan(worldPos, zone.worldMax)))
      {
        continue;
      }

      const Vec3 local = Vec3(zone.worldToLocal * Vec4(worldPos, 1.0f));
      if (glm::all(glm::greaterThanEqual(local, zone.localMin)) && glm::all(glm::lessThanEqual(local, zone.localMax)))
      {
        found    = (uint) i + 1;
        smallest = zone.volume;
      }
    }

    return found;
  }

  bool IsTooLargeForProbeZones(const ProbeZoneBoxArray& zones, const Vec3& worldMin, const Vec3& worldMax)
  {
    const Vec3 size     = worldMax - worldMin;
    const float longest = glm::max(size.x, glm::max(size.y, size.z));
    for (const ProbeZoneBox& zone : zones)
    {
      const bool apart =
          glm::any(glm::lessThan(worldMax, zone.worldMin)) || glm::any(glm::greaterThan(worldMin, zone.worldMax));
      if (!apart && longest >= zone.longestSide)
      {
        return true;
      }
    }

    return false;
  }

  void StampProbeZones(const ProbeBrickPool& pool, const ProbeZoneBoxArray& zones, std::vector<uint16>& texels)
  {
    texels = pool.pool;
    if (pool.Empty() || zones.empty() || texels.size() != pool.PoolTexels() * 4)
    {
      return;
    }

    const Vec3 size             = pool.boxMax - pool.boxMin;
    const UVec3 poolTextureSize = pool.PoolTextureSize();
    const int slab              = (int) ProbeBrickPool::SlabSize;

    const auto stampSlab        = [&](uint slot, uint level, const UVec3& brick) -> void
    {
      if (slot == ProbeBrickPool::SlotNone)
      {
        return;
      }

      const Vec3 grid         = Vec3(pool.probeGrid) * (float) LevelScale(level);
      const Vec3 firstProbe   = Vec3(brick * ProbeBrickPool::BrickProbes) - Vec3((float) ProbeBrickPool::BrickBorder);
      const auto probeToWorld = [&](const Vec3& probe) -> Vec3
      { return Vec3(pool.transform * Vec4(pool.boxMin + (probe + Vec3(0.5f)) / grid * size, 1.0f)); };

      // Most slabs meet no zone, so the point tests are skipped for them. Their covered texels are
      // still written: an older file may hold any positive alpha.
      Vec3 slabMin(FLT_MAX);
      Vec3 slabMax(-FLT_MAX);
      for (int i = 0; i < 8; ++i)
      {
        const Vec3 corner((float) (i & 1), (float) ((i >> 1) & 1), (float) ((i >> 2) & 1));
        const Vec3 world = probeToWorld(firstProbe + corner * (float) (slab - 1));
        slabMin          = glm::min(slabMin, world);
        slabMax          = glm::max(slabMax, world);
      }

      bool meetsZone = false;
      for (const ProbeZoneBox& zone : zones)
      {
        meetsZone = meetsZone || (glm::all(glm::lessThanEqual(slabMin, zone.worldMax)) &&
                                  glm::all(glm::greaterThanEqual(slabMax, zone.worldMin)));
      }

      const size_t slotIndex  = (size_t) slot - 1;
      const glm::ivec3 origin = glm::ivec3((int) (slotIndex % pool.poolGrid.x),
                                           (int) ((slotIndex / pool.poolGrid.x) % pool.poolGrid.y),
                                           (int) (slotIndex / ((size_t) pool.poolGrid.x * pool.poolGrid.y))) *
                                slab;

      for (int z = 0; z < slab; ++z)
      {
        for (int y = 0; y < slab; ++y)
        {
          for (int x = 0; x < slab; ++x)
          {
            uint16& alpha = texels[TexelIndex(poolTextureSize, origin + glm::ivec3(x, y, z)) * 4 + 3];
            if (!ProbeAlphaCovered(alpha))
            {
              continue;
            }

            uint zone = ProbeZoneOutside;
            if (meetsZone)
            {
              zone = FindProbeZone(zones, probeToWorld(firstProbe + Vec3((float) x, (float) y, (float) z)));
            }
            alpha = ProbeHalfFromFloat((float) (zone + 1));
          }
        }
      }
    };

    for (uint bz = 0; bz < pool.brickGrid.z; ++bz)
    {
      for (uint by = 0; by < pool.brickGrid.y; ++by)
      {
        for (uint bx = 0; bx < pool.brickGrid.x; ++bx)
        {
          stampSlab(pool.indirection[BrickIndex(pool.brickGrid, bx, by, bz)], 0, UVec3(bx, by, bz));
        }
      }
    }

    for (const ProbeLevelBrickRef& brick : ListProbeLevelBricks(pool))
    {
      stampSlab(brick.slot, brick.level, brick.brick);
    }
  }

  Vec3 SampleProbeBrickPoolCPU(const ProbeBrickPool& pool,
                               const Vec3& worldPos,
                               const Vec3& geoNormal,
                               float* weightOut,
                               float directional,
                               ProbeSampleTaps* tapsOut,
                               bool visibility,
                               const ProbeZoneFilter& zone)
  {
    if (weightOut != nullptr)
    {
      *weightOut = 0.0f;
    }

    if (tapsOut != nullptr)
    {
      tapsOut->count = 0;
    }

    if (pool.Empty() || pool.indirection.size() != pool.BrickCount())
    {
      return Vec3(0.0f);
    }

    const Vec3 size = pool.boxMax - pool.boxMin;
    if (glm::any(glm::lessThanEqual(size, Vec3(0.0f))))
    {
      return Vec3(0.0f);
    }

    const Vec3 baseGrid(pool.probeGrid);
    const Mat4 invTransform = glm::inverse(pool.transform);
    const Vec3 local        = Vec3(invTransform * Vec4(worldPos, 1.0f));
    const Vec3 uvw          = (local - pool.boxMin) / size;

    // The hand off to the sky fades over half a cell at the volume boundary, in cells of the axis
    // it belongs to. This is also the weight the forward shader blends the probe against the sky
    // with, so zero outside the box.
    const Vec3 edgeCells    = glm::min(uvw, Vec3(1.0f) - uvw) * baseGrid;
    const float weight      = glm::clamp(2.0f * glm::min(edgeCells.x, glm::min(edgeCells.y, edgeCells.z)), 0.0f, 1.0f);
    if (weight <= 0.0f)
    {
      return Vec3(0.0f);
    }

    // The lookup moves ProbeNormalOffset cells along the geometric normal, in cells of the level
    // that covers the surface (zero today, see its comment). The level is found twice because a
    // shift can leave the brick the surface is in; the second answer is the one read.
    ProbeLookupCell cell;
    if (!LocateProbeCell(pool, glm::clamp(uvw, Vec3(0.0f), Vec3(1.0f)), cell))
    {
      return Vec3(0.0f);
    }

    const Vec3 nLocal    = glm::normalize(Vec3(invTransform * Vec4(geoNormal, 0.0f)));
    const Vec3 levelCell = size / (baseGrid * (float) LevelScale(cell.level));
    const float shift    = ProbeNormalOffset * glm::min(levelCell.x, glm::min(levelCell.y, levelCell.z));
    const Vec3 clamped   = glm::clamp((local + nLocal * shift - pool.boxMin) / size, Vec3(0.0f), Vec3(1.0f));
    if (!LocateProbeCell(pool, clamped, cell))
    {
      return Vec3(0.0f);
    }

    const Vec3 grid = baseGrid * (float) LevelScale(cell.level);
    const glm::ivec3 last(glm::ivec3(grid) - 1);
    const glm::ivec3 brickOrigin = cell.brick * (int) ProbeBrickPool::BrickProbes;
    const Vec3 q                 = glm::clamp(clamped * grid - Vec3(0.5f), Vec3(0.0f), Vec3(last));
    glm::ivec3 cellIndex(std::floor(q.x), std::floor(q.y), std::floor(q.z));
    if (cell.level > 0)
    {
      // A finer brick only holds its own probes and a one probe border.
      cellIndex = glm::clamp(cellIndex, brickOrigin - 1, brickOrigin + (int) ProbeBrickPool::BrickProbes - 1);
    }

    const Vec3 frac        = glm::clamp(q - Vec3(cellIndex), Vec3(0.0f), Vec3(1.0f));

    const size_t slotIndex = (size_t) cell.slot - 1;
    const glm::ivec3 poolBrick((int) (slotIndex % pool.poolGrid.x),
                               (int) ((slotIndex / pool.poolGrid.x) % pool.poolGrid.y),
                               (int) (slotIndex / ((size_t) pool.poolGrid.x * pool.poolGrid.y)));
    const glm::ivec3 origin     = poolBrick * (int) ProbeBrickPool::SlabSize;
    const UVec3 poolTextureSize = pool.PoolTextureSize();

    // The point the visibility test measures from: the surface point, in lattice cells of the level,
    // moved ProbeVisibilityNormalBias cells along the normal. Not clamped, so a pixel past the last
    // probe layer keeps its true offset from the edge probe the taps clamp to.
    const bool useVisibility =
        visibility && pool.visibility.size() == pool.PoolTexels() * ProbeBrickPool::VisibilityWords;
    Vec3 nCell              = nLocal * grid / size;
    const float nCellLength = glm::length(nCell);
    nCell                   = nCellLength > 1.0e-6f ? nCell / nCellLength : Vec3(0.0f);
    const Vec3 qVisibility  = (local - pool.boxMin) / size * grid - Vec3(0.5f) + nCell * ProbeVisibilityNormalBias;

    // Trilinear over the eight corners, dropping the probes that carry no value and renormalising
    // what is left, so an empty probe acts as an absent one rather than as a black one. Each tap is
    // weighted by how much its probe sees of the surface, never below ProbeVisibilityMinWeight, so
    // a cell whose every probe is hidden still reads plain trilinear rather than the sky.
    //
    // With a zone filter the taps of the object's zone are summed apart. They answer when there are
    // any; a cell without one falls back to every tap, rather than handing the object to the sky.
    Vec3 sum(0.0f);
    float weightSum = 0.0f;
    Vec3 zoneSum(0.0f);
    float zoneWeightSum = 0.0f;
    for (int i = 0; i < 8; ++i)
    {
      const glm::ivec3 bit(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      const glm::ivec3 probe = glm::clamp(cellIndex + bit, glm::ivec3(0), last);
      const glm::ivec3 rel   = probe - brickOrigin + (int) ProbeBrickPool::BrickBorder;

      Vec3 tap(0.0f);
      uint16 alpha = 0;
      ReadPoolTexel(pool.pool, poolTextureSize, origin + rel, tap, alpha);
      if (!ProbeAlphaCovered(alpha))
      {
        continue;
      }

      const float trilinear =
          (bit.x ? frac.x : 1.0f - frac.x) * (bit.y ? frac.y : 1.0f - frac.y) * (bit.z ? frac.z : 1.0f - frac.z);
      if (trilinear <= 0.0f)
      {
        continue;
      }

      float seen = 1.0f;
      if (useVisibility)
      {
        const size_t index = TexelIndex(poolTextureSize, origin + rel) * ProbeBrickPool::VisibilityWords;
        seen               = ProbeVisibilityWeight(&pool.visibility[index], qVisibility - Vec3(probe));
      }

      const float tapWeight  = trilinear * glm::max(seen, ProbeVisibilityMinWeight);
      const Vec3 light       = tap * ProbeL1Factor(pool, slotIndex, rel, geoNormal, directional);
      sum                   += light * tapWeight;
      weightSum             += tapWeight;

      if (zone.enabled)
      {
        const uint tapZone = (uint) (ProbeFloatFromHalf(alpha) + 0.5f) - 1u;
        const float share =
            (tapZone == zone.from ? 1.0f - zone.blend : 0.0f) + (tapZone == zone.to ? zone.blend : 0.0f);
        zoneSum       += light * tapWeight * share;
        zoneWeightSum += tapWeight * share;
      }

      if (tapsOut != nullptr && tapsOut->count < ProbeSampleTaps::MaxTaps)
      {
        const Vec3 probeLocal               = pool.boxMin + (Vec3(probe) + Vec3(0.5f)) / grid * size;
        tapsOut->positions[tapsOut->count]  = Vec3(pool.transform * Vec4(probeLocal, 1.0f));
        tapsOut->weights[tapsOut->count]    = tapWeight;
        tapsOut->visibility[tapsOut->count] = seen;
        ++tapsOut->count;
      }
    }

    if (zoneWeightSum > 0.0f)
    {
      sum       = zoneSum;
      weightSum = zoneWeightSum;
    }

    // Nothing covered around the point: nothing to read, so the sky keeps it.
    if (weightSum <= 0.0f)
    {
      return Vec3(0.0f);
    }

    if (weightOut != nullptr)
    {
      *weightOut = weight;
    }

    // The taps already carry their L1 factor, so this is the DC evaluation: 0.282095 is Y00. An L1
    // term can undershoot zero for a direction that sees no light, and negative light subtracts.
    return glm::max((sum / weightSum) * 0.282095f, Vec3(0.0f));
  }

} // namespace ToolKit
