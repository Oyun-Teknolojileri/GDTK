/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file StatsSampler.h Averages the stats and the profiler over short windows into a snapshot a panel can show.
 */

#include "Stats.h"
#include "Types.h"

#include <unordered_map>
#include <vector>

namespace ToolKit
{
  struct ProfilerNode;

  /** Cpu time of one profiler scope, per frame, averaged over a sampling window. */
  struct TK_API StatsScopeValue
  {
    float inclusiveMs = 0.0f;
    float exclusiveMs = 0.0f;
    float calls       = 0.0f;
  };

  /** One render pass with its cpu and gpu time per frame. A negative time means that side was not measured. */
  struct TK_API StatsPassRow
  {
    String name;
    float cpuMs = -1.0f;
    float gpuMs = -1.0f;
  };

  /** What a stats panel shows: every value is a per frame average over the last sampling window. */
  struct TK_API StatsSnapshot
  {
    int fps                                     = 0;    //!< Frames drawn in the last second.
    float frameMs                               = 0.0f; //!< Wall time between frames.
    float cpuRenderMs                           = 0.0f; //!< Cpu time of the render paths (needs stats).
    float gpuRenderMs                           = 0.0f; //!< Gpu time of the render paths (needs stats).
    float counters[(int) FrameStatType::Count] = {};   //!< The per frame counters.
    uint64 vramMB                               = 0;    //!< Vram estimate.

    float profilerFrameMs                       = 0.0f; //!< Profiled frame, FrameBegin to FrameEnd.
    std::unordered_map<const ProfilerNode*, StatsScopeValue> scopes; //!< Every scope that ran.

    /** Outermost passes, most expensive first: by gpu when it is measured, by cpu otherwise. */
    std::vector<StatsPassRow> passes;
    float cpuPassTotalMs                        = 0.0f; //!< Sum of the cpu side of passes.
    float gpuPassTotalMs                        = 0.0f; //!< Sum of the gpu side of passes.
    bool gpuPassTiming                          = false; //!< The gpu side of passes was measured.
  };

  /**
   * Samples the stats and the profiler once per frame and publishes a StatsSnapshot every refresh interval, the
   * one source the editor's Statistics window and a game's stats panel read, so both show the same numbers.
   *
   * Passes are the scopes Pass::Execute opens (ProfileScopeKind::Pass) on the cpu side and the debug groups that
   * are not nested in another one on the gpu side. A sub pass is part of its parent on both sides, and a pass that
   * runs in several viewports is summed on both.
   *
   * The sampler does not switch anything on. The owner decides what is measured: Profiler::SetProfilerEnabled,
   * Stats::SetStatsEnabled and Stats::EnablePassGpuTiming, and tells the sampler with SetGpuPassTiming whether the
   * gpu pass times are live.
   */
  class TK_API StatsSampler
  {
   public:
    /**
     * Adds this frame. Call once per frame.
     * @return true when a new snapshot was published by this call.
     */
    bool Sample();

    /** The last published snapshot. */
    const StatsSnapshot& GetSnapshot() const { return m_snapshot; }

    /** How long values are averaged before they are published, in milliseconds. */
    void SetRefreshInterval(double intervalMs) { m_refreshIntervalMs = intervalMs; }

    /** A paused sampler keeps sampling but does not publish, so the snapshot stands still. */
    void SetPaused(bool paused) { m_paused = paused; }

    bool IsPaused() const { return m_paused; }

    /** Whether the gpu pass times are live and belong in the pass rows. */
    void SetGpuPassTiming(bool live) { m_gpuPassTiming = live; }

    /** Drops every sample and the snapshot. Call after Profiler::ResetProfiler: the node pointers are gone. */
    void Clear();

   private:
    struct Accumulator
    {
      uint frames                                 = 0;
      float frameMs                               = 0.0f;
      float cpuRenderMs                           = 0.0f;
      float gpuRenderMs                           = 0.0f;
      float counters[(int) FrameStatType::Count] = {};
      uint profilerFrames                         = 0;
      float profilerFrameMs                       = 0.0f;
      std::unordered_map<const ProfilerNode*, StatsScopeValue> scopes;
    };

    void SampleScopes(const ProfilerNode* node);
    void Publish();
    void BuildPassRows();
    void CollectPassScopes(const ProfilerNode* node, bool insidePass, std::unordered_map<String, float>& cpu);

   private:
    StatsSnapshot m_snapshot;
    Accumulator m_accumulator;
    double m_refreshIntervalMs = 250.0;
    double m_lastPublishMs     = 0.0;
    uint m_lastProfilerFrame   = 0;
    bool m_paused              = false;
    bool m_gpuPassTiming       = false;
  };

} // namespace ToolKit
