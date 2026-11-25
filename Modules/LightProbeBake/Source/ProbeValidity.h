/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ProbeValidity.h
 *
 * Decides whether a probe's lattice position is a place light can be measured at.
 *
 * The probe grid knows nothing about geometry: a cell can straddle a wall, a probe can sit inside
 * one, and a probe a few centimetres off a face sees the surface fill half its sphere. Tracing any
 * of those stores light the surface it is next to never receives, and the hardware trilinear filter
 * then spreads it over the whole cell - the wall leak this file exists to stop.
 *
 * The test is the cheap half of the fix: it only classifies. What happens to a rejected probe is the
 * bake's business (Modules/LightProbeBake/Source/LightProbeBake.cpp relocates it, and the fill in
 * ProbeVolume.cpp gives whatever is left a value from a neighbour).
 */

#include "BakeScene.h"

#include <cfloat>

namespace ToolKit
{
  namespace LightProbeBake
  {

    /**
     * Every knob of the probe leak fix, with the values a bake uses unless it is told otherwise.
     *
     * The three steps that read it - validity detection, relocation and the fill - share one struct
     * so a bake can be tuned from a single place and two bakes can be compared by changing one
     * field. Distances are in CELLS, i.e. multiples of the volume's smallest cell, because the
     * numbers that matter here are all "how much of a cell": a threshold in metres would have to be
     * retuned for every probe spacing.
     *
     * A caller that wants the pre-leak-fix behaviour sets backfaceThreshold to one and
     * minFrontDistance to zero, which leaves the enclosure pre-check as the only rejection.
     */
    struct ProbeLeakParams
    {
      /**
       * Rays cast per probe, spread evenly over the sphere by a fibonacci sequence.
       *
       * Fixed rather than random: the test has to give the same answer for the same geometry, so a
       * bake and a re-bake of it agree, and relocation iterations can be compared to each other.
       */
      int rayCount = 96;

      /**
       * Fraction of the rays that may hit the BACK of a surface before the probe counts as buried.
       *
       * A probe in open space sees nearly no back face: a surface's back is only visible from
       * inside the geometry it bounds. A probe inside a wall or a closed volume sees mostly backs,
       * which is what this measures.
       */
      float backfaceThreshold = 0.25f;

      /**
       * A front face nearer than this counts as the probe being inside the wall.
       *
       * Zero disables the test. Half a cell is the interesting range: closer than that, the probe is
       * on the wrong side of a face it was meant to sample the room from.
       */
      float minFrontDistance = 0.15f;

      /** Longest a relocation may move a probe from its lattice position; a sphere, not a box. */
      float maxRelocation = 0.35f;

      /** How far past the surface a relocation puts the probe, so it clears the face it crossed. */
      float relocationEpsilon = 0.05f;

      /** Times a rejected probe may be moved and re-tested before it is given up on. */
      int relocationIterations = 3;

      /** Passes of the neighbour fill over the probes that stayed invalid. */
      int fillPasses = 3;

      /**
       * Runtime lookup shift along the surface normal, in cells.
       *
       * Not a bake knob: it is the value LightProbeVolumeComponent::NormalOffset defaults to, kept
       * here so the whole fix is described in one place. See probeGI.shader.
       */
      float normalBias = 0.25f;
    };

    /**
     * What the validity rays found at one position.
     *
     * The hits are kept, not only the verdict: relocation needs the nearest back face to move
     * through and the nearest front face's normal to back off along, and casting those rays again
     * would double the cost of the test.
     */
    struct ProbeValidity
    {
      /** Back face hits over the rays cast, in [0, 1]. */
      float backfaceRatio = 0.0f;

      /** Nearest front face, in world units. FLT_MAX when no ray hit one. */
      float nearestFrontDistance = FLT_MAX;

      /** Normal of that front face, pointing along the way the surface faces. */
      Vec3 nearestFrontNormal = Vec3(0.0f, 1.0f, 0.0f);

      /** Nearest back face, in world units. FLT_MAX when no ray hit one. */
      float nearestBackfaceDistance = FLT_MAX;

      /** Direction the ray that hit that back face travels in, from the probe. */
      Vec3 nearestBackfaceDirection = Vec3(0.0f, 1.0f, 0.0f);

      /** Rays that hit the back of a surface, and rays that hit the front of one. */
      int backfaceHits = 0;
      int frontHits    = 0;

      /** True when this position is not a place light can be measured at. */
      bool bad = false;
    };

    /**
     * Direction of one point of a fibonacci sphere. Evenly spread, deterministic, and the same set
     * for every probe, so the tests of two adjacent probes are comparable.
     */
    Vec3 FibonacciSphereDirection(int index, int count);

    /**
     * Traces the validity rays and classifies the position.
     *
     * Surfaces a material marks as passing light are walked through, the way the path tracer walks
     * them: a glass facade is not a wall, and counting it as one would reject every probe behind it.
     *
     * @param scene Snapshot to trace against.
     * @param position World position to test. Usually a probe's lattice cell centre.
     * @param params Tuning; only the ray count, the back face threshold and the front face distance
     *               are read here.
     * @param cell Smallest cell of the volume, in world units, that scales those distances.
     */
    ProbeValidity EvaluateProbeValidity(const BakeScene& scene,
                                        const Vec3& position,
                                        const ProbeLeakParams& params,
                                        float cell);

  } // namespace LightProbeBake
} // namespace ToolKit
