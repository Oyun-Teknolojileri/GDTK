/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file Stats.h Engine statistics: per frame counters, gpu debug groups, frame and pass timings, vram.
 *
 * The cpu scope profiler is a separate system, see Profiler.h.
 *
 * Cost model. The per frame work - counters, gpu debug groups and the frame's gpu timer query - is
 * gated by Stats::IsStatsActive(), an inline read of the switch on Main (see DiagnosticSwitches in
 * ToolKit.h). While stats are off a counter or a debug group costs that read and a branch: no call
 * into the engine and no driver call. Debug
 * groups are what frame debuggers (RenderDoc, Arm Frame Advisor) show as the pass list, so a host
 * that captures frames keeps stats on.
 *
 * Vram accounting is not gated: it runs when a resource is created or destroyed, not per frame, and
 * the add / remove pairs have to stay balanced across a switch.
 *
 * Switching is deferred like the profiler's: SetStatsEnabled() records a request and
 * Main::FrameBegin() applies it, so a debug group pushed in a frame is always popped in that frame.
 */

#include "ToolKit.h"
#include "Types.h"

#include <unordered_map>

namespace ToolKit
{

  /** Defined by the engine revisions that count instanced batches, so a host that is also built
   *  against an older revision can tell at compile time instead of pinning the numbers to zero. */
#define TK_HAS_INSTANCED_BATCH_STATS 1

  /** Indices for per frame stat counters. */
  enum class FrameStatType
  {
    LightCacheInvalidation,
    UboUpdates,
    CameraUpdate,
    DirectionalLightUpdate,
    DrawCall,
    /** Draws that were submitted instanced, one call for many objects. */
    InstancedBatch,
    /** Objects covered by those instanced draws. */
    InstancedObject,
    /** Local lights the depth grid dropped this frame, with their shadow maps. */
    DepthGridCulledLight,
    /** Meshes the depth grid dropped this frame, which cost neither a draw nor a batch slot. */
    DepthGridCulledEntity,
    /** Casters the depth grid kept out of the shadow maps, because nothing in the picture shows their shadow. */
    DepthGridCulledShadowCaster,
    RenderPass,
    Count
  };

  enum class MemoryUnit
  {
    Byte,
    KB,
    MB
  };

  /** Storage behind the Stats API, owned by Main. Opaque, defined in Stats.cpp. */
  class TKStats;

  TK_API TKStats* CreateTKStats();
  TK_API void DestroyTKStats(TKStats* stats);

  namespace Stats
  {
    // Switch
    //////////////////////////////////////////

    /**
     * True while this frame records stats. This is the gate every per frame entry point reads inline,
     * a pointer and a flag. False without a Main.
     */
    inline bool IsStatsActive()
    {
      const Main* main = Main::GetInstance_noexcep();
      return main != nullptr && main->m_diagnostics.statsActive;
    }

    /**
     * Render time reported when there is no measurement: no Main, or a driver without timer queries or with
     * no answer yet. It is a floor rather than zero so a frame rate derived from it stays finite.
     */
    constexpr float NoRenderTimeMs = 1.0f;

    /** Requests stats on or off. Takes effect at the next frame boundary. Needs a Main. */
    TK_API void SetStatsEnabled(bool enabled);

    /** The requested state, which is what a ui toggle shows. */
    TK_API bool IsStatsEnabled();

    /** Frame boundary, called by Main::FrameBegin: applies a pending switch and swaps the counters. */
    TK_API void BeginStatsFrame();

    // Per Frame Counters
    //////////////////////////////////////////

    /** Out of line halves of the counter calls. Only reached while stats are active. */
    TK_API void AddStatImp(FrameStatType type, uint64 amount);

    inline void AddStat(FrameStatType type, uint64 amount)
    {
      if (IsStatsActive())
      {
        AddStatImp(type, amount);
      }
    }

    inline void IncrementStat(FrameStatType type) { AddStat(type, 1); }

    /** The counter's value in the previous frame. */
    TK_API uint64 GetStatPrev(FrameStatType type);

    // Gpu Debug Groups
    //////////////////////////////////////////

    /** Out of line halves of the debug group calls. Only reached while stats are active. */
    TK_API void BeginGpuScopeImp(StringView name);
    TK_API void EndGpuScopeImp();

    /** Opens a gpu debug group, timed when pass gpu timing is on. Pair with EndGpuScope(). */
    inline void BeginGpuScope(StringView name)
    {
      if (IsStatsActive())
      {
        BeginGpuScopeImp(name);
      }
    }

    inline void EndGpuScope()
    {
      if (IsStatsActive())
      {
        EndGpuScopeImp();
      }
    }

    // Pass Gpu Timing
    //////////////////////////////////////////

    /**
     * Turns per pass gpu timing on or off. Off by default: every gpu debug group then brackets itself
     * with two timestamp queries, which is cheap but is still a measurement. Rides on the debug groups,
     * so it measures nothing while stats are off. Returns false when the backend has no timestamp
     * queries.
     */
    TK_API bool EnablePassGpuTiming(bool enable);

    /** Gpu time of one debug group name, as GetPassGpuTimes() reports it. */
    struct PassGpuTime
    {
      /** Milliseconds per frame, summed over every instance of the name in a frame, averaged over frames. */
      float ms    = 0.0f;
      /** Ran inside another timed group, so its time is already counted in that group. */
      bool nested = false;
    };

    /**
     * Every debug group that has answered recently. The groups that are not nested add up to the gpu
     * frame, minus clears, tile stores and present, which run outside any group.
     */
    TK_API std::unordered_map<String, PassGpuTime> GetPassGpuTimes();

    /**
     * Called by the backend when a group's timestamps arrive. frame is the backend's frame index: the
     * calls of one frame are summed, so a pass that runs once per viewport reports its frame cost.
     */
    TK_API void SetPassGpuMs(StringView name, float ms, bool nested, uint frame);

    /** Gpu time of one scope in milliseconds. A scope that has not answered yet reads as zero. */
    TK_API float GetPassGpuMs(StringView name);

    // Frame Timing
    //////////////////////////////////////////

    TK_API void GetRenderTime(float& cpu, float& gpu);
    TK_API void GetRenderTimeAvg(float& cpu, float& gpu);
    TK_API void SetRenderTime(float cpu, float gpu);
    TK_API void SetRenderTimeAvg(float cpu, float gpu);

    // Vram (not gated)
    //////////////////////////////////////////

    TK_API uint64 GetVRAMUsage(MemoryUnit unit);
    TK_API void AddVRAMUsageInBytes(uint64 bytes);
    TK_API void RemoveVRAMUsageInBytes(uint64 bytes);
    TK_API void ResetVRAMUsage();

  } // namespace Stats

} // namespace ToolKit
