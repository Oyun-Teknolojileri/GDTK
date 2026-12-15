/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ToolKit.h"

#include "Audio.h"
#include "EngineSettings.h"
#include "FileManager.h"
#include "GpuProgram.h"
#include "InputManager.h"
#include "Logger.h"
#include "Material.h"
#include "Mesh.h"
#include "Object.h"
#include "ObjectFactory.h"
#include "PluginManager.h"
#include "RHI.h"
#include "RenderSystem.h"
#include "Renderer.h"
#include "Scene.h"
#include "Shader.h"
#include "Profiler.h"
#include "Stats.h"
#include "TKAssert.h"
#include "Threads.h"
#include "UIManager.h"

#include <map>

#include "DebugNew.h"

namespace ToolKit
{

  ObjectRegistry::ObjectRegistry()
  {
    ObjectId seed = time(nullptr) + ((ObjectId) (this) ^ m_randomXor[0]);
    Xoroshiro128PlusSeed(m_randomXor, seed);
  }

  ObjectId ObjectRegistry::GenerateId()
  {
    ObjectId id;
    SpinlockGuard lock(m_uniqueIdWriteLock);

    do
    {
      id = Xoroshiro128Plus(m_randomXor);
    } while (m_uniqueIds.find(id) != m_uniqueIds.end() || id == NullHandle);

    m_uniqueIds.insert(id);
    return id;
  }

  void ObjectRegistry::RegisterId(ObjectId val)
  {
    SpinlockGuard lock(m_uniqueIdWriteLock);
    m_uniqueIds.insert(val);
  }

  bool ObjectRegistry::IsIdAvailable(ObjectId val)
  {
    SpinlockGuard lock(m_uniqueIdWriteLock);
    bool available = (m_uniqueIds.find(val) == m_uniqueIds.end());
    return available;
  }

  void ObjectRegistry::ReleaseId(ObjectId val)
  {
    SpinlockGuard lock(m_uniqueIdWriteLock);
    m_uniqueIds.erase(val);
  }

  void ObjectRegistry::ObjectCreated() { m_liveObjectCount.fetch_add(1, std::memory_order_relaxed); }

  void ObjectRegistry::ObjectDestroyed(const Object* object)
  {
    m_liveObjectCount.fetch_sub(1, std::memory_order_relaxed);

#ifdef TK_DEBUG
    std::lock_guard<std::mutex> guard(m_liveObjectLock);
    m_liveObjects.erase(object);
#endif
  }

  uint64 ObjectRegistry::LiveObjectCount() const { return m_liveObjectCount.load(std::memory_order_relaxed); }

#ifdef TK_DEBUG
  void ObjectRegistry::TrackObject(const Object* object, const String& className)
  {
    std::lock_guard<std::mutex> guard(m_liveObjectLock);

    // Tracking is keyed by address and only Object::ParameterConstructor() calls it, so seeing
    // an address twice means ParameterConstructor() ran twice on one object. The second run
    // generates a second id and leaves the first one allocated forever.
    TK_ASSERT_ONCE(m_liveObjects.find(object) == m_liveObjects.end() &&
                   "ParameterConstructor() ran twice on one object.");

    m_liveObjects[object] = className;
  }

  String ObjectRegistry::DescribeLiveObjects() const
  {
    std::lock_guard<std::mutex> guard(m_liveObjectLock);

    std::map<String, uint64> byClass;
    for (const auto& entry : m_liveObjects)
    {
      byClass[entry.second]++;
    }

    String out = "  live objects by class (total=" + std::to_string(m_liveObjects.size()) + "):";
    for (const auto& entry : byClass)
    {
      out += " " + entry.first + "=" + std::to_string(entry.second);
    }
    return out;
  }
#endif

  Main* Main::m_proxy = nullptr;

  static const char* (*g_engineBuildStampFn)() = nullptr;

  void SetEngineBuildStampFn(const char* (*fn)()) { g_engineBuildStampFn = fn; }

  static LocalTimeFn g_localTimeFn = nullptr;

  void SetLocalTimeFn(LocalTimeFn fn) { g_localTimeFn = fn; }

  String GetLocalTimeStamp(const char* format)
  {
    const std::time_t now = std::time(nullptr);
    std::tm local         = {};
    if (g_localTimeFn != nullptr && g_localTimeFn(now, &local))
    {
      char buffer[64] = {};
      if (std::strftime(buffer, sizeof(buffer), format, &local) > 0)
      {
        return String(buffer);
      }
    }

    return std::to_string(int64(now));
  }

  const char* GetEngineBuildStamp()
  {
    // The host knows how to read the timestamp of the library it loaded; the core does not touch the
    // platform for it. Without a hook this falls back to the compile time of this translation unit,
    // which only moves when this file is rebuilt.
    if (g_engineBuildStampFn != nullptr)
    {
      return g_engineBuildStampFn();
    }

    return __DATE__ " " __TIME__;
  }

  Main::Main()
  {
    // Start Timer.
    GetElapsedMilliSeconds();

    m_logger = new Logger();
    m_logger->Log("Main Constructed");

    m_tkStats    = CreateTKStats();
    m_tkProfiler = new TKProfiler();
  }

  Main::~Main()
  {
    ClearPreUpdateFunctions();
    ClearPostUpdateFunctions();

    assert(m_initiated == false && "Uninitiate before destruct");
    m_proxy = nullptr;

    DestroyTKStats(m_tkStats);
    m_tkStats = nullptr;

    SafeDel(m_tkProfiler);

    m_logger->Log("Main Destructed");
    SafeDel(m_logger);
  }

  void Main::PreInit()
  {
    assert(m_preInitiated == false && "Main already preInitialized");

    if (m_preInitiated)
    {
      return;
    }

    m_logger->Log("Main PreInit");

    m_objectFactory = new ObjectFactory();
    m_objectFactory->Init();

    m_gpuBuffers      = new GlobalGpuBuffers();

    m_workerManager   = new WorkerManager();
    m_engineSettings  = new EngineSettings();

    m_renderSys       = new RenderSystem();
    m_pluginManager   = new PluginManager();
    m_animationMan    = new AnimationManager();
    m_animationPlayer = new AnimationPlayer();
    m_textureMan      = new TextureManager();
    m_meshMan         = new MeshManager();
    m_spriteSheetMan  = new SpriteSheetManager();
    m_audioMan        = new AudioManager();
    m_shaderMan       = new ShaderManager();
    m_materialManager = new MaterialManager();
    m_sceneManager    = new SceneManager();
    m_uiManager       = new UIManager();
    m_inputManager    = new InputManager();
    m_skeletonManager = new SkeletonManager();
    m_fileManager     = new FileManager();

    m_preInitiated    = true;
  }

  void Main::Init()
  {
    assert(m_preInitiated && "Preinitialize first");
    assert(m_initiated == false && "Main already initialized");

    if (m_initiated)
    {
      return;
    }

    m_logger->Log("Main Init");

    m_workerManager->Init();
    m_animationMan->Init();
    m_textureMan->Init();
    m_meshMan->Init();
    m_spriteSheetMan->Init();
    m_audioMan->Init();
    m_shaderMan->Init();
    m_materialManager->Init();
    m_sceneManager->Init();
    m_skeletonManager->Init();
    m_renderSys->Init();

    m_timing.Init(m_engineSettings->m_graphics->GetFPSVal());

    m_gpuBuffers->InitGlobalGpuBuffers();

    m_initiated = true;
  }

  void Main::PostInit() { m_pluginManager->Init(); }

  void Main::PreUninit() {}

  void Main::Uninit()
  {
    m_logger->Log("Main Uninit");

    m_animationPlayer->Destroy();
    m_animationMan->Uninit();
    m_textureMan->Uninit();
    m_meshMan->Uninit();
    m_spriteSheetMan->Uninit();
    m_audioMan->Uninit();
    m_shaderMan->Uninit();
    m_materialManager->Uninit();
    m_sceneManager->Uninit();
    m_skeletonManager->Uninit();
    m_inputManager->Uninit();

    m_initiated    = false;
    m_preInitiated = false;
  }

  void Main::PostUninit()
  {
    m_logger->Log("Main PostUninit");

    m_pluginManager->UnInit();

    SafeDel(m_gpuBuffers);
    SafeDel(m_pluginManager);
    SafeDel(m_animationMan);
    SafeDel(m_animationPlayer);
    SafeDel(m_textureMan);
    SafeDel(m_meshMan);
    SafeDel(m_spriteSheetMan);
    SafeDel(m_audioMan);
    SafeDel(m_shaderMan);
    SafeDel(m_materialManager);
    SafeDel(m_sceneManager);
    SafeDel(m_inputManager);
    SafeDel(m_uiManager);
    SafeDel(m_skeletonManager);
    SafeDel(m_fileManager);
    SafeDel(m_objectFactory);
    SafeDel(m_engineSettings);
    SafeDel(m_workerManager);

    // RenderSystem (and backend) must be destroyed last,
    // after all resource managers whose destructors call backend.
    SafeDel(m_renderSys);

    // Everything the engine handed out has to be gone by now. A non zero count means an
    // application static, global or cache is still holding engine objects: they will be
    // released after the engine, during exit()'s static destructors, and their UnInit can no
    // longer reach the backend. Loud in debug builds so the leak gets found, and reported in
    // release builds so a shipped game keeps exiting cleanly.
    const uint64 liveObjects = m_objectRegistry.LiveObjectCount();
    if (liveObjects > 0)
    {
      m_logger->Log("Main PostUninit: " + std::to_string(liveObjects) +
                    " engine objects outlived the engine. See AGENTS.md, "
                    "Object Lifetime & Shutdown Order.");
#ifdef TK_DEBUG
      m_logger->Log(m_objectRegistry.DescribeLiveObjects());
#endif
    }

    TK_ASSERT_ONCE(liveObjects == 0 && "Engine objects outlived the engine. See AGENTS.md, "
                                       "Object Lifetime & Shutdown Order.");

    // The engine is gone from this point on. Objects that outlive it (application level
    // statics, globals and caches holding engine resources) must release what they own
    // through the _noexcep() accessors, which return nullptr here and report the violation.
    m_proxy = nullptr;
  }

  void Main::SetConfigPath(StringView cfgPath) { m_cfgPath = cfgPath; }

  void Main::SetDefaultPath(StringView path) { m_defaultResourceRoot = path; }

  StringView Main::GetConfigPath() { return m_cfgPath; }

  Main* Main::GetInstance()
  {
    assert(m_proxy && "ToolKit is not initialized.");
    return m_proxy;
  }

  void Main::SetProxy(Main* proxy)
  {
    bool singular = m_proxy == nullptr || m_proxy == proxy;
    assert(singular && "You can only have one instance of the main");
    if (singular)
    {
      m_proxy = proxy;
    }
  }

  bool Main::SyncFrameTime()
  {
    m_timing.CurrentTime = GetElapsedMilliSeconds();
    return m_timing.CurrentTime > m_timing.LastTime + m_timing.TargetDeltaTime;
  }

  void Main::FrameBegin()
  {
    // Frame boundary for both switches: a SetProfilerEnabled / SetStatsEnabled request takes effect here, so
    // every scope and debug group a frame opens is also closed in that frame.
    Profiler::BeginProfileFrame();
    Stats::BeginStatsFrame();

    GetRenderSystem()->StartFrame();
  }

  void Main::FrameUpdate()
  {
    float deltaTime = m_timing.CurrentTime - m_timing.LastTime;

    // Call pre update callbacks
    for (const TKUpdateFn& updateFn : m_preUpdateFunctions)
    {
      updateFn(deltaTime);
    }

    Frame(deltaTime);

    // Call post update callbacks
    for (const TKUpdateFn& updateFn : m_postUpdateFunctions)
    {
      updateFn(deltaTime);
    }
  }

  void Main::FrameEnd()
  {
    m_timing.FrameCount++;
    m_timing.TimeAccum += m_timing.GetDeltaTime();
    if (m_timing.TimeAccum >= 1000.0f)
    {
      m_timing.TimeAccum       = 0;
      m_timing.FramesPerSecond = m_timing.FrameCount;
      m_timing.FrameCount      = 0;
    }

    m_timing.LastTime = m_timing.CurrentTime;
    GetRenderSystem()->EndFrame();

    // End profiler frame.
    Profiler::EndProfileFrame();
  }

  void Main::Frame(float deltaTime)
  {
    // Update external logic.
    GetPluginManager()->Update(deltaTime);

    // Update engine.
    GetAnimationPlayer()->Update(MillisecToSec(deltaTime));
    GetUIManager()->Update(deltaTime);

    // Keep the mouse lock on its viewport, which may have moved or resized this frame.
    GetInputManager()->Update();

    if (ScenePtr scene = GetSceneManager()->GetCurrentScene())
    {
      scene->Update(deltaTime);
    }

    GetRenderSystem()->DecrementSkipFrame();
    GetRenderSystem()->ExecuteRenderTasks();
  }

  void Main::RegisterPreUpdateFunction(TKUpdateFn preUpdateFn) { m_preUpdateFunctions.push_back(preUpdateFn); }

  void Main::RegisterPostUpdateFunction(TKUpdateFn postUpdateFn) { m_postUpdateFunctions.push_back(postUpdateFn); }

  void Main::ClearPreUpdateFunctions() { m_preUpdateFunctions.clear(); }

  void Main::ClearPostUpdateFunctions() { m_postUpdateFunctions.clear(); }

  int Main::GetCurrentFPS() const { return m_timing.FramesPerSecond; }

  float Main::TimeSinceStartup() const { return m_timing.CurrentTime; }

  Logger* GetLogger() { return Main::GetInstance()->m_logger; }

  RenderSystem* GetRenderSystem() { return Main::GetInstance()->m_renderSys; }

  namespace
  {
    /**
     * Reports that something reached for the engine after Main::PostUninit tore it down, which
     * means an engine object outlived the engine. Loud in debug builds so the offending static
     * or cache is found, tolerated in release builds so a shipped game does not crash while
     * exiting. Main::PostUninit reports the same violation by object count.
     */
    void ReportEngineOutlived()
    {
      TK_ASSERT_ONCE(false && "An engine object was destroyed after ToolKit was torn down. "
                              "See AGENTS.md, Object Lifetime & Shutdown Order.");
    }
  } // namespace

  RenderSystem* GetRenderSystem_noexcep()
  {
    Main* main              = Main::GetInstance_noexcep();
    RenderSystem* renderSys = main != nullptr ? main->m_renderSys : nullptr;

    if (renderSys == nullptr)
    {
      ReportEngineOutlived();
    }

    return renderSys;
  }

  IGraphicsBackend* GetBackend_noexcep()
  {
    if (RenderSystem* renderSys = GetRenderSystem_noexcep())
    {
      return renderSys->GetBackend();
    }

    return nullptr;
  }

  AnimationManager* GetAnimationManager() { return Main::GetInstance()->m_animationMan; }

  AnimationPlayer* GetAnimationPlayer() { return Main::GetInstance()->m_animationPlayer; }

  AudioManager* GetAudioManager() { return Main::GetInstance()->m_audioMan; }

  AudioManager* GetAudioManager_noexcep()
  {
    Main* main             = Main::GetInstance_noexcep();
    AudioManager* audioMan = main != nullptr ? main->m_audioMan : nullptr;

    if (audioMan == nullptr)
    {
      ReportEngineOutlived();
    }

    return audioMan;
  }

  MaterialManager* GetMaterialManager() { return Main::GetInstance()->m_materialManager; }

  MeshManager* GetMeshManager() { return Main::GetInstance()->m_meshMan; }

  ShaderManager* GetShaderManager() { return Main::GetInstance()->m_shaderMan; }

  SpriteSheetManager* GetSpriteSheetManager() { return Main::GetInstance()->m_spriteSheetMan; }

  TextureManager* GetTextureManager() { return Main::GetInstance()->m_textureMan; }

  SceneManager* GetSceneManager() { return Main::GetInstance()->m_sceneManager; }

  PluginManager* GetPluginManager() { return Main::GetInstance()->m_pluginManager; }

  ResourceManager* GetResourceManager(ClassMeta* Class)
  {
    if (Class->IsSublcassOf(Animation::StaticClass()))
    {
      return GetAnimationManager();
    }
    else if (Class->IsSublcassOf(Audio::StaticClass()))
    {
      return GetAudioManager();
    }
    else if (Class->IsSublcassOf(Material::StaticClass()))
    {
      return GetMaterialManager();
    }
    else if (Class->IsSublcassOf(SkinMesh::StaticClass()))
    {
      return GetMeshManager();
    }
    else if (Class->IsSublcassOf(Mesh::StaticClass()))
    {
      return GetMeshManager();
    }
    else if (Class->IsSublcassOf(Shader::StaticClass()))
    {
      return GetShaderManager();
    }
    else if (Class->IsSublcassOf(SpriteSheet::StaticClass()))
    {
      return GetSpriteSheetManager();
    }
    else if (Class->IsSublcassOf(Texture::StaticClass()))
    {
      return GetTextureManager();
    }
    else if (Class->IsSublcassOf(CubeMap::StaticClass()))
    {
      return GetTextureManager();
    }
    else if (Class->IsSublcassOf(RenderTarget::StaticClass()))
    {
      return GetTextureManager();
    }
    else if (Class->IsSublcassOf(Scene::StaticClass()))
    {
      return GetSceneManager();
    }

    return nullptr;
  }

  UIManager* GetUIManager() { return Main::GetInstance()->m_uiManager; }

  InputManager* GetInputManager() { return Main::GetInstance()->m_inputManager; }

  ObjectRegistry* GetObjectRegistry()
  {
    if (Main* instance = Main::GetInstance_noexcep())
    {
      return &instance->m_objectRegistry;
    }

    return nullptr;
  }

  SkeletonManager* GetSkeletonManager() { return Main::GetInstance()->m_skeletonManager; }

  FileManager* GetFileManager() { return Main::GetInstance()->m_fileManager; }

  ObjectFactory* GetObjectFactory() { return Main::GetInstance()->m_objectFactory; }

  TKStats* GetTKStats()
  {
    if (Main* main = Main::GetInstance_noexcep())
    {
      return main->m_tkStats;
    }
    else
    {
      return nullptr;
    }
  }

  TKProfiler* GetTKProfiler()
  {
    if (Main* main = Main::GetInstance_noexcep())
    {
      return main->m_tkProfiler;
    }

    return nullptr;
  }

  WorkerManager* GetWorkerManager() { return Main::GetInstance()->m_workerManager; }

  Timing* GetTiming() { return &Main::GetInstance()->m_timing; }

  EngineSettings& GetEngineSettings() { return *Main::GetInstance()->m_engineSettings; }

  TK_API String ConfigPath()
  {
    StringView path = Main::GetInstance()->GetConfigPath();
    if (!path.empty())
    {
      return String(path);
    }

    static const String res = ToAbsolutePath(ConcatPaths({".", "..", "Config"}));
    return res;
  }

  TK_API String EngineSettingsPath()
  {
    static const String res = ToAbsolutePath(ConcatPaths({ConfigPath(), "Engine.settings"}));
    return res;
  }

  String DefaultPath()
  {
    const String& defPath = Main::GetInstance()->m_defaultResourceRoot;
    if (defPath.empty())
    {
      // If no path is set, find the default path relative to the current working directory.
      // assumption is that the current working directory is the Bin folder of the engine.
      static const String res = ToAbsolutePath(ConcatPaths({"..", "Resources", "Engine"}));
      return res;
    }

    return defPath;
  }

  String ResourcePath(bool def)
  {
    if (!def)
    {
      const String& path = Main::GetInstance()->m_resourceRoot;
      if (!path.empty())
      {
        return path;
      }
    }

    return DefaultPath();
  }

  String ResourceParentPath(bool def)
  {
    String path = ResourcePath(def);
    return PathToString(std::filesystem::path(path).parent_path());
  }

  String ProcessPath(const String& file, const String& prefix, bool def)
  {
    if (HasToolKitRoot(file))
    {
      // Restore the ToolKit with a proper relative path.
      constexpr int length = sizeof("ToolKit");
      String modified      = file.substr(length);
      String path          = ConcatPaths({ResourcePath(true), prefix, modified});
      return path;
    }

    String path = ConcatPaths({ResourcePath(def), prefix, file});
    return path;
  }

  String TexturePath(const String& file, bool def) { return ProcessPath(file, "Textures", def); }

  String MeshPath(const String& file, bool def) { return ProcessPath(file, "Meshes", def); }

  String FontPath(const String& file, bool def) { return ProcessPath(file, "Fonts", def); }

  String SpritePath(const String& file, bool def) { return ProcessPath(file, "Sprites", def); }

  String AudioPath(const String& file, bool def) { return ProcessPath(file, "Audio", def); }

  String AnimationPath(const String& file, bool def) { return ProcessPath(file, "Meshes", def); }

  String SkeletonPath(const String& file, bool def) { return ProcessPath(file, "Meshes", def); }

  String ShaderPath(const String& file, bool def) { return ProcessPath(file, "Shaders", def); }

  String MaterialPath(const String& file, bool def) { return ProcessPath(file, "Materials", def); }

  String ScenePath(const String& file, bool def) { return ProcessPath(file, "Scenes", def); }

  String PrefabPath(const String& file, bool def) { return ProcessPath(file, "Prefabs", def); }

  String LayerPath(const String& file, bool def) { return ProcessPath(file, "Layers", def); }

  String PluginPath(const String& file, bool def)
  {
    String path        = ConcatPaths({"Plugins", file, "Codes", "Bin"});
    path               = ProcessPath(file, path, def);

    String resourceStr = "Resources" + GetPathSeparatorAsStr();
    RemoveString(path, resourceStr);

    return path;
  }

  String PluginConfigPath(const String& file, bool def)
  {
    String path        = ConcatPaths({"Plugins", file, "Config"});
    path               = ProcessPath("Plugin.settings", path, def);

    String resourceStr = "Resources" + GetPathSeparatorAsStr();
    RemoveString(path, resourceStr);

    return path;
  }

  void Timing::Init(uint fps)
  {
    LastTime    = GetElapsedMilliSeconds();
    CurrentTime = 0.0f;

    // Zero unlocks the gate rather than dividing by it. SyncFrameTime() draws when
    // CurrentTime > LastTime + TargetDeltaTime, and 1000 / 0 is an infinity, which would stop the app
    // from drawing at all - the opposite of what "no target frame rate" means.
    TargetDeltaTime = fps == 0 ? 0.0f : 1000.0f / float(fps);

    FramesPerSecond = fps;
    FrameCount      = 0;
    TimeAccum       = 0.0f;
  }

  float Timing::GetDeltaTime() { return CurrentTime - LastTime; }

} //  namespace ToolKit
