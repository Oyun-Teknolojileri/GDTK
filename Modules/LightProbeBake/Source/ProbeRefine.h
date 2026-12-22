/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ProbeRefine.h
 *
 * Decides where a probe volume needs a finer lattice than the one it was baked at.
 *
 * A lattice at a fixed spacing gets a surface wrong wherever the geometry around it is smaller than
 * a cell: a window recess shallower than a cell, a floor beside a cabinet, a wall thinner than the
 * spacing. Measured against a bake six times finer, the battle royale map read 2.4 percent of its
 * surface wrong at 0.6 spacing, 0.7 percent at 0.3 and 0.3 percent at 0.2, and the errors sat in
 * clusters. So the volume is refined where it is wrong and nowhere else.
 *
 * Each level divides the spacing by `split` (3 by default, as Unity's APV does) and splits a brick
 * into split^3 children, each still 8 probes a side; the code calls a child an octant whatever the
 * split. Which children are kept depends on ProbeRefineParams::placement.
 *
 * RefinePlacement::Light, the default, takes the bricks Feature finds and lets the light decide which of
 * them a budget pays for. More of them than the budget holds are traced, and the air a character stands
 * in is read at every level and compared with the finest one that covers it. The budget goes, over the
 * whole tree at once, to the bricks that take away the most error each, a hard jump counting for far
 * more than a mild difference: a doorway where a coarse cell sees none of its probes and reads the
 * street comes before the long face of a container. Without a budget it is Feature.
 *
 * RefinePlacement::Feature places by the size of what is in the octant. The whole
 * octree is first built from the geometry alone: a child is a candidate when its visible faces stand
 * next to something smaller than the parent's spacing - a solid thinner than it, a sheet (a face with
 * nothing behind it that is not ground), or a gap narrower than it in front of the face - over at
 * least minFeatureCells of the child's cells. Open ground and the faces of large solids are not, so
 * they keep the coarser level. A budget is then spent over the whole tree at once, by the feature
 * area a brick buys along a path down, instead of filling the coarse levels first. On the Lucy battle
 * map, graded against a 0.5 m bake of its middle 300 x 300 m at character height, a 9 m base with
 * three levels read 0.64 percent of the air wrong at 60 MB where Geometry read 1.38, and 0.33
 * against 1.01 at 150 MB; unbounded, it matched Geometry's quality at a fifth of the memory.
 *
 * RefinePlacement::Geometry places the way Unity's APV does: a child is kept when a
 * triangle of the scene reaches into its box, and nothing is measured. APV voxelizes the renderers
 * conservatively at the finest brick size and generates a brick of a level wherever that voxel is
 * occupied; a brick tree that keeps every child geometry touches reaches the same finest bricks.
 * The probes end up dense along every surface and coarse in open air, so a thin wall or a corner
 * always has probes of its own scale on each side, whatever the light did in the base bake. The
 * kept children are traced at the finer spacing to fill them; that trace is the cost of the level.
 *
 * RefinePlacement::Error measures instead: it spends bricks only where the finer lattice changes
 * the light, a tenth of what Geometry spends on the diorama. A child is refined in two steps:
 *
 * 1. Scan, cheap: surface points are sampled on the visible faces in the octant (a face pressed
 *    against another, at the bottom of a slit or inside a solid is never on screen and is skipped)
 *    and looked up in the current level. Every octant with faces is a candidate, so detail
 *    geometry and hard changes in the light are measured, not only leaks.
 * 2. Verify, measured: the candidate's brick is traced at the finer spacing and the same points are
 *    looked up in both. A point the current level hands to the sky counts as read wrong. The octant
 *    is kept where enough surface (minWrongArea) or enough of its faces (minWrongShare) changes,
 *    so the memory goes where the finer lattice changes the picture.
 *
 * A kept octant is a brick of the next level and the unit the next level splits again.
 *
 * With ProbeRefineParams::output the kept bricks are written into the pool as levels; without it
 * this is the analysis alone.
 */

#include "LightProbeBake.h"

#include <functional>
#include <vector>

namespace ToolKit
{
  namespace LightProbeBake
  {

    /** How the refinement decides which children of a brick become bricks of the next level. */
    enum class RefinePlacement
    {
      /** Every child a triangle reaches into, as Unity's APV places its bricks. */
      Geometry,
      /** Only the children the level above reads measurably wrong, against a trace at the finer spacing. */
      Error,
      /**
       * The children that hold a feature the level above can not resolve: a solid thinner than its
       * spacing, a sheet, or a gap narrower than it (the space under a container, a room, a ledge).
       * Open ground and the face of a large solid stay at the coarser level. Nothing is traced to
       * decide; see ProbeRefineParams::minFeatureCells.
       */
      Feature,
      /**
       * Feature's children, the budget spent on those that correct the light in the air a character
       * stands in. Traces lightCandidates times the budget to find out.
       */
      Light
    };

    /** The step of a refinement a progress report is about. */
    enum class ProbeRefineStage
    {
      /** Sampling the faces of every child brick and reading them in the level above. */
      Scan,
      /** Tracing the candidates at the finer spacing and comparing. */
      Verify,
      /** Copying the kept bricks into the pool. */
      Write
    };

    struct ProbeRefineProgress
    {
      ProbeRefineStage stage = ProbeRefineStage::Scan;
      /** The level being built, 1 for the first below the base; 0 while writing. */
      int level              = 0;
      int levels             = 0;
      /** Spacing of the level being built. */
      float spacing          = 0.0f;
      /** 0 to 1 within the stage. */
      float progress         = 0.0f;
      /** Units of the stage done and in all: child bricks scanned, regions verified. */
      size_t done            = 0;
      size_t total           = 0;
    };

    struct ProbeRefineParams
    {
      /** Which children are kept; minWrongArea and the other error thresholds apply to RefinePlacement::Error only. */
      RefinePlacement placement                                  = RefinePlacement::Light;

      /**
       * RefinePlacement::Feature: face area, in cells of the child's spacing, that has to stand next
       * to a feature smaller than the parent's spacing for the child to be kept. One cell keeps a
       * pole or a short wall; more ignores small props. This is the quality knob of the placement.
       */
      float minFeatureCells                                      = 1.0f;

      /**
       * RefinePlacement::Light: bricks traced and measured per brick the budget holds, Feature's order
       * deciding which. It bounds the time and memory a large map takes.
       */
      size_t lightCandidates                                     = 4;

      /**
       * RefinePlacement::Light: power of a wrong read's contrast, in steps of errorRatio, in the error a
       * brick is credited with. At 1 a wide mild error outweighs a narrow jump, higher favours the jump.
       */
      float lightSeverity                                        = 2.0f;

      /**
       * Levels below the base lattice, each at 1 / split the spacing of the one above. The default
       * pair, three levels of thirds, takes a 2.7 m base down to 0.9, 0.3 and 0.1 m: graded against a
       * 0.075 m bake of battle-min it read 1.6 percent of the faces wrong at 6.8 MB, where a fixed
       * 0.6 m lattice read 9 percent at 3.5 MB and halving levels from 0.6 m did worse per megabyte.
       */
      int levels                                                 = 3;

      /**
       * How many children a brick splits into along each axis: 2 halves the spacing per level, 3
       * thirds it. A child brick is still 8 probes a side, so either tiles its parent exactly.
       */
      int split                                                  = 3;

      /**
       * A point is read wrong when the coarse and fine lookups differ by more than this in mean
       * irradiance (E / pi, averaged over the channels) ...
       */
      float errorAbsolute                                        = 0.08f;

      /** ... and by more than this factor. Both, so neither a dim corner nor a bright wall decides alone. */
      float errorRatio                                           = 1.8f;

      /**
       * Surface an octant has to read wrong before it is kept, in square world units, each wrong
       * point weighted by how wrong it is (see maxErrorWeight). The points are spread evenly over the
       * faces, so a count of wrong points is an area; a quarter of a square metre is a patch a player
       * notices, and a few stray points are the noise of the trace.
       */
      float minWrongArea                                         = 0.25f;

      /**
       * Most a wrong point weighs in the area above. A point weighs the contrast between the coarse
       * and the fine read in steps of errorRatio, at least 1, so a narrow corner that leaks light
       * ten times too bright counts as a patch several times its size; a point the coarse level
       * hands to the sky weighs the most. Measured on battle-min's marked corners: unweighted, the
       * 0.3 m level that reads them right was never kept, their wrong area 0.13 to 0.2 m2.
       */
      float maxErrorWeight                                       = 4.0f;

      /**
       * Most bricks the levels may add together; zero is no limit. The octants that passed are
       * taken a level at a time, coarse first, and within a level by the surface they read wrong
       * (Error) or the surface they hold (Geometry), largest first, so a budget cuts the least
       * visible ones. Feature and Light spend it over the whole tree instead.
       */
      size_t maxAddedBricks                                      = 0;

      /**
       * Which octants the verification measures. False: every octant that holds a face, so detail
       * geometry, thin parts and a hard change in the light are all measured, not only the leaks.
       * True: only the octants where a surface's lookup reads a probe it can not see, which is
       * cheaper and misses the light that is merely too coarse.
       */
      bool onlyOccluded                                          = false;

      /**
       * A small part - a pole, a railing, a thin ledge - never reads a quarter of a square metre
       * wrong, so an octant is also kept when this share of its faces reads wrong ...
       */
      float minWrongShare                                        = 0.2f;

      /** ... out of at least this many wrong points, so a handful of noisy ones does not. */
      uint minWrongPointsForShare                                = 8;

      /** Share of a lookup's weight on probes the point can not see for the point to count in the scan. */
      float occludedTapShare                                     = 0.25f;

      /**
       * Paths per probe the verification traces with; zero uses the request's. The verification only
       * has to tell a wrong read from a right one, which a fraction of the samples already does.
       */
      int verifySamples                                          = 0;

      /**
       * Regions the verification traces at once. Each trace spreads over the bulk pool on its own;
       * more of them in flight fill the gaps its serial steps and small, sparse loops leave. The
       * result does not depend on it: the verdicts are merged in region order.
       */
      int concurrentVerifies                                     = 4;

      /**
       * When not null, a bake of the same volume at a fine spacing to grade the result against: the
       * faces of the whole volume are sampled, each point is read from the finest level that covers
       * it - the way the runtime will read the levels - and the surface it reads wrong is reported,
       * next to what the base lattice alone reads wrong. Measurement only; a bake leaves it null.
       */
      const ProbeBrickPool* reference                            = nullptr;

      /** With a reference, also list the points the levels read wrong. */
      bool keepWrongPoints                                       = false;

      /** List every octant the verification measured, kept or not, in ProbeRefineReport::verified. */
      bool keepVerified                                          = false;

      /** Diagnostics: with a positive radius, every verified point this close to probePoint is logged. */
      Vec3 probePoint                                            = Vec3(0.0f);
      float probeRadius                                          = 0.0f;

      /**
       * When not null, receives the base pool with every kept brick added as a level
       * (AddProbeBrickLevels), each slab taken from the trace that verified it. Needs split ==
       * ProbeBrickPool::LevelSplit and at most ProbeBrickPool::MaxLevels levels.
       */
      ProbeBrickPool* output                                     = nullptr;

      /**
       * Called as the refinement moves, from worker threads too, so it has to be thread safe. May be
       * null.
       */
      std::function<void(const ProbeRefineProgress&)> onProgress = nullptr;

      /** Polled between regions. May be null. */
      std::atomic<bool>* cancel                                  = nullptr;
    };

    /** What one level of the refinement looked at and kept. */
    struct ProbeRefineLevel
    {
      /** Spacing of the probes the level adds. */
      float spacing        = 0.0f;
      /** Bricks of the level above that were split. */
      uint units           = 0;
      uint octants         = 0;
      /** Octants the scan sent to verification, those that read enough wrong, and those kept. */
      uint candidates      = 0;
      uint passed          = 0;
      uint kept            = 0;
      /**
       * Octants that would have been kept but hold no probe with a value, border included - inside a
       * solid or under the ground. Neither kept nor split again, and they cost nothing of the budget.
       */
      uint emptyDropped    = 0;
      size_t points        = 0;
      size_t flaggedPoints = 0;
      size_t wrongPoints   = 0;
      /** Surface the kept octants read wrong at the level above, square world units. */
      float wrongArea      = 0.0f;
      /** RefinePlacement::Geometry: surface the kept octants hold, square world units. */
      float surfaceArea    = 0.0f;
      /** RefinePlacement::Feature: face area the kept octants hold next to a feature thinner than the parent spacing.
       */
      float featureArea    = 0.0f;
      /** Probes the verification traced. */
      size_t tracedProbes  = 0;
      double scanSeconds   = 0.0;
      double verifySeconds = 0.0;
    };

    /** One octant a level kept: a brick the refined pool would hold. */
    struct ProbeRefinedRegion
    {
      /** Volume local space. */
      Vec3 boxMin              = Vec3(0.0f);
      Vec3 boxMax              = Vec3(0.0f);
      /** 1 for the first level below the base. */
      int level                = 0;
      uint points              = 0;
      uint wrongPoints         = 0;
      /**
       * Square world units of surface the level above reads wrong in the octant. With
       * RefinePlacement::Light under a budget: the error in the air the brick takes away.
       */
      float wrongArea          = 0.0f;
      /** Wrong points that also read a probe they can not see. */
      uint occludedWrongPoints = 0;
      /** RefinePlacement::Geometry: square world units of triangles in the octant, about. */
      float surfaceArea        = 0.0f;
      /** RefinePlacement::Feature: square world units of visible faces next to a feature smaller than the parent
       * spacing. */
      float featureArea        = 0.0f;
      /** Whether the octant passed the keep rule. */
      bool kept                = true;
    };

    /** A graded point the levels read wrong, kept when ProbeRefineParams::keepWrongPoints asks for them. */
    struct ProbeGradedPoint
    {
      Vec3 position = Vec3(0.0f);
      Vec3 normal   = Vec3(0.0f);
      /** The level that answered, 0 for the base. */
      int level     = 0;
      float read    = 0.0f;
      float truth   = 0.0f;
    };

    struct ProbeRefineReport
    {
      std::vector<ProbeRefineLevel> levels;
      std::vector<ProbeRefinedRegion> regions;
      /** With keepVerified: every octant the verification measured. */
      std::vector<ProbeRefinedRegion> verified;

      /** Bricks every level adds together, and the pool bytes they would take on their own. */
      size_t addedBricks          = 0;
      size_t addedBytes           = 0;

      /** True when maxAddedBricks stopped the levels: octants that passed were left out. */
      bool budgetReached          = false;

      /** With a reference: the face area graded, and how much of it the base and the levels read wrong. */
      float gradedArea            = 0.0f;
      float baseWrongArea         = 0.0f;
      float compositeWrongArea    = 0.0f;
      /**
       * With ProbeRefineParams::output: what the written pool reads wrong through the runtime's
       * lookup, the two level table included. It should match compositeWrongArea; a gap is a
       * difference between the analysis and the pool, the border probes of a brick first.
       */
      float outputWrongArea       = -1.0f;

      /**
       * With a reference: the volume a character stands in, read at points 0.5, 1.2 and 1.8 above
       * every visible upward face, along the six axes. Samples graded, and how many the base and
       * the written pool (the levels' composite without output) read wrong, plus the mean of
       * |ln(read / truth)| over the samples, which also sees errors below the wrong threshold.
       */
      size_t volumeSamples        = 0;
      size_t volumeBaseWrong      = 0;
      size_t volumeLevelsWrong    = 0;
      double volumeBaseLogError   = 0.0;
      double volumeLevelsLogError = 0.0;

      /** The graded area and the wrong area by the level that answered, the base first. */
      std::vector<float> gradedAreaByLevel;
      std::vector<float> wrongAreaByLevel;

      /** With keepWrongPoints: every graded point the levels read wrong. */
      std::vector<ProbeGradedPoint> wrongPoints;
      double seconds = 0.0;
    };

    /**
     * Works out where the volume `base` baked needs finer levels.
     *
     * @param scene The snapshot `base` was traced from.
     * @param request The request that traced `base`. The level traces use the same samples, bounces,
     *                seed and leak tuning, at 1 / split the spacing.
     * @return False with `error` filled when the base is not something the refinement can read.
     */
    bool AnalyzeProbeRefinement(const BakeScene& scene,
                                const BakeRequest& request,
                                const BakeResult& base,
                                const ProbeRefineParams& params,
                                ProbeRefineReport& report,
                                String& error);

  } // namespace LightProbeBake
} // namespace ToolKit
