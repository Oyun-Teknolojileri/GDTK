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

#include <StatsSampler.h>

namespace ToolKit
{
  struct ProfilerNode;

  namespace Editor
  {

    /**
     * Shows what a frame costs: a summary row, the stat counters, a per pass cpu / gpu table and the
     * cpu scope tree. Every number is averaged over a short window so it can be read, and Pause freezes it.
     * The numbers come from StatsSampler, which a game panel reads too.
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
      void ShowToolbar();
      void ShowSummary();
      void ShowOverviewTab();
      void ShowPassesTab();
      void ShowScopesTab();
      void ShowScopeNode(const ProfilerNode* node);

     private:
      StatsSampler m_sampler;
      bool m_gpuPassTiming       = false;
      bool m_gpuPassTimingActive = false;
    };

  } // namespace Editor
} // namespace ToolKit
