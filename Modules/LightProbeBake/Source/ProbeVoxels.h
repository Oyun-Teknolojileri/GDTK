/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ProbeVoxels.h
 *
 * A voxel occupancy grid of the bake snapshot, for deciding where a probe may stand.
 *
 * The ray test in ProbeValidity.h asks every probe on its own what it sees, through thresholds on a
 * sample of rays; a probe in the middle of a rock or under the terrain sees open space all around and
 * passes. The grid answers the same question once for the whole volume and the same way every time:
 *
 *  - Surface: a voxel a triangle touches. Conservative, so a wall thinner than a voxel still fills
 *    the voxels it passes through, and a gap narrower than one is closed.
 *  - Open: an empty voxel the sky reaches. A flood fill from the top layer of the grid, which is
 *    raised over the geometry above the box, walks the empty voxels.
 *  - Interior: an empty voxel the fill did not reach - inside a closed mesh, a thick wall, the
 *    ground. Watertightness is not needed: a hole wider than a voxel only lets the fill in.
 *
 * A probe in anything but an Open voxel is dropped: it stands in or right next to geometry, where the
 * light it would measure leaks into the side of the surface that reads it. The grid lives only while
 * the bake runs (and in the editor's debug view); nothing of it is written to the pool.
 */

#include "BakeScene.h"

#include <atomic>
#include <memory>

namespace ToolKit
{
  namespace LightProbeBake
  {

    /** What a voxel holds. */
    enum class VoxelState : uint8
    {
      /** Empty and reached from the sky. A probe may stand here. */
      Open,
      /** A triangle passes through it. */
      Surface,
      /** Empty, but closed off from the sky: inside geometry. */
      Interior
    };

    class ProbeVoxelGrid
    {
     public:
      /** What to build. */
      struct Params
      {
        /** World space box the probes the grid decides lie in. Raised over the geometry above it. */
        Vec3 boxMin               = Vec3(0.0f);
        Vec3 boxMax               = Vec3(0.0f);

        /** Edge of one voxel, in world units. Grown when the box would need more than maxVoxels. */
        float voxelSize           = 0.1f;

        /** Most voxels the grid may hold; two bits each. */
        uint64 maxVoxels          = 1ull << 29;

        /** Polled between the steps. May be null. */
        std::atomic<bool>* cancel = nullptr;

        /** Whether the build reports its size and timings in the log. */
        bool verbose              = true;
      };

      /**
       * Voxelizes the snapshot's triangles in the box and floods the empty voxels from the sky.
       * Surfaces a material marks as passing light are left out, the way the tracer walks through them.
       * @return False with `error` filled when the box is empty or the build was cancelled.
       */
      bool Build(const BakeScene& scene, const Params& params, String& error);

      /** State of the voxel holding a world position. Outside the grid is Open. */
      VoxelState Classify(const Vec3& world) const;



      /** State of a voxel by its coordinates, which must be inside Dims(). */
      VoxelState At(uint x, uint y, uint z) const;

      bool Empty() const { return m_dims.x == 0; }

      /** World position of the grid's minimum corner. */
      const Vec3& Origin() const { return m_origin; }

      /** Voxels along each axis. */
      const UVec3& Dims() const { return m_dims; }

      /** Edge of one voxel, in world units. */
      float VoxelSize() const { return m_voxelSize; }

      /** World centre of a voxel. */
      Vec3 Centre(uint x, uint y, uint z) const;

      /** Voxels of each state, counted by the build. */
      uint64 m_surfaceCount  = 0;
      uint64 m_openCount     = 0;
      uint64 m_interiorCount = 0;

      /**
       * True when the flood fill reached so little of the empty space that the sky was taken to be
       * closed off (a dome over the scene, a sealed box), and every empty voxel was made Open instead.
       */
      bool m_skyClosed       = false;

      /** Seconds the build took. */
      double m_seconds       = 0.0;

     private:
      size_t WordIndex(uint x, uint y, uint z) const { return ((size_t) z * m_dims.y + y) * m_rowWords + (x >> 6); }

      static uint64 Bit(uint x) { return 1ull << (x & 63u); }

      bool Test(const std::vector<uint64>& bits, uint x, uint y, uint z) const
      {
        return (bits[WordIndex(x, y, z)] & Bit(x)) != 0;
      }

     private:
      Vec3 m_origin     = Vec3(0.0f);
      UVec3 m_dims      = UVec3(0);
      float m_voxelSize = 0.0f;

      /** 64 bit words per row along x; rows start on a word, so a z slab owns its words. */
      uint m_rowWords   = 0;

      /** One bit per voxel a triangle touches. */
      std::vector<uint64> m_surface;

      /** One bit per empty voxel the sky reaches. */
      std::vector<uint64> m_open;
    };

    typedef std::shared_ptr<const ProbeVoxelGrid> ProbeVoxelGridPtr;

  } // namespace LightProbeBake
} // namespace ToolKit
