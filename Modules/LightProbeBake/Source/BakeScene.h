/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file BakeScene.h
 *
 * Snapshot of a scene in the form the ray tracer wants: world space triangles, the few
 * material fields that matter, the lights and the sky.
 *
 * The snapshot is taken synchronously on the calling thread and owns no engine object, so the
 * scene may be edited while the bake runs.
 */

#include "BakeTypes.h"
#include "TriangleBvh.h"

#include <vector>

namespace ToolKit
{
  class Scene;

  namespace LightProbeBake
  {

    struct BakeScene
    {
      std::vector<SurfaceMaterial> materials;
      std::vector<SceneLight> lights;
      SkyModel sky;
      /**
       * Every static triangle with its shading data. The tree keeps only positions and a material
       * index per triangle; a hit's triangle index addresses this array.
       */
      std::vector<Triangle> triangles;
      TriangleBvh bvh;

      /**
       * One byte per material, non zero where light passes through. The tree knows a hit by its
       * triangle and its material index, not by the material itself, so the flag is flattened
       * here once instead of being looked up per shadow ray.
       */
      std::vector<ubyte> materialsPassingLight;

      /** Bounds of the static geometry, used to fit a volume when the caller did not. */
      Vec3 boundsMin = Vec3(0.0f);
      Vec3 boundsMax = Vec3(0.0f);

      bool Empty() const { return triangles.empty(); }

      /** Takes the triangles and builds the tree over them, the material as each triangle's group. */
      void SetTriangles(std::vector<Triangle>&& sceneTriangles);
    };

    /**
     * True when the meshes of `entity` are scene geometry a bake traces and lightmaps. A camera or a
     * light is never geometry: the editor gives them gizmo meshes (an EditorCamera carries its
     * frustum, out to the far plane), and baking those walled the scene in with a few huge triangles
     * that every ray had to pass, which made an editor bake forty times slower than the same scene
     * baked from disk and darkened it.
     */
    bool IsBakeGeometry(Entity* entity);

    /**
     * Flattens the visible static meshes of `scene` into `out`.
     * @return False and fills `error` when the scene has nothing to trace.
     */
    bool BuildBakeScene(Scene* scene, BakeScene& out, String& error);

  } // namespace LightProbeBake
} // namespace ToolKit
