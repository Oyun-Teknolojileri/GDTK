/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightmapBake.h"

#include "../ThirdParty/xatlas/xatlas.h"
#include "GpuPathTracer.h"
#include "LightmapComponent.h"
#include "Material.h"
#include "MaterialComponent.h"
#include "Mesh.h"
#include "MeshComponent.h"
#include "PathTracer.h"
#include "ProbeBrickPool.h"
#include "Scene.h"
#include "SkeletonComponent.h"
#include "Threads.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <map>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
      /**
       * Share of an unwrapped square the charts fill. Used only to estimate the atlas space a scene
       * needs before anything is unwrapped, so the density can give way before the bake starts.
       */
      constexpr float ChartUtilization      = 0.5f;

      /** Share of the atlas budget the estimate may use; the shelf packer wastes the rest. */
      constexpr float AtlasBudgetShare      = 0.8f;

      /** How many times packing may lower the density and try again before it gives up. */
      constexpr int MaxPackAttempts         = 8;

      /** Density factor applied per failed pack. */
      constexpr float PackRetryScale        = 0.85f;

      /** Smallest density a bake runs at; below this a lightmap carries nothing worth a texture. */
      constexpr float MinTexelsPerUnit      = 0.05f;

      /** Rays that decide whether a texel sits inside geometry. */
      constexpr int ValidityRays            = 16;

      /** Share of back face hits above which a texel counts as inside geometry. */
      constexpr float BackfaceThreshold     = 0.25f;

      /** A back face counts only this close, in texels, or ValidityMinDistance, whichever is larger. */
      constexpr float ValidityTexelDistance = 8.0f;
      constexpr float ValidityMinDistance   = 0.5f;

      /** Origin bias along the geometric normal: a share of the texel, never below the tracer's epsilon. */
      constexpr float OriginBiasTexels      = 0.05f;
      constexpr float MinOriginBias         = 2.0e-3f;

      /** Texels a triangle may miss a texel centre by and still cover it (half the diagonal). */
      constexpr float ConservativeReach     = 0.7071f;

      /** Dilation passes over empty texels. Covers the padding with room to spare. */
      constexpr int DilationPasses          = 8;

      /** Denoise kernel and edge stops. */
      constexpr float DenoiseKernel[5]      = {1.0f / 16.0f, 1.0f / 4.0f, 3.0f / 8.0f, 1.0f / 4.0f, 1.0f / 16.0f};
      constexpr float DenoiseNormalPower    = 16.0f;
      constexpr float DenoisePositionSigma  = 1.0f;

      /**
       * Luminance edge stop, in standard deviations of the texel's noise (sigma_l of SVGF, which uses
       * the same 4): a tap whose luminance differs from the centre by more than a few times what the
       * noise explains is a real change in the light and is not averaged in.
       */
      constexpr float DenoiseLuminanceSigma   = 4.0f;

      /** Keeps the luminance stop finite where the variance estimate is zero (a flat, noiseless area). */
      constexpr float DenoiseLuminanceEpsilon = 1.0e-6f;

      constexpr float RayFar                = 1.0e7f;

      /** Texel coverage states. */
      constexpr ubyte CoverNone             = 0;
      constexpr ubyte CoverConservative     = 1;
      constexpr ubyte CoverCenter           = 2;

      float TriangleArea(const Vec3& a, const Vec3& b, const Vec3& c)
      {
        return 0.5f * glm::length(glm::cross(b - a, c - a));
      }

      bool Cancelled(const LightmapBakeRequest& request) { return request.cancel != nullptr && request.cancel->load(); }

      void Report(const LightmapBakeRequest& request, float progress, const char* step)
      {
        if (request.onProgress != nullptr)
        {
          request.onProgress(glm::clamp(progress, 0.0f, 1.0f), step);
        }
      }

      /** True when every material the entity draws is blended; glass gets no lightmap. */
      bool AllTranslucent(Entity* entity, const MeshRawPtrArray& subMeshes)
      {
        const MaterialPtrArray* list = nullptr;
        if (MaterialComponent* matComp = entity->GetComponentFast<MaterialComponent>())
        {
          list = &matComp->GetMaterialList();
        }

        for (size_t i = 0; i < subMeshes.size(); ++i)
        {
          MaterialPtr material = nullptr;
          if (list != nullptr && i < list->size())
          {
            material = (*list)[i];
          }
          if (material == nullptr)
          {
            material = subMeshes[i]->m_material;
          }
          if (material == nullptr || !material->IsTranslucent())
          {
            return false;
          }
        }

        return !subMeshes.empty();
      }

      /** Steps the unwrap scale is rounded to, so entities scaled almost alike share an unwrap. */
      constexpr float ScaleQuantization = 32.0f;

      /**
       * The entity's scale per local axis, divided by its largest. An unwrap has to be made in the
       * space the surface is seen in: a unit cube stretched into a wall, unwrapped in its own space,
       * gives the thin sides as many texels as the face of the wall.
       */
      Vec3 UnwrapScale(const Mat4& world)
      {
        Vec3 scale(glm::length(Vec3(world[0])), glm::length(Vec3(world[1])), glm::length(Vec3(world[2])));
        const float largest = glm::max(glm::max(scale.x, scale.y), scale.z);
        if (largest <= 0.0f)
        {
          return Vec3(1.0f);
        }

        scale /= largest;
        return glm::max(glm::round(scale * ScaleQuantization) / ScaleQuantization, Vec3(1.0f / ScaleQuantization));
      }

      struct MeshKey
      {
        const Mesh* mesh = nullptr;
        glm::ivec3 scale = glm::ivec3(0);

        bool operator<(const MeshKey& other) const
        {
          if (mesh != other.mesh)
          {
            return mesh < other.mesh;
          }
          if (scale.x != other.scale.x)
          {
            return scale.x < other.scale.x;
          }
          if (scale.y != other.scale.y)
          {
            return scale.y < other.scale.y;
          }
          return scale.z < other.scale.z;
        }
      };

      /** Snapshot of a mesh's submeshes, scaled per axis, or false when it has nothing to unwrap. */
      bool SnapshotMesh(const MeshPtr& mesh, const Vec3& unwrapScale, LightmapMeshSource& out)
      {
        out      = LightmapMeshSource {};
        out.file = mesh->GetFile();

        for (Mesh* sub : mesh->GetAllMeshes())
        {
          LightmapSubMeshSource source;
          const VertexArray& vertices = sub->m_clientSideVertices;
          source.positions.reserve(vertices.size());
          source.normals.reserve(vertices.size());
          for (const Vertex& vertex : vertices)
          {
            source.positions.push_back(vertex.pos * unwrapScale);
            source.normals.push_back(glm::normalize(vertex.norm / unwrapScale));
          }

          if (sub->m_clientSideIndices.empty())
          {
            // Index free mesh: the vertices are a triangle soup.
            for (uint i = 0; i + 2 < (uint) vertices.size(); i += 3)
            {
              source.indices.push_back(i);
              source.indices.push_back(i + 1);
              source.indices.push_back(i + 2);
            }
          }
          else
          {
            for (size_t i = 0; i + 2 < sub->m_clientSideIndices.size(); i += 3)
            {
              const uint a = sub->m_clientSideIndices[i];
              const uint b = sub->m_clientSideIndices[i + 1];
              const uint c = sub->m_clientSideIndices[i + 2];
              if (a < vertices.size() && b < vertices.size() && c < vertices.size())
              {
                source.indices.push_back(a);
                source.indices.push_back(b);
                source.indices.push_back(c);
              }
            }
          }

          for (size_t i = 0; i + 2 < source.indices.size(); i += 3)
          {
            out.area += TriangleArea(source.positions[source.indices[i]],
                                     source.positions[source.indices[i + 1]],
                                     source.positions[source.indices[i + 2]]);
          }

          out.subMeshes.push_back(std::move(source));
        }

        return out.area > 0.0f;
      }

      float WorldArea(const LightmapMeshSource& mesh, const Mat4& world)
      {
        float area = 0.0f;
        for (const LightmapSubMeshSource& sub : mesh.subMeshes)
        {
          for (size_t i = 0; i + 2 < sub.indices.size(); i += 3)
          {
            const Vec3 a  = Vec3(world * Vec4(sub.positions[sub.indices[i]] / mesh.unwrapScale, 1.0f));
            const Vec3 b  = Vec3(world * Vec4(sub.positions[sub.indices[i + 1]] / mesh.unwrapScale, 1.0f));
            const Vec3 c  = Vec3(world * Vec4(sub.positions[sub.indices[i + 2]] / mesh.unwrapScale, 1.0f));
            area         += TriangleArea(a, b, c);
          }
        }
        return area;
      }

      /** Owns the xatlas atlases of the bake, one per mesh. */
      struct UnwrapSet
      {
        std::vector<xatlas::Atlas*> atlases;

        ~UnwrapSet() { Release(); }

        void Release()
        {
          for (xatlas::Atlas*& atlas : atlases)
          {
            if (atlas != nullptr)
            {
              xatlas::Destroy(atlas);
              atlas = nullptr;
            }
          }
        }
      };

      /** One mesh, after packing at a given local density. */
      struct PackedUnwrap
      {
        float localTexelsPerUnit = 0.0f;
        uint width               = 0;
        uint height              = 0;
      };

      /** Shelf packer over a fixed set of square atlases. */
      class ShelfPacker
      {
       public:
        ShelfPacker(uint size, uint maxAtlases, uint gap) : m_size(size), m_maxAtlases(maxAtlases), m_gap(gap) {}

        bool Place(UVec2 rect, int& atlas, UVec2& origin)
        {
          const uint w = rect.x + m_gap;
          const uint h = rect.y + m_gap;
          if (w > m_size || h > m_size)
          {
            return false;
          }

          for (size_t a = 0; a < m_atlases.size(); ++a)
          {
            if (PlaceIn(m_atlases[a], w, h, origin))
            {
              atlas = (int) a;
              return true;
            }
          }

          if (m_atlases.size() >= m_maxAtlases)
          {
            return false;
          }

          m_atlases.emplace_back();
          atlas = (int) m_atlases.size() - 1;
          return PlaceIn(m_atlases.back(), w, h, origin);
        }

        uint AtlasCount() const { return (uint) m_atlases.size(); }

        /** Texels used along x and y over every atlas, gap included. */
        UVec2 UsedExtent() const
        {
          UVec2 extent(0);
          for (const Atlas& atlas : m_atlases)
          {
            for (const Shelf& shelf : atlas.shelves)
            {
              extent.x = glm::max(extent.x, shelf.cursor);
              extent.y = glm::max(extent.y, shelf.y + shelf.height);
            }
          }
          return extent;
        }

       private:
        struct Shelf
        {
          uint y      = 0;
          uint height = 0;
          uint cursor = 0;
        };

        struct Atlas
        {
          std::vector<Shelf> shelves;
          uint nextY = 0;
        };

        bool PlaceIn(Atlas& atlas, uint w, uint h, UVec2& origin)
        {
          for (Shelf& shelf : atlas.shelves)
          {
            if (h <= shelf.height && shelf.cursor + w <= m_size)
            {
              origin        = UVec2(shelf.cursor + m_gap, shelf.y + m_gap);
              shelf.cursor += w;
              return true;
            }
          }

          if (atlas.nextY + h > m_size)
          {
            return false;
          }

          Shelf shelf;
          shelf.y       = atlas.nextY;
          shelf.height  = h;
          shelf.cursor  = w;
          atlas.nextY  += h;
          atlas.shelves.push_back(shelf);

          origin = UVec2(m_gap, shelf.y + m_gap);
          return true;
        }

        uint m_size       = 0;
        uint m_maxAtlases = 0;
        uint m_gap        = 0;
        std::vector<Atlas> m_atlases;
      };

      /** Everything a texel needs for its trace. */
      struct TexelBuffers
      {
        std::vector<Vec3> position;
        std::vector<Vec3> normal;
        std::vector<Vec3> geoNormal;
        std::vector<float> worldSize;
        std::vector<ubyte> cover;

        void Resize(size_t texels)
        {
          position.assign(texels, Vec3(0.0f));
          normal.assign(texels, Vec3(0.0f));
          geoNormal.assign(texels, Vec3(0.0f));
          worldSize.assign(texels, 0.0f);
          cover.assign(texels, CoverNone);
        }
      };

      /** Barycentrics of `p` in the 2D triangle (a, b, c), with `area2` its doubled signed area. */
      Vec3 Barycentric(const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c, float area2)
      {
        const float w0 = ((b.x - p.x) * (c.y - p.y) - (c.x - p.x) * (b.y - p.y)) / area2;
        const float w1 = ((c.x - p.x) * (a.y - p.y) - (a.x - p.x) * (c.y - p.y)) / area2;
        return Vec3(w0, w1, 1.0f - w0 - w1);
      }

      /** Closest point on the segment, as the parameter along it. */
      float SegmentParam(const Vec2& p, const Vec2& a, const Vec2& b)
      {
        const Vec2 ab   = b - a;
        const float len = glm::dot(ab, ab);
        return len > 0.0f ? glm::clamp(glm::dot(p - a, ab) / len, 0.0f, 1.0f) : 0.0f;
      }

      /**
       * Barycentrics of the point of the triangle closest to `p`, and its distance. Only called for
       * a texel centre outside the triangle, so the closest point is on an edge.
       */
      Vec3 ClosestBarycentric(const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c, float& distance)
      {
        const float tab = SegmentParam(p, a, b);
        const float tbc = SegmentParam(p, b, c);
        const float tca = SegmentParam(p, c, a);
        const float dab = glm::length(p - glm::mix(a, b, tab));
        const float dbc = glm::length(p - glm::mix(b, c, tbc));
        const float dca = glm::length(p - glm::mix(c, a, tca));

        if (dab <= dbc && dab <= dca)
        {
          distance = dab;
          return Vec3(1.0f - tab, tab, 0.0f);
        }
        if (dbc <= dca)
        {
          distance = dbc;
          return Vec3(0.0f, 1.0f - tbc, tbc);
        }
        distance = dca;
        return Vec3(tca, 0.0f, 1.0f - tca);
      }

      /** Writes one instance's triangles into the texel buffers of its atlas. */
      void RasterizeInstance(const LightmapMeshSource& mesh,
                             const LightmapMeshUnwrap& unwrap,
                             const LightmapInstance& instance,
                             uint atlasWidth,
                             TexelBuffers& texels)
      {
        const Mat3 normalMatrix = glm::transpose(glm::inverse(Mat3(instance.world)));
        const Vec2 rectMin      = Vec2(instance.rectMin);
        const Vec2 rectSize     = Vec2(instance.rectSize);

        for (size_t s = 0; s < unwrap.subMeshes.size(); ++s)
        {
          const LightmapSubMeshUnwrap& sub    = unwrap.subMeshes[s];
          const LightmapSubMeshSource& source = mesh.subMeshes[s];

          for (size_t i = 0; i + 2 < sub.indices.size(); i += 3)
          {
            const uint v[3] = {sub.indices[i], sub.indices[i + 1], sub.indices[i + 2]};

            Vec2 uv[3];
            Vec3 p[3];
            Vec3 n[3];
            for (int k = 0; k < 3; ++k)
            {
              uv[k]          = rectMin + sub.uv[v[k]] * rectSize;
              const uint src = sub.xref[v[k]];
              // Back from the unwrap's space to mesh local, then to world.
              p[k]           = Vec3(instance.world * Vec4(source.positions[src] / mesh.unwrapScale, 1.0f));
              n[k]           = normalMatrix * (source.normals[src] * mesh.unwrapScale);
            }

            const float area2 = (uv[1].x - uv[0].x) * (uv[2].y - uv[0].y) - (uv[2].x - uv[0].x) * (uv[1].y - uv[0].y);
            const Vec3 faceCross  = glm::cross(p[1] - p[0], p[2] - p[0]);
            const float worldArea = 0.5f * glm::length(faceCross);
            if (std::abs(area2) < 1.0e-8f || worldArea < 1.0e-12f)
            {
              continue;
            }

            // The winding does not say which side is the front (the engine's meshes come either way),
            // the vertex normals do.
            Vec3 geoNormal = faceCross / (2.0f * worldArea);
            if (glm::dot(geoNormal, n[0] + n[1] + n[2]) < 0.0f)
            {
              geoNormal = -geoNormal;
            }
            const float texelSize = std::sqrt(worldArea / (0.5f * std::abs(area2)));

            const Vec2 lo         = glm::min(glm::min(uv[0], uv[1]), uv[2]);
            const Vec2 hi         = glm::max(glm::max(uv[0], uv[1]), uv[2]);
            const int x0          = glm::max((int) std::floor(lo.x) - 1, (int) instance.rectMin.x - 1);
            const int y0          = glm::max((int) std::floor(lo.y) - 1, (int) instance.rectMin.y - 1);
            const int x1 = glm::min((int) std::ceil(hi.x) + 1, (int) (instance.rectMin.x + instance.rectSize.x));
            const int y1 = glm::min((int) std::ceil(hi.y) + 1, (int) (instance.rectMin.y + instance.rectSize.y));

            for (int y = glm::max(y0, 0); y <= y1; ++y)
            {
              for (int x = glm::max(x0, 0); x <= x1; ++x)
              {
                const size_t texel = (size_t) y * atlasWidth + (size_t) x;
                if (texel >= texels.cover.size() || (uint) x >= atlasWidth)
                {
                  continue;
                }

                const Vec2 center((float) x + 0.5f, (float) y + 0.5f);
                Vec3 bary         = Barycentric(center, uv[0], uv[1], uv[2], area2);
                const bool inside = bary.x >= -1.0e-5f && bary.y >= -1.0e-5f && bary.z >= -1.0e-5f;

                ubyte cover       = CoverCenter;
                if (!inside)
                {
                  // A texel the triangle touches without covering its centre still gets the
                  // closest point of the triangle, so the charts' edges are lit up to the seam
                  // instead of being left to the dilation.
                  if (texels.cover[texel] != CoverNone)
                  {
                    continue;
                  }

                  float distance = 0.0f;
                  bary           = ClosestBarycentric(center, uv[0], uv[1], uv[2], distance);
                  if (distance > ConservativeReach)
                  {
                    continue;
                  }
                  cover = CoverConservative;
                }
                else if (texels.cover[texel] == CoverCenter)
                {
                  continue;
                }

                bary                     = glm::clamp(bary, Vec3(0.0f), Vec3(1.0f));
                bary                    /= glm::max(bary.x + bary.y + bary.z, 1.0e-6f);

                Vec3 normal              = n[0] * bary.x + n[1] * bary.y + n[2] * bary.z;
                const float length       = glm::length(normal);
                normal                   = length > 1.0e-6f ? normal / length : geoNormal;

                texels.position[texel]   = p[0] * bary.x + p[1] * bary.y + p[2] * bary.z;
                texels.normal[texel]     = normal;
                texels.geoNormal[texel]  = geoNormal;
                texels.worldSize[texel]  = texelSize;
                texels.cover[texel]      = cover;
              }
            }
          }
        }
      }

      /** Deterministic per texel seed. */
      uint64 TexelSeed(uint atlas, size_t texel, uint seed)
      {
        uint64 h  = (uint64) texel * 0x9E3779B97F4A7C15ULL;
        h        ^= ((uint64) atlas + 1) * 0xC2B2AE3D27D4EB4FULL;
        h        ^= (uint64) seed * 0x165667B19E3779F9ULL;
        return h;
      }

      /** Geometric normal of a BVH triangle, on the side its vertex normals point to. */
      Vec3 FaceNormal(const Triangle& tri)
      {
        Vec3 cross      = glm::cross(tri.p1 - tri.p0, tri.p2 - tri.p0);
        const float len = glm::length(cross);
        if (len <= 0.0f)
        {
          return tri.n0;
        }

        cross /= len;
        return glm::dot(cross, tri.n0 + tri.n1 + tri.n2) < 0.0f ? -cross : cross;
      }

      /**
       * Traces every covered texel of an atlas. Writes radiance into `color`, and 1 into `valid`
       * where the texel was traced; a texel inside geometry stays invalid and is filled later.
       */
      void TraceAtlas(const BakeScene& scene,
                      const LightmapBakeRequest& request,
                      uint atlasIndex,
                      const TexelBuffers& texels,
                      std::vector<Vec3>& color,
                      std::vector<ubyte>& valid,
                      std::atomic<size_t>& done,
                      size_t total,
                      std::atomic<size_t>& invalidCount)
      {
        TraceContext context;
        context.scene           = &scene;
        context.maxBounces      = glm::max(request.bounces, 0);

        const size_t texelCount = texels.cover.size();
        color.assign(texelCount, Vec3(0.0f));
        valid.assign(texelCount, 0);

        std::vector<size_t> work;
        for (size_t i = 0; i < texelCount; ++i)
        {
          if (texels.cover[i] != CoverNone)
          {
            work.push_back(i);
          }
        }

        const int samples                      = glm::max(request.samples, 1);
        const size_t progressStep              = glm::max<size_t>(work.size() / 200, 64);
        const std::vector<Triangle>& triangles = scene.bvh.Triangles();

        using poolstl::iota_iter;
        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<size_t>(0),
                      iota_iter<size_t>(work.size()),
                      [&](size_t item)
                      {
                        if (Cancelled(request))
                        {
                          return;
                        }

                        const size_t texel   = work[item];
                        const Vec3 geoNormal = texels.geoNormal[texel];
                        Vec3 normal          = texels.normal[texel];
                        if (glm::dot(normal, geoNormal) < 0.1f)
                        {
                          normal = geoNormal;
                        }

                        const float size = texels.worldSize[texel];
                        const Vec3 origin =
                            texels.position[texel] + geoNormal * glm::max(MinOriginBias, OriginBiasTexels * size);

                        Pcg32 rng(TexelSeed(atlasIndex, texel, request.seed));

                        // Inside geometry? A texel of a floor that runs under a wall sees the wall's
                        // inside, i.e. back faces, close by. Such a texel would bake black and bleed
                        // into its lit neighbours through the filter, so it is left out and filled.
                        if (!scene.Empty())
                        {
                          const float reach = glm::max(ValidityMinDistance, ValidityTexelDistance * size);
                          int backfaces     = 0;
                          for (int r = 0; r < ValidityRays; ++r)
                          {
                            const Vec3 direction = rng.SampleCosineHemisphere(geoNormal);
                            RayHit hit;
                            if (scene.bvh.Intersect(origin, direction, reach, hit))
                            {
                              const Triangle& tri = triangles[hit.triangle];
                              const uint material = glm::min(tri.material, (uint) scene.materials.size() - 1);
                              if (!scene.materials[material].passesLight && glm::dot(FaceNormal(tri), direction) > 0.0f)
                              {
                                ++backfaces;
                              }
                            }
                          }

                          if ((float) backfaces > BackfaceThreshold * (float) ValidityRays)
                          {
                            invalidCount.fetch_add(1);
                            const size_t finished = done.fetch_add(1) + 1;
                            if (finished % progressStep == 0)
                            {
                              Report(request, (float) finished / (float) total, "Tracing texels");
                            }
                            return;
                          }
                        }

                        Vec3 sum(0.0f);
                        for (int s = 0; s < samples; ++s)
                        {
                          Vec3 direction    = rng.SampleCosineHemisphere(normal);

                          // A smooth normal tilts the hemisphere under the face; fold such a ray back
                          // above it instead of tracing into the surface itself.
                          const float below = glm::dot(direction, geoNormal);
                          if (below < 0.0f)
                          {
                            direction = glm::normalize(direction - 2.0f * below * geoNormal);
                          }

                          sum += TraceRadiance(context, origin, direction, rng);
                        }

                        // Cosine weighted sampling: the mean radiance is E / pi, the probe's unit.
                        color[texel]          = sum / (float) samples;
                        valid[texel]          = 1;

                        const size_t finished = done.fetch_add(1) + 1;
                        if (finished % progressStep == 0)
                        {
                          Report(request, (float) finished / (float) total, "Tracing texels");
                        }
                      });
      }

      /**
       * TraceAtlas on the GPU: the same texel set up, the same validity test and the same transport,
       * one compute invocation per texel.
       * @return False when the device failed; the caller then traces the atlas on the CPU.
       */
      bool TraceAtlasGpu(GpuPathTracer& tracer,
                         const LightmapBakeRequest& request,
                         uint atlasIndex,
                         const TexelBuffers& texels,
                         std::vector<Vec3>& color,
                         std::vector<ubyte>& valid,
                         std::atomic<size_t>& done,
                         size_t total,
                         std::atomic<size_t>& invalidCount,
                         String& error)
      {
        const size_t texelCount = texels.cover.size();
        color.assign(texelCount, Vec3(0.0f));
        valid.assign(texelCount, 0);

        std::vector<size_t> work;
        std::vector<GpuTexel> gpuTexels;
        for (size_t i = 0; i < texelCount; ++i)
        {
          if (texels.cover[i] == CoverNone)
          {
            continue;
          }

          const Vec3 geoNormal = texels.geoNormal[i];
          Vec3 normal          = texels.normal[i];
          if (glm::dot(normal, geoNormal) < 0.1f)
          {
            normal = geoNormal;
          }

          const float size  = texels.worldSize[i];
          const uint64 seed = TexelSeed(atlasIndex, i, request.seed);

          GpuTexel texel;
          texel.origin    = texels.position[i] + geoNormal * glm::max(MinOriginBias, OriginBiasTexels * size);
          texel.reach     = glm::max(ValidityMinDistance, ValidityTexelDistance * size);
          texel.normal    = normal;
          texel.seed      = (uint) (seed ^ (seed >> 32));
          texel.geoNormal = geoNormal;

          work.push_back(i);
          gpuTexels.push_back(texel);
        }

        const size_t doneBefore = done.load();
        GpuTraceParams params;
        params.samples           = glm::max(request.samples, 1);
        params.bounces           = glm::max(request.bounces, 0);
        params.validityRays      = ValidityRays;
        params.backfaceThreshold = BackfaceThreshold;
        params.cancel            = request.cancel;
        params.onProgress        = [&](size_t finished) -> void
        {
          done = doneBefore + finished;
          Report(request, (float) done.load() / (float) total, "Tracing texels on the GPU");
        };

        std::vector<Vec4> result;
        if (!tracer.Trace(gpuTexels, params, result, error))
        {
          done = doneBefore;
          return false;
        }

        size_t invalid = 0;
        for (size_t k = 0; k < work.size(); ++k)
        {
          const size_t texel = work[k];
          if (result[k].w > 0.0f)
          {
            color[texel] = Vec3(result[k]);
            valid[texel] = 1;
          }
          else
          {
            ++invalid;
          }
        }

        invalidCount.fetch_add(invalid);
        return true;
      }

      /** The GPU tracer of one bake, with its context current on the baking thread while it lives. */
      struct GpuSession
      {
        GpuBakeContext* context = nullptr;
        std::unique_ptr<GpuPathTracer> tracer;

        ~GpuSession()
        {
          // The tracer frees its GL objects, which needs the context still current.
          tracer = nullptr;
          if (context != nullptr)
          {
            context->ReleaseCurrent();
          }
        }

        void Start(const LightmapBakeRequest& request, const BakeScene& scene)
        {
          if (request.gpu == nullptr)
          {
            return;
          }

          if (!request.gpu->MakeCurrent())
          {
            TK_WRN("Lightmap bake: the GPU context could not be made current, tracing on the CPU.");
            return;
          }

          context = request.gpu;
          tracer  = std::make_unique<GpuPathTracer>();
          String gpuError;
          if (!tracer->Init(*request.gpu, gpuError) || !tracer->Upload(scene, gpuError))
          {
            TK_WRN("Lightmap bake: GPU tracer unavailable (%s), tracing on the CPU.", gpuError.c_str());
            tracer = nullptr;
          }
        }
      };

      /** Rec. 709 luminance, which the denoise compares texels by. */
      float Luminance(const Vec3& c) { return glm::dot(c, Vec3(0.2126f, 0.7152f, 0.0722f)); }

      /**
       * Edge aware a trous filter over the traced texels of one atlas, with the luminance edge stop of
       * SVGF (Schied et al. 2017).
       *
       * An a trous pass reads five taps per axis `step` texels apart and the step doubles every
       * iteration, so the fourth and fifth passes read 16 and 32 texels away. With only the normal
       * and position stops - and the position sigma grows with the step, so it does not stop the far
       * taps either - a sharp change in the light was averaged into texels that many steps away from
       * it: the dark edge of a chart came back as bright and dark lines across the chart, spaced at
       * the step, one more set per iteration.
       *
       * The luminance stop compares a tap to the centre in units of the centre's noise. The noise is
       * estimated once from the raw trace over each texel's 3x3 neighbourhood, and filtered along
       * with the colour (with the squared weights, as the variance of a weighted mean is), so every
       * pass knows how much noise is left and the later, wider passes only smooth what is still
       * noise.
       */
      void DenoiseAtlas(const LightmapBakeRequest& request,
                        UVec2 size,
                        const TexelBuffers& texels,
                        const std::vector<ubyte>& valid,
                        std::vector<Vec3>& color)
      {
        std::vector<Vec3> scratch(color.size());
        std::vector<float> variance(color.size(), 0.0f);
        std::vector<float> varianceScratch(color.size(), 0.0f);
        std::vector<float> varianceBlurred(color.size(), 0.0f);

        // The geometric part of a tap's weight: the a trous kernel, the normal stop and the position
        // stop. Zero when the tap is outside the atlas or carries no trace.
        const auto geometricWeight = [&](size_t center, int sx, int sy, int dx, int dy, float inv) -> float
        {
          if (sx < 0 || sy < 0 || sx >= (int) size.x || sy >= (int) size.y)
          {
            return 0.0f;
          }

          const size_t other = (size_t) sy * size.x + (size_t) sx;
          if (!valid[other])
          {
            return 0.0f;
          }

          const Vec3 dp       = texels.position[other] - texels.position[center];
          const float facing  = glm::max(glm::dot(texels.normal[other], texels.normal[center]), 0.0f);
          const float wNormal = std::pow(facing, DenoiseNormalPower);
          const float wPos    = std::exp(-glm::dot(dp, dp) * inv);
          return DenoiseKernel[dx + 2] * DenoiseKernel[dy + 2] * wNormal * wPos;
        };

        const auto positionInverse = [&](size_t center, int step) -> float
        {
          const float sigma = DenoisePositionSigma * (float) step * texels.worldSize[center];
          return sigma > 0.0f ? 1.0f / (2.0f * sigma * sigma) : 0.0f;
        };

        using poolstl::iota_iter;

        // The noise of the raw trace: the luminance variance over the 3x3 neighbourhood, weighted
        // by the same normal and position stops, so a neighbour across an edge does not count as
        // noise.
        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<uint>(0),
                      iota_iter<uint>(size.y),
                      [&](uint y)
                      {
                        for (uint x = 0; x < size.x; ++x)
                        {
                          const size_t center = (size_t) y * size.x + x;
                          if (!valid[center])
                          {
                            continue;
                          }

                          const float inv  = positionInverse(center, 1);
                          float weightSum  = 0.0f;
                          float mean       = 0.0f;
                          float meanSquare = 0.0f;
                          for (int dy = -1; dy <= 1; ++dy)
                          {
                            for (int dx = -1; dx <= 1; ++dx)
                            {
                              const float w = geometricWeight(center, (int) x + dx, (int) y + dy, dx, dy, inv);
                              if (w <= 0.0f)
                              {
                                continue;
                              }

                              const float l =
                                  Luminance(color[(size_t) ((int) y + dy) * size.x + (size_t) ((int) x + dx)]);
                              mean       += w * l;
                              meanSquare += w * l * l;
                              weightSum  += w;
                            }
                          }

                          if (weightSum > 0.0f)
                          {
                            mean             /= weightSum;
                            meanSquare       /= weightSum;
                            variance[center]  = glm::max(meanSquare - mean * mean, 0.0f);
                          }
                        }
                      });

        for (int iteration = 0; iteration < request.denoise; ++iteration)
        {
          const int step = 1 << iteration;

          // The luminance stop reads a 3x3 blur of the variance, as SVGF does: a single texel's
          // estimate is itself noisy.
          std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                        iota_iter<uint>(0),
                        iota_iter<uint>(size.y),
                        [&](uint y)
                        {
                          for (uint x = 0; x < size.x; ++x)
                          {
                            const size_t center = (size_t) y * size.x + x;
                            if (!valid[center])
                            {
                              varianceBlurred[center] = 0.0f;
                              continue;
                            }

                            float sum       = 0.0f;
                            float weightSum = 0.0f;
                            for (int dy = -1; dy <= 1; ++dy)
                            {
                              for (int dx = -1; dx <= 1; ++dx)
                              {
                                const int sx = (int) x + dx;
                                const int sy = (int) y + dy;
                                if (sx < 0 || sy < 0 || sx >= (int) size.x || sy >= (int) size.y)
                                {
                                  continue;
                                }

                                const size_t other = (size_t) sy * size.x + (size_t) sx;
                                if (!valid[other])
                                {
                                  continue;
                                }

                                const float w  = DenoiseKernel[dx + 2] * DenoiseKernel[dy + 2];
                                sum           += w * variance[other];
                                weightSum     += w;
                              }
                            }

                            varianceBlurred[center] = weightSum > 0.0f ? sum / weightSum : variance[center];
                          }
                        });

          std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                        iota_iter<uint>(0),
                        iota_iter<uint>(size.y),
                        [&](uint y)
                        {
                          for (uint x = 0; x < size.x; ++x)
                          {
                            const size_t center = (size_t) y * size.x + x;
                            if (!valid[center])
                            {
                              scratch[center]         = color[center];
                              varianceScratch[center] = variance[center];
                              continue;
                            }

                            const float inv     = positionInverse(center, step);
                            const float lCenter = Luminance(color[center]);
                            const float lumaInv = 1.0f / (DenoiseLuminanceSigma * std::sqrt(varianceBlurred[center]) +
                                                          DenoiseLuminanceEpsilon);

                            Vec3 sum(0.0f);
                            float weightSum   = 0.0f;
                            float varianceSum = 0.0f;
                            for (int dy = -2; dy <= 2; ++dy)
                            {
                              const int sy = (int) y + dy * step;
                              for (int dx = -2; dx <= 2; ++dx)
                              {
                                const int sx  = (int) x + dx * step;
                                const float g = geometricWeight(center, sx, sy, dx, dy, inv);
                                if (g <= 0.0f)
                                {
                                  continue;
                                }

                                const size_t other  = (size_t) sy * size.x + (size_t) sx;
                                const float wLuma   = std::exp(-std::abs(Luminance(color[other]) - lCenter) * lumaInv);
                                const float w       = g * wLuma;

                                sum                += color[other] * w;
                                varianceSum        += w * w * variance[other];
                                weightSum          += w;
                              }
                            }

                            if (weightSum > 0.0f)
                            {
                              scratch[center]         = sum / weightSum;
                              varianceScratch[center] = varianceSum / (weightSum * weightSum);
                            }
                            else
                            {
                              scratch[center]         = color[center];
                              varianceScratch[center] = variance[center];
                            }
                          }
                        });

          color.swap(scratch);
          variance.swap(varianceScratch);
        }
      }

      /** Grows the traced texels into the empty ones around them, for bilinear filtering. */
      void DilateAtlas(UVec2 size, std::vector<ubyte>& valid, std::vector<Vec3>& color)
      {
        std::vector<ubyte> nextValid;
        std::vector<Vec3> nextColor;

        for (int pass = 0; pass < DilationPasses; ++pass)
        {
          nextValid = valid;
          nextColor = color;
          bool grew = false;

          for (uint y = 0; y < size.y; ++y)
          {
            for (uint x = 0; x < size.x; ++x)
            {
              const size_t center = (size_t) y * size.x + x;
              if (valid[center])
              {
                continue;
              }

              Vec3 sum(0.0f);
              int count = 0;
              for (int dy = -1; dy <= 1; ++dy)
              {
                for (int dx = -1; dx <= 1; ++dx)
                {
                  const int sx = (int) x + dx;
                  const int sy = (int) y + dy;
                  if (sx < 0 || sy < 0 || sx >= (int) size.x || sy >= (int) size.y)
                  {
                    continue;
                  }

                  const size_t other = (size_t) sy * size.x + (size_t) sx;
                  if (valid[other])
                  {
                    sum += color[other];
                    ++count;
                  }
                }
              }

              if (count > 0)
              {
                nextColor[center] = sum / (float) count;
                nextValid[center] = 1;
                grew              = true;
              }
            }
          }

          valid.swap(nextValid);
          color.swap(nextColor);
          if (!grew)
          {
            break;
          }
        }
      }

      /**
       * Unwraps every mesh at the density its entities ask for and packs the entity rectangles.
       * @return False when the scene does not fit even at the lowest density.
       */
      bool UnwrapAndPack(LightmapBakeJob& job,
                         const LightmapBakeRequest& request,
                         UnwrapSet& unwraps,
                         float densityScale,
                         std::vector<PackedUnwrap>& packed,
                         uint& atlasCount,
                         UVec2& usedExtent,
                         String& error)
      {
        const uint atlasSize = request.atlasSize;
        const uint gap       = glm::max(request.padding, 2u);
        const float maxSide  = (float) (atlasSize - 2 * gap);

        // Local density per mesh: the lowest any of its entities needs, so every entity's rectangle
        // is the unwrap scaled up, and the padding never shrinks below what was asked for.
        std::vector<float> localDensity(job.meshes.size(), 0.0f);
        for (const LightmapInstance& instance : job.instances)
        {
          const LightmapMeshSource& mesh = job.meshes[instance.mesh];
          const float scale              = std::sqrt(instance.worldArea / glm::max(mesh.area, 1.0e-12f));
          const float local              = instance.density * densityScale * scale;
          float& current                 = localDensity[instance.mesh];
          current                        = current == 0.0f ? local : glm::min(current, local);
        }

        // Meshes pack independently, so they run in parallel; xatlas itself is built single threaded
        // (see CMakeLists.txt). A failure is recorded per mesh and reported in mesh order afterwards.
        packed.assign(job.meshes.size(), PackedUnwrap {});
        std::vector<ubyte> tooLarge(job.meshes.size(), 0);

        using poolstl::iota_iter;
        std::for_each(
            TKExecByConditional(true, WorkerManager::BulkPool),
            iota_iter<size_t>(0),
            iota_iter<size_t>(job.meshes.size()),
            [&](size_t m)
            {
              xatlas::Atlas* atlas = unwraps.atlases[m];
              if (atlas == nullptr || localDensity[m] <= 0.0f)
              {
                return;
              }

              float density = localDensity[m];
              for (int attempt = 0; attempt < MaxPackAttempts; ++attempt)
              {
                xatlas::PackOptions options;
                options.padding       = request.padding;
                options.bilinear      = true;
                options.blockAlign    = false;
                options.texelsPerUnit = density;
                options.resolution    = 0;
                xatlas::PackCharts(atlas, options);

                const float side = (float) glm::max(atlas->width, atlas->height);
                if (atlas->atlasCount <= 1 && side <= maxSide)
                {
                  break;
                }

                // A mesh too large for one atlas at this density is unwrapped coarser; its entities
                // then get fewer texels than asked for, which the log names.
                density *= glm::min(PackRetryScale, maxSide / glm::max(side, 1.0f));
              }

              if (atlas->atlasCount > 1 || (float) glm::max(atlas->width, atlas->height) > maxSide)
              {
                tooLarge[m] = 1;
                return;
              }

              if (density < localDensity[m] * 0.99f)
              {
                TK_WRN("Lightmap bake: '%s' is too large for a %u atlas at the asked density; it gets %.2f texels per "
                       "local unit instead of %.2f.",
                       job.meshes[m].file.c_str(),
                       atlasSize,
                       density,
                       localDensity[m]);
              }

              packed[m].localTexelsPerUnit = density;
              packed[m].width              = glm::max(atlas->width, 1u);
              packed[m].height             = glm::max(atlas->height, 1u);
            });

        for (size_t m = 0; m < job.meshes.size(); ++m)
        {
          if (tooLarge[m] != 0)
          {
            error = "The mesh '" + job.meshes[m].file + "' does not fit a lightmap atlas; raise AtlasSize.";
            return false;
          }
        }

        // Rectangles, largest first, onto shelves.
        for (LightmapInstance& instance : job.instances)
        {
          const LightmapMeshSource& mesh = job.meshes[instance.mesh];
          const PackedUnwrap& unwrap     = packed[instance.mesh];
          const float scale              = std::sqrt(instance.worldArea / glm::max(mesh.area, 1.0e-12f));
          float factor     = instance.density * densityScale * scale / glm::max(unwrap.localTexelsPerUnit, 1.0e-12f);
          factor           = glm::max(factor, 1.0f);

          const float side = (float) glm::max(unwrap.width, unwrap.height) * factor;
          if (side > maxSide)
          {
            factor = maxSide / (float) glm::max(unwrap.width, unwrap.height);
          }

          instance.rectSize = UVec2(glm::max((uint) std::ceil((float) unwrap.width * factor), 1u),
                                    glm::max((uint) std::ceil((float) unwrap.height * factor), 1u));
          instance.atlas    = -1;
        }

        std::vector<size_t> order(job.instances.size());
        for (size_t i = 0; i < order.size(); ++i)
        {
          order[i] = i;
        }

        std::sort(order.begin(),
                  order.end(),
                  [&job](size_t a, size_t b)
                  {
                    const UVec2& ra = job.instances[a].rectSize;
                    const UVec2& rb = job.instances[b].rectSize;
                    return ra.y != rb.y ? ra.y > rb.y : (ra.x != rb.x ? ra.x > rb.x : a < b);
                  });

        ShelfPacker packer(atlasSize, request.maxAtlases, gap);
        for (size_t index : order)
        {
          LightmapInstance& instance = job.instances[index];
          int atlas                  = -1;
          UVec2 origin(0);
          if (!packer.Place(instance.rectSize, atlas, origin))
          {
            return false;
          }

          instance.atlas   = atlas;
          instance.rectMin = origin;
        }

        atlasCount = packer.AtlasCount();
        usedExtent = packer.UsedExtent();
        return true;
      }
    } // namespace

    bool PrepareLightmapBake(const LightmapBakeRequest& request, LightmapBakeJob& job, String& error)
    {
      job = LightmapBakeJob {};

      if (request.scene == nullptr)
      {
        error = "No scene to bake.";
        return false;
      }

      if (!BuildBakeScene(request.scene, job.scene, error))
      {
        return false;
      }

      std::map<MeshKey, uint> meshIndex;

      for (const EntityPtr& entityPtr : request.scene->GetEntities())
      {
        Entity* entity = entityPtr.get();
        if (entity == nullptr)
        {
          continue;
        }

        LightmapComponent* existing = entity->GetComponentFast<LightmapComponent>();
        const auto skip             = [&job, &entityPtr, existing]() -> void
        {
          if (existing != nullptr)
          {
            job.cleared.push_back(entityPtr);
          }
        };

        MeshComponent* meshComp = entity->GetComponentFast<MeshComponent>();
        if (!entity->IsVisible() || !IsBakeGeometry(entity) || meshComp == nullptr ||
            meshComp->GetMeshVal() == nullptr)
        {
          skip();
          continue;
        }

        const MeshPtr& mesh = meshComp->GetMeshVal();
        if (mesh->IsSkinned() || entity->GetComponentFast<SkeletonComponent>() != nullptr)
        {
          skip();
          continue;
        }

        const float scale = existing != nullptr ? existing->GetLightmapScaleVal() : 1.0f;
        if (scale <= 0.0f)
        {
          skip();
          continue;
        }

        if (entity->GetPrefabRoot() != nullptr)
        {
          ++job.skippedPrefabEntities;
          skip();
          continue;
        }

        if (AllTranslucent(entity, mesh->GetAllMeshes()))
        {
          skip();
          continue;
        }

        // One unwrap per mesh and scale shape; see UnwrapScale.
        const Mat4 world       = entity->m_node->GetTransform(TransformationSpace::TS_WORLD);
        const Vec3 unwrapScale = UnwrapScale(world);
        const MeshKey key {mesh.get(), glm::ivec3(glm::round(unwrapScale * ScaleQuantization))};

        uint index = 0;
        auto found = meshIndex.find(key);
        if (found == meshIndex.end())
        {
          LightmapMeshSource source;
          if (!SnapshotMesh(mesh, unwrapScale, source))
          {
            meshIndex[key] = UINT32_MAX;
            skip();
            continue;
          }

          source.unwrapScale = unwrapScale;
          index              = (uint) job.meshes.size();
          meshIndex[key]     = index;
          job.meshes.push_back(std::move(source));
        }
        else
        {
          index = found->second;
          if (index == UINT32_MAX)
          {
            skip();
            continue;
          }
        }

        LightmapInstance instance;
        instance.entity    = entityPtr;
        instance.mesh      = index;
        instance.world     = world;
        instance.worldArea = WorldArea(job.meshes[index], instance.world);
        instance.density   = request.texelsPerUnit * scale;
        if (instance.worldArea <= 0.0f)
        {
          skip();
          continue;
        }

        job.instances.push_back(instance);
      }

      if (job.instances.empty())
      {
        error = "The scene has no static mesh to lightmap.";
        return false;
      }

      return true;
    }

    bool BakeLightmaps(LightmapBakeJob& job,
                       const LightmapBakeRequest& request,
                       LightmapData& out,
                       LightmapBakeStats& stats,
                       String& error)
    {
      const auto start = std::chrono::steady_clock::now();

      error.clear();
      out   = LightmapData {};
      stats = LightmapBakeStats {};

      if (job.instances.empty() || request.atlasSize < 64 || request.texelsPerUnit <= 0.0f)
      {
        error = "Nothing to bake, or the atlas size and density are not usable.";
        return false;
      }

      // 1. Budget: lower the density up front when the scene would not fit, rather than finding
      //    out after the unwrap.
      double estimate = 0.0;
      for (const LightmapInstance& instance : job.instances)
      {
        estimate += (double) instance.worldArea * instance.density * instance.density / ChartUtilization;
      }

      const double capacity = (double) request.maxAtlases * request.atlasSize * request.atlasSize * AtlasBudgetShare;
      float densityScale    = 1.0f;
      if (estimate > capacity)
      {
        densityScale = (float) std::sqrt(capacity / estimate);
        TK_LOG("Lightmap bake: the scene needs about %.1f M texels at %.2f texels per unit; lowering the density to "
               "%.2f to fit %u atlases of %u.",
               estimate / 1.0e6,
               request.texelsPerUnit,
               request.texelsPerUnit * densityScale,
               request.maxAtlases,
               request.atlasSize);
      }

      // 2. Charts: once per mesh, independent of the density.
      // One xatlas atlas per mesh, charted in parallel across meshes.
      UnwrapSet unwraps;
      unwraps.atlases.assign(job.meshes.size(), nullptr);
      std::atomic<size_t> unwrapped {0};

      using poolstl::iota_iter;
      std::for_each(
          TKExecByConditional(true, WorkerManager::BulkPool),
          iota_iter<size_t>(0),
          iota_iter<size_t>(job.meshes.size()),
          [&](size_t m)
          {
            if (Cancelled(request))
            {
              return;
            }

            xatlas::Atlas* atlas           = xatlas::Create();
            unwraps.atlases[m]             = atlas;

            bool added                     = true;
            const LightmapMeshSource& mesh = job.meshes[m];
            for (const LightmapSubMeshSource& sub : mesh.subMeshes)
            {
              xatlas::MeshDecl decl;
              decl.vertexCount                  = (uint32_t) sub.positions.size();
              decl.vertexPositionData           = sub.positions.data();
              decl.vertexPositionStride         = sizeof(Vec3);
              decl.vertexNormalData             = sub.normals.data();
              decl.vertexNormalStride           = sizeof(Vec3);
              decl.indexCount                   = (uint32_t) sub.indices.size();
              decl.indexData                    = sub.indices.data();
              decl.indexFormat                  = xatlas::IndexFormat::UInt32;

              const xatlas::AddMeshError result = xatlas::AddMesh(atlas, decl, (uint32_t) mesh.subMeshes.size());
              if (result != xatlas::AddMeshError::Success)
              {
                TK_WRN("Lightmap bake: xatlas refused a submesh of '%s': %s.",
                       mesh.file.c_str(),
                       xatlas::StringForEnum(result));
                added = false;
                break;
              }
            }

            if (!added)
            {
              xatlas::Destroy(atlas);
              unwraps.atlases[m] = nullptr;
              return;
            }

            xatlas::ComputeCharts(atlas);
            Report(request, (float) (unwrapped.fetch_add(1) + 1) / (float) job.meshes.size(), "Unwrapping meshes");
          });

      if (Cancelled(request))
      {
        error = "The bake was cancelled.";
        return false;
      }

      // A mesh xatlas could not take leaves its entities out of the bake.
      job.instances.erase(std::remove_if(job.instances.begin(),
                                         job.instances.end(),
                                         [&unwraps](const LightmapInstance& instance)
                                         { return unwraps.atlases[instance.mesh] == nullptr; }),
                          job.instances.end());
      if (job.instances.empty())
      {
        error = "No mesh of the scene could be unwrapped.";
        return false;
      }

      // 3. Pack, lowering the density until it fits.
      std::vector<PackedUnwrap> packed;
      uint atlasCount = 0;
      UVec2 extent(0);
      bool fits = false;
      for (int attempt = 0; attempt < MaxPackAttempts && !fits; ++attempt)
      {
        Report(request, 0.0f, "Packing atlases");
        fits = UnwrapAndPack(job, request, unwraps, densityScale, packed, atlasCount, extent, error);
        if (!error.empty())
        {
          return false;
        }

        if (!fits)
        {
          densityScale *= PackRetryScale;
          if (request.texelsPerUnit * densityScale < MinTexelsPerUnit)
          {
            break;
          }
        }
      }

      if (!fits)
      {
        error = "The scene does not fit the lightmap atlases; raise MaxAtlases or AtlasSize.";
        return false;
      }

      // Every atlas shares a size. A bake that fills one atlas only is trimmed to what it uses.
      const uint gap  = glm::max(request.padding, 2u);
      out.atlasWidth  = atlasCount == 1 ? glm::min(request.atlasSize, extent.x + gap) : request.atlasSize;
      out.atlasHeight = atlasCount == 1 ? glm::min(request.atlasSize, extent.y + gap) : request.atlasSize;
      out.atlasWidth  = (out.atlasWidth + 3u) & ~3u;
      out.atlasHeight = (out.atlasHeight + 3u) & ~3u;
      out.atlasWidth  = glm::min(out.atlasWidth, request.atlasSize);
      out.atlasHeight = glm::min(out.atlasHeight, request.atlasSize);

      // The unwraps in the file, normalized to the mesh's square.
      out.unwraps.resize(job.meshes.size());
      for (size_t m = 0; m < job.meshes.size(); ++m)
      {
        const xatlas::Atlas* atlas = unwraps.atlases[m];
        LightmapMeshUnwrap& unwrap = out.unwraps[m];
        unwrap.meshFile            = job.meshes[m].file;
        if (atlas == nullptr)
        {
          continue;
        }

        const Vec2 invSize(1.0f / (float) packed[m].width, 1.0f / (float) packed[m].height);
        unwrap.subMeshes.resize(atlas->meshCount);
        for (uint32_t s = 0; s < atlas->meshCount; ++s)
        {
          const xatlas::Mesh& source = atlas->meshes[s];
          LightmapSubMeshUnwrap& sub = unwrap.subMeshes[s];
          sub.sourceVertexCount      = (uint) job.meshes[m].subMeshes[s].positions.size();
          sub.xref.resize(source.vertexCount);
          sub.uv.resize(source.vertexCount);
          for (uint32_t v = 0; v < source.vertexCount; ++v)
          {
            sub.xref[v] = source.vertexArray[v].xref;
            sub.uv[v]   = Vec2(source.vertexArray[v].uv[0], source.vertexArray[v].uv[1]) * invSize;
          }
          sub.indices.assign(source.indexArray, source.indexArray + source.indexCount);
        }
      }

      // The unwraps are copied out; the charts xatlas keeps for repacking are not needed any more.
      unwraps.Release();

      // Rectangles to scale and offset.
      const Vec2 atlasDims((float) out.atlasWidth, (float) out.atlasHeight);
      for (LightmapInstance& instance : job.instances)
      {
        instance.scaleOffset = Vec4(Vec2(instance.rectSize) / atlasDims, Vec2(instance.rectMin) / atlasDims);
      }

      // 4. Rasterize and trace, atlas by atlas so only one set of texel buffers is alive.
      size_t totalTexels = 0;
      std::vector<TexelBuffers> rasters(atlasCount);
      const UVec2 size(out.atlasWidth, out.atlasHeight);
      for (uint a = 0; a < atlasCount; ++a)
      {
        rasters[a].Resize((size_t) size.x * size.y);

        std::vector<size_t> members;
        for (size_t i = 0; i < job.instances.size(); ++i)
        {
          if (job.instances[i].atlas == (int) a)
          {
            members.push_back(i);
          }
        }

        // Rectangles are at least two texels apart and a triangle writes at most one texel past its
        // own rectangle, so the instances of an atlas can be rasterized in parallel.
        using poolstl::iota_iter;
        std::for_each(
            TKExecByConditional(true, WorkerManager::BulkPool),
            iota_iter<size_t>(0),
            iota_iter<size_t>(members.size()),
            [&](size_t k)
            {
              const LightmapInstance& instance = job.instances[members[k]];
              RasterizeInstance(job.meshes[instance.mesh], out.unwraps[instance.mesh], instance, size.x, rasters[a]);
            });

        for (ubyte cover : rasters[a].cover)
        {
          totalTexels += cover != CoverNone ? 1 : 0;
        }
      }

      GpuSession gpu;
      gpu.Start(request, job.scene);
      stats.device = gpu.tracer != nullptr ? gpu.tracer->DeviceName() : String("CPU");
      TK_LOG("Lightmap bake: tracing %zu texels over %zu triangles (%zu BVH nodes), %zu lights, %d samples and %d "
             "bounces on %s.",
             totalTexels,
             job.scene.bvh.Triangles().size(),
             job.scene.bvh.Nodes().size(),
             job.scene.lights.size(),
             request.samples,
             request.bounces,
             stats.device.c_str());

      std::atomic<size_t> done {0};
      std::atomic<size_t> invalid {0};
      out.atlases.resize(atlasCount);

      // The filtering of one atlas runs on the CPU while the next one traces, so the GPU does not sit
      // idle through every denoise and dilation. At most one atlas waits for its filtering, which
      // bounds the texel buffers alive at a time to two atlases. Waited for on every way out.
      std::future<void> filtering;
      for (uint a = 0; a < atlasCount; ++a)
      {
        std::vector<Vec3> color;
        std::vector<ubyte> valid;
        const size_t total = glm::max<size_t>(totalTexels, 1);

        bool traced        = false;
        if (gpu.tracer != nullptr)
        {
          // Per atlas timing in the log: wall time against the GPU's own time tells a device that is
          // slow from one that waits.
          const auto atlasStart          = std::chrono::steady_clock::now();
          const GpuTraceStats statsStart = gpu.tracer->Stats();
          const size_t doneStart         = done.load();

          String gpuError;
          traced = TraceAtlasGpu(*gpu.tracer, request, a, rasters[a], color, valid, done, total, invalid, gpuError);
          if (traced)
          {
            const GpuTraceStats& statsEnd = gpu.tracer->Stats();
            TK_LOG("Lightmap bake: atlas %u of %u, %zu texels in %.2f s, %.2f s of it on the GPU in %zu dispatches, "
                   "the longest %.3f s.",
                   a + 1,
                   atlasCount,
                   done.load() - doneStart,
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - atlasStart).count(),
                   statsEnd.gpuSeconds - statsStart.gpuSeconds,
                   statsEnd.dispatches - statsStart.dispatches,
                   statsEnd.longest);
          }
          if (!traced && !Cancelled(request))
          {
            TK_WRN("Lightmap bake: GPU trace failed (%s), the rest goes to the CPU.", gpuError.c_str());
            gpu.tracer   = nullptr;
            stats.device = "CPU";
          }
        }

        if (!traced && !Cancelled(request))
        {
          TraceAtlas(job.scene, request, a, rasters[a], color, valid, done, total, invalid);
        }

        if (filtering.valid())
        {
          filtering.get();
        }

        if (Cancelled(request))
        {
          error = "The bake was cancelled.";
          return false;
        }

        filtering = std::async(
            std::launch::async,
            [&request, &rasters, &out, size, a, color = std::move(color), valid = std::move(valid)]() mutable -> void
            {
              if (request.denoise > 0)
              {
                DenoiseAtlas(request, size, rasters[a], valid, color);
              }

              const std::vector<ubyte> covered = rasters[a].cover;
              DilateAtlas(size, valid, color);

              std::vector<uint16>& pixels = out.atlases[a];
              pixels.resize((size_t) size.x * size.y * 4);
              const uint16 one  = ProbeHalfFromFloat(1.0f);
              const uint16 zero = ProbeHalfFromFloat(0.0f);
              for (size_t i = 0; i < color.size(); ++i)
              {
                const Vec3 c      = valid[i] ? glm::max(color[i], Vec3(0.0f)) : Vec3(0.0f);
                pixels[i * 4 + 0] = ProbeHalfFromFloat(c.x);
                pixels[i * 4 + 1] = ProbeHalfFromFloat(c.y);
                pixels[i * 4 + 2] = ProbeHalfFromFloat(c.z);
                pixels[i * 4 + 3] = covered[i] != CoverNone ? one : zero;
              }

              // The texel buffers of a finished atlas are the bulk of the memory.
              rasters[a] = TexelBuffers {};
            });
      }

      if (filtering.valid())
      {
        Report(request, 1.0f, "Filtering");
        filtering.get();
      }

      stats.seconds       = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      stats.texelsPerUnit = request.texelsPerUnit * densityScale;
      stats.atlases       = atlasCount;
      stats.atlasSize     = size;
      stats.coveredTexels = totalTexels;
      stats.invalidTexels = invalid.load();
      stats.instances     = (uint) job.instances.size();
      stats.meshes        = (uint) job.meshes.size();

      TK_LOG("Lightmap bake: %u entities, %u meshes, %u atlases of %ux%u, %zu texels (%zu inside geometry) at %.2f "
             "texels per unit in %.1f s on %s.",
             stats.instances,
             stats.meshes,
             stats.atlases,
             size.x,
             size.y,
             stats.coveredTexels,
             stats.invalidTexels,
             stats.texelsPerUnit,
             stats.seconds,
             stats.device.c_str());

      Report(request, 1.0f, "Done");
      return true;
    }

    void ApplyLightmapBake(const LightmapBakeJob& job, const String& file)
    {
      // The file on disk changed under the same name: whoever loads it next has to read it again.
      LightmapComponent::ForgetCachedBake(file);

      for (const std::weak_ptr<Entity>& weak : job.cleared)
      {
        if (EntityPtr entity = weak.lock())
        {
          if (LightmapComponentPtr component = entity->GetComponent<LightmapComponent>())
          {
            component->ClearBake();
          }
        }
      }

      for (const LightmapInstance& instance : job.instances)
      {
        EntityPtr entity = instance.entity.lock();
        if (entity == nullptr || instance.atlas < 0)
        {
          continue;
        }

        LightmapComponentPtr component = entity->GetComponent<LightmapComponent>();
        if (component == nullptr)
        {
          component = MakeNewPtr<LightmapComponent>();
          entity->AddComponent(component);
        }

        component->ApplyBake(file, (int) instance.mesh, instance.atlas, instance.scaleOffset);
      }
    }

  } // namespace LightProbeBake
} // namespace ToolKit
