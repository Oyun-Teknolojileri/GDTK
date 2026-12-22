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
 * single sampler because a 16 sampler device leaves the default fragment shader no room for three.
 *
 * Visibility travels in a third texture, RGBA32UI, laid out exactly like the pool (same slab, same texel):
 * for each of a probe's 26 lattice neighbours, how far along the step to it the first surface is, in
 * 4 bits (see ProbeVisibilityWeight). The lookup weighs each tap by whether the pixel is in front of
 * the geometry its probe sees in that direction, so a wall thinner than a cell stops the light
 * without the lattice having to be refined down to it.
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
     * refinement levels, 5 the visibility texture. Version 3 files still load, as pools without
     * levels; version 3 and 4 files load with every direction open (ProbeVisibilityOpenWord).
     */
    static constexpr uint CurrentVersion  = 5;

    /** Children per axis a brick splits into at each level. The shader has the same constant. */
    static constexpr uint LevelSplit      = 3;

    /** Deepest level the table can name: the level and the sub table depth travel in two bits. */
    static constexpr uint MaxLevels       = 3;

    /** Probes along one axis of a brick. */
    static constexpr uint BrickProbes     = 8;

    /** Texels of border a slab carries on each side. */
    static constexpr uint BrickBorder     = 1;

    /** Probes along one axis of a slab, border included. */
    static constexpr uint SlabSize        = BrickProbes + 2 * BrickBorder;

    /** Indirection value of a cell that owns no pool slot. */
    static constexpr uint SlotNone        = 0;
    /** L1 slabs per slotted brick: one per colour channel, red first. */
    static constexpr uint L1Channels      = 3;

    /** 32 bit words of visibility per probe: 26 directions of 4 bits, then the ProbeBakeStatus in 4; 20 bits unused. */
    static constexpr uint VisibilityWords = 4;

    uint version                          = CurrentVersion;

    /** World transform of the volume box, the bake's own. */
    Mat4 transform                        = Mat4(1.0f);

    /** The box in the volume's local space. */
    Vec3 boxMin                           = Vec3(0.0f);
    Vec3 boxMax                           = Vec3(0.0f);

    /** Probes along each axis. Always `brickGrid * BrickProbes`. */
    UVec3 probeGrid                       = UVec3(0);

    /** Bricks along each axis. */
    UVec3 brickGrid                       = UVec3(0);

    /** Bricks along each axis of the packed 3D pool; every axis is a cube rounded side. */
    UVec3 poolGrid                        = UVec3(0);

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
     * RGBA32UI texels of the visibility texture, laid out like `pool` (same grid, same slab
     * origins): VisibilityWords per texel, the 26 neighbour distances of the probe as 4 bit codes
     * (see EncodeProbeVisibility). Size is `PoolTexels() * VisibilityWords`.
     */
    std::vector<uint> visibility;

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

    /** GPU bytes of the probe data: the RGBA16F pool, the RGBA8 L1 and the RGBA32UI visibility texture. */
    size_t PoolBytes() const
    {
      return PoolTexels() * (4 * sizeof(uint16) + VisibilityWords * sizeof(uint)) + L1Texels() * 4;
    }

    /** Texels along each axis of the L1 3D texture. */
    UVec3 L1TextureSize() const { return UVec3(l1Grid.x * SlabSize, l1Grid.y * SlabSize, l1Grid.z * SlabSize); }

    /** Texels along each axis of the pool 3D texture. */
    UVec3 PoolTextureSize() const { return UVec3(poolGrid.x * SlabSize, poolGrid.y * SlabSize, poolGrid.z * SlabSize); }

    size_t StoredBytes() const
    {
      return (indirection.size() + refinedOf.size() + refinedTable.size()) * sizeof(uint) +
             pool.size() * sizeof(uint16) + l1.size() + visibility.size() * sizeof(uint);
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

  // Neighbour visibility
  //////////////////////////////////////////

  /**
   * Directions a probe records the distance to geometry in: the step to each of its 26 lattice
   * neighbours (6 faces, 12 edges, 8 corners).
   *
   * Why these 26 and not 8. A pixel in a cell lies in one octant of each corner probe. Projected
   * onto the unit cube around the probe (lattice units, Chebyshev norm), it falls on one face of
   * that octant, and the face is spanned by four of the steps: the axis, two face diagonals and the
   * body diagonal. For a plane in front of the probe, the inverse hit distance along a cube point d
   * is n.d / h, linear in d, so a bilinear blend of the four inverse distances is exact for any
   * wall or floor; one value per octant could only kill a probe beside a floor or miss a wall.
   */
  constexpr uint ProbeVisibilityDirections  = 26;

  /** Distance steps of a direction: codes 0..14 are a hit, ProbeVisibilityOpen is no hit within the step. */
  constexpr uint ProbeVisibilitySteps       = 15;

  /** The code of a direction in which nothing stands before the neighbour. */
  constexpr uint ProbeVisibilityOpen        = 15;

  /** A word with every direction open: what an older pool without visibility reads as. */
  constexpr uint ProbeVisibilityOpenWord    = 0xffffffffu;

  /**
   * How far the visibility test moves the pixel along its geometric normal, in cells of the level
   * that covers it. Zero: the test measures from the surface point itself.
   *
   * It used to be 0.2, to put a baked face clearly in front of the probes that see it. Baked faces
   * take their light from the lightmap, and on a character the shift does harm: the sole of a foot
   * looks at the floor and a hand on a wall looks at the wall, so the test point moved through them
   * and read the bright probes behind. probeGI.shader uses the same constant.
   */
  constexpr float ProbeVisibilityNormalBias = 0.0f;

  /** Width, in cells, of the ramp from a visible to a hidden tap around the hit distance. */
  constexpr float ProbeVisibilityBand       = 0.1f;

  /**
   * Weight a hidden tap keeps. Never zero, so a cell whose every probe is hidden reads plain
   * trilinear again - what the lookup did before visibility - instead of handing the pixel to the
   * sky, which is what the old wall snap's empty sums did.
   */
  constexpr float ProbeVisibilityMinWeight  = 1.0e-4f;

  /** The direction index, 0..25, of a step to a neighbour; each component -1, 0 or 1, not all zero. */
  TK_API uint ProbeVisibilityDirection(const glm::ivec3& step);

  /** The step a direction index stands for. */
  TK_API glm::ivec3 ProbeVisibilityStep(uint direction);

  /**
   * The 4 bit code of a hit at `fraction` of the step to the neighbour: floor(fraction * 15),
   * ProbeVisibilityOpen at 1 or beyond (nothing before the neighbour).
   */
  TK_API uint EncodeProbeVisibility(float fraction);

  /** One direction's code out of a probe's words. */
  TK_API uint ProbeVisibilityCode(const uint words[ProbeBrickPool::VisibilityWords], uint direction);

  /** Writes one direction's code into a probe's words. */
  TK_API void SetProbeVisibilityCode(uint words[ProbeBrickPool::VisibilityWords], uint direction, uint code);

  // Bake status
  //////////////////////////////////////////

  /**
   * What the bake did with a probe, for the editor's status view. It travels in bits of the
   * visibility words no direction uses, so it takes no memory of its own and no shader reads it.
   */
  enum class ProbeBakeStatus : uint
  {
    /** Measured at its lattice position. */
    Traced           = 0,
    /** Measured at a nearby open position, its own being in or against geometry. */
    Pushed           = 1,
    /** Not measured, copied from the nearest traced probe. */
    Filled           = 2,
    /** The outer layer of a level brick, rewritten with the coarser level next to it. */
    Blended          = 3,
    /** No value: against a surface with no open position in reach. */
    DroppedSurface   = 4,
    /** No value: inside geometry, or no position light can be measured at. */
    DroppedInterior  = 5,
    /** No value: geometry stands between it and the probe it would be filled from. */
    DroppedWalledOff = 6,
    /** A bake from before the status was recorded: the bits read as the open word's ones. */
    Unknown          = 15
  };

  /** The status in a probe's visibility words. */
  TK_API ProbeBakeStatus GetProbeBakeStatus(const uint words[ProbeBrickPool::VisibilityWords]);

  /** Writes the status into a probe's visibility words, the directions untouched. */
  TK_API void SetProbeBakeStatus(uint words[ProbeBrickPool::VisibilityWords], ProbeBakeStatus status);

  /** Largest push the visibility words can hold along an axis, in lattice cells of the probe's level. */
  constexpr float ProbePushRange = 0.5f;

  /**
   * How far from its lattice position a Pushed probe was measured, along the volume's own axes, in
   * lattice cells of the probe's level. For the editor's point view: like the status it takes bits no
   * direction uses and no shader reads it. Zero for a bake from before it was recorded.
   */
  TK_API Vec3 GetProbePushOffset(const uint words[ProbeBrickPool::VisibilityWords]);

  /**
   * Writes the push into a probe's visibility words, the directions and the status untouched. Six bits
   * an axis, clamped to ProbePushRange.
   */
  TK_API void SetProbePushOffset(uint words[ProbeBrickPool::VisibilityWords], const Vec3& offset);

  /**
   * How much a probe sees of a point, 0..1, from the probe's visibility words.
   *
   * @param offset The point minus the probe, in lattice cells of the probe's level. The caller
   *               already moved the point ProbeVisibilityNormalBias cells along its normal.
   * The offset is projected onto the cube of the probe's neighbours, the four steps around that
   * point are blended bilinearly as inverse distances (exact for a plane), and the point is hidden
   * when it is farther than that distance, with a ProbeVisibilityBand ramp. probeGI.shader does the
   * same arithmetic.
   */
  TK_API float ProbeVisibilityWeight(const uint words[ProbeBrickPool::VisibilityWords], const Vec3& offset);

  /**
   * Reads one probe's value out of the pool, following the indirection and the slab border.
   * @return Whether the probe's brick holds a slot. `coverage` says whether the probe carries a
   * value, and `status`, when not null, takes what the bake did with it. `push`, when not null, takes
   * GetProbePushOffset of a Pushed probe and zero for any other.
   */
  TK_API bool ReadProbeBrickPoolProbe(const ProbeBrickPool& pool,
                                      const UVec3& probe,
                                      Vec3& dc,
                                      bool& coverage,
                                      ProbeBakeStatus* status = nullptr,
                                      Vec3* push              = nullptr);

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

  /**
   * One probe's visibility words straight from a dense bake grid, clamped to it like
   * ReadProbeVolumeTexels; every direction open when the grid carries no visibility.
   */
  TK_API void ReadProbeVolumeVisibility(const ProbeVolumeData& data,
                                        const glm::ivec3& probe,
                                        uint words[ProbeBrickPool::VisibilityWords]);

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
                                     bool& coverage,
                                     ProbeBakeStatus* status = nullptr,
                                     Vec3* push              = nullptr);

  /** A brick a refinement adds: the level, its brick coordinates on that level's lattice, its slab. */
  struct ProbeLevelBrick
  {
    uint level  = 0;
    UVec3 brick = UVec3(0);
    /** SlabSize^3 RGBA16F texels, z, y, x order. */
    std::vector<uint16> texels;
    /** L1Channels slabs of SlabSize^3 RGBA8 texels, red first. */
    std::vector<ubyte> l1;
    /** SlabSize^3 texels of VisibilityWords each, z, y, x order. Empty reads as every direction open. */
    std::vector<uint> visibility;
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

  /** Bytes the pool, L1 and visibility textures take for this many slotted bricks, packing included. */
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

  // Probe zones
  //////////////////////////////////////////

  /** Zone id of a probe or an object that is in no zone. */
  constexpr uint ProbeZoneOutside = 0;

  /**
   * Most zones a scene can have. The id travels in the pool's half float alpha as id + 1, and a half
   * holds every integer up to 2048.
   */
  constexpr uint MaxProbeZones    = 1023;

  /** A zone's box, ready for point tests. Its id is its index in the list plus one. */
  struct ProbeZoneBox
  {
    Mat4 worldToLocal = Mat4(1.0f);
    Vec3 localMin     = Vec3(0.0f);
    Vec3 localMax     = Vec3(0.0f);
    /** World space bounds of the box, for quick rejection. */
    Vec3 worldMin     = Vec3(0.0f);
    Vec3 worldMax     = Vec3(0.0f);
    /** World volume; the smallest zone owns an overlap. */
    float volume      = 0.0f;
    /** Longest side in world units, see IsTooLargeForProbeZones. */
    float longestSide = 0.0f;

    bool operator==(const ProbeZoneBox& other) const
    {
      return worldToLocal == other.worldToLocal && localMin == other.localMin && localMax == other.localMax;
    }

    bool operator!=(const ProbeZoneBox& other) const { return !(*this == other); }
  };

  typedef std::vector<ProbeZoneBox> ProbeZoneBoxArray;

  /** Builds a zone from a box in the local space of `localToWorld`. */
  TK_API ProbeZoneBox MakeProbeZoneBox(const Mat4& localToWorld, const Vec3& localMin, const Vec3& localMax);

  /** Id of the smallest zone that holds the point, ProbeZoneOutside when none does. */
  TK_API uint FindProbeZone(const ProbeZoneBoxArray& zones, const Vec3& worldPos);

  /**
   * Whether an object is too large to belong to one side of a zone: its box touches a zone and is at
   * least as long as it. A building or a terrain without a lightmap spans both sides, so it reads
   * every probe, as it does without zones.
   */
  TK_API bool IsTooLargeForProbeZones(const ProbeZoneBoxArray& zones, const Vec3& worldMin, const Vec3& worldMax);

  /**
   * Copies the pool's texels with every covered probe's zone written in its alpha as id + 1. The
   * pool itself, and so the .pbs file, stays free of zones. Border texels are stamped by their own
   * lattice position, like the probes they repeat.
   */
  TK_API void StampProbeZones(const ProbeBrickPool& pool, const ProbeZoneBoxArray& zones, std::vector<uint16>& texels);

  /**
   * Which probes a lookup may read: the zone it is leaving, the zone it is entering and how far
   * between the two it is, 0..1. Disabled, it reads them all.
   */
  struct ProbeZoneFilter
  {
    bool enabled = false;
    uint from    = ProbeZoneOutside;
    uint to      = ProbeZoneOutside;
    float blend  = 1.0f;

    bool operator==(const ProbeZoneFilter& other) const
    {
      return enabled == other.enabled && from == other.from && to == other.to && blend == other.blend;
    }

    bool operator!=(const ProbeZoneFilter& other) const { return !(*this == other); }
  };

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
    /** World positions of the lattice probes, not of the positions a pushed probe was traced at. */
    Vec3 positions[MaxTaps];
    float weights[MaxTaps];
    /** What the neighbour visibility made of each tap, 0..1, already folded into `weights`. */
    float visibility[MaxTaps];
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
   * @param visibility Whether the taps are weighted by the neighbour visibility, as the shader
   *                   does; false reads plain trilinear, there to compare.
   * @param zone Zones the lookup may read. The pool has to carry the stamp of StampProbeZones.
   */
  TK_API Vec3 SampleProbeBrickPoolCPU(const ProbeBrickPool& pool,
                                      const Vec3& worldPos,
                                      const Vec3& geoNormal,
                                      float* weightOut            = nullptr,
                                      float directional           = 1.0f,
                                      ProbeSampleTaps* tapsOut    = nullptr,
                                      bool visibility             = true,
                                      const ProbeZoneFilter& zone = ProbeZoneFilter());

} // namespace ToolKit
