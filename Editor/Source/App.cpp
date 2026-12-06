/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "App.h"

#include "AndroidBuildWindow.h"
#include "ComponentView.h"
#include "ConsoleWindow.h"
#include "DopeSheetView.h"
#include "EditorBackendBindings.h"
#include "EditorCamera.h"
#include "EditorLightmapSettingsComponent.h"
#include "EditorMetaKeys.h"
#include "EditorViewport.h"
#include "EditorViewport2d.h"
#include "EngineSettingsWindow.h"
#include "Grid.h"
#include "OutlinerWindow.h"
#include "OverlayUI.h"
#include "PluginWindow.h"
#include "PopupWindows.h"
#include "PropInspectorWindow.h"
#include "StatsWindow.h"
#include "StatusBar.h"

#include <DirectionComponent.h>
#include <FileManager.h>
#include <Mesh.h>
#include <PluginManager.h>
#include <Resource.h>
#include <SDL.h>
#include <Stats.h>
#include <UIManager.h>

extern ToolKit::Editor::App* g_app; // Defined in main cpp to provide global handle for app.
extern bool g_running;              // Defined in main cpp that controls the main loop's life time.

extern "C" TK_EDITOR_API ToolKit::Editor::App* TK_STDCAL GetApp() { return g_app; };

namespace ToolKit
{
  namespace Editor
  {

    App::App(int windowWidth, int windowHeight)
    {
      m_workspace = std::make_shared<Workspace>();
      m_workspace->Init();

      UI::Init();

      m_displayBounds    = UVec2(windowWidth, windowHeight);
      m_cursor           = nullptr;
      RenderSystem* rsys = GetRenderSystem();
      rsys->SetAppWindowSize((uint) windowWidth, (uint) windowHeight);

      // The size the window starts with, replaced by the one the project settings record as soon as
      // App::RestoreWindowGeometry runs.
      m_windowSize              = UVec2(windowWidth, windowHeight);
      m_recordedWindowSize      = m_windowSize;
      m_windowMaximized         = false;
      m_recordedWindowMaximized = false;

      SetStatusMsg(g_statusOk);
      m_publishManager = new PublishManager();
    }

    App::~App() {}

    void App::Init()
    {
      ImplementMetaKeys();
      AssignManagerReporters();
      CreateEditorEntities();

      ModManager::GetInstance()->Init();
      ModManager::GetInstance()->SetMod(true, ModId::Select);
      ActionManager::GetInstance()->Init();

      // The scene of a project is recorded inside the project, in its own
      // Config/Editor.settings, which ApplyProjectSettings reads below. So the scene is
      // not known yet at this point: for a project show the dummy scene and let the
      // recorded scene load async, then fall back to a new scene when the project has
      // none recorded. Without a project there is nothing to restore.
      const bool hasProject = !m_workspace->GetActiveProject().name.empty();
      if (!hasProject)
      {
        CreateNewScene();
      }
      else
      {
        if (SceneManager* sceneMan = GetSceneManager())
        {
          ScenePtr defaultScene = sceneMan->Create<Scene>(ScenePath("Empty" + SCENE, true));
          sceneMan->SetCurrentScene(defaultScene);
        }
      }

      ApplyProjectSettings(false);

      // The editor window comes back with the geometry the project was left with. A project switch
      // does not do this again: the window the user is working in stays where it is.
      RestoreWindowGeometry();

      if (hasProject && m_workspace->GetActiveProject().scene.empty())
      {
        CreateNewScene();
      }

      if (!CheckFile(m_workspace->GetActiveWorkspace()))
      {
        StringInputWindowPtr wsDir = MakeNewPtr<StringInputWindow>("Set Workspace Directory##SetWsdir", false);
        wsDir->m_hint              = "User/Documents/ToolKit";
        wsDir->m_inputLabel        = "Workspace Directory";
        wsDir->m_name              = "Set Workspace Directory";
        wsDir->AddToUI();

        wsDir->m_taskFn = [](const String& val) -> void
        {
          String cmd = "SetWorkspaceDir --path \"" + val + "\"";
          g_app->GetConsole()->ExecCommand(cmd);
        };
      }
      else
      {
        m_workspace->RefreshProjects();
      }

      m_simulatorSettings.Resolution = EmulatorResolution::Custom;
      m_thumbnailManager             = new ThumbnailManager();
      GetRenderSystem()->SetClearColor(g_wndBgColor);
    }

    void App::DestroyEditorEntities()
    {
      // Editor objects.
      m_2dGrid = nullptr;
      m_grid   = nullptr;
      m_origin = nullptr;
      m_cursor = nullptr;
      m_gizmo  = nullptr;
      m_anchor = nullptr;

      if (m_dbgArrow)
      {
        GetCurrentScene()->RemoveEntity(m_dbgArrow->GetIdVal());
        m_dbgArrow = nullptr;
      }
      if (m_dbgFrustum)
      {
        GetCurrentScene()->RemoveEntity(m_dbgFrustum->GetIdVal());
        m_dbgFrustum = nullptr;
      }

      m_perFrameDebugObjects.clear();
    }

    void App::CreateNewScene()
    {
      String sceneName = "NewScene" + SCENE;
      String file      = CreateIncrementalFileFullPath(ScenePath(sceneName), " ");
      DecomposePath(file, nullptr, &sceneName, nullptr);

      EditorScenePtr scene = MakeNewPtr<EditorScene>();
      scene->SetFile(file);
      scene->m_name     = sceneName + SCENE;
      scene->m_newScene = true;
      SetCurrentScene(scene);
    }

    void App::ImplementMetaKeys()
    {
      if (ObjectFactory* objFactory = GetObjectFactory())
      {
        // Action to take when a class with given metakey is registered.
        auto registerMeta = [this](StringView metaKeyValue, StringArray& metaKeyValueArray)
        {
          if (std::find(metaKeyValueArray.begin(), metaKeyValueArray.end(), metaKeyValue) == metaKeyValueArray.end())
          {
            // Add key values and construct menus. Effectively add new classes to dynamic menus.
            metaKeyValueArray.push_back(String(metaKeyValue));
            ReconstructDynamicMenus();
          }
        };

        // Action to take when a class with given metakey is unregistered.
        auto unregisterMeta = [this](StringView metaKeyValue, StringArray& metaKeyValueArray)
        {
          for (int i = (int) (metaKeyValueArray.size()) - 1; i >= 0; i--)
          {
            if (metaKeyValueArray[i] == metaKeyValue)
            {
              // Remove key values and construct menus. Effectively drop registered class from dynamic menus.
              metaKeyValueArray.erase(metaKeyValueArray.begin() + i);
              ReconstructDynamicMenus();
            }
          }
        };

        struct MetaBinding
        {
          StringView metaKey;
          StringArray* metaKeyValueArray;
        };

        std::array<MetaBinding, 2> metaBindings = {
            {{EntityMenuMetaKey, &m_customObjectMetaValues}, {ComponentMenuMetaKey, &m_customComponentMetaValues}}
        };

        for (auto& binding : metaBindings)
        {
          objFactory->m_metaProcessorRegisterMap[binding.metaKey] =
              [this, listPtr = binding.metaKeyValueArray, registerMeta](StringView metaKeyVal)
          { registerMeta(metaKeyVal, *listPtr); };

          objFactory->m_metaProcessorUnRegisterMap[binding.metaKey] =
              [this, listPtr = binding.metaKeyValueArray, unregisterMeta](StringView metaKeyVal)
          { unregisterMeta(metaKeyVal, *listPtr); };
        }
      }
    }

    void App::RegisterLightmapBake(const EditorLightmapSettingsComponentPtr& component)
    {
      for (const std::weak_ptr<EditorLightmapSettingsComponent>& bake : m_lightmapBakes)
      {
        if (bake.lock() == component)
        {
          return;
        }
      }
      m_lightmapBakes.push_back(component);
    }

    void App::Destroy()
    {
      m_lightmapBakes.clear();

      // UI.
      DeleteWindows();

      DestroyEditorEntities();

      if (EditorScenePtr currentScene = GetCurrentScene())
      {
        currentScene->Destroy(false);
      }

      GetAnimationPlayer()->Destroy();

      GetUIManager()->DestroyLayers();
      GetUIManager()->ClearViewportsToUpdateLayers();

      ModManager::GetInstance()->UnInit();
      ActionManager::GetInstance()->UnInit();

      GetLogger()->SetWriteConsoleFn(nullptr);
      GetLogger()->SetClearConsoleFn(nullptr);

      SafeDel(m_publishManager);
      SafeDel(m_thumbnailManager);

      // Release engine resources the editor caches in file scope or class scope statics before
      // ToolKit tears down, otherwise their destructors run after the engine is gone.
      EditorViewport::ReleaseDragDropState();
      ComponentView::ReleaseViewState();
      UI::UnInit();
    }

    void App::Frame(float deltaTime)
    {
      m_deltaTime = deltaTime;

      // Lightmap bakes: a finished one is applied to the scene here, on the frame thread.
      for (size_t i = 0; i < m_lightmapBakes.size();)
      {
        EditorLightmapSettingsComponentPtr bake = m_lightmapBakes[i].lock();
        if (bake != nullptr)
        {
          bake->Update();
        }

        if (bake == nullptr || !bake->IsBaking())
        {
          // One more tick after the bake finished has applied it; Update already ran above.
          m_lightmapBakes.erase(m_lightmapBakes.begin() + i);
          continue;
        }
        ++i;
      }

      // Update Mods.
      ModManager::GetInstance()->Update(deltaTime);

      EditorViewportRawPtrArray viewports;
      for (WindowPtr wnd : m_windows)
      {
        if (EditorViewport* edView = wnd->As<EditorViewport>())
        {
          viewports.push_back(edView);
        }

        bool skipDispatch = false;
        if (m_gameMod == GameMod::Playing)
        {
          if (!m_simulatorSettings.Windowed)
          {
            if (wnd->m_name == g_3dViewport)
            {
              // Skip 3d viewport if game is playing on it.
              skipDispatch = true;
            }
          }
        }

        if (!skipDispatch)
        {
          wnd->DispatchSignals();
        }
      }

      bool playOnSimulationWnd = m_gameMod == GameMod::Playing && m_simulatorSettings.Windowed;

      if (playOnSimulationWnd)
      {
        viewports.push_back(m_simulationViewport.get());
      }

      // Update simulation status.
      UpdateSimulation();

      UI::BeginUI();
      UI::ShowUI();

      // Render Viewports.
      for (EditorViewport* viewport : viewports)
      {
        viewport->Update(deltaTime);

        if (viewport->IsShown())
        {
          GetRenderSystem()->AddRenderTask({[this, viewport, deltaTime](Renderer* renderer) -> void
                                            {
                                              TK_PROFILE_SCOPE("Render " + viewport->m_name);

                                              viewport->m_editorRenderer->m_params.App      = g_app;
                                              viewport->m_editorRenderer->m_params.LitMode  = m_sceneLightingMode;
                                              viewport->m_editorRenderer->m_params.Viewport = viewport;
                                              viewport->m_editorRenderer->Render(renderer);
                                            }});
        }
      }

      GetRenderSystem()->AddRenderTask({[](Renderer* renderer) -> void
                                        {
                                          TK_PROFILE_SCOPE("Render Editor UI");
                                          Stats::BeginGpuScope("EditorUI");
                                          renderer->SetFramebuffer(nullptr, GraphicBitFields::None);
                                          UI::EndUI(); // Render UI.
                                          Stats::EndGpuScope();
                                        }});

      m_totalFrameCount = GetRenderSystem()->GetFrameCount();
    }

    void App::OnResize(uint width, uint height)
    {
      RenderSystem* rsys = GetRenderSystem();
      rsys->SetAppWindowSize(width, height);

      // A maximized (or fullscreen) window reports the size of the screen, and saving that would
      // bring the editor back as big as the screen the next time it is un-maximized. Only the
      // windowed size is remembered; SDL is asked instead of the tracked flag, because the resize
      // event of a maximize can arrive before the maximize event itself.
      const bool maximized = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MAXIMIZED) != 0;
      if (!maximized)
      {
        m_windowSize = UVec2(width, height);
      }
    }

    void App::RestoreWindowGeometry()
    {
      if (m_recordedWindowSize.x > 0 && m_recordedWindowSize.y > 0)
      {
        m_windowSize = m_recordedWindowSize;
      }

      m_windowMaximized = m_recordedWindowMaximized;

      // Both the renderer and the OS window follow the restored size, so the first frame is drawn
      // at it. The maximize belongs to Editor/Source/main.cpp, after SDL_SetWindowResizable: SDL
      // refuses to maximize a window that is not resizable yet, which is the state a window the
      // editor has just created is in, so maximizing it here was silently ignored.
      OnResize(m_windowSize.x, m_windowSize.y);
      SDL_SetWindowSize(g_window, (int) m_windowSize.x, (int) m_windowSize.y);
      SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }

    void App::OnNewScene(const String& name)
    {
      if (!IsWorkspaceSane(true, true))
      {
        return;
      }

      ClearSession();
      CreateNewScene();
    }

    void App::OnSaveScene()
    {
      if (!IsWorkspaceSane(true, true))
      {
        return;
      }

      // Prevent overriding default scene.
      EditorScenePtr currScene = GetCurrentScene();
      if (GetSceneManager()->GetDefaultResource(Scene::StaticClass()) == currScene->GetFile())
      {
        currScene->SetFile(ScenePath("New Scene" + SCENE));
        return OnSaveAsScene();
      }

      auto saveFn = [this]() -> void
      {
        EditorScenePtr cScene = GetApp()->GetCurrentScene();
        cScene->Save(false);

        String rootFolder;
        String relPath = GetRelativeResourcePath(cScene->GetFile(), &rootFolder);
        String msg     = "Saved to: " + ConcatPaths({rootFolder, relPath});

        TK_LOG(msg.c_str());
        SetStatusMsg(g_statusSceneSaved);

        FolderWindowRawPtrArray folderWindows = GetApp()->GetAssetBrowsers();
        for (FolderWindow* folderWnd : folderWindows)
        {
          folderWnd->UpdateContent();
        }
      };

      // File existence check.
      String fullPath = currScene->GetFile();
      if (currScene->m_newScene && CheckFile(fullPath))
      {
        String msg                   = "Scene " + fullPath + " exist on the disk.\nOverride the existing scene ?";
        YesNoWindowPtr overrideScene = MakeNewPtr<YesNoWindow>("Override existing file##OvrdScn", msg);
        overrideScene->AddToUI();

        overrideScene->m_yesCallback = [&saveFn]() { saveFn(); };
        overrideScene->m_noCallback  = []()
        { TK_ERR("Scene has not been saved.\nA scene with the same name exist. Use File->SaveAs."); };
      }
      else
      {
        saveFn();
      }
    }

    void App::OnSaveAsScene()
    {
      if (!IsWorkspaceSane(true, true))
      {
        return;
      }

      StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("SaveScene##SvScn1", true);
      inputWnd->m_inputLabel        = "Name";
      inputWnd->m_hint              = "Scene name";
      inputWnd->AddToUI();

      inputWnd->m_taskFn = [](const String& val)
      {
        String path;
        EditorScenePtr currScene = GetApp()->GetCurrentScene();
        DecomposePath(currScene->GetFile(), &path, nullptr, nullptr);

        String fullPath = ConcatPaths({path, val + SCENE});

        currScene->SetFile(fullPath);
        currScene->m_name = val;
        GetApp()->OnSaveScene();
      };
    }

    void App::OnQuit()
    {
      if (m_gameMod != GameMod::Stop)
      {
        SetGameMod(GameMod::Stop);
        return;
      }

      if (!m_onQuit)
      {
        YesNoWindowPtr reallyQuit = MakeNewPtr<YesNoWindow>("Quiting... Are you sure?##ClsApp");

        reallyQuit->m_yesCallback = [this]()
        {
          Serialize(nullptr, nullptr);
          g_running = false;
        };

        reallyQuit->m_noCallback = [this]() { m_onQuit = false; };
        reallyQuit->AddToUI();

        m_onQuit = true;
      }
    }

    void App::OnNewProject(const String& name)
    {
      if (m_workspace && m_workspace->OnNewProject(name))
      {
        OpenProject({name, ""});
        return;
      }
      m_statusMsg = g_statusFailed;
    }

    void App::OnNewPlugin(const String& name)
    {
      if (m_workspace && m_workspace->OnNewPlugin(name))
      {
        if (PluginWindowPtr wnd = GetWindow<PluginWindow>(g_pluginWindow))
        {
          wnd->LoadPluginSettings();
        }
        SetStatusMsg(g_statusSucceeded);
        return;
      }

      m_statusMsg = g_statusFailed;
    }

    void App::ApplySimulationServices(GameMod state)
    {
      // Animation playback is part of the simulation: it advances while the
      // simulation runs and holds every record -- no time skipped, none
      // replayed -- while it is paused. Stopping releases it again, because the
      // editor keeps animating its own scene outside a play session.
      //
      // Anything else the engine drives by itself while a project plays belongs
      // here too, next to the state it follows, instead of being repeated in
      // every plugin.
      if (state == GameMod::Paused)
      {
        GetAnimationPlayer()->Pause();
      }
      else
      {
        GetAnimationPlayer()->Resume();
      }
    }

    void App::SetGameMod(const GameMod mod)
    {
      if (!IsWorkspaceSane(true, true))
      {
        return;
      }

      if (mod == m_gameMod)
      {
        return;
      }

      // The engine services that follow the simulation state are applied before
      // any plugin is told about the change: this work is the same for every
      // project, so it is not a plugin's business.
      ApplySimulationServices(mod);

      GamePlugin* gamePlugin = nullptr;
      PluginRegisterArray projectPlugins;
      if (PluginManager* plugMan = GetPluginManager())
      {
        gamePlugin     = plugMan->GetGamePlugin();
        projectPlugins = plugMan->GetRegisteredPlugins();
      }

      if (gamePlugin == nullptr)
      {
        return;
      }

      if (mod == GameMod::Playing)
      {
        // Transitioning to play from stop.
        if (m_gameMod == GameMod::Stop)
        {
          m_sceneLightingMode  = EditorLitMode::Game;
          m_lastActiveViewport = GetActiveViewport();

          if (m_simulatorSettings.Windowed)
          {
            m_simulationViewport->SetVisibility(true);

            // Match views.
            if (EditorViewportPtr viewport3d = GetViewport(g_3dViewport))
            {
              Mat4 view = viewport3d->GetCamera()->m_node->GetTransform();
              m_simulationViewport->GetCamera()->m_node->SetTransform(view);
            }
          }

          // Register ui viewport
          if (ViewportPtr simViewport = GetSimulationViewport())
          {
            GetUIManager()->RegisterViewport(simViewport);
          }

          // Check if there is a new plugin.
          if (PluginManager* plugMan = GetPluginManager())
          {
            if (Plugin* plg = static_cast<Plugin*>(gamePlugin))
            {
              plg        = plugMan->Reload(plg);
              gamePlugin = static_cast<GamePlugin*>(plg);
            }
          }
        }

        gamePlugin->SetViewport(GetSimulationViewport());
        gamePlugin->m_currentState = PluginState::Running;

        if (m_gameMod == GameMod::Stop)
        {
          // First game plugin must be initialized.
          PluginManager* pm   = GetPluginManager();
          PluginRegister* reg = pm->GetRegister(gamePlugin);
          if (!reg->m_initialized)
          {
            gamePlugin->Init(Main::GetInstance());
            reg->m_initialized = true;
          }

          // Then call on play.
          gamePlugin->OnPlay();

          for (PluginRegister& plugin : projectPlugins)
          {
            if (plugin.m_initialized)
            {
              plugin.m_plugin->OnPlay();
            }
          }

          SetStatusMsg(g_statusGameIsPlaying);
        }

        if (m_gameMod == GameMod::Paused)
        {
          gamePlugin->OnResume();

          for (PluginRegister& plugin : projectPlugins)
          {
            if (plugin.m_initialized)
            {
              plugin.m_plugin->OnResume();
            }
          }

          SetStatusMsg(g_statusGameIsResumed);
        }

        m_gameMod = mod;
      }

      if (mod == GameMod::Paused)
      {
        gamePlugin->m_currentState = PluginState::Paused;
        gamePlugin->OnPause();

        for (PluginRegister& plugin : projectPlugins)
        {
          if (plugin.m_initialized)
          {
            plugin.m_plugin->OnPause();
          }
        }

        SetStatusMsg(g_statusGameIsPaused);
        m_gameMod = mod;
      }

      if (mod == GameMod::Stop)
      {
        gamePlugin->m_currentState = PluginState::Stop;
        gamePlugin->OnStop();

        for (PluginRegister& plugin : projectPlugins)
        {
          if (plugin.m_initialized)
          {
            plugin.m_plugin->OnStop();
          }
        }

        SetStatusMsg(g_statusGameIsStopped);
        m_gameMod = mod;

        ClearPlayInEditorSession();

        m_simulationViewport->SetVisibility(false);
        m_sceneLightingMode = EditorLitMode::EditorLit;
      }
    }

    bool App::IsCompiling() { return m_isCompiling; }

    void App::CompilePlugin(const String& name, bool gamePlugin, bool isAsync)
    {
      if (!IsWorkspaceSane(true, true))
      {
        return;
      }

      PublishPlatform pluginType     = gamePlugin ? PublishPlatform::GamePlugin : PublishPlatform::EditorPlugin;
      String pluginDir               = g_app->m_workspace->GetPluginDirectory();
      m_publishManager->m_appName    = ConcatPaths({pluginDir, name, "Codes"});
      m_publishManager->m_pluginName = name;

      m_publishManager->Publish(pluginType, TKDebug ? PublishConfig::Debug : PublishConfig::Deploy, isAsync);
    }

    void App::LoadGamePlugin()
    {
      // Store the current state to restore after loading the game plugin.
      XmlDocumentPtr memoryDoc = MakeNewPtr<XmlDocument>();
      EditorScenePtr scene     = GetCurrentScene();
      if (scene)
      {
        scene->SaveSnapShot(memoryDoc);
        scene->UnInit();
      }

      // Clear all dependencies to old game.
      ClearSession(false);

      // Load new code.
      if (PluginManager* pluginMan = GetPluginManager())
      {
        String pluginPath = m_workspace->GetBinPath();
        pluginMan->Load(pluginPath);
      }

      // Reload the scene to reflect code changes.
      if (scene)
      {
        scene->LoadSnapShot(memoryDoc);
      }
    }

    void App::LoadProjectPlugins()
    {
      // Get all plugins in the project plugin directory.
      if (PluginWindowPtr pluginWnd = GetWindow<PluginWindow>(g_pluginWindow))
      {
        pluginWnd->LoadEnabledPlugins();
      }
    }

    EditorScenePtr App::GetCurrentScene()
    {
      if (ScenePtr scene = GetSceneManager()->GetCurrentScene())
      {
        return Cast<EditorScene>(scene);
      }
      else
      {
        return nullptr;
      }
    }

    void App::SetCurrentScene(const EditorScenePtr& scene)
    {
      scene->Init();
      GetSceneManager()->SetCurrentScene(scene);
    }

    void App::FocusEntity(EntityPtr entity)
    {
      CameraPtr cam = nullptr;
      if (EditorViewportPtr viewport = GetActiveViewport())
      {
        cam = viewport->GetCamera();
      }
      else if (EditorViewportPtr viewport = GetViewport(g_3dViewport))
      {
        cam = viewport->GetCamera();
      }
      else
      {
        SetStatusMsg(g_statusNo3dViewports);
        return;
      }

      if (!GetCurrentScene()->GetBillboard(entity))
      {
        cam->FocusToBoundingBox(entity->GetBoundingBox(true), 1.1f);
      }
      else
      {
        BoundingBox defaultBBox  = {Vec3(-1.0f), Vec3(1.0f)};
        Vec3 pos                 = entity->m_node->GetTranslation(TransformationSpace::TS_WORLD);
        defaultBBox.max         += pos;
        defaultBBox.min         += pos;
        cam->FocusToBoundingBox(defaultBBox, 1.1f);
      }
    }

    void App::ClearSession(bool flushRenderTasks)
    {
      // Clear queued render tasks.
      if (flushRenderTasks)
      {
        GetRenderSystem()->FlushRenderTasks();
        GetRenderSystem()->FlushGpuPrograms();
        GetWorkerManager()->Flush();
      }

      // Clear all the object references from the scene about to be destroyed.
      if (OutlinerWindowPtr wnd = GetOutliner())
      {
        wnd->ClearOutliner();
      }

      for (WindowPtr wnd : m_windows)
      {
        if (EditorViewport* edView = wnd->As<EditorViewport>())
        {
          edView->m_editorRenderer = MakeNewPtr<EditorRenderer>();
        }
      }

      // Clear all animations potentially added from game module.
      GetAnimationPlayer()->Destroy();
      GetUIManager()->DestroyLayers();
      GetUIManager()->ClearViewportsToUpdateLayers();
      GetSceneManager()->Clear();

      m_perFrameDebugObjects.clear();

      ActionManager::GetInstance()->ClearAllActions();

      if (ModManager* modMan = ModManager::GetInstance())
      {
        modMan->UnInit();
        modMan->Init();
        modMan->SetMod(true, ModId::Select);
      }
    }

    void App::ClearPlayInEditorSession()
    {
      ClearSession();

      if (EditorSceneManager* sceneMan = static_cast<EditorSceneManager*>(GetSceneManager()))
      {
        // Reload to retrieve the original scene, clears the game play modifications.
        if (EditorScene* scene = sceneMan->GetCurrentScene()->As<EditorScene>())
        {
          if (!scene->m_newScene)
          {
            scene->UnInit();
            scene->Load();
            scene->Init();
          }
        }
      }

      // Set back the viewport camera
      EditorViewportPtr viewport = GetActiveViewport();
      if (viewport == nullptr)
      {
        viewport = GetViewport(g_3dViewport);
      }

      if (viewport != nullptr)
      {
        viewport->AttachCamera(NullHandle);
      }
    }

    int App::ExecSysCommand(const StringArray& argv, bool async, bool showConsole, SysCommandDoneCallback callback)
    {
      if (m_sysComExecFn)
      {
        return m_sysComExecFn(argv, async, showConsole, callback);
      }

      return -1;
    }

    void App::ResetUI()
    {
      DeleteWindows();

      String defaultEditorSettings = ConcatPaths({ConfigPath(), g_editorSettingsFile});
      if (CheckFile(defaultEditorSettings) && CheckFile(m_workspace->GetActiveWorkspace()))
      {
        // Try reading defaults.
        SerializationFileInfo serializeInfo;
        serializeInfo.File = defaultEditorSettings;

        // Prevent loading last scene.
        Project project    = m_workspace->GetActiveProject();
        m_workspace->SetScene("");

        DeSerialize(serializeInfo, nullptr);
        m_workspace->SetScene(project.scene);

        // Resetting the layout means the stock one, not the layout the project was left with.
        String settingsFile = ConcatPaths({ConfigPath(), g_uiLayoutFile});
        ImGui::LoadIniSettingsFromDisk(settingsFile.c_str());
      }
      else
      {
        // 3d viewport.
        float w              = (float) GetEngineSettings().m_window->GetWidthVal();
        float h              = (float) GetEngineSettings().m_window->GetHeightVal();
        Vec2 vpSize          = Vec2(w, h) * 0.8f;
        EditorViewportPtr vp = MakeNewPtr<EditorViewport>();
        vp->Init(vpSize);
        vp->m_name = g_3dViewport;
        vp->GetCamera()->m_node->SetTranslation({5.0f, 3.0f, 5.0f});
        vp->GetCamera()->GetComponent<DirectionComponent>()->LookAt(Vec3(0.0f));
        m_windows.push_back(vp);

        // 2d viewport.
        vp = MakeNewPtr<EditorViewport2d>();
        vp->Init(vpSize);
        vp->m_name = g_2dViewport;
        vp->GetCamera()->m_node->SetTranslation(Z_AXIS);
        m_windows.push_back(vp);

        // Isometric viewport.
        vp = MakeNewPtr<EditorViewport>();
        vp->Init(vpSize);
        vp->m_name = g_IsoViewport;
        vp->GetCamera()->m_node->SetTranslation({0.0f, 10.0f, 0.0f});
        vp->GetCamera()->SetLens(-10.0f, 10.0f, -10.0f, 10.0f, 0.01f, 1000.0f);
        vp->GetCamera()->SetOrthographicScaleVal(0.02f);
        vp->GetCamera()->GetComponent<DirectionComponent>()->Pitch(glm::radians(-90.0f));
        vp->m_cameraAlignment = CameraAlignment::Top;
        vp->m_orbitLock       = true;
        m_windows.push_back(vp);

        ConsoleWindowPtr console = MakeNewPtr<ConsoleWindow>();
        m_windows.push_back(console);

        FolderWindowPtr assetBrowser = MakeNewPtr<FolderWindow>();
        assetBrowser->IterateFolders(true);
        assetBrowser->m_name = g_assetBrowserStr;
        m_windows.push_back(assetBrowser);

        OutlinerWindowPtr outliner = MakeNewPtr<OutlinerWindow>();
        outliner->m_name           = g_outlinerStr;
        m_windows.push_back(outliner);

        PropInspectorWindowPtr inspector = MakeNewPtr<PropInspectorWindow>();
        inspector->m_name                = g_propInspector;
        m_windows.push_back(inspector);

        m_windows.push_back(MakeNewPtr<SimulationWindow>());

        CreateSimulationViewport();

        // ImGui no longer reads a layout on its own (see UI::Init), so the stock layout is applied
        // here as well, otherwise the default windows would come up with no docking at all.
        UI::InitSettings();
      }
    }

    void App::DeleteWindows()
    {
      GetRenderSystem()->FlushRenderTasks();
      m_windows.clear();

      for (size_t i = 0; i < EditorViewport::m_overlays.size(); i++)
      {
        SafeDel(EditorViewport::m_overlays[i]);
      }

      m_lastActiveViewport = nullptr;
      m_simulationViewport = nullptr;

      UI::m_volatileWindows.clear();
    }

    void App::ReconstructDynamicMenus()
    {
      m_customObjectsMenu.clear();
      ConstructDynamicMenu(m_customObjectMetaValues, m_customObjectsMenu);

      m_customComponentsMenu.clear();
      ConstructDynamicMenu(m_customComponentMetaValues, m_customComponentsMenu);
    }

    int App::Import(const String& fullPath, const String& subDir, bool overwrite)
    {
      bool doSearch = !UI::SearchFileData.missingFiles.empty();
      if (!CanImport(fullPath) && !doSearch)
      {
        if (ConsoleWindowPtr console = GetConsole())
        {
          console->AddLog("Import failed: " + fullPath, LogType::Error);
          console->AddLog("File format is not supported.\n"
                          "Suported formats are fbx, glb, gltf, obj.",
                          LogType::Error);
        }
        return -1;
      }

      bool importFileExist = CheckFile(fullPath);

      // Import now lives alongside Editor in Bin<Config>/, so we resolve it
      // as a sibling executable. No chdir needed -- out.txt and importList.txt
      // are written to CWD (Bin<Config>/) directly.
      Path pathBck         = GetCurrentPath();
      String importExePath =
          PathToString(ToAbsolutePath(PathToString(pathBck) + ConcatPaths({"", "Import" TK_EXE_EXT})));

      // Try reimport after search paths provided.
      bool reImport = doSearch || UI::SearchFileData.showSearchFileWindow;
      if (importFileExist || reImport)
      {
        int result = -1; // execution result.
        if (!doSearch)
        {
          String name, ext;
          DecomposePath(fullPath, nullptr, &name, &ext);
          String finalPath = fullPath;

          if (name == "importList" && ext == ".txt")
          {
            finalPath = "importList.txt";
          }

          StringArray importArgv = {importExePath, finalPath};
          if (!subDir.empty())
          {
            importArgv.push_back(String("-t"));
            importArgv.push_back(subDir);
          }
          importArgv.push_back(String("-s"));
          importArgv.push_back(std::to_string(UI::ImportData.Scale));
          importArgv.push_back(String("-o"));
          importArgv.push_back(std::to_string(UI::ImportData.optimize));

          // The import dialog's own switch, not the publish settings: a single import may have to
          // keep the source images while a publish still packs compressed, and the other way round.
          if (!UI::ImportData.CompressTextures)
          {
            importArgv.push_back(String("-tex"));
            importArgv.push_back(String("none"));
          }

          // Execute command
          result = ExecSysCommand(importArgv, false, false);
          if (result != 0)
          {
            TK_ERR("Import failed!");
          }
        }

        // Move assets.
        String meshFile;
        if (result != -1 || doSearch)
        {
          std::ifstream copyList("out.txt");
          if (copyList.is_open())
          {
            // Check files.
            StringArray missingFiles;
            for (String line; std::getline(copyList, line);)
            {
              if (!CheckFile(line))
              {
                missingFiles.push_back(line);
              }
            }

            if (!missingFiles.empty())
            {
              if (g_app->m_importSlient)
              {
                g_app->GetConsole()->AddLog("Import: " + fullPath + " failed.", LogType::Error);
                goto Fail;
              }

              // Try search.
              size_t numFound = 0;
              StringArray stillMissing;
              for (String& missingFile : missingFiles)
              {
                String name, ext;
                DecomposePath(missingFile, nullptr, &name, &ext);

                String missingFullPath;
                for (String& searchPath : UI::SearchFileData.searchPaths)
                {
                  // Exact file name match only. An asset that is not present
                  // under its exact name is simply missing -- no guessing.
                  String candidate = ConcatPaths({searchPath, name + ext});
                  if (CheckFile(candidate))
                  {
                    missingFullPath = candidate;
                    break;
                  }
                }

                if (missingFullPath.empty())
                {
                  stillMissing.push_back(name + ext);
                  continue;
                }

                numFound++;

                // Drop the located file where the importer recorded it
                // (Temp/<layer>/<target>/...) so the asset-move pass below
                // copies it into Resources together with the rest.
                std::error_code fileOpErr;
                String destDir;
                DecomposePath(missingFile, &destDir, nullptr, nullptr);
                std::filesystem::create_directories(destDir, fileOpErr);
                std::filesystem::copy(missingFullPath,
                                      missingFile,
                                      std::filesystem::copy_options::overwrite_existing,
                                      fileOpErr);
                if (fileOpErr)
                {
                  TK_ERR("File copy failed: %s", fileOpErr.message().c_str());
                }
              }

              if (numFound < missingFiles.size())
              {
                if (ConsoleWindowPtr console = GetConsole())
                {
                  for (const String& fileName : stillMissing)
                  {
                    console->AddLog("Import: file not found in search paths: " + fileName, LogType::Warning);
                  }
                }

                // Retry.
                UI::SearchFileData.missingFiles = missingFiles;
                goto Retry;
              }
              else
              {
                UI::SearchFileData.missingFiles.clear();
              }
            }

            copyList.clear();
            copyList.seekg(0, std::ios::beg);
            for (String line; std::getline(copyList, line);)
            {
              String ext;
              DecomposePath(line, nullptr, nullptr, &ext);
              const String selfDir = '.' + GetPathSeparatorAsStr();
              if (line.rfind(selfDir) == 0)
              {
                line = line.substr(selfDir.size(), -1);
              }

              // Importer drops everything under a "Temp/<type-layer>/..."
              // intermediate folder (see Import/import.cpp): each resource is
              // nested in its type folder (Textures/, Materials/, Meshes/,
              // Prefabs/). Strip Temp/ AND that layer so the resource lands
              // under Resources/<Type>/<target>/... and TexturePath/MeshPath/
              // MaterialPath don't double-nest the type folder.
              const String tempPrefix = String("Temp") + GetPathSeparator();
              const String sourceFile = line;
              if (line.rfind(tempPrefix) == 0)
              {
                line             = line.substr(tempPrefix.size(), -1);
                const size_t sep = line.find(GetPathSeparator());
                if (sep != String::npos)
                {
                  line = line.substr(sep + 1, -1);
                }
              }

              String fullPath;
              if (ext == SCENE)
              {
                fullPath = PrefabPath(line);
              }

              if (ext == MESH || ext == SKINMESH)
              {
                fullPath = MeshPath(line);
                meshFile = fullPath;
              }

              if (ext == SKELETON)
              {
                fullPath = SkeletonPath(line);
              }

              if (ext == ANIM)
              {
                fullPath = AnimationPath(line);
              }

              if (SupportedImageFormat(ext))
              {
                fullPath = TexturePath(line);
              }

              if (ext == MATERIAL)
              {
                fullPath = MaterialPath(line);
              }

              String path, name;
              DecomposePath(fullPath, &path, &name, &ext);

              std::error_code fileOpErr;
              std::filesystem::create_directories(path, fileOpErr);
              if (fileOpErr)
              {
                TK_ERR("Folder creation failed: %s", fileOpErr.message().c_str());
              }
              else
              {
                std::filesystem::copy(sourceFile,
                                      fullPath,
                                      std::filesystem::copy_options::overwrite_existing,
                                      fileOpErr);
                if (fileOpErr)
                {
                  TK_ERR("File copy failed: %s", fileOpErr.message().c_str());
                }
              }
            }
          }
        }
        else
        {
          goto Fail;
        }

        std::filesystem::current_path(pathBck);
        if (!meshFile.empty())
        {
          String ext;
          DecomposePath(meshFile, nullptr, nullptr, &ext);
          MeshPtr mesh;
          if (ext == SKINMESH)
          {
            mesh = GetMeshManager()->Create<SkinMesh>(meshFile);
          }
          else
          {
            mesh = GetMeshManager()->Create<Mesh>(meshFile);
          }
        }

        // The importer creates a folder per resource type (Textures, Materials,
        // Meshes, Prefabs) plus the sub directory it was given. Re-list the
        // folders that are already known and rebuild the hierarchies so that the
        // new ones show up in the asset browsers without a manual refresh.
        FolderWindowRawPtrArray folderWindows = g_app->GetAssetBrowsers();
        for (FolderWindow* folderWnd : folderWindows)
        {
          folderWnd->UpdateContent();
          folderWnd->SetTreeDirty();
        }

        UI::SearchFileData.showSearchFileWindow = false;
        return 0;
      }
      else
      {
        goto Fail;
      }

    Retry:
      UI::SearchFileData.showSearchFileWindow = true;

    Fail:
      std::filesystem::current_path(pathBck);
      return -1;
    }

    bool App::CanImport(const String& fullPath)
    {
      String ext;
      DecomposePath(fullPath, nullptr, nullptr, &ext);

      if (SupportedMeshFormat(ext))
      {
        return true;
      }

      if (ext == ".txt")
      {
        // Hopefully, list of valid objects. Not a poem.
        return true;
      }

      if (SupportedImageFormat(ext))
      {
        return true;
      }

      return false;
    }

    void App::ManageDropfile(const StringView& fileName)
    {
      TKAsyncTask(WorkerManager::MainThread,
                  [this, fileName]() -> void
                  {
                    const FolderWindowRawPtrArray& assetBrowsers = g_app->GetAssetBrowsers();

                    String log = "File isn't imported because it's not dropped into Asset Browser";

                    for (FolderWindow* folderWindow : assetBrowsers)
                    {
                      if (folderWindow->MouseHovers())
                      {
                        FolderView* activeView = folderWindow->GetActiveView();
                        if (activeView == nullptr)
                        {
                          log = "Activate a resource folder by selecting it from the Asset Browser.";
                        }
                        else
                        {
                          UI::ImportData.ActiveView = activeView;
                          UI::ImportData.Files.push_back(fileName.data());
                          UI::ImportData.ShowImportWindow = true;
                        }
                      }
                    }

                    if (!UI::ImportData.ShowImportWindow)
                    {
                      SetStatusMsg(g_statusDropDiscarded);
                      TK_WRN(log.c_str());
                    }
                  });
    }

    void App::OpenSceneAsync(const String& fullPath)
    {
      // Start progress in loading bar.
      SetStatusMsg(g_statusLoading + ": 0.00%%");
      auto progressReportFn = [this](float progress) -> void
      { SetStatusMsg(g_statusLoading + ": " + Format("%.2f", progress) + "%%"); };

      TKAsyncTask(WorkerManager::BackgroundPool,
                  [this, fullPath, progressReportFn]() -> void
                  {
                    SceneManager* sceneManager = GetSceneManager();
                    sceneManager->Remove(fullPath); // Make sure to force a reload.

                    // Load scene in background.
                    EditorScenePtr nextScene = sceneManager->Create<EditorScene>(fullPath, progressReportFn);
                    sceneManager->Remove(fullPath); // Preserve the loaded scene getting destroyed in ClearSession.

                    SetStatusMsg(g_statusComplate);

                    // Initiate and set the scene in the main thread.
                    TKAsyncTask(
                        WorkerManager::MainThread,
                        [this, fullPath](EditorScenePtr nextScene) -> void
                        {
                          ClearSession();

                          // Set the loaded scene.
                          SceneManager* sceneManager = GetSceneManager();
                          sceneManager->Manage(nextScene);
                          if (IsLayer(fullPath))
                          {
                            if (EditorViewport2dPtr viewport = GetWindow<EditorViewport2d>(g_2dViewport))
                            {
                              UILayerPtr layer = MakeNewPtr<UILayer>(nextScene);

                              UIManager* uiMan = GetUIManager();
                              uiMan->AddLayer(viewport->m_viewportId, layer);
                            }
                            else
                            {
                              SetStatusMsg(g_statusNo2dViewports);
                            }
                          }

                          SetCurrentScene(nextScene);
                          m_workspace->SetScene(nextScene->m_name);
                        },
                        nextScene);
                  });
    }

    void App::MergeScene(const String& fullPath)
    {
      EditorScenePtr scene = GetSceneManager()->Create<EditorScene>(fullPath);
      scene->Load();
      scene->Init();
      GetCurrentScene()->Merge(scene);
    }

    void App::LinkScene(const String& fullPath) { GetSceneManager()->GetCurrentScene()->LinkPrefab(fullPath); }

    void App::ApplyProjectSettings(bool setDefaults)
    {
      if (CheckFile(ConcatPaths({ConfigPath(), g_editorSettingsFile})) && !setDefaults)
      {
        // The saved window set replaces whatever the editor is showing. A project switch lands
        // here with the windows of the project that was open, and deserializing next to them would
        // leave a second copy of every panel behind.
        DeleteWindows();

        DeSerialize(SerializationFileInfo(), nullptr);
        m_workspace->DeSerializeEngineSettings();
        UI::InitSettings();
      }
      else
      {
        ResetUI();
      }

      // The loaded size is the project's record of the editor window, and App::Init applies it when
      // the editor starts. A project switch runs this too, and it must not resize the window the
      // user is working in, so the renderer follows the window that is on screen.
      int windowWidth  = 0;
      int windowHeight = 0;
      SDL_GetWindowSize(g_window, &windowWidth, &windowHeight);
      if (windowWidth > 0 && windowHeight > 0)
      {
        GetRenderSystem()->SetAppWindowSize((uint) windowWidth, (uint) windowHeight);
      }
    }

    bool App::OpenProject(const Project& project)
    {
      String projectPath = ConcatPaths({m_workspace->GetActiveWorkspace(), project.name});
      if (!CheckSystemFile(projectPath))
      {
        SetStatusMsg("Project folder not found: " + projectPath);
        TK_ERR("Project folder does not exist: %s", projectPath.c_str());
        return false;
      }

      PluginWindowPtr pluginWindow = GetWindow<PluginWindow>(g_pluginWindow);
      if (pluginWindow == nullptr)
      {
        SetStatusMsg(g_statusFailed);
        TK_ERR("Can not access project plugins. Plugin window is not available.");
        return false;
      }

      // Everything the editor is showing belongs to the project that is open right now, so it goes
      // back into that project's own Config directory before the active project changes:
      // Config/Editor.settings and the dock layout both resolve against the outgoing project here.
      if (!m_workspace->GetActiveProject().name.empty())
      {
        Serialize(nullptr, nullptr);
      }

      ClearSession();
      GetPluginManager()->UnloadGamePlugin();

      pluginWindow->UnloadProjectPlugins();

      m_workspace->SetActiveProject(project);
      m_workspace->Serialize(nullptr, nullptr);

      // A blank scene keeps the rest of the frame that opened this project drawable. The scene the
      // project was left on, when it has one, is opened by the state apply below.
      CreateNewScene();

      // Opening a project replaces the editor state of the previous one: the window set comes from
      // the new project's Config/Editor.settings and the dock arrangement with the tab that is in
      // front from its Config/UILayout.ini. This is the same path App::Init takes, so a project
      // opens the same way whether it is launched or switched to.
      //
      // It runs at the end of the frame for the same reason Windows -> Reset Layout does: it
      // rebuilds the ImGui windows and dock nodes, which must not happen while the frame that
      // opened the project is still being recorded.
      TKAsyncTask(WorkerManager::MainThread, [this]() -> void { ApplyProjectSettings(false); });

      return true;
    }

    void App::PackResources()
    {
      if (!IsWorkspaceSane(true, true))
      {
        return;
      }

      m_publishManager->Pack();
    }

    void App::SaveAllResources()
    {
      ClassMeta* types[] = {Material::StaticClass(),
                            Mesh::StaticClass(),
                            SkinMesh::StaticClass(),
                            Animation::StaticClass()};

      for (ClassMeta* t : types)
      {
        for (auto& resource : GetResourceManager(t)->m_storage)
        {
          ResourcePtr res = resource.second;

          // A resource without a file is a runtime object (created in memory by a game or by the
          // editor) and there is nothing to write to, so it is left alone.
          if (res->IsDynamic())
          {
            continue;
          }

          // A resource whose file was missing runs on an engine default. Saving it would write the
          // fallback content over that default, which is what Resource::Save() refuses as well; it is
          // skipped here too so the pass stays quiet about it.
          if (!res->_missingFile.empty())
          {
            continue;
          }

          // Save All writes what changed: a resource is written when its own dirty flag is set, so an
          // engine asset edited in the editor is persisted and an untouched one is left alone.
          res->Save(true);
        }
      }
    }

    bool App::IsWorkspaceSane(bool checkProject, bool reportError) const
    {
      if (m_workspace && m_workspace->IsWorkspaceSane(checkProject, reportError))
      {
        return true;
      }
      m_statusMsg = g_statusFailed;
      return false;
    }

    WindowPtr App::GetActiveWindow()
    {
      for (WindowPtr wnd : m_windows)
      {
        if (wnd->IsActive() && wnd->IsVisible())
        {
          return wnd;
        }
      }

      return nullptr;
    }

    EditorViewportPtr App::GetActiveViewport()
    {
      for (WindowPtr wnd : m_windows)
      {
        if (!wnd->IsA<EditorViewport>())
        {
          continue;
        }

        if (wnd->IsActive() && wnd->IsVisible())
        {
          return Cast<EditorViewport>(wnd);
        }
      }

      return m_lastActiveViewport;
    }

    EditorViewportPtr App::GetViewport(const String& name)
    {
      for (WindowPtr wnd : m_windows)
      {
        if (wnd->IsA<EditorViewport>())
        {
          if (wnd->m_name == name)
          {
            return Cast<EditorViewport>(wnd);
          }
        }
      }

      return nullptr;
    }

    ConsoleWindowPtr App::GetConsole()
    {
      for (WindowPtr wnd : m_windows)
      {
        if (wnd->IsA<ConsoleWindow>())
        {
          return Cast<ConsoleWindow>(wnd);
        }
      }

      return nullptr;
    }

    FolderWindowRawPtrArray App::GetAssetBrowsers() { return GetAllWindows<FolderWindow>(g_assetBrowserStr); }

    OutlinerWindowPtr App::GetOutliner() { return GetWindow<OutlinerWindow>(g_outlinerStr); }

    PropInspectorWindowPtr App::GetPropInspector() { return GetWindow<PropInspectorWindow>(g_propInspector); }

    RenderSettingsWindowPtr App::GetEngineSettingsWindow()
    {
      return GetWindow<EngineSettingsWindow>(g_engineSettingsStr);
    }

    StatsWindowPtr App::GetStatsWindow() { return GetWindow<StatsWindow>(g_statsView); }

    DopeSheetWindowPtr App::GetDopeSheet() { return GetWindow<DopeSheetWindow>(g_dopeSheetStr); }

    PluginWindowPtr App::GetPluginWindow() { return GetWindow<PluginWindow>(g_pluginWindow); }

    void App::ReInitViewports()
    {
      EditorViewportRawPtrArray viewports;
      for (WindowPtr wnd : m_windows)
      {
        if (EditorViewport* edView = wnd->As<EditorViewport>())
        {
          edView->ReInitViewport();
        }
      }
    }

    void App::HideGizmos()
    {
      const EntityPtrArray& entities = GetCurrentScene()->GetEntities();
      for (EntityPtr ntt : entities)
      {
        // Light and camera gizmos
        if (ntt->IsA<Light>() || ntt->IsA<Camera>())
        {
          ntt->SetVisibility(false, false);
        }
      }
    }

    void App::ShowGizmos()
    {
      const EntityPtrArray& entities = GetCurrentScene()->GetEntities();
      for (EntityPtr ntt : entities)
      {
        // Light and camera gizmos
        if (ntt->IsA<Light>() || ntt->IsA<Camera>())
        {
          ntt->SetVisibility(true, false);
        }
      }
    }

    void App::SetStatusMsg(const String& msg)
    {
      LockGuard lock(m_statusMsgMutex);
      m_statusMsg = msg;
    }

    String App::GetStatusMsg()
    {
      LockGuard lock(m_statusMsgMutex);
      return m_statusMsg;
    }

    EditorViewportPtr App::GetSimulationViewport()
    {
      if (m_simulatorSettings.Windowed)
      {
        return m_simulationViewport;
      }

      EditorViewportPtr simWnd = GetViewport(g_3dViewport);
      assert(simWnd != nullptr && "3D Viewport must exist.");

      return simWnd;
    }

    void App::UpdateSimulation()
    {
      if (GamePlugin* plugin = GetPluginManager()->GetGamePlugin())
      {
        if (plugin->m_currentState == PluginState::Stop)
        {
          SetGameMod(GameMod::Stop);
        }

        if (m_gameMod != GameMod::Stop)
        {
          m_simulationViewport->SetVisibility(m_simulatorSettings.Windowed);
        }
      }
    }

    XmlNode* App::SerializeImp(XmlDocument* doc, XmlNode* parent) const
    {
      if (!IsWorkspaceSane(true, false))
      {
        TK_SYSLOG("No Workspace or Project. Can't serialize Editor.");
        return nullptr;
      }

      m_workspace->Serialize(nullptr, nullptr);

      std::ofstream file;
      String cfgPath     = m_workspace->GetConfigDirectory();
      String fileName    = ConcatPaths({cfgPath, g_editorSettingsFile});

      // A save that cannot open its file used to end a whole session in silence, so every failure
      // below is reported twice: TK_ERR reaches the console the editor shows and the debugger
      // output of a session that is still running, and Logger::Log is what lands in
      // BinDebug/Log.txt for the same session once it is gone.
      auto reportFailure = [](const String& reason) -> void
      {
        TK_ERR("%s", reason.c_str());
        GetLogger()->Log(reason);
      };

      // The settings are rewritten from scratch, so the file is opened the same way whether or not
      // it exists. The previous version opened a missing file in append mode and created its
      // directory without looking at the result, which left the save with two silent ways to end
      // up with no file at all: a refused open was swallowed, and so was a refused mkdir.
      std::error_code dirError;
      std::filesystem::create_directories(cfgPath, dirError);
      if (dirError)
      {
        reportFailure("Editor settings: cannot create '" + cfgPath + "'. " + dirError.message());
      }

      errno = 0;
      file.open(fileName.c_str(), std::ios::out | std::ios::trunc);
      if (file.is_open())
      {
        XmlDocumentPtr lclDoc = MakeNewPtr<XmlDocument>();
        XmlDocument* docPtr   = lclDoc.get();

        XmlNode* app          = CreateXmlNode(docPtr, "App");
        WriteAttr(app, docPtr, XmlVersion.data(), TKVersionStr);

        XmlNode* settings    = CreateXmlNode(docPtr, "Settings", app);
        XmlNode* setNode     = CreateXmlNode(docPtr, "Size", settings);

        // The client size the window has while it is not maximized, and whether it is maximized
        // right now. A maximized window reports the size of the screen, and saving that as the
        // window size is what made the editor come back as big as the screen the next time it was
        // un-maximized instead of returning to the size it was left with.
        const bool maximized = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MAXIMIZED) != 0;
        int windowWidth      = 0;
        int windowHeight     = 0;
        SDL_GetWindowSize(g_window, &windowWidth, &windowHeight);

        UVec2 size = m_windowSize;
        if (!maximized && windowWidth > 0 && windowHeight > 0)
        {
          size = UVec2((uint) windowWidth, (uint) windowHeight);
        }

        WriteAttr(setNode, docPtr, "width", std::to_string(size.x));
        WriteAttr(setNode, docPtr, "height", std::to_string(size.y));
        WriteAttr(setNode, docPtr, "maximized", std::to_string(maximized));
        WriteAttr(setNode, docPtr, "theme", std::to_string((int) UI::GetCurrentTheme()));

        // Publish -> Packer. The Packer no longer decides by config on its own: a publish tells it
        // --pack when the setting for that config is on, and --no-compress when the images should
        // ship as they are. Deploy defaults to on because that is the build that ships.
        XmlNode* packerNode = CreateXmlNode(docPtr, "Packer", settings);
        WriteAttr(packerNode, docPtr, "debug", std::to_string(m_packOnDebug));
        WriteAttr(packerNode, docPtr, "develop", std::to_string(m_packOnDevelop));
        WriteAttr(packerNode, docPtr, "deploy", std::to_string(m_packOnDeploy));
        WriteAttr(packerNode, docPtr, "compress", std::to_string(m_compressTextures));

        // The scene this project was left on. It belongs here, in the project's own
        // Config/Editor.settings, and not in the user's Workspace.settings: that file
        // only records which workspace and project are open, and the editor rewrites it
        // when it starts with --workspace / --project-name (Editor/Source/main.cpp),
        // which used to drop the scene and open a blank one.
        if (ScenePtr currentScene = GetSceneManager()->GetCurrentScene())
        {
          String sceneFile = currentScene->GetFile();
          if (!sceneFile.empty())
          {
            String scenePath = GetRelativeResourcePath(sceneFile);
            // Only save if the path is under a known resource root
            // (GetRelativeResourcePath returns a different string on success).
            if (scenePath != sceneFile)
            {
              XmlNode* sceneNode = CreateXmlNode(docPtr, "Scene", settings);
              WriteAttr(sceneNode, docPtr, "path", scenePath);
            }
          }
        }

        XmlNode* windowsNode = CreateXmlNode(docPtr, "Windows", app);
        for (WindowPtr wnd : m_windows)
        {
          wnd->Serialize(docPtr, windowsNode);
        }

        std::string xml;
        rapidxml::print(std::back_inserter(xml), *lclDoc, 0);

        file << xml;
        file.close();

        if (!file)
        {
          reportFailure("Editor settings: writing '" + fileName + "' failed. " + std::strerror(errno));
        }
        lclDoc->clear();
      }
      else
      {
        // Everything below this point saves nothing, and doing it quietly is what made a whole
        // session look forgotten: the reason belongs in the log next to the path that was refused.
        reportFailure("Editor settings: cannot open '" + fileName + "' for writing. " + std::strerror(errno));
      }

      if (!CheckSystemFile(fileName))
      {
        reportFailure("Editor settings: '" + fileName + "' is not there after the save.");
      }

      // The dock arrangement, the tab order and the tab that is in front are ImGui's state, not a
      // window's, so they are written next to the Editor.settings of the project being saved.
      UI::SaveSettings();

      return nullptr;
    }

    XmlNode* App::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
    {
      String settingsFile = info.File;
      if (settingsFile.empty())
      {
        settingsFile = ConcatPaths({m_workspace->GetConfigDirectory(), g_editorSettingsFile});
      }

      if (!CheckFile(settingsFile))
      {
        settingsFile = ConcatPaths({ConfigPath(), g_editorSettingsFile});
        assert(CheckFile(settingsFile) && "ToolKit/Config/Editor.settings must exist.");
      }

      XmlFilePtr lclFile    = MakeNewPtr<XmlFile>(settingsFile.c_str());
      XmlDocumentPtr lclDoc = MakeNewPtr<XmlDocument>();
      lclDoc->parse<0>(lclFile->data());
      XmlDocument* doc = lclDoc.get();

      if (XmlNode* root = doc->first_node("App"))
      {
        ReadAttr(root, XmlVersion.data(), m_version, TKV044);

        if (XmlNode* settings = root->first_node("Settings"))
        {
          if (XmlNode* setNode = settings->first_node("Size"))
          {
            uint width = 0;
            ReadAttr(setNode, "width", width);

            uint height = 0;
            ReadAttr(setNode, "height", height);
            ReadAttr(setNode, "maximized", m_recordedWindowMaximized);

            width                = glm::min(width, m_displayBounds.x);
            height               = glm::min(height, m_displayBounds.y);

            // Only recorded here. App::RestoreWindowGeometry applies it when the editor starts, so
            // that a project switch leaves the window the user is working in alone.
            m_recordedWindowSize = UVec2(width, height);

            int theme            = -1;
            ReadAttr(setNode, "theme", theme);
            if (theme == -1)
            {
              UI::SetTheme(Theme::Dark); // default theme
            }
            else
            {
              UI::SetTheme(static_cast<Theme>(theme));
            }
          }

          // The scene this project was left on, written by App::SerializeImp. It is
          // opened by the block at the end of this function. A settings file without the
          // node keeps whatever Workspace::DeSerializeImp read from the legacy scene
          // attribute, so an installation that predates this keeps its last scene once.
          if (XmlNode* sceneNode = settings->first_node("Scene"))
          {
            String scene;
            ReadAttr(sceneNode, "path", scene);
            m_workspace->SetScene(scene);
          }

          // Publish -> Packer. A settings file without the node keeps the defaults the members
          // carry, so an editor that predates it starts with "pack on deploy, compress textures".
          if (XmlNode* packerNode = settings->first_node("Packer"))
          {
            ReadAttr(packerNode, "debug", m_packOnDebug);
            ReadAttr(packerNode, "develop", m_packOnDevelop);
            ReadAttr(packerNode, "deploy", m_packOnDeploy);
            ReadAttr(packerNode, "compress", m_compressTextures);
          }
        }

        DeserializeWindows(root);
      }

      Project activeProject = m_workspace->GetActiveProject();
      if (!activeProject.name.empty())
      {
        LoadGamePlugin();
        LoadProjectPlugins();

        if (!activeProject.scene.empty())
        {
          String fullPath = ScenePath(activeProject.scene);
          OpenSceneAsync(fullPath);
        }
      }

      return nullptr;
    }

    void App::DeserializeWindows(XmlNode* parent)
    {
      if (XmlNode* windowsNode = parent->first_node("Windows"))
      {
        const char* xmlRootObject = Object::StaticClass()->Name.c_str();
        const char* xmlObjectType = XmlObjectClassAttr.data();
        ObjectFactory* factory    = GetObjectFactory();

        for (XmlNode* node = windowsNode->first_node(xmlRootObject); node; node = node->next_sibling(xmlRootObject))
        {
          XmlAttribute* typeAttr = node->first_attribute(xmlObjectType);
          if (WindowPtr wnd = MakeNewPtrCasted<Window>(typeAttr->value()))
          {
            wnd->m_version = m_version;
            wnd->DeSerialize(SerializationFileInfo(), node);
            m_windows.push_back(wnd);
          }
        }
      }

      CreateSimulationViewport();
    }

    void App::CreateSimulationViewport()
    {
      m_simulationViewport = CreateOrRetrieveWindow<EditorViewport>(g_simulationViewStr);
      m_simulationViewport->Init({m_simulatorSettings.Width, m_simulatorSettings.Height});

      m_simulationViewport->m_additionalWindowFlags =
          ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse;

      m_simulationViewport->SetVisibility(false);
    }

    void App::AssignManagerReporters()
    {
      // Register manager reporters
      auto genericReporterFn = [](LogType logType, String msg) -> void
      {
        if (ConsoleWindowPtr console = g_app->GetConsole())
        {
          console->AddLog(msg, logType);
        }
      };

      auto genericClearFn = []() -> void { g_app->GetConsole()->ClearLog(); };

      GetLogger()->SetWriteConsoleFn(genericReporterFn);
      GetLogger()->SetClearConsoleFn(genericClearFn);
    }

    void App::CreateAndSetNewScene(const String& name)
    {
      EditorScenePtr scene = MakeNewPtr<EditorScene>();
      scene->SetFile(ScenePath(name + SCENE));

      scene->m_name     = name;
      scene->m_newScene = true;
      GetSceneManager()->Manage(scene);
      SetCurrentScene(scene);
    }

    void App::CreateEditorEntities()
    {
      // Create editor objects.
      m_cursor   = MakeNewPtr<Cursor>();
      m_origin   = MakeNewPtr<Axis3d>();
      m_dbgArrow = MakeNewPtr<Arrow2d>();
      m_dbgArrow->Generate(AxisLabel::X);

      m_grid = MakeNewPtr<Grid>();
      m_grid->Resize(g_max2dGridSize, AxisLabel::ZX, 0.020f, 3.0);

      m_2dGrid         = MakeNewPtr<Grid>();
      m_2dGrid->m_is2d = true;
      m_2dGrid->Resize(g_max2dGridSize, AxisLabel::XY, 10.0f, 4.0);
    }

    float App::GetDeltaTime() { return m_deltaTime; }

    ThumbnailManager* GetThumbnailManager()
    {
      if (g_app)
      {
        return g_app->m_thumbnailManager;
      }

      return nullptr;
    }

  } // namespace Editor
} // namespace ToolKit
