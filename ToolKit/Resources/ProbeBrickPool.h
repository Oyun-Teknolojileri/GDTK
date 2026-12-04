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
 * that slab instead; a pixel with no slotted brick at any corner of its cell falls back to the sky. Filled probes still travel in the border of a
 * neighbouring slab, so dropping an air brick does not open a seam; it only stops paying VRAM for
 * light nothing samples.
 *
 * Pool texels are RGBA16F: rgb is the DC spherical harmonic of the probe (already convolved and
 * divided by pi, the same quantity the dense path stored first), and alpha carries whether the
 * probe holds a value and where the first surface stands on the way to each of its three +axis
 * neighbours (see PackProbeAlpha). The alpha is a bit pattern, not a quantity: it is always a
 * normal FP16 number, which a texelFetch returns exactly and packHalf2x16 turns back into the same
 * bits, so the shader never filters it. Alpha zero means an empty texel.
 *
 * The directional (L1) term travels in a second texture, RGBA8: three slabs per slotted brick, one
 * per colour channel, holding that channel's L1 vector divided by its DC term (see
 * EncodeProbeL1). The shader evaluates E / pi = DC * (1 + 2 * dot(s, n)) per channel. Without it
 * a probe touching a surface reads the surface itself in half its sphere and comes out darker
 * than the room; with it the surface's normal weights the side the light comes from. It is a
 * separate texture because the pool's alpha already carries the walls, and a single sampler
 * because the default fragment shader has only two free sampler slots on a 16 unit device.
 *
 * The indirection table is one R32F texel per brick cell, slot zero meaning "no brick". It is a
 * separate texture rather than another pool layer: a half float cannot hold a slot number above
 * 2048 without rounding to an even integer, which reads a neighbouring brick and shows up as a
 * checkerboard exactly one brick wide.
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
    /** Bump when the binary layout of `SaveProbeBrickPool` changes. 3 added the L1 texture. */
    static constexpr uint CurrentVersion = 3;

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
      return indirection.size() * sizeof(uint) + pool.size() * sizeof(uint16) + l1.size();
    }

    bool Empty() const { return indirection.empty() || pool.empty() || l1.empty(); }
  };

  // Half float and packed alpha helpers
  //////////////////////////////////////////

  /** Converts a float to its IEEE 754 binary16 bit pattern, round to nearest even. */
  TK_API uint16 ProbeHalfFromFloat(float value);

  /** Converts an IEEE 754 binary16 bit pattern back to a float. */
  TK_API float ProbeFloatFromHalf(uint16 value);

  /**
   * Positions a wall field can name between a probe and its +axis neighbour. A field is 0 when
   * nothing stands between them, or 1..ProbeWallSteps for a surface in that slice of the cell.
   */
  constexpr uint ProbeWallSteps = 30;

  /**
   * How far a pixel is moved along its normal, in cells, before it is compared with a wall. A
   * surface lying in the wall's own plane then lands on its own side despite the quantisation.
   */
  constexpr float ProbeWallBias = 0.05f;

  /**
   * The smallest normal component on an axis for a face to count as a wall across that axis when
   * the lookup falls back: the fallbacks then keep to the face's side of it. A wall face tilted a few
   * degrees also separates the pair on the axes it lies along, and keeping to those sides left a
   * fallback with nothing to read.
   */
  constexpr float ProbeFaceAxisMin = 0.5f;

  /** Wall field for a surface `fraction` of a cell past the probe; 0 (open) at 1 and beyond. */
  TK_API uint ProbeWallFieldFromFraction(float fraction);

  /** Where a wall field puts the surface, as a fraction of the cell. Field 0 is never asked. */
  TK_API float ProbeWallFraction(uint field);

  /** Packs the +x, +y and +z wall fields of a probe, five bits each. */
  TK_API uint16 PackProbeWalls(uint x, uint y, uint z);

  /** The wall field of one axis out of PackProbeWalls. */
  TK_API uint ProbeWallField(uint16 walls, int axis);

  /**
   * Packs coverage and the three wall fields into the pool alpha channel.
   *
   * The 31^3 field combinations are numbered `x + 31 y + 961 z` and the number is written as a
   * normal FP16 bit pattern: exponent `1 + n / 1024`, mantissa `n % 1024`, never above exponent 30,
   * so it is never a denormal, an infinity or a NaN, and a texelFetch hands back the exact bits.
   * The sign is the coverage: positive for a probe that carries a value, negative for one that
   * does not. An uncovered probe keeps its walls, because the geometry is there whether or not the
   * bake could measure light at the probe.
   */
  TK_API uint16 PackProbeAlpha(bool coverage, uint16 walls);

  /**
   * Unpacks the walls from a pool alpha value.
   * @return Whether the texel carries a probe value. An empty texel (zero) is uncovered and open.
   */
  TK_API bool UnpackProbeAlpha(uint16 alpha, uint16& walls);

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
   * value; an uncovered probe in a slotted brick still reads its walls.
   */
  TK_API bool ReadProbeBrickPoolProbe(const ProbeBrickPool& pool,
                                      const UVec3& probe,
                                      Vec3& dc,
                                      bool& coverage,
                                      uint16& walls);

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
   * @param walls One entry per probe, PackProbeWalls: where the first surface stands on the way to
   *              each +axis neighbour. Empty leaves every probe open.
   * @param out The pool to fill.
   * @param error Named reason when the request is refused.
   */
  TK_API bool BuildProbeBrickPool(const ProbeVolumeData& data,
                                  const std::vector<uint16>& walls,
                                  ProbeBrickPool& out,
                                  String& error);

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
    /** The eight cell corners, or the 4x4x4 ring of the last fallback. */
    static constexpr int MaxTaps = 64;

    int count = 0;
    /** World positions of the lattice probes, not of the positions a relocated probe was traced at. */
    Vec3 positions[MaxTaps];
    float weights[MaxTaps];
  };

  /**
   * CPU copy of `ProbeIrradiance` in probeGI.shader: the same indirection fetch, the same eight
   * texelFetch taps, the same manual trilinear weights, the same coverage and renormalisation.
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
                                      float* weightOut          = nullptr,
                                      float directional         = 1.0f,
                                      ProbeSampleTaps* tapsOut  = nullptr);

} // namespace ToolKit
