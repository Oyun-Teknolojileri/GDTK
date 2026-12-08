/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightmapData.h
 *
 * What a lightmap bake leaves on disk: the atlases and, per lightmapped mesh, the unwrap that
 * gives its vertices a second uv set.
 *
 * The unwrap is stored as a remap of the source mesh rather than as a mesh of its own: a seam
 * in the lightmap splits a vertex in two, so the lightmapped mesh is the source mesh's vertices
 * referenced by index (`xref`), each with its lightmap uv, plus the new index buffer. That keeps
 * the file a fraction of a mesh's size and keeps the source mesh the single owner of positions,
 * normals and the material uvs.
 *
 * The atlases hold E / pi, the same quantity the probe volume stores: what a white Lambert
 * surface reflects. The shader multiplies it by the albedo, exactly as it does the probe.
 */

#include "Types.h"

#include <vector>

namespace ToolKit
{

  /** One submesh's unwrap. */
  struct LightmapSubMeshUnwrap
  {
    /** Vertex count of the source submesh the unwrap was made from; a mismatch means a stale bake. */
    uint sourceVertexCount = 0;

    /** Per lightmapped vertex, the source vertex it copies. */
    std::vector<uint> xref;

    /** Per lightmapped vertex, its position in the mesh's lightmap square, [0, 1] on both axes. */
    std::vector<Vec2> uv;

    /** Triangle list over the lightmapped vertices. */
    std::vector<uint> indices;
  };

  /** The unwrap of one mesh resource, every submesh in the same lightmap square. */
  struct LightmapMeshUnwrap
  {
    /** The mesh file, for diagnostics only. Generated meshes have none. */
    String meshFile;

    std::vector<LightmapSubMeshUnwrap> subMeshes;
  };

  /** A whole scene's bake. */
  struct TK_API LightmapData
  {
    /** Bump when the binary layout of SaveLightmapData changes. */
    static constexpr uint CurrentVersion = 1;

    /** Every atlas has the same size. */
    uint atlasWidth                      = 0;
    uint atlasHeight                     = 0;

    /** RGBA16F texels, row major, row 0 at v = 0. Alpha is 1 where a surface was baked. */
    std::vector<std::vector<uint16>> atlases;

    std::vector<LightmapMeshUnwrap> unwraps;

    size_t AtlasTexels() const { return (size_t) atlasWidth * (size_t) atlasHeight; }

    bool Empty() const { return atlases.empty() || unwraps.empty(); }
  };

  /** Writes the bake, creating the folder when needed. */
  TK_API bool SaveLightmapData(const String& path, const LightmapData& data);

  /** Reads a bake written by SaveLightmapData, through the FileManager so a pak is searched too. */
  TK_API bool LoadLightmapData(const String& path, LightmapData& data);

} // namespace ToolKit
