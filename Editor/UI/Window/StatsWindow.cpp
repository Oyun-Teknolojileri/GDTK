/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "StatsWindow.h"

#include "App.h"
#include "EditorTypes.h"
#include "EditorViewport.h"

#include <Profiler.h>
#include <RenderSystem.h>
#include <Stats.h>
#include <ToolKit.h>
#include <Util.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ToolKit
{
  namespace Editor
  {

    namespace
    {
      constexpr float DefaultWidth      = 760.0f;
      constexpr float DefaultHeight     = 540.0f;

      /** How long the numbers are averaged before the window shows them. Short enough to follow a change. */
      constexpr double RefreshIntervalMs = 250.0;

      /** Size of the summary values relative to the body text. */
      constexpr float MetricFontScale   = 1.5f;

      constexpr float Percent           = 100.0f;

      /** Shares of the frame from which a scope is drawn as hot, in percent. */
      constexpr float HeatHigh          = 50.0f;
      constexpr float HeatMedium        = 25.0f;
      constexpr float HeatLow           = 10.0f;

      constexpr float TimeColumnWidth   = 72.0f;
      constexpr float ShareColumnWidth  = 110.0f;
      constexpr float CallsColumnWidth  = 64.0f;

      constexpr int MetricBufferSize    = 32;

      ImVec4 HeatColor(float percent)
      {
        if (percent >= HeatHigh)
        {
          return UI::GetColor(EditorColor::ConsoleError);
        }

        if (percent >= HeatMedium)
        {
          return UI::GetColor(EditorColor::ConsoleOrange);
        }

        if (percent >= HeatLow)
        {
          return UI::GetColor(EditorColor::ConsoleWarning);
        }

        return ImGui::GetStyleColorVec4(ImGuiCol_Text);
      }

      /** A counter averaged over frames: whole numbers stay whole, fractions keep one digit. */
      void TextCount(float value)
      {
        if (value == std::floor(value))
        {
          ImGui::Text("%.0f", value);
        }
        else
        {
          ImGui::Text("%.1f", value);
        }
      }

      /** Milliseconds, or a dash for a side that has no measurement. */
      void TextMs(float ms)
      {
        if (ms < 0.0f)
        {
          ImGui::TextDisabled("-");
        }
        else
        {
          ImGui::Text("%.2f", ms);
        }
      }

      /** A share bar with its percentage on it, or a dash. */
      void ShareBar(float part, float total)
      {
        if (part < 0.0f || total <= 0.0f)
        {
          ImGui::TextDisabled("-");
          return;
        }

        const float fraction = glm::clamp(part / total, 0.0f, 1.0f);

        char label[MetricBufferSize];
        snprintf(label, sizeof(label), "%.0f%%", fraction * Percent);
        ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 0.0f), label);
      }

      /** One cell of the summary row: a large value over a small caption. */
      void Metric(const char* value, const char* caption, const char* tooltip, bool dim = false)
      {
        ImGui::BeginGroup();

        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * MetricFontScale);
        if (dim)
        {
          ImGui::TextDisabled("%s", value);
        }
        else
        {
          ImGui::TextUnformatted(value);
        }
        ImGui::PopFont();

        ImGui::TextDisabled("%s", caption);
        ImGui::EndGroup();

        if (tooltip != nullptr)
        {
          UI::AddTooltipToLastItem(tooltip);
        }
      }

      /** A section row of the overview table. */
      void SectionRow(const char* title)
      {
        ImGui::TableNextRow();
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(title);
        ImGui::TableNextColumn();
      }

      /** A counter row of the overview table. Reads as a dash while stats are off. */
      void CounterRow(const char* label, float value, bool statsOn, const char* tooltip)
      {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(label);
        if (tooltip != nullptr)
        {
          UI::AddTooltipToLastItem(tooltip);
        }

        ImGui::TableNextColumn();
        if (statsOn)
        {
          TextCount(value);
        }
        else
        {
          ImGui::TextDisabled("-");
        }
      }

      void Hint(const char* text) { ImGui::TextColored(UI::GetColor(EditorColor::ConsoleMemo), "%s", text); }
    } // namespace

    TKDefineClass(StatsWindow, Window);

    StatsWindow::StatsWindow() { m_name = g_statsView; }

    // Timestamps are only wanted while the window is up.
    StatsWindow::~StatsWindow() { Stats::EnablePassGpuTiming(false); }

    void StatsWindow::Show()
    {
      ImGui::SetNextWindowSize(ImVec2(DefaultWidth, DefaultHeight), ImGuiCond_Once);
      const bool drawn = ImGui::Begin(m_name.c_str(), &m_visible);

      // The window owns the pass timestamps: they run while it is drawn and the switch is on, and stop the
      // frame it is closed or tucked behind another tab. They time the debug groups, so they need stats.
      const bool wantGpuTiming = drawn && m_visible && m_gpuPassTiming && Stats::IsStatsEnabled();
      m_gpuPassTimingActive    = Stats::EnablePassGpuTiming(wantGpuTiming);
      if (wantGpuTiming && !m_gpuPassTimingActive)
      {
        // The backend has no timestamp queries; there is nothing to switch on.
        m_gpuPassTiming = false;
      }

      if (drawn)
      {
        HandleStates();
        Sample();

        ShowToolbar();
        ImGui::Spacing();
        ShowSummary();
        ImGui::Spacing();

        if (ImGui::BeginTabBar("StatsTabs"))
        {
          if (ImGui::BeginTabItem("Overview"))
          {
            ShowOverviewTab();
            ImGui::EndTabItem();
          }

          if (ImGui::BeginTabItem("Passes"))
          {
            ShowPassesTab();
            ImGui::EndTabItem();
          }

          if (ImGui::BeginTabItem("CPU Scopes"))
          {
            ShowScopesTab();
            ImGui::EndTabItem();
          }

          ImGui::EndTabBar();
        }
      }

      ImGui::End();
    }

    void StatsWindow::ShowToolbar()
    {
      bool statsEnabled = Stats::IsStatsEnabled();
      if (ImGui::Checkbox("Stats", &statsEnabled))
      {
        Stats::SetStatsEnabled(statsEnabled);
      }
      UI::AddTooltipToLastItem("Per frame counters, gpu debug groups and the gpu frame time.\n"
                               "Off, they cost a flag test. Frame debuggers need the debug groups.");

      ImGui::SameLine();

      bool profilerEnabled = Profiler::IsProfilerEnabled();
      if (ImGui::Checkbox("CPU Profiler", &profilerEnabled))
      {
        Profiler::SetProfilerEnabled(profilerEnabled);
      }
      UI::AddTooltipToLastItem("Times every profiler scope and every pass on the cpu.\n"
                               "Reading the cycle counter is not free on some phones; off, it costs a flag test.");

      ImGui::SameLine();

      ImGui::BeginDisabled(!statsEnabled);
      ImGui::Checkbox("GPU Pass Timing", &m_gpuPassTiming);
      ImGui::EndDisabled();
      UI::AddTooltipToLastItem("Brackets every pass with two gpu timestamps, only while this window is open.\n"
                               "Needs stats and a backend with timestamp queries. While it runs, the gpu frame\n"
                               "time is the sum of the passes.");

      // Pause and Reset sit on the right edge.
      const ImGuiStyle& style = ImGui::GetStyle();
      const char* pauseLabel  = m_paused ? "Resume" : "Pause";
      const float buttonsW    = ImGui::CalcTextSize("Resume").x + ImGui::CalcTextSize("Reset").x +
                             style.FramePadding.x * 4.0f + style.ItemSpacing.x;

      ImGui::SameLine(glm::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - buttonsW));

      if (ImGui::Button(pauseLabel, ImVec2(ImGui::CalcTextSize("Resume").x + style.FramePadding.x * 2.0f, 0.0f)))
      {
        m_paused = !m_paused;
      }
      UI::AddTooltipToLastItem("Freeze the numbers to read them.");

      ImGui::SameLine();

      if (ImGui::Button("Reset"))
      {
        Profiler::ResetProfiler();
        ClearSamples();
        m_snapshot = Snapshot();
      }
      UI::AddTooltipToLastItem("Drop the profiler tree and every sample.");

      ImGui::Separator();
    }

    void StatsWindow::ShowSummary()
    {
      const bool statsOn = Stats::IsStatsEnabled();
      char value[MetricBufferSize];

      const ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV;
      if (!ImGui::BeginTable("StatsSummary", 6, flags))
      {
        return;
      }

      ImGui::TableNextRow();

      ImGui::TableNextColumn();
      snprintf(value, sizeof(value), "%d", m_snapshot.fps);
      Metric(value, "FPS", "Frames drawn in the last second.");

      ImGui::TableNextColumn();
      snprintf(value, sizeof(value), "%.2f", m_snapshot.frameMs);
      Metric(value, "Frame ms", "Wall time between two frames, including any frame rate cap and vsync wait.");

      ImGui::TableNextColumn();
      if (statsOn)
      {
        snprintf(value, sizeof(value), "%.2f", m_snapshot.cpuRenderMs);
        Metric(value, "CPU render ms", "Cpu time of the render paths: preparing and submitting the frame.");
      }
      else
      {
        Metric("off", "CPU render ms", "Needs stats.", true);
      }

      ImGui::TableNextColumn();
      if (!statsOn)
      {
        Metric("off", "GPU ms", "Needs stats.", true);
      }
      else if (m_gpuPassTimingActive)
      {
        snprintf(value, sizeof(value), "%.2f", m_snapshot.gpuPassTotalMs);
        Metric(value,
               "GPU ms (passes)",
               "Sum of the timed passes. The frame timer is off while pass timing runs;\n"
               "clears, tile stores and present are not inside any pass.");
      }
      else if (m_snapshot.gpuRenderMs <= Stats::NoRenderTimeMs)
      {
        Metric("n/a", "GPU ms", "The driver gave no gpu time: no timer queries, or no answer yet.", true);
      }
      else
      {
        snprintf(value, sizeof(value), "%.2f", m_snapshot.gpuRenderMs);
        Metric(value, "GPU ms", "Gpu time of the render paths, from a timer query.");
      }

      ImGui::TableNextColumn();
      if (statsOn)
      {
        snprintf(value, sizeof(value), "%.0f", m_snapshot.counters[(int) FrameStatType::DrawCall]);
        Metric(value, "Draw calls", "Draw calls per frame. An instanced batch counts once.");
      }
      else
      {
        Metric("off", "Draw calls", "Needs stats.", true);
      }

      ImGui::TableNextColumn();
      snprintf(value, sizeof(value), "%llu", (unsigned long long) m_snapshot.vramMB);
      Metric(value, "VRAM MB", "Estimated from the meshes, textures and render targets the engine created.");

      ImGui::EndTable();
    }

    void StatsWindow::ShowOverviewTab()
    {
      const bool statsOn = Stats::IsStatsEnabled();
      if (!statsOn)
      {
        Hint("Stats are off. Switch them on to count the frame.");
      }

      const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
      if (!ImGui::BeginTable("StatsOverview", 2, flags, ImVec2(0.0f, ImGui::GetContentRegionAvail().y)))
      {
        return;
      }

      ImGui::TableSetupColumn("Stat", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Per frame", ImGuiTableColumnFlags_WidthFixed, ShareColumnWidth);
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableHeadersRow();

      const float* counters = m_snapshot.counters;

      SectionRow("Resolution");
      if (EditorViewportPtr viewport = GetApp()->GetViewport(g_3dViewport))
      {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("3D viewport");
        ImGui::TableNextColumn();
        ImGui::Text("%d x %d", (int) viewport->m_wndContentAreaSize.x, (int) viewport->m_wndContentAreaSize.y);
      }

      if (RenderSystem* renderSystem = GetRenderSystem_noexcep())
      {
        const UVec2 windowSize = renderSystem->GetAppWindowSize();
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("Application window");
        ImGui::TableNextColumn();
        ImGui::Text("%u x %u", windowSize.x, windowSize.y);
      }

      SectionRow("Rendering");
      CounterRow("Draw calls", counters[(int) FrameStatType::DrawCall], statsOn, "An instanced batch counts once.");
      CounterRow("Instanced batches",
                 counters[(int) FrameStatType::InstancedBatch],
                 statsOn,
                 "Draws that covered several objects in one call.");
      CounterRow("Objects in instanced batches",
                 counters[(int) FrameStatType::InstancedObject],
                 statsOn,
                 "Objects the instanced batches above drew. Compare with the batches to see what batching saves.");
      CounterRow("Render targets drawn",
                 counters[(int) FrameStatType::RenderPass],
                 statsOn,
                 "Framebuffers that received at least one draw, roughly the hardware render passes. On a tiled\n"
                 "gpu each one is a load and store of its tiles.");

      SectionRow("Depth grid culling");
      CounterRow("Meshes culled",
                 counters[(int) FrameStatType::DepthGridCulledEntity],
                 statsOn,
                 "Meshes the depth grid proved hidden: neither a draw nor a batch slot.");
      CounterRow("Lights culled",
                 counters[(int) FrameStatType::DepthGridCulledLight],
                 statsOn,
                 "Local lights the depth grid proved hidden, with their shadow maps.");

      SectionRow("Updates");
      CounterRow("Camera", counters[(int) FrameStatType::CameraUpdate], statsOn, "Camera data uploads.");
      CounterRow("Directional light and shadow matrices",
                 counters[(int) FrameStatType::DirectionalLightUpdate],
                 statsOn,
                 "Directional light updates, including the shadow projection matrices.");
      CounterRow("Light cache invalidations",
                 counters[(int) FrameStatType::LightCacheInvalidation],
                 statsOn,
                 "Times the per draw light data had to be rebuilt.");
      CounterRow("Uniform buffer uploads", counters[(int) FrameStatType::UboUpdates], statsOn, nullptr);

      SectionRow("Memory");
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted("VRAM estimate");
      ImGui::TableNextColumn();
      ImGui::Text("%llu MB", (unsigned long long) m_snapshot.vramMB);

      ImGui::EndTable();
    }

    void StatsWindow::ShowPassesTab()
    {
      const bool cpuOn = Profiler::IsProfilerEnabled();
      const bool gpuOn = m_gpuPassTimingActive;

      if (!cpuOn && !gpuOn)
      {
        Hint("Switch on the CPU profiler, GPU pass timing or both to time the passes.");
        return;
      }

      ImGui::Text("CPU passes %.2f ms", m_snapshot.cpuPassTotalMs);
      ImGui::SameLine();
      ImGui::TextDisabled("|");
      ImGui::SameLine();
      if (gpuOn)
      {
        ImGui::Text("GPU passes %.2f ms", m_snapshot.gpuPassTotalMs);
      }
      else
      {
        ImGui::TextDisabled("GPU pass timing off");
      }

      const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                    ImGuiTableFlags_BordersOuterH | ImGuiTableFlags_ScrollY |
                                    ImGuiTableFlags_Resizable;

      const float footerH = ImGui::GetTextLineHeightWithSpacing() * 2.0f;
      if (ImGui::BeginTable("StatsPasses", 5, flags, ImVec2(0.0f, ImGui::GetContentRegionAvail().y - footerH)))
      {
        ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("CPU ms", ImGuiTableColumnFlags_WidthFixed, TimeColumnWidth);
        ImGui::TableSetupColumn("CPU share", ImGuiTableColumnFlags_WidthFixed, ShareColumnWidth);
        ImGui::TableSetupColumn("GPU ms", ImGuiTableColumnFlags_WidthFixed, TimeColumnWidth);
        ImGui::TableSetupColumn("GPU share", ImGuiTableColumnFlags_WidthFixed, ShareColumnWidth);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        for (const PassRow& row : m_snapshot.passes)
        {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(row.name.c_str());

          ImGui::TableNextColumn();
          TextMs(row.cpuMs);
          ImGui::TableNextColumn();
          ShareBar(row.cpuMs, m_snapshot.cpuPassTotalMs);

          ImGui::TableNextColumn();
          TextMs(row.gpuMs);
          ImGui::TableNextColumn();
          ShareBar(row.gpuMs, m_snapshot.gpuPassTotalMs);
        }

        ImGui::EndTable();
      }

      ImGui::TextDisabled("CPU: preparing and submitting the pass. GPU: executing it, sub passes folded in.\n"
                          "A pass that runs in several viewports is summed. Shares are of all passes on that side.");
    }

    void StatsWindow::ShowScopesTab()
    {
      if (!Profiler::IsProfilerEnabled())
      {
        Hint("The CPU profiler is off.");
        return;
      }

      TKProfiler* profiler = Profiler::GetProfiler();
      if (profiler == nullptr || m_snapshot.scopes.empty())
      {
        Hint("No scopes yet. Passes, TK_PROFILE_SCOPE and TK_PROFILE_FUNCTION show up here.");
        return;
      }

      ImGui::Text("Profiled frame %.2f ms", m_snapshot.profilerFrameMs);
      UI::AddTooltipToLastItem("Wall time from Main::FrameBegin to Main::FrameEnd, the base of the shares.");

      const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                    ImGuiTableFlags_BordersOuterH | ImGuiTableFlags_ScrollY |
                                    ImGuiTableFlags_Resizable;

      if (ImGui::BeginTable("StatsScopes", 5, flags, ImVec2(0.0f, ImGui::GetContentRegionAvail().y)))
      {
        ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Total ms", ImGuiTableColumnFlags_WidthFixed, TimeColumnWidth);
        ImGui::TableSetupColumn("Self ms", ImGuiTableColumnFlags_WidthFixed, TimeColumnWidth);
        ImGui::TableSetupColumn("Frame %", ImGuiTableColumnFlags_WidthFixed, TimeColumnWidth);
        ImGui::TableSetupColumn("Calls", ImGuiTableColumnFlags_WidthFixed, CallsColumnWidth);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        for (const ProfilerNode* root : profiler->GetRootNodes())
        {
          ShowScopeNode(root);
        }

        ImGui::EndTable();
      }
    }

    void StatsWindow::ShowScopeNode(const ProfilerNode* node)
    {
      auto it = m_snapshot.scopes.find(node);
      if (it == m_snapshot.scopes.end())
      {
        return;
      }

      const ScopeValue& value = it->second;
      const float share =
          m_snapshot.profilerFrameMs > 0.0f ? value.inclusiveMs / m_snapshot.profilerFrameMs * Percent : 0.0f;

      ImGui::TableNextRow();
      ImGui::TableNextColumn();

      ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_OpenOnArrow;
      if (node->children.empty())
      {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
      }

      if (node->depth == 0)
      {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
      }

      // Passes stand out from the code scopes around them.
      const bool isPass = node->kind == ProfileScopeKind::Pass;
      if (isPass)
      {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(UI::GetColor(EditorColor::ConsoleCommand)));
      }

      const bool open = ImGui::TreeNodeEx((const void*) node, flags, "%s", node->name.c_str());

      if (isPass)
      {
        ImGui::PopStyleColor();
      }

      ImGui::TableNextColumn();
      ImGui::Text("%.2f", value.inclusiveMs);
      ImGui::TableNextColumn();
      ImGui::Text("%.2f", value.exclusiveMs);
      ImGui::TableNextColumn();
      ImGui::TextColored(HeatColor(share), "%.1f", share);
      ImGui::TableNextColumn();
      TextCount(value.calls);

      if (open && !node->children.empty())
      {
        for (const ProfilerNode* child : node->children)
        {
          ShowScopeNode(child);
        }

        ImGui::TreePop();
      }
    }

    void StatsWindow::Sample()
    {
      Main* main = Main::GetInstance();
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
          ClearSamples();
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
      if (!m_paused && now - m_lastPublishMs >= RefreshIntervalMs)
      {
        Publish();
        m_lastPublishMs = now;
      }
    }

    void StatsWindow::SampleScopes(const ProfilerNode* node)
    {
      // A scope that did not run last frame has no children that did.
      if (node->hitCountPrev == 0)
      {
        return;
      }

      ScopeValue& value  = m_accumulator.scopes[node];
      value.inclusiveMs += node->inclusiveTimePrev;
      value.exclusiveMs += node->exclusiveTimePrev;
      value.calls       += (float) node->hitCountPrev;

      for (const ProfilerNode* child : node->children)
      {
        SampleScopes(child);
      }
    }

    void StatsWindow::Publish()
    {
      Snapshot snapshot;
      snapshot.fps    = Main::GetInstance()->m_timing.FramesPerSecond;
      snapshot.vramMB = Stats::GetVRAMUsage(MemoryUnit::MB);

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
          ScopeValue value;
          value.inclusiveMs              = entry.second.inclusiveMs / frames;
          value.exclusiveMs              = entry.second.exclusiveMs / frames;
          value.calls                    = entry.second.calls / frames;
          snapshot.scopes[entry.first]   = value;
        }
      }

      m_snapshot    = std::move(snapshot);
      m_accumulator = Accumulator();

      BuildPassRows();
    }

    void StatsWindow::BuildPassRows()
    {
      std::unordered_map<String, PassRow> rows;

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
        PassRow& row                  = rows[entry.first];
        row.name                      = entry.first;
        row.cpuMs                     = entry.second;
        m_snapshot.cpuPassTotalMs    += entry.second;
      }

      // Gpu: the debug groups that are not nested in another one, already summed by name per frame.
      if (m_gpuPassTimingActive)
      {
        for (const auto& entry : Stats::GetPassGpuTimes())
        {
          if (entry.second.nested)
          {
            continue;
          }

          PassRow& row                = rows[entry.first];
          row.name                    = entry.first;
          row.gpuMs                   = entry.second.ms;
          m_snapshot.gpuPassTotalMs  += entry.second.ms;
        }
      }

      m_snapshot.passes.clear();
      m_snapshot.passes.reserve(rows.size());
      for (auto& entry : rows)
      {
        m_snapshot.passes.push_back(std::move(entry.second));
      }

      // Most expensive first: by gpu when it is measured, by cpu otherwise.
      std::sort(m_snapshot.passes.begin(),
                m_snapshot.passes.end(),
                [](const PassRow& a, const PassRow& b)
                {
                  if (a.gpuMs != b.gpuMs)
                  {
                    return a.gpuMs > b.gpuMs;
                  }

                  return a.cpuMs > b.cpuMs;
                });
    }

    void StatsWindow::CollectPassScopes(const ProfilerNode* node,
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

    void StatsWindow::ClearSamples()
    {
      m_accumulator       = Accumulator();
      m_lastProfilerFrame = 0;
      m_snapshot.scopes.clear();
      m_snapshot.passes.clear();
    }

  } // namespace Editor
} // namespace ToolKit
