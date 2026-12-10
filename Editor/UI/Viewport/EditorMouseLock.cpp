/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "EditorMouseLock.h"

#include "EditorViewport.h"

#include <Common/SDLMouseLock.h>
#include <InputManager.h>
#include <SDL.h>
#include <imgui/imgui.h>

namespace ToolKit
{
  namespace Editor
  {

    namespace
    {
      /** SDLMouseLock::ResolveFn for an editor viewport. */
      SDL_Window* ResolveViewportWindow(Viewport* viewport, SDL_Rect* rect)
      {
        EditorViewport* editorViewport = dynamic_cast<EditorViewport*>(viewport);
        if (editorViewport == nullptr || !editorViewport->IsVisible())
        {
          return nullptr;
        }

        ImGuiViewport* platformViewport = ImGui::FindViewportByID(editorViewport->m_platformViewportId);
        if (platformViewport == nullptr)
        {
          return nullptr;
        }

        // The SDL2 backend stores the SDL window id as the platform handle.
        SDL_Window* window = SDL_GetWindowFromID((Uint32) (intptr_t) platformViewport->PlatformHandle);
        if (window == nullptr)
        {
          return nullptr;
        }

        // ImGui positions are in desktop coordinates, SDL wants the rectangle relative to the window.
        // Rounded inwards, so the held cursor never sits on the frame around the image.
        const Vec2 min = editorViewport->m_contentAreaLocation - Vec2(platformViewport->Pos);
        const Vec2 max = min + editorViewport->m_wndContentAreaSize;
        rect->x        = (int) glm::ceil(min.x);
        rect->y        = (int) glm::ceil(min.y);
        rect->w        = (int) glm::floor(max.x) - rect->x;
        rect->h        = (int) glm::floor(max.y) - rect->y;

        return window;
      }
    } // namespace

    EditorMouseLock::EditorMouseLock() {}

    EditorMouseLock::~EditorMouseLock() {}

    void EditorMouseLock::Init()
    {
      m_lock                = std::make_unique<SDLMouseLock>(ResolveViewportWindow);

      SDLMouseLock* lockPtr = m_lock.get();
      GetInputManager()->SetPlatformLockFn([lockPtr](MouseLockMode mode, Viewport* viewport) -> bool
                                           { return lockPtr->Apply(mode, viewport); });
    }

    void EditorMouseLock::UnInit()
    {
      // Releases a lock still held through this platform before dropping it.
      GetInputManager()->SetPlatformLockFn(nullptr);
      m_lock = nullptr;
      Update();
    }

    bool EditorMouseLock::ProcessEvent(const SDL_Event& e)
    {
      // Leaving the editor (alt tab, another application) frees the mouse. SDL would lock it again the moment
      // the editor is focused, before the stop button could be clicked. The lock is kept, a click in the
      // viewport brings it back. Moving between the editor's own windows keeps the lock: the keyboard focus is
      // already on the next one by the time this is processed.
      InputManager* inputMan = GetInputManager();
      if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST &&
          SDL_GetKeyboardFocus() == nullptr)
      {
        inputMan->SuspendMouseLock();
      }

      // Esc always frees the mouse in the editor, whatever the game does with the key. The lock is kept: a
      // click in the viewport, and nothing else, brings it back. A click on the toolbar or any other
      // window leaves the mouse free.
      if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE && e.key.repeat == 0)
      {
        inputMan->SuspendMouseLock();
      }

      if (m_playing && e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT &&
          inputMan->GetMouseLock() == MouseLockMode::Free)
      {
        if (ViewportPtr viewport = inputMan->GetSuspendedMouseLockViewport())
        {
          SDL_Rect rect      = {0, 0, 0, 0};
          SDL_Window* window = ResolveViewportWindow(viewport.get(), &rect);
          SDL_Point point    = {e.button.x, e.button.y};
          if (window != nullptr && SDL_GetWindowID(window) == e.button.windowID && SDL_PointInRect(&point, &rect))
          {
            // The click is swallowed below with the rest of the locked viewport's input: it only takes
            // the mouse back, it does not reach the editor UI.
            inputMan->ResumeMouseLock();
          }
        }
      }

      return SDLMouseLock::IsLockedViewportInput(e);
    }

    void EditorMouseLock::OnPlay()
    {
      m_playing = true;
      if (m_lockedOnPause)
      {
        GetInputManager()->ResumeMouseLock();
      }
      m_lockedOnPause = false;
    }

    void EditorMouseLock::OnPause()
    {
      // A lock freed with Esc before the pause stays free on resume, it waits for a click in the viewport.
      InputManager* inputMan = GetInputManager();
      m_playing              = false;
      m_lockedOnPause        = inputMan->GetMouseLock() != MouseLockMode::Free;
      inputMan->SuspendMouseLock();
    }

    void EditorMouseLock::OnStop()
    {
      m_playing       = false;
      m_lockedOnPause = false;
      GetInputManager()->ReleaseMouseLock();
    }

    void EditorMouseLock::Update()
    {
      // The SDL backend polls the mouse on its own each frame and captures it while a button is held; both
      // would hover and click the editor UI behind the hidden cursor and fight the lock for the pointer.
      const bool block = GetInputManager()->IsInputCapturedByViewport();
      if (block == m_uiMouseBlocked)
      {
        return;
      }

      const ImGuiConfigFlags flags = ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
      ImGuiIO& io                  = ImGui::GetIO();
      io.ConfigFlags               = block ? (io.ConfigFlags | flags) : (io.ConfigFlags & ~flags);
      m_uiMouseBlocked             = block;
    }

  } // namespace Editor
} // namespace ToolKit
