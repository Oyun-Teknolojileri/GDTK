/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Platform.h"

#ifdef TK_WIN
  #include "Platform/windows_main.h"
#endif
#ifdef TK_WEB
  #include "Platform/web_main.h"
#endif
#ifdef TK_ANDROID
  #include "Platform/android_main.h"
#endif
#ifdef TK_LINUX
  #include "Platform/linux_main.h"
#endif

#include "Common/SDLEventPool.h"
#include "Common/SDLMouseLock.h"
#include "EngineSettings.h"
#include "GameRenderer.h"
#include "GameViewport.h"
#include "InputManager.h"
#include "OpenGL/TKOpenGL.h"
#include "Plugin.h"
#include "SDL.h"
#include "Scene.h"
#include "Profiler.h"
#include "ToolKit.h"
#include "Types.h"
#include "UIManager.h"

namespace ToolKit
{
  Game* g_game                              = nullptr;
  bool g_running                            = true;
  SDL_Window* g_window                      = nullptr;
  SDL_GLContext g_context                   = nullptr;
  Main* g_proxy                             = nullptr;
  EngineSettings* g_engineSettings          = nullptr;
  SDLEventPool<TK_PLATFORM>* g_sdlEventPool = nullptr;
  GameRenderer* g_gameRenderer              = nullptr;

  // Holds the mouse in the game viewport when the game locks it through the input manager.
  SDLMouseLock* g_mouseLock                 = nullptr;

  // Owned by the game loop, released in Exit() before the engine tears down. It must not be a
  // function local static: a viewport owns a render target and a framebuffer, so letting process
  // exit destroy it would release engine resources after ToolKit is gone.
  ViewportPtr g_viewport                    = nullptr;

  // Setup.
  const char* g_appName                     = "ToolKit";
  const uint g_targetFps                    = 120;

  void ProcessEvent(const SDL_Event& e)
  {
    if (e.type == SDL_QUIT)
    {
      g_running = false;
    }
  }

  void PreInit()
  {
    g_sdlEventPool = new SDLEventPool<TK_PLATFORM>();

    // PreInit Main
    g_proxy        = new Main();
    Main::SetProxy(g_proxy);

    g_proxy->PreInit();

    PlatformPreInit(g_proxy);
  }

  void Init()
  {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) < 0)
    {
      g_running = false;
      return;
    }

    if constexpr (TK_PLATFORM == PLATFORM::TKWindows)
    {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
      SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 1);
    }
    else
    {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    }

    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

    SDL_DisplayMode DM;
    SDL_GetCurrentDisplayMode(0, &DM);

    String settingsFile = ConcatPaths({ConfigPath(), "Engine.settings"});
    g_proxy->m_engineSettings->Load(settingsFile);
    g_engineSettings = g_proxy->m_engineSettings;
    if (g_engineSettings->m_window->GetFullScreenVal())
    {
      g_engineSettings->m_window->SetWidthVal(DM.w);
      g_engineSettings->m_window->SetHeightVal(DM.h);
    }

    PlatformAdjustEngineSettings(DM.w, DM.h, g_engineSettings);

    g_window = SDL_CreateWindow(g_appName,
                                SDL_WINDOWPOS_CENTERED,
                                SDL_WINDOWPOS_CENTERED,
                                g_engineSettings->m_window->GetWidthVal(),
                                g_engineSettings->m_window->GetHeightVal(),
                                PLATFORM_SDL_FLAGS | SDL_WINDOW_BORDERLESS);

    if (g_window == nullptr)
    {
      const char* error = SDL_GetError();
      TK_LOG("%s", error);
      g_running = false;
      return;
    }

    g_context = SDL_GL_CreateContext(g_window);
    if (g_context == nullptr)
    {
      const char* error = SDL_GetError();
      TK_LOG("%s", error);
      g_running = false;
      return;
    }

    int srgbFlag = 0;
    SDL_GL_GetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, &srgbFlag);
    g_proxy->m_renderSys->m_backbufferFormatIsSRGB = (srgbFlag == 1);

    SDL_GL_MakeCurrent(g_window, g_context);
    const char* error = SDL_GetError();
    TK_LOG("%s", error);

    // Init OpenGl.
    ToolKit::IGraphicsBackend::BackendInitParams initParams;
    initParams.getProcAddress = (void*) SDL_GL_GetProcAddress;
    initParams.errorCallback  = [](const String& msg) { TK_LOG("%s", msg.c_str()); };
    g_proxy->m_renderSys->InitGraphics(initParams);
    g_proxy->m_renderSys->SetPresentCallback([]() { SDL_GL_SwapWindow(g_window); });

    // Set defaults
    if constexpr (TK_PLATFORM != PLATFORM::TKWeb)
    {
      // SDL2 answers 0 on success and -1 on failure, so only a non zero answer falls back.
      if (SDL_GL_SetSwapInterval(-1) != 0) // Try adaptive VSync.
      {
        if (SDL_GL_SetSwapInterval(1) != 0) // VSync.
        {
          TK_ERR("VSync can't be set. SDL Error: %s", SDL_GetError());
        }
      }
    }

    // ToolKit Init
    g_proxy->Init();

    // The hierarchical profiler times every pass and draw scope. Nothing in a game reads it, and on a
    // phone it is not free: reading the cycle counter traps into the kernel on some ARM devices, which
    // cost 5 ms of a 60 ms frame on a Mali G71 phone. A game that wants it switches it back on. While off,
    // every TK_PROFILE_* scope costs one flag test.
    //
    // Stats (Stats.h) are a separate switch and stay on: draw counters, the gpu debug groups frame
    // debuggers show as passes, and the gpu frame time. Stats::SetStatsEnabled(false) drops those too.
    Profiler::SetProfilerEnabled(false);

    // The game viewport covers the whole window, its content area is already in window coordinates.
    g_mouseLock = new SDLMouseLock(
        [](Viewport* viewport, SDL_Rect* rect) -> SDL_Window*
        {
          rect->x = (int) viewport->m_contentAreaLocation.x;
          rect->y = (int) viewport->m_contentAreaLocation.y;
          rect->w = (int) viewport->m_wndContentAreaSize.x;
          rect->h = (int) viewport->m_wndContentAreaSize.y;
          return g_window;
        });

    GetInputManager()->SetPlatformLockFn([](MouseLockMode mode, Viewport* viewport) -> bool
                                         { return g_mouseLock->Apply(mode, viewport); });

    // Register pre update function.
    TKUpdateFn preUpdateFn = [](float deltaTime)
    {
      SDL_Event sdlEvent;
      while (SDL_PollEvent(&sdlEvent))
      {
        g_sdlEventPool->PoolEvent(sdlEvent);
        ProcessEvent(sdlEvent);
      }

      // One-time app initialization (viewport + game) on the first frame.
      if (g_viewport == nullptr)
      {
        uint width  = g_engineSettings->m_window->GetWidthVal();
        uint height = g_engineSettings->m_window->GetHeightVal();

        // Init viewport and window size.
        g_viewport  = MakeNewPtr<GameViewport>((float) width, (float) height);
        GetUIManager()->RegisterViewport(g_viewport);
        GetRenderSystem()->SetAppWindowSize(width, height);

        // Update window.
        SDL_SetWindowSize(g_window, width, height);
        SDL_SetWindowBordered(g_window, SDL_TRUE);
        SDL_SetWindowResizable(g_window, SDL_TRUE);

        // Init game.
        g_game = new Game();
        g_game->SetViewport(g_viewport);
        g_game->Init(g_proxy);
        g_game->m_currentState = PluginState::Running;
        g_gameRenderer         = new GameRenderer();
        g_game->OnPlay();
      }
      else
      {
        // Execute and display the app frames.
        g_viewport->Update(deltaTime);
        g_game->Frame(deltaTime);

        GameRendererParams params;
        params.viewport = g_viewport;

        if (ScenePtr scene = GetSceneManager()->GetCurrentScene())
        {
          params.postProcessSettings = scene->m_postProcessSettings;
          params.scene               = scene;
        }

        g_gameRenderer->SetParams(params);

        GetRenderSystem()->AddRenderTask(
            {[deltaTime](Renderer* renderer) -> void { g_gameRenderer->Render(renderer); }});

        g_running = g_running && g_game->m_currentState != PluginState::Stop;
      }
    };
    g_proxy->RegisterPreUpdateFunction(preUpdateFn);

    // Register post update function.
    TKUpdateFn postUpdateFn = [](float deltaTime)
    {
      SDL_GL_MakeCurrent(g_window, g_context);
      g_proxy->m_renderSys->Present();

      g_sdlEventPool->ClearPool(); // Clear after consumption.
    };
    g_proxy->RegisterPostUpdateFunction(postUpdateFn);
  }

  void Exit()
  {
    SafeDel(g_gameRenderer);

    if (g_game != nullptr)
    {
      // Game holds the viewport (GamePlugin::SetViewport), so it has to go before the engine.
      g_game->Destroy();
      SafeDel(g_game);
    }

    // Release everything the game keeps alive that owns engine resources. Only the engine
    // teardown below may outlive them.
    g_viewport       = nullptr;
    g_engineSettings = nullptr;

    g_proxy->PreUninit();
    g_proxy->Uninit();
    g_proxy->PostUninit();

    SafeDel(g_proxy);
    SafeDel(g_sdlEventPool);

    // The input manager gave the mouse back in Uninit, nothing calls into the lock anymore.
    SafeDel(g_mouseLock);

    SDL_DestroyWindow(g_window);
    SDL_Quit();

    g_running = false;
  }

  void TK_Loop()
  {
    if (g_proxy->SyncFrameTime())
    {
      g_proxy->FrameBegin();
      g_proxy->FrameUpdate();
      g_proxy->FrameEnd();
    }
  }

  int ToolKit_Main(int argc, char* argv[])
  {
    PreInit();
    Init();

    PlatformMainLoop(&g_running, TK_Loop);

    Exit();
    return 0;
  }
} // namespace ToolKit

int main(int argc, char* argv[]) { return ToolKit::ToolKit_Main(argc, argv); }