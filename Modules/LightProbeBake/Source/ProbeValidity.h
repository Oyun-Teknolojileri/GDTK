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
    /** How a bake decides whether a probe's lattice position can be measured at. */
    enum class ProbePlacementMode : uint8
    {
      /**
       * A voxel grid of the scene (ProbeVoxels.h): a probe in a voxel a triangle touches, or in empty
       * space the sky does not reach, is measured from the nearest open voxel on its own side, and
       * dropped when there is none in reach.
       */
      Voxels,
      /** The validity rays below, with relocation and the contact steps. */
      Rays
    };

    struct ProbeLeakParams
    {
      /** Which test places the probes. The fields after voxelPushMax are read by the ray test alone. */
      ProbePlacementMode placement = ProbePlacementMode::Voxels;

      /**
       * Edge of a placement voxel, in world units: no probe is measured in a voxel a triangle touches,
       * so it is also the margin a probe keeps from a surface, up to a voxel diagonal. Grown on a box
       * that would need too many of them, which widens that margin.
       */
      float voxelSize              = 0.1f;

      /**
       * How far from its lattice position a probe the grid rejects may be measured, in cells; zero drops
       * it. Half a cell is where the next lattice position is as near. voxelPushMax bounds it in world
       * units, since light half a coarse cell away says nothing about the lattice position.
       */
      float voxelPush              = 0.5f;
      float voxelPushMax           = 0.5f;

      /**
       * Rays cast per probe, spread evenly over the sphere by a fibonacci sequence.
       *
       * Fixed rather than random: the test has to give the same answer for the same geometry, so a
       * bake and a re-bake of it agree, and relocation iterations can be compared to each other.
       */
      int rayCount                 = 96;

      /**
       * Fraction of the rays that may hit the BACK of a surface before the probe counts as buried.
       *
       * A probe in open space sees nearly no back face: a surface's back is only visible from
       * inside the geometry it bounds. A probe inside a wall or a closed volume sees mostly backs,
       * which is what this measures.
       */
      float backfaceThreshold      = 0.25f;

      /**
       * A front face nearer than this counts as the probe being inside the wall.
       *
       * Zero disables the test. Half a cell is the interesting range: closer than that, the probe is
       * on the wrong side of a face it was meant to sample the room from.
       */
      float minFrontDistance       = 0.15f;

      /**
       * Longest a relocation may move a probe from its lattice position, in cells; a sphere, not a box.
       *
       * maxRelocationWorld is the floor of the same budget. A wall has a thickness in metres while
       * 0.35 of a cell is 3.5 centimetres on a 10 centimetre grid, and a probe that can not reach
       * past the wall it is in is a probe the push can not help - which is exactly the volume that
       * needs the help. The two numbers together keep the error bounded on a coarse grid and the
       * push useful on a fine one.
       */
      float maxRelocation          = 0.35f;

      /** Smallest the relocation budget may be, in world units. See maxRelocation. */
      float maxRelocationWorld     = 0.25f;

      /** How far past the surface a relocation puts the probe, so it clears the face it crossed. */
      float relocationEpsilon      = 0.05f;

      /**
       * A lattice position closer than this to the face it was moved out through lies ON that
       * surface rather than inside the geometry behind it, in cells.
       *
       * Such a probe is kept, not dropped as buried: the light it measured belongs to the side the
       * surface faces, which is the side that samples it. Geometry laid out on the same grid as the
       * probes puts whole columns of lattice points exactly on its faces - Lucy's pillars on a 0.4
       * grid - and dropping them left every face without a probe column of its own, read as flat
       * strips from the probes at its edges.
       */
      float surfaceContact         = 0.05f;

      /**
       * Times a buried probe may be moved and re-tested before the bake gives up.
       *
       * Giving up does not throw the probe away: it is traced where it stands, the way a bake
       * without this stage did. A cell keeps a value either way.
       */
      int relocationIterations     = 3;

      /**
       * A hit farther than this many cells away counts as open when openness is measured; a
       * relocation keeps the most open of its valid candidates.
       */
      float visibilityDistance     = 1.0f;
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
      float backfaceRatio           = 0.0f;

      /** Nearest front face, in world units. FLT_MAX when no ray hit one. */
      float nearestFrontDistance    = FLT_MAX;

      /** Normal of that front face, pointing along the way the surface faces. */
      Vec3 nearestFrontNormal       = Vec3(0.0f, 1.0f, 0.0f);

      /** Nearest back face, in world units. FLT_MAX when no ray hit one. */
      float nearestBackfaceDistance = FLT_MAX;

      /** Direction the ray that hit that back face travels in, from the probe. */
      Vec3 nearestBackfaceDirection = Vec3(0.0f, 1.0f, 0.0f);

      /** Rays that hit the back of a surface, and rays that hit the front of one. */
      int backfaceHits              = 0;
      int frontHits                 = 0;

      /**
       * Fraction of the rays that left the probe's surroundings: no hit at all, or a hit farther than
       * ProbeLeakParams::visibilityDistance cells away.
       *
       * A probe in the open sees an almost empty sphere and one tucked under a desk does not, which
       * is a measure of how much the surroundings let in. It costs no extra rays: the validity test
       * was casting them already.
       */
      float openFraction            = 1.0f;

      /** Rays that counted towards openFraction. */
      int openHits                  = 0;

      /**
       * True when a surface closes in from both sides of one axis.
       *
       * The pre-check latches a probe buried in a wall thinner than a cell, a case the angular
       * coverage of the ray sample can miss. See IsProbeEnclosed.
       */
      bool enclosed                 = false;

      /** True when this position is not a place light can be measured at. */
      bool bad                      = false;
    };

    /**
     * Direction of one point of a fibonacci sphere. Evenly spread, deterministic, and the same set
     * for every probe, so the tests of two adjacent probes are comparable.
     */
    Vec3 FibonacciSphereDirection(int index, int count);

    /**
     * Where a probe ended up: at its lattice position, moved off it, or nowhere acceptable.
     */
    enum class ProbePlacement : uint8
    {
      /** The lattice position is a place light can be measured at. Trace there. */
      Valid,
      /** The lattice position was rejected, the probe was moved to one that is acceptable. */
      Relocated,
      /** No acceptable position within the clamp. The probe is not traced and goes to the fill. */
      Invalid
    };

    /** What placing one probe decided, and where to trace it. */
    struct ProbePlacementResult
    {
      ProbePlacement placement = ProbePlacement::Invalid;

      /** Position the probe is traced at. The lattice position unless it was relocated. */
      Vec3 position            = Vec3(0.0f);

      /**
       * position minus the lattice position.
       *
       * The grid filter still assumes the probe sits at its lattice position, so this is the error
       * a relocated probe carries for every pixel that interpolates it. maxRelocation bounds it.
       */
      Vec3 offset              = Vec3(0.0f);

      /** Validity of the position the probe was left at. */
      ProbeValidity validity;

      /** Times the probe was moved. Bounded by ProbeLeakParams::relocationIterations. */
      int moves          = 0;

      /**
       * True when the LATTICE position was inside geometry: the rejection that fired there was the
       * enclosure pre-check or a back face majority, not merely a front face standing too close.
       *
       * The bake has to tell the two apart. A probe that was only too close to a face measured the
       * same room the surface beside it sees, so its lattice texel may hold the relocated
       * measurement. A probe that was buried measured the far side of the surface it was pushed
       * through, and its lattice texel is inside a wall - keeping that texel covered is what put the
       * far side's light into the cell the shader interpolates for the near side. See
       * LightProbeBake.cpp, which drops such a probe instead of covering it.
       *
       * A lattice position within ProbeLeakParams::surfaceContact of the face it left through is
       * on the surface, not inside it, and is not buried.
       */
      bool latticeBuried = false;
    };

    /** Enclosure radius a cell implies, in world units: the fraction of a cell IsProbeEnclosed uses. */
    float EnclosureDistance(float cell);

    /**
     * True when a surface is within `enclosureDistance` on both sides of one axis.
     *
     * Six rays, so it is the cheapest thing the bake can ask about a probe. A probe that sits in a
     * wall thinner than a cell is inside geometry the sphere sample may see mostly through: the wall
     * fills two opposite directions at most, well under a quarter of ninety six rays. This is what
     * catches it, and it stays a rejection even when the ray test is satisfied.
     */
    bool IsProbeEnclosed(const BakeScene& scene, const Vec3& position, float enclosureDistance);

    /**
     * Traces the validity rays and classifies the position, enclosure pre-check included.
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

    /**
     * The ProbeValidity of a row the GPU placement test wrote (GpuPathTracer::EvaluatePlacement),
     * classified by the same rule EvaluateProbeValidity applies.
     */
    ProbeValidity ProbeValidityFromGpu(const float* row, const ProbeLeakParams& params, float cell);

    /**
     * Decides where one probe is traced: at its lattice position, at a position close to it that
     * light can be measured at, or nowhere.
     *
     * A rejected probe is moved in at most relocationIterations steps, each re-running the validity
     * test at the new position, and given up on when the accumulated move would leave the sphere of
     * maxRelocation around the lattice position. Bounding the move is what keeps the error the grid
     * filter pays for it finite: the filter assumes lattice positions whatever the bake did.
     *
     * Two moves, one per rejection. A probe buried in geometry crosses the nearest back face it
     * sees, which puts it on the other side of that surface - and often leaves it close enough to
     * the face it just crossed to be rejected again, which the second move then fixes by backing off
     * along the front normal. A probe that is only too close to a surface needs the second alone.
     *
     * @param scene Snapshot to trace against.
     * @param latticePosition Cell centre the probe belongs to. The result's offset is from here,
     *                        even when the probe was moved more than once.
     * @param params Tuning; relocation reads maxRelocation, relocationEpsilon and the iteration cap.
     * @param cell Smallest cell of the volume, in world units, that scales those distances.
     */
    ProbePlacementResult PlaceProbe(const BakeScene& scene,
                                    const Vec3& latticePosition,
                                    const ProbeLeakParams& params,
                                    float cell);

    /**
     * PlaceProbe in steps, for a caller that tests the positions of many probes in one batch (the
     * GPU placement test) and still has to apply PlaceProbe's rules: the steps are those rules, and
     * PlaceProbe is nothing but these steps with EvaluateProbeValidity between them.
     *
     * Begin with the lattice position's test. While the stage is Relocate, NextRelocation gives the
     * position to test and ApplyRelocation takes its test. In the Contact stage, ContactCandidates
     * gives the positions to test and ApplyContact takes all of their tests. Done holds the result.
     */
    struct ProbePlacementState
    {
      enum class Stage : uint8
      {
        Relocate,
        Contact,
        Done
      };

      Stage stage          = Stage::Done;
      Vec3 latticePosition = Vec3(0.0f);
      ProbeValidity latticeValidity;
      ProbePlacementResult result;
      int iteration      = 0;

      /** Offset from the lattice position of the move NextRelocation handed out. */
      Vec3 pendingOffset = Vec3(0.0f);
    };

    /** Starts placing the probe of `latticePosition`, whose test is `validity`. Done at once if valid. */
    void BeginPlacement(ProbePlacementState& state,
                        const Vec3& latticePosition,
                        const ProbeValidity& validity,
                        const ProbeLeakParams& params);

    /**
     * The next position to move the probe to, in the Relocate stage. False when no move is left inside
     * the clamp; the state is then in the Contact stage.
     */
    bool NextRelocation(ProbePlacementState& state, const ProbeLeakParams& params, float cell, Vec3& position);

    /** Takes the test of the position NextRelocation gave. */
    void ApplyRelocation(const BakeScene& scene,
                         ProbePlacementState& state,
                         const ProbeValidity& candidate,
                         const ProbeLeakParams& params,
                         float cell);

    /**
     * The positions to test in the Contact stage: one step off the surface the lattice position lies
     * on, along each axis, that pass through nothing else. Empty finishes the probe as Invalid.
     */
    void ContactCandidates(const BakeScene& scene,
                           ProbePlacementState& state,
                           const ProbeLeakParams& params,
                           float cell,
                           std::vector<Vec3>& positions);

    /** Takes the tests of the ContactCandidates positions, `validities` in the same order. */
    void ApplyContact(ProbePlacementState& state, const std::vector<Vec3>& positions, const ProbeValidity* validities);

  } // namespace LightProbeBake
} // namespace ToolKit
