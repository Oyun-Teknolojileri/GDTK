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
 * Asking every probe on its own what it sees, through thresholds on a sample of rays, passes a probe
 * in the middle of a rock or under the terrain: it sees open space all around. The grid answers the
 * question once for the whole volume and the same way every time:
 *
 *  - Surface: a voxel a triangle touches. Conservative, so a wall thinner than a voxel still fills
 *    the voxels it passes through, and a gap narrower than one is closed.
 *  - Open: an empty voxel light reaches. A flood fill from the top layer of the grid, which is
 *    raised over the geometry above the box, walks the empty voxels; a second one starts from every
 *    point and spot light and from the side every emissive face looks at, so a closed room with a
 *    light in it is open too.
 *  - Interior: an empty voxel neither fill reached - inside a closed mesh, a thick wall, the
 *    ground, a closed room with no light in it. Watertightness is not needed: a hole wider than a
 *    voxel only lets the fill in.
 *
 * A probe in anything but an Open voxel stands in or right next to geometry. It is measured from the
 * nearest open voxel on its own side when there is one in reach (FindPush) and dropped when there is
 * not, or its light would leak into the other side of the surface. The grid lives only while
 * the bake runs (and in the editor's debug view); nothing of it is written to the pool.
 *
 * Stored sparsely, in blocks of 8x8x8 voxels: a block no triangle touches is all Open or all Interior
 * and takes one table entry, only a block with a surface in it keeps its voxels. The cost follows the
 * surface of the scene rather than the volume of its box, which is what keeps a voxel at a wall's
 * thickness on a box hundreds of metres wide.
 */

#include "BakeScene.h"

#include <atomic>
#include <memory>

namespace ToolKit
{
  namespace LightProbeBake
  {

    /**
     * How the bake places its probes, with the values a bake uses unless it is told otherwise.
     */
    struct ProbePlacementParams
    {
      /**
       * Edge of a placement voxel, in world units: no probe is measured in a voxel a triangle touches,
       * so it is also the margin a probe keeps from a surface, up to a voxel diagonal. Grown on a box
       * that would need too many of them, which widens that margin.
       */
      float voxelSize      = 0.1f;

      /**
       * How far from its lattice position a probe the grid rejects may be measured, in cells; zero drops
       * it. Half a cell is where the next lattice position is as near. voxelPushMax bounds it in world
       * units, since light half a coarse cell away says nothing about the lattice position.
       */
      float voxelPush      = 0.5f;
      float voxelPushMax   = 0.5f;

      /**
       * Voxels a refinement level's cell has to span. A push reaches half a cell, so against voxels as
       * wide as the cell it finds nothing and the level loses the probes along every surface. A region
       * whose cells are too small for the base grid gets a finer grid of its own (BuildRegion), its
       * voxels never wider than voxelSize; zero places every level by the base grid.
       */
      float voxelsPerCell  = 3.0f;

      /**
       * How close to a probe, in cells, a face is the one it was placed on. The neighbour visibility
       * walks past such a face, or a probe resting on a floor would hide everything level with it.
       */
      float surfaceContact = 0.05f;
    };

    /**
     * True when no surface stands between two points. Surfaces light passes through do not count, nor
     * does anything within `endSlack` of `to`.
     */
    bool SegmentIsClear(const BakeScene& scene, const Vec3& from, const Vec3& to, float endSlack);

    /** What a voxel holds. */
    enum class VoxelState : uint8
    {
      /** Empty and reached from the sky or from a light. A probe may stand here. */
      Open,
      /** A triangle passes through it. */
      Surface,
      /** Empty, but closed off from the sky and from every light: inside geometry. */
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

        /** Edge of one voxel, in world units. Grown when the grid would need more than maxBytes. */
        float voxelSize           = 0.1f;

        /** Most memory the grid may take, half of it for the block table and half for the voxels. */
        uint64 maxBytes           = 1ull << 30;

        /** Polled between the steps. May be null. */
        std::atomic<bool>* cancel = nullptr;

        /** Whether the build reports its size and timings in the log. */
        bool verbose              = true;

        /** Whether the build runs on the engine's worker pool. False works without a running engine. */
        bool parallel             = true;
      };

      /**
       * Voxelizes the snapshot's triangles in the box and floods the empty voxels from the sky and from
       * the scene's lights.
       * Surfaces a material marks as passing light are left out, the way the tracer walks through them.
       * @return False with `error` filled when the box is empty or the build was cancelled.
       */
      bool Build(const BakeScene& scene, const Params& params, String& error);

      /**
       * Voxelizes a small box of a scene `coarse` already covers, with finer voxels. The box is too
       * small to see the sky, so the fill starts from the space `coarse` holds open and never enters
       * what it holds interior: a crack only the finer voxels resolve does not open a solid. Runs on the
       * calling thread, for many regions side by side, and reports nothing.
       * @return False with `error` filled when the box is empty or the build was cancelled.
       */
      bool BuildRegion(const BakeScene& scene, const Params& params, const ProbeVoxelGrid& coarse, String& error);

      /** State of the voxel holding a world position. Outside the grid is Open. */
      VoxelState Classify(const Vec3& world) const;

      /** Where a probe standing in a voxel that is not Open can be measured. */
      struct PushResult
      {
        enum class Kind : uint8
        {
          /** No open voxel in reach, or none that is known to be on the probe's own side. */
          None,
          /** The probe stands in air too close to a surface; it sees the new position. */
          SameSide,
          /** The probe stands inside geometry with open space on one side of it only. */
          Buried
        };

        Kind kind     = Kind::None;
        /** Centre of the open voxel to measure at. */
        Vec3 position = Vec3(0.0f);
      };

      /**
       * Nearest open voxel a probe at `world` may be measured at instead, within `reach`.
       *
       * The light it finds there is read by the pixels around `world`, so it must never come from the
       * far side of a wall. A probe in the air takes the nearest open voxel it sees. A probe inside
       * geometry sees none; it is pushed out only when the open voxels around it hang together, as they
       * do over a floor or a stair. Where they fall into two groups the probe is in a wall between two
       * spaces and there is no right side to take.
       */
      PushResult FindPush(const BakeScene& scene, const Vec3& world, float reach) const;

      /** Voxels along the edge of a block. */
      static constexpr uint BlockSize = 8;

      /** Blocks along each axis; Dims() is BlockSize times this. */
      const UVec3& BlockDims() const { return m_blockDims; }

      /** Whether every voxel of a block has the same state, and which. A block with a surface is not uniform. */
      bool IsUniformBlock(const UVec3& block, VoxelState& state) const;

      /** Bytes the table and the voxels take. */
      uint64 MemoryUsage() const;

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

      /**
       * Lights and emissive faces that opened space the sky does not reach: a closed room lit from
       * inside counts each light in it that started a fill of its own.
       */
      uint64 m_litSeeds      = 0;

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
      /**
       * The voxels of a block with a surface in it: a word per z layer, bit y * BlockSize + x.
       * A voxel in neither mask is Interior.
       */
      struct Block
      {
        /** Voxels a triangle touches. */
        uint64 surface[BlockSize] = {};
        /** Empty voxels the sky reaches. */
        uint64 open[BlockSize]    = {};
      };

      /** Table values of the uniform blocks; anything above is an index into m_blocks past them. */
      static constexpr uint OpenBlock       = 0;
      static constexpr uint InteriorBlock   = 1;
      static constexpr uint FirstMixedBlock = 2;

      size_t BlockIndex(const UVec3& block) const
      {
        return ((size_t) block.z * m_blockDims.y + block.y) * m_blockDims.x + block.x;
      }

      /**
       * Marks the voxels the triangles touch.
       * @param candidates The triangles to look at, null for all of the scene's.
       * @return False when the blocks would take more than `maxBlocks`, with the marking left unfinished.
       */
      bool MarkSurfaces(const BakeScene& scene,
                        const Params& params,
                        size_t maxBlocks,
                        const UIntArray* candidates = nullptr);

      /** Fills the counts of each state from the blocks. */
      void CountStates();

      /** Opens the empty voxels the sky reaches from the top layer. False when it was cancelled. */
      bool FloodOpen(const Params& params);

      /**
       * Opens the empty voxels a point or spot light, or the front of an emissive face, reaches and the
       * sky did not. False when it was cancelled.
       */
      bool FloodFromLights(const BakeScene& scene, const Params& params);

      /**
       * Opens the voxels of the block at `at` that `light` reaches through its `face`, in ReadFace
       * order, and queues the block when that opened anything.
       */
      void EnterBlock(const UVec3& at, int face, uint64 light, std::vector<UVec3>& queue);

      /** Opens one empty voxel and queues its block. False when the voxel is not Interior. */
      bool OpenVoxel(const UVec3& voxel, std::vector<UVec3>& queue);

      /** Passes the open voxels of the queued blocks on to their neighbours. False when it was cancelled. */
      bool Spread(std::vector<UVec3>& queue, const Params& params);

      /** Spreads a block's open voxels through its empty ones. */
      static void FloodBlock(Block& block);

     private:
      Vec3 m_origin     = Vec3(0.0f);
      UVec3 m_dims      = UVec3(0);
      UVec3 m_blockDims = UVec3(0);
      float m_voxelSize = 0.0f;

      /** What each block of the grid is, x fastest. */
      std::vector<uint> m_table;

      /** The blocks with a surface in them. */
      std::vector<Block> m_blocks;
    };

    typedef std::shared_ptr<const ProbeVoxelGrid> ProbeVoxelGridPtr;

  } // namespace LightProbeBake
} // namespace ToolKit
