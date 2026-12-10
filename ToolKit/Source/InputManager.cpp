/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "InputManager.h"

#include "Logger.h"
#include "ToolKit.h"
#include "Viewport.h"

#include "DebugNew.h"

namespace ToolKit
{

  InputManager::InputManager() {}

  InputManager::~InputManager() { Uninit(); }

  void InputManager::Uninit()
  {
    ReleaseMouseLock();
    m_platformLockFn = nullptr;
  }

  void InputManager::SetPlatformLockFn(PlatformLockFn lockFn)
  {
    // A lock held through the old platform has to be given back by it.
    ReleaseMouseLock();
    m_platformLockFn = lockFn;
  }

  bool InputManager::SetMouseLock(MouseLockMode mode, const ViewportPtr& viewport)
  {
    if (mode == MouseLockMode::Free)
    {
      ReleaseMouseLock();
      return true;
    }

    if (viewport == nullptr)
    {
      TK_WRN("Mouse lock needs a viewport to hold the mouse in.");
      ReleaseMouseLock();
      return false;
    }

    if (m_platformLockFn == nullptr)
    {
      TK_WRN("Mouse lock is not supported by this application, the mouse stays free.");
      ReleaseMouseLock();
      return false;
    }

    // Moving the lock to another viewport releases the old one first.
    ViewportPtr current = m_viewport.lock();
    if (current != nullptr && current != viewport)
    {
      ReleaseMouseLock();
    }

    if (!m_platformLockFn(mode, viewport.get()))
    {
      ReleaseMouseLock();
      return false;
    }

    // A lock taken now replaces one waiting for a resume.
    m_suspendedMode = MouseLockMode::Free;
    m_suspendedViewport.reset();

    m_mode     = mode;
    m_viewport = viewport;
    return true;
  }

  void InputManager::ReleaseMouseLock()
  {
    const bool wasLocked = m_mode != MouseLockMode::Free;

    m_suspendedMode      = MouseLockMode::Free;
    m_suspendedViewport.reset();

    m_mode = MouseLockMode::Free;
    m_viewport.reset();

    if (m_platformLockFn != nullptr && wasLocked)
    {
      m_platformLockFn(MouseLockMode::Free, nullptr);
    }
  }

  void InputManager::SuspendMouseLock()
  {
    if (m_mode == MouseLockMode::Free)
    {
      return;
    }

    const MouseLockMode mode         = m_mode;
    std::weak_ptr<Viewport> viewport = m_viewport;

    ReleaseMouseLock();

    m_suspendedMode     = mode;
    m_suspendedViewport = viewport;
  }

  void InputManager::ResumeMouseLock()
  {
    const MouseLockMode mode = m_suspendedMode;
    ViewportPtr viewport     = m_suspendedViewport.lock();

    m_suspendedMode          = MouseLockMode::Free;
    m_suspendedViewport.reset();

    if (mode != MouseLockMode::Free && viewport != nullptr)
    {
      SetMouseLock(mode, viewport);
    }
  }

  ViewportPtr InputManager::GetSuspendedMouseLockViewport() const
  {
    return m_suspendedMode != MouseLockMode::Free ? m_suspendedViewport.lock() : nullptr;
  }

  MouseLockMode InputManager::GetMouseLock() const { return m_mode; }

  ViewportPtr InputManager::GetMouseLockViewport() const { return m_viewport.lock(); }

  bool InputManager::IsInputCapturedByViewport() const { return m_mode != MouseLockMode::Free; }

  void InputManager::Update()
  {
    if (m_mode == MouseLockMode::Free)
    {
      return;
    }

    ViewportPtr viewport = m_viewport.lock();
    if (viewport == nullptr || m_platformLockFn == nullptr)
    {
      ReleaseMouseLock();
      return;
    }

    if (!m_platformLockFn(m_mode, viewport.get()))
    {
      ReleaseMouseLock();
    }
  }

} // namespace ToolKit
