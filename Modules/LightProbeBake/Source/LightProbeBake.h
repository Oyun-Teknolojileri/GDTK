/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightProbeBake.h
 *
 * Public surface of the probe bake module. The editor calls it in process, the ProbeBake tool
 * calls it headless; both get the same code path and, because the sampling seed is derived from
 * the probe index, the same bytes.
 */

#include "BakeScene.h"
#include "ProbeBrickPool.h"
#include "ProbeValidity.h"
#include "ProbeVolume.h"
#include "ProbeVoxels.h"

#include <atomic>
#include <functional>

namespace ToolKit
{
  namespace LightProbeBake
  {
    class GpuBakeContext;
    class SharedGpuTracer;

    struct BakeRequest
    {
      /** Read synchronously on the calling thread. The snapshot owns nothing afterwards. */
      Scene* scene         = nullptr;

      /** World transform of the volume box. */
      Mat4 volumeTransform = Mat4(1.0f);

      /** The box in volume local space. */
      Vec3 boxMin          = Vec3(0.0f);
      Vec3 boxMax          = Vec3(0.0f);

      /**
       * The box the author drew, volume local; ignored unless focusMax > focusMin on every axis.
       *
       * The lattice has to cover whole 8 probe bricks at the asked spacing, so boxMin / boxMax are
       * usually grown past the drawn box - at 27 m spacing a brick is 216 m, and a city box grew to
       * 432 m and filled the land around the city with probes nobody asked for. Probes farther than a
       * cell outside the focus are neither traced nor given a pool slot, and the refinement keeps
       * none of its bricks there; the grid still spans the grown box, so the lookup addresses it.
       */
      Vec3 focusMin        = Vec3(0.0f);
      Vec3 focusMax        = Vec3(0.0f);

      /** True when a focus box is set. */
      bool HasFocus() const { return glm::all(glm::greaterThan(focusMax, focusMin)); }

      /** Probes along each axis. Rounded up to a whole number of 8 probe bricks by the trace. */
      UVec3 resolution           = UVec3(8, 4, 8);

      /**
       * Distance, in world units, from a surface within which probes are traced.
       *
       * A probe farther than this from every surface is filled from its nearest traced neighbour,
       * so the grid still interpolates everywhere and only the tracing is saved - in an open scene
       * that is most of the work. A brick with no probe this near a surface earns no pool slot, which
       * is where the brick pool's sparsity comes from. Nothing samples a probe in open air directly;
       * a surface sits within a cell diagonal of the probes it reads, so the bake never uses less
       * than a cell diagonal, whatever is asked. Zero traces every probe.
       */
      float traceDistance        = 1.0f;

      /**
       * Largest pool the bake may produce, in bytes; zero is no limit.
       *
       * Checked against the bricks near a surface before anything is traced, which is exactly the
       * set the pool keeps, so a bake that would not fit is refused in seconds rather than after it.
       */
      size_t memoryBudgetBytes   = 0;

      /** Paths traced per probe. */
      int samples                = 512;

      /** Surface bounces a path may take. */
      int bounces                = 4;

      /** Mixed into the per probe sample seed. */
      uint seed                  = 0;

      /**
       * Relaxation passes over the grid after tracing, each moving a probe halfway to the mean of
       * its six neighbours. Zero keeps the raw samples. Two is enough to take the salt and pepper
       * out of a probe volume without rounding off the shadows it carries: a probe is a coarse
       * sample of a smooth function, so the noise between neighbours is what the eye reads as
       * clouds on a wall.
       */
      int denoiseIterations      = 2;

      /**
       * L1 by default. The bake projects four coefficients, but only the DC term travels in the
       * brick pool; the rest are what the fill and the denoise relax together.
       */
      ProbeVolumeQuality quality = ProbeVolumeQuality::L1;

      /**
       * Tuning of the leak fix: probe validity, relocation and the fill.
       *
       * One struct for all three so a bake can be retuned from one place - see ProbeValidity.h for
       * what each field does. The defaults are the values a bake runs with, and they are what a
       * caller that leaves this alone gets.
       */
      ProbeLeakParams leak;

      /**
       * Whether the bake casts the 26 direction neighbour visibility the shader weighs its taps with
       * (ProbeVolumeData::visibility). Off writes every direction open, the plain trilinear lookup:
       * there to measure what the visibility buys (ProbeBake --visibility 0).
       */
      bool neighbourVisibility   = true;

      /**
       * Whether the trace reports its progress and counts in the log. The refinement traces a small
       * grid per region it considers, hundreds of them, and turns it off for those.
       */
      bool verbose               = true;

      /**
       * OpenGL 4.3 context to path trace on; null traces on the CPU. The probe placement stays on the
       * CPU either way, only the paths and their projection run on the GPU. Each trace makes the
       * context current around itself, so it must not be current on any thread while the bake runs.
       * A GPU that fails falls back to the CPU with a warning.
       */
      GpuBakeContext* gpu        = nullptr;

      /**
       * A tracer that already holds this snapshot, shared by many traces of it: the refinement
       * traces hundreds of regions of one scene and uploads it once. Set inside the module; a
       * caller leaves it null and sets `gpu`.
       */
      SharedGpuTracer* gpuTracer = nullptr;

      /**
       * The placement voxel grid, shared by many traces of one snapshot: the refinement hands every
       * region the grid the base bake built. Null builds one over the box when leak.placement asks for
       * voxels.
       */
      ProbeVoxelGridPtr voxels   = nullptr;

      /**
       * Diagnostics: world points and radii (x, y, z, radius). Every probe of this bake - the
       * lattice and each refinement region - that lies within one is logged with how the bake
       * decided it: traced, filled and from where, or dropped and why.
       */
      std::vector<Vec4> reportPoints;

      /** Polled once per probe. May be null. */
      std::atomic<bool>* cancel             = nullptr;

      /** Called from a worker thread, roughly every sixteenth probe. May be null. */
      std::function<void(float)> onProgress = nullptr;
    };

    struct BakeResult
    {
      /** Dense grid the trace produced; the brick pool is packed from it. */
      ProbeVolumeData data;

      /** Sparse pool the runtime uploads, already bordered and visibility masked. */
      ProbeBrickPool bricks;

      /** Bricks that earned a pool slot, and those left out because nothing was traced in them. */
      uint slottedBricks        = 0;
      uint emptyBricks          = 0;

      /** Pool bytes the surface pre-pass predicted, the number the budget is held against. */
      size_t estimatedPoolBytes = 0;

      String error;
      /** Probes the trace actually sampled. */
      uint validProbes         = 0;
      /** Probes left at zero: the way to the neighbour they would copy crosses geometry, or the
       *  grid holds no traced probe at all. The pool records them as uncovered probes. */
      uint invalidProbes       = 0;
      /** Probes the bake skipped - inside geometry, or too far from any surface - that took the
       *  coefficients of a traced neighbour they can see. They keep a validity mask of zero, the
       *  mask records what was traced, and the brick pool keeps them as covered fill probes. */
      uint filledProbes        = 0;
      /**
       * Probes the validity test rejected at their lattice position: buried in geometry (most of
       * the sphere is the back of a surface) or closer to a front face than minFrontDistance. They
       * are not traced there, and what the bake does with them next decides whether they end up
       * relocated, filled or left at zero.
       *
       * Reported separately from invalidProbes, which counts the ones a bake could not fix.
       */
      uint badProbes           = 0;
      /**
       * Of badProbes, the ones the bake moved to a position light can be measured at. Their
       * coefficients come from that position while they occupy their lattice texel.
       */
      uint relocatedProbes     = 0;
      /**
       * Of badProbes, the ones no move within maxRelocation could fix. Nothing is traced for them and
       * they are not copied over either, so they hold zero and are recorded as walled off: the
       * runtime drops them through the coverage layer instead of reading them as black.
       */
      uint stillInvalidProbes  = 0;
      /**
       * Of badProbes, the ones a move could relocate but whose LATTICE cell is still inside geometry
       * - a solid thinner than a cell, which a probe can only leave by crossing to its far side.
       *
       * The relocated measurement belongs to that far side, so it is not written into the near
       * side's cell: the probe holds nothing and the runtime drops it, exactly as for
       * stillInvalidProbes. Kept as its own count because the cause is different - these were
       * fixable except that the fix would have measured the wrong side.
       */
      uint buriedLatticeProbes = 0;
      /**
       * Probes the voxel placement dropped: in a voxel a triangle touches, and in empty space the sky
       * does not reach, with no open voxel to push them to. Counted into stillInvalidProbes as well.
       */
      uint voxelSurfaceProbes  = 0;
      uint voxelInteriorProbes = 0;
      /** The placement grid the trace used, or null when it placed by rays. */
      ProbeVoxelGridPtr voxels = nullptr;
      double seconds           = 0.0;
      /** What traced the paths: the GPU's GL_RENDERER string, or "CPU". */
      String device            = "CPU";
    };

    /**
     * Traces every probe of the volume and returns the baked coefficients.
     * @return False with `error` filled when the scene has nothing to bake or the request is bad.
     */
    bool Bake(const BakeRequest& request, BakeResult& result);

    /**
     * Traces a scene that the caller already flattened with BuildBakeScene.
     *
     * The snapshot has to be taken on the thread that owns the scene, because BuildBakeScene reads
     * engine objects; only this half, which touches nothing but the snapshot, may run on a worker.
     * Snapshotting from a worker raced the editor's frame loop and wrote NaN coefficients, which
     * the shader then interpolates across the whole volume.
     */
    bool TraceBakeScene(const BakeScene& snapshot, const BakeRequest& request, BakeResult& result);

  } // namespace LightProbeBake
} // namespace ToolKit
