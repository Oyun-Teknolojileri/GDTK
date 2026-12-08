/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "OverlayLighting.h"

#include "App.h"
#include "EditorRenderer.h"
#include "SimulationWindow.h"

namespace ToolKit
{
  namespace Editor
  {

    OverlayLighting::OverlayLighting(EditorViewport* owner) : OverlayUI(owner) {}

    void OverlayLighting::Show()
    {
      // The overlay is shared by every viewport and drawn once per owner, so it keeps no state of its own:
      // the lightbulb is on exactly when the owner is in editor lit, and the combo edits the owner's mode.
      // The LitMode console command writes the same value, and the overlay follows it.
      const bool editorLitOn = m_owner->m_litMode == EditorLitMode::EditorLit;

      Vec2 overlaySize(28.0f, 30.0f);
      if (!editorLitOn)
      {
        overlaySize.x += 170.0f;
      }

      const float padding  = 5.0f;

      // Upper right.
      Vec2 wndPos          = m_owner->m_contentAreaLocation + m_owner->m_wndContentAreaSize;
      wndPos.y             = m_owner->m_contentAreaLocation.y + overlaySize.y + padding * 2.0f;

      wndPos              -= overlaySize;
      wndPos              -= padding;

      ImGui::SetNextWindowPos(wndPos);
      ImGui::SetNextWindowBgAlpha(0.65f);

      if (ImGui::BeginChildFrame(ImGui::GetID("LightingOptions"),
                                 overlaySize,
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                                     ImGuiWindowFlags_NoScrollWithMouse))
      {
        SetOwnerState();
        ImGui::BeginTable("##SettingsBar", editorLitOn ? 1 : 2, ImGuiTableFlags_SizingStretchProp);

        ImGui::TableNextRow();
        uint nextItemIndex = 0;

        if (!editorLitOn)
        {
          ImGui::TableSetColumnIndex(nextItemIndex++);
          ImGui::PushItemWidth(160);
          uint lightModeIndx = (uint) m_owner->m_litMode;
          StringView itemNames[] =
              {"Editor Lit", "Full Lit", "Lighting Only", "Albedo", "Normal", "Metallic", "Roughness", "Game"};

          uint itemCount = sizeof(itemNames) / sizeof(itemNames[0]);
          if (ImGui::BeginCombo("", itemNames[lightModeIndx].data()))
          {
            // 0 is EditorLit, which is the lightbulb's job, so the list starts at 1.
            for (uint itemIndx = 1; itemIndx < itemCount; itemIndx++)
            {
              bool isSelected     = false;
              StringView itemName = itemNames[itemIndx];
              ImGui::Selectable(itemName.data(), &isSelected);
              if (isSelected)
              {
                m_owner->m_litMode = (EditorLitMode) itemIndx;
              }
            }

            ImGui::EndCombo();
          }

          ImGui::PopItemWidth();
        }

        ImGui::TableSetColumnIndex(nextItemIndex++);
        const bool toggled = UI::ToggleButton(ICON_FA_LIGHTBULB, ImVec2(20.0f, 20.0f), editorLitOn);
        if (toggled != editorLitOn)
        {
          // Turning the bulb off lands on the first scene lit mode, so the combo opens with a real choice.
          m_owner->m_litMode = toggled ? EditorLitMode::EditorLit : EditorLitMode::FullyLit;
        }

        UI::HelpMarker(TKLoc + m_owner->m_name, "Scene Lighting Mode");
        ImGui::EndTable();
      }
      ImGui::EndChildFrame();
    }

  } // namespace Editor
} // namespace ToolKit
