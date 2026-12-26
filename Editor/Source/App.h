/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "DynamicMenu.h"
#include "EditorRenderer.h"
#include "EditorMouseLock.h"
#include "EditorTypes.h"
#include "LightmapBaker.h"
#include "SimulationWindow.h"
#include "Thumbnail.h"
#include "Workspace.h"

namespace ToolKit
{
  namespace Editor
  {

    class TK_EDITOR_API App : Serializable
    {
     public:
      App(int windowWidth, int windowHeight);
      virtual ~App();

      void Init();
      void Destroy();
      void Frame(float deltaTime);
      void OnResize(uint width, uint height);
      void OnNewScene(const String& name);
      void OnSaveScene();
      void OnSaveAsScene();

      /**
       * Saves `scene` after a bake applied its result, so the scene names the new bake file: a bake
       * left unsaved was lost on the next Stop (which reloads the scene from disk) and never reached a
       * packed build. Skipped, with the reason logged, when `scene` is not the scene being edited, the
       * game is running (the scene holds play state then) or the scene has no file of its own yet.
       * @param what Which bake, for the log line.
       * @return True when the scene was written.
       */
      bool SaveSceneAfterBake(const ScenePtr& scene, const String& what);
      void OnQuit();
      void OnNewProject(const String& name);
      void OnNewPlugin(const String& name);
      void SetGameMod(const GameMod mod);

      /** Compiles the plugin with the given name. */
      void CompilePlugin(const String& name, bool gamePlugin, bool isAsync = true);

      /** Loads / reloads the project's game plugin. */
      void LoadGamePlugin();

      /** Loads project's plugins saved as loaded within the editor. */
      void LoadProjectPlugins();

      /** States if the compiler is compiling a plugin. */
      bool IsCompiling();

      EditorScenePtr GetCurrentScene();
      void SetCurrentScene(const EditorScenePtr& scene);
      void FocusEntity(EntityPtr entity);

      /**
       * Clears all the data cached for current project / scene. Required to clear
       * all referenced objects before switching projects or stopping the play session.
       */
      void ClearSession(bool flushRenderTasks = true);

      /**
       * Clears all the objects created in PIE session.
       */
      void ClearPlayInEditorSession();

      /**
       * Executes the given system command.
       * @param cmd utf-8 formatted command string to execute.
       * @param async states that if the command will be run async or not.
       * @param showConsole states that the console that executes the cmd will
       * be shown or not.
       * @param callback function to call when the operation completed.
       * @return 0 if command can be started successfully.
       */
      int ExecSysCommand(const StringArray& argv,
                         bool async,
                         bool showConsole,
                         /**
                          * Callback function upon completion of the system command.
                          * @param int is the return value of the cmd.
                          */
                         SysCommandDoneCallback callback = nullptr);

      // UI.
      void ResetUI();
      void DeleteWindows();

      // Import facilities.
      int Import(const String& fullPath, const String& subDir, bool overwrite);
      bool CanImport(const String& fullPath);
      void ManageDropfile(const StringView& fileName);

      // Workspace.
      //////////////////////////////////////////

      /** Open the given scene without blocking the editor. */
      void OpenSceneAsync(const String& fullPath);
      void MergeScene(const String& fullPath);
      void LinkScene(const String& fullPath);
      void ApplyProjectSettings(bool setDefaults);

      /** Writes the Config/Editor.settings of the open project now, instead of when the editor closes. */
      void SaveEditorSettings();
      bool OpenProject(const Project& project);
      void PackResources();
      void SaveAllResources();

      bool IsWorkspaceSane(bool checkProject, bool reportError) const;

      /** Project and plugin names must be valid C++ library names. Performs the check.  */
      bool IsValidCppLibraryName(const String& name);

      // UI.
      //////////////////////////////////////////

      WindowPtr GetActiveWindow();
      EditorViewportPtr GetActiveViewport();
      EditorViewportPtr GetViewport(const String& name);
      ConsoleWindowPtr GetConsole();
      FolderWindowRawPtrArray GetAssetBrowsers();
      OutlinerWindowPtr GetOutliner();
      PropInspectorWindowPtr GetPropInspector();
      RenderSettingsWindowPtr GetEngineSettingsWindow();
      StatsWindowPtr GetStatsWindow();
      PluginWindowPtr GetPluginWindow();

      /** Returns the dope sheet window, or nullptr when it has not been opened yet. */
      DopeSheetWindowPtr GetDopeSheet();

      template <typename T>
      std::shared_ptr<T> GetWindow(const String& name)
      {
        for (WindowPtr wnd : m_windows)
        {
          if (T* casted = wnd->As<T>())
          {
            if (casted->m_name == name)
            {
              return Cast<T>(wnd);
            }
          }
        }

        return nullptr;
      }

      template <typename T>
      std::vector<T*> GetAllWindows(const String& name)
      {
        std::vector<T*> list;
        for (WindowPtr wnd : m_windows)
        {
          if (T* casted = wnd->As<T>())
          {
            String nameWithoutId = casted->m_name.substr(0, casted->m_name.find_first_of('#'));
            if (nameWithoutId == name)
            {
              list.push_back(casted);
            }
          }
        }
        return list;
      }

      template <typename T>
      std::shared_ptr<T> CreateOrRetrieveWindow(const String& name = String())
      {
        if (T::StaticClass()->IsSublcassOf(Window::StaticClass()))
        {
          for (WindowPtr wnd : m_windows)
          {
            if (T* wndCasted = wnd->As<T>())
            {
              if (wnd->m_name == name)
              {
                return Cast<T>(wnd);
              }
            }
          }

          std::shared_ptr<T> wnd = MakeNewPtr<T>();
          wnd->m_name            = name;
          wnd->SetVisibility(false);
          m_windows.push_back(wnd);
          return wnd;
        }

        return nullptr;
      }

      void ReInitViewports();

      void HideGizmos();
      void ShowGizmos();
      void SetStatusMsg(const String& msg);
      String GetStatusMsg();

      // Simulation
      EditorViewportPtr GetSimulationViewport();
      void UpdateSimulation();
      float GetDeltaTime();

     protected:
      XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
      XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;
      void DeserializeWindows(XmlNode* parent);

     private:
      /**
       * Applies the engine wide consequences of a simulation state: the work
       * that is the same for every project and therefore belongs to no plugin.
       * Engine services that run on their own (the animation player) follow the
       * simulation state from here, so a project's OnPlay / OnPause / OnResume /
       * OnStop handlers stay free for its own, game specific work.
       */
      void ApplySimulationServices(GameMod state);

      void CreateSimulationViewport();
      void AssignManagerReporters();
      void CreateAndSetNewScene(const String& name);
      void CreateEditorEntities();
      void DestroyEditorEntities();
      void CreateNewScene();

      /**
       * Sizes the editor window to the geometry the loaded project settings were left with: the
       * client size the window had while it was not maximized, plus the maximized state, which
       * Editor/Source/main.cpp applies once the window is shown and resizable. Only a start uses
       * this; a project switch keeps the window the user is working in.
       */
      void RestoreWindowGeometry();

     public:
      // UI elements.
      WindowPtrArray m_windows; //!< Persistent windows that get serialized with editor.

      // Editor variables.
      float m_camSpeed                     = 8.0; // Meters per sec.
      float m_mouseSensitivity             = 0.08f;
      ThumbnailManager* m_thumbnailManager = nullptr;
      // Simulator settings.
      EditorViewportPtr m_simulationViewport;
      SimulationSettings m_simulatorSettings;
      UVec2 m_displayBounds; //!< Maximum primary display size. Other windows may be different.

      // Publisher.
      class PublishManager* m_publishManager = nullptr;

      // Editor objects.
      GridPtr m_grid;
      GridPtr m_2dGrid;
      Axis3dPtr m_origin;
      CursorPtr m_cursor;
      GizmoPtr m_gizmo;
      AnchorPtr m_anchor;
      EntityPtrArray m_perFrameDebugObjects;
      Arrow2dPtr m_dbgArrow;
      LineBatchPtr m_dbgFrustum;

      // Editor states.
      int m_fps                                = 0;
      uint m_totalFrameCount                   = 0;
      bool m_showPickingDebug                  = false;
      bool m_showStateTransitionsDebug         = false;
      bool m_showOverlayUI                     = true;
      bool m_showOverlayUIAlways               = true;
      bool m_importSlient                      = false;
      bool m_showSelectionBoundary             = false;
      bool m_showDirectionalLightShadowFrustum = false;
      bool m_showSceneBoundary                 = false;
      bool m_showBVHNodes                      = false;
      bool m_selectEffectingLights             = false;
      bool m_windowMaximized                   = false;

      /**
       * Publish -> Packer settings, persisted in the project's Config/Editor.settings.
       *
       * A publish packs the resources when the setting for its config says so; Deploy is the build
       * that ships, so it packs by default, while Debug and Develop are the iterations where
       * repacking tens of megabytes on every run is the time nobody gets back.
       */
      bool m_packOnDebug          = false;
      bool m_packOnDevelop        = false;
      bool m_packOnDeploy         = true;
      /** Encode the images that are not KTX2 containers yet while packing. */
      bool m_compressTextures = true;
      /**
       * Client size the editor window has while it is not maximized. A maximized window reports the
       * screen size, so this is the size the window comes back with and the one that gets saved.
       */
      UVec2 m_windowSize;
      /** Client size the loaded project settings record, applied by App::RestoreWindowGeometry. */
      UVec2 m_recordedWindowSize;
      /** Whether the loaded project settings say the window was maximized. */
      bool m_recordedWindowMaximized         = false;
      byte m_showGraphicsApiErrors           = 0;
      TransformationSpace m_transformSpace   = TransformationSpace::TS_WORLD;
      GameMod m_gameMod                      = GameMod::Stop;
      SysCommandExecutionFn m_sysComExecFn   = nullptr;
      ShellOpenDirFn m_shellOpenDirFn        = nullptr;
      EditorViewportPtr m_lastActiveViewport = nullptr;
      WorkspacePtr m_workspace;

      // Snap settings.
      bool m_snapsEnabled = false; // Delta transforms.
      float m_moveDelta   = 0.25f;
      float m_rotateDelta = 15.0f;
      float m_scaleDelta  = 0.5f;

      /**
       * Bakes the current scene's lightmaps from its LightmapSettings. Ticked by Frame, shut down in
       * Destroy while the engine is still alive.
       */
      LightmapBaker m_lightmapBaker;

      /** Lets a game in play mode lock the mouse to the simulation viewport. */
      EditorMouseLock m_mouseLock;

     private:

      // Internal states.
      bool m_onQuit      = false;
      float m_deltaTime  = 0.0f;
      bool m_isCompiling = false;

      mutable String m_statusMsg;
      Mutex m_statusMsgMutex;
    };

    // Accessor functions for the App class.
    ThumbnailManager* GetThumbnailManager();

  } // namespace Editor
} // namespace ToolKit

/** Provides editor access to plugins. */
extern "C" TK_EDITOR_API ToolKit::Editor::App* TK_STDCAL GetApp();