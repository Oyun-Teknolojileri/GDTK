/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file SDLMouseLock.h SDL implementation of the engine's mouse lock, shared by the applications that
 * own an SDL window. Register it with InputManager::SetPlatformLockFn.
 */

#include "InputManager.h"
#include "Logger.h"
#include "SDL.h"
#include "ToolKit.h"

#include <functional>

namespace ToolKit
{

  /**
   * Holds the mouse inside a viewport's rectangle of an SDL window.
   *
   * Confined clips the visible cursor to the rectangle. Locked also hides the cursor and turns on SDL's
   * relative mouse mode, so the mouse keeps reporting motion while it is held.
   */
  class SDLMouseLock
  {
   public:
    /**
     * Returns the SDL window that shows the viewport, and the viewport's rectangle in that window's
     * coordinates. Returns null if the viewport is not on any window right now.
     */
    using ResolveFn = std::function<SDL_Window*(Viewport* viewport, SDL_Rect* rect)>;

    explicit SDLMouseLock(ResolveFn resolveFn) : m_resolveFn(resolveFn) {}

    ~SDLMouseLock() { Release(); }

    SDLMouseLock(const SDLMouseLock&)            = delete;
    SDLMouseLock& operator=(const SDLMouseLock&) = delete;

    /**
     * Returns true for the events that belong to the viewport holding the mouse, which the application must
     * keep away from its own UI (an editor around the viewport, for instance). Releases (key up, button up)
     * are never claimed, so nothing the UI saw going down stays stuck once the lock is gone.
     */
    static bool IsLockedViewportInput(const SDL_Event& e)
    {
      if (!GetInputManager()->IsInputCapturedByViewport())
      {
        return false;
      }

      switch (e.type)
      {
        case SDL_MOUSEMOTION:
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEWHEEL:
        case SDL_KEYDOWN:
        case SDL_TEXTINPUT:
        case SDL_TEXTEDITING:
          return true;
        default:
          return false;
      }
    }

    /** InputManager::PlatformLockFn. Cheap when nothing changed since the last call. */
    bool Apply(MouseLockMode mode, Viewport* viewport)
    {
      if (mode == MouseLockMode::Free || viewport == nullptr)
      {
        Release();
        return true;
      }

      SDL_Rect rect      = {0, 0, 0, 0};
      SDL_Window* window = m_resolveFn ? m_resolveFn(viewport, &rect) : nullptr;
      if (window == nullptr || rect.w <= 0 || rect.h <= 0)
      {
        Release();
        return false;
      }

      const Uint32 windowId = SDL_GetWindowID(window);
      if (windowId != m_windowId)
      {
        // The viewport moved to another window, the old one gives the mouse back.
        Release();
      }

      const bool newWindow = m_windowId == 0;
      if (newWindow || !SDL_RectEquals(&rect, &m_rect))
      {
        if (SDL_SetWindowMouseRect(window, &rect) != 0)
        {
          TK_WRN("The mouse could not be confined to the viewport: %s", SDL_GetError());
        }
        m_rect = rect;
      }

      if (newWindow)
      {
        m_windowId          = windowId;

        // Relative mode and the grab belong to the window that has the keyboard focus. When the
        // application is focused, but on another of its windows, the viewport's window takes it.
        SDL_Window* focused = SDL_GetKeyboardFocus();
        if (focused != nullptr && focused != window)
        {
          SDL_RaiseWindow(window);
        }

        SDL_SetWindowMouseGrab(window, SDL_TRUE);
      }

      const bool relative = mode == MouseLockMode::Locked;
      if (relative != m_relative)
      {
        if (relative)
        {
          // The pointer may be anywhere, on the play button for instance. The lock starts in the
          // middle of the viewport, so the confinement does not have to drag it in.
          SDL_WarpMouseInWindow(window, rect.x + rect.w / 2, rect.y + rect.h / 2);

          if (SDL_SetRelativeMouseMode(SDL_TRUE) != 0)
          {
            TK_WRN("Relative mouse mode could not be enabled: %s", SDL_GetError());
            Release();
            return false;
          }

          // Throw away the motion collected while the mode changed, it is not the player's.
          SDL_GetRelativeMouseState(nullptr, nullptr);
        }
        else
        {
          SDL_SetRelativeMouseMode(SDL_FALSE);
          SDL_ShowCursor(SDL_ENABLE);
        }

        m_relative = relative;
      }

      return true;
    }

    /** Gives the mouse back to the desktop. */
    void Release()
    {
      if (m_relative)
      {
        SDL_SetRelativeMouseMode(SDL_FALSE);
        SDL_ShowCursor(SDL_ENABLE);
        m_relative = false;
      }

      // Looked up by id: the window may be gone already, an ImGui platform window for instance.
      if (SDL_Window* window = m_windowId != 0 ? SDL_GetWindowFromID(m_windowId) : nullptr)
      {
        SDL_SetWindowMouseRect(window, nullptr);
        SDL_SetWindowMouseGrab(window, SDL_FALSE);
      }

      m_windowId = 0;
      m_rect     = {0, 0, 0, 0};
    }

   private:
    ResolveFn m_resolveFn;
    Uint32 m_windowId = 0;
    SDL_Rect m_rect   = {0, 0, 0, 0};
    bool m_relative   = false;
  };

} // namespace ToolKit
