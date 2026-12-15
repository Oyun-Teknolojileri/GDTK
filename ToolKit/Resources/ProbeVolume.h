/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file ProbeVolume.h
 *
 * Dense grid of baked diffuse irradiance the baker produces, and the validity helpers that decide
 * which probes carry a measurement.
 *
 * The runtime no longer samples this grid directly: `ProbeBrickPool` packs it into the sparse
 * brick pool the forward pass reads, and that is the only probe path in the engine. The dense
 * struct survives as the baker's working set, where a neighbourhood (fill, denoise, the six axis
 * visibility rays) is much cheaper to walk on a regular grid than on a brick list.
 *
 * The grid is dense while it is baked and sparse in what a brick pays for: a probe is either
 * traced or filled from its nearest traced neighbour, so a filled probe carries a copy of that
 * neighbour's coefficients. A copy only travels where the light can: the bake casts one ray to the
 * neighbour it would copy and, when a wall stands in between, records the probe as blocked and
 * leaves it at zero. Handing a probe inside a wall the sky-lit value from the other side of a face
 * is what made walls glow from the inside out.
 */

#include "Types.h"

namespace ToolKit
{

  /**
   * Number of spherical harmonic coefficients stored per probe.
   *
   * The brick pool uploads the first (DC) coefficient only; the enum still sizes the bake's rows,
   * because the fill and the denoise pass work on all of them.
   */
  enum class ProbeVolumeQuality : uint8
  {
    L1 = 4, //!< Y00, Y1-1, Y10, Y11.
    L2 = 9  //!< The full quadratic set.
  };

  /**
   * A dense grid of probes over an oriented box, each holding the irradiance arriving at its
   * cell centre, divided by pi and expanded in spherical harmonics.
   *
   * Coefficients are the same quantity the sky irradiance cubemap holds, so the shader can
   * multiply the albedo with either without a fudge factor.
   */
  struct TK_API ProbeVolumeData
  {
    /** Probes along x, y and z. Each axis has to be a whole number of 8 probe bricks. */
    UVec3 resolution           = UVec3(1);

    /** World transform of the volume box. Rotation and scale are allowed. */
    Mat4 transform             = Mat4(1.0f);

    /** The box in the volume's local space. */
    Vec3 boxMin                = Vec3(0.0f);
    Vec3 boxMax                = Vec3(0.0f);

    ProbeVolumeQuality quality = ProbeVolumeQuality::L2;

    /**
     * Probe major, then coefficient major, then rgb. `probeCount * coefficientCount * 3`
     * floats. Coefficients are already multiplied by the cosine convolution for their band
     * and divided by pi.
     *
     * The brick pool packs this densely while it is built, so a probe the bake did not trace
     * carries the coefficients of its nearest traced neighbour and the array is always full.
     */
    std::vector<float> coefficients;

    /**
     * One entry per probe. False for a probe the baker did not trace: it is inside geometry, or it
     * is farther than the bake's sparse radius from every surface. Such a probe still carries
     * coefficients, so the grid interpolates, and the mask is the record of which probes were
     * actually sampled.
     *
     * A brick needs at least one traced probe to earn a pool slot; the rest of its probes can be
     * filled. This is the mask the brick pool's sparsity is decided from.
     */
    std::vector<uint8> valid;

    /**
     * One entry per probe, non zero where the bake found no traced probe this one can see, so it
     * carries zeros instead of a copy.
     *
     * The copy exists for the shader, which interpolates the grid trilinearly and would otherwise
     * pull a surface next to a filled probe towards black. But a copy taken through a wall is
     * worse than a zero: a probe in the four centimetre gap between two wall boxes used to inherit
     * the sky-lit air on the other side of a face, and the wall then glowed from the inside out. So
     * the bake casts one ray to the neighbour it would copy and, when geometry stands between them,
     * records that here and leaves the probe alone.
     *
     * Empty when the volume was not checked. Every untraced probe is then filled, which is what a
     * bake that did not run the test meant.
     */
    std::vector<uint8> blocked;

    /**
     * One entry per probe, non zero where the probe stands within the bake's trace distance of a
     * surface - whether it was then traced, or dropped for being inside the geometry it is near.
     *
     * This is what decides the brick pool's sparsity: a brick with a surface probe is one a surface
     * samples, so it earns a slot, and a brick with none is open air the pool leaves out. The bake
     * knows it before it traces anything, which is what lets it hold a memory budget up front.
     *
     * Empty when the bake did not record it; the pool then falls back to the traced and blocked
     * masks.
     */
    std::vector<uint8> surface;

    /**
     * Four words per probe: for each of its 26 lattice neighbours, how far along the step to it the
     * first surface stands, as a 4 bit code (EncodeProbeVisibility in ProbeBrickPool.h). Cast from
     * the position the probe was traced at, along the lattice steps. The brick pool carries it to the
     * shader, which weighs each tap by whether its probe sees the pixel.
     *
     * Empty when the bake did not record it; the pool then writes every direction open.
     */
    std::vector<uint> visibility;

    uint CoefficientCount() const { return (uint) quality; }

    size_t ProbeCount() const { return (size_t) resolution.x * resolution.y * resolution.z; }

    /**
     * Bytes the coefficients, the masks and the visibility occupy, dense grid included.
     */
    size_t AllocatedBytes() const
    {
      return coefficients.size() * sizeof(float) + valid.size() + blocked.size() + surface.size() +
             visibility.size() * sizeof(uint);
    }

    /**
     * Probes the mask marks as traced.
     *
     * A volume that carries no mask marks every probe traced, which is what a caller that never
     * ran a sparse bake means.
     */
    size_t TracedCount() const
    {
      if (valid.size() != ProbeCount())
      {
        return ProbeCount();
      }

      size_t traced = 0;
      for (uint8 entry : valid)
      {
        if (entry)
        {
          ++traced;
        }
      }

      return traced;
    }
  };

  /** How a fill went: probes it could place, and why the rest stayed zero. */
  struct TK_API ProbeVolumeFill
  {
    /** Probes that took the coefficients of a traced neighbour. */
    uint filled     = 0;
    /** Probes left at zero because the shortest way to a traced probe crosses geometry. */
    uint blocked    = 0;
    /** Probes left at zero because the grid holds no traced probe at all. */
    uint unfillable = 0;
  };

  /** Marks a probe that has no traced probe to copy from. */
  constexpr uint NoTracedProbe = (uint) -1;

  /**
   * Nearest traced probe for every probe of the grid, in one breadth first walk out of the traced
   * set, `NoTracedProbe` where geometry splits the grid away from all of them.
   *
   * A traced probe maps to itself. The walk takes six steps out of every probe, so the distance is
   * the grid's own Manhattan distance and the first probe to reach a cell wins - which makes the map
   * deterministic across bakes of the same scene.
   *
   * This replaced a per probe search that expanded shell by shell around each filled probe: on a
   * `lightroom` bake at 0.1 m spacing, 193254 filled probes cost 7.5 seconds of the 8.8 the whole
   * bake took, while the path traced part was 1.3. One walk over the grid instead of 386k searches
   * is what makes a fine spaced bake finish in a fraction of a second.
   */
  TK_API void BuildNearestTracedMap(const ProbeVolumeData& data, std::vector<uint>& nearest);

  /**
   * Copies the coefficients of the nearest traced probe into every probe the mask marks as filled.
   *
   * The interpolation across a filled probe must not pull a surface towards a hole, so a copy is
   * the answer - but only when the value can travel. A probe the `blocked` mask marks as walled off
   * from every traced neighbour keeps its zeros: copying the sky-lit air from the far side of a
   * face is what made a wall glow from the inside out.
   *
   * A filled probe keeps its zero in the mask, which makes the pass idempotent: the bake runs it
   * once before packing the brick pool, and running it again changes nothing. Every probe is an
   * independent copy of a traced one, so the grid this produces does not depend on the order the
   * probes are visited in.
   *
   * @param data Grid to fill in place. Its coefficients and mask have to be dense and consistent;
   *             a volume that does not match those is left untouched.
   * @param nearest A map already built by BuildNearestTracedMap, so a caller that needs it for its
   *                own reasons does not pay for the walk twice. Null builds one here.
   * @return How many probes were filled and how many were left zero, by reason.
   */
  TK_API ProbeVolumeFill FillUntracedProbes(ProbeVolumeData& data, const std::vector<uint>* nearest = nullptr);

} // namespace ToolKit
