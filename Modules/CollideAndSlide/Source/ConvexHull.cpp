/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ConvexHull.h"

#include "Mesh.h"

#include <algorithm>
#include <cmath>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** A hull plane with outward normal, built from three hull vertex indices. */
    struct HullFace
    {
      int a        = 0;
      int b        = 0;
      int c        = 0;
      Vec3 normal  = Vec3(0.0f);
      float offset = 0.0f; //!< Dot of the normal with any point on the plane.
      bool dead    = false;
    };

    typedef std::vector<HullFace> HullFaceArray;

    float PlaneDistance(const HullFace& face, const Vec3& point) { return glm::dot(face.normal, point) - face.offset; }

    /**
     * Builds a face whose normal points away from the given inner point. The inner point is the
     * centroid of the initial tetrahedron, which stays inside the hull for the whole build.
     */
    bool MakeFace(int a, int b, int c, const Vec3Array& points, const Vec3& inner, HullFace& face, float tolerance)
    {
      const Vec3& pa = points[a];
      const Vec3& pb = points[b];
      const Vec3& pc = points[c];

      Vec3 normal    = glm::cross(pb - pa, pc - pa);
      float len      = glm::length(normal);
      if (len <= tolerance)
      {
        // Collinear face, the point sits on an existing edge. Nothing to add.
        return false;
      }

      normal /= len;

      // Orient the plane outward, away from the interior.
      if (glm::dot(normal, inner - pa) > 0.0f)
      {
        std::swap(b, c);
        normal = -normal;
      }

      face.a      = a;
      face.b      = b;
      face.c      = c;
      face.normal = normal;
      face.offset = glm::dot(normal, pa);
      face.dead   = false;
      return true;
    }

    /** Finds the point index farthest from the given plane, if any is farther than the tolerance. */
    int FarthestFromPlane(const Vec3Array& points, const Vec3& normal, const Vec3& planePoint, float tolerance)
    {
      int best       = -1;
      float bestDist = tolerance;
      for (int i = 0; i < (int) points.size(); ++i)
      {
        const float dist = std::abs(glm::dot(points[i] - planePoint, normal));
        if (dist > bestDist)
        {
          bestDist = dist;
          best     = i;
        }
      }

      return best;
    }

    /**
     * Picks the four indices of a non degenerate initial tetrahedron. Returns false when the
     * cloud is a point, a line or a plane.
     */
    bool BuildInitialTetrahedron(const Vec3Array& points, int idx[4], float tolerance)
    {
      const int count = (int) points.size();
      if (count < 4)
      {
        return false;
      }

      // Extremes along the dominant axis give two clearly distinct points.
      Vec3 minPoint(TK_FLT_MAX);
      Vec3 maxPoint(-TK_FLT_MAX);
      for (const Vec3& p : points)
      {
        minPoint = glm::min(minPoint, p);
        maxPoint = glm::max(maxPoint, p);
      }

      Vec3 extent = maxPoint - minPoint;
      int axis    = 0;
      if (extent.y > extent[axis])
      {
        axis = 1;
      }
      if (extent.z > extent[axis])
      {
        axis = 2;
      }

      int i0        = 0;
      int i1        = 0;
      float lowest  = TK_FLT_MAX;
      float highest = -TK_FLT_MAX;
      for (int i = 0; i < count; ++i)
      {
        if (points[i][axis] < lowest)
        {
          lowest = points[i][axis];
          i0     = i;
        }
        if (points[i][axis] > highest)
        {
          highest = points[i][axis];
          i1      = i;
        }
      }

      if (glm::distance(points[i0], points[i1]) <= tolerance)
      {
        return false;
      }

      // Third point: farthest from the line through the first two.
      const Vec3 lineDir = glm::normalize(points[i1] - points[i0]);
      int i2             = -1;
      float bestDist     = tolerance;
      for (int i = 0; i < count; ++i)
      {
        const Vec3 toPoint   = points[i] - points[i0];
        const Vec3 rejection = toPoint - glm::dot(toPoint, lineDir) * lineDir;
        const float dist     = glm::length(rejection);
        if (dist > bestDist)
        {
          bestDist = dist;
          i2       = i;
        }
      }

      if (i2 < 0)
      {
        return false;
      }

      // Fourth point: farthest from the plane of the first three.
      const Vec3 planeNormal = glm::normalize(glm::cross(points[i1] - points[i0], points[i2] - points[i0]));
      const int i3           = FarthestFromPlane(points, planeNormal, points[i0], tolerance);
      if (i3 < 0)
      {
        return false;
      }

      idx[0] = i0;
      idx[1] = i1;
      idx[2] = i2;
      idx[3] = i3;
      return true;
    }

    /** Quantizes a position so duplicate vertices collapse before the hull is built. */
    void DeduplicatePoints(const Vec3Array& points, Vec3Array& unique, float tolerance)
    {
      const float inverseTolerance = 1.0f / glm::max(tolerance, 1e-6f);

      struct Key
      {
        int x, y, z;

        bool operator==(const Key& other) const { return x == other.x && y == other.y && z == other.z; }
      };

      struct KeyHash
      {
        size_t operator()(const Key& key) const
        {
          size_t hash = (size_t) (key.x * 73856093) ^ (size_t) (key.y * 19349663) ^ (size_t) (key.z * 83492791);
          return hash;
        }
      };

      std::unordered_set<Key, KeyHash> seen;
      unique.clear();
      unique.reserve(points.size());

      for (const Vec3& p : points)
      {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        {
          continue;
        }

        const Key key = {(int) std::floor(p.x * inverseTolerance),
                         (int) std::floor(p.y * inverseTolerance),
                         (int) std::floor(p.z * inverseTolerance)};

        if (seen.insert(key).second)
        {
          unique.push_back(p);
        }
      }
    }

  } // namespace

  bool ComputeConvexHull(const Vec3Array& points, Vec3Array& hullPoints, float tolerance, IntArray* faceIndices)
  {
    hullPoints.clear();
    if (faceIndices != nullptr)
    {
      faceIndices->clear();
    }

    Vec3Array work;
    DeduplicatePoints(points, work, tolerance);

    if (work.size() < 4)
    {
      hullPoints = work;
      return false;
    }

    int tetra[4];
    if (!BuildInitialTetrahedron(work, tetra, tolerance))
    {
      hullPoints = work;
      return false;
    }

    const Vec3 inner           = (work[tetra[0]] + work[tetra[1]] + work[tetra[2]] + work[tetra[3]]) * 0.25f;
    const float planeTolerance = glm::max(tolerance, 1e-6f);

    HullFaceArray faces;
    faces.reserve(64);

    auto pushFace = [&](int a, int b, int c) -> void
    {
      HullFace face;
      if (MakeFace(a, b, c, work, inner, face, planeTolerance))
      {
        faces.push_back(face);
      }
    };

    // The four faces of the initial tetrahedron, wound outward by MakeFace itself.
    pushFace(tetra[0], tetra[1], tetra[2]);
    pushFace(tetra[0], tetra[2], tetra[3]);
    pushFace(tetra[0], tetra[3], tetra[1]);
    pushFace(tetra[1], tetra[3], tetra[2]);

    if (faces.size() < 4)
    {
      hullPoints = work;
      return false;
    }

    struct Edge
    {
      int a, b;
    };

    std::vector<Edge> horizon;
    for (int i = 0; i < (int) work.size(); ++i)
    {
      if (i == tetra[0] || i == tetra[1] || i == tetra[2] || i == tetra[3])
      {
        continue;
      }

      const Vec3& point = work[i];

      // Every face the point can see is replaced by a fan from the point to the horizon.
      bool anyVisible   = false;
      for (HullFace& face : faces)
      {
        if (!face.dead && PlaneDistance(face, point) > planeTolerance)
        {
          face.dead  = true;
          anyVisible = true;
        }
      }

      if (!anyVisible)
      {
        // Interior point, it can not be a hull vertex.
        continue;
      }

      horizon.clear();
      for (const HullFace& face : faces)
      {
        if (!face.dead)
        {
          continue;
        }

        horizon.push_back({face.a, face.b});
        horizon.push_back({face.b, face.c});
        horizon.push_back({face.c, face.a});
      }

      // Shared edges of two visible faces cancel out, the rest is the horizon loop.
      std::vector<Edge> boundary;
      boundary.reserve(horizon.size());
      for (int e = 0; e < (int) horizon.size(); ++e)
      {
        bool shared = false;
        for (int o = 0; o < (int) horizon.size(); ++o)
        {
          if (e == o)
          {
            continue;
          }
          if (horizon[e].a == horizon[o].b && horizon[e].b == horizon[o].a)
          {
            shared = true;
            break;
          }
        }

        if (!shared)
        {
          boundary.push_back(horizon[e]);
        }
      }

      // Drop the dead faces before the new ones are appended.
      faces.erase(std::remove_if(faces.begin(), faces.end(), [](const HullFace& f) { return f.dead; }), faces.end());

      for (const Edge& edge : boundary)
      {
        pushFace(edge.a, edge.b, i);
      }

      if (faces.size() < 4)
      {
        // The insertion broke the hull, stop with the points collected so far.
        break;
      }
    }

    if (faces.size() < 4)
    {
      hullPoints = work;
      return false;
    }

    // Collect the referenced vertices in face order, which keeps the output deterministic.
    IntArray usedIndex;
    usedIndex.reserve(faces.size() * 3);
    for (const HullFace& face : faces)
    {
      usedIndex.push_back(face.a);
      usedIndex.push_back(face.b);
      usedIndex.push_back(face.c);
    }
    std::sort(usedIndex.begin(), usedIndex.end());
    usedIndex.erase(std::unique(usedIndex.begin(), usedIndex.end()), usedIndex.end());

    hullPoints.reserve(usedIndex.size());
    for (int index : usedIndex)
    {
      hullPoints.push_back(work[index]);
    }

    if (faceIndices != nullptr)
    {
      // Remap the working indices onto the compact vertex array that is handed out.
      std::unordered_map<int, int> remapped;
      for (int i = 0; i < (int) usedIndex.size(); ++i)
      {
        remapped[usedIndex[i]] = i;
      }

      faceIndices->reserve(faces.size() * 3);
      for (const HullFace& face : faces)
      {
        faceIndices->push_back(remapped[face.a]);
        faceIndices->push_back(remapped[face.b]);
        faceIndices->push_back(remapped[face.c]);
      }
    }

    return hullPoints.size() >= 4;
  }

  void GetMeshPoints(const Mesh* mesh, Vec3Array& points)
  {
    points.clear();
    if (mesh == nullptr)
    {
      return;
    }

    MeshRawPtrArray meshes;
    mesh->GetAllMeshes(meshes, false);
    if (meshes.empty())
    {
      meshes.push_back(const_cast<Mesh*>(mesh));
    }

    for (const Mesh* subMesh : meshes)
    {
      const void* data     = subMesh->GetClientVertexData();
      const size_t count   = subMesh->GetClientVertexCount();
      const int vertexSize = subMesh->GetVertexSize();
      if (data == nullptr || count == 0 || vertexSize <= 0)
      {
        continue;
      }

      // Every vertex type in the engine starts with the position, so the stride is enough to
      // walk a skin mesh and a static mesh with the same code.
      const byte* base = static_cast<const byte*>(data);
      for (size_t i = 0; i < count; ++i)
      {
        const Vertex* vertex = reinterpret_cast<const Vertex*>(base + i * vertexSize);
        points.push_back(vertex->pos);
      }
    }

    if (!points.empty())
    {
      return;
    }

    // The client side arrays are flushed once a mesh is uploaded, so the bounding box is the
    // conservative fallback that keeps a shape available.
    const BoundingBox& bounds = mesh->m_boundingBox;
    if (!bounds.IsValid())
    {
      points.push_back(Vec3(0.0f));
      return;
    }

    for (int i = 0; i < 8; ++i)
    {
      points.push_back(Vec3((i & 1) ? bounds.max.x : bounds.min.x,
                            (i & 2) ? bounds.max.y : bounds.min.y,
                            (i & 4) ? bounds.max.z : bounds.min.z));
    }
  }

} // namespace ToolKit
