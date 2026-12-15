/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file Profiler.h Hierarchical cpu profiler: scopes, their tree and the TK_PROFILE_* macros.
 *
 * Cost model. Every entry point is gated by Profiler::IsProfilerActive(), an inline read of the
 * switch on Main (see DiagnosticSwitches in ToolKit.h). While the profiler is off a scope costs that
 * read and a branch: no call into the
 * engine, no hashing, no cycle counter read, and the macros do not even evaluate their name
 * argument. That last part matters on phones: reading the cycle counter traps into the kernel on
 * some ARM devices, which cost 5 ms of a 60 ms frame on a Mali G71.
 *
 * Switching is deferred. SetProfilerEnabled() records a request and Main::FrameBegin() applies it,
 * so a scope that opened in a frame always closes in the same frame. Without that a switch flipped
 * from inside a scope (the editor's checkbox is drawn inside "Render Editor UI") left the tree
 * pointing at a node that never closed.
 */

#include "ToolKit.h"
#include "Types.h"

namespace ToolKit
{

  // Profiler Tree
  //////////////////////////////////////////

  typedef std::vector<struct ProfilerNode*> ProfilerNodeArray;

  /** What opened a scope. Lets a reader pick the render passes out of the tree. */
  enum class ProfileScopeKind
  {
    Code, //!< TK_PROFILE_SCOPE / TK_PROFILE_FUNCTION or a hand placed scope.
    Pass  //!< A whole render pass, opened by Pass::Execute.
  };

  /**
   * A single node in the profiler tree. The *Prev values are the last finished frame, which is what a
   * reader shows; the others belong to the frame being recorded.
   */
  struct TK_API ProfilerNode
  {
    String name;                                    //!< Name of this scope.
    uint64 nameHash              = 0;               //!< Hash of the name for fast lookups.
    ProfileScopeKind kind        = ProfileScopeKind::Code; //!< What opened the scope.
    uint64 beginCycle            = 0;               //!< Start cycle of current measurement.
    uint64 inclusiveCycles       = 0;               //!< Total cycles including children - current frame.
    uint64 exclusiveCycles       = 0;               //!< Cycles excluding children - current frame.
    uint64 childrenCyclesAtBegin = 0;               //!< Snapshot of children's inclusiveCycles sum at BeginScope.
    uint64 childrenInclusiveSum  = 0;               //!< Running sum of children's inclusiveCycles.
    float inclusiveTimePrev      = 0.0f;            //!< Last frame's inclusive time (ms).
    float exclusiveTimePrev      = 0.0f;            //!< Last frame's exclusive time (ms).
    uint hitCount                = 0;               //!< Times this scope was entered - current frame.
    uint hitCountPrev            = 0;               //!< Times this scope was entered - last frame.
    uint depth                   = 0;               //!< Depth in the tree (0 = root).
    ProfilerNode* parent         = nullptr;         //!< Parent node.
    ProfilerNodeArray children;                     //!< Child nodes.
  };

  /**
   * Owns the scope tree of one engine instance. Created and destroyed by Main, reached through
   * GetTKProfiler(). Not thread safe: scopes are expected on the thread that runs the frame.
   */
  class TK_API TKProfiler
  {
   public:
    TKProfiler();
    ~TKProfiler();

    /** Begin a profiling scope. Call at the start of a code block. */
    void BeginScope(StringView name, ProfileScopeKind kind = ProfileScopeKind::Code);

    /** End the current profiling scope. Call at the end of a code block. */
    void EndScope();

    /** Called at the beginning of each frame to prepare for new measurements. */
    void BeginFrame();

    /** Called at the end of each frame to finalize measurements. */
    void EndFrame();

    /** Reset all profiling data. */
    void Reset();

    /** Get the root nodes of the profile tree. */
    const ProfilerNodeArray& GetRootNodes() const { return m_rootNodes; }

    /** Wall time of the last recorded frame in milliseconds, BeginFrame to EndFrame. */
    float GetFrameTime() const { return m_frameTime; }

    /** Number of frames recorded since the last Reset. A reader can tell a reset by it going down. */
    uint GetFrameCount() const { return m_frameCount; }

   private:
    void DeleteNodeRecursive(ProfilerNode* node);
    void SwapNodeFrameData(ProfilerNode* node);
    void EnsureCalibrated();

   private:
    ProfilerNodeArray m_rootNodes;          //!< Root level nodes.
    ProfilerNode* m_currentNode  = nullptr; //!< Currently active scope.
    float m_frameBeginTime       = 0.0f;    //!< Time when frame began.
    float m_frameTime            = 0.0f;    //!< Last frame's total time.
    uint m_frameCount            = 0;       //!< Number of frames recorded.
    double m_cyclesToMs          = 0.0;     //!< Calibration: cycles to milliseconds.
  };

  // Profiler API
  //////////////////////////////////////////

  namespace Profiler
  {
    /**
     * True while scopes are being recorded in this frame. This is the gate every scope reads inline,
     * a pointer and a flag. False without a Main.
     */
    inline bool IsProfilerActive()
    {
      const Main* main = Main::GetInstance_noexcep();
      return main != nullptr && main->m_diagnostics.profilerActive;
    }

    /** Requests the profiler on or off. Takes effect at the next frame boundary. Needs a Main. */
    TK_API void SetProfilerEnabled(bool enabled);

    /** The requested state, which is what a ui toggle shows. */
    TK_API bool IsProfilerEnabled();

    /** Frame boundary, called by Main::FrameBegin: applies a pending request, then opens the frame. */
    TK_API void BeginProfileFrame();
    TK_API void EndProfileFrame();
    TK_API void ResetProfiler();
    TK_API TKProfiler* GetProfiler();

    /** Out of line halves of the scope calls. Only reached while the profiler is active. */
    TK_API void BeginProfileScopeImp(StringView name, ProfileScopeKind kind = ProfileScopeKind::Code);
    TK_API void EndProfileScopeImp();

    /** Opens a named scope. Free while the profiler is off. Pair with EndProfileScope(). */
    inline void BeginProfileScope(StringView name, ProfileScopeKind kind = ProfileScopeKind::Code)
    {
      if (IsProfilerActive())
      {
        BeginProfileScopeImp(name, kind);
      }
    }

    /** Closes the scope BeginProfileScope() opened. Free while the profiler is off. */
    inline void EndProfileScope()
    {
      if (IsProfilerActive())
      {
        EndProfileScopeImp();
      }
    }
  } // namespace Profiler

  /** RAII scope. Remembers whether it opened, so it closes exactly what it opened. */
  class ProfileScope
  {
   public:
    explicit ProfileScope(StringView name) : m_active(Profiler::IsProfilerActive())
    {
      if (m_active)
      {
        Profiler::BeginProfileScopeImp(name);
      }
    }

    ~ProfileScope()
    {
      if (m_active)
      {
        Profiler::EndProfileScopeImp();
      }
    }

    ProfileScope(const ProfileScope&)            = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;

   private:
    bool m_active = false;
  };

// Convenience macros for profiling.
//
// The name is only evaluated while the profiler is active, so a scope named by a concatenation
// ("Render " + viewport->m_name) does not allocate a string on every call when profiling is off.
// The temporary lives until the end of the declaration, which covers the constructor, the only
// place the name is read.
//
// The two step paste is not decoration: pasting __LINE__ directly onto a token leaves it unexpanded, so every
// scope in a function ended up named _tkProfileScope__LINE__ and a second one in the same function did not
// compile. Going through TK_PROFILE_CONCAT expands the line number first, so scopes can be nested.
#define TK_PROFILE_CONCAT_IMPL(a, b) a##b
#define TK_PROFILE_CONCAT(a, b)      TK_PROFILE_CONCAT_IMPL(a, b)
#define TK_PROFILE_SCOPE(name)                                                                                         \
  ToolKit::ProfileScope TK_PROFILE_CONCAT(_tkProfileScope, __LINE__)(                                                  \
      ToolKit::Profiler::IsProfilerActive() ? ToolKit::StringView(name) : ToolKit::StringView())
#define TK_PROFILE_FUNCTION() TK_PROFILE_SCOPE(__FUNCTION__)

} // namespace ToolKit
