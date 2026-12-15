/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file StatsWindow.h Editor window for the engine's stats and the cpu / gpu profiler.
 */

#include "Window.h"

#include <Stats.h>

#include <unordered_map>
#include <vector>

namespace ToolKit
{
  struct ProfilerNode;

  namespace Editor
  {

    /**
     * Shows what a frame costs: a summary row, the stat counters, a per pass cpu / gpu table and the
     * cpu scope tree. Every number is averaged over a short window (StatsWindow.cpp, RefreshIntervalMs)
     * so it can be read, and Pause freezes it.
     *
     * The window owns the per pass gpu timing switch. Timestamps run only while the window is drawn and
     * the switch is on, so a closed or hidden window costs nothing.
     */
    class TK_EDITOR_API StatsWindow : public Window
    {
     public:
      TKDeclareClass(StatsWindow, Window);

      StatsWindow();
      virtual ~StatsWindow();
      void Show() override;

     private:
      /** Cpu time of one scope over the refresh window, per frame. */
      struct ScopeValue
      {
        float inclusiveMs = 0.0f;
        float exclusiveMs = 0.0f;
        float calls       = 0.0f;
      };

      /** One row of the pass table. A negative time means that side has no measurement. */
      struct PassRow
      {
        String name;
        float cpuMs = -1.0f;
        float gpuMs = -1.0f;
      };

      /** What the window shows, rebuilt once per refresh window. */
      struct Snapshot
      {
        float frameMs                                 = 0.0f;
        int fps                                       = 0;
        float cpuRenderMs                             = 0.0f;
        float gpuRenderMs                             = 0.0f;
        float counters[(int) FrameStatType::Count]   = {};
        uint64 vramMB                                 = 0;
        float profilerFrameMs                         = 0.0f;
        float gpuPassTotalMs                          = 0.0f;
        float cpuPassTotalMs                          = 0.0f;
        std::unordered_map<const ProfilerNode*, ScopeValue> scopes;
        std::vector<PassRow> passes;
      };

      /** Sums of the frames since the last refresh. */
      struct Accumulator
      {
        uint frames                                   = 0;
        float frameMs                                 = 0.0f;
        float cpuRenderMs                             = 0.0f;
        float gpuRenderMs                             = 0.0f;
        float counters[(int) FrameStatType::Count]   = {};
        uint profilerFrames                           = 0;
        float profilerFrameMs                         = 0.0f;
        std::unordered_map<const ProfilerNode*, ScopeValue> scopes;
      };

      void ShowToolbar();
      void ShowSummary();
      void ShowOverviewTab();
      void ShowPassesTab();
      void ShowScopesTab();
      void ShowScopeNode(const ProfilerNode* node);

      /** Adds this frame's values to the accumulator and publishes a snapshot when the window is due. */
      void Sample();
      void SampleScopes(const ProfilerNode* node);
      void Publish();
      void BuildPassRows();
      void CollectPassScopes(const ProfilerNode* node, bool insidePass, std::unordered_map<String, float>& cpu);

      /** Forgets every sample, used after a profiler reset: the node pointers are gone. */
      void ClearSamples();

     private:
      Snapshot m_snapshot;
      Accumulator m_accumulator;
      double m_lastPublishMs     = 0.0;
      uint m_lastProfilerFrame   = 0;
      bool m_paused              = false;
      bool m_gpuPassTiming       = false;
      bool m_gpuPassTimingActive = false;
    };

  } // namespace Editor
} // namespace ToolKit
