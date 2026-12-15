/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "StatsSampler.h"

#include "Profiler.h"
#include "ToolKit.h"
#include "Util.h"

#include <algorithm>

#include "DebugNew.h"

namespace ToolKit
{

  bool StatsSampler::Sample()
  {
    Main* main = Main::GetInstance_noexcep();
    if (main == nullptr)
    {
      return false;
    }

    m_accumulator.frames++;
    m_accumulator.frameMs += main->m_timing.GetDeltaTime();

    float cpu = 0.0f, gpu = 0.0f;
    Stats::GetRenderTime(cpu, gpu);
    m_accumulator.cpuRenderMs += cpu;
    m_accumulator.gpuRenderMs += gpu;

    for (int i = 0; i < (int) FrameStatType::Count; ++i)
    {
      m_accumulator.counters[i] += (float) Stats::GetStatPrev((FrameStatType) i);
    }

    if (TKProfiler* profiler = Profiler::GetProfiler())
    {
      const uint frame = profiler->GetFrameCount();
      if (frame < m_lastProfilerFrame)
      {
        // Reset by someone else: the nodes the samples point at are gone.
        Clear();
      }

      // Only a frame the profiler finished adds a sample; while it is off the count stands still.
      if (frame != m_lastProfilerFrame)
      {
        m_lastProfilerFrame = frame;
        m_accumulator.profilerFrames++;
        m_accumulator.profilerFrameMs += profiler->GetFrameTime();

        for (const ProfilerNode* root : profiler->GetRootNodes())
        {
          SampleScopes(root);
        }
      }
    }

    const double now = GetElapsedMilliSeconds();
    if (m_paused || now - m_lastPublishMs < m_refreshIntervalMs)
    {
      return false;
    }

    Publish();
    m_lastPublishMs = now;
    return true;
  }

  void StatsSampler::Clear()
  {
    m_accumulator       = Accumulator();
    m_snapshot          = StatsSnapshot();
    m_lastProfilerFrame = 0;
  }

  void StatsSampler::SampleScopes(const ProfilerNode* node)
  {
    // A scope that did not run last frame has no children that did.
    if (node->hitCountPrev == 0)
    {
      return;
    }

    StatsScopeValue& value  = m_accumulator.scopes[node];
    value.inclusiveMs      += node->inclusiveTimePrev;
    value.exclusiveMs      += node->exclusiveTimePrev;
    value.calls            += (float) node->hitCountPrev;

    for (const ProfilerNode* child : node->children)
    {
      SampleScopes(child);
    }
  }

  void StatsSampler::Publish()
  {
    StatsSnapshot snapshot;
    if (Main* main = Main::GetInstance_noexcep())
    {
      snapshot.fps = main->m_timing.FramesPerSecond;
    }
    snapshot.vramMB        = Stats::GetVRAMUsage(MemoryUnit::MB);
    snapshot.gpuPassTiming = m_gpuPassTiming;

    const Accumulator& acc = m_accumulator;
    if (acc.frames > 0)
    {
      const float frames   = (float) acc.frames;
      snapshot.frameMs     = acc.frameMs / frames;
      snapshot.cpuRenderMs = acc.cpuRenderMs / frames;
      snapshot.gpuRenderMs = acc.gpuRenderMs / frames;

      for (int i = 0; i < (int) FrameStatType::Count; ++i)
      {
        snapshot.counters[i] = acc.counters[i] / frames;
      }
    }

    if (acc.profilerFrames > 0)
    {
      const float frames       = (float) acc.profilerFrames;
      snapshot.profilerFrameMs = acc.profilerFrameMs / frames;

      for (const auto& entry : acc.scopes)
      {
        StatsScopeValue value;
        value.inclusiveMs            = entry.second.inclusiveMs / frames;
        value.exclusiveMs            = entry.second.exclusiveMs / frames;
        value.calls                  = entry.second.calls / frames;
        snapshot.scopes[entry.first] = value;
      }
    }

    m_snapshot    = std::move(snapshot);
    m_accumulator = Accumulator();

    BuildPassRows();
  }

  void StatsSampler::BuildPassRows()
  {
    std::unordered_map<String, StatsPassRow> rows;

    // Cpu: the outermost pass scopes, summed by name. A sub pass is part of its parent's time.
    std::unordered_map<String, float> cpu;
    if (TKProfiler* profiler = Profiler::GetProfiler())
    {
      for (const ProfilerNode* root : profiler->GetRootNodes())
      {
        CollectPassScopes(root, false, cpu);
      }
    }

    for (const auto& entry : cpu)
    {
      StatsPassRow& row          = rows[entry.first];
      row.name                   = entry.first;
      row.cpuMs                  = entry.second;
      m_snapshot.cpuPassTotalMs += entry.second;
    }

    // Gpu: the debug groups that are not nested in another one, already summed by name per frame.
    if (m_gpuPassTiming)
    {
      for (const auto& entry : Stats::GetPassGpuTimes())
      {
        if (entry.second.nested)
        {
          continue;
        }

        StatsPassRow& row          = rows[entry.first];
        row.name                   = entry.first;
        row.gpuMs                  = entry.second.ms;
        m_snapshot.gpuPassTotalMs += entry.second.ms;
      }
    }

    m_snapshot.passes.clear();
    m_snapshot.passes.reserve(rows.size());
    for (auto& entry : rows)
    {
      m_snapshot.passes.push_back(std::move(entry.second));
    }

    std::sort(m_snapshot.passes.begin(),
              m_snapshot.passes.end(),
              [](const StatsPassRow& a, const StatsPassRow& b)
              {
                if (a.gpuMs != b.gpuMs)
                {
                  return a.gpuMs > b.gpuMs;
                }

                if (a.cpuMs != b.cpuMs)
                {
                  return a.cpuMs > b.cpuMs;
                }

                return a.name < b.name;
              });
  }

  void StatsSampler::CollectPassScopes(const ProfilerNode* node,
                                       bool insidePass,
                                       std::unordered_map<String, float>& cpu)
  {
    const bool isPass = node->kind == ProfileScopeKind::Pass;
    if (isPass && !insidePass)
    {
      auto it = m_snapshot.scopes.find(node);
      if (it != m_snapshot.scopes.end())
      {
        cpu[node->name] += it->second.inclusiveMs;
      }
    }

    for (const ProfilerNode* child : node->children)
    {
      CollectPassScopes(child, insidePass || isPass, cpu);
    }
  }

} // namespace ToolKit
