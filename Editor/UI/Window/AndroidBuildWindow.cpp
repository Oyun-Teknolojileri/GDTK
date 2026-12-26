/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "AndroidBuildWindow.h"

#include "App.h"
#include "FolderWindow.h"
#include "PublishManager.h"
#include "View.h"

namespace ToolKit::Editor
{
  TKDefineClass(AndroidBuildWindow, Window);

  AndroidBuildWindow::AndroidBuildWindow() { m_name = "Android Build"; }

  void AndroidBuildWindow::Show()
  {
    // Enable the close button and auto-resize flag
    bool isOpen = true;
    if (!ImGui::Begin(m_name.c_str(), &isOpen, ImGuiWindowFlags_AlwaysAutoResize))
    {
      ImGui::End();
      return;
    }

    if (!isOpen)
    {
      RemoveFromUI(); // Handle close button
      ImGui::End();
      return;
    }

    ImGui::InputText("Name", &m_settings.appName);

    View::DropZone(
        EditorImGuiTextureCache::Acquire(m_defaultIcon),
        m_iconFile,
        [this](const DirectoryEntry& entry) -> void
        {
          // The formats the Packer can read an icon from.
          if (entry.m_ext == ".png" || entry.m_ext == ".jpg" || entry.m_ext == ".jpeg")
          {
            SetIcon(PublishManager::MakeIconPath(entry.GetFullPath()));
          }
          else
          {
            GetApp()->SetStatusMsg(g_statusFailed);
            TK_ERR("Failed. A png or a jpg file expected.");
          }
        },
        "Icon");

    if (!m_settings.icon.empty())
    {
      ImGui::SameLine();
      ImGui::PushID("Icon#x");
      if (UI::ImageButtonDecorless(EditorImGuiTextureCache::Acquire(UI::m_closeIcon), Vec2(16.0f, 16.0f)))
      {
        SetIcon("");
      }
      ImGui::PopID();
    }

    ImGui::InputInt("Min SDK", &m_settings.minSdk);
    ImGui::InputInt("Max SDK", &m_settings.maxSdk);

    ImGui::Text("Select Orientation:");

    const char* orientations[] = {"Automatic", "Landscape", "Portrait"};
    ImGui::Combo("##OrientationCombo", (int*) &m_settings.oriantation, orientations, 3);

    ImGui::Text("Select Android ABI:");
    const char* abiOptions[] = {"All", "armeabi-v7a", "arm64-v8a", "x86", "x86_64"};
    ImGui::Combo("##ABICombo", (int*) &m_settings.abi, abiOptions, IM_ARRAYSIZE(abiOptions));

    ImGui::Checkbox("Deploy After Build", &m_settings.deployAfterBuild);
    UI::HelpMarker(TKLoc,
                   "When build finish if this check is true "
                   "ToolKit will try to run the application on your android device.",
                   2.0f);

    if (ImGui::Button("Cancel"))
    {
      RemoveFromUI();
    }

    ImGui::SameLine();

    if (ImGui::Button("Save"))
    {
      SaveSettings();
      RemoveFromUI();
    }

    ImGui::SameLine();

    if (ImGui::Button("Build"))
    {
      SaveSettings();
      GetApp()->m_publishManager->Publish(PublishPlatform::Android, m_publishType);
      RemoveFromUI();
    }

    ImGui::End();
  }

  void AndroidBuildWindow::OpenBuildWindow(PublishConfig publishType)
  {
    m_publishType = publishType;
    LoadSettings();

    AddToUI();
  }

  void AndroidBuildWindow::LoadSettings()
  {
    m_settings = GetApp()->m_publishManager->m_android;
    if (m_settings.appName.empty())
    {
      m_settings.appName = GetApp()->m_workspace->GetActiveProject().name;
    }

    if (m_defaultIcon == nullptr)
    {
      m_defaultIcon = GetTextureManager()->Create<Texture>(PublishManager::ResolveIconPath(""));
      m_defaultIcon->Init(false);
    }

    SetIcon(m_settings.icon);
  }

  void AndroidBuildWindow::SaveSettings()
  {
    GetApp()->m_publishManager->m_android = m_settings;

    // Written now and not only when the editor closes, so a session that ends badly keeps them.
    GetApp()->SaveEditorSettings();
  }

  void AndroidBuildWindow::SetIcon(const String& icon)
  {
    m_settings.icon = icon;
    m_iconFile      = icon.empty() ? "" : PublishManager::ResolveIconPath(icon);
  }
} // namespace ToolKit::Editor