/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Profiler.h"

#include "ToolKit.h"
#include "Util.h"

#include <chrono>
#include <functional>
#include <thread>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
  #include <intrin.h>
#endif

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    /**
     * Portable cycle counter: rdtsc on x86/64, CNTVCT on ARM64, steady clock elsewhere. This picks a cpu
     * instruction, not a platform behaviour, so it stays here instead of going through a platform hook.
     */
    inline uint64 ReadCycleCounter()
    {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
      return __rdtsc();
#elif defined(__x86_64__) || defined(__i386__)
      return __builtin_ia32_rdtsc();
#elif defined(__aarch64__)
      uint64 val;
      __asm__ volatile("mrs %0, CNTVCT_EL0" : "=r"(val));
      return val;
#else
      return (uint64) std::chrono::steady_clock::now().time_since_epoch().count();
#endif
    }

    /** Duration the cycle counter is calibrated against, once per run. */
    constexpr int CalibrationSleepMs = 10;
  } // namespace

  // TKProfiler
  //////////////////////////////////////////

  TKProfiler::TKProfiler() {}

  TKProfiler::~TKProfiler() { Reset(); }

  void TKProfiler::BeginScope(StringView name)
  {
    const uint64 nameHash = (uint64) std::hash<StringView> {}(name);

    // Find the node among the current context's children.
    ProfilerNode* node                  = nullptr;
    const ProfilerNodeArray& searchPool = (m_currentNode == nullptr) ? m_rootNodes : m_currentNode->children;

    for (ProfilerNode* child : searchPool)
    {
      if (child->nameHash == nameHash && child->name == name)
      {
        node = child;
        break;
      }
    }

    // First visit: create the node and link it into the tree.
    if (node == nullptr)
    {
      node           = new ProfilerNode();
      node->name     = String(name);
      node->nameHash = nameHash;
      node->depth    = (m_currentNode == nullptr) ? 0 : m_currentNode->depth + 1;
      node->parent   = m_currentNode;

      if (m_currentNode == nullptr)
      {
        m_rootNodes.push_back(node);
      }
      else
      {
        m_currentNode->children.push_back(node);
      }
    }

    // Record the start and snapshot the children's running sum (O(1)).
    node->childrenCyclesAtBegin = node->childrenInclusiveSum;
    node->beginCycle            = ReadCycleCounter();

    m_currentNode               = node;
  }

  void TKProfiler::EndScope()
  {
    if (m_currentNode == nullptr)
    {
      return;
    }

    const uint64 elapsed            = ReadCycleCounter() - m_currentNode->beginCycle;

    m_currentNode->inclusiveCycles += elapsed;
    m_currentNode->hitCount++;

    // Propagate the inclusive delta to the parent's running children sum (O(1)).
    if (m_currentNode->parent != nullptr)
    {
      m_currentNode->parent->childrenInclusiveSum += elapsed;
    }

    // Exclusive time from the running children sum (O(1)).
    const uint64 childrenDelta      = m_currentNode->childrenInclusiveSum - m_currentNode->childrenCyclesAtBegin;
    m_currentNode->exclusiveCycles += elapsed - childrenDelta;

    m_currentNode                   = m_currentNode->parent;
  }

  void TKProfiler::BeginFrame()
  {
    // A frame always starts at the root, even if the previous one left a scope open.
    m_currentNode    = nullptr;
    m_frameBeginTime = GetElapsedMilliSeconds();
  }

  void TKProfiler::EndFrame()
  {
    m_frameTime             = GetElapsedMilliSeconds() - m_frameBeginTime;
    m_accumulatedFrameTime += m_frameTime;
    m_frameCount++;

    // Keep this frame's values for display and clear the counters for the next frame.
    for (ProfilerNode* root : m_rootNodes)
    {
      SwapNodeFrameData(root);
    }
  }

  void TKProfiler::Reset()
  {
    for (ProfilerNode* root : m_rootNodes)
    {
      DeleteNodeRecursive(root);
    }

    m_rootNodes.clear();
    m_currentNode          = nullptr;
    m_frameTime            = 0.0f;
    m_accumulatedFrameTime = 0.0f;
    m_frameCount           = 0;
  }

  void TKProfiler::DeleteNodeRecursive(ProfilerNode* node)
  {
    if (node == nullptr)
    {
      return;
    }

    for (ProfilerNode* child : node->children)
    {
      DeleteNodeRecursive(child);
    }

    delete node;
  }

  void TKProfiler::SwapNodeFrameData(ProfilerNode* node)
  {
    if (node == nullptr)
    {
      return;
    }

    EnsureCalibrated();

    const float inclMs           = static_cast<float>(node->inclusiveCycles * m_cyclesToMs);
    const float exclMs           = static_cast<float>(node->exclusiveCycles * m_cyclesToMs);

    node->accumulatedIncl       += inclMs;
    node->accumulatedExcl       += exclMs;

    node->inclusiveTimePrev      = inclMs;
    node->exclusiveTimePrev      = exclMs;
    node->hitCountPrev           = node->hitCount;

    node->inclusiveCycles        = 0;
    node->exclusiveCycles        = 0;
    node->childrenCyclesAtBegin  = 0;
    node->childrenInclusiveSum   = 0;
    node->hitCount               = 0;

    for (ProfilerNode* child : node->children)
    {
      SwapNodeFrameData(child);
    }
  }

  void TKProfiler::EnsureCalibrated()
  {
    if (m_cyclesToMs > 0.0)
    {
      return;
    }

    // One time calibration: count cycles over a known interval.
    auto t1   = std::chrono::high_resolution_clock::now();
    uint64 c1 = ReadCycleCounter();
    std::this_thread::sleep_for(std::chrono::milliseconds(CalibrationSleepMs));
    uint64 c2 = ReadCycleCounter();
    auto t2   = std::chrono::high_resolution_clock::now();

    double ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    if (c2 > c1)
    {
      m_cyclesToMs = ms / static_cast<double>(c2 - c1);
    }
  }

  // Profiler API
  //////////////////////////////////////////

  namespace Profiler
  {
    void SetProfilerEnabled(bool enabled)
    {
      if (Main* main = Main::GetInstance_noexcep())
      {
        main->m_diagnostics.profilerRequested = enabled;
      }
    }

    bool IsProfilerEnabled()
    {
      const Main* main = Main::GetInstance_noexcep();
      return main != nullptr && main->m_diagnostics.profilerRequested;
    }

    void BeginProfileFrame()
    {
      Main* main = Main::GetInstance_noexcep();
      if (main == nullptr)
      {
        return;
      }

      main->m_diagnostics.profilerActive = main->m_diagnostics.profilerRequested;

      if (main->m_diagnostics.profilerActive && main->m_tkProfiler != nullptr)
      {
        main->m_tkProfiler->BeginFrame();
      }
    }

    void EndProfileFrame()
    {
      if (IsProfilerActive())
      {
        if (TKProfiler* profiler = GetTKProfiler())
        {
          profiler->EndFrame();
        }
      }
    }

    void ResetProfiler()
    {
      if (TKProfiler* profiler = GetTKProfiler())
      {
        profiler->Reset();
      }
    }

    TKProfiler* GetProfiler() { return GetTKProfiler(); }

    void BeginProfileScopeImp(StringView name)
    {
      if (TKProfiler* profiler = GetTKProfiler())
      {
        profiler->BeginScope(name);
      }
    }

    void EndProfileScopeImp()
    {
      if (TKProfiler* profiler = GetTKProfiler())
      {
        profiler->EndScope();
      }
    }
  } // namespace Profiler

} // namespace ToolKit
