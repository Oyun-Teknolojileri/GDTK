/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file InputManager.h Header for InputManager, the engine side of mouse locking.
 */

#include "Types.h"

namespace ToolKit
{

  /** How the mouse is held by a viewport. */
  enum class MouseLockMode
  {
    /** The mouse is not held, it moves freely over the desktop. */
    Free,
    /** The cursor stays visible but can not leave the viewport. */
    Confined,
    /**
     * The cursor is hidden and held inside the viewport, the mouse only reports relative
     * motion. This is the mode for a mouse driven camera.
     */
    Locked
  };

  /**
   * Holds the mouse lock state of the engine.
   *
   * A game asks for the mouse with SetMouseLock and gives it back with ReleaseMouseLock. The engine
   * does not know the operating system window, so the application that owns the window (the editor or
   * the game's own main) applies the request to the platform through the function it registers with
   * SetPlatformLockFn. While a lock is held the viewport owns the input: the application keeps it away
   * from anything else it shows, such as the editor UI around the viewport.
   *
   * The application can take the lock back at any time (focus lost, play paused or stopped), so a game
   * reads GetMouseLock every frame instead of keeping its own copy of the state.
   */
  class TK_API InputManager
  {
   public:
    /**
     * Applies a lock to the platform. Called with Free to release. The viewport is null when the mode is
     * Free. Returns false when the platform could not apply the lock.
     */
    using PlatformLockFn = std::function<bool(MouseLockMode mode, Viewport* viewport)>;

    InputManager();
    ~InputManager();

    /** Releases the lock and drops the platform function. */
    void Uninit();

    /** Sets the function that applies the lock to the platform. Set by the application that owns the window. */
    void SetPlatformLockFn(PlatformLockFn lockFn);

    /**
     * Holds the mouse in the given viewport.
     * @param mode is the lock to apply. Free releases the lock.
     * @param viewport is the viewport that holds the mouse. Required unless mode is Free.
     * @return True if the lock is applied. False if there is no viewport, no platform to apply it to
     * or the platform refused it; the lock is Free afterwards.
     */
    bool SetMouseLock(MouseLockMode mode, const ViewportPtr& viewport);

    /** Gives the mouse back to the desktop. Also forgets a lock kept by SuspendMouseLock. */
    void ReleaseMouseLock();

    /**
     * Gives the mouse back to the desktop, but keeps the lock to apply it again with ResumeMouseLock. Used
     * while the game is paused. Does nothing when the mouse is free.
     */
    void SuspendMouseLock();

    /**
     * Applies the lock kept by SuspendMouseLock again. Does nothing if there is none, or if its viewport is
     * gone.
     */
    void ResumeMouseLock();

    /** Returns the viewport of the lock kept by SuspendMouseLock, null if there is none. */
    ViewportPtr GetSuspendedMouseLockViewport() const;

    /** Returns the current lock. */
    MouseLockMode GetMouseLock() const;

    /** Returns the viewport that holds the mouse, null if the mouse is free. */
    ViewportPtr GetMouseLockViewport() const;

    /**
     * Returns true while a viewport holds the mouse. The application gives its input to that viewport
     * alone in the meantime.
     */
    bool IsInputCapturedByViewport() const;

    /**
     * Applies the lock again, so it follows a viewport that moved or resized. The platform function is
     * expected to skip the work when nothing changed. Releases the lock if its viewport is gone.
     */
    void Update();

   private:
    PlatformLockFn m_platformLockFn;
    MouseLockMode m_mode = MouseLockMode::Free;
    std::weak_ptr<Viewport> m_viewport;

    /** The lock SuspendMouseLock gave back, to apply again on ResumeMouseLock. */
    MouseLockMode m_suspendedMode = MouseLockMode::Free;
    std::weak_ptr<Viewport> m_suspendedViewport;
  };

} // namespace ToolKit
