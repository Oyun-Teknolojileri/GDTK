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
 * divided by pi, the same quantity the dense path stored first), and alpha is one plus the packed
 * six bit neighbour visibility mask divided by 1024. 1.0 is exactly representable in FP16 and its
 * ulp is 2^-10, so the 64 mask values come back exactly through a texelFetch; the shader never
 * filters the alpha. Alpha zero means the probe carries no value at all, which is how a blocked
 * probe is dropped instead of read as black.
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
    /** Bump when the binary layout of `SaveProbeBrickPool` changes. */
    static constexpr uint CurrentVersion = 1;

    /** Probes along one axis of a brick. */
    static constexpr uint BrickProbes    = 8;

    /** Texels of border a slab carries on each side. */
    static constexpr uint BrickBorder    = 1;

    /** Probes along one axis of a slab, border included. */
    static constexpr uint SlabSize       = BrickProbes + 2 * BrickBorder;

    /** Indirection value of a cell that owns no pool slot. */
    static constexpr uint SlotNone       = 0;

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

    size_t BrickCount() const { return (size_t) brickGrid.x * brickGrid.y * brickGrid.z; }

    size_t SlottedBrickCount() const;

    size_t EmptyBrickCount() const { return BrickCount() - SlottedBrickCount(); }

    size_t PoolTexels() const { return (size_t) poolGrid.x * poolGrid.y * poolGrid.z * SlabSize * SlabSize * SlabSize; }

    size_t PoolBytes() const { return PoolTexels() * 4 * sizeof(uint16); }

    /** Texels along each axis of the pool 3D texture. */
    UVec3 PoolTextureSize() const { return UVec3(poolGrid.x * SlabSize, poolGrid.y * SlabSize, poolGrid.z * SlabSize); }

    size_t StoredBytes() const { return indirection.size() * sizeof(uint) + pool.size() * sizeof(uint16); }

    bool Empty() const { return indirection.empty() || pool.empty(); }
  };

  // Half float and packed alpha helpers
  //////////////////////////////////////////

  /** Converts a float to its IEEE 754 binary16 bit pattern, round to nearest even. */
  TK_API uint16 ProbeHalfFromFloat(float value);

  /** Converts an IEEE 754 binary16 bit pattern back to a float. */
  TK_API float ProbeFloatFromHalf(uint16 value);

  /**
   * Packs coverage and the six bit visibility mask into the pool alpha channel.
   *
   * A covered probe is `1 + mask / 1024`; an uncovered one is zero. Both the value and every mask
   * step land exactly on an FP16 representable number, so a texelFetch returns the mask without
   * rounding. See the file comment.
   */
  TK_API uint16 PackProbeAlpha(bool coverage, uint8 visibilityMask);

  /**
   * Unpacks the visibility mask from a pool alpha value.
   * @return False when the texel carries no probe value (`alpha <= 0.5`); the mask is then zero.
   */
  TK_API bool UnpackProbeAlpha(uint16 alpha, uint8& visibilityMask);

  /** Reads one probe's value out of the pool, following the indirection and the slab border. */
  TK_API bool ReadProbeBrickPoolProbe(const ProbeBrickPool& pool,
                                      const UVec3& probe,
                                      Vec3& dc,
                                      bool& coverage,
                                      uint8& visibilityMask);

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

  /** Bytes the pool texture takes for this many slotted bricks, packing included. */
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
   * @param visibility One entry per probe, six bits: -x, +x, -y, +y, -z, +z. Empty leaves every
   *                   mask at its boundary value, which is all bits set inside the grid.
   * @param out The pool to fill.
   * @param error Named reason when the request is refused.
   */
  TK_API bool BuildProbeBrickPool(const ProbeVolumeData& data,
                                  const std::vector<uint8>& visibility,
                                  ProbeBrickPool& out,
                                  String& error);

  /** Writes the pool to `path` in the `.pbs` binary format. */
  TK_API bool SaveProbeBrickPool(const String& path, const ProbeBrickPool& pool);

  /** Reads a pool written by SaveProbeBrickPool. */
  TK_API bool LoadProbeBrickPool(const String& path, ProbeBrickPool& pool);

  // CPU mirror of the shader
  //////////////////////////////////////////

  /**
   * CPU copy of `ProbeIrradiance` in probeGI.shader: the same indirection fetch, the same eight
   * texelFetch taps, the same manual trilinear weights, the same coverage and renormalisation.
   *
   * It exists so the addressing can be tested without a GPU, and so a baked file can be sampled
   * headless. It is deliberately not an independent implementation of the pool: the test that
   * matters is that the shader arithmetic and this one agree on the same bytes.
   *
   * @param weightOut The edge fade the shader returns as the volume weight, 0 outside the box.
   */
  TK_API Vec3 SampleProbeBrickPoolCPU(const ProbeBrickPool& pool,
                                      const Vec3& worldPos,
                                      const Vec3& geoNormal,
                                      float* weightOut = nullptr);

} // namespace ToolKit
