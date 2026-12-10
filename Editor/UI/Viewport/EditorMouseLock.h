/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file EditorMouseLock.h Header for EditorMouseLock, the editor's side of the engine mouse lock.
 */

#include "EditorTypes.h"

#include <memory>

union SDL_Event;

namespace ToolKit
{
  class SDLMouseLock;

  namespace Editor
  {

    /**
     * Lets a game in play mode lock the mouse to its viewport through the InputManager.
     *
     * Finds the OS window the viewport is on (docked into the main window or floating in an ImGui platform
     * window), keeps the editor UI off the input while the lock is held and gives the mouse back when the
     * editor loses the focus.
     */
    class TK_EDITOR_API EditorMouseLock
    {
     public:
      EditorMouseLock();
      ~EditorMouseLock();

      /** Registers the lock with the InputManager. */
      void Init();

      /** Gives the mouse back and unregisters the lock. Must run while the engine is alive. */
      void UnInit();

      /**
       * Looks at an SDL event before the editor UI does.
       * @return True if the event belongs to the viewport that holds the mouse; the editor UI must not get it.
       */
      bool ProcessEvent(const SDL_Event& e);

      /** Keeps ImGui off the mouse while a viewport holds it. Call once per frame, before the UI frame begins. */
      void Update();

      /** The game started or resumed. Locks the mouse again if the game held it when it was paused. */
      void OnPlay();

      /** The game paused. Gives the mouse back to the editor, keeps the lock for OnPlay. */
      void OnPause();

      /** The game stopped. Gives the mouse back for good. */
      void OnStop();

     private:
      std::unique_ptr<SDLMouseLock> m_lock;

      /** True while the ImGui mouse flags are set by this class. */
      bool m_uiMouseBlocked = false;

      /** True while the game runs. Only a running game gets the mouse back on a click. */
      bool m_playing        = false;

      /** True if the game held the mouse when it was paused, so resume locks it again. */
      bool m_lockedOnPause  = false;
    };

  } // namespace Editor
} // namespace ToolKit
