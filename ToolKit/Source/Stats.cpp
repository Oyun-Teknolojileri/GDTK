/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Stats.h"

#include "IGraphicsBackend.h"
#include "RenderSystem.h"
#include "TKAssert.h"
#include "ToolKit.h"
#include "Util.h"

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    constexpr uint64 BytesPerKB = 1024;
    constexpr uint64 BytesPerMB = 1024 * 1024;

    /** Frames the per frame render time is averaged over. */
    constexpr uint RenderTimeAvgFrames = 100;

    /**
     * Samples a reported pass gpu time averages over.
     *
     * A single timestamp pair is noisy - the gpu answers a frame or more late, and the frame it lands
     * on can be longer or shorter than its neighbours - so a pass read once per frame jitters by a few
     * tenths of a millisecond. Thirty frames is half a second at sixty: long enough to read a number
     * off it, short enough to still follow a real change.
     */
    constexpr uint PassGpuWindow     = 30;

    /** A scope that has not answered for this long is not part of the frame any more. */
    constexpr double PassGpuMaxAgeMs = 2000.0;

    /**
     * One scope's gpu time and when it was last reported.
     *
     * The age is what lets a scope leave the table: a pass that ran once at load - the env map
     * generation, a cube map bake - would otherwise keep its startup cost in a steady state table
     * and skew every percentage in it, and nothing would ever remove the name.
     */
    struct PassGpuEntry
    {
      /** The last PassGpuWindow samples, oldest overwritten first. */
      float samples[PassGpuWindow] = {};
      uint count                   = 0;
      uint next                    = 0;

      /** Average of the samples above, which is what a reader gets. */
      float ms                     = 0.0f;
      double reportedAt            = 0.0;
    };

    /** A per frame counter with its value in the previous frame. */
    struct FrameStat
    {
      uint64 current = 0;
      uint64 prev    = 0;
    };
  } // namespace

  // TKStats
  //////////////////////////////////////////

  /** Storage behind the Stats API. Plain data, no engine objects, so it may die with Main. */
  class TKStats
  {
   public:
    FrameStat m_frameStats[(int) FrameStatType::Count];
    uint64 m_totalVRAMUsageInBytes  = 0;

    float m_elapsedGpuRenderTime    = 0.0f;
    float m_elapsedGpuRenderTimeAvg = 0.0f;
    float m_elapsedCpuRenderTime    = 0.0f;
    float m_elapsedCpuRenderTimeAvg = 0.0f;

    std::unordered_map<String, PassGpuEntry> m_passGpuTimes;
  };

  TKStats* CreateTKStats() { return new TKStats(); }

  void DestroyTKStats(TKStats* stats) { delete stats; }

  namespace Stats
  {
    // Switch
    //////////////////////////////////////////

    void SetStatsEnabled(bool enabled)
    {
      if (Main* main = Main::GetInstance_noexcep())
      {
        main->m_diagnostics.statsRequested = enabled;
      }
    }

    bool IsStatsEnabled()
    {
      const Main* main = Main::GetInstance_noexcep();
      return main != nullptr && main->m_diagnostics.statsRequested;
    }

    void BeginStatsFrame()
    {
      Main* main = Main::GetInstance_noexcep();
      if (main == nullptr)
      {
        return;
      }

      main->m_diagnostics.statsActive = main->m_diagnostics.statsRequested;

      // Swapped even while off, so a counter reads zero instead of the last frame before the switch.
      if (TKStats* stats = main->m_tkStats)
      {
        for (FrameStat& stat : stats->m_frameStats)
        {
          stat.prev    = stat.current;
          stat.current = 0;
        }
      }
    }

    // Per Frame Counters
    //////////////////////////////////////////

    void AddStatImp(FrameStatType type, uint64 amount)
    {
      if (TKStats* stats = GetTKStats())
      {
        stats->m_frameStats[(int) type].current += amount;
      }
    }

    uint64 GetStatPrev(FrameStatType type)
    {
      if (TKStats* stats = GetTKStats())
      {
        return stats->m_frameStats[(int) type].prev;
      }

      return 0;
    }

    // Gpu Debug Groups
    //////////////////////////////////////////

    void BeginGpuScopeImp(StringView name)
    {
      if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
      {
        backend->PushDebugGroup(name);
      }
    }

    void EndGpuScopeImp()
    {
      if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
      {
        backend->PopDebugGroup();
      }
    }

    // Pass Gpu Timing
    //////////////////////////////////////////

    bool EnablePassGpuTiming(bool enable)
    {
      RenderSystem* renderSystem = GetRenderSystem_noexcep();
      if (IGraphicsBackend* backend = renderSystem != nullptr ? renderSystem->GetBackend() : nullptr)
      {
        return backend->SetGpuScopeTiming(enable);
      }

      return false;
    }

    std::unordered_map<String, float> GetPassGpuTimes()
    {
      std::unordered_map<String, float> fresh;

      TKStats* stats = GetTKStats();
      if (stats == nullptr)
      {
        return fresh;
      }

      const double now = GetElapsedMilliSeconds();
      auto& times      = stats->m_passGpuTimes;
      for (auto it = times.begin(); it != times.end();)
      {
        if (now - it->second.reportedAt > PassGpuMaxAgeMs)
        {
          it = times.erase(it);
          continue;
        }

        fresh[it->first] = it->second.ms;
        ++it;
      }

      return fresh;
    }

    void SetPassGpuMs(StringView name, float ms)
    {
      TKStats* stats = GetTKStats();
      if (stats == nullptr)
      {
        return;
      }

      PassGpuEntry& entry       = stats->m_passGpuTimes[String(name)];

      entry.samples[entry.next] = ms;
      entry.next                = (entry.next + 1) % PassGpuWindow;
      entry.count               = glm::min(entry.count + 1, PassGpuWindow);

      float sum                 = 0.0f;
      for (uint i = 0; i < entry.count; ++i)
      {
        sum += entry.samples[i];
      }

      entry.ms         = sum / (float) entry.count;
      entry.reportedAt = GetElapsedMilliSeconds();
    }

    float GetPassGpuMs(StringView name)
    {
      TKStats* stats = GetTKStats();
      if (stats == nullptr)
      {
        return 0.0f;
      }

      auto it = stats->m_passGpuTimes.find(String(name));
      if (it == stats->m_passGpuTimes.end())
      {
        return 0.0f;
      }

      // Same window as the table: a scope that stopped running reads as zero, not as its last value.
      if (GetElapsedMilliSeconds() - it->second.reportedAt > PassGpuMaxAgeMs)
      {
        return 0.0f;
      }

      return it->second.ms;
    }

    // Frame Timing
    //////////////////////////////////////////

    void GetRenderTime(float& cpu, float& gpu)
    {
      cpu = 1.0f;
      gpu = 1.0f;

      if (TKStats* stats = GetTKStats())
      {
        cpu = stats->m_elapsedCpuRenderTime;
        gpu = stats->m_elapsedGpuRenderTime;
      }
    }

    void GetRenderTimeAvg(float& cpu, float& gpu)
    {
      cpu = 1.0f;
      gpu = 1.0f;

      if (TKStats* stats = GetTKStats())
      {
        cpu = stats->m_elapsedCpuRenderTimeAvg;
        gpu = stats->m_elapsedGpuRenderTimeAvg;
      }
    }

    void SetRenderTime(float cpu, float gpu)
    {
      if (TKStats* stats = GetTKStats())
      {
        stats->m_elapsedCpuRenderTime = cpu;
        stats->m_elapsedGpuRenderTime = gpu;
      }
    }

    void SetRenderTimeAvg(float cpu, float gpu)
    {
      if (TKStats* stats = GetTKStats())
      {
        stats->m_elapsedCpuRenderTimeAvg = cpu;
        stats->m_elapsedGpuRenderTimeAvg = gpu;
      }
    }

    // Vram
    //////////////////////////////////////////

    uint64 GetVRAMUsage(MemoryUnit unit)
    {
      TKStats* stats = GetTKStats();
      if (stats == nullptr)
      {
        return 0;
      }

      switch (unit)
      {
      case MemoryUnit::KB:
        return stats->m_totalVRAMUsageInBytes / BytesPerKB;
      case MemoryUnit::MB:
        return stats->m_totalVRAMUsageInBytes / BytesPerMB;
      default:
        return stats->m_totalVRAMUsageInBytes;
      }
    }

    void AddVRAMUsageInBytes(uint64 bytes)
    {
      if (TKStats* stats = GetTKStats())
      {
        stats->m_totalVRAMUsageInBytes += bytes;
      }
    }

    void RemoveVRAMUsageInBytes(uint64 bytes)
    {
      if (TKStats* stats = GetTKStats())
      {
        TK_ASSERT_ONCE(stats->m_totalVRAMUsageInBytes >= bytes);
        stats->m_totalVRAMUsageInBytes -= bytes;
      }
    }

    void ResetVRAMUsage()
    {
      if (TKStats* stats = GetTKStats())
      {
        stats->m_totalVRAMUsageInBytes = 0;
      }
    }

    // Report
    //////////////////////////////////////////

    String GetPerFrameStats()
    {
      if (GetTKStats() == nullptr)
      {
        return "";
      }

      float cpuTime = 0.0f, gpuTime = 0.0f;
      float cpuTimeAvg = 0.0f, gpuTimeAvg = 0.0f;
      GetRenderTime(cpuTime, gpuTime);
      GetRenderTimeAvg(cpuTimeAvg, gpuTimeAvg);

      const UVec2 appWndSize = GetRenderSystem()->GetAppWindowSize();

      String stats;
      char buffer[128];

      if (!IsStatsEnabled())
      {
        stats += "Stats are off: counters, debug groups and gpu frame time are not recorded.\n";
      }

      snprintf(buffer, sizeof(buffer), "Window Resolution: %ux%u\n", appWndSize.x, appWndSize.y);
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Render Time (gpu-ms): %.2f, FPS: %.2f\n", gpuTime, 1000.0f / gpuTime);
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Render Time (gpuAvg-ms): %.2f, FPS: %.2f\n", gpuTimeAvg, 1000.0f / gpuTimeAvg);
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Render Time (cpu-ms): %.2f, FPS: %.2f\n", cpuTime, 1000.0f / cpuTime);
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Render Time (cpuAvg-ms): %.2f, FPS: %.2f\n", cpuTimeAvg, 1000.0f / cpuTimeAvg);
      stats += buffer;

      stats += "----------\n";

      snprintf(buffer, sizeof(buffer), "Total Draw Call: %llu\n", GetStatPrev(FrameStatType::DrawCall));
      stats += buffer;

      // Batched draws and the objects they covered: without the second number the first one only
      // says how many calls were instanced, not whether batching is worth anything.
      snprintf(buffer,
               sizeof(buffer),
               "Instanced Batches: %llu (%llu objects)\n",
               GetStatPrev(FrameStatType::InstancedBatch),
               GetStatPrev(FrameStatType::InstancedObject));
      stats += buffer;

      // Local lights and meshes the depth grid proved hidden and dropped, with the shadow maps the
      // lights would have cost and the draws the meshes would have issued.
      snprintf(buffer,
               sizeof(buffer),
               "Depth Grid Culled Lights: %llu (Meshes: %llu)\n",
               GetStatPrev(FrameStatType::DepthGridCulledLight),
               GetStatPrev(FrameStatType::DepthGridCulledEntity));
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Total Hardware Render Pass ~ %llu\n", GetStatPrev(FrameStatType::RenderPass));
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Total VRAM Usage ~ %llu MB\n", GetVRAMUsage(MemoryUnit::MB));
      stats += buffer;

      snprintf(buffer,
               sizeof(buffer),
               "Light Cache Invalidation Per Frame: %llu\n",
               GetStatPrev(FrameStatType::LightCacheInvalidation));
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "Camera updates Per Frame: %llu\n", GetStatPrev(FrameStatType::CameraUpdate));
      stats += buffer;

      snprintf(buffer,
               sizeof(buffer),
               "Directional Light & PVM updates Per Frame: %llu\n",
               GetStatPrev(FrameStatType::DirectionalLightUpdate));
      stats += buffer;

      snprintf(buffer, sizeof(buffer), "UBO updates Per Frame: %llu\n", GetStatPrev(FrameStatType::UboUpdates));
      stats += buffer;

      return stats;
    }
  } // namespace Stats

} // namespace ToolKit
