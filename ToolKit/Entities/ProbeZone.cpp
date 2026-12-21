/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeZone.h"

#include "Camera.h"
#include "Light.h"
#include "Logger.h"
#include "Material.h"
#include "MaterialComponent.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "MeshComponent.h"
#include "Node.h"
#include "Scene.h"
#include "Surface.h"
#include "TriangleBvh.h"

#include <algorithm>

#include <DebugNew.h>

namespace ToolKit
{

  namespace
  {
    /** About a room, standing on the node. */
    const Vec3 DefaultProbeZoneSize     = Vec3(6.0f, 3.0f, 6.0f);

    constexpr int DefaultFitSampleCount = 512;
    constexpr int MinFitSampleCount     = 64;
    constexpr int MaxFitSampleCount     = 16384;

    /** Farthest surface a fit ray looks for, in meters. */
    constexpr float FitReach            = 50.0f;

    /** How far the fit starts from the surface the node stands on, along its normal, in meters. */
    constexpr float FitSurfaceOffset    = 0.3f;

    /** Room added behind each found wall, so a point on it is inside the box, in meters. */
    constexpr float FitMargin           = 0.05f;

    /** Share of the rays that may meet a back face first; more means the start is inside geometry. */
    constexpr float FitMaxBackfaceShare = 0.25f;

    /** Back faces a ray passes through before it is given up. */
    constexpr int FitMaxPassedFaces     = 16;

    /** Step past a back face before the ray goes on, in meters. */
    constexpr float FitPassStep         = 1.0e-3f;

    /** A hit this many standard deviations farther than the average hit is an outlier. */
    constexpr float FitOutlierSigma     = 2.5f;

    /** An outlier this many times farther than the hit before it lies past a gap. */
    constexpr float FitGapRatio         = 1.4f;

    /** Largest slope, as the normal's up component, of a surface that counts as an upright wall. */
    constexpr float FitWallMaxUp        = 0.3f;

    /** Smallest cosine between a surface's normal and a box face's for the surface to place the face. */
    constexpr float FitFacingCosine     = 0.8f;

    /** Hits within this depth of each other are one wall, in meters. */
    constexpr float FitWallDepth        = 0.2f;

    /** Fewest hits that make a wall. */
    constexpr size_t FitMinWallHits     = 3;

    /** Degrees the heading repeats in: a box turned by a right angle is the same box. */
    constexpr int HeadingBins           = 90;

    /** Degrees around the fullest heading bin that are averaged. */
    constexpr int HeadingWindow         = 3;

    /** A mesh the fit rays are tested against, in the mesh's own space. */
    struct FitMesh
    {
      TriangleBvhPtr bvh;
      BoundingBox worldBox;
      Mat4 world;
      Mat4 inverseWorld;
      Mat3 normalMatrix;
      /** Per triangle group: whether the surface is drawn from both sides. */
      std::vector<bool> twoSided;

      Vec3 Normal(uint triangle) const
      {
        const BvhTriangle& tri = bvh->Triangles()[triangle];
        return glm::normalize(normalMatrix * glm::cross(tri.p1 - tri.p0, tri.p2 - tri.p0));
      }

      bool TwoSided(uint triangle) const
      {
        const uint group = bvh->Triangles()[triangle].group;
        return group < twoSided.size() && twoSided[group];
      }
    };

    typedef std::vector<FitMesh> FitMeshArray;

    /** A surface point a fit ray found; the normal faces the ray. */
    struct FitHit
    {
      Vec3 position  = Vec3(0.0f);
      Vec3 normal    = Vec3(0.0f);
      float distance = TK_FLT_MAX;
      bool backface  = false;
      bool far       = false; //!< Much farther than the average hit, see SortOutFarHits.
    };

    typedef std::vector<FitHit> FitHitArray;

    /** The box a fit found, in world space around `centre`, turned by `heading` about the up axis. */
    struct FitBox
    {
      Vec3 centre   = Vec3(0.0f);
      Vec3 size     = Vec3(0.0f);
      float heading = 0.0f;
      int faces     = 0; //!< Faces a surface was found for.
    };

    /** The static meshes of the scene within reach of `origin`. */
    FitMeshArray GatherFitMeshes(const ScenePtr& scene, const Vec3& origin)
    {
      FitMeshArray meshes;
      for (const EntityPtr& ntt : scene->GetEntities())
      {
        // The editor gives cameras and lights gizmo meshes, and a surface is user interface.
        if (!ntt->IsVisible() || ntt->IsA<Camera>() || ntt->IsA<Light>() || ntt->IsA<Surface>())
        {
          continue;
        }

        MeshComponentPtr meshComponent = ntt->GetMeshComponent();
        MeshPtr mesh                   = meshComponent != nullptr ? meshComponent->GetMeshVal() : nullptr;
        if (mesh == nullptr || mesh->IsSkinned())
        {
          continue;
        }

        FitMesh fit;
        fit.worldBox       = ntt->GetBoundingBox(true);
        const Vec3 nearest = glm::clamp(origin, fit.worldBox.min, fit.worldBox.max);
        if (glm::distance(nearest, origin) > FitReach)
        {
          continue;
        }

        fit.bvh = mesh->GetTriangleBvh();
        if (fit.bvh == nullptr || fit.bvh->Empty())
        {
          continue;
        }

        fit.world                      = ntt->m_node->GetTransform(TransformationSpace::TS_WORLD);
        fit.inverseWorld               = glm::inverse(fit.world);
        fit.normalMatrix               = glm::transpose(Mat3(fit.inverseWorld));

        // The material a sub mesh is drawn with: the component's slot first, then the mesh's own.
        MaterialComponentPtr materials = ntt->GetMaterialComponent();
        const MeshRawPtrArray& parts   = mesh->GetAllMeshes();
        for (size_t i = 0; i < parts.size(); ++i)
        {
          MaterialPtr material = parts[i]->m_material;
          if (materials != nullptr && i < materials->GetMaterialList().size() &&
              materials->GetMaterialList()[i] != nullptr)
          {
            material = materials->GetMaterialList()[i];
          }
          fit.twoSided.push_back(material != nullptr && material->cullMode == CullingType::TwoSided);
        }

        meshes.push_back(std::move(fit));
      }

      return meshes;
    }

    /** Nearest surface along the ray, whichever side it shows. */
    bool CastFitRay(const FitMeshArray& meshes, const Vec3& origin, const Vec3& direction, float reach, FitHit& hit)
    {
      hit.distance = reach;
      bool found   = false;
      for (const FitMesh& mesh : meshes)
      {
        // Slab test against the world box, cheaper than entering every tree.
        const Vec3 inverse = 1.0f / direction;
        const Vec3 t0      = (mesh.worldBox.min - Vec3(FitPassStep) - origin) * inverse;
        const Vec3 t1      = (mesh.worldBox.max + Vec3(FitPassStep) - origin) * inverse;
        const Vec3 tNear   = glm::min(t0, t1);
        const Vec3 tFar    = glm::max(t0, t1);
        const float enter  = glm::max(glm::max(tNear.x, tNear.y), glm::max(tNear.z, 0.0f));
        const float leave  = glm::min(glm::min(tFar.x, tFar.y), glm::min(tFar.z, hit.distance));
        if (enter > leave)
        {
          continue;
        }

        // The tree takes a unit direction, so distances are scaled between the two spaces.
        const Vec3 localOrigin    = Vec3(mesh.inverseWorld * Vec4(origin, 1.0f));
        const Vec3 localDirection = Vec3(mesh.inverseWorld * Vec4(direction, 0.0f));
        const float scale         = glm::length(localDirection);
        BvhRayHit local;
        if (!(scale > 0.0f) || !mesh.bvh->Intersect(localOrigin, localDirection / scale, hit.distance * scale, local))
        {
          continue;
        }

        const Vec3 normal = mesh.Normal(local.triangle);
        const bool behind = glm::dot(normal, direction) > 0.0f;
        hit.distance      = local.t / scale;
        hit.position      = origin + direction * hit.distance;
        hit.normal        = behind ? -normal : normal;
        hit.backface      = behind && !mesh.TwoSided(local.triangle);
        found             = true;
      }

      return found;
    }

    /**
     * Casts `count` evenly spread rays and keeps the hits on the front of a surface.
     * @return False when too many rays meet a back face first: the origin is inside geometry.
     */
    bool CastFitSphere(const FitMeshArray& meshes, const Vec3& origin, uint count, FitHitArray& hits)
    {
      hits.clear();
      const float goldenAngle = glm::pi<float>() * (3.0f - std::sqrt(5.0f));
      uint buried             = 0;
      for (uint i = 0; i < count; ++i)
      {
        const float y      = 1.0f - 2.0f * ((float) i + 0.5f) / (float) count;
        const float radius = std::sqrt(glm::max(0.0f, 1.0f - y * y));
        const float angle  = goldenAngle * (float) i;
        const Vec3 direction(std::cos(angle) * radius, y, std::sin(angle) * radius);

        float travelled = 0.0f;
        for (int pass = 0; pass < FitMaxPassedFaces && travelled < FitReach; ++pass)
        {
          FitHit hit;
          if (!CastFitRay(meshes, origin + direction * travelled, direction, FitReach - travelled, hit))
          {
            break;
          }

          if (!hit.backface)
          {
            hit.distance += travelled;
            hits.push_back(hit);
            break;
          }

          buried    += pass == 0 ? 1 : 0;
          travelled += hit.distance + FitPassStep;
        }
      }

      return (float) buried <= FitMaxBackfaceShare * (float) count;
    }

    /** Closest point of a triangle to `p` (Ericson, Real-Time Collision Detection 5.1.5). */
    Vec3 ClosestOnTriangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c)
    {
      const Vec3 ab  = b - a;
      const Vec3 ac  = c - a;
      const Vec3 ap  = p - a;
      const float d1 = glm::dot(ab, ap);
      const float d2 = glm::dot(ac, ap);
      if (d1 <= 0.0f && d2 <= 0.0f)
      {
        return a;
      }

      const Vec3 bp  = p - b;
      const float d3 = glm::dot(ab, bp);
      const float d4 = glm::dot(ac, bp);
      if (d3 >= 0.0f && d4 <= d3)
      {
        return b;
      }

      const float vc = d1 * d4 - d3 * d2;
      if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
      {
        return a + ab * (d1 / (d1 - d3));
      }

      const Vec3 cp  = p - c;
      const float d5 = glm::dot(ab, cp);
      const float d6 = glm::dot(ac, cp);
      if (d6 >= 0.0f && d5 <= d6)
      {
        return c;
      }

      const float vb = d5 * d2 - d1 * d6;
      if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
      {
        return a + ac * (d2 / (d2 - d6));
      }

      const float va = d3 * d6 - d5 * d4;
      if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
      {
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
      }

      const float scale = 1.0f / (va + vb + vc);
      return a + ab * (vb * scale) + ac * (vc * scale);
    }

    /**
     * Where the fit starts: `point` itself in open air, or FitSurfaceOffset off the surface it stands on.
     * With less than that free above the surface, half way to what is in front.
     */
    Vec3 LiftOffSurface(const FitMeshArray& meshes, const Vec3& point)
    {
      float nearest = FitSurfaceOffset;
      Vec3 surface  = point;
      Vec3 normal   = Vec3(0.0f);
      UIntArray triangles;
      for (const FitMesh& mesh : meshes)
      {
        BoundingBox reach;
        for (int corner = 0; corner < 8; ++corner)
        {
          const Vec3 side((corner & 1) ? 1.0f : -1.0f, (corner & 2) ? 1.0f : -1.0f, (corner & 4) ? 1.0f : -1.0f);
          reach.UpdateBoundary(Vec3(mesh.inverseWorld * Vec4(point + side * FitSurfaceOffset, 1.0f)));
        }

        triangles.clear();
        mesh.bvh->TrianglesInBox(reach.min, reach.max, triangles);
        for (uint index : triangles)
        {
          const BvhTriangle& tri = mesh.bvh->Triangles()[index];
          const Vec3 closest     = ClosestOnTriangle(point,
                                                     Vec3(mesh.world * Vec4(tri.p0, 1.0f)),
                                                     Vec3(mesh.world * Vec4(tri.p1, 1.0f)),
                                                     Vec3(mesh.world * Vec4(tri.p2, 1.0f)));
          const float distance   = glm::distance(closest, point);
          if (distance < nearest)
          {
            nearest = distance;
            surface = closest;
            normal  = mesh.Normal(index);
            if (mesh.TwoSided(index) && glm::dot(point - closest, normal) < 0.0f)
            {
              normal = -normal;
            }
          }
        }
      }

      if (nearest >= FitSurfaceOffset)
      {
        return point;
      }

      const Vec3 start = surface + normal * FitPassStep;
      FitHit hit;
      const bool blocked = CastFitRay(meshes, start, normal, FitSurfaceOffset * 2.0f, hit);
      return start + normal * (blocked ? hit.distance * 0.5f : FitSurfaceOffset);
    }

    /**
     * Sorts out the hits much farther than the average one. Those past a gap in depth, like a street seen
     * through a door, are dropped. Those the nearer hits lead up to without one, like the end of a
     * corridor, may still be a wall and are only marked.
     */
    void SortOutFarHits(FitHitArray& hits)
    {
      float mean = 0.0f;
      for (const FitHit& hit : hits)
      {
        mean += hit.distance / (float) hits.size();
      }

      float variance = 0.0f;
      for (const FitHit& hit : hits)
      {
        variance += (hit.distance - mean) * (hit.distance - mean) / (float) hits.size();
      }

      std::sort(hits.begin(),
                hits.end(),
                [](const FitHit& a, const FitHit& b) -> bool { return a.distance < b.distance; });

      const float limit = mean + FitOutlierSigma * std::sqrt(variance);
      for (size_t i = 1; i < hits.size(); ++i)
      {
        if (hits[i].distance <= limit)
        {
          continue;
        }

        if (hits[i].distance > hits[i - 1].distance * FitGapRatio)
        {
          hits.resize(i);
          break;
        }
        hits[i].far = true;
      }
    }

    /** Turn about the up axis, in radians within 45 degrees of zero, most of the upright walls share. */
    float FindHeading(const FitHitArray& hits, float fallback)
    {
      std::vector<float> angles;
      int bins[HeadingBins] = {};
      for (const FitHit& hit : hits)
      {
        if (std::abs(hit.normal.y) < FitWallMaxUp)
        {
          // The box's x axis turned by the heading is (cos, 0, -sin).
          float angle  = glm::degrees(std::atan2(-hit.normal.z, hit.normal.x));
          angle       -= std::floor(angle / (float) HeadingBins) * (float) HeadingBins;
          angles.push_back(angle);
          // Bins are centred on whole degrees, so walls along the axes do not straddle two.
          bins[(int) std::lround(angle) % HeadingBins]++;
        }
      }

      if (angles.size() < FitMinWallHits)
      {
        return fallback;
      }

      const int best = (int) (std::max_element(bins, bins + HeadingBins) - bins);
      float sum      = 0.0f;
      int count      = 0;
      for (float angle : angles)
      {
        float offset  = angle - (float) best;
        offset       -= std::round(offset / (float) HeadingBins) * (float) HeadingBins;
        if (std::abs(offset) <= (float) HeadingWindow)
        {
          sum += offset;
          count++;
        }
      }

      float heading  = (float) best + sum / (float) glm::max(count, 1);
      heading       -= std::round(heading / (float) HeadingBins) * (float) HeadingBins;
      return glm::radians(heading);
    }

    /**
     * The box around the walls the hits lie on, seen from `origin`.
     *
     * Each face goes to the wall that faces the origin along its axis and fills most of the view: a
     * piece of furniture or a slice of the street seen through a door takes fewer rays than the wall.
     * With no such wall it goes to the farthest hit that way that is not an outlier.
     */
    FitBox FitWalls(const FitHitArray& hits, const Vec3& origin, const FitBox& current)
    {
      FitBox box;
      box.heading = FindHeading(hits, current.heading);

      const Mat3 axes(glm::angleAxis(box.heading, Y_AXIS));
      const Mat3 currentAxes(glm::angleAxis(current.heading, Y_AXIS));
      Vec3 low(0.0f);
      Vec3 high(0.0f);
      std::vector<float> depths;
      for (int face = 0; face < 6; ++face)
      {
        const int axis       = face / 2;
        const float sign     = (face & 1) ? 1.0f : -1.0f;
        const Vec3 direction = axes[axis] * sign;

        float farthest       = 0.0f;
        depths.clear();
        for (const FitHit& hit : hits)
        {
          const float depth = glm::dot(hit.position - origin, direction);
          farthest          = hit.far ? farthest : glm::max(farthest, depth);
          if (depth > 0.0f && glm::dot(hit.normal, direction) < -FitFacingCosine)
          {
            depths.push_back(depth);
          }
        }

        std::sort(depths.begin(), depths.end());
        size_t most = 0;
        float reach = 0.0f;
        for (size_t first = 0, last = 0; last < depths.size(); ++last)
        {
          while (depths[last] - depths[first] > FitWallDepth)
          {
            ++first;
          }

          if (last - first + 1 > most)
          {
            most  = last - first + 1;
            reach = depths[last];
          }
        }

        if (most >= FitMinWallHits)
        {
          reach += FitMargin;
          box.faces++;
        }
        else if (farthest > 0.0f)
        {
          reach = farthest + FitMargin;
        }
        else
        {
          // Nothing that way: the current box's face, along its own nearest axis.
          const Vec3 half = current.size * 0.5f;
          reach           = glm::dot(current.centre - origin, direction);
          for (int i = 0; i < 3; ++i)
          {
            reach += std::abs(glm::dot(currentAxes[i], direction)) * half[i];
          }
          reach = glm::max(reach, FitSurfaceOffset);
        }

        ((face & 1) ? high : low)[axis] = reach * sign;
      }

      box.centre = origin + axes * ((low + high) * 0.5f);
      box.size   = high - low;
      return box;
    }
  } // namespace

  TKDefineClass(ProbeZone, Entity);

  ProbeZone::ProbeZone() {}

  ProbeZone::~ProbeZone() {}

  void ProbeZone::NativeConstruct()
  {
    Super::NativeConstruct();
    SetNameVal("ProbeZone");
  }

  ProbeZoneBox ProbeZone::GetZoneBox() const
  {
    const Vec3 halfSize = GetSizeVal() * 0.5f;
    return MakeProbeZoneBox(m_node->GetTransform(TransformationSpace::TS_WORLD),
                            GetPositionOffsetVal() - halfSize,
                            GetPositionOffsetVal() + halfSize);
  }

  bool ProbeZone::FitToSurroundings()
  {
    ScenePtr scene = m_scene.lock();
    if (scene == nullptr)
    {
      return false;
    }

    const Vec3 nodePosition   = m_node->GetTranslation(TransformationSpace::TS_WORLD);
    const FitMeshArray meshes = GatherFitMeshes(scene, nodePosition);
    const uint count          = (uint) glm::clamp(GetSampleCountVal(), MinFitSampleCount, MaxFitSampleCount);

    const Vec3 start          = LiftOffSurface(meshes, nodePosition);
    FitHitArray hits;
    if (!CastFitSphere(meshes, start, count, hits))
    {
      TK_WRN("Probe zone '%s' is inside geometry, move it into the room to fit it.", GetNameVal().c_str());
      return false;
    }

    if (hits.empty())
    {
      TK_WRN("Probe zone '%s' has no surface around it to fit to.", GetNameVal().c_str());
      return false;
    }

    const Mat4 world = m_node->GetTransform(TransformationSpace::TS_WORLD);
    const Vec3 right = Vec3(world[0]);
    FitBox current;
    current.centre  = Vec3(world * Vec4(GetPositionOffsetVal(), 1.0f));
    current.heading = std::atan2(-right.z, right.x);
    for (int i = 0; i < 3; ++i)
    {
      current.size[i] = GetSizeVal()[i] * glm::length(Vec3(world[i]));
    }

    SortOutFarHits(hits);
    FitBox box           = FitWalls(hits, start, current);

    // Seen from the middle, furniture beside the start hides less of the walls. Taken only when the
    // middle is open and in plain sight of the start, so the fit does not move to the next room.
    const Vec3 toCentre  = box.centre - start;
    const float distance = glm::length(toCentre);
    FitHit blocker;
    if (distance > FitPassStep && !CastFitRay(meshes, start, toCentre / distance, distance, blocker))
    {
      FitHitArray centreHits;
      if (CastFitSphere(meshes, box.centre, count, centreHits) && !centreHits.empty())
      {
        SortOutFarHits(centreHits);
        const FitBox refined = FitWalls(centreHits, box.centre, box);
        if (refined.faces >= box.faces)
        {
          box = refined;
        }
      }
    }

    m_node->SetOrientation(glm::angleAxis(box.heading, Y_AXIS), TransformationSpace::TS_WORLD);

    // The box parameters are in the node's space, which may be scaled.
    const Mat4 fitted = m_node->GetTransform(TransformationSpace::TS_WORLD);
    Vec3 size         = box.size;
    for (int i = 0; i < 3; ++i)
    {
      size[i] /= glm::max(glm::length(Vec3(fitted[i])), FitPassStep);
    }
    SetSizeVal(size);
    SetPositionOffsetVal(Vec3(glm::inverse(fitted) * Vec4(box.centre, 1.0f)));
    return true;
  }

  void ProbeZone::ParameterConstructor()
  {
    Super::ParameterConstructor();

    Size_Define(DefaultProbeZoneSize,
                ProbeZoneCategory.Name,
                ProbeZoneCategory.Priority,
                true,
                true,
                {false, true, 0.01f, 100000.0f, 0.1f});

    PositionOffset_Define(Vec3(0.0f, DefaultProbeZoneSize.y * 0.5f, 0.0f),
                          ProbeZoneCategory.Name,
                          ProbeZoneCategory.Priority,
                          true,
                          true,
                          {false, true, -100000.0f, 100000.0f, 0.1f});

    SampleCount_Define(DefaultFitSampleCount,
                       ProbeZoneCategory.Name,
                       ProbeZoneCategory.Priority,
                       true,
                       true,
                       {false, true, (float) MinFitSampleCount, (float) MaxFitSampleCount, 1.0f});

    ProbeZoneWeakPtr weakSelf = Self<ProbeZone>();
    AutoFit_Define(
        [weakSelf]() -> void
        {
          if (ProbeZonePtr self = weakSelf.lock())
          {
            self->FitToSurroundings();
          }
        },
        ProbeZoneCategory.Name,
        ProbeZoneCategory.Priority,
        true,
        true);
  }

} // namespace ToolKit
