/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Anchor.h"
#include "AndroidBuildWindow.h"
#include "App.h"
#include "ConsoleWindow.h"
#include "EditorBackendBindings.h"
#include "EditorCamera.h"
#include "EditorCanvas.h"
#include "EditorEnvironmentComponent.h"
#include "EditorLightProbeVolumeComponent.h"
#include "EditorText.h"
#include "EditorViewport2d.h"
#include "Gizmo.h"
#include "Grid.h"
#include "Mod.h"
#include "PopupWindows.h"
#include "PreviewViewport.h"
#include "Stats.h"
#include "UI.h"

#include <Common/PlatformHelper.h>
#include <Common/SDLEventPool.h>
#include <Common/SplashScreen.h>
#include <FileManager.h>
#include <Platform.h>
#include <PluginManager.h>
#include <RenderDocModule.h>
#include <SDL.h>
#include <Types.h>
#include <imgui/backends/imgui_impl_sdl2.h>
#include <imgui/imgui.h>
#include <locale.h>

SDL_Window* g_window            = nullptr;
void* g_context                 = nullptr;

// Main loop signal handle.
bool g_running                  = true;

// ToolKit Application main handle.
ToolKit::Editor::App* g_app     = nullptr;

ToolKit::SplashScreen* g_splash = nullptr;
static bool s_initDone          = false;

namespace ToolKit
{
  namespace Editor
  {

    // ToolKit main handle.
    Main* g_proxy                             = nullptr;

    // External event pool that collect and convert system events to toolkit events.
    SDLEventPool<TK_PLATFORM>* g_sdlEventPool = nullptr;

    void HandleArguments(char* argv[], int argc)
    {
      if (!g_app)
      {
        return;
      }
      String workspacePath;
      String projectName;
      for (int i = 1; i < argc; ++i)
      {
        if (strcmp(argv[i], "--workspace") == 0 && i + 1 < argc)
        {
          workspacePath = argv[i + 1];
          if (workspacePath.front() == '"' && workspacePath.back() == '"')
          {
            workspacePath = workspacePath.substr(1, workspacePath.length() - 2);
          }
          ++i;
        }
        else if (strcmp(argv[i], "--project-name") == 0 && i + 1 < argc)
        {
          projectName = argv[i + 1];
          if (projectName.front() == '"' && projectName.back() == '"')
          {
            projectName = projectName.substr(1, projectName.length() - 2);
          }
          ++i;
        }
      }

      if (!workspacePath.empty())
      {
        g_app->m_workspace->SetDefaultWorkspace(workspacePath);
        g_app->m_workspace->RefreshProjects();
      }
      if (!projectName.empty())
      {
        Project targetProject;
        targetProject.name = projectName;
        bool found         = false;
        for (const auto& proj : g_app->m_workspace->m_projects)
        {
          if (proj.name == projectName)
          {
            targetProject = proj;
            found         = true;
            break;
          }
        }

        if (found)
        {
          g_app->m_workspace->SetActiveProject(targetProject);
        }
      }
    }

    // Populates the per-user config dir with stock Workspace.settings,
    // Editor.settings, etc. so the editor has a working set on first
    // launch. The platform-specific config dir is resolved centrally
    // by PlatformHelpers::GetUserConfigDir() (declared in Common/PlatformHelper.h)
    // -- no #ifdef here.
    void CreateAppData()
    {
      String appData = PlatformHelpers::GetUserConfigDir();
      if (appData.empty())
      {
        return;
      }

      std::array<String, 7> files = {
          "Workspace.settings",
          "Editor.settings",
          "UILayout.ini",
          "Engine.settings",
          "DarkTheme.settings",
          "GreyTheme.settings",
          "LightTheme.settings",
      };

      String cfgPath              = ConcatPaths({String(appData), "ToolKit", "Config"});

      // Create ToolKit Config directory if not exist
      bool doesConfigFolderExists = true;
      if (!CheckSystemFile(cfgPath))
      {
        doesConfigFolderExists = std::filesystem::create_directories(cfgPath);
      }

      // Copy config files if they don't exist
      if (doesConfigFolderExists)
      {
        for (int i = 0; i < (int) files.size(); i++)
        {
          String targetFile = ConcatPaths({cfgPath, files[i]});
          if (!CheckSystemFile(targetFile))
          {
            String sourceFile = ConcatPaths({ConfigPath(), files[i]});
            if (CheckSystemFile(sourceFile))
            {
              std::filesystem::copy(sourceFile, targetFile, std::filesystem::copy_options::overwrite_existing);
            }
          }
        }
      }

      // Create Path.txt file with parent directory of current path
      String pathFile = ConcatPaths({cfgPath, "Path.txt"});

      std::fstream file;
      file.open(pathFile, std::ios::trunc | std::ios::out);
      if (file.is_open())
      {
        std::filesystem::path path = std::filesystem::current_path();
        if (path.has_parent_path())
        {
          String utf8Path = PathToString(path.parent_path());
          utf8Path.erase(remove(utf8Path.begin(), utf8Path.end(), '\"'), utf8Path.end());
          UnixifyPath(utf8Path);

          file << utf8Path;
        }
        file.close();
      }

      Main::GetInstance()->SetConfigPath(cfgPath);
    }

    void ProcessEvent(const SDL_Event& e)
    {
      if (e.type == SDL_WINDOWEVENT)
      {
        if (e.window.event == SDL_WINDOWEVENT_RESIZED)
        {
          g_app->OnResize(e.window.data1, e.window.data2);
        }

        if (e.window.event == SDL_WINDOWEVENT_MAXIMIZED)
        {
          g_app->m_windowMaximized = true;
        }

        if (e.window.event == SDL_WINDOWEVENT_RESTORED)
        {
          g_app->m_windowMaximized = false;
        }
      }

      if (e.type == SDL_DROPFILE)
      {
        g_app->ManageDropfile(e.drop.file);
      }

      if (e.type == SDL_QUIT)
      {
        g_app->OnQuit();
      }

      if (g_app->m_mouseLock.ProcessEvent(e))
      {
        // A game viewport holds the mouse, the editor UI around it stays out of the input.
        return;
      }

      ImGui_ImplSDL2_ProcessEvent(&e);
    }

    void PreInit()
    {
      PlatformHelpers::SetWorkingDirectoryToBinFolder();

      g_sdlEventPool = new SDLEventPool<TK_PLATFORM>();

      // PreInit Main
      g_proxy        = new Main();
      Main::SetProxy(g_proxy);
      CreateAppData();
      g_proxy->PreInit();

      // Arm the capture module before any graphics object exists: RenderDoc
      // wants its capture options set before the graphics API is initialised,
      // and the module only finds the library when the process was started
      // through RenderDoc. A plain start leaves capture unavailable, which is
      // the normal case.
      RenderDoc::Init();

      // Platform dependent function assignments.
      GetPluginManager()->FreeModule      = &PlatformHelpers::TKFreeModule;
      GetPluginManager()->LoadModule      = &PlatformHelpers::TKLoadModule;
      GetPluginManager()->GetFunction     = &PlatformHelpers::TKGetFunction;
      GetPluginManager()->GetCreationTime = &PlatformHelpers::GetCreationTime;
      GetLogger()->SetPlatformConsoleFn([](LogType type, const String& msg) -> void
                                        { ToolKit::PlatformHelpers::OutputLog((int) type, msg.c_str()); });
    }

    void Init(int argc, char* argv[])
    {
      EngineSettings& settings  = GetEngineSettings();
      const String settingsFile = EngineSettingsPath();
      settings.Load(settingsFile);

      // Init SDL
      if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) < 0)
      {
        g_running = false;
      }
      else
      {
        EditorBackendBindings::PrepareWindowAttributes();

        const uint32_t windowFlags = EditorBackendBindings::GetSDLWindowFlags() | SDL_WINDOW_HIDDEN |
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_BORDERLESS;

        g_window = SDL_CreateWindow(settings.m_window->GetNameVal().c_str(),
                                    SDL_WINDOWPOS_CENTERED,
                                    SDL_WINDOWPOS_CENTERED,
                                    512,
                                    512,
                                    windowFlags);

        if (g_window == nullptr)
        {
          TK_ERR("SDL_CreateWindow Error: %s", SDL_GetError());
          g_running = false;
        }
        else
        {
          String splashFile = TexturePath("splash.png", true);
          String fontFile   = FontPath("LiberationSans-Regular.ttf", true);
          String infoText   = TKVersionStr + "  " + (TKVulkan ? "Vulkan" : "OpenGL");
          g_splash          = new ToolKit::SplashScreen(splashFile, fontFile, infoText);
          g_splash->Show(512, 512);
          g_splash->SetProgress(25.0f);
          g_splash->SetInfoText("Initializing Engine");

          g_context = EditorBackendBindings::CreateGraphicsContext(g_window);

#ifndef TK_VULKAN // vulkan does not have a context like this
          if (g_context == nullptr)
          {
            g_running = false;
          }
          else
#endif
          {
            // Init graphics backend.
            ToolKit::IGraphicsBackend::BackendInitParams initParams;
            EditorBackendBindings::FillBackendInitParams(initParams, g_window);
            initParams.errorCallback = [](const std::string& msg) -> void
            {
              if (g_app == nullptr)
              {
                return;
              }

              if (g_app->m_showGraphicsApiErrors)
              {
                TK_ERR(msg.c_str());
              }

              GetLogger()->WritePlatformConsole(LogType::Error, msg.c_str());
            };
            g_proxy->m_renderSys->InitGraphics(initParams);

            // Backend (GL context or Vulkan swapchain) now exists, so the backbuffer's actual sRGB
            // status can be queried. On GL this reads the SRGB_CAPABLE attribute the driver
            // settled on; on Vulkan it inspects the picked swapchain format. Must run *before*
            // anything that reads m_backbufferFormatIsSRGB (e.g. UI::Init's gamma-encode flag).
            g_proxy->m_renderSys->m_backbufferFormatIsSRGB = EditorBackendBindings::IsBackbufferSrgb();

            g_proxy->m_renderSys->SetPresentCallback([]() { EditorBackendBindings::PresentBackbuffer(g_window); });

            // Init Main.
            // Register app specific classes to toolkit.
            for (auto fn : GetRegisterFnList())
            {
              fn();
            }

            // Override editor classes.
            ObjectFactory* objFactory = GetObjectFactory();
            objFactory->Override<EditorDirectionalLight, DirectionalLight>();
            objFactory->Override<EditorPointLight, PointLight>();
            objFactory->Override<EditorSpotLight, SpotLight>();
            objFactory->Override<EditorScene, Scene>();
            objFactory->Override<EditorCamera, Camera>();
            objFactory->Override<EditorCanvas, Canvas>();
            objFactory->Override<EditorText, Text>();
            objFactory->Override<EditorEnvironmentComponent, EnvironmentComponent>();
            objFactory->Override<EditorLightProbeVolumeComponent, LightProbeVolumeComponent>();

            // Let editor use actual resource path instead of the one in the pak file.
            // pak maybe not upto date.
            GetFileManager()->m_ignorePakFile = true;

            // Override SceneManager.
            SafeDel(g_proxy->m_sceneManager);
            g_proxy->m_sceneManager = new EditorSceneManager();
            g_proxy->Init();

            // Set defaults
            EditorBackendBindings::SetSwapInterval(0);

            // Get the display bounds for the primary display
            SDL_Rect displayBounds;
            if (SDL_GetDisplayUsableBounds(0, &displayBounds) == 0)
            {
              // Clamp the requested window size to the display bounds
              uint width  = settings.m_window->GetWidthVal();
              uint height = settings.m_window->GetHeightVal();
              settings.m_window->SetWidthVal(glm::min(width, (uint) displayBounds.w));
              settings.m_window->SetHeightVal(glm::min(height, (uint) displayBounds.h));
            }
            else
            {
              TK_ERR("SDL_GetDisplayBounds Error: %s", SDL_GetError());
            }

            g_app = new App(settings.m_window->GetWidthVal(), settings.m_window->GetHeightVal());

            // Tell the engine how to report its build: the platform layer reads the timestamp of the
            // library that is actually loaded, the core stays free of module handles.
            SetEngineBuildStampFn(&PlatformHelpers::GetModuleBuildStamp);
            SetLocalTimeFn(&PlatformHelpers::ToLocalTime);

            HandleArguments(argv, argc);
            g_app->m_displayBounds  = UVec2(displayBounds.w, displayBounds.h);
            g_app->m_sysComExecFn   = &ToolKit::PlatformHelpers::SysComExec;
            g_app->m_shellOpenDirFn = &ToolKit::PlatformHelpers::OpenExplorer;

            g_splash->SetProgress(50.0f);
            g_splash->SetInfoText("Initializing Editor");

            g_app->Init();

            g_splash->SetProgress(100.0f);
            g_splash->SetInfoText("Ready");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            // The editor window has to take the input focus while the splash screen is still on
            // screen, because the splash window is the foreground window and its process is this
            // one. Destroying the splash first -- what this code used to do -- makes Windows hand
            // the foreground to another window, and a window that is shown right after that has
            // nobody left to inherit it from: SetForegroundWindow is refused.
            //
            // That refusal is what broke the keyboard. The editor window still gets the OS focus
            // inside its own, now background, thread, but SDL only records a keyboard focus gain
            // in WIN_UpdateFocus when GetForegroundWindow() returns the window. SDL's keyboard
            // focus therefore stays NULL, every key event it posts carries window id 0 (it is
            // taken from the keyboard focus window), and ImGui_ImplSDL2_ProcessEvent drops key
            // events whose window id does not resolve to a viewport. Mouse events keep the id of
            // the window that received them, which is why the mouse kept working while WASD and
            // text input did not, and why clicking the taskbar icon (a real activation, the one
            // this call borrows from the still visible splash) brought the keyboard back.
            //
            // Showing the window is not enough on its own: ShowWindow(SW_SHOW) is not required to
            // activate a window when somebody else holds the foreground. SDL_RaiseWindow with
            // SDL_HINT_FORCE_RAISEWINDOW set is the call that does it (see below).
            SDL_ShowWindow(g_window);

            // A plain SDL_RaiseWindow is not enough either: its Win32 implementation calls
            // SetForegroundWindow and Windows refuses that while the calling process is not the
            // foreground process. SDL_HINT_FORCE_RAISEWINDOW switches it to the forceful path for
            // this one call -- attach to the foreground thread, move the window to the top and back,
            // SetForegroundWindow, then SetFocus -- which is what actually brings the editor to the
            // front and focuses it. The hint is reset immediately because it would otherwise apply
            // to every later raise, including the ones ImGui does for its own popup windows.
            SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
            SDL_RaiseWindow(g_window);
            SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "0");

            // The editor window owns the foreground now, so the splash can be destroyed without
            // taking the editor's activation with it. Destroying it also clears SDL's keyboard
            // focus when the destroyed window owns it, which is another reason to get the editor
            // window focused first.
            g_splash->Hide();
            delete g_splash;
            g_splash = nullptr;

            // The frame and the maximize come after the splash is gone, so the SDL window events
            // the OS generates for them are still queued when the editor's first frame pumps SDL
            // instead of being consumed by the splash thread's own poll loop. App::OnResize learns
            // the size of the window from SDL_WINDOWEVENT_RESIZED, and a swallowed resize event
            // would leave the renderer at the size the window had before the maximize.
            SDL_SetWindowBordered(g_window, SDL_TRUE);
            SDL_SetWindowResizable(g_window, SDL_TRUE);

            // Maximizing is what the project settings recorded, and it has to happen here, after
            // SDL_SetWindowResizable: SDL refuses to maximize a window that is not resizable yet
            // (WIN_MaximizeWindow checks SDL_WINDOW_RESIZABLE), and the window the editor creates
            // only becomes resizable at this point. The maximize the editor applied while the
            // window was still hidden and non-resizable did nothing, so the editor always came
            // back at its un-maximized size whatever the settings said.
            //
            // It also has to stay after the raise: the forceful path calls
            // ShowWindow(SW_RESTORE), so a maximize applied before it would be undone.
            if (g_app->m_windowMaximized)
            {
              SDL_MaximizeWindow(g_window);
            }

            // SDL owns the window on both platforms, so the application
            // icon has to be applied through SDL once the window exists.
            // Windows re-sends WM_SETICON with the icon Editor.rc embeds
            // in the executable; Linux publishes the engine's app.png as
            // _NET_WM_ICON, which is what the title bar and the task bar
            // render. The window is passed for the Linux side and ignored
            // by the Win32 one -- see Common/LinuxUtils.h and
            // Common/Win32Utils.h.
            PlatformHelpers::UpdateAppIcon(g_window);

            // A window icon is not enough on Linux: the dock, the
            // application menu and the file manager read the icon from a
            // .desktop entry, and tie the running window to it through
            // WM_CLASS. Windows needs nothing here.
            PlatformHelpers::RegisterAppDesktopEntry("ToolKit Editor", PlatformHelpers::EditorAppIconFile);

            // Register update functions
            TKUpdateFn preUpdateFn = [](float deltaTime)
            {
              SDL_Event sdlEvent;
              while (SDL_PollEvent(&sdlEvent))
              {
                g_sdlEventPool->PoolEvent(sdlEvent);
                ProcessEvent(sdlEvent);
              }

              g_app->Frame(deltaTime);
            };

            g_proxy->RegisterPreUpdateFunction(preUpdateFn);

            TKUpdateFn postUpdateFn = [](float deltaTime)
            {
              g_proxy->m_renderSys->Present();
              g_sdlEventPool->ClearPool(); // Clear after consumption.
            };

            g_proxy->RegisterPostUpdateFunction(postUpdateFn);

            // Post init the engine after editor is up.
            g_proxy->PostInit();
          }
        }
      }
    }

    void Exit()
    {
      // Release the capture module while the engine is still alive: it drops
      // the engine request handler, its console commands and the RenderDoc API
      // it borrowed.
      RenderDoc::Shutdown();

      g_app->Destroy();

      g_proxy->PreUninit();
      g_proxy->Uninit();

      SafeDel(g_app);

      g_proxy->PostUninit();
      SafeDel(g_proxy);

      SafeDel(g_sdlEventPool);
      EditorBackendBindings::DestroyGraphicsContext(g_context);
      g_context = nullptr;
      SDL_DestroyWindow(g_window);
      SDL_Quit();

      g_running = false;
    }

    void TK_Loop()
    {
      while (g_running)
      {
        if (g_proxy->SyncFrameTime())
        {
          // A capture has to bracket a whole frame, present included, so the
          // module picks up a queued request (or a request file an external tool
          // dropped into the capture directory) and opens the capture before the
          // frame starts, then closes it once the frame has been presented.
          RenderDoc::BeginFrame();

          g_proxy->FrameBegin();
          g_proxy->FrameUpdate();
          g_proxy->FrameEnd();

          RenderDoc::EndFrame();

          g_app->m_fps = g_proxy->GetCurrentFPS();
        }
      }
    }

    int ToolKit_Main(int argc, char* argv[])
    {
      PreInit();
      Init(argc, argv);

      TK_Loop();

      Exit();
      return 0;
    }

  } // namespace Editor
} // namespace ToolKit

int main(int argc, char* argv[])
{
  setlocale(LC_ALL, ".UTF-8");
  setlocale(LC_NUMERIC, "C");

#if defined(TK_DEBUG) && defined(_WIN32) && defined(_MSC_VER)
  _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif

  return ToolKit::Editor::ToolKit_Main(argc, argv);
}
