/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ProbeVolume.h"

#include <cstring>

namespace ToolKit
{

  void BuildNearestTracedMap(const ProbeVolumeData& data, std::vector<uint>& nearest)
  {
    const UVec3 resolution  = data.resolution;
    const size_t probeCount = data.ProbeCount();

    nearest.assign(probeCount, NoTracedProbe);
    if (probeCount == 0 || data.valid.size() != probeCount)
    {
      return;
    }

    // Seeds first, in index order, so the walk is deterministic. A queue of probe indices is all
    // the state a six neighbour walk needs.
    std::vector<uint> queue;
    queue.reserve(probeCount);
    for (size_t probe = 0; probe < probeCount; ++probe)
    {
      if (data.valid[probe])
      {
        nearest[probe] = (uint) probe;
        queue.push_back((uint) probe);
      }
    }

    const int strideX = 1;
    const int strideY = (int) resolution.x;
    const int strideZ = (int) (resolution.x * resolution.y);
    const int limitX  = (int) resolution.x;
    const int limitY  = (int) resolution.y;
    const int limitZ  = (int) resolution.z;

    for (size_t head = 0; head < queue.size(); ++head)
    {
      const uint current   = queue[head];
      const uint source    = nearest[current];

      const int x          = (int) (current % resolution.x);
      const int y          = (int) ((current / resolution.x) % resolution.y);
      const int z          = (int) (current / ((size_t) resolution.x * resolution.y));

      // A fixed order over the six faces keeps the tie between two equally near sources stable.
      const int offsets[6] = {x > 0 ? -strideX : 0,
                              x + 1 < limitX ? strideX : 0,
                              y > 0 ? -strideY : 0,
                              y + 1 < limitY ? strideY : 0,
                              z > 0 ? -strideZ : 0,
                              z + 1 < limitZ ? strideZ : 0};

      for (int face = 0; face < 6; ++face)
      {
        if (offsets[face] == 0)
        {
          continue;
        }

        const uint neighbour = (uint) ((int) current + offsets[face]);
        if (nearest[neighbour] != NoTracedProbe)
        {
          continue;
        }

        nearest[neighbour] = source;
        queue.push_back(neighbour);
      }
    }
  }

  ProbeVolumeFill FillUntracedProbes(ProbeVolumeData& data, const std::vector<uint>* nearest)
  {
    ProbeVolumeFill result {};

    const UVec3 resolution  = data.resolution;
    const size_t probeCount = data.ProbeCount();
    const size_t stride     = (size_t) data.CoefficientCount() * 3;

    if (probeCount == 0 || data.valid.size() != probeCount || data.coefficients.size() != probeCount * stride)
    {
      return result;
    }

    // Nothing to copy from. Walking the grid would find nothing for every single probe.
    if (data.TracedCount() == 0)
    {
      result.unfillable = (uint) probeCount;
      return result;
    }

    std::vector<uint> owned;
    if (nearest == nullptr || nearest->size() != probeCount)
    {
      BuildNearestTracedMap(data, owned);
      nearest = &owned;
    }

    const bool walled   = data.blocked.size() == probeCount;
    float* coefficients = data.coefficients.data();

    for (size_t target = 0; target < probeCount; ++target)
    {
      if (data.valid[target])
      {
        continue;
      }

      const uint source = (*nearest)[target];
      if (source == NoTracedProbe)
      {
        ++result.unfillable;
        continue;
      }

      // The bake found geometry between this probe and the neighbour it would copy. A zero is what
      // that probe actually holds; the copy would hand it the light from the other side of a wall.
      if (walled && data.blocked[target])
      {
        ++result.blocked;
        continue;
      }

      std::memcpy(&coefficients[target * stride], &coefficients[(size_t) source * stride], stride * sizeof(float));
      ++result.filled;
    }

    return result;
  }

} // namespace ToolKit
