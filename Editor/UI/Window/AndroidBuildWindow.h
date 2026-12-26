/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "PublishManager.h"
#include "Window.h"

namespace ToolKit
{
  namespace Editor
  {

    class TK_EDITOR_API AndroidBuildWindow : public Window
    {
     public:
      TKDeclareClass(AndroidBuildWindow, Window);

      AndroidBuildWindow();

      void Show() override;
      void OpenBuildWindow(PublishConfig publishType);

     private:
      /** Takes the settings of the project for editing. */
      void LoadSettings();

      /** Gives the edited settings to the project and writes its Editor.settings. */
      void SaveSettings();

      /** Sets the icon being edited, empty for the engine's. */
      void SetIcon(const String& icon);

     public:
      /** Settings being edited. The project gets them with Save or Build. */
      AndroidPublishSettings m_settings;
      PublishConfig m_publishType = PublishConfig::Develop;

     private:
      /** Full path of the picked icon for the drop zone, empty if none is picked. */
      String m_iconFile;

      /** The engine's icon, what the drop zone shows when none is picked. */
      TexturePtr m_defaultIcon = nullptr;
    };

  } // namespace Editor
} // namespace ToolKit