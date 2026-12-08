/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ProbeBrickPool.h
 *
 * Sparse GPU block of baked light probes, and the `.pbs` file it travels in.
 *
 * A brick is an 8x8x8 block of probes. The pool stores each brick as a bordered 10x10x10 slab, so
 * the eight taps a trilinear sample needs stay inside one slab: the border texel across a brick
 * face holds the neighbouring brick's real edge probe, and at the volume boundary it holds the
 * brick's own edge probe. Nothing in the shader ever has to gather from two bricks.
 *
 * The pool is sparse. A brick with no traced probe, and none dropped against geometry, gets no
 * slot: its indirection entry stays zero. A cell that straddles its face into a slotted brick reads
 * that slab instead; a pixel with no slotted brick at any corner of its cell falls back to the sky. Filled probes still
 * travel in the border of a neighbouring slab, so dropping an air brick does not open a seam; it only stops paying VRAM
 * for light nothing samples.
 *
 * Pool texels are RGBA16F: rgb is the DC spherical harmonic of the probe (already convolved and
 * divided by pi, the same quantity the dense path stored first), and alpha says whether the probe
 * holds a value (see PackProbeAlpha): positive for a probe the lookup reads, zero for one it drops.
 *
 * The directional (L1) term travels in a second texture, RGBA8: three slabs per slotted brick, one
 * per colour channel, holding that channel's L1 vector divided by its DC term (see
 * EncodeProbeL1). The shader evaluates E / pi = DC * (1 + 2 * dot(s, n)) per channel. Without it
 * a probe touching a surface reads the surface itself in half its sphere and comes out darker
 * than the room; with it the surface's normal weights the side the light comes from. It is a
 * single sampler because the default fragment shader has only two free sampler slots on a 16 unit
 * device.
 *
 * The indirection table is one R32F texel per brick cell, slot zero meaning "no brick". It is a
 * separate texture rather than another pool layer: a half float cannot hold a slot number above
 * 2048 without rounding to an even integer, which reads a neighbouring brick and shows up as a
 * checkerboard exactly one brick wide.
 *
 * Levels. Where the base lattice reads a surface wrong, the bake adds finer bricks: each level
 * divides the spacing by LevelSplit (3), so a base brick splits into 27 children of 8^3 probes, and
 * so on down to MaxLevels. A finer brick is an ordinary slab in the same pool; only the table that
 * finds it is two levels deep:
 *
 * - the base table, one entry per base brick: either the brick's slab (level 0), or a sub table of
 *   its own when some of it is refined;
 * - a sub table splits its base brick into n^3 cells, n = LevelSplit^depth for the deepest level
 *   in that brick, and names for every cell the finest brick that covers it and its level.
 *
 * A lookup therefore costs at most two dependent fetches, and the table only grows where the volume
 * is refined: a flat table at the finest spacing would be 27^3 entries per base brick everywhere.
 * See PackProbeIndirection for the encoding the GPU reads.
 */

#include "ProbeVolume.h"
#include "Types.h"

#include <vector>

namespace ToolKit
{

  /**
   * A sparse pool of bordered probe bricks, ready to upload as a 3D texture pair.
   *
   * The bake fills this from its dense `ProbeVolumeData`; the runtime only reads it. `probeGrid`
   * is always a whole number of bricks per axis, and the volume box is divided by it, so one brick
   * covers exactly `probeGrid / brickGrid` probes of the box.
   */
  struct TK_API ProbeBrickPool
  {
    /**
     * Bump when the binary layout of `SaveProbeBrickPool` changes. 3 added the L1 texture, 4 the
     * refinement levels. Version 3 files still load, as pools without levels.
     */
    static constexpr uint CurrentVersion = 4;

    /** Children per axis a brick splits into at each level. The shader has the same constant. */
    static constexpr uint LevelSplit     = 3;

    /** Deepest level the table can name: the level and the sub table depth travel in two bits. */
    static constexpr uint MaxLevels      = 3;

    /** Probes along one axis of a brick. */
    static constexpr uint BrickProbes    = 8;

    /** Texels of border a slab carries on each side. */
    static constexpr uint BrickBorder    = 1;

    /** Probes along one axis of a slab, border included. */
    static constexpr uint SlabSize       = BrickProbes + 2 * BrickBorder;

    /** Indirection value of a cell that owns no pool slot. */
    static constexpr uint SlotNone       = 0;
    /** L1 slabs per slotted brick: one per colour channel, red first. */
    static constexpr uint L1Channels     = 3;

    uint version                         = CurrentVersion;

    /** World transform of the volume box, the bake's own. */
    Mat4 transform                       = Mat4(1.0f);

    /** The box in the volume's local space. */
    Vec3 boxMin                          = Vec3(0.0f);
    Vec3 boxMax                          = Vec3(0.0f);

    /** Probes along each axis. Always `brickGrid * BrickProbes`. */
    UVec3 probeGrid                      = UVec3(0);

    /** Bricks along each axis. */
    UVec3 brickGrid                      = UVec3(0);

    /** Bricks along each axis of the packed 3D pool; every axis is a cube rounded side. */
    UVec3 poolGrid                       = UVec3(0);

    /**
     * One entry per brick cell, in z, y, x order. A non zero value is `slot + 1`, so slot zero -
     * the first pool brick - is not the same as "no brick". See SlotNone.
     */
    std::vector<uint> indirection;

    /**
     * RGBA16F texels, one `uint16` per channel, in the order the GPU uploads them: z slice major,
     * then rows of `poolGrid.x * SlabSize`, then x. Size is `PoolTexels() * 4`.
     */
    std::vector<uint16> pool;

    /** Slabs along each axis of the packed L1 texture, which holds `L1Channels` slabs per slot. */
    UVec3 l1Grid = UVec3(0);

    /**
     * RGBA8 texels of the L1 texture, laid out like `pool`. Slot `s`, channel `c` is slab
     * `s * L1Channels + c` of `l1Grid`. xyz is the channel's L1 vector over its DC term, encoded by
     * EncodeProbeL1; w is unused. Size is `L1Texels() * 4`.
     */
    std::vector<ubyte> l1;

    /**
     * Per base brick, in the order of `indirection`: 0 when the brick is not refined, otherwise
     * `offset * 4 + depth`, with `offset` the brick's sub table in `refinedTable` and `depth` the
     * deepest level in it (1..MaxLevels). Empty when the pool has no levels.
     */
    std::vector<uint> refinedOf;

    /**
     * The sub tables, one after the other. A sub table is a header - the base brick's own entry,
     * `(slot + 1) * 4` - and then n^3 entries in z, y, x order, n = LevelSplit^depth, each
     * `(slot + 1) * 4 + level` for the finest brick that covers that cell.
     */
    std::vector<uint> refinedTable;

    /** Deepest level any brick of the pool is at; 0 without levels. */
    uint levelCount = 0;

    size_t BrickCount() const { return (size_t) brickGrid.x * brickGrid.y * brickGrid.z; }

    size_t SlottedBrickCount() const;

    size_t EmptyBrickCount() const { return BrickCount() - SlottedBrickCount(); }

    size_t PoolTexels() const { return (size_t) poolGrid.x * poolGrid.y * poolGrid.z * SlabSize * SlabSize * SlabSize; }

    size_t L1Texels() const { return (size_t) l1Grid.x * l1Grid.y * l1Grid.z * SlabSize * SlabSize * SlabSize; }

    /** GPU bytes of the probe data: the RGBA16F pool and the RGBA8 L1 texture. */
    size_t PoolBytes() const { return PoolTexels() * 4 * sizeof(uint16) + L1Texels() * 4; }

    /** Texels along each axis of the L1 3D texture. */
    UVec3 L1TextureSize() const { return UVec3(l1Grid.x * SlabSize, l1Grid.y * SlabSize, l1Grid.z * SlabSize); }

    /** Texels along each axis of the pool 3D texture. */
    UVec3 PoolTextureSize() const { return UVec3(poolGrid.x * SlabSize, poolGrid.y * SlabSize, poolGrid.z * SlabSize); }

    size_t StoredBytes() const
    {
      return (indirection.size() + refinedOf.size() + refinedTable.size()) * sizeof(uint) +
             pool.size() * sizeof(uint16) + l1.size();
    }

    /** Slots the pool uses, base and levels: the highest slot any table names. */
    size_t UsedSlotCount() const;

    bool Empty() const { return indirection.empty() || pool.empty() || l1.empty(); }
  };

  // Half float and packed alpha helpers
  //////////////////////////////////////////

  /** Converts a float to its IEEE 754 binary16 bit pattern, round to nearest even. */
  TK_API uint16 ProbeHalfFromFloat(float value);

  /** Converts an IEEE 754 binary16 bit pattern back to a float. */
  TK_API float ProbeFloatFromHalf(uint16 value);

  /**
   * How far the lookup moves along the surface's geometric normal before it samples, in cells of the
   * level that covers the surface. Zero: the lookup reads the probes around the surface point itself.
   *
   * It used to be half a cell, to keep the trilinear footprint on the surface's own side of a wall half
   * a cell thick. A face looking at a thin wall from closer than a cell then sampled past that wall
   * and read only the probes behind it, which lit the whole face with one flat, bright value. Without
   * the shift such a face blends both sides, a gradient rather than a patch; thin geometry still
   * leaks, which the bake answers by refining there and a lightmap answers properly.
   *
   * probeGI.shader uses the same constant, and the refinement samples the pool through
   * SampleProbeBrickPoolCPU, so the bake and the screen must agree on it.
   */
  constexpr float ProbeNormalOffset      = 0.0f;

  /** The alpha of a covered probe: 1.0 as a half. Older bakes wrote any positive number. */
  constexpr uint16 ProbeAlphaCoveredBits = 0x3c00;

  /**
   * The pool alpha for a probe: ProbeAlphaCoveredBits when it carries a value, zero when the lookup
   * must drop it. The shader tests the sign only.
   */
  TK_API uint16 PackProbeAlpha(bool coverage);

  /**
   * Largest a channel's L1 vector can be against its DC term, for light that is never negative:
   * |Y1| <= 0.488603 against Y00 = 0.282095, times the 2/3 the cosine convolution leaves on band
   * one. Dividing by it puts every physical ratio in [-1, 1], and makes the evaluation
   * DC * (1 + 2 * dot(s, n)), since 0.488603 / 0.282095 * ProbeL1RatioMax is exactly 2.
   */
  constexpr float ProbeL1RatioMax = 1.1547005f;

  /**
   * One component of a channel's L1 over DC ratio, already divided by ProbeL1RatioMax, as a byte:
   * 128 + 127 * s, so zero is exact. Clamped to [-1, 1]; denoising or a noisy trace can overshoot.
   */
  TK_API ubyte EncodeProbeL1(float ratio);

  /** The ratio EncodeProbeL1 wrote. The shader reads the byte as unorm and does the same. */
  TK_API float DecodeProbeL1(ubyte value);

  /** Whether a pool alpha value belongs to a probe that carries a value. */
  TK_API bool ProbeAlphaCovered(uint16 alpha);

  /**
   * Reads one probe's value out of the pool, following the indirection and the slab border.
   * @return Whether the probe's brick holds a slot. `coverage` says whether the probe carries a
   * value.
   */
  TK_API bool ReadProbeBrickPoolProbe(const ProbeBrickPool& pool, const UVec3& probe, Vec3& dc, bool& coverage);

  /**
   * The table the shader reads, as R32F values laid out linearly (z slice major) in a 3D texture of
   * `size`: the base table first, one entry per base brick, then the sub tables.
   *
   * A base entry is `(slot + 1) * 4` for a brick read at level 0, `(BrickCount() + offset) * 4 + depth`
   * for a refined one - the index of its sub table's header in this same texture, and the depth -
   * and 0 for no brick. Sub table entries are copied as they are. Every value is an integer below
   * 2^24, which a float holds exactly.
   *
   * @return False when the table is too large for exact floats.
   */
  TK_API bool PackProbeIndirection(const ProbeBrickPool& pool, std::vector<float>& values, UVec3& size);

  /**
   * One probe's raw texels, for copying a probe between pools: the RGBA16F pool texel and the three
   * RGBA8 L1 texels. Probes outside the grid are clamped to it.
   * @return Whether the probe's brick holds a slot; an empty texel and a neutral L1 otherwise.
   */
  TK_API bool ReadProbeBrickPoolTexels(const ProbeBrickPool& pool,
                                       const glm::ivec3& probe,
                                       uint16 texel[4],
                                       ubyte l1[ProbeBrickPool::L1Channels][4]);

  /**
   * One probe's texels straight from a dense bake grid, converted the way BuildProbeBrickPool
   * converts them: the RGBA16F texel (DC, coverage) and the three RGBA8 L1 texels. Probes outside the
   * grid are clamped to it. Unlike reading the pool BuildProbeBrickPool makes, a probe filled from a
   * neighbour in a brick that earned no slot still has its value here.
   */
  TK_API void ReadProbeVolumeTexels(const ProbeVolumeData& data,
                                    const glm::ivec3& probe,
                                    uint16 texel[4],
                                    ubyte l1[ProbeBrickPool::L1Channels][4]);

  /** A level brick the pool holds: its table value (slot + 1), level and place on that level's lattice. */
  struct ProbeLevelBrickRef
  {
    uint slot   = 0;
    uint level  = 0;
    UVec3 brick = UVec3(0);
  };

  /** Every brick of the pool's levels, each once, read back from the sub tables. */
  TK_API std::vector<ProbeLevelBrickRef> ListProbeLevelBricks(const ProbeBrickPool& pool);

  /**
   * Reads one probe of a slab by its table value (slot + 1) and its place in the brick, 0..7 per
   * axis: the level counterpart of ReadProbeBrickPoolProbe.
   */
  TK_API bool ReadProbeBrickPoolSlab(const ProbeBrickPool& pool,
                                     uint slot,
                                     const UVec3& local,
                                     Vec3& dc,
                                     bool& coverage);

  /** A brick a refinement adds: the level, its brick coordinates on that level's lattice, its slab. */
  struct ProbeLevelBrick
  {
    uint level  = 0;
    UVec3 brick = UVec3(0);
    /** SlabSize^3 RGBA16F texels, z, y, x order. */
    std::vector<uint16> texels;
    /** L1Channels slabs of SlabSize^3 RGBA8 texels, red first. */
    std::vector<ubyte> l1;
  };

  /**
   * Adds finer bricks to a base pool: repacks the pool and L1 textures with the new slabs after the
   * base ones (base slots keep their numbers) and builds the sub tables. A brick whose parent is not
   * in the pool, or that lies outside the volume, is refused.
   *
   * The levels are then stitched, coarse first: where a finer brick meets a region a coarser level
   * answers, its outer probes and its border take the coarser level's trilinear reading at their
   * positions, so the light does not step at the face; a border probe with a brick of its own level
   * behind it copies that brick's probe, as the base pool's borders do.
   */
  TK_API bool AddProbeBrickLevels(ProbeBrickPool& pool, const std::vector<ProbeLevelBrick>& bricks, String& error);

  // Bake side
  //////////////////////////////////////////

  /**
   * Pool packing for a brick count: the smallest cube rounded 3D grid that holds it.
   *
   * Exposed because the editor and the bake both have to answer "does this volume fit the device"
   * before a single probe is traced, and the answer is this grid times the slab size.
   */
  TK_API UVec3 PackProbeBrickPoolGrid(size_t brickCount);

  /**
   * Most probes a bake grid may have. The bake holds the grid densely while it traces - around a
   * hundred bytes a probe across its working arrays - so this bounds the memory of the machine
   * baking it to a couple of gigabytes, whatever the pool ends up keeping.
   */
  constexpr size_t MaxBakeProbes = (size_t) 1 << 24;

  /** Bytes the pool and L1 textures take for this many slotted bricks, packing included. */
  TK_API size_t ProbeBrickPoolBytes(size_t slottedBricks);

  /**
   * Most slotted bricks whose pool fits in budgetBytes, packing included; the inverse of
   * ProbeBrickPoolBytes. Zero when not even one brick fits.
   */
  TK_API size_t ProbeBrickPoolBricksWithin(size_t budgetBytes);

  /**
   * Probes per axis of a lattice that covers `size` at exactly `spacing`.
   *
   * The spacing is what the author asked for and it is kept: each axis gets as many probes as it
   * takes to cover the box, rounded up to a whole number of 8 probe bricks, and the box is what
   * grows - to `resolution * spacing` - rather than the spacing shrinking to fit the box. A box that
   * already is that size gets the same resolution back, so baking twice does not grow it twice.
   */
  TK_API UVec3 ProbeLatticeFor(const Vec3& size, float spacing);

  /** Bricks with no traced probe and none dropped against geometry, which own no pool slot. */
  TK_API size_t CountEmptyProbeBricks(const ProbeVolumeData& data);

  /**
   * Packs a dense baked grid into the sparse brick pool.
   *
   * A brick owns a slot when at least one of its probes was traced or was dropped against geometry
   * (the bake's blocked mask): either means a surface in the brick samples it. The probes themselves are
   * written with coverage from the bake's blocked mask: a filled probe still holds a value and
   * stays covered, while a walled off one is cleared to alpha zero so the shader drops it.
   *
   * The resolution has to be a whole number of bricks per axis. The bake rounds it up before
   * tracing, because a probe grid that does not divide into bricks leaves the last cell reaching
   * past the volume box.
   *
   * @param data Dense grid the bake produced, after its fill.
   * @param out The pool to fill.
   * @param error Named reason when the request is refused.
   */
  TK_API bool BuildProbeBrickPool(const ProbeVolumeData& data, ProbeBrickPool& out, String& error);

  /** Writes the pool to `path` in the `.pbs` binary format. */
  TK_API bool SaveProbeBrickPool(const String& path, const ProbeBrickPool& pool);

  /** Reads a pool written by SaveProbeBrickPool. */
  TK_API bool LoadProbeBrickPool(const String& path, ProbeBrickPool& pool);

  // CPU mirror of the shader
  //////////////////////////////////////////

  /**
   * The probes a CPU lookup read and the weight each carried, before the renormalisation. The bake
   * uses it to ask whether a surface's lookup reads a probe it can not see, which is the leak the
   * refinement exists to remove.
   */
  struct ProbeSampleTaps
  {
    /** The eight cell corners. */
    static constexpr int MaxTaps = 8;

    int count                    = 0;
    /** World positions of the lattice probes, not of the positions a relocated probe was traced at. */
    Vec3 positions[MaxTaps];
    float weights[MaxTaps];
  };

  /**
   * CPU copy of `ProbeIrradiance` in probeGI.shader: the same normal offset, the same indirection
   * fetch, the same eight texelFetch taps, the same manual trilinear weights, the same coverage and
   * renormalisation.
   *
   * It exists so the addressing can be tested without a GPU, and so a baked file can be sampled
   * headless. It is deliberately not an independent implementation of the pool: the test that
   * matters is that the shader arithmetic and this one agree on the same bytes.
   *
   * @param weightOut The edge fade the shader returns as the volume weight, 0 outside the box.
   * @param directional How much of the L1 term applies, the shader's probeParams.w: 0 is the DC
   *                    term alone. geoNormal stands in for the shading normal, there is no normal map.
   * @param tapsOut When not null, the probes the lookup read and their weights.
   */
  TK_API Vec3 SampleProbeBrickPoolCPU(const ProbeBrickPool& pool,
                                      const Vec3& worldPos,
                                      const Vec3& geoNormal,
                                      float* weightOut         = nullptr,
                                      float directional        = 1.0f,
                                      ProbeSampleTaps* tapsOut = nullptr);

} // namespace ToolKit
