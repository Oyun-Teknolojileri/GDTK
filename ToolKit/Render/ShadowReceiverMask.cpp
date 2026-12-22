/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ShadowReceiverMask.h"

#include "Profiler.h"

#include <limits>

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    /** Distance of a block the grid knows nothing about: open as far as anybody asks. */
    constexpr float OpenDistance  = std::numeric_limits<float>::max();

    /** A cell no visible space reaches. */
    constexpr float UnseenCell    = std::numeric_limits<float>::lowest();

    /**
     * How far behind the visible space a caster has to start to be left out, in reaches of the shadow filter.
     *
     * What lies behind the visible surfaces, seen from the light, casts no shadow on them, but the blur mixes its depth
     * into the edges of the shadows that fall there. Within the reach of the filter a surface gets this much deeper at
     * most, unless the light grazes it. Measured on the city scene at 957 x 541: without a margin up to 200 pixels of a
     * frame changed. With this one the pictures were the same, for 3 percent more triangles. What is left shows with
     * the sun at 15 degrees, up to 35 pixels at the rim of a thin arch with nothing behind it for a long way.
     */
    constexpr float DepthPerReach = 10.0f;

    /**
     * The cell a position falls into, along one axis of a mask with @p size cells. The map is read clamped to its edge,
     * so whatever is outside belongs to the cell at the edge. The order of the comparisons sends a position that is not
     * a number to cell 0.
     */
    int ToCell(float position, int size)
    {
      const float last   = float(size - 1);
      const float inside = position > 0.0f ? position : 0.0f;
      return int(inside < last ? inside : last);
    }
  } // namespace

  void ShadowReceiverMask::SetVisibleDepth(const DepthGridView& grid, const Mat4& view, const Mat4& projection)
  {
    TK_PROFILE_FUNCTION();

    const Mat4 viewToWorld = glm::inverse(view);
    const Vec3 right       = Vec3(viewToWorld[0]) / projection[0][0];
    const Vec3 up          = Vec3(viewToWorld[1]) / projection[1][1];

    m_blocksOnScreen       = grid.blocksOnScreen;
    m_eye                  = Vec3(viewToWorld[3]);
    m_cornerRay            = -Vec3(viewToWorld[2]) - right - up;
    m_rayPerColumn         = right * (2.0f / grid.blocksOnScreen.x);
    m_rayPerRow            = up * (2.0f / grid.blocksOnScreen.y);

    const size_t count     = size_t(grid.width) * size_t(grid.height);
    TileLevel& blocks      = m_levels[0];
    blocks.width           = grid.width;
    blocks.height          = grid.height;
    blocks.farthest.resize(count);

    float* distances = blocks.farthest.data();
    for (size_t i = 0; i < count; ++i)
    {
      distances[i] = grid.covered == nullptr || grid.covered[i] ? grid.depth[i] : OpenDistance;
    }

    for (int level = 1; level < LevelCount; ++level)
    {
      const TileLevel& below = m_levels[level - 1];
      TileLevel& tiles       = m_levels[level];
      tiles.width            = (below.width + 1) / 2;
      tiles.height           = (below.height + 1) / 2;
      tiles.farthest.resize(size_t(tiles.width) * size_t(tiles.height));

      float* farthest = tiles.farthest.data();
      for (int y = 0; y < tiles.height; ++y)
      {
        const float* row     = below.farthest.data() + size_t(y) * 2 * size_t(below.width);
        const float* nextRow = y * 2 + 1 < below.height ? row + below.width : row;
        for (int x = 0; x < tiles.width; ++x)
        {
          const int column     = x * 2;
          const int nextColumn = column + 1 < below.width ? column + 1 : column;
          *farthest++ =
              glm::max(glm::max(row[column], row[nextColumn]), glm::max(nextRow[column], nextRow[nextColumn]));
        }
      }
    }
  }

  void ShadowReceiverMask::Build(const Mat4& lightProjectView,
                                 const Vec3& lightDirection,
                                 float nearDistance,
                                 float farDistance,
                                 float filterReach)
  {
    TK_PROFILE_FUNCTION();

    // The projection is orthographic, so the way into the mask is the same for points and for rays, but for the
    // offset. X and y follow the texture coordinates the map is read with, z stays in world units.
    constexpr float halfSize = float(MaskSize) * 0.5f;
    for (int axis = 0; axis < 2; ++axis)
    {
      const Vec3 row(lightProjectView[0][axis], lightProjectView[1][axis], lightProjectView[2][axis]);
      m_worldToMask[axis] = Vec4(row, lightProjectView[3][axis] + 1.0f) * halfSize;
    }
    m_worldToMask[2]     = Vec4(lightDirection, 0.0f);

    const auto rayToMask = [this](const Vec3& ray) -> Vec3
    {
      return Vec3(glm::dot(Vec3(m_worldToMask[0]), ray),
                  glm::dot(Vec3(m_worldToMask[1]), ray),
                  glm::dot(Vec3(m_worldToMask[2]), ray));
    };

    m_maskEye       = rayToMask(m_eye) + Vec3(m_worldToMask[0].w, m_worldToMask[1].w, 0.0f);
    m_maskCornerRay = rayToMask(m_cornerRay);
    m_maskPerColumn = rayToMask(m_rayPerColumn);
    m_maskPerRow    = rayToMask(m_rayPerRow);

    // World size of the map, along its longer side.
    const float mapSize =
        float(MaskSize) / glm::min(glm::length(Vec3(m_worldToMask[0])), glm::length(Vec3(m_worldToMask[1])));
    m_cellReach         = filterReach * float(MaskSize);
    m_depthMargin       = filterReach * mapSize * DepthPerReach;
    m_farDistance       = farDistance;

    const Vec3 perBlock = glm::abs(m_maskPerColumn) + glm::abs(m_maskPerRow);
    m_blockGrowth       = glm::max(perBlock.x, perBlock.y);

    m_deepest.fill(UnseenCell);

    constexpr int topLevel = LevelCount - 1;
    const TileLevel& tiles = m_levels[topLevel];
    for (int y = 0; y < tiles.height; ++y)
    {
      for (int x = 0; x < tiles.width; ++x)
      {
        AddTile(topLevel, x, y, nearDistance);
      }
    }

    WidenCells();
  }

  void ShadowReceiverMask::AddTile(int level, int x, int y, float from)
  {
    const TileLevel& tiles = m_levels[level];
    const float farthest   = glm::min(tiles.farthest[size_t(y) * size_t(tiles.width) + size_t(x)], m_farDistance);
    if (farthest <= from)
    {
      return;
    }

    const float blocks = float(1 << level);
    const float growth = blocks * m_blockGrowth;
    if (level == 0)
    {
      // Nothing is left to split but the block itself, which a small viewport can show wider than a cell.
      const int parts      = glm::clamp(int(glm::ceil(growth * farthest)), 1, MaskSize);
      const float partSize = 1.0f / float(parts);
      for (int partY = 0; partY < parts; ++partY)
      {
        for (int partX = 0; partX < parts; ++partX)
        {
          AddRays(float(x) + float(partX) * partSize, float(y) + float(partY) * partSize, partSize, from, farthest);
        }
      }

      return;
    }

    // One bundle for as long as it is at most a cell wide, its parts would end up in the same cells. The four tiles
    // below take over from there.
    const float to = glm::min(farthest, 1.0f / growth);
    if (to > from)
    {
      AddRays(float(x) * blocks, float(y) * blocks, blocks, from, to);
      from = to;
    }

    if (farthest <= from)
    {
      return;
    }

    const TileLevel& below = m_levels[level - 1];
    const int endX         = glm::min(x * 2 + 2, below.width);
    const int endY         = glm::min(y * 2 + 2, below.height);
    for (int childY = y * 2; childY < endY; ++childY)
    {
      for (int childX = x * 2; childX < endX; ++childX)
      {
        AddTile(level - 1, childX, childY, from);
      }
    }
  }

  void ShadowReceiverMask::AddRays(float left, float bottom, float blocks, float from, float to)
  {
    // The ray in the middle stands for the bundle, and the deepest one for its distance from the light.
    const float columns = (glm::min(left + blocks, m_blocksOnScreen.x) - left) * 0.5f;
    const float rows    = (glm::min(bottom + blocks, m_blocksOnScreen.y) - bottom) * 0.5f;
    const Vec3 middle   = m_maskCornerRay + m_maskPerColumn * (left + columns) + m_maskPerRow * (bottom + rows);
    const float deepest = middle.z + glm::abs(m_maskPerColumn.z) * columns + glm::abs(m_maskPerRow.z) * rows;

    // Pieces of at most a cell. A piece goes into the cell its middle is in, so all of it is there or in a cell next to
    // that, see WidenCells. The rays stay on the map, the limit is only there for a projection that is broken.
    const float cells   = (to - from) * glm::max(glm::abs(middle.x), glm::abs(middle.y));
    const int pieces    = int(glm::clamp(glm::ceil(cells), 1.0f, float(MaskSize * 2)));
    const float length  = (to - from) / float(pieces);

    float positionX     = m_maskEye.x + (from + length * 0.5f) * middle.x;
    float positionY     = m_maskEye.y + (from + length * 0.5f) * middle.y;
    float depth         = m_maskEye.z + (deepest > 0.0f ? from + length : from) * deepest;

    const float stepX   = length * middle.x;
    const float stepY   = length * middle.y;
    const float stepZ   = length * deepest;
    float* deepestCells = m_deepest.data();
    for (int i = 0; i < pieces; ++i)
    {
      float& cell  = deepestCells[ToCell(positionY, MaskSize) * MaskSize + ToCell(positionX, MaskSize)];
      cell         = cell < depth ? depth : cell;

      positionX   += stepX;
      positionY   += stepY;
      depth       += stepZ;
    }
  }

  void ShadowReceiverMask::WidenCells()
  {
    std::array<float, MaskSize * MaskSize> wide;

    // Along the rows, then along the columns.
    const float* source = m_deepest.data();
    float* target       = wide.data();
    for (int y = 0; y < MaskSize; ++y, source += MaskSize, target += MaskSize)
    {
      target[0]            = glm::max(source[0], source[1]);
      target[MaskSize - 1] = glm::max(source[MaskSize - 2], source[MaskSize - 1]);
      for (int x = 1; x < MaskSize - 1; ++x)
      {
        target[x] = glm::max(glm::max(source[x - 1], source[x]), source[x + 1]);
      }
    }

    target = m_deepest.data();
    for (int y = 0; y < MaskSize; ++y, target += MaskSize)
    {
      const float* row   = wide.data() + size_t(y) * size_t(MaskSize);
      const float* below = y > 0 ? row - MaskSize : row;
      const float* above = y < MaskSize - 1 ? row + MaskSize : row;
      for (int x = 0; x < MaskSize; ++x)
      {
        target[x] = glm::max(glm::max(below[x], row[x]), above[x]);
      }
    }
  }

  bool ShadowReceiverMask::IsShadowUnseen(const BoundingBox& casterBox) const
  {
    if (!casterBox.IsValid())
    {
      return false;
    }

    const Vec3 centre   = (casterBox.min + casterBox.max) * 0.5f;
    const Vec3 halfSize = (casterBox.max - casterBox.min) * 0.5f;

    // The box in the space of the mask. Single floats, because this runs for every caster, in the editor's debug build
    // as well.
    float low[3];
    float high[3];
    for (int axis = 0; axis < 3; ++axis)
    {
      const Vec4& row    = m_worldToMask[axis];
      const float middle = row.x * centre.x + row.y * centre.y + row.z * centre.z + row.w;
      const float extent = std::abs(row.x) * halfSize.x + std::abs(row.y) * halfSize.y + std::abs(row.z) * halfSize.z;
      low[axis]          = middle - extent;
      high[axis]         = middle + extent;
    }

    const int firstX     = ToCell(low[0] - m_cellReach, MaskSize);
    const int lastX      = ToCell(high[0] + m_cellReach, MaskSize);
    const int firstY     = ToCell(low[1] - m_cellReach, MaskSize);
    const int lastY      = ToCell(high[1] + m_cellReach, MaskSize);
    const float start    = low[2] - m_depthMargin;

    const float* deepest = m_deepest.data();
    for (int y = firstY; y <= lastY; ++y)
    {
      const float* row = deepest + y * MaskSize;
      for (int x = firstX; x <= lastX; ++x)
      {
        if (row[x] > start)
        {
          return false;
        }
      }
    }

    return true;
  }

} // namespace ToolKit
