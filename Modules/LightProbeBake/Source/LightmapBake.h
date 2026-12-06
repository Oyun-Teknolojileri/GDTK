/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightmapBake.h
 *
 * Lightmap bake: gives every static mesh a second uv set, packs the meshes into atlases and
 * path traces the indirect light of every texel.
 *
 * Three steps, split by thread the same way the probe bake is:
 *
 *  1. PrepareLightmapBake, on the thread that owns the scene: snapshots the tracer scene and the
 *     geometry of every mesh to lightmap. Afterwards nothing but weak entity handles point back
 *     into the engine.
 *  2. BakeLightmaps, on any thread: unwraps each mesh once (xatlas), sizes one rectangle per
 *     entity from its world space area, packs the rectangles, rasterizes the triangles into the
 *     atlas and traces each texel. Then a denoise and a dilation over the atlas.
 *  3. ApplyLightmapBake, on the scene thread again: writes the result into the entities'
 *     LightmapComponents.
 *
 * The unit is the one the probe volume uses (E / pi), so a lightmapped surface and a probe lit
 * one next to it agree on the bounce light, and the runtime swaps one for the other freely.
 */

#include "BakeScene.h"
#include "LightmapData.h"

#include <atomic>
#include <functional>
#include <memory>

namespace ToolKit
{
  class Entity;

  namespace LightProbeBake
  {
    class GpuBakeContext;

    struct LightmapBakeRequest
    {
      /** Read synchronously by PrepareLightmapBake. */
      Scene* scene                                       = nullptr;

      /**
       * Texels per world unit along each axis, before the per entity LightmapScale. Lowered on its
       * own when the scene would not fit maxAtlases atlases; the stats name the density used.
       */
      float texelsPerUnit                                = 5.0f;

      /** Side of an atlas in texels. The last atlas is trimmed to what it holds. */
      uint atlasSize                                     = 1024;

      /** Upper bound on the atlas count; the density gives way before this does. */
      uint maxAtlases                                    = 16;

      /** Paths traced per texel. */
      int samples                                        = 128;

      /** Surface bounces a path may take. */
      int bounces                                        = 3;

      /** A trous iterations of the edge aware denoise; zero keeps the raw estimate. */
      int denoise                                        = 2;

      /** Empty texels around every chart, so bilinear filtering never reads a neighbour. */
      uint padding                                       = 2;

      /** Mixed into the per texel sample seed. */
      uint seed                                          = 0;

      /** Polled per texel row. May be null. */
      std::atomic<bool>* cancel                          = nullptr;

      /** Called from worker threads: overall progress in [0, 1] and the step in flight. May be null. */
      std::function<void(float, const char*)> onProgress = nullptr;

      /**
       * Traces on the GPU when set: BakeLightmaps makes the context current on its own thread for
       * the trace and releases it afterwards, so the context must not be current anywhere else
       * meanwhile. Falls back to the CPU tracer when the context or the device can not do it.
       * Owned by the caller and kept alive until BakeLightmaps returns.
       */
      GpuBakeContext* gpu                                = nullptr;
    };

    /** A submesh in mesh local space. */
    struct LightmapSubMeshSource
    {
      std::vector<Vec3> positions;
      std::vector<Vec3> normals;
      std::vector<uint> indices;
    };

    /**
     * A mesh resource to unwrap once for every entity that draws it at the same scale shape.
     * Positions and normals are in the unwrap's space: mesh local, scaled by unwrapScale.
     */
    struct LightmapMeshSource
    {
      String file;
      std::vector<LightmapSubMeshSource> subMeshes;

      /** Per axis scale the positions were unwrapped at: the entities' scale over its largest axis. */
      Vec3 unwrapScale = Vec3(1.0f);

      /** Surface area in the unwrap's space. */
      float area       = 0.0f;
    };

    /** An entity to lightmap. */
    struct LightmapInstance
    {
      std::weak_ptr<Entity> entity;
      uint mesh        = 0;
      Mat4 world       = Mat4(1.0f);

      /** Surface area in world units. */
      float worldArea  = 0.0f;

      /** Texels per world unit asked for this entity: the request's density times LightmapScale. */
      float density    = 0.0f;

      // Filled by the bake.
      int atlas        = -1;
      UVec2 rectMin    = UVec2(0);
      UVec2 rectSize   = UVec2(0);
      Vec4 scaleOffset = Vec4(1.0f, 1.0f, 0.0f, 0.0f);
    };

    struct LightmapBakeJob
    {
      BakeScene scene;
      std::vector<LightmapMeshSource> meshes;
      std::vector<LightmapInstance> instances;

      /** Entities that carry a LightmapComponent the bake did not cover; their link is cleared. */
      std::vector<std::weak_ptr<Entity>> cleared;

      /** Prefab instanced entities: not serialized with the scene, so not lightmapped. */
      uint skippedPrefabEntities = 0;
    };

    struct LightmapBakeStats
    {
      double seconds       = 0.0;
      float texelsPerUnit  = 0.0f; //!< The density the bake ran at, after any budget scaling.
      uint atlases         = 0;
      UVec2 atlasSize      = UVec2(0);
      size_t coveredTexels = 0;
      size_t invalidTexels = 0; //!< Covered texels inside geometry, filled from their neighbours.
      uint instances       = 0;
      uint meshes          = 0;

      /** What traced the texels: "CPU" or the GPU's renderer string. */
      String device;
    };

    /**
     * Snapshots everything the bake needs. Call on the thread that owns the scene.
     * @return False with `error` filled when there is nothing to lightmap.
     */
    bool PrepareLightmapBake(const LightmapBakeRequest& request, LightmapBakeJob& job, String& error);

    /** Unwraps, packs, traces and filters. Touches no engine object, so it may run on a worker. */
    bool BakeLightmaps(LightmapBakeJob& job,
                       const LightmapBakeRequest& request,
                       LightmapData& out,
                       LightmapBakeStats& stats,
                       String& error);

    /**
     * Links every baked entity to `file` (relative to the Resources folder, as the component stores
     * it) through its LightmapComponent, adding one where missing. Call on the scene thread after
     * the file is written.
     */
    void ApplyLightmapBake(const LightmapBakeJob& job, const String& file);

  } // namespace LightProbeBake
} // namespace ToolKit
