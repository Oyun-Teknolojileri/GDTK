/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ShadowReceiverMask.h Header for DepthGridView and ShadowReceiverMask.
 */

#include "GeometryTypes.h"
#include "Types.h"

#include <array>
#include <vector>

namespace ToolKit
{

  /**
   * The depth grid of a frame, in the view that is being culled: for every block of the screen the distance along the
   * view axis to the farthest thing the picture shows there. Row major, the first block is the bottom left one.
   */
  struct DepthGridView
  {
    const float* depth   = nullptr; //!< Null when no grid is in hand.
    const uint8* covered = nullptr; //!< Blocks that hold a distance. Null when every block does.
    int width            = 0;
    int height           = 0;
    Vec2 blocksOnScreen  = Vec2(0.0f); //!< Size of the screen in blocks; the edge of the screen can cut the last one.
    Mat4 viewProj        = Mat4(1.0f);
    float nearClip       = 0.1f;
  };

  /**
   * The part of a directional shadow map the picture reads.
   *
   * A cascade covers everything the light reaches in its slice of the view, but the picture only looks a shadow up
   * for the surfaces it shows. In a street most of the slice is behind the walls, and a caster whose shadow falls
   * there is drawn for nothing. The depth grid bounds what the picture shows: along the rays through a block nothing
   * is visible past the block's distance. This class sweeps those ray bundles over the shadow map and keeps, for
   * every cell of a coarse grid on the map, how far from the light the visible space reaches. A caster matters only
   * if it starts nearer to the light than that in one of the cells it covers.
   *
   * It can only err towards drawing: a bundle holds the empty space in front of the surface as well, so whatever
   * floats in it - a translucent surface, an object that has just moved there - finds its shadows, and a block the
   * grid knows nothing about counts as open all the way.
   */
  class TK_API ShadowReceiverMask
  {
   public:
    /**
     * Takes what the picture shows this frame, for the shadow maps the mask is built for next.
     * @param grid is the depth grid in the view of the frame.
     * @param view is the view matrix of the frame.
     * @param projection is its projection matrix, a perspective one.
     */
    void SetVisibleDepth(const DepthGridView& grid, const Mat4& view, const Mat4& projection);

    /**
     * Builds the mask of one shadow map.
     * @param lightProjectView is the orthographic projection view matrix the map is drawn and read with.
     * @param lightDirection is the direction the light travels, normalized.
     * @param nearDistance is the distance along the view axis where the surfaces that read the map start.
     * @param farDistance is the distance where they end.
     * @param filterReach is how far next to a texel the filters read, as a fraction of the map's size.
     */
    void Build(const Mat4& lightProjectView,
               const Vec3& lightDirection,
               float nearDistance,
               float farDistance,
               float filterReach);

    /**
     * True when nothing in the picture can read the shadow of a caster in the map the mask was built for.
     * @param casterBox is the world space bounding box of the caster.
     */
    bool IsShadowUnseen(const BoundingBox& casterBox) const;

   private:
    /** Cells of the mask on each axis. A map of 512 texels has 8 texels to a cell. */
    static constexpr int MaskSize   = 64;

    /** Tile sizes the grid is walked with. A tile of level n is 2 ^ n blocks wide. */
    static constexpr int LevelCount = 5;

    /** The farthest distance among the blocks of every tile of one size. */
    struct TileLevel
    {
      std::vector<float> farthest;
      int width  = 0;
      int height = 0;
    };

    /** Adds the space a tile shows past @p from: as one bundle of rays while that is narrow on the map, and as the four
     *  tiles below where it is not. */
    void AddTile(int level, int x, int y, float from);

    /**
     * Adds the rays through a square of the screen between two distances. They are at most a cell wide on the map.
     * @param left is the first column of blocks, or a part of one.
     * @param bottom is the first row.
     * @param blocks is the size of the square.
     */
    void AddRays(float left, float bottom, float blocks, float from, float to);

    /** Spreads every cell to the ones around it, which is how far a bundle reaches past the cells it was added to. */
    void WidenCells();

    std::array<TileLevel, LevelCount> m_levels;

    /** Rays of the view in world space, scaled to one unit along the view axis: the one through the bottom left
     *  corner of the screen, and what a block to the right and a block up add to it. */
    Vec3 m_eye            = ZERO;
    Vec3 m_cornerRay      = ZERO;
    Vec3 m_rayPerColumn   = ZERO;
    Vec3 m_rayPerRow      = ZERO;
    Vec2 m_blocksOnScreen = Vec2(0.0f);

    /** The same rays in the space of the mask: x and y in cells, z the distance from the light. */
    Vec3 m_maskEye        = ZERO;
    Vec3 m_maskCornerRay  = ZERO;
    Vec3 m_maskPerColumn  = ZERO;
    Vec3 m_maskPerRow     = ZERO;

    /** Rows of the world to mask transform, the offset in w. */
    Vec4 m_worldToMask[3];

    float m_farDistance = 0.0f;
    float m_cellReach   = 0.0f; //!< Reach of the shadow filter in cells.
    float m_depthMargin = 0.0f; //!< World units a caster has to start behind the visible space to be left out.
    float m_blockGrowth = 0.0f; //!< Cells a block's bundle gets wider for every unit of distance.

    /** How far from the light the visible space reaches in every cell. */
    std::array<float, MaskSize * MaskSize> m_deepest;
  };

} // namespace ToolKit
