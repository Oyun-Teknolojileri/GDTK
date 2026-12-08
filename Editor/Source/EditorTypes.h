/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "EditorImGuiTextureCache.h"

#include <Types.h>

extern struct SDL_Window* g_window;
extern void* g_context;

#ifdef TK_WIN
  #if defined(TK_EDITOR_DLL_EXPORT)
    #define TK_EDITOR_API __declspec(dllexport)
  #else
    #define TK_EDITOR_API __declspec(dllimport)
  #endif
#else
  // Editor is a single executable on Linux, so there's no DLL import/export
  // to model. Mirror ToolKit's Platform.h and use default ELF visibility so
  // editor symbols stay usable from shared objects that link against them.
  #define TK_EDITOR_API __attribute__((visibility("default")))
#endif

namespace ToolKit
{
  namespace Editor
  {

    typedef std::shared_ptr<class AndroidBuildWindow> AndroidBuildWindowPtr;
    typedef std::shared_ptr<class PreviewViewport> PreviewViewportPtr;
    typedef std::shared_ptr<class EditorViewport> EditorViewportPtr;
    typedef std::vector<EditorViewportPtr> EditorViewportPtrArray;
    typedef std::vector<class EditorViewport*> EditorViewportRawPtrArray;
    typedef std::shared_ptr<class MaterialView> MaterialViewPtr;
    typedef std::shared_ptr<class MaterialWindow> MaterialWindowPtr;
    typedef std::shared_ptr<class SkeletonView> SkeletonViewPtr;
    typedef std::shared_ptr<class SkeletonWindow> SkeletonWindowPtr;
    typedef std::shared_ptr<class AnimationView> AnimationViewPtr;
    typedef std::shared_ptr<class AnimationWindow> AnimationWindowPtr;
    typedef std::shared_ptr<class DopeSheetView> DopeSheetViewPtr;
    typedef std::shared_ptr<class DopeSheetWindow> DopeSheetWindowPtr;
    typedef std::shared_ptr<class ConsoleWindow> ConsoleWindowPtr;
    typedef std::shared_ptr<class EditorBillboardBase> EditorBillboardPtr;
    typedef std::vector<EditorBillboardPtr> BillboardPtrArray;
    typedef std::vector<class EditorBillboardBase*> BillboardRawPtrArray;
    typedef std::shared_ptr<class SkyBillboard> SkyBillboardPtr;
    typedef std::shared_ptr<class LightBillboard> LightBillboardPtr;
    typedef std::shared_ptr<class LightProbeBillboard> LightProbeBillboardPtr;
    typedef std::shared_ptr<class ReflectionProbeBillboard> ReflectionProbeBillboardPtr;
    typedef std::shared_ptr<class EditorRenderer> EditorRendererPtr;
    typedef std::shared_ptr<class FolderWindow> FolderWindowPtr;
    typedef std::vector<class FolderWindow*> FolderWindowRawPtrArray;
    typedef std::vector<class View*> ViewRawPtrArray;
    typedef std::shared_ptr<class EditorScene> EditorScenePtr;
    typedef std::shared_ptr<class ThreePointLightSystem> ThreePointLightSystemPtr;
    typedef std::shared_ptr<class EditorDirectionalLight> EditorDirectionalLightPtr;
    typedef std::shared_ptr<class EditorPointLight> EditorPointLightPtr;
    typedef std::shared_ptr<class EditorSpotLight> EditorSpotLightPtr;
    typedef std::shared_ptr<class AnchorHandle> AnchorHandlePtr;
    typedef std::shared_ptr<class Anchor> AnchorPtr;
    typedef std::shared_ptr<class EditorCamera> EditorCameraPtr;
    typedef std::shared_ptr<class Gizmo> GizmoPtr;
    typedef std::shared_ptr<class Axis3d> Axis3dPtr;
    typedef std::shared_ptr<class Cursor> CursorPtr;
    typedef std::shared_ptr<class GridFragmentShader> GridFragmentShaderPtr;
    typedef std::shared_ptr<class Grid> GridPtr;
    typedef std::vector<class Action*> ActionRawPtrArray;
    typedef std::shared_ptr<class GizmoPass> GizmoPassPtr;
    typedef std::shared_ptr<class PropInspectorWindow> PropInspectorWindowPtr;
    typedef std::shared_ptr<class EngineSettingsWindow> RenderSettingsWindowPtr;
    typedef std::shared_ptr<class SimulationWindow> SimulationWindowPtr;
    typedef std::shared_ptr<class StatsWindow> StatsWindowPtr;
    typedef std::shared_ptr<class StatusBar> StatusBarPtr;
    typedef std::shared_ptr<class OutlinerWindow> OutlinerWindowPtr;
    typedef std::shared_ptr<class PluginSettingsWindow> PluginSettingsWindowPtr;
    typedef std::shared_ptr<class PluginWindow> PluginWindowPtr;
    typedef std::shared_ptr<class MultiChoiceCraeteWindow> MultiChoiceCraeteWindowPtr;
    typedef std::shared_ptr<class StatusBar> StatusBarPtr;
    typedef std::shared_ptr<struct DynamicMenu> DynamicMenuPtr;
    typedef std::vector<DynamicMenuPtr> DynamicMenuPtrArray;
    typedef std::shared_ptr<class Window> WindowPtr;
    typedef std::vector<WindowPtr> WindowPtrArray;
    typedef std::shared_ptr<class EditorCanvas> EditorCanvasPtr;

    typedef std::function<void(int)> SysCommandDoneCallback;
    // SysCommandExecutionFn takes a tokenized argv. argv[0] is the
    // executable (typically an absolute path); the rest are the
    // arguments. The executor (PlatformHelpers::SysComExec) does
    // its own platform-appropriate escaping -- callers do not
    // need to pre-quote or pre-escape anything.
    typedef std::function<int(const StringArray&, bool, bool, SysCommandDoneCallback)> SysCommandExecutionFn;
    typedef std::function<void(const StringView)> ShellOpenDirFn;

    // UI Strings
    const String g_consoleStr("Console");
    const String g_assetBrowserStr("Asset Browser");
    const String g_outlinerStr("Outliner");
    const String g_propInspector("Property Inspector");
    const String g_engineSettingsStr("Engine Settings");
const String g_worldSettingsStr("World Settings");
    const String g_statsView("Statistics");
    const String g_matInspector("Material Inspector");
    const String g_dopeSheetStr("Dope Sheet");
    const String g_simulationWindowStr("Simulation");
    const String g_pluginWindow("Plugins");
    const String g_memoStr("Mem");
    const String g_errorStr("Err");
    const String g_warningStr("Wrn");
    const String g_successStr("Suc");
    const String g_commandStr("#");
    const String g_newSceneStr("New Scene");
    const String g_viewportStr("Viewport");
    const String g_2dViewport("2D Viewport");
    const String g_3dViewport("3D Viewport");
    const String g_IsoViewport("ISO Viewport");
    const String g_simulationViewStr("Simulation Viewport");
    const String g_uiLayoutFile("UILayout.ini");
    const String g_editorSettingsFile("Editor.settings");
    const String g_statusNoTerminate("#nte"); //!< Keep the status message with progress indicator.
    const String g_statusBar("Status Bar");

    // Status messages.
    const String g_statusOk("OK");
    const String g_statusSceneSaved("Scene saved");
    const String g_statusGameIsPlaying("Game is playing");
    const String g_statusGameIsResumed("Game is resumed");
    const String g_statusGameIsPaused("Game is paused");
    const String g_statusGameIsStopped("Game is stopped");
    const String g_statusCompiling("Compiling");
    const String g_statusCompileFailed("Compile failed");
    const String g_statusCmakeBuildFailed("CMake build failed");
    const String g_statusCmakeGenerateFailed("CMake generate failed");
    const String g_statusCompiled("Compiled");
    const String g_statusNo3dViewports("No 3D viewports !");
    const String g_statusNo2dViewports("No 2D viewports !");
    const String g_statusDropDiscarded("Drop discarded");
    const String g_statusLoading("Loading");
    const String g_statusComplate("Complate");
    const String g_statusRemoved("Removed");
    const String g_statusFailed("Failed");
    const String g_statusSucceeded("Succeeded");
    const String g_statusMaterialComponentAdded("MaterialComponent added.");
    const String g_statusMaxZoom("Max zoom");
    const String g_statusMinZoom("Min zoom");
    const String g_statusEntitiesCopied("Entities copied");
    const String g_statusInvalidCharater("Invalid character");
    const String g_statusPublishing("Publishing");
    const String g_statusPacking("Packing");

    // Colors and materials.
    // Reversed gamma correction for all colors
    const String g_gridMaterialName("TK_EDITOR_GRID");
    const Vec3 g_gridAxisBlue                  = Vec3(0.196f, 0.541f, 0.905f);
    const Vec3 g_gridAxisRed                   = Vec3(0.89f, 0.239f, 0.341f);
    const Vec3 g_gridAxisGreen                 = Vec3(0.537f, 0.831f, 0.07f);
    const Vec3 g_gizmoRed                      = Vec3(0.89f, 0.239f, 0.341f);
    const Vec3 g_gizmoGreen                    = Vec3(0.537f, 0.831f, 0.07f);
    const Vec3 g_gizmoBlue                     = Vec3(0.196f, 0.541f, 0.905f);
    const Vec3 g_cameraGizmoColor              = Vec3(0.0f);
    const Vec3 g_lightGizmoColor               = Vec3(0.0f);
    const Vec3 g_environmentGizmoColor         = Vec3(0.0f);
    /** Cyan enough to read against the night scenes the probe volumes are baked for. */
    const Vec3 g_lightProbeGizmoColor          = Vec3(0.35f, 0.8f, 1.0f);
    /** Collision shape of a static physics body. */
    const Vec3 g_physicsStaticColor            = Vec3(0.3f, 0.9f, 0.4f);
    /** Collision shape of a kinematic physics body, the ones code moves. */
    const Vec3 g_physicsKinematicColor         = Vec3(1.0f, 0.6f, 0.15f);
    /** Collision shape of a disabled physics body, which the solver ignores. */
    const Vec3 g_physicsDisabledColor          = Vec3(0.5f);
    const Vec3 g_gizmoLocked                   = Vec3(0.3f);
    const std::vector<Vec3> g_gizmoColor       = {g_gizmoRed, g_gizmoGreen, g_gizmoBlue};
    const Vec4 g_wndBgColor                    = Vec4(0.007024517f, 0.00959683f, 0.018735119f, 1.0f);

    const Vec4 g_selectBoxWindowColor          = Vec4(0.4f, 0.4f, 0.4f, 0.4f);
    const Vec4 g_selectBoxBorderColor          = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    const Vec4 g_selectHighLightPrimaryColor   = Vec4(1.0f, 0.627f, 0.156f, 1.0f);
    const Vec4 g_selectHighLightSecondaryColor = Vec4(0.898f, 0.352f, 0.031f, 1.0f);

    const Vec3 g_anchorColor                   = Vec3(1.f);
    const Vec4 g_anchorGuideLineColor          = Vec4(0.032276204f, 0.681419299f, 0.681419299f, 0.456263458f);

    const Vec4 g_consoleErrorColor             = Vec4(1.0f, 0.4f, 0.4f, 1.0f);
    const Vec4 g_consoleCommandColor           = Vec4(1.0f, 0.8f, 0.6f, 1.0f);
    const Vec4 g_consoleWarningColor           = Vec4(0.9f, 0.8f, 0.1f, 1.0f);
    const Vec4 g_consoleSuccessColor           = Vec4(0.4f, 0.94f, 0.4f, 1.0f);
    const Vec4 g_consoleMemoColor              = Vec4(0.7f, 0.7f, 0.7f, 1.0f);

    // Light theme variants. The defaults above are tuned for dark themes
    // (bright text on a dark background); these are dark text on white.
    const Vec4 g_consoleErrorColorLight        = Vec4(0.72f, 0.12f, 0.12f, 1.0f);
    const Vec4 g_consoleCommandColorLight      = Vec4(0.62f, 0.33f, 0.08f, 1.0f);
    const Vec4 g_consoleWarningColorLight      = Vec4(0.62f, 0.50f, 0.00f, 1.0f);
    const Vec4 g_consoleSuccessColorLight      = Vec4(0.05f, 0.48f, 0.05f, 1.0f);
    const Vec4 g_consoleMemoColorLight         = Vec4(0.30f, 0.30f, 0.30f, 1.0f);

    // Profiler / stats heat-map mid threshold. Sits between the warning
    // (yellow) and error (red) severities and has no console equivalent, so
    // it keeps its own pair of theme variants.
    const Vec4 g_consoleOrangeColor          = Vec4(1.0f, 0.5f, 0.0f, 1.0f);
    const Vec4 g_consoleOrangeColorLight     = Vec4(0.70f, 0.33f, 0.0f, 1.0f);

    // Fixed line number gutter of the console log.
    const Vec4 g_consoleGutterColor          = Vec4(0.55f, 0.55f, 0.55f, 1.0f);
    const Vec4 g_consoleGutterColorLight     = Vec4(0.35f, 0.35f, 0.35f, 1.0f);

    /**
     * Semantic editor colors. UI::GetColor() resolves the theme aware
     * variant for the current theme, so callers never pick dark/light
     * variants themselves.
     */
    /** Render modes of an editor viewport. Each viewport carries its own (EditorViewport::m_litMode). */
    enum class EditorLitMode
    {
      /**
       * Uses editor lights which is a three point lighting system attached to
       * camera. Always lit where the viewport camera looks at.
       */
      EditorLit,
      /** Uses lights in the scene with all rendering features enabled. */
      FullyLit,
      /** Shows lighting result with a white material assigned to all objects. */
      Lighing,
      Albedo,
      Normal,
      Metallic,
      Roughness,
      /** Renders scene exactly as in game. */
      Game
    };

    enum class EditorColor
    {
      ConsoleError,
      ConsoleCommand,
      ConsoleWarning,
      ConsoleSuccess,
      ConsoleMemo,
      ConsoleOrange,
      ConsoleGutter,
      Count
    };

    const Vec4 g_blueTintButtonColor           = Vec4(0.043f, 0.173f, 0.325f, 1.0f);
    const Vec4 g_blueTintButtonHoverColor      = Vec4(0.032f, 0.208f, 0.456f, 1.0f);
    const Vec4 g_blueTintButtonActiveColor     = Vec4(0.018f, 0.247f, 0.612f, 1.0f);

    const Vec4 g_greenTintButtonColor          = Vec4(0.0949f, 0.325f, 0.044f, 1.0f);
    const Vec4 g_greenTintButtonHoverColor     = Vec4(0.099f, 0.456f, 0.032f, 1.0f);
    const Vec4 g_greenTintButtonActiveColor    = Vec4(0.095f, 0.612f, 0.018f, 1.0f);

    const Vec4 g_redTintButtonColor            = Vec4(0.325f, 0.043f, 0.043f, 1.0f);
    const Vec4 g_redTintButtonHoverColor       = Vec4(0.456f, 0.032f, 0.032f, 1.0f);
    const Vec4 g_redTintButtonActiveColor      = Vec4(0.612f, 0.018f, 0.018f, 1.0f);

    // Editor settings.
    const size_t g_maxUndoCount                = 50;
    const UVec2 g_max2dGridSize(100 * 100 * 2);

// In the Vulkan build the editor wraps every texture handed to ImGui in a cached descriptor set,
// so Convert2ImGuiTexture defers to the editor-side cache instead of the raw GL handle. The
// uint-overload assumes the caller already converted the texture via the cache (or Acquire) and
// just casts the opaque uint64 to ImTextureID.
#ifdef TK_VULKAN
  #define Convert2ImGuiTexture(TexturePtr)                                                                             \
    (void*) (uintptr_t) ::ToolKit::Editor::EditorImGuiTextureCache::Acquire(TexturePtr)
#else
  #define Convert2ImGuiTexture(TexturePtr) (void*) (uintptr_t) Renderer::GetNativeTextureHandle(TexturePtr)
#endif

#define ConvertUIntImGuiTexture(uint) (void*) (uintptr_t) (uint)

  } // namespace Editor
} // namespace ToolKit
