/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "UI.h"

#include "AndroidBuildWindow.h"
#include "App.h"
#include "ConsoleWindow.h"
#include "DopeSheetView.h"
#include "EditorBackendBindings.h"
#include "EditorViewport2d.h"
#include "EngineSettingsWindow.h"
#include "OutlinerWindow.h"
#include "PluginWindow.h"
#include "PopupWindows.h"
#include "PropInspectorWindow.h"
#include "StatsWindow.h"
#include "WorldSettingsWindow.h"

#include <Audio.h>
#include <GradientSky.h>
#include <LightProbe.h>
#include <MathUtil.h>
#include <Prefab.h>
#include <ProbeZone.h>
#include <ReflectionProbe.h>
#include <SDL.h>
#include <Sky.h>
#include <TKOpenGL.h>
#include <Util.h>
#include <Workspace.h>
#include <imgui/backends/imgui_impl_sdl2.h>

#include <filesystem>
#include <fstream>

namespace ToolKit
{
  namespace Editor
  {

    const float g_indentSpacing      = 6.0f;
    const int g_treeNodeFlags        = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                       ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap;

    bool UI::m_windowMenushowMetrics = false;
    bool UI::m_imguiSampleWindow     = false;
    bool UI::m_showNewSceneWindow    = false;
    float UI::m_hoverTimeForHelp     = 1.0f;
    bool UI::m_firstFrame            = true;
    Theme UI::m_currentTheme         = Theme::Dark;
    UI::Blocker UI::BlockerData;
    UI::Import UI::ImportData;
    UI::SearchFile UI::SearchFileData;
    WindowPtrArray UI::m_volatileWindows;

    // Icons
    TexturePtr UI::m_selectIcn;
    TexturePtr UI::m_cursorIcn;
    TexturePtr UI::m_moveIcn;
    TexturePtr UI::m_rotateIcn;
    TexturePtr UI::m_scaleIcn;
    TexturePtr UI::m_appIcon;
    TexturePtr UI::m_snapIcon;
    TexturePtr UI::m_audioIcon;
    TexturePtr UI::m_cameraIcon;
    TexturePtr UI::m_clipIcon;
    TexturePtr UI::m_fileIcon;
    TexturePtr UI::m_folderIcon;
    TexturePtr UI::m_imageIcon;
    TexturePtr UI::m_lightIcon;
    TexturePtr UI::m_materialIcon;
    TexturePtr UI::m_meshIcon;
    TexturePtr UI::m_armatureIcon;
    TexturePtr UI::m_codeIcon;
    TexturePtr UI::m_boneIcon;
    TexturePtr UI::m_worldIcon;
    TexturePtr UI::m_axisIcon;
    TexturePtr UI::m_playIcon;
    TexturePtr UI::m_pauseIcon;
    TexturePtr UI::m_stopIcon;
    TexturePtr UI::m_vsCodeIcon;
    TexturePtr UI::m_collectionIcon;
    TexturePtr UI::m_arrowsIcon;
    TexturePtr UI::m_lockIcon;
    TexturePtr UI::m_visibleIcon;
    TexturePtr UI::m_invisibleIcon;
    TexturePtr UI::m_lockedIcon;
    TexturePtr UI::m_unlockedIcon;
    TexturePtr UI::m_viewZoomIcon;
    TexturePtr UI::m_gridIcon;
    TexturePtr UI::m_skyIcon;
TexturePtr UI::m_lightProbeIcon;
TexturePtr UI::m_reflectionProbeIcon;
    TexturePtr UI::m_closeIcon;
    TexturePtr UI::m_phoneRotateIcon;
    TexturePtr UI::m_studioLightsToggleIcon;
    TexturePtr UI::m_anchorIcn;
    TexturePtr UI::m_prefabIcn;
    TexturePtr UI::m_buildIcn;
    TexturePtr UI::m_addIcon;
    TexturePtr UI::m_sphereIcon;
    TexturePtr UI::m_cubeIcon;
    TexturePtr UI::m_shaderBallIcon;
    TexturePtr UI::m_diskDriveIcon;
    TexturePtr UI::m_packageIcon;
    TexturePtr UI::m_objectDataIcon;
    TexturePtr UI::m_sceneIcon;

    UI::AnchorPresetImages UI::m_anchorPresetIcons;

    ImFont *LiberationSans, *LiberationSansBold, *IconFont;
    static void (*Platform_CreateWindow)(ImGuiViewport* vp);

    void TK_Platform_CreateWindow(ImGuiViewport* vp)
    {
      if (RenderSystem* rsys = GetRenderSystem())
      {
        if (rsys->m_backbufferFormatIsSRGB)
        {
          rsys->SrgbAutoEncoding(true);
        }
      }

      if (Platform_CreateWindow)
      {
        Platform_CreateWindow(vp);
      }
    }

    void UI::Init()
    {
      IMGUI_CHECKVERSION();
      ImGui::CreateContext();

      ImGuiIO& io                           = ImGui::GetIO();
      io.ConfigFlags                       |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_ViewportsEnable;
      io.ConfigWindowsMoveFromTitleBarOnly  = true;

      // The editor keeps one layout per project (UI::InitSettings / UI::SaveSettings) and decides
      // itself when it is written. ImGui must therefore neither read "./imgui.ini" on its first
      // frame nor write the layout of whatever project happens to be open into that shared file.
      io.IniFilename                        = nullptr;

      if (RenderSystem* rsys = GetRenderSystem())
      {
        if (!rsys->m_backbufferFormatIsSRGB)
        {
          io.BackendFlags |= ImGuiBackendFlags_ToolKitGammaEncode;
        }
      }

      // Handle font loading.
      static const ImWchar utf8TR[] = {0x0020, 0x00FF, 0x00c7, 0x00c7, 0x00e7, 0x00e7, 0x011e, 0x011e, 0x011f,
                                       0x011f, 0x0130, 0x0130, 0x0131, 0x0131, 0x00d6, 0x00d6, 0x00f6, 0x00f6,
                                       0x015e, 0x015e, 0x015f, 0x015f, 0x00dc, 0x00dc, 0x00fc, 0x00fc, 0};

      io.Fonts->Clear();
      LiberationSans =
          io.Fonts->AddFontFromFileTTF(FontPath("LiberationSans-Regular.ttf", true).c_str(), 14.0f, nullptr, utf8TR);

      static const ImWchar icons_ranges[] = {ICON_MIN_FA, ICON_MAX_FA, 0};
      ImFontConfig icons_config;
      icons_config.MergeMode = true;
      // icons_config.PixelSnapH = true;
      IconFont               = io.Fonts->AddFontFromFileTTF(FontPath(FONT_ICON_FILE_NAME_FA, true).c_str(),
                                                            14.0f,
                                                            &icons_config,
                                                            icons_ranges);

      LiberationSansBold =
          io.Fonts->AddFontFromFileTTF(FontPath("LiberationSans-Bold.ttf", true).c_str(), 14.0f, nullptr, utf8TR);

      EditorBackendBindings::InitImGui(g_window, g_context);

      // Platform window create override.
      ImGuiPlatformIO& pio      = ImGui::GetPlatformIO();
      Platform_CreateWindow     = pio.Platform_CreateWindow;
      pio.Platform_CreateWindow = &TK_Platform_CreateWindow;

      InitIcons();
    }

    void UI::HeaderText(const char* text)
    {
      ImGui::PushFont(LiberationSansBold);
      ImGui::Text(text);
      ImGui::PopFont();
    }

    void UI::PushBoldFont() { ImGui::PushFont(LiberationSansBold); }

    void UI::PopBoldFont() { ImGui::PopFont(); }

    void UI::UnInit()
    {
      // Release static icon textures before engine shutdown.
      m_selectIcn              = nullptr;
      m_cursorIcn              = nullptr;
      m_moveIcn                = nullptr;
      m_rotateIcn              = nullptr;
      m_scaleIcn               = nullptr;
      m_appIcon                = nullptr;
      m_snapIcon               = nullptr;
      m_audioIcon              = nullptr;
      m_cameraIcon             = nullptr;
      m_clipIcon               = nullptr;
      m_fileIcon               = nullptr;
      m_folderIcon             = nullptr;
      m_imageIcon              = nullptr;
      m_lightIcon              = nullptr;
      m_materialIcon           = nullptr;
      m_meshIcon               = nullptr;
      m_armatureIcon           = nullptr;
      m_codeIcon               = nullptr;
      m_boneIcon               = nullptr;
      m_worldIcon              = nullptr;
      m_axisIcon               = nullptr;
      m_playIcon               = nullptr;
      m_pauseIcon              = nullptr;
      m_stopIcon               = nullptr;
      m_vsCodeIcon             = nullptr;
      m_collectionIcon         = nullptr;
      m_arrowsIcon             = nullptr;
      m_lockIcon               = nullptr;
      m_visibleIcon            = nullptr;
      m_invisibleIcon          = nullptr;
      m_lockedIcon             = nullptr;
      m_unlockedIcon           = nullptr;
      m_viewZoomIcon           = nullptr;
      m_gridIcon               = nullptr;
      m_skyIcon                = nullptr;
      m_lightProbeIcon         = nullptr;
      m_reflectionProbeIcon    = nullptr;
      m_closeIcon              = nullptr;
      m_phoneRotateIcon        = nullptr;
      m_studioLightsToggleIcon = nullptr;
      m_anchorIcn              = nullptr;
      m_prefabIcn              = nullptr;
      m_buildIcn               = nullptr;
      m_addIcon                = nullptr;
      m_sphereIcon             = nullptr;
      m_cubeIcon               = nullptr;
      m_shaderBallIcon         = nullptr;
      m_diskDriveIcon          = nullptr;
      m_packageIcon            = nullptr;
      m_objectDataIcon         = nullptr;
      m_sceneIcon              = nullptr;

      for (uint i = 0; i < AnchorPresetImages::presetCount; i++)
      {
        m_anchorPresetIcons.m_presetImages[i] = nullptr;
      }

      EditorBackendBindings::ShutdownImGui();
      ImGui_ImplSDL2_Shutdown();
      ImGui::DestroyContext();
    }

    void UI::ShowDock()
    {
      bool optFullScreen                  = true;
      static ImGuiDockNodeFlags dockFlags = ImGuiDockNodeFlags_None;

      ImGuiWindowFlags wndFlags           = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking;
      if (optFullScreen)
      {
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->Pos);
        ImGui::SetNextWindowSize(viewport->Size);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        wndFlags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                    ImGuiWindowFlags_NoMove;
        wndFlags |= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
      }

      if (dockFlags & ImGuiDockNodeFlags_PassthruCentralNode)
      {
        wndFlags |= ImGuiWindowFlags_NoBackground;
      }

      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
      ImGui::Begin("MainDock", nullptr, wndFlags);
      ImGui::PopStyleVar();

      if (optFullScreen)
      {
        ImGui::PopStyleVar(2);
      }

      // DockSpace
      ImGuiIO& io = ImGui::GetIO();
      if (io.ConfigFlags & ImGuiConfigFlags_DockingEnable)
      {
        ImGuiID dockId = ImGui::GetID("MainDockSpace");
        ImGui::DockSpace(dockId, ImVec2(0.0f, 0.0f), dockFlags);
      }

      ImGui::End();
    }

    void LoadIcon(TexturePtr& icon, const char* path)
    {
      icon = GetTextureManager()->Create<Texture>(TexturePath(path, true));
      icon->Init();
    }

    void UI::InitIcons()
    {
      LoadIcon(m_selectIcn, "Icons/select.png");
      LoadIcon(m_cursorIcn, "Icons/cursor.png");
      LoadIcon(m_moveIcn, "Icons/move.png");
      LoadIcon(m_rotateIcn, "Icons/rotate.png");
      LoadIcon(m_scaleIcn, "Icons/scale.png");
      LoadIcon(m_snapIcon, "Icons/snap.png");
      LoadIcon(m_audioIcon, "Icons/audio.png");
      LoadIcon(m_cameraIcon, "Icons/camera.png");
      LoadIcon(m_clipIcon, "Icons/clip.png");
      LoadIcon(m_fileIcon, "Icons/file.png");
      LoadIcon(m_folderIcon, "Icons/folder.png");
      LoadIcon(m_imageIcon, "Icons/image.png");
      LoadIcon(m_lightIcon, "Icons/light.png");
      LoadIcon(m_materialIcon, "Icons/material.png");
      LoadIcon(m_meshIcon, "Icons/mesh.png");
      LoadIcon(m_armatureIcon, "Icons/armature.png");
      LoadIcon(m_codeIcon, "Icons/code.png");
      LoadIcon(m_boneIcon, "Icons/bone.png");
      LoadIcon(m_worldIcon, "Icons/world.png");
      LoadIcon(m_axisIcon, "Icons/axis.png");
      LoadIcon(m_playIcon, "Icons/play.png");
      LoadIcon(m_pauseIcon, "Icons/pause.png");
      LoadIcon(m_stopIcon, "Icons/stop.png");
      LoadIcon(m_vsCodeIcon, "Icons/vscode.png");
      LoadIcon(m_collectionIcon, "Icons/collection.png");
      LoadIcon(m_arrowsIcon, "Icons/empty_arrows.png");
      LoadIcon(m_lockIcon, "Icons/locked.png");
      LoadIcon(m_visibleIcon, "Icons/visible.png");
      LoadIcon(m_invisibleIcon, "Icons/invisible.png");
      LoadIcon(m_lockedIcon, "Icons/small_locked.png");
      LoadIcon(m_unlockedIcon, "Icons/small_unlocked.png");
      LoadIcon(m_viewZoomIcon, "Icons/view_zoom.png");
      LoadIcon(m_gridIcon, "Icons/grid.png");
      LoadIcon(m_skyIcon, "Icons/outliner_data_volume.png");
      LoadIcon(m_lightProbeIcon, "Icons/light_probe.png");
      LoadIcon(m_reflectionProbeIcon, "Icons/reflection_probe.png");
      LoadIcon(m_closeIcon, "Icons/close.png");
      LoadIcon(m_phoneRotateIcon, "Icons/rotate-icon.png");
      LoadIcon(m_studioLightsToggleIcon, "Icons/studio_lights_toggle.png");
      LoadIcon(m_anchorIcn, "Icons/anchor_move.png");
      LoadIcon(m_prefabIcn, "Icons/scene_data.png");
      LoadIcon(m_buildIcn, "Icons/build.png");
      LoadIcon(m_addIcon, "Icons/add.png");
      LoadIcon(m_sphereIcon, "Icons/sphere.png");
      LoadIcon(m_cubeIcon, "Icons/cube.png");
      LoadIcon(m_shaderBallIcon, "Icons/shader-ball.png");
      LoadIcon(m_diskDriveIcon, "Icons/disk_drive.png");
      LoadIcon(m_packageIcon, "Icons/package.png");
      LoadIcon(m_objectDataIcon, "Icons/object_data.png");
      LoadIcon(m_sceneIcon, "Icons/scene.png");

      for (uint anchorPresentIndx = 0; anchorPresentIndx < AnchorPresetImages::presetCount; anchorPresentIndx++)
      {
        TexturePtr& preset = m_anchorPresetIcons.m_presetImages[anchorPresentIndx];
        preset             = GetTextureManager()->Create<Texture>(
            TexturePath("Icons/Anchor Presets/" + String(m_anchorPresetIcons.m_presetNames[anchorPresentIndx]) + ".png",
                        true));
        preset->Init();
      }
    }

    void UI::SetTheme(Theme theme)
    {
      ImGui::SetColorEditOptions(ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_NoOptions);
      DeserializeThemeSettings(theme);

      m_currentTheme = theme;

      // Fix gamma correction
      /* if (!GetRenderSystem()->IsGammaCorrectionNeeded())
      {
        float gamma = GetEngineSettings().m_postProcessing->GetGammaVal();
        for (ImVec4& col : ImGui::GetStyle().Colors)
        {
          col.x = std::powf(col.x, gamma);
          col.y = std::powf(col.y, gamma);
          col.z = std::powf(col.z, gamma);
        }
      }*/
    }

    Vec4 UI::GetColor(EditorColor semanticColor)
    {
      const bool lightTheme = m_currentTheme == Theme::Light;
      switch (semanticColor)
      {
        case EditorColor::ConsoleError:
          return lightTheme ? g_consoleErrorColorLight : g_consoleErrorColor;
        case EditorColor::ConsoleCommand:
          return lightTheme ? g_consoleCommandColorLight : g_consoleCommandColor;
        case EditorColor::ConsoleWarning:
          return lightTheme ? g_consoleWarningColorLight : g_consoleWarningColor;
        case EditorColor::ConsoleSuccess:
          return lightTheme ? g_consoleSuccessColorLight : g_consoleSuccessColor;
        case EditorColor::ConsoleMemo:
          return lightTheme ? g_consoleMemoColorLight : g_consoleMemoColor;
        case EditorColor::ConsoleOrange:
          return lightTheme ? g_consoleOrangeColorLight : g_consoleOrangeColor;
        case EditorColor::ConsoleGutter:
          return lightTheme ? g_consoleGutterColorLight : g_consoleGutterColor;
        default:
          assert(false && "Unknown EditorColor.");
          return Vec4(1.0f);
      }
    }

    void DarkTheme()
    {
      ImGuiStyle& style                        = ImGui::GetStyle();
      ImVec4* stylCols                         = style.Colors;
      stylCols[ImGuiCol_Text]                  = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
      stylCols[ImGuiCol_TextDisabled]          = ImVec4(0.50f, 0.50f, 0.50f, 1.00f);
      stylCols[ImGuiCol_WindowBg]              = ImVec4(0.13f, 0.14f, 0.15f, 1.00f);
      stylCols[ImGuiCol_ChildBg]               = ImVec4(0.13f, 0.14f, 0.15f, 1.00f);
      stylCols[ImGuiCol_PopupBg]               = ImVec4(0.13f, 0.14f, 0.15f, 1.00f);
      stylCols[ImGuiCol_Border]                = ImVec4(0.23f, 0.23f, 0.20f, 1.00f);
      stylCols[ImGuiCol_BorderShadow]          = ImVec4(0.05f, 0.05f, 0.05f, 0.50f);
      stylCols[ImGuiCol_FrameBg]               = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      stylCols[ImGuiCol_FrameBgHovered]        = ImVec4(0.38f, 0.38f, 0.38f, 1.0f);
      stylCols[ImGuiCol_FrameBgActive]         = ImVec4(0.67f, 0.67f, 0.67f, 0.39f);
      stylCols[ImGuiCol_TitleBg]               = ImVec4(0.08f, 0.08f, 0.09f, 1.00f);
      stylCols[ImGuiCol_TitleBgActive]         = ImVec4(0.08f, 0.08f, 0.09f, 1.00f);
      stylCols[ImGuiCol_TitleBgCollapsed]      = ImVec4(0.0f, 0.0f, 0.0f, 0.51f);
      stylCols[ImGuiCol_MenuBarBg]             = ImVec4(0.14f, 0.14f, 0.14f, 1.00f);
      stylCols[ImGuiCol_ScrollbarBg]           = ImVec4(0.02f, 0.02f, 0.02f, 0.53f);
      stylCols[ImGuiCol_ScrollbarGrab]         = ImVec4(0.31f, 0.31f, 0.31f, 1.00f);
      stylCols[ImGuiCol_ScrollbarGrabHovered]  = ImVec4(.41f, .41f, .41f, 1.f);
      stylCols[ImGuiCol_ScrollbarGrabActive]   = ImVec4(.51f, .51f, .51f, 1.f);
      stylCols[ImGuiCol_CheckMark]             = ImVec4(0.11f, 0.64f, 0.92f, 1.00f);
      stylCols[ImGuiCol_SliderGrab]            = ImVec4(0.11f, 0.64f, 0.92f, 1.00f);
      stylCols[ImGuiCol_SliderGrabActive]      = ImVec4(0.08f, 0.50f, 0.72f, 1.0f);
      stylCols[ImGuiCol_Button]                = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      stylCols[ImGuiCol_ButtonHovered]         = ImVec4(0.38f, 0.38f, 0.38f, 1.00f);
      stylCols[ImGuiCol_ButtonActive]          = ImVec4(0.67f, 0.67f, 0.67f, 0.39f);
      stylCols[ImGuiCol_Header]                = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
      stylCols[ImGuiCol_HeaderHovered]         = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      stylCols[ImGuiCol_HeaderActive]          = ImVec4(0.67f, 0.67f, 0.67f, 0.39f);
      stylCols[ImGuiCol_Separator]             = style.Colors[ImGuiCol_Border];
      stylCols[ImGuiCol_SeparatorHovered]      = ImVec4(0.41f, 0.42f, 0.44f, 1.0f);
      stylCols[ImGuiCol_SeparatorActive]       = ImVec4(0.26f, 0.59f, 0.98f, 0.95f);
      stylCols[ImGuiCol_ResizeGrip]            = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
      stylCols[ImGuiCol_ResizeGripHovered]     = ImVec4(0.29f, 0.3f, 0.31f, 0.67f);
      stylCols[ImGuiCol_ResizeGripActive]      = ImVec4(0.26f, 0.59f, 0.98f, 0.95f);
      stylCols[ImGuiCol_Tab]                   = ImVec4(0.08f, 0.08f, 0.09f, 0.83f);
      stylCols[ImGuiCol_TabHovered]            = ImVec4(0.33f, 0.34f, 0.36f, 0.83f);
      stylCols[ImGuiCol_TabActive]             = ImVec4(0.23f, 0.23f, 0.24f, 1.00f);
      stylCols[ImGuiCol_TabUnfocused]          = ImVec4(0.08f, 0.08f, 0.09f, 1.00f);
      stylCols[ImGuiCol_TabUnfocusedActive]    = ImVec4(0.13f, 0.14f, 0.15f, 1.f);
      stylCols[ImGuiCol_DockingPreview]        = ImVec4(0.26f, 0.59f, 0.98f, 0.70f);
      stylCols[ImGuiCol_DockingEmptyBg]        = ImVec4(0.20f, 0.20f, 0.20f, 1.00f);
      stylCols[ImGuiCol_PlotLines]             = ImVec4(0.61f, 0.61f, 0.61f, 1.00f);
      stylCols[ImGuiCol_PlotLinesHovered]      = ImVec4(1.00f, 0.43f, 0.35f, 1.0f);
      stylCols[ImGuiCol_PlotHistogram]         = ImVec4(0.90f, 0.70f, 0.00f, 1.00f);
      stylCols[ImGuiCol_PlotHistogramHovered]  = ImVec4(1.f, 0.6f, 0.f, 1.f);
      stylCols[ImGuiCol_TextSelectedBg]        = ImVec4(0.26f, 0.59f, 0.98f, 0.35f);
      stylCols[ImGuiCol_DragDropTarget]        = ImVec4(0.11f, 0.64f, 0.92f, 1.00f);
      stylCols[ImGuiCol_NavHighlight]          = ImVec4(0.26f, 0.59f, 0.98f, 1.00f);
      stylCols[ImGuiCol_NavWindowingHighlight] = ImVec4(1.0f, 1.f, 1.0f, 0.7f);
      stylCols[ImGuiCol_NavWindowingDimBg]     = ImVec4(0.8f, 0.8f, 0.80f, 0.2f);
      stylCols[ImGuiCol_ModalWindowDimBg]      = ImVec4(0.80f, 0.80f, 0.80f, 0.35f);
      style.GrabRounding = style.FrameRounding = 2.3f;
    }

    ImVec4 Inverse(const ImVec4& input) { return ImVec4(1.0f - input.x, 1.0f - input.y, 1.0f - input.z, 1.0f); }

    void LightTheme()
    {
      DarkTheme();
      ImGuiStyle& style = ImGui::GetStyle();
      for (int i = 0; i < ImGuiCol_COUNT; ++i)
      {
        style.Colors[i] = Inverse(style.Colors[i]);
      }
    }

    void GreyTheme()
    {
      ImGuiStyle& style                      = ImGui::GetStyle();
      ImVec4* colors                         = style.Colors;

      colors[ImGuiCol_Text]                  = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
      colors[ImGuiCol_TextDisabled]          = ImVec4(0.40f, 0.40f, 0.40f, 1.00f);
      colors[ImGuiCol_ChildBg]               = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      colors[ImGuiCol_WindowBg]              = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      colors[ImGuiCol_PopupBg]               = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      colors[ImGuiCol_Border]                = ImVec4(0.12f, 0.12f, 0.12f, 0.71f);
      colors[ImGuiCol_BorderShadow]          = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
      colors[ImGuiCol_FrameBg]               = ImVec4(0.42f, 0.42f, 0.42f, 0.54f);
      colors[ImGuiCol_FrameBgHovered]        = ImVec4(0.42f, 0.42f, 0.42f, 0.40f);
      colors[ImGuiCol_FrameBgActive]         = ImVec4(0.56f, 0.56f, 0.56f, 0.67f);
      colors[ImGuiCol_TitleBg]               = ImVec4(0.19f, 0.19f, 0.19f, 1.00f);
      colors[ImGuiCol_TitleBgActive]         = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
      colors[ImGuiCol_TitleBgCollapsed]      = ImVec4(0.17f, 0.17f, 0.17f, 0.9f);
      colors[ImGuiCol_MenuBarBg]             = ImVec4(0.335f, 0.335f, 0.335f, 1.0f);
      colors[ImGuiCol_ScrollbarBg]           = ImVec4(0.24f, 0.24f, 0.24f, 0.53f);
      colors[ImGuiCol_ScrollbarGrab]         = ImVec4(0.41f, 0.41f, 0.41f, 1.00f);
      colors[ImGuiCol_ScrollbarGrabHovered]  = ImVec4(0.52f, 0.52f, 0.52f, 1.f);
      colors[ImGuiCol_ScrollbarGrabActive]   = ImVec4(0.76f, 0.76f, 0.76f, 1.0f);
      colors[ImGuiCol_CheckMark]             = ImVec4(0.65f, 0.65f, 0.65f, 1.00f);
      colors[ImGuiCol_SliderGrab]            = ImVec4(0.52f, 0.52f, 0.52f, 1.00f);
      colors[ImGuiCol_SliderGrabActive]      = ImVec4(0.64f, 0.64f, 0.64f, 1.00f);
      colors[ImGuiCol_Button]                = ImVec4(0.54f, 0.54f, 0.54f, 0.35f);
      colors[ImGuiCol_ButtonHovered]         = ImVec4(0.52f, 0.52f, 0.52f, 0.59f);
      colors[ImGuiCol_ButtonActive]          = ImVec4(0.76f, 0.76f, 0.76f, 1.00f);
      colors[ImGuiCol_Header]                = ImVec4(0.38f, 0.38f, 0.38f, 1.00f);
      colors[ImGuiCol_HeaderHovered]         = ImVec4(0.47f, 0.47f, 0.47f, 1.0f);
      colors[ImGuiCol_HeaderActive]          = ImVec4(0.76f, 0.76f, 0.76f, 0.77f);
      colors[ImGuiCol_Separator]             = ImVec4(0.000f, 0.000f, 0.00f, 0.137f);
      colors[ImGuiCol_SeparatorHovered]      = ImVec4(0.700f, 0.671f, 0.60f, 0.29f);
      colors[ImGuiCol_SeparatorActive]       = ImVec4(0.702f, 0.671f, 0.60f, 0.674f);
      colors[ImGuiCol_ResizeGrip]            = ImVec4(0.26f, 0.59f, 0.98f, 0.25f);
      colors[ImGuiCol_ResizeGripHovered]     = ImVec4(0.26f, 0.59f, 0.98f, 0.67f);
      colors[ImGuiCol_ResizeGripActive]      = ImVec4(0.26f, 0.59f, 0.98f, 0.95f);
      colors[ImGuiCol_PlotLines]             = ImVec4(0.61f, 0.61f, 0.61f, 1.00f);
      colors[ImGuiCol_PlotLinesHovered]      = ImVec4(1.00f, 0.43f, 0.35f, 1.0f);
      colors[ImGuiCol_PlotHistogram]         = ImVec4(0.90f, 0.70f, 0.00f, 1.00f);
      colors[ImGuiCol_PlotHistogramHovered]  = ImVec4(1.0f, 0.60f, 0.00f, 1.0f);
      colors[ImGuiCol_TextSelectedBg]        = ImVec4(0.73f, 0.73f, 0.73f, 0.35f);
      colors[ImGuiCol_ModalWindowDimBg]      = ImVec4(0.80f, 0.80f, 0.80f, 0.35f);
      colors[ImGuiCol_DragDropTarget]        = ImVec4(1.00f, 1.00f, 0.00f, 0.90f);
      colors[ImGuiCol_NavHighlight]          = ImVec4(0.26f, 0.59f, 0.98f, 1.00f);
      colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.0f, 1.0f, 1.0f, 0.70f);
      colors[ImGuiCol_NavWindowingDimBg]     = ImVec4(0.80f, 0.80f, 0.80f, 0.20f);

      style.PopupRounding                    = 3;

#ifdef IMGUI_HAS_DOCK
      style.TabBorderSize                 = 1;
      style.TabRounding                   = 3;

      colors[ImGuiCol_DockingEmptyBg]     = ImVec4(0.38f, 0.38f, 0.38f, 1.00f);
      colors[ImGuiCol_Tab]                = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      colors[ImGuiCol_TabHovered]         = ImVec4(0.40f, 0.40f, 0.40f, 1.00f);
      colors[ImGuiCol_TabActive]          = ImVec4(0.33f, 0.33f, 0.33f, 1.00f);
      colors[ImGuiCol_TabUnfocused]       = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
      colors[ImGuiCol_TabUnfocusedActive] = ImVec4(0.33f, 0.33f, 0.33f, 1.00f);
      colors[ImGuiCol_DockingPreview]     = ImVec4(0.85f, 0.85f, 0.85f, 0.28f);

      if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
      {
        style.WindowRounding              = 0.0f;
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
      }
#endif
    }

    void UI::DeserializeThemeSettings(Theme theme)
    {
      String themeFileName;
      if (theme == Theme::Dark)
      {
        themeFileName = "DarkTheme.settings";
      }
      else if (theme == Theme::Light)
      {
        themeFileName = "LightTheme.settings";
      }
      else if (theme == Theme::Grey)
      {
        themeFileName = "GreyTheme.settings";
      }
      else
      {
        TK_ERR("Unknown theme selected: %d", (int) theme);
        return;
      }

      Vec4Array colors;
      if (!Workspace::DeserializeThemeColors(themeFileName, colors))
      {
        return;
      }

      if ((int) colors.size() < ImGuiCol_COUNT)
      {
        return;
      }

      ImGuiStyle& style                                = ImGui::GetStyle();
      style.Colors[ImGuiCol_Text]                      = ImVec4(colors[0]);
      style.Colors[ImGuiCol_TextDisabled]              = ImVec4(colors[1]);
      style.Colors[ImGuiCol_WindowBg]                  = ImVec4(colors[2]);
      style.Colors[ImGuiCol_ChildBg]                   = ImVec4(colors[3]);
      style.Colors[ImGuiCol_PopupBg]                   = ImVec4(colors[4]);
      style.Colors[ImGuiCol_Border]                    = ImVec4(colors[5]);
      style.Colors[ImGuiCol_BorderShadow]              = ImVec4(colors[6]);
      style.Colors[ImGuiCol_FrameBg]                   = ImVec4(colors[7]);
      style.Colors[ImGuiCol_FrameBgHovered]            = ImVec4(colors[8]);
      style.Colors[ImGuiCol_FrameBgActive]             = ImVec4(colors[9]);
      style.Colors[ImGuiCol_TitleBg]                   = ImVec4(colors[10]);
      style.Colors[ImGuiCol_TitleBgActive]             = ImVec4(colors[11]);
      style.Colors[ImGuiCol_TitleBgCollapsed]          = ImVec4(colors[12]);
      style.Colors[ImGuiCol_MenuBarBg]                 = ImVec4(colors[13]);
      style.Colors[ImGuiCol_ScrollbarBg]               = ImVec4(colors[14]);
      style.Colors[ImGuiCol_ScrollbarGrab]             = ImVec4(colors[15]);
      style.Colors[ImGuiCol_ScrollbarGrabHovered]      = ImVec4(colors[16]);
      style.Colors[ImGuiCol_ScrollbarGrabActive]       = ImVec4(colors[17]);
      style.Colors[ImGuiCol_CheckMark]                 = ImVec4(colors[18]);
      style.Colors[ImGuiCol_SliderGrab]                = ImVec4(colors[19]);
      style.Colors[ImGuiCol_SliderGrabActive]          = ImVec4(colors[20]);
      style.Colors[ImGuiCol_Button]                    = ImVec4(colors[21]);
      style.Colors[ImGuiCol_ButtonHovered]             = ImVec4(colors[22]);
      style.Colors[ImGuiCol_ButtonActive]              = ImVec4(colors[23]);
      style.Colors[ImGuiCol_Header]                    = ImVec4(colors[24]);
      style.Colors[ImGuiCol_HeaderHovered]             = ImVec4(colors[25]);
      style.Colors[ImGuiCol_HeaderActive]              = ImVec4(colors[26]);
      style.Colors[ImGuiCol_Separator]                 = ImVec4(colors[27]);
      style.Colors[ImGuiCol_SeparatorHovered]          = ImVec4(colors[28]);
      style.Colors[ImGuiCol_SeparatorActive]           = ImVec4(colors[29]);
      style.Colors[ImGuiCol_ResizeGrip]                = ImVec4(colors[30]);
      style.Colors[ImGuiCol_ResizeGripHovered]         = ImVec4(colors[31]);
      style.Colors[ImGuiCol_ResizeGripActive]          = ImVec4(colors[32]);
      style.Colors[ImGuiCol_InputTextCursor]           = ImVec4(colors[33]);
      style.Colors[ImGuiCol_TabHovered]                = ImVec4(colors[34]);
      style.Colors[ImGuiCol_Tab]                       = ImVec4(colors[35]);
      style.Colors[ImGuiCol_TabSelected]               = ImVec4(colors[36]);
      style.Colors[ImGuiCol_TabSelectedOverline]       = ImVec4(colors[37]);
      style.Colors[ImGuiCol_TabDimmed]                 = ImVec4(colors[38]);
      style.Colors[ImGuiCol_TabDimmedSelected]         = ImVec4(colors[39]);
      style.Colors[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(colors[40]);
      style.Colors[ImGuiCol_DockingPreview]            = ImVec4(colors[41]);
      style.Colors[ImGuiCol_DockingEmptyBg]            = ImVec4(colors[42]);
      style.Colors[ImGuiCol_PlotLines]                 = ImVec4(colors[43]);
      style.Colors[ImGuiCol_PlotLinesHovered]          = ImVec4(colors[44]);
      style.Colors[ImGuiCol_PlotHistogram]             = ImVec4(colors[45]);
      style.Colors[ImGuiCol_PlotHistogramHovered]      = ImVec4(colors[46]);
      style.Colors[ImGuiCol_TableHeaderBg]             = ImVec4(colors[47]);
      style.Colors[ImGuiCol_TableBorderStrong]         = ImVec4(colors[48]);
      style.Colors[ImGuiCol_TableBorderLight]          = ImVec4(colors[49]);
      style.Colors[ImGuiCol_TableRowBg]                = ImVec4(colors[50]);
      style.Colors[ImGuiCol_TableRowBgAlt]             = ImVec4(colors[51]);
      style.Colors[ImGuiCol_TextLink]                  = ImVec4(colors[52]);
      style.Colors[ImGuiCol_TextSelectedBg]            = ImVec4(colors[53]);
      style.Colors[ImGuiCol_TreeLines]                 = ImVec4(colors[54]);
      style.Colors[ImGuiCol_DragDropTarget]            = ImVec4(colors[55]);
      style.Colors[ImGuiCol_DragDropTargetBg]          = ImVec4(colors[56]);
      style.Colors[ImGuiCol_UnsavedMarker]             = ImVec4(colors[57]);
      style.Colors[ImGuiCol_NavCursor]                 = ImVec4(colors[58]);
      style.Colors[ImGuiCol_NavWindowingHighlight]     = ImVec4(colors[59]);
      style.Colors[ImGuiCol_NavWindowingDimBg]         = ImVec4(colors[60]);
      style.Colors[ImGuiCol_ModalWindowDimBg]          = ImVec4(colors[61]);
    }

    namespace
    {
      /**
       * Returns the layout file of the active project, or an empty string when no project is open.
       * The layouts live next to the Editor.settings files they belong to.
       */
      String GetProjectLayoutPath()
      {
        App* app = GetApp();
        if (app == nullptr || app->m_workspace == nullptr)
        {
          return String();
        }

        // Without a project there is nothing the layout could belong to: the workspace root is not
        // a place the editor keeps editor state in.
        if (app->m_workspace->GetActiveProject().name.empty())
        {
          return String();
        }

        return ConcatPaths({app->m_workspace->GetConfigDirectory(), g_uiLayoutFile});
      }

      /**
       * Returns true when the file is a layout the editor wrote. "./imgui.ini" used to be the
       * editor's only layout, but the launcher keeps its own layout in the same file, and its
       * windows say nothing about the editor panels. Every layout the editor saves carries its dock
       * host, the "MainDock" window, which is what tells the two apart.
       */
      bool IsEditorLayout(const String& path)
      {
        std::ifstream file(path.c_str());
        if (!file.is_open())
        {
          return false;
        }

        for (String line; std::getline(file, line);)
        {
          if (line.find("MainDock") != String::npos)
          {
            return true;
          }
        }

        return false;
      }
    } // namespace

    void UI::InitSettings()
    {
      // The layout follows the active project, so the dock arrangement, the order of the tabs and
      // the tab that is in front come back the way the project was left. A project that has no
      // layout of its own, and a session without a project, fall back to the stock layout.
      String path = GetProjectLayoutPath();
      if (path.empty() || !CheckSystemFile(path))
      {
        // "./imgui.ini" is where the editor kept its single global layout before the layout became
        // per project, so an installation that predates this keeps the panels it has.
        path = "./imgui.ini";
        if (!IsEditorLayout(path))
        {
          path = ConcatPaths({ConfigPath(), g_uiLayoutFile});
        }
      }

      if (CheckSystemFile(path))
      {
        ImGui::LoadIniSettingsFromDisk(path.c_str());
      }
    }

    void UI::SaveSettings()
    {
      String path = GetProjectLayoutPath();
      if (path.empty())
      {
        return;
      }

      String cfgPath = GetApp()->m_workspace->GetConfigDirectory();
      if (!CheckSystemFile(cfgPath))
      {
        std::filesystem::create_directories(cfgPath);
      }

      ImGui::SaveIniSettingsToDisk(path.c_str());
    }

    void UI::ShowUI()
    {
      ShowDock();
      ShowAppMainMenuBar();

      // Show persistent windows.
      for (WindowPtr wnd : GetApp()->m_windows)
      {
        wnd->ResetState();

        if (wnd->IsVisible())
        {
          wnd->Show();
        }
      }

      // Show volatile windows.
      WindowPtrArray closedWindows;
      for (WindowPtr wnd : m_volatileWindows)
      {
        wnd->ResetState();

        if (wnd->IsVisible())
        {
          wnd->Show();
        }
        else
        {
          closedWindows.push_back(wnd);
        }
      }

      for (WindowPtr wnd : closedWindows)
      {
        wnd->RemoveFromUI();
      }
      closedWindows.clear();

      EditorViewportPtr simWindow = GetApp()->m_simulationViewport;
      if (simWindow && simWindow->IsVisible())
      {
        simWindow->Show();
      }

      if (m_imguiSampleWindow)
      {
        ImGui::ShowDemoWindow(&m_imguiSampleWindow);
      }

      if (m_windowMenushowMetrics)
      {
        ImGui::ShowMetricsWindow(&m_windowMenushowMetrics);
      }

      ShowImportWindow();
      ShowSearchForFilesWindow();
      ShowNewSceneWindow();
      ShowBlocker();
    }

    void UI::BeginUI()
    {
      EditorBackendBindings::ImGuiNewFrame();
      ImGui_ImplSDL2_NewFrame();
      ImGui::NewFrame();
    }

    void UI::EndUI()
    {
      ImGui::Render();
      EditorBackendBindings::ImGuiRenderDrawData();
      ImGui::EndFrame();

      // ImGui asks for a save with a delay after the layout changed, and it is the editor that has
      // to take it because IO::IniFilename is not set. Writing it here keeps the project's layout
      // current, so a session that ends without the editor saving its settings -- a crash, a killed
      // process -- still opens with the layout it was left with.
      ImGuiIO& io = ImGui::GetIO();
      if (io.WantSaveIniSettings)
      {
        SaveSettings();
        io.WantSaveIniSettings = false;
      }

      if (m_firstFrame)
      {
        m_firstFrame = false;
        for (WindowPtr wnd : GetApp()->m_windows)
        {
          if (wnd->_hadFocus)
          {
            ImGui::SetWindowFocus(wnd->m_name.c_str());
          }
        }
      }

      ImGui::UpdatePlatformWindows();
      ImGui::RenderPlatformWindowsDefault();
      EditorBackendBindings::MakeContextCurrent(g_window, g_context);
    }

    void UI::ShowAppMainMenuBar()
    {
      if (ImGui::BeginMainMenuBar())
      {
        if (ImGui::BeginMenu("File"))
        {
          ShowMenuFile();
          ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Windows"))
        {
          ShowMenuWindows();
          ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Projects"))
        {
          ShowMenuProjects();
          ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Themes"))
        {
          ImGui::Separator();

          if (ImGui::MenuItem("Dark Theme"))
          {
            SetTheme(Theme::Dark);
          }
          if (ImGui::MenuItem("Grey Theme"))
          {
            SetTheme(Theme::Grey);
          }
          if (ImGui::MenuItem("Light Theme"))
          {
            SetTheme(Theme::Light);
          }

          ImGui::EndMenu();
        }

        ShowMenuModules();

        ImGui::EndMainMenuBar();
      }
    }

    void UI::ShowMenuFile()
    {
      if (ImGui::BeginMenu("Scene"))
      {
        if (ImGui::MenuItem("New"))
        {
          StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("NewScene##NwScn1", true);
          inputWnd->m_inputVal          = g_newSceneStr;
          inputWnd->m_inputLabel        = "Name";
          inputWnd->m_hint              = "Scene name";
          inputWnd->m_taskFn            = [](const String& val) { GetApp()->OnNewScene(val); };
          inputWnd->AddToUI();
        }

        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S"))
        {
          GetApp()->OnSaveScene();
        }

        if (ImGui::MenuItem("SaveAs"))
        {
          GetApp()->OnSaveAsScene();
        }

        if (ImGui::MenuItem("Save All Resources"))
        {
          GetApp()->SaveAllResources();
        }
        ImGui::EndMenu();
      }

      if (ImGui::MenuItem("Quit", "Alt+F4"))
      {
        GetApp()->OnQuit();
      }

      ImGui::Separator();

      ImGui::Text(TKVersionStr.c_str());

      // The engine library's build time, not the editor's: several copies of both live side by side in
      // a worktree setup, and a stale one looks exactly like a bug in new code. Primary text colour so
      // it stays readable in every theme instead of blending into the menu background.
      ImGui::Text("engine built %s", GetEngineBuildStamp());
    }

    template <typename T>
    void ShowPersistentWindow(const String& name)
    {
      if (std::shared_ptr<T> wnd = GetApp()->CreateOrRetrieveWindow<T>(name))
      {
        if (ImGui::MenuItem(name.c_str(), nullptr, nullptr, !wnd->IsVisible()))
        {
          wnd->SetVisibility(true);
        }
      }
    }

    void UI::ShowMenuWindows()
    {
      auto handleMultiWindowFn = [](ClassMeta* Class) -> void
      {
        for (int i = (int) (GetApp()->m_windows.size()) - 1; i >= 0; i--)
        {
          WindowPtr wnd = GetApp()->m_windows[i];
          if (wnd->Class() != Class)
          {
            continue;
          }

          String sId = "menuId" + std::to_string(i);
          ImGui::PushID(sId.c_str());
          ImGui::BeginGroup();
          bool vis = wnd->IsVisible();
          if (ImGui::Checkbox(wnd->m_name.c_str(), &vis))
          {
            wnd->SetVisibility(vis);
          }

          float width  = ImGui::CalcItemWidth();
          width       -= 50;

          ImGui::SameLine(width);
          if (ImGui::Button("x"))
          {
            bool canDelete = true;
            if (wnd->m_name == g_3dViewport)
            {
              canDelete = false;
            }
            else if (wnd->m_name == g_2dViewport)
            {
              canDelete = false;
            }
            else if (wnd->m_name == g_IsoViewport)
            {
              canDelete = false;
            }

            if (canDelete)
            {
              GetApp()->m_windows.erase(GetApp()->m_windows.begin() + i);
            }
          }
          ImGui::EndGroup();
          ImGui::PopID();
        }
      };

      if (ImGui::BeginMenu("Viewport"))
      {
        handleMultiWindowFn(EditorViewport::StaticClass());
        handleMultiWindowFn(EditorViewport2d::StaticClass());

        if (ImGui::MenuItem("Add Viewport"))
        {
          EditorViewportPtr vp = MakeNewPtr<EditorViewport>();
          vp->Init({640.0f, 480.0f});

          // A fresh Window starts hidden and the entry of this menu starts unchecked, so a window
          // added from here has to be made visible or it only appears once the user ticks it.
          vp->SetVisibility(true);

          GetApp()->m_windows.push_back(vp);
        }

        ImGui::EndMenu();
      }

      if (ImGui::BeginMenu("Asset Browser"))
      {
        handleMultiWindowFn(FolderWindow::StaticClass());

        if (ImGui::MenuItem("Add Browser"))
        {
          FolderWindowPtr wnd = MakeNewPtr<FolderWindow>();
          wnd->m_name         = g_assetBrowserStr + "##" + std::to_string(wnd->m_id);
          wnd->IterateFolders(true);

          // Same as the viewport above: an added browser shows up right away.
          wnd->SetVisibility(true);

          GetApp()->m_windows.push_back(wnd);
        }

        ImGui::EndMenu();
      }

      ImGui::Separator();

      ShowPersistentWindow<ConsoleWindow>(g_consoleStr);
      ShowPersistentWindow<OutlinerWindow>(g_outlinerStr);
      ShowPersistentWindow<PropInspectorWindow>(g_propInspector);
      ShowPersistentWindow<SimulationWindow>(g_simulationWindowStr);
      ShowPersistentWindow<EngineSettingsWindow>(g_engineSettingsStr);
      ShowPersistentWindow<StatsWindow>(g_statsView);
        ShowPersistentWindow<WorldSettingsWindow>(g_worldSettingsStr);
      ShowPersistentWindow<PluginWindow>(g_pluginWindow);
      ShowPersistentWindow<DopeSheetWindow>(g_dopeSheetStr);

      ImGui::Separator();

      if (ImGui::MenuItem("Reset Layout"))
      {
        TKAsyncTask(WorkerManager::MainThread, []() -> void { GetApp()->ResetUI(); });
      }

      if constexpr (TKDebug)
      {
        ImGui::Separator();

        if (!m_windowMenushowMetrics)
        {
          if (ImGui::MenuItem("Show Metrics"))
          {
            m_windowMenushowMetrics = true;
          }
        }

        if (!m_imguiSampleWindow)
        {
          if (ImGui::MenuItem("Imgui Sample"))
          {
            m_imguiSampleWindow = true;
          }
        }
      }
    }

    void UI::ShowMenuModules()
    {
      const ModuleMenuItemArray items = GetModuleMenuItems();
      if (items.empty())
      {
        return;
      }

      // Entries are grouped by module at draw time, in the order the modules
      // registered them. A module that registers nothing contributes no submenu,
      // and the top level menu does not exist when nothing is registered at all.
      StringArray modules;
      for (const ModuleMenuItem& item : items)
      {
        if (std::find(modules.begin(), modules.end(), item.m_module) == modules.end())
        {
          modules.push_back(item.m_module);
        }
      }

      if (!ImGui::BeginMenu("Modules"))
      {
        return;
      }

      for (const String& module : modules)
      {
        if (!ImGui::BeginMenu(module.c_str()))
        {
          continue;
        }

        for (const ModuleMenuItem& item : items)
        {
          if (item.m_module != module)
          {
            continue;
          }

          // An enabled predicate is a cheap per frame call by contract; a module
          // that needs something expensive has to cache it on its own side.
          const bool enabled   = item.m_enabled == nullptr ? true : item.m_enabled();
          const char* shortcut = item.m_shortcut.empty() ? nullptr : item.m_shortcut.c_str();

          // A checkbox draws its check mark from the module's state; picking either kind runs the action.
          const bool checked   = item.m_kind == ModuleMenuItemKind::Checkbox && item.m_checked != nullptr &&
                               item.m_checked();

          if (ImGui::MenuItem(item.m_label.c_str(), shortcut, checked, enabled))
          {
            item.m_action();
          }
        }

        ImGui::EndMenu();
      }

      ImGui::EndMenu();
    }

    void UI::ShowMenuProjects()
    {
      if (ImGui::MenuItem("New Project"))
      {
        StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("NewProject", true);
        inputWnd->m_inputVal          = "NewProject";
        inputWnd->m_inputLabel        = "Name";
        inputWnd->m_hint              = g_validLibraryNameRules;
        inputWnd->m_taskFn            = [](const String& val) { GetApp()->OnNewProject(val); };
        inputWnd->AddToUI();
      }

      if (ImGui::MenuItem("New Plugin"))
      {
        StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("NewPlugin", true);
        inputWnd->m_inputVal          = "NewPlugin";
        inputWnd->m_inputLabel        = "Name";
        inputWnd->m_hint              = g_validLibraryNameRules;
        inputWnd->m_taskFn            = [](const String& val) { GetApp()->OnNewPlugin(val); };
        inputWnd->AddToUI();
      }

      if (ImGui::BeginMenu("Open Project"))
      {
        for (const Project& project : GetApp()->m_workspace->m_projects)
        {
          if (ImGui::MenuItem(project.name.c_str()))
          {
            GetApp()->OpenProject(project);
          }
        }
        ImGui::EndMenu();
      }

      auto callPublisherForPlatformFn = [&](PublishPlatform publishPlatform, PublishConfig publishType)
      {
        if (!GetApp()->IsWorkspaceSane(true, true))
        {
          return;
        }

        if (publishPlatform == PublishPlatform::Android)
        {
          AndroidBuildWindowPtr androidBuildWindow = MakeNewPtr<AndroidBuildWindow>();
          androidBuildWindow->OpenBuildWindow(publishType);
        }
        else
        {
          GetApp()->m_publishManager->Publish(publishPlatform, publishType);
        }
      };

      auto choosePublishPlatformFn = [&](PublishPlatform publishPlatform, bool developBuild = true)
      {
        if (ImGui::MenuItem("Debug"))
        {
          callPublisherForPlatformFn(publishPlatform, PublishConfig::Debug);
        }

        AddTooltipToLastItem("Builds the project in Debug config with debug info.\nDoes not pack the resources if "
                             "there is a pack already.");

        if (developBuild)
        {
          if (ImGui::MenuItem("Develop"))
          {
            callPublisherForPlatformFn(publishPlatform, PublishConfig::Develop);
          }

          AddTooltipToLastItem("Builds the project in Release config with debug info.\nDoes not pack the resources if "
                               "there is a pack already.");
        }

        if (ImGui::MenuItem("Deploy"))
        {
          callPublisherForPlatformFn(publishPlatform, PublishConfig::Deploy);
        }

        AddTooltipToLastItem("Builds the project in Release config without debug info.\nPacks the resources.");

        ImGui::EndMenu();
      };

      if (ImGui::BeginMenu("Publish"))
      {
        // The pack settings and the pack action live together: the checkboxes decide what a publish
        // does, the action always packs right now, with the settings below it.
        if (ImGui::BeginMenu("Packer"))
        {
          App* app = GetApp();

          ImGui::MenuItem("Pack on Debug", nullptr, &app->m_packOnDebug);
          AddTooltipToLastItem("Pack the resources before a Debug publish.\nOff by default: a debug "
                               "iteration would repack tens of megabytes every time.");

          ImGui::MenuItem("Pack on Develop", nullptr, &app->m_packOnDevelop);
          AddTooltipToLastItem("Pack the resources before a Develop publish.");

          ImGui::MenuItem("Pack on Deploy", nullptr, &app->m_packOnDeploy);
          AddTooltipToLastItem("Pack the resources before a Deploy publish.\nOn by default: that is "
                               "the build that ships.");

          ImGui::Separator();

          ImGui::MenuItem("Compress textures", nullptr, &app->m_compressTextures);
          AddTooltipToLastItem("Encode the images that are not KTX2 containers yet while packing.\n"
                               "Off packs every image as it is on disk.");

          ImGui::Separator();

          if (ImGui::MenuItem("Pack Resources"))
          {
            GetApp()->PackResources();
          }

          AddTooltipToLastItem("Packs the project's resources now, with the settings above.");

          ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Web"))
        {
          choosePublishPlatformFn(PublishPlatform::Web);
        }

        if (ImGui::BeginMenu("Android"))
        {
          choosePublishPlatformFn(PublishPlatform::Android, false);
        }

        if (ImGui::BeginMenu("Linux"))
        {
          choosePublishPlatformFn(PublishPlatform::Linux);
        }

        if (ImGui::BeginMenu("Windows"))
        {
          choosePublishPlatformFn(PublishPlatform::Windows);
        }

        ImGui::EndMenu();
      }
    }

    void UI::ShowImportWindow()
    {
      static String load;
      if (!ImportData.ShowImportWindow || ImportData.Files.empty())
      {
        load.clear();
        return;
      }

      if (load.empty())
      {
        std::fstream importList;
        load = ConcatPaths({"importList.txt"});
        importList.open(load, std::ios::out);
        if (importList.is_open())
        {
          for (String& file : ImportData.Files)
          {
            if (GetApp()->CanImport(file))
            {
              importList << file + "\n";
            }
          }
        }
      }

      if (GetApp()->m_importSlient)
      {
        GetApp()->Import(load, ImportData.SubDir, ImportData.Overwrite);
        load.clear();
        ImportData.Files.clear();
        ImportData.ShowImportWindow = false;
        return;
      }

      ImGui::OpenPopup("Import");
      if (ImGui::BeginPopupModal("Import", NULL, ImGuiWindowFlags_AlwaysAutoResize))
      {
        String text;
        ImGui::Text("Import File:");
        for (size_t i = 0; i < ImportData.Files.size(); i++)
        {
          text = GetFileName(ImportData.Files[i]);
          ImGui::Text(" %s\n\n", text.c_str());
        }

        // An asset group of the unified view has no folder of its own, the import goes into the group.
        const bool groupView = ImportData.ActiveView->IsGroupView();
        text                 = groupView ? "Asset group " + ImportData.ActiveView->m_folder
                                         : GetRelativeResourcePath(ImportData.ActiveView->GetPath());
        ImGui::Text("Import Target: %s\n\n", text.c_str());
        ImGui::Separator();

        static StringArray fails;
        if (!ImportData.Files.empty() && fails.empty())
        {
          for (int i = (int) (ImportData.Files.size()) - 1; i >= 0; i--)
          {
            bool canImp = GetApp()->CanImport(ImportData.Files[i]);
            if (!canImp)
            {
              fails.push_back(ImportData.Files[i]);
              ImportData.Files.erase(ImportData.Files.begin() + i);
            }
          }
        }

        if (!fails.empty())
        {
          ImGui::Text("Following imports failed due to:\nFile format is not "
                      "supported\nSupported formats: fbx, glb, obj, png, hdri & jpg");
          for (String& file : fails)
          {
            ImGui::Text("%s", file.c_str());
          }
          ImGui::Separator();
        }

        // The import tool writes every asset type into its own layer and reads -t as the folder
        // inside that layer (Utils/Import/import.cpp, makeDest), while a "ToolKit" marker in
        // front of it selects the engine tree over the project tree (ToolKit::ProcessPath). Both
        // parts come from the view path, so the target is derived from it. A view opened on the
        // engine tree's own layer root carries the marker even when it is the current root, and
        // it has to keep targeting the engine: without that, dropping into the engine's Meshes
        // node asked for "-t Meshes" and nested Meshes/Meshes, Materials/Meshes, Prefabs/Meshes,
        // or fell back to the project tree.
        const String viewPath = ImportData.ActiveView->GetPath();
        const bool engineView = viewPath.rfind(DefaultPath(), 0) == 0;
        String importFolder;
        if (groupView)
        {
          // The group path is the folder inside every layer, which is exactly what -t takes.
          importFolder = ImportData.ActiveView->GetGroupPath();
        }
        else if (!ImportData.ActiveView->m_currRoot || engineView)
        {
          importFolder = StripResourceLayer(GetRelativeResourcePath(viewPath));
        }

        if (!ImportData.SubDir.empty())
        {
          if (!importFolder.empty())
          {
            importFolder += GetPathSeparatorAsStr();
          }
          importFolder += ImportData.SubDir;
        }

        ImportData.ActiveView->Refresh();
        for (int i = static_cast<int>(ImportData.Files.size()) - 1; i >= 0; --i)
        {
          const String& file = ImportData.Files[i];
          String ext;
          DecomposePath(file, nullptr, nullptr, &ext);

          if (SupportedImageFormat(ext) && groupView)
          {
            // Images are copied, not imported: they go to the group's folder in Textures.
            DirectoryEntry imageEntry(file);
            const String dst = ImportData.ActiveView->GetGroupTarget(imageEntry, nullptr);

            std::error_code copyEc;
            std::filesystem::create_directories(dst, copyEc);
            std::filesystem::copy(file, dst, std::filesystem::copy_options::overwrite_existing, copyEc);
            if (copyEc)
            {
              TK_ERR("Copying \"%s\" failed: %s", file.c_str(), copyEc.message().c_str());
              GetApp()->SetStatusMsg(g_statusFailed);
            }
            ImportData.Files.erase(ImportData.Files.begin() + i);
          }
          else if (SupportedImageFormat(ext))
          {
            String viewPath    = ImportData.ActiveView->GetPath();
            String texturePath = TexturePath("");
            // Remove last string (PathSeperator)
            texturePath.pop_back();
            if (viewPath.find(texturePath) != String::npos)
            {
              // All images are copied to the active subfolder of Textures
              const String& dst = ImportData.ActiveView->GetPath();
              std::filesystem::copy(file, dst, std::filesystem::copy_options::overwrite_existing);
            }
            else
            {
              GetApp()->SetStatusMsg(g_statusDropDiscarded);
              TK_ERR("File isn't imported because it's not dropped into Textures folder.");
            }
            ImportData.Files.erase(ImportData.Files.begin() + i);
          }
        }
        if (ImportData.Files.size() == 0)
        {
          ImGui::EndPopup();
          ImportData.ShowImportWindow = false;
          ImGui::CloseCurrentPopup();
          return;
        }

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
        ImGui::Checkbox("Override", &ImportData.Overwrite);
        ImGui::Checkbox("Optimize", &ImportData.optimize);
        AddTooltipToLastItem("Optimize the object to be imported.\nSometimes import may fail due to this operation. "
                             "In that case try without optimizations enabled.");
        ImGui::Checkbox("Compress textures", &ImportData.CompressTextures);
        AddTooltipToLastItem("Encode the imported images to KTX2 containers.\nOff copies them as they are.\n"
                             "This is the import's own switch; Publish -> Packer has its own.");
        ImGui::PushItemWidth(100);
        ImGui::InputFloat("Scale", &ImportData.Scale);
        ImGui::PopItemWidth();
        ImGui::PopStyleVar();

        ImGui::InputTextWithHint("Subdir", "optional", &ImportData.SubDir);
        if (ImGui::Button("OK", ImVec2(120, 0)))
        {
          if (GetApp()->Import(load, importFolder, ImportData.Overwrite) == -1)
          {
            // Fall back to search.
            ImGui::EndPopup();
            ImportData.ShowImportWindow = false;
            return;
          }

          load.clear();
          fails.clear();
          ImportData.Files.clear();
          ImportData.ShowImportWindow = false;
          ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 0)))
        {
          load.clear();
          fails.clear();
          ImportData.Files.clear();
          ImportData.ShowImportWindow = false;
          ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
      }
    }

    void UI::ShowSearchForFilesWindow()
    {
      if (!SearchFileData.showSearchFileWindow)
      {
        return;
      }

      ImGui::OpenPopup("SearchFile");
      if (ImGui::BeginPopupModal("SearchFile", NULL, ImGuiWindowFlags_AlwaysAutoResize))
      {
        static String buffer;
        float maxSize = 400.0f;
        ImGui::PushItemWidth(maxSize);
        ImGui::InputText("SearchPath", &buffer);
        ImGui::PopItemWidth();
        ImGui::SameLine();

        if (ImGui::Button("Add"))
        {
          if (!buffer.empty())
          {
            SearchFileData.searchPaths.push_back(buffer);
          }
        }

        ImGui::Separator();
        ImGui::Text("MissingFiles:");

        // Begin child window with height limit and scrollbar
        ImGui::BeginChild("MissingFilesChild", ImVec2(0, 400), true, ImGuiWindowFlags_HorizontalScrollbar);
        for (size_t i = 0; i < SearchFileData.missingFiles.size(); i++)
        {
          // Show the bare file name only. The list entry is an importer
          // output path (Temp/...) which is not what the user searches for.
          String name, ext;
          DecomposePath(SearchFileData.missingFiles[i], nullptr, &name, &ext);
          ImGui::Text("%s", (name + ext).c_str());
        }
        ImGui::EndChild();

        int itemCnt        = (int) SearchFileData.searchPaths.size();
        const char** items = new const char*[itemCnt];
        for (int i = 0; i < itemCnt; i++)
        {
          items[i]       = SearchFileData.searchPaths[i].c_str();
          float textSize = ImGui::CalcTextSize(items[i]).x;
          maxSize        = glm::max(textSize, maxSize);
        }

        ImGui::Separator();
        ImGui::Text("SearchPaths:");
        static int currItem = 0;
        ImGui::PushItemWidth(maxSize * 1.1f);
        ImGui::ListBox("##1", &currItem, items, itemCnt, 4);
        ImGui::PopItemWidth();
        SafeDelArray(items);

        if (ImGui::Button("Remove"))
        {
          if (currItem < itemCnt)
          {
            SearchFileData.searchPaths.erase(SearchFileData.searchPaths.begin() + currItem);
          }
        }

        if (ImGui::Button("Search", ImVec2(120, 0)))
        {
          String target = ImportData.SubDir;
          if (ImportData.ActiveView->IsGroupView())
          {
            const String& groupPath = ImportData.ActiveView->GetGroupPath();
            if (!groupPath.empty())
            {
              target = ImportData.SubDir.empty() ? groupPath : ConcatPaths({groupPath, ImportData.SubDir});
            }
          }
          else if (!ImportData.ActiveView->m_root)
          {
            target = ConcatPaths({ImportData.ActiveView->m_folder, ImportData.SubDir});
          }

          GetApp()->Import("", target, ImportData.Overwrite);
          ImportData.Files.clear();
          ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Abort", ImVec2(120, 0)))
        {
          ImportData.Files.clear();
          SearchFileData.missingFiles.clear();
          SearchFileData.showSearchFileWindow = false;
          ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
      }
    }

    void UI::HelpMarker(const String& key, const char* desc, float wait)
    {
      static std::unordered_map<String, float> helpTimers;
      if (helpTimers.find(key) == helpTimers.end())
      {
        helpTimers[key] = 0.0f;
      }
      float* elapsedHoverTime = &helpTimers[key];

      if (ImGui::IsItemHovered())
      {
        *elapsedHoverTime += ImGui::GetIO().DeltaTime;
        if (wait > *elapsedHoverTime)
        {
          return;
        }

        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(desc);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
      }
      else if (*elapsedHoverTime > 0.0f)
      {
        *elapsedHoverTime = 0.0f;
      }
    }

    void UI::ShowNewSceneWindow()
    {
      if (!m_showNewSceneWindow)
      {
        return;
      }

      ImGui::OpenPopup(g_newSceneStr.c_str());
      if (ImGui::BeginPopupModal(g_newSceneStr.c_str(), NULL, ImGuiWindowFlags_AlwaysAutoResize))
      {
        static String sceneName;

        ImGui::InputTextWithHint("Name", g_newSceneStr.c_str(), &sceneName);
        ImGui::SetItemDefaultFocus();

        if (ImGui::Button("OK", ImVec2(120, 0)))
        {
          GetApp()->OnNewScene(sceneName);
          m_showNewSceneWindow = false;
          ImGui::CloseCurrentPopup();
        }
        // ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 0)))
        {
          m_showNewSceneWindow = false;
          ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
      }
    }

    void UI::ShowBlocker()
    {
      if (!BlockerData.show)
      {
        return;
      }

      IVec2 wp;
      SDL_GetWindowPosition(g_window, &wp.x, &wp.y);

      ImGuiIO& io = ImGui::GetIO();
      ImGui::SetNextWindowPos(ImVec2(wp.x + io.DisplaySize.x * 0.5f, wp.y + io.DisplaySize.y * 0.5f),
                              ImGuiCond_Always,
                              ImVec2(0.5f, 0.5f));

      ImGui::OpenPopup("Blocker");
      if (ImGui::BeginPopupModal("Blocker",
                                 NULL,
                                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize))
      {
        CenteredText(BlockerData.message);

        // Show waiting dots.
        if (BlockerData.showWaitingDots)
        {
          static int dotCnt   = 0;
          static float lastEp = GetElapsedMilliSeconds();
          float elp           = GetElapsedMilliSeconds();

          String dots[4]      = {"   .   ", "   ..   ", "   ...   ", " "};
          CenteredText(dots[dotCnt]);

          // Add one more dot every 500ms.
          if (elp - lastEp > 500.0f)
          {
            lastEp = elp;
            dotCnt++;

            if (dotCnt > 3)
            {
              dotCnt = 0;
            }
          }
        }

        ImGui::EndPopup();
      }
    }

    bool UI::ButtonDecorless(StringView text, const Vec2& size)
    {
      ImGui::PushStyleColor(ImGuiCol_Button, Vec4());
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Vec4());
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, Vec4());
      bool res = ImGui::Button(text.data(), size);
      ImGui::PopStyleColor(3);
      return res;
    }

    bool UI::ImageButton(const char* id, void* textureId, const ImVec2& size, bool isRenderedImage)
    {
      if (isRenderedImage)
      {
        return ImGui::ImageButton(id, textureId, size, GetUVLL(), GetUVUR());
      }

      // Flip UV vertically to correct for OpenGL's bottom-left texture origin.
      return ImGui::ImageButton(id, textureId, size, ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
    }

    void UI::Image(void* textureId, const ImVec2& size) { ImGui::Image(textureId, size, GetUVLL(), GetUVUR()); }

    bool UI::ImageButtonDecorless(uint64 textureID, const Vec2& size)
    {
      ImGui::PushStyleColor(ImGuiCol_Button, Vec4());
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Vec4());
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, Vec4());

      char id[32];
      snprintf(id, sizeof(id), "##%llu", (unsigned long long) textureID);

      bool res = UI::ImageButton(id, ConvertUIntImGuiTexture(textureID), size);
      ImGui::PopStyleColor(3);

      return res;
    }

    bool UI::ToggleButton(uint64 textureID, const Vec2& size, bool pushState)
    {
      ImGuiStyle& style = ImGui::GetStyle();
      if (pushState)
      {
        ImGui::PushID(1);
        ImGui::PushStyleColor(ImGuiCol_Button, style.Colors[ImGuiCol_ButtonHovered]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, style.Colors[ImGuiCol_ButtonHovered]);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, style.Colors[ImGuiCol_ButtonHovered]);
      }

      bool newPushState = pushState;
      char id[32];
      snprintf(id, sizeof(id), "##%llu", (unsigned long long) textureID);
      if (UI::ImageButton(id, ConvertUIntImGuiTexture(textureID), size))
      {
        newPushState = !pushState; // If pressed toggle.
      }

      if (pushState)
      {
        ImGui::PopStyleColor(3);
        ImGui::PopID();
      }

      return newPushState;
    }

    bool UI::ToggleButton(const String& text, const Vec2& size, bool pushState)
    {
      ImGuiStyle& style = ImGui::GetStyle();
      if (pushState)
      {
        ImGui::PushID(1);
        ImGui::PushStyleColor(ImGuiCol_Button, style.Colors[ImGuiCol_ButtonHovered]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, style.Colors[ImGuiCol_ButtonHovered]);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, style.Colors[ImGuiCol_ButtonHovered]);
      }

      bool newPushState = pushState;
      if (ImGui::Button(text.c_str(), size))
      {
        newPushState = !pushState; // If pressed toggle.
      }

      if (pushState)
      {
        ImGui::PopStyleColor(3);
        ImGui::PopID();
      }

      return newPushState;
    }

    float g_centeredTextOffset = 0.0f;

    bool UI::BeginCenteredTextButton(const String& text, const String& id)
    {
      Vec2 min  = ImGui::GetWindowContentRegionMin();
      Vec2 max  = ImGui::GetWindowContentRegionMax();
      Vec2 size = max - min;

      ImGui::AlignTextToFramePadding();
      ImVec2 tSize         = ImGui::CalcTextSize(text.c_str());
      g_centeredTextOffset = (size.x - tSize.x) * 0.5f;
      ImGui::Indent(g_centeredTextOffset);

      String buttonText = text;
      if (!id.empty())
      {
        buttonText += "##" + id;
      }

      return ImGui::Button(buttonText.c_str());
    }

    void UI::EndCenteredTextButton()
    {
      ImGui::Indent(-g_centeredTextOffset);
      g_centeredTextOffset = 0.0f;
    }

    void UI::CenteredText(const String& text)
    {
      float windowWidth = ImGui::GetWindowSize().x;
      float textWidth   = ImGui::CalcTextSize(text.c_str()).x;

      ImGui::SetCursorPosX((windowWidth - textWidth) * 0.5f);
      ImGui::Text(text.c_str());
    }

    bool UI::SRGBColorEdit3(const StringView label, Vec3& rgbColor, int flags)
    {
      Vec3 srgb = glm::pow(rgbColor, Vec3(1.0f / 2.2f));
      if (ImGui::ColorEdit3(label.data(), &srgb.x, flags))
      {
        rgbColor = glm::pow(srgb, Vec3(2.2f));
        return true;
      }

      return false;
    }

    String UI::EntityTypeToIcon(ClassMeta* Class)
    {
      String icon                                                   = ICON_FA_CUBE ICON_SPACE;

      static std::unordered_map<String, String> EntityTypeToIconMap = {
          {Camera::StaticClass()->Name,           ICON_FA_VIDEO_CAMERA ICON_SPACE},
          {Audio::StaticClass()->Name,            ICON_FA_FILE_AUDIO ICON_SPACE  },
          {EntityNode::StaticClass()->Name,       ICON_FA_ARROWS ICON_SPACE      },
          {Prefab::StaticClass()->Name,           ICON_FA_CUBES ICON_SPACE       },
          {Sphere::StaticClass()->Name,           ICON_FA_CIRCLE ICON_SPACE      },

          {Light::StaticClass()->Name,            ICON_FA_LIGHTBULB ICON_SPACE   },
          {PointLight::StaticClass()->Name,       ICON_FA_LIGHTBULB ICON_SPACE   },
          {SpotLight::StaticClass()->Name,        ICON_FA_LIGHTBULB ICON_SPACE   },
          {DirectionalLight::StaticClass()->Name, ICON_FA_SUN ICON_SPACE         },

          {Sky::StaticClass()->Name,              ICON_FA_SKYATLAS ICON_SPACE    },
          {GradientSky::StaticClass()->Name,      ICON_FA_SKYATLAS ICON_SPACE    },
          {LightProbe::StaticClass()->Name,       ICON_FA_CUBE ICON_SPACE        },
          {ProbeZone::StaticClass()->Name,        ICON_FA_CUBE ICON_SPACE        },
          {ReflectionProbe::StaticClass()->Name,  ICON_FA_CIRCLE ICON_SPACE      },
      };

      auto entityIcon = EntityTypeToIconMap.find(Class->Name);
      if (entityIcon != EntityTypeToIconMap.end())
      {
        icon = entityIcon->second;
      }
      return icon;
    }

    void UI::ShowEntityTreeNodeContent(EntityPtr ntt)
    {
      String icon = UI::EntityTypeToIcon(ntt->Class());

      ImGui::SameLine();
      ImGui::Text((icon + ntt->GetNameVal()).c_str());

      // draw eye button for visibility
      ImGui::SameLine(ImGui::GetWindowWidth() - 65.0f);
      {
        icon          = ntt->GetVisibleVal() ? ICON_FA_EYE : ICON_FA_EYE_SLASH;
        float cursorY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(cursorY - 2.5f);
        ImGui::PushID((int) (ntt->GetIdVal()));
        if (UI::ButtonDecorless(icon, ImVec2(18.0f, 15.0f)))
        {
          ntt->SetVisibility(!ntt->GetVisibleVal(), true);
        }
        ImGui::PopID();
      }

      // draw lock button for locking and unlocking the entity
      ImGui::SameLine(ImGui::GetWindowWidth() - 40.0f);
      {
        icon          = ntt->GetTransformLockVal() ? ICON_FA_LOCK : ICON_FA_UNLOCK;
        float cursorY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(cursorY - 2.5f);
        ImGui::PushID((int) (ntt->GetIdVal()));
        if (UI::ButtonDecorless(icon, ImVec2(18.0f, 15.0f)))
        {
          ntt->SetTransformLock(!ntt->GetTransformLockVal(), true);
        }
        ImGui::PopID();
      }
    }

    bool UI::IsKeyboardCaptured() { return ImGui::GetIO().WantCaptureKeyboard; }

    void UI::AddTooltipToLastItem(const char* tip)
    {
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      {
        ImGui::SetItemTooltip(tip);
      }
    }

    ImVec2 UI::GetUVLL()
    {
      if constexpr (TKVulkan)
      {
        // In vulkan, we are using negatvie viewports, flip is not needed.
        return ImVec2(0.0f, 0.0f);
      }
      else
      {
        return ImVec2(0.0f, 1.0f);
      }
    }

    ImVec2 UI::GetUVUR()
    {
      if constexpr (TKVulkan)
      {
        // In vulkan, we are using negatvie viewports, flip is not needed.
        return ImVec2(1.0f, 1.0f);
      }
      else
      {
        return ImVec2(1.0f, 0.0f);
      }
    }

  } // namespace Editor
} // namespace ToolKit
