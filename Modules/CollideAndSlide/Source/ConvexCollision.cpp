/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ConvexCollision.h"

#include "ConvexHull.h"
#include "MathUtil.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <DebugNew.h>

/*
 * References:
 * Gino van den Bergen, "A Fast and Robust GJK Implementation" (GJK distance and penetration)
 * Christer Ericson, "Real-Time Collision Detection", sections 5.1.5 and 9.5 (simplex closest
 * points and the distance sub algorithm)
 * https://github.com/Sopiro/Muli (EPA face handling, the same BVH the engine uses)
 */

namespace ToolKit
{

  namespace
  {
    /** Iteration caps. Every GJK query converges in a handful of steps on a convex shape. */
    constexpr int GjkMaxIterations        = 48;
    constexpr int EpaMaxIterations        = 128;

    /** Separation below which two shapes are treated as touching. */
    constexpr float GjkTouchingDistance   = 1e-5f;

    /** Relative gap between the distance bounds below which the GJK search stops. */
    constexpr float GjkConvergenceEpsilon = 1e-6f;

    /** Plane distance below which an EPA face is treated as reached. */
    constexpr float EpaTolerance          = 1e-5f;

    /**
     * Cosine below which a contact that the mover already has counts as "not blocking". A
     * resting body touches its support with a perfectly tangential motion, and float noise in
     * the contact normal must not turn that into a wall.
     */
    constexpr float ContactBlockEpsilon   = 1e-4f;

    /**
     * How far, in sweep tolerances, a near contact with a triangle is backed off along the motion
     * to read its normal. Far enough that GJK's axis is no longer noise, near enough that the
     * closest feature of the triangle stays the one the mover is about to touch.
     */
    constexpr float TriangleBackoff       = 4.0f;

    /**
     * Cosine of the angle (2 degrees) within which a contact normal against a triangle is taken to be the triangle's
     * face normal. GJK reads the normal off two witness points a skin width apart, and far from the origin a float
     * carries too few digits for that difference: 58 units out, a 7 mm gap gave normals 1e-3 off the face. A motion
     * slid exactly along the face then read as entering it, the same face blocked the slide at fraction 0, and a
     * character walking up a gentle slope stopped dead. A face contact has exactly one right normal, so it is used;
     * an edge or a vertex contact is further off the face than this and keeps the normal GJK found.
     */
    constexpr float TriangleFaceSnapCosine = 0.99939f;

    /**
     * Shortest displacement a sweep still tests. Deliberately far below any sweep tolerance: a move
     * shorter than the tolerance can still carry the mover into a surface it already nearly touches,
     * which is what a grounded body with a little downward speed does every frame. Skipping such a
     * move let it sink in unchecked, and the depenetration that pushed it back out made it bob.
     */
    constexpr float MinSweepDistance      = 1e-6f;

    /** A vertex of the Minkowski difference of the two shapes. */
    struct SimplexVertex
    {
      Vec3 minkowski;
      Vec3 pointA;
      Vec3 pointB;
    };

    struct Simplex
    {
      SimplexVertex verts[4];
      int count = 0;
    };

    SimplexVertex SupportVertex(const ConvexShapeInstance& a, const ConvexShapeInstance& b, const Vec3& direction)
    {
      SimplexVertex vertex;
      vertex.pointA    = a.Support(direction);
      vertex.pointB    = b.Support(-direction);
      vertex.minkowski = vertex.pointA - vertex.pointB;
      return vertex;
    }

    /** Barycentric weights of the point of the segment (a, b) closest to the origin. */
    void SegmentClosest(const Vec3& a, const Vec3& b, float& wa, float& wb)
    {
      const Vec3 ab         = b - a;
      const float lengthSqr = glm::dot(ab, ab);
      if (lengthSqr <= 1e-14f)
      {
        wa = 1.0f;
        wb = 0.0f;
        return;
      }

      const float t = glm::clamp(-glm::dot(a, ab) / lengthSqr, 0.0f, 1.0f);
      wa            = 1.0f - t;
      wb            = t;
    }

    /**
     * Barycentric weights of the point of the triangle (a, b, c) closest to the origin.
     *
     * The origin is first projected onto the triangle plane; when that projection falls inside
     * the triangle it is the answer and the weights are exact. Otherwise, and for a sliver
     * triangle where the projection is numerically meaningless, the closest edge is used. The
     * edge fallback is what keeps GJK stable for the near coplanar simplices that a contact
     * between two boxes produces.
     */
    void TriangleClosest(const Vec3& a, const Vec3& b, const Vec3& c, float w[3])
    {
      const Vec3 ab         = b - a;
      const Vec3 ac         = c - a;
      const Vec3 normal     = glm::cross(ab, ac);
      const float normalSqr = glm::dot(normal, normal);

      const float edgeSqr   = glm::max(glm::dot(ab, ab), glm::dot(ac, ac));
      if (normalSqr > 1e-10f * edgeSqr * edgeSqr)
      {
        // Projection of the origin onto the triangle plane.
        const Vec3 planePoint = normal * (glm::dot(a, normal) / normalSqr);
        const Vec3 ap         = planePoint - a;

        const float d00       = glm::dot(ab, ab);
        const float d01       = glm::dot(ab, ac);
        const float d11       = glm::dot(ac, ac);
        const float d20       = glm::dot(ap, ab);
        const float d21       = glm::dot(ap, ac);

        const float v         = (d11 * d20 - d01 * d21) / normalSqr;
        const float u         = (d00 * d21 - d01 * d20) / normalSqr;
        const float first     = 1.0f - v - u;

        if (first >= 0.0f && v >= 0.0f && u >= 0.0f)
        {
          w[0] = first;
          w[1] = v;
          w[2] = u;
          return;
        }
      }

      // Outside the triangle or degenerate: the answer lies on one of the edges.
      float bestDistance   = TK_FLT_MAX;
      float bestWeights[3] = {1.0f, 0.0f, 0.0f};

      const Vec3* p0[3]    = {&a, &b, &c};
      const Vec3* p1[3]    = {&b, &c, &a};
      for (int edge = 0; edge < 3; ++edge)
      {
        float wa, wb;
        SegmentClosest(*p0[edge], *p1[edge], wa, wb);
        const Vec3 point        = (*p0[edge]) * wa + (*p1[edge]) * wb;
        const float distanceSqr = glm::dot(point, point);
        if (distanceSqr < bestDistance)
        {
          bestDistance                = distanceSqr;
          bestWeights[0]              = 0.0f;
          bestWeights[1]              = 0.0f;
          bestWeights[2]              = 0.0f;
          bestWeights[edge]           = wa;
          bestWeights[(edge + 1) % 3] = wb;
        }
      }

      w[0] = bestWeights[0];
      w[1] = bestWeights[1];
      w[2] = bestWeights[2];
    }

    struct SimplexReduction
    {
      Vec3 closest        = Vec3(0.0f);
      float weights[4]    = {0.0f, 0.0f, 0.0f, 0.0f}; //!< Weights of the surviving vertices.
      bool containsOrigin = false;
    };

    /**
     * Finds the point of the simplex closest to the origin and drops the vertices that do not
     * support it, which is the distance sub algorithm of GJK.
     */
    SimplexReduction ReduceSimplex(Simplex& simplex)
    {
      SimplexReduction reduction;
      float weights[4] = {0.0f, 0.0f, 0.0f, 0.0f};

      switch (simplex.count)
      {
        case 1:
          weights[0]        = 1.0f;
          reduction.closest = simplex.verts[0].minkowski;
          break;
        case 2:
        {
          const Vec3& a = simplex.verts[0].minkowski;
          const Vec3& b = simplex.verts[1].minkowski;
          SegmentClosest(a, b, weights[0], weights[1]);
          reduction.closest = a * weights[0] + b * weights[1];
          break;
        }
        case 3:
        {
          const Vec3& a = simplex.verts[0].minkowski;
          const Vec3& b = simplex.verts[1].minkowski;
          const Vec3& c = simplex.verts[2].minkowski;
          TriangleClosest(a, b, c, weights);
          reduction.closest = a * weights[0] + b * weights[1] + c * weights[2];
          break;
        }
        case 4:
        {
          static const int faceIndex[4][3] = {
              {0, 1, 2},
              {0, 2, 3},
              {0, 3, 1},
              {1, 3, 2}
          };
          static const int oppositeIndex[4] = {3, 1, 2, 0};

          bool originInside                 = true;
          float bestDistanceSqr             = TK_FLT_MAX;
          float bestWeights[3]              = {0.0f, 0.0f, 0.0f};
          int bestFace                      = -1;

          // A sliver tetrahedron can not answer the containment question reliably: its faces are
          // numerically indistinguishable from the plane through the origin, which would report an
          // intersection for two shapes that are merely close to each other. Face normals and the
          // containment test are therefore scaled to the simplex.
          float scale                       = 1.0f;
          for (int i = 0; i < 4; ++i)
          {
            scale = glm::max(scale, glm::length(simplex.verts[i].minkowski));
          }

          const float faceNormalEpsilon = 1e-10f * scale * scale;
          const float insideEpsilon     = 1e-6f * scale;
          int degenerateFaces           = 0;

          for (int face = 0; face < 4; ++face)
          {
            const Vec3& a        = simplex.verts[faceIndex[face][0]].minkowski;
            const Vec3& b        = simplex.verts[faceIndex[face][1]].minkowski;
            const Vec3& c        = simplex.verts[faceIndex[face][2]].minkowski;
            const Vec3& opposite = simplex.verts[oppositeIndex[face]].minkowski;

            Vec3 normal          = glm::cross(b - a, c - a);
            const float length   = glm::length(normal);
            if (length <= faceNormalEpsilon)
            {
              ++degenerateFaces;
              continue;
            }

            normal /= length;
            if (glm::dot(normal, opposite - a) > 0.0f)
            {
              normal = -normal;
            }

            if (glm::dot(normal, a) >= -insideEpsilon)
            {
              // The origin is behind this face, so the tetrahedron keeps it.
              continue;
            }

            originInside = false;

            float faceWeights[3];
            TriangleClosest(a, b, c, faceWeights);
            const Vec3 point        = a * faceWeights[0] + b * faceWeights[1] + c * faceWeights[2];
            const float distanceSqr = glm::dot(point, point);
            if (distanceSqr < bestDistanceSqr)
            {
              bestDistanceSqr = distanceSqr;
              bestFace        = face;
              bestWeights[0]  = faceWeights[0];
              bestWeights[1]  = faceWeights[1];
              bestWeights[2]  = faceWeights[2];
            }
          }

          if (originInside && degenerateFaces == 0)
          {
            reduction.containsOrigin = true;
            reduction.closest        = Vec3(0.0f);
            return reduction;
          }

          if (bestFace < 0)
          {
            // Every face is degenerate, so the simplex carries no volume. Fall through to the
            // single vertex reduction below, which keeps the search going.
            break;
          }

          // Copy through a scratch array: the face indices are not ordered, so compacting in
          // place would read a vertex that a previous iteration already overwrote.
          SimplexVertex faceVerts[3];
          for (int i = 0; i < 3; ++i)
          {
            faceVerts[i] = simplex.verts[faceIndex[bestFace][i]];
            weights[i]   = bestWeights[i];
          }

          for (int i = 0; i < 3; ++i)
          {
            simplex.verts[i] = faceVerts[i];
          }

          simplex.count     = 3;
          reduction.closest = simplex.verts[0].minkowski * weights[0] + simplex.verts[1].minkowski * weights[1] +
                              simplex.verts[2].minkowski * weights[2];
          break;
        }
        default:
          break;
      }

      // Drop the vertices whose weight rounded to zero, they do not support the closest point.
      SimplexVertex keptVerts[4];
      float keptWeights[4];
      int keptCount = 0;
      for (int i = 0; i < simplex.count; ++i)
      {
        if (weights[i] > 1e-6f)
        {
          keptVerts[keptCount]   = simplex.verts[i];
          keptWeights[keptCount] = weights[i];
          ++keptCount;
        }
      }

      if (keptCount == 0)
      {
        // Degenerate simplex, keep the vertex nearest the origin so the caller still has a
        // search direction to work with.
        int nearest = 0;
        for (int i = 1; i < simplex.count; ++i)
        {
          if (glm::dot(simplex.verts[i].minkowski, simplex.verts[i].minkowski) <
              glm::dot(simplex.verts[nearest].minkowski, simplex.verts[nearest].minkowski))
          {
            nearest = i;
          }
        }

        keptVerts[0]   = simplex.verts[nearest];
        keptWeights[0] = 1.0f;
        keptCount      = 1;
      }

      for (int i = 0; i < keptCount; ++i)
      {
        simplex.verts[i]     = keptVerts[i];
        reduction.weights[i] = keptWeights[i];
      }

      simplex.count = keptCount;

      // Recompute the closest point from what actually survived. The branch above can leave the
      // default zero here when a degenerate tetrahedron has no usable face, and a zero closest
      // point would report an intersection for two shapes that are only close to each other.
      Vec3 closest(0.0f);
      for (int i = 0; i < keptCount; ++i)
      {
        closest += keptVerts[i].minkowski * keptWeights[i];
      }

      reduction.closest = closest;
      return reduction;
    }

    /** Initial search direction, from the center of B towards the center of A. */
    Vec3 InitialDirection(const ConvexShapeInstance& a, const ConvexShapeInstance& b)
    {
      const Vec3 direction = a.GetWorldBounds().GetCenter() - b.GetWorldBounds().GetCenter();
      if (glm::dot(direction, direction) < 1e-12f)
      {
        return X_AXIS;
      }

      return direction;
    }

    /**
     * Runs the GJK loop until the origin is inside the simplex.
     * @return True when the shapes overlap and the simplex holds the origin.
     */
    bool GjkIntersectSimplex(const ConvexShapeInstance& a, const ConvexShapeInstance& b, Simplex& simplex)
    {
      simplex.count    = 1;
      simplex.verts[0] = SupportVertex(a, b, InitialDirection(a, b));

      Vec3 closest     = simplex.verts[0].minkowski;

      for (int iteration = 0; iteration < GjkMaxIterations; ++iteration)
      {
        const float closestLength = glm::length(closest);
        if (closestLength <= GjkTouchingDistance)
        {
          return true;
        }

        const SimplexVertex vertex = SupportVertex(a, b, -closest);

        // The support point taken towards the origin does not reach past the origin's
        // projection of the simplex, so the shapes are apart.
        const float minProjection  = glm::dot(vertex.minkowski, closest);
        const float simplexSqr     = closestLength * closestLength;
        if (minProjection > simplexSqr &&
            minProjection - simplexSqr > GjkConvergenceEpsilon * glm::max(1.0f, simplexSqr))
        {
          return false;
        }

        simplex.verts[simplex.count++]   = vertex;

        const SimplexReduction reduction = ReduceSimplex(simplex);
        closest                          = reduction.closest;

        if (reduction.containsOrigin)
        {
          return true;
        }
      }

      return glm::length(closest) <= GjkTouchingDistance;
    }

    /** A triangle of the EPA polytope with its outward plane. */
    struct EpaFace
    {
      int a          = 0;
      int b          = 0;
      int c          = 0;
      Vec3 normal    = Vec3(0.0f);
      float distance = 0.0f; //!< Distance from the origin to the face plane.
      bool visible   = false;
    };

  } // namespace

  ConvexDistanceResult ConvexDistance(const ConvexShapeInstance& a, const ConvexShapeInstance& b)
  {
    ConvexDistanceResult result;

    if (!a.IsValid() || !b.IsValid())
    {
      return result;
    }

    Simplex simplex;
    simplex.count    = 1;
    simplex.verts[0] = SupportVertex(a, b, InitialDirection(a, b));

    Vec3 closest     = simplex.verts[0].minkowski;
    float weights[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    float distance   = glm::length(closest);

    for (int iteration = 0; iteration < GjkMaxIterations; ++iteration)
    {
      if (distance <= GjkTouchingDistance)
      {
        result.intersect = true;
        break;
      }

      // Support towards the origin and reduce the simplex with it.
      const SimplexVertex vertex = SupportVertex(a, b, -closest);

      Simplex previous           = simplex;
      float previousWeights[4]   = {0.0f, 0.0f, 0.0f, 0.0f};
      for (int i = 0; i < 4; ++i)
      {
        previousWeights[i] = weights[i];
      }

      simplex.verts[simplex.count++]   = vertex;

      const SimplexReduction reduction = ReduceSimplex(simplex);
      if (reduction.containsOrigin)
      {
        result.intersect = true;
        break;
      }

      const float candidate = glm::length(reduction.closest);

      // No progress means the simplex already holds the closest features; keeping the previous
      // one avoids reporting a bloated point set with a worse answer.
      if (candidate >= distance - GjkConvergenceEpsilon * glm::max(1.0f, distance))
      {
        simplex = previous;
        for (int i = 0; i < 4; ++i)
        {
          weights[i] = previousWeights[i];
        }
        break;
      }

      closest  = reduction.closest;
      distance = candidate;
      for (int i = 0; i < simplex.count; ++i)
      {
        weights[i] = reduction.weights[i];
      }
    }

    // Witness points are the weighted sums of the simplex vertices with the same weights.
    Vec3 pointA(0.0f);
    Vec3 pointB(0.0f);
    for (int i = 0; i < simplex.count; ++i)
    {
      pointA += simplex.verts[i].pointA * weights[i];
      pointB += simplex.verts[i].pointB * weights[i];
    }

    result.pointA = pointA;
    result.pointB = pointB;

    if (result.intersect)
    {
      result.distance = 0.0f;
      result.normal   = Vec3(0.0f);
      return result;
    }

    result.distance       = distance;

    const Vec3 separation = pointB - pointA;
    const float length    = glm::length(separation);
    if (length > GjkTouchingDistance)
    {
      result.normal = separation / length;
    }
    else
    {
      // Degenerate witness pair, the search direction is the only usable information left.
      result.normal = distance > GjkTouchingDistance ? -closest / distance : Vec3(0.0f);
    }

    return result;
  }

  bool ConvexIntersect(const ConvexShapeInstance& a, const ConvexShapeInstance& b)
  {
    if (!a.IsValid() || !b.IsValid())
    {
      return false;
    }

    Simplex simplex;
    return GjkIntersectSimplex(a, b, simplex);
  }

  ConvexPenetrationResult ConvexPenetration(const ConvexShapeInstance& a, const ConvexShapeInstance& b)
  {
    ConvexPenetrationResult result;

    if (!a.IsValid() || !b.IsValid())
    {
      return result;
    }

    if (!ConvexIntersect(a, b))
    {
      return result;
    }

    // EPA starts from a closed polytope around the origin. GJK can end on a segment or a
    // triangle for the axis aligned contacts a character controller hits all the time, and a
    // degenerated start makes EPA grow an invalid polytope, so the initial surface is the hull
    // of support points sampled in a spread of directions instead. For a box that hull is the
    // box itself, which converges on the first face.
    static const Vec3 sampleDirections[] = {
        {1.0f,  0.0f,  0.0f },
        {-1.0f, 0.0f,  0.0f },
        {0.0f,  1.0f,  0.0f },
        {0.0f,  -1.0f, 0.0f },
        {0.0f,  0.0f,  1.0f },
        {0.0f,  0.0f,  -1.0f},
        {1.0f,  1.0f,  0.0f },
        {-1.0f, 1.0f,  0.0f },
        {1.0f,  -1.0f, 0.0f },
        {-1.0f, -1.0f, 0.0f },
        {1.0f,  0.0f,  1.0f },
        {-1.0f, 0.0f,  1.0f },
        {1.0f,  0.0f,  -1.0f},
        {-1.0f, 0.0f,  -1.0f},
        {0.0f,  1.0f,  1.0f },
        {0.0f,  -1.0f, 1.0f },
        {0.0f,  1.0f,  -1.0f},
        {0.0f,  -1.0f, -1.0f},
        {1.0f,  1.0f,  1.0f },
        {-1.0f, 1.0f,  1.0f },
        {1.0f,  -1.0f, 1.0f },
        {-1.0f, -1.0f, 1.0f },
        {1.0f,  1.0f,  -1.0f},
        {-1.0f, 1.0f,  -1.0f},
        {1.0f,  -1.0f, -1.0f},
        {-1.0f, -1.0f, -1.0f}
    };

    std::vector<SimplexVertex> samples;
    Vec3Array samplePoints;
    samples.reserve(std::size(sampleDirections));
    samplePoints.reserve(std::size(sampleDirections));

    for (const Vec3& direction : sampleDirections)
    {
      const SimplexVertex vertex = SupportVertex(a, b, direction);
      samples.push_back(vertex);
      samplePoints.push_back(vertex.minkowski);
    }

    Vec3Array hullPoints;
    IntArray hullFaces;
    if (!ComputeConvexHull(samplePoints, hullPoints, 1e-4f, &hullFaces) || hullFaces.size() < 12)
    {
      // The difference has no volume, the shapes only touch.
      return result;
    }

    // Rebuild the polytope vertices with their witness points. The hull builder hands out the
    // vertex positions, the witness points live on the support samples.
    std::vector<SimplexVertex> vertices;
    vertices.reserve(hullPoints.size());
    for (const Vec3& hullPoint : hullPoints)
    {
      const SimplexVertex* match = nullptr;
      for (const SimplexVertex& sample : samples)
      {
        if (sample.minkowski == hullPoint)
        {
          match = &sample;
          break;
        }
      }

      if (match == nullptr)
      {
        return result;
      }

      vertices.push_back(*match);
    }

    std::vector<EpaFace> faces;
    faces.reserve(64);

    for (int i = 0; i + 2 < (int) hullFaces.size(); i += 3)
    {
      const Vec3& pa     = vertices[hullFaces[i]].minkowski;
      const Vec3& pb     = vertices[hullFaces[i + 1]].minkowski;
      const Vec3& pc     = vertices[hullFaces[i + 2]].minkowski;
      Vec3 normal        = glm::cross(pb - pa, pc - pa);
      const float length = glm::length(normal);
      if (length <= 1e-12f)
      {
        continue;
      }

      normal /= length;

      EpaFace face;
      face.a        = hullFaces[i];
      face.b        = hullFaces[i + 1];
      face.c        = hullFaces[i + 2];
      face.normal   = normal;
      face.distance = glm::dot(normal, pa);
      face.visible  = false;
      faces.push_back(face);
    }

    if (faces.size() < 4)
    {
      return result;
    }

    Vec3 bestNormal    = Vec3(0.0f);
    float bestDepth    = 0.0f;
    int contactFace[3] = {0, 1, 2};
    bool converged     = false;

    struct Edge
    {
      int a;
      int b;
    };

    std::vector<Edge> horizon;
    std::vector<Edge> boundary;

    // EPA: the face nearest the origin is the candidate separation, and a support point beyond
    // its plane refines the polytope until nothing is left outside of it.
    for (int iteration = 0; iteration < EpaMaxIterations; ++iteration)
    {
      int closestFace   = -1;
      float minDistance = TK_FLT_MAX;
      for (int i = 0; i < (int) faces.size(); ++i)
      {
        if (faces[i].distance < minDistance)
        {
          minDistance = faces[i].distance;
          closestFace = i;
        }
      }

      if (closestFace < 0)
      {
        break;
      }

      // Copy the face, the vector is mutated while the new point is inserted.
      const EpaFace face          = faces[closestFace];
      bestNormal                  = face.normal;
      bestDepth                   = face.distance;
      contactFace[0]              = face.a;
      contactFace[1]              = face.b;
      contactFace[2]              = face.c;

      const SimplexVertex vertex  = SupportVertex(a, b, face.normal);
      const float supportDistance = glm::dot(vertex.minkowski, face.normal);
      if (supportDistance - face.distance <= EpaTolerance)
      {
        converged = true;
        break;
      }

      // Replace every face the new point can see by a fan from the point to the horizon.
      bool anyVisible = false;
      for (EpaFace& candidate : faces)
      {
        candidate.visible = glm::dot(candidate.normal, vertex.minkowski) - candidate.distance > 0.0f;
        anyVisible        = anyVisible || candidate.visible;
      }

      if (!anyVisible)
      {
        converged = true;
        break;
      }

      horizon.clear();
      for (const EpaFace& candidate : faces)
      {
        if (!candidate.visible)
        {
          continue;
        }

        horizon.push_back({candidate.a, candidate.b});
        horizon.push_back({candidate.b, candidate.c});
        horizon.push_back({candidate.c, candidate.a});
      }

      boundary.clear();
      for (int e = 0; e < (int) horizon.size(); ++e)
      {
        bool shared = false;
        for (int o = 0; o < (int) horizon.size(); ++o)
        {
          if (e != o && horizon[e].a == horizon[o].b && horizon[e].b == horizon[o].a)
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

      faces.erase(std::remove_if(faces.begin(), faces.end(), [](const EpaFace& f) { return f.visible; }), faces.end());

      const int newIndex = (int) vertices.size();
      vertices.push_back(vertex);

      for (const Edge& edge : boundary)
      {
        const Vec3& pa     = vertices[edge.a].minkowski;
        const Vec3& pb     = vertices[edge.b].minkowski;
        Vec3 normal        = glm::cross(pb - pa, vertex.minkowski - pa);
        const float length = glm::length(normal);
        if (length <= 1e-12f)
        {
          continue;
        }

        normal /= length;

        EpaFace face;
        face.a        = edge.a;
        face.b        = edge.b;
        face.c        = newIndex;
        face.normal   = normal;
        face.distance = glm::dot(normal, pa);
        face.visible  = false;
        faces.push_back(face);
      }

      if (faces.size() < 4)
      {
        break;
      }
    }

    if (!converged && bestDepth <= 0.0f)
    {
      return result;
    }

    if (!std::isfinite(bestDepth))
    {
      return result;
    }

    // The closest face's barycentric weights give a contact point in world space.
    float weights[3];
    TriangleClosest(vertices[contactFace[0]].minkowski,
                    vertices[contactFace[1]].minkowski,
                    vertices[contactFace[2]].minkowski,
                    weights);

    const SimplexVertex& va = vertices[contactFace[0]];
    const SimplexVertex& vb = vertices[contactFace[1]];
    const SimplexVertex& vc = vertices[contactFace[2]];

    // The difference is built as A - B, so the translation that separates the pair is minus the
    // outward normal: it slides the origin out of the difference.
    result.hit              = true;
    result.depth            = glm::max(bestDepth, 0.0f);
    result.normal           = -bestNormal;
    result.point = (va.pointA + va.pointB) * 0.5f * weights[0] + (vb.pointA + vb.pointB) * 0.5f * weights[1] +
                   (vc.pointA + vc.pointB) * 0.5f * weights[2];
    return result;
  }

  ConvexCastResult ConvexSweep(const ConvexShapeInstance& a,
                               const Vec3& displacement,
                               const ConvexShapeInstance& b,
                               float tolerance)
  {
    ConvexCastResult result;

    // The exact face normal of a triangle target, facing the given contact normal, replaces a contact normal that is
    // within TriangleFaceSnapCosine of it (see there). Any other target, or an edge or vertex contact, keeps its own.
    auto snapToFace = [&b](const Vec3& contactNormal) -> Vec3
    {
      if (b.shape->GetType() != ConvexShapeType::Triangle)
      {
        return contactNormal;
      }

      const Vec3* corners = b.shape->GetTrianglePoints();
      const Vec3 p0       = Vec3(b.transform * Vec4(corners[0], 1.0f));
      const Vec3 p1       = Vec3(b.transform * Vec4(corners[1], 1.0f));
      const Vec3 p2       = Vec3(b.transform * Vec4(corners[2], 1.0f));
      const Vec3 cross    = glm::cross(p1 - p0, p2 - p0);
      const float area    = glm::length(cross);
      if (area <= 0.0f || !std::isfinite(area))
      {
        return contactNormal;
      }

      Vec3 face         = cross / area;
      const float along = glm::dot(face, contactNormal);
      if (along < 0.0f)
      {
        face = -face;
      }

      return glm::abs(along) >= TriangleFaceSnapCosine ? face : contactNormal;
    };

    const float sweepDistance = glm::length(displacement);
    if (!a.IsValid() || !b.IsValid() || sweepDistance <= MinSweepDistance)
    {
      return result;
    }

    const Vec3 direction = displacement / sweepDistance;

    // A mover that already touches the target reports a zero distance before the sweep starts.
    // Whether that contact blocks the motion depends on the direction: moving along the surface
    // has to be free, which is what a body resting on the ground does every frame.
    float fraction       = 0.0f;
    for (int iteration = 0; iteration < GjkMaxIterations; ++iteration)
    {
      ConvexShapeInstance moved = a;
      moved.transform           = glm::translate(Mat4(1.0f), direction * (sweepDistance * fraction)) * a.transform;

      const ConvexDistanceResult distance = ConvexDistance(moved, b);

      if (distance.intersect)
      {
        // Overlapping: the penetration query is the only one with a usable direction.
        const ConvexPenetrationResult penetration = ConvexPenetration(moved, b);
        const Vec3 contactNormal = snapToFace(
            penetration.hit && glm::length(penetration.normal) > 0.5f ? penetration.normal : -direction);

        if (iteration == 0 && glm::dot(direction, contactNormal) >= -ContactBlockEpsilon)
        {
          // The mover is moving out of an overlap, nothing blocks it.
          return result;
        }

        result.hit      = true;
        result.fraction = fraction;
        result.normal   = contactNormal;
        result.point    = penetration.hit ? penetration.point : distance.pointB;
        result.distance = sweepDistance * fraction;
        return result;
      }

      // The distance normal points from A towards B, so a positive projection of the motion on
      // it is what closes the gap.
      const float approach = glm::dot(direction, distance.normal);
      if (approach <= 1e-6f)
      {
        // Moving away from, or sliding along, the target: no contact on this sweep.
        return result;
      }

      if (distance.distance <= tolerance)
      {
        // This close to contact the GJK normal is noise: the two witness points nearly coincide
        // and their difference carries them all. Nudging the mover a hair into the target makes
        // the penetration query answer with a direction that is accurate, which is what keeps a
        // resting body from climbing its own floor.
        Vec3 contactNormal = -distance.normal;

        if (b.shape->GetType() == ConvexShapeType::Triangle)
        {
          // A triangle has no inside, so nudging the mover into it makes EPA answer with the
          // shortest way out, which near an edge is sideways past it. That reads as motion along
          // the surface and lets the mover sink through the face. Backing off against the motion
          // opens a real gap instead, and with one the GJK axis is accurate: it is the axis this
          // contact closes, the face normal on a face and the edge normal on an edge.
          ConvexShapeInstance backed = moved;
          backed.transform = glm::translate(Mat4(1.0f), -direction * (TriangleBackoff * tolerance)) * moved.transform;

          const ConvexDistanceResult backedDistance = ConvexDistance(backed, b);
          if (!backedDistance.intersect && backedDistance.distance > tolerance)
          {
            contactNormal = -backedDistance.normal;
          }
        }
        else
        {
          // Push the mover towards the target along the noisy separating axis: the sign of that
          // axis is reliable even when its length is not, and the small overlap it creates makes
          // EPA answer with a clean direction.
          ConvexShapeInstance nudged = moved;
          nudged.transform = glm::translate(Mat4(1.0f), distance.normal * (2.0f * tolerance)) * moved.transform;

          const ConvexPenetrationResult penetration = ConvexPenetration(nudged, b);
          if (penetration.hit && glm::length(penetration.normal) > 0.5f)
          {
            contactNormal = penetration.normal;
          }
        }

        contactNormal = snapToFace(contactNormal);

        if (iteration == 0 && glm::dot(direction, contactNormal) >= -ContactBlockEpsilon)
        {
          // Touching, but the motion runs along the surface or away from it. A body walking on
          // the ground is in this state every frame and has to keep moving.
          return result;
        }

        result.hit      = true;
        result.fraction = fraction;
        result.normal   = contactNormal;
        result.point    = distance.pointB;
        result.distance = sweepDistance * fraction;
        return result;
      }

      // Conservative advancement: the step is at most the current separation divided by how fast
      // the mover closes it, so the sweep can not pass through the target.
      const float advance  = (distance.distance - tolerance) / approach;
      fraction            += advance / sweepDistance;

      if (fraction > 1.0f)
      {
        return result;
      }

      if (advance <= 1e-7f)
      {
        result.hit      = true;
        result.fraction = fraction;
        result.normal   = snapToFace(-distance.normal);
        result.point    = distance.pointB;
        result.distance = sweepDistance * fraction;
        return result;
      }
    }

    // The iteration cap is a safety net: report the last advanced position as a contact so the
    // caller stops before the shapes overlap.
    result.hit      = true;
    result.fraction = fraction;
    result.distance = sweepDistance * fraction;
    return result;
  }

} // namespace ToolKit
