# GDTK - Project Overview (Starting Point)

> This file is the FIRST thing to read at the start of every GDTK working session.
> It captures the high-level architecture so we can dive straight into specific tasks.
>
> Repo path: `C:\Users\Cihan\Desktop\GDTK`
> Build: CMake only (no .sln / .vcxproj in repo) — `python BuildScripts/build_gdtk.py`
> C++ style: see `~/.mavis/memory/programming-rules.md` (`m_mymember`, `MyLittleFunction()`, `/** */`, `mystructmember`, **always** curly braces).

---

## 1. What GDTK Is

GDTK (Game Development ToolKit) is a **3D editor + interactive application platform** built by OtSoftware (Turkish company). License: LGPL-3.0 with a commercial option.

Philosophy: minimal, modular, lightweight, bloat-free — alternative to Unity/Unreal for indie devs and researchers.

- Cross-platform: Windows, Linux, Mac (Windows is primary)
- Publish targets: Windows `.exe`, Web `.html + .wasm/.js`, Android `.apk`
- C++17-ish, CMake + Visual Studio 2022, Ninja
- Editor uses ImGui, runtime is engine-agnostic UI

---

## 2. Repository Layout

```
GDTK/
├── ToolKit/                     # Core engine (shared library target) — most of the code lives here
│   ├── Common/                  # Cross-platform utils (UTF-8, base64, SDL event pool, Win32, Linux)
│   ├── Render/                  # Renderer, passes, GL/Vulkan backends
│   └── *.h / *.cpp              # Headers at root for fast discovery
├── Editor/                      # Editor executable — ImGui-based 3D editor application
├── Utils/
│   ├── Import/                  # Asset import CLI (assimp-based, into engine format)
│   ├── Packer/                  # Release / publish CLI (.tk bundle, platform packages)
│   └── Launcher/                # Project browser / entry point (ImGui-based GUI)
├── Modules/
│   ├── Workspace/               # Project workspace management (static library, host tools only)
│   ├── RenderDoc/               # Frame capture
│   │   ├── Source/              # Capture core, compiled INTO the engine (any host)
│   │   ├── Editor/              # Editor glue (static library): capture directory, commands, menu entries
│   │   ├── ThirdParty/          # renderdoc_app.h (MIT), private to the capture core
│   │   └── Scripts/             # Report tooling: .rdc -> json / markdown / PNGs
│   ├── LightProbeBake/          # Path traced diffuse GI bake: probes (CPU) and lightmaps (GPU or CPU)
│   │   ├── Source/              # Snapshot, path tracer, SH projection, lightmap bake, GPU tracer (Vulkan / GL 4.3)
│   │   ├── ThirdParty/xatlas/   # Lightmap uv unwrap (MIT, vendored unmodified, built with XA_MULTITHREADED=0)
│   │   └── Tools/               # ProbeBake.exe, headless bake of one scene to one .pbs or .lmp
│   ├── CollideAndSlide/         # Convex collision and kinematic movement (compiled INTO the engine)
│   │   ├── Source/              # Hull, shapes, GJK / EPA, solver, body component, character controller
│   │   └── Editor/              # Editor half (Editor.exe): debug lines, ShowPhysicsBodies, Add Component entry
├── Templates/
│   ├── Plugin/                  # Plugin template
│   └── Game/                    # Game template (Codes/Editor/: editor half, plugin build only)
├── Dependency/                  # Vendored deps (assimp, glm, glad, SDL2, imgui, ...)
├── Resources/                   # Engine resources (shaders, textures, default scenes)
├── Config/                      # Default engine config files
├── Bin<Config>/                 # Self-contained output: binaries + shared deps
│                                # (per config: BinDebug/, BinRelease/)
├── CMake/                       # ToolKitEngine / ToolKitEditor (consumer helpers), ToolKitModules (module collection)
├── CMakeLists.txt               # Top-level CMake
├── BuildScripts/                # Cross-platform build scripts
├── PerfAnalysis/                # Device measurement snapshots (report + scripts + run logs)
├── Docs/Agents/                 # Task guides split out of AGENTS.md (passes, frame capture, object lifetime, prefabs, builds, overview maintenance)
└── .clang-format                # Project formatting rules
```

### 2.1 Modules

A module is a folder `Modules/<Name>/` with a `Module.cmake`, a `README.md`, and the
subfolders it needs:

| Folder | Holds | Built into |
|---|---|---|
| `Source/` | the runtime half, or the library's sources | the engine (every platform, games too), or the module's own target |
| `Editor/` | the editor half, registering through `Editor/Source/EditorApi.h` | `Editor.exe`, or the module's own target |
| `ThirdParty/` | vendored code only the module uses | wherever the module includes it |
| `Tools/`, `Scripts/`, `Shaders/` | module specific extras | the module's own CMakeLists |

`Module.cmake` builds nothing: it declares lists that `CMake/ToolKitModules.cmake`
(`tk_collect_modules`) gathers from every module, so no central file names a module:

| Variable | Read by |
|---|---|
| `TK_MODULE_ENGINE_SOURCES` | `ToolKit/CMakeLists.txt`: compiled into the engine library |
| `TK_MODULE_ENGINE_INCLUDE_DIRS` | the engine (PUBLIC), `GDTK_INCLUDE_DIRS`, `CMake/ToolKitEngine.cmake` (games) |
| `TK_MODULE_EDITOR_SOURCES` | `Editor/CMakeLists.txt`: compiled into `Editor.exe` |
| `TK_MODULE_HOST_INCLUDE_DIRS` | `GDTK_INCLUDE_DIRS` (editor, tools), `CMake/ToolKitEditor.cmake` (editor plugins) |
| `TK_MODULE_TARGET` | the root CMakeLists: `add_subdirectory` of the module's own `CMakeLists.txt`, desktop builds only |

An editor half is compiled into `Editor.exe` rather than into a static library because
it registers from a static initializer, and a linker drops an archive member nothing
references. A module target is host-only by contract; Web and Android build only the
engine, so anything a game needs goes into `TK_MODULE_ENGINE_SOURCES`.

| Module | Engine | Editor.exe | Own target |
|---|---|---|---|
| CollideAndSlide | `Source/` | `Editor/` | - |
| RenderDoc | `Source/` (capture core) | - | `Editor/` glue, static lib |
| Workspace | - | - | static lib (Editor, Launcher, Packer, Import) |
| LightProbeBake | - | - | static lib (Editor) + ProbeBake tool |

---

## 3. Engine Core Architecture

### 3.1 `Main` Singleton (ToolKit.h)

The single global access point for every manager. Created by host (Editor or Launcher), initialized via `PreInit -> Init -> App::Init -> PostInit`.

Owns all managers:

```
Main
├── m_animationMan        AnimationManager
├── m_animationPlayer     AnimationPlayer
├── m_audioMan            AudioManager
├── m_materialManager     MaterialManager
├── m_meshMan             MeshManager
├── m_shaderMan           ShaderManager
├── m_spriteSheetMan      SpriteSheetManager
├── m_textureMan          TextureManager
├── m_sceneManager        SceneManager
├── m_pluginManager       PluginManager
├── m_logger              Logger
├── m_uiManager           UIManager
├── m_skeletonManager     SkeletonManager
├── m_fileManager         FileManager
├── m_objectFactory       ObjectFactory
├── m_renderSys           RenderSystem
├── m_engineSettings      EngineSettings
├── m_tkStats             TKStats                 (counters, frame / pass gpu times, vram; Stats.h)
├── m_tkProfiler          TKProfiler              (cpu scope tree; Profiler.h)
├── m_diagnostics         DiagnosticSwitches      (profiler / stats on-off, applied in FrameBegin)
├── m_workerManager       WorkerManager          (thread pool)
├── m_gpuBuffers          GlobalGpuBuffers        (UBO bundle)
├── m_objectRegistry      ObjectRegistry          (unique ObjectId generator + live object registry)
├── m_timing              Timing                  (delta time, FPS lock)
├── m_eventPool           EventPool               (event bus)
├── m_threaded            bool                    (toggles all threading)
└── m_pre/m_postUpdateFns vector<TKUpdateFn>      (per-frame callbacks)
```

Frame loop: `FrameBegin -> FrameUpdate -> FrameEnd`. `FrameUpdate` fires `m_preUpdateFns`, runs `Frame(dt)`, fires `m_postUpdateFns`.

Frame timing lands in `Stats::GetRenderTime(cpu, gpu)`, which `RenderSystem::EndFrame` publishes once
per frame; both halves come from the backend's timer query. The CPU span is the
outermost `RenderPath::PreRender` to `RenderPath::PostRender` pair (a path nested inside another
one does not restart it, which is what makes the number positive). The GPU span is
`GL_TIME_ELAPSED_EXT` in nanoseconds: desktop reaches it through glad (core 3.3), GL ES through
`GL_EXT_disjoint_timer_query`, whose five entry points `TKOpenGL.cpp` resolves at runtime. A driver
without the extension leaves the value at its 1 ms floor, so a device that cannot answer reads as
1.00 ms rather than as a plausible wrong number. A pass runs through `Pass::Execute(renderer)`
(`RenderPath::Render`, `Pass::RenderSubPass`), which wraps `PreRender`, `Render` and `PostRender` in a
`Profiler` scope and a GPU debug group, both named after the pass, so the hierarchical profiler in
`Profiler.h` and `Stats::GetPassGpuTimes()` report the same per-pass breakdown. The bracket is around all
three calls rather than inside `PreRender` / `PostRender`, where it crossed the `TK_PROFILE_FUNCTION`
scopes of the overrides. The game template switches the
profiler off after `Main::Init` (`Profiler::SetProfilerEnabled(false)`): nothing in a game reads it, and
reading the cycle counter traps into the kernel on some ARM devices, which cost 5 ms of a 60 ms frame on
a Mali G71 phone.

Profiler and stats are two separate switches on `Main::m_diagnostics`, so every module that shares the
Main proxy shares them. `Profiler::SetProfilerEnabled` gates the `TK_PROFILE_SCOPE` / `TK_PROFILE_FUNCTION`
scopes and the pass scopes; `Stats::SetStatsEnabled` gates the per frame counters, the gpu debug groups
(`Stats::BeginGpuScope`, what RenderDoc and Arm Frame Advisor show as passes) and the frame timer query.
Each gate is an inline read of that flag: while a system is off its calls cost a load and a branch, and the
macros do not evaluate their name argument. A request takes effect at the next `Main::FrameBegin`, so a
scope or debug group a frame opens is closed in the same frame. Vram accounting is not gated.

The cpu side of that breakdown says where time is spent *submitting*, which is not where the gpu spends
it: a pass that costs 6 ms of gpu shows up as a fraction of a millisecond of submit time and one long
stall somewhere else. `Stats::EnablePassGpuTiming(true)` therefore brackets every pass with a pair of
timestamp queries (GL only; Vulkan has no per pass gpu timing). `Stats::GetPassGpuTimes()` answers per
debug group name with the time per frame - every instance in a frame summed, so a pass that runs in two
viewports reports both - averaged over 30 frames, and flags a group that ran inside another timed group as
`nested`. The groups that are not nested add up to the gpu frame minus clears, tile stores and present,
which are outside every group; while pass timing runs the frame timer query is off. It is off by default -
cheap, but it is still a measurement - and a scope that has not answered yet is not listed. The profiler
marks the scopes `Pass::Execute` opens as `ProfileScopeKind::Pass`, which is how a reader picks the passes
out of the cpu tree.

The editor's Statistics window (`Editor/UI/Window/StatsWindow.cpp`) presents all of it: switches for stats,
the cpu profiler and pass gpu timing (owned by the window, on only while it is drawn), a summary row, the
counters, a per pass table with cpu and gpu side by side, and the cpu scope tree. The numbers come from
`StatsSampler` (`ToolKit/Source/StatsSampler.h`): sampled every frame, averaged over 250 ms windows and
published as a `StatsSnapshot` (summary, counters, scope times, pass rows with cpu / gpu ms and totals). A
game panel reads the same sampler, so it shows what the editor shows; the sampler measures nothing itself,
its owner switches the profiler, stats and pass gpu timing.

Free accessors in `ToolKit.h`: `GetLogger()`, `GetRenderSystem()`, `GetMaterialManager()`, etc.

#### Shutdown order and outliving resources

Host teardown order (`Editor::Exit`, `Launcher::Exit`):

```
App::Destroy              release application caches and statics holding engine objects
Main::PreUninit           engine still fully alive
App::Uninit  (game)       app specific teardown
Main::Uninit              managers release their resources, backend still alive
Main::PostUninit          destroys managers + RenderSystem, then sets m_proxy = nullptr
delete Main               ~Main asserts m_initiated == false
exit()                    static destructors run -- the engine is already gone here
```

`Main::PostUninit` nulls `m_proxy`, so from that point on `Main::GetInstance()` asserts by
design. Anything releasing engine objects after it (resources cached in file scope
statics, globals or application containers) used to abort during `exit()`'s static
destructors with `Main::GetInstance() -> GetRenderSystem() -> Mesh::UnInit ->
Mesh::~Mesh`.

Rules:

- Teardown paths reachable from a destructor must use the null safe accessors:
  `Main::GetInstance_noexcep()`, `GetRenderSystem_noexcep()`, `GetBackend_noexcep()`,
  `GetAudioManager_noexcep()`. They return `nullptr` once the engine is gone, and GPU
  destruction is skipped because the backend no longer exists. `Object::~Object` already
  did this via `GetObjectRegistry()`.
- Violations are diagnosed twice. `GetRenderSystem_noexcep()` / `GetAudioManager_noexcep()`
  raise `TK_ASSERT_ONCE` when they are reached after teardown, which catches an object whose
  destructor runs too late. `Main::PostUninit` additionally reads
  `ObjectRegistry::LiveObjectCount()` after destroying the render system, logs a non zero
  count and raises `TK_ASSERT_ONCE`, which catches objects that are still alive even when
  their destructor never runs. Debug builds also log the class distribution of the leftovers
  (`live objects by class (total=N): Mesh=1 Entity=1 ...`) from a registry keyed by object
  address, filled from `Object::ParameterConstructor()` so the `Class()` lookup sees the
  derived type. The same registry asserts when one address is registered twice, which catches a
  second `ParameterConstructor()` run on an already constructed object -- the bug that used to
  waste an id per `EditorCamera::Copy()` call.
- The live object bookkeeping is split across `TK_DEBUG` by cost, not by subject. The plain
  relaxed atomic count is effectively free, so it survives into release builds and a shipped
  game still logs that it leaked. The class registry behind it needs a mutex, an
  `unordered_map` node and a `String` copy per object (~200-350 ns per object on the
  create/destroy pair, against a `GenerateId()` that costs a fraction of that) and would turn
  every object construction into a global serialization point, so it exists in debug builds
  only. It is gated with an `#ifdef` inside the class rather than with macros at the call
  sites: the call sites spread over ToolKit, `Modules/` and the templates, and a module built
  with a different debug switch would reference a method that does not exist.
- Ids go back to the object registry for reuse, so an id is a reference like any other:
  `ViewportBase` releases `m_viewportId` and `UILayer` releases `m_id` in their destructors, and
  anything keyed by an id must be dropped first. `ViewportBase::~ViewportBase()` calls
  `UIManager::RemoveViewportLayers()` before releasing, otherwise a viewport that reuses the id
  would inherit the layers of the one that is gone. Both hosts are measured clean at that point (editor and Game
  template report 0), so a report is always a real leak. The count is maintained by
  `Object::Object()` / `Object::~Object()`, not by `ParameterConstructor()`, which derived
  classes may call twice.
- Hardened paths: `Mesh::UnInit`, `Shader::UnInit`, `Texture::UnInit` and its overrides
  (`DepthTexture`, `DataTexture`, `CubeMap`, `Hdri`), `Framebuffer::UnInit`,
  `UniformBuffer::~UniformBuffer` / `UniformBuffer::Destroy`, `Audio::UnInit` (the
  miniaudio engine owns the sound data, so the engine side teardown is skipped once
  `AudioManager` is gone).
- The asserting accessors (`GetRenderSystem()`, `GetMaterialManager()`, ...) stay as they
  are for `Init`, `Load` and render paths, where a missing engine is a real bug.
- Process lifetime state that holds engine objects lives at file scope behind an accessor
  and has an explicit release entry point called from the host teardown, so it never
  reaches `exit()`. Editor hooks, all called from `App::Destroy` while the backend is
  alive: `UI::UnInit()` (toolbar icon textures, anchor preset icons),
  `EditorViewport::ReleaseDragDropState()` (asset drag and drop cache, which otherwise
  kept the dropped entity alive forever), `ComponentView::ReleaseViewState()` (pending
  animation track and root motion preview cache). `App::DeleteWindows()` clears
  `UI::m_volatileWindows`, `EditorImGuiTextureCache::Clear()` drops the Vulkan descriptor
  cache before `ImGui_ImplVulkan_Shutdown`, and `FolderWindow::~FolderWindow()` calls
  `FolderView::ReleaseFileOperationState()` because that state holds `DirectoryEntry*`
  into the folder views the window owns.
- The Game template (`Templates/Game/Codes/Main.cpp`) owns its viewport at file scope and
  releases it, together with the game plugin that holds another reference to it, before
  `Main::PostUninit`.

See `AGENTS.md` "Object Lifetime & Shutdown Order" for the full rules and the headless
verification recipe.

### 3.2 EngineSettings (EngineSettings.h)

Serializable, loaded from `%appdata%/ToolKit/Config`. Sub-objects:

- **WindowSettings**: name, width, height, fullscreen
- **GraphicSettings**: FPS, MSAA, HDR, MultiThreaded, InstancedBatching (draws runs of objects that share a mesh and material as one instanced draw; off falls back to one draw per object), RenderResolutionScale, HalfResolutionForwardPreProcess (builds the normal and depth target - what ambient occlusion and depth of field read - at half the frame's size; screen space reflections force it back to full size, because they march against that depth), AnisotropicTextureFiltering, OcclusionCulling (drops local lights and meshes the depth grid proves hidden, off by default; see 4.3), plus a `m_shadows` member
- **ShadowSettings** (nested in GraphicSettings): cascade count/distance, parallel split, stable shadow map, cascade blend, atlas resolution (a 1K/2K/4K choice), slot density (the 2x slots option halves every slot's resolution for four times the slots), PCF kernel, VSM blur
- **PostProcessingSettings**: tonemapping, bloom (intensity, threshold, level count for the reach, radius for how the levels are weighted), gamma, SSAO, SSR, DOF, FXAA
- **ShaderSettings**: per-shader define presets (e.g. "Low"/"High" graphics presets) so shader compile doesn't explode combinatorially

**`FPS` is a gate, not a suggestion.** `Main::SyncFrameTime()` draws only when
`CurrentTime > LastTime + TargetDeltaTime`, with `TargetDeltaTime = 1000 / FPS`, so the engine paces the
frame on its own, independently of the display's swap interval: a run that asks EGL for no vsync still
measures `FPS`. `FPS = 0` means unlocked - `TargetDeltaTime` is then zero and every iteration draws -
which is what a measurement of the frame the app can produce needs; the division itself would yield an
infinity and stop the app from drawing at all. The settings object outlives a load: the editor
initializes the timer from the user config in `Main::Init` and then loads the open project's
`Config/Engine.settings` on top of the same object, so `EngineSettings::DeSerializeImp` hands the value
to `Timing` on every load (`ApplyFrameRate`). Without that handoff, a project that asked for no lock ran
locked at the user config's frame rate until the settings window's FPS Lock checkbox - the only other
caller of `Timing::Init` - was touched, which reads exactly like a stale setting.

A shader variant that fails to compile is not fatal: `Shader::Compile` keeps the last working
`m_gpuData`, `Shader::SetDefine` leaves the current variant in place and names the missing one, and
`GpuProgramManager::CreateProgram` refuses to build a program whose vertex or fragment shader has no
compiled data. The backend logs the compile error, the frame keeps rendering with what is available.
`Shader::FindShaderMergeLocation` only counts a `precision` statement that starts its line, so the word
in a comment or an identifier can not move the include / define merge point into the middle of a shader.

**Variants are compiled on demand, not up front.** `Shader::Init` merges the include tree and keeps the
define list; the program that needs a combination asks for it, and `EnsureVariantCompiled` compiles that
one variant (a program cache hit restores the binary and compiles nothing). The forward shader's
combination set is over a hundred variants while a frame uses a handful. The include merge and the
duplicate prune are plain string scans - reading the fixed `// @include begin:` marker shape by hand
instead of matching a `std::regex` per line, which cost 14 s of a 15 s device start before it was
replaced.

Two invariants hold that path together:

- `Shader::Init` seeds `m_currentDefineValues` with the first variant of every define, so `SetDefine`
  has something to edit before anything compiled. It used to be filled by the first compile, which a
  program restored from the cache never reaches, so every `SetDefine` of a warm start failed and the
  passes silently kept the previous variant.
- The program cache key covers both stage sources *and* both selected variant keys
  (`Shader::VariantKey`). A shader's source carries no `#define` lines - they are spliced in at compile
  time - so a key over the sources alone merges every variant of a pair into one program. On a device
  that handed the instanced draws the per object program, which made the instanced objects collapse
  onto the origin and flicker.
  The key is built from `Shader::SourceHash()`, an FNV-1a of the source cached on the shader until the
  source changes, so a lookup no longer hashes both full sources: `CreateProgram` runs for every draw
  that resolves its program, and the hashing alone was a tenth of the main thread on a Mali phone.

**Precision is stated, not inherited.** GLSL ES defaults a sampler to `lowp`, and a `lowp` fetch does not
return what the texture holds: it comes back rounded to about eleven bits, which is half float on a desktop
driver. That is enough for albedo and not for anything else this engine samples - a matrix fetched from a
texture lands the object a fraction of a unit from its transform (instanced draws read theirs that way once, and
two instances that stood close together fought for the depth), and the occlusion grid's depths come back
quantized to 1/2048 of the window range, which near the far plane is metres. `Shader::Load` therefore writes
`precision highp sampler2D / sampler2DArray / samplerCube / sampler3D;` directly after the `#version` line, which is the
one place that sees every shader whole - `HandleShaderIncludes` strips `precision` statements out of included
files, so a default declared in an include would be lost, and one declared in a shader would not reach the
samplers its includes declare. `precision highp int` matters for the same reason: a `lowp` int is only
guaranteed to reach 2^9, and texel coordinates (a depth grid block index) go further. Half
precision is where a mobile GPU actually pays, so lowering anything back to `lowp` / `mediump` is a
measurement to make per fetch, not a default to inherit.

The same rule crosses the stage boundary. The linker compares the two stages' UBO record types field by
field, **field precision included**, so a fragment shader that links against a vertex shader stating
`precision highp int;` has to state it too, or every shared light block (`drawDataInc.shader`, whose
`SpotLightData` carries `int` members) makes the whole program fail to link with a message that names the
same type twice: ``uniform `spotLightArray' declared as type `SpotLightData[32]' and type
`SpotLightData[32]'``. `reflectionPreviewFrag.shader` was the one shader in that state, and the failure is
quiet in the frame - the draw is still recorded and nothing rasterizes - which is how the reflection
probe's preview sphere went missing.

`ShadowSettings::ParameterEventConstructor` is the hook that pushes the values into the graphics constant buffer via `ValueUpdateFn`.

### 3.3 Logging (Logger.h)

`TK_LOG` / `TK_WRN` / `TK_ERR` / `TK_SUCCESS` / `TK_SYSLOG` are the entry points; `Logger` writes to
`Log.txt` and hands each line to the console sinks the host registers (`SetWriteConsoleFn`, and on the
web the log goes through `printf`, i.e. the browser console). On Android the host binds the platform sink
(`SetPlatformConsoleFn`) to `__android_log_print` with the tag `TK_LOG`, and at **INFO** priority: a phone
sets its own minimum log priority, and an OEM image that pins it to Info drops every DEBUG line, which
takes the whole `TK_LOG` stream with it (measured on a TECNO CL7, Android 16, `log.tag` and
`persist.log.tag` both `I`). Info clears that floor; the engine's own level below is a separate gate.

`SetLogLevel(int)` / `GetLogLevel()` (free functions in `ToolKit`) filter that stream:

| level | what survives |
|-------|---------------|
| `0` | everything: memo, success, command output, warning, error |
| `1` | warnings and errors |
| `2` | errors only |

Command output always passes -- it is the answer to something the user typed. The filter sits in front
of the formatting in `WriteTKConsole` / `WritePlatformConsole` / `Log`, and applies to every sink, the
file included: a browser console that receives a few thousand memo lines per boot is the slowest sink
there is. The level is an atomic free variable rather than a `Logger` member so it can be set before
the engine exists.

Reachable from three places:

- **Editor console**: `LogLevel 0|1|2` (`Editor/UI/Window/ConsoleWindow.*`, registered with the other
  commands in `ConsoleWindow::ConsoleWindow`).
- **Web page**: the wasm export `LogLevel` (`extern "C" EMSCRIPTEN_KEEPALIVE` in `Logger.cpp`) is
  `Module._LogLevel`, wrapped by the shell's `LogLevel(level)` helper, and the shell's `preRun` reads
  `?loglevel=` (default `1`) so a published bundle does not spam the console and `?loglevel=0` brings
  the full log back.
- **C++**: `ToolKit::SetLogLevel(n)` anywhere after the include.

---

## 4. Rendering Subsystem

### 4.1 RenderSystem (RenderSystem.h)

- Owns the `IGraphicsBackend*` (OpenGL or Vulkan).
- Maintains **two render task queues** — `m_highQueue` and `m_lowQueue` — and `ExecuteRenderTasks()` drains them in order. Tasks are pushed via `AddRenderTask(RenderTask{ Task, Callback, Priority })`.
- `AddRenderTask` is a no-op on the `NullBackend` (`RenderSystem::UseNullBackend()`): a headless host has no programs, framebuffers or render targets, so running a task there reaches into uninitialized GPU state. The Packer describes whole scenes through this path.
- Frame pacing: `StartFrame()`, `EndFrame()`, `Present()`.
- Hosts the `GpuProgramManager*` (cache of `GpuProgram` = vertex+fragment pair, deduped by stage-shader-id hash).
- `SetPresentCallback` lets the host (Editor) hook into present for screen capture etc.
- Has a `m_skipFrames` counter for skipping scene updates during modal operations.

### 4.2 RenderPath (RenderSystem.h)

Base class. A list of `PassPtrArray` that runs `PreRender` -> each pass's `Render()` -> `PostRender`.

Subclasses:
- `ForwardSceneRenderPath` — used in the **editor scene viewport** and is the heavyweight path with shadows/SSAO/bloom/DoF/tonemap.
- `GameRenderer` — extends `RenderPath`, used in **runtime game rendering**. Wraps a `SceneRenderPathPtr` for scene, then a UI pass, then gamma/tonemap/fxaa pass.

### 4.3 ForwardSceneRenderPath (ForwardSceneRenderPath.h)

The main rendering pipeline. Holds:

```
ForwardSceneRenderPath
├── m_shadowPass                ShadowPass
├── m_forwardPreProcessPass     ForwardPreProcessPass
├── m_forwardRenderPass         ForwardRenderPass
├── m_skyPass                   CubeMapPass
├── m_ssaoPass                  SSAOPass
├── m_ssrPass                   SsrPass
├── m_ssrColorPass              SsrColorPass (keeps the frame color for the next frame's reflections)
├── m_bloomPass                 BloomPass
├── m_dofPass                   DoFPass
├── m_gammaTonemapFxaaPass      GammaTonemapFxaaPass
├── m_resolvedFramebuffer       FramebufferPtr (for MSAA resolve)
└── m_frameColorFb              FramebufferPtr (the target the frame's color is in, see GetOutputFramebuffer)
```

Inputs via `SceneRenderPathParams`: Scene, Camera, MainFramebuffer, grid, postProcessSettings, optional `overrideLights`.

Pass order: shadow, forward pre process (g buffer, required by SSAO / DoF / SSR), SSAO, SSR, sky, forward,
bloom, SSR color copy, DoF, gamma/tonemap/FXAA. Where the driver resolves MSAA itself, `m_resolvedFramebuffer` draws into
the frame's own texture and nothing is copied. With `CompositeAddsGlow` (set by `GameRenderer` when FXAA is off and there
is no UI) and neither SSR nor DoF, bloom leaves its sum to the composite (`GetPendingGlow`), which saves a full screen
blend. Bloom runs before the copy on purpose: the next frame's
reflections read it, so the glow has to be in it or a reflected highlight comes back flat.

`SsrPass` follows the FidelityFX SSSR / Denoiser Reflections arrangement, rewritten as fragment passes
because the backend has neither compute nor shader storage (see `Resources/Engine/Shaders/ssr*.shader`).
It runs before the forward pass, in three phases. The trace phase shoots one ray per pixel sampled from the reflection lobe (GGX
visible normal distribution, bent towards the mirror direction by `SSRBRDFBias`), marches it against the
pre process g buffer, refines the hit by intersecting the ray with the surface plane, and writes
`rgb = reflection, a = coverage` plus a second target holding where the ray ended (`xy` uv, `z` depth,
`w` length). The hit color is read from the previous frame's
color (`SsrPass::KeepSceneColor`), at the place the hit had on that screen; a hit that was not on it is a miss. The roughness blur comes from the
sampled lobe and the temporal resolve (a mip gather picked from the reflection cone, once tuned by a
Reflection Blur setting, made no visible difference and is gone). The march's range is the camera's far
plane, since nothing past it is in the depth buffer for a ray to find. The average phase
writes a 1/8 resolution, luminance weighted average of the trace - the low frequency anchor the temporal
clip leans on. The resolve phase is the denoiser: a 15 tap Halton window (in texels of the traced resolution)
with normal/depth/radiance edge stopping. Hits vote for the radiance, hits and misses for the coverage, so the
handover to the cubemaps follows the share of the rays that hit instead of flickering with one. The history is
looked up at one of two places: where the surface was, or where the reflected image was - the point as far
behind the surface, along the view ray, as the reflected ray went, which is how a reflection really moves.
Its distance is averaged as an inverse over the nearest taps. Either place counts only as far as the previous
g buffer holds the same plane, normal and roughness there (`HistoryMatch`). The history is clipped to the local
variance, and its share is History Response times that match, never more than `1 - 1/count`, with `count` the
samples the pixel holds. The count is stored as a fraction (`SSR_COUNT_SCALE`), because its target has eight bits. Five percent of the 1/8 resolution average goes into every new sample as ballast
against a firefly.

There is no composite pass. `defaultFragment.shader` blends the result (`SSR` define, sampler slot 14, set by
`ForwardRenderPass` for opaque ranges only): `mix(cubemap, reflection, coverage)`, both under the same specular
DFG term, energy compensation and ambient occlusion. A composite behind the forward pass could not do that - the
g buffer has no albedo or metalness, so it mixed bare radiance by roughness, far too strong on a dielectric and
without the tint of a metal, and the cubemap next to it looked pale. What it costs: the reflected content is one
frame old, and a custom fragment shader gets no screen space reflection unless it does the same.

A pixel the ray could not answer is left to the forward pass. The trace writes the hit's trust as the
coverage - its confidence times the screen border fade, zero where it did not hit -
and the bare hit radiance (zero on a miss), so a faded hit lets go of the pixel instead of blending towards
the sky: mixing the radiance towards the sky cubemap under a coverage of one is what put a sky coloured band
along the screen border on a probe lit floor. On a miss nothing of the pass reaches the
pixel; a ray that points back at the camera is one of those misses, and treating it as an environment answer
with full coverage is what painted the middle of a probe lit sphere with the sky. A miss writes the reflection it was already holding back into
the history with its coverage decayed, so the pixel settles onto the shading model's own reflection over
a handful of frames instead of jumping between a screen space colour and the sky from one frame to the
next. That matters because the shading model is the part that knows about the scene's reflection sources:
`IBLPBR` already blends the two local volumes' specular against the sky, so letting a miss alone is what
makes the fallback the same algorithm a surface would have used anyway.
Coverage is the alpha of the accumulation, averaged together with the radiance.

Three knobs tune the trade, all in the post processing panel: History Response (the length of the
accumulation window), History Hold (how fast a pixel that stops being answered lets go) and Lobe Width (a
multiplier on the sampled lobe's alpha). Their defaults: 0.55, 0.3 and 1.5.

The sample sequence itself had two faults that made neighbouring pixels share almost the same two random
numbers: the tile was loaded as sRGB, so its uniform values were gamma decoded, and it was read without the
half texel offset, so every pixel took the bilinear average of the four texels around a corner. Measured on
the raw target, adjacent pixels went from a correlation of 0.93 to 0.15 - which is what a sample sequence is
for: a smooth sample field makes whole regions of the screen hit and miss together, and a reflection that
breathes instead of one that grains.

The roughness in that g buffer is per pixel and comes from the material's metallic roughness texture when
it carries one (glTF: green channel, multiplied by the material's roughness factor) and from the factor
alone otherwise. Writing the factor for both cases is what kept a textured material out of the reflections:
the factor is conventionally 1.0 when a texture is in use, which lands on the roughness cutoff and disables
the pass for the whole surface.

The reflection has one quality setting, SSRQuality, next to the switch in the post processing panel, with
three levels. High traces and resolves at frame resolution with fifteen filter taps; Mid does both at half
(a quarter of the pixels) and Low at a quarter (a sixteenth), with the forward shader upsampling what it reads,
and Low also cutting the filter to six taps. Below High the g buffer may be half the frame's size
(`HalfResolutionForwardPreProcess`); High forces it to full size, and the ambient occlusion then keeps the size it
has without the reflections. The numbers on a Mali G71 (`reflective.scene`, 918x1887, 16 steps, unpaced), as what the
frame costs over one with the reflections off (33.5 ms): High 70 ms, Mid 21 ms, Low 9 ms. They were 189, 65 and 32 ms
before the pyramid went, the targets were narrowed, the quads cleared their targets and the shader math was reduced.
Of the 70 ms the march is about 20, and the surfaces rougher than 0.6 are 27: SSRRoughnessCutoff is the knob to reach
for first. For reference, the simpler single pass reflection this replaced cost 23 ms and looked like a
stochastic sample with no accumulation. What the levels buy is paid for in mirror sharpness: High keeps a
silhouette sharp, Mid softens it, and Low shows the quarter resolution grid at the edge of a mirror.

The forward shader's upsample takes four nearest taps weighed by their coverage, and the targets stay nearest:
GL ES does not guarantee linear filtering of a float render target (OES_texture_float_linear is optional)
and a device without it samples black. A target narrowed to FormatRGBA8 has to have Format and Type
narrowed with it for the same class of reason: the internal format alone leaves the framebuffer incomplete
on GL ES, the resolve's writes go nowhere and the accumulation stays black with no error logged.

The march runs on the distance along the ray only. The ray is projected once into homogeneous screen coordinates
(`SsrProjectHomogeneous`), where it stays a line, and the distance at which it leaves the screen or the camera's
range is solved before the loop, so a step is a multiply-add, a division and one depth fetch. The depth comes from
`SsrDepthRT`, a one channel copy of the g buffer's depth: the fetches are scattered, and the 8 byte g buffer texel
missed the cache on every one. There is no min depth pyramid any more. A step covers the screen diagonal over the
step count, 131 pixels at 16 steps on a phone, which is more than the widest tile the pyramid vouched for: it never
lengthened a step, cost a second fetch per step, and its descents ate the step budget. Without it one percent more
of the rays find their surface.

Marching and refining a hit are two nested loops in `ssrFrag.shader`: a group of pixels marches until all of its rays have
a candidate, then refines them together. With the refinement inside the march the group waited once for every step at which
one of its rays had a hit. `ssrAvgRadianceFrag.shader` has no branch and sums its rows in half precision; the 64 tap loop
with a `continue` cost a PowerVR phone 30 ms more. Full resolution, 16 steps, whole frame of `reflective.scene`: 221.6 ->
178.6 ms on a TECNO CL7, 134.6 -> 128.2 ms on a Galaxy S8.

The steps of the march read `SsrMarchDepthRT`, one texel out of every 4x4 of the depth; the refinement reads the full
`SsrDepthRT`. The steps are scattered and dozens of pixels long, so in the full copy nearly every one missed the cache.
That is another 8.0 ms on the CL7 and 2.0 ms on the S8.

The two numbers the sampler draws per pixel come from a 128x128 void and cluster blue noise tile
(Resources/Engine/Textures/blueNoise.png, generated by 	mp/gen_bluenoise.py and checksummed into the
engine resources like any other). Blue noise is what keeps the samples of one frame evenly spread: an
uncorrelated random sequence leaves clumps and holes at the tile's scale, and at one sample per pixel those
clumps are what the denoiser then has to average away. The tile is walked by the frame index with the R2
steps, so consecutive frames draw from cells far apart in the tile while each frame stays uniform. On the
mirror path the sampler barely matters - the lobe is a delta and the sample is deterministic - which is
exactly why the measurement there shows no difference; it is the glossy path that consumes it.

Mirrors are the exception, and it is the reference's split: below `SSR_MIRROR_ROUGHNESS` the trace is the
exact mirror direction, so there is nothing to average and nothing to ghost. Those pixels take this
frame's sample as it is and keep a sample count of one; the spatial filter and the temporal accumulation
only run for glossy surfaces. A mirror therefore cannot shimmer or ghost by construction - it can only
alias, which is a sampling problem the trace has to answer, not the denoiser.

The surface reprojection follows the camera only; there is no velocity buffer. A `VelocityPass` used to
draw moved objects twice into two position targets that the resolve subtracted at the same pixel, which
gives zero inside an object and a meaningless offset on its edges, so it never followed an object's motion
and was removed. A moving object's history is dropped by the history match. A real motion vector pass (per vertex current minus previous position, depth tested)
is what TAA or motion blur would need.

Only the debug view goes into a target of the pass's own (`SsrPass::GetOutputFramebuffer`). While it is on, that
target is what `ForwardSceneRenderPath::GetOutputFramebuffer` reports and what DoF and the tone curve follow, so
a host reads the frame through that function and not from the viewport framebuffer it handed in.
The step count selects *density*, never reach: the shader sizes a step so that the requested count crosses
the screen diagonal, and the loop bound is a compile time `SSR_STEP_COUNT` variant from {8, 16, 32, 64}
(`SsrPass::PreRender` picks the variant, then hands the count the bound can honor). The two disagreeing is
what made a higher count shorten the reflections instead of refining them - `Shader::Init` has to run before
`SetDefine`, because Init is what builds the define selection, and `FullQuadPass::GatherRequirements` has to
hand out the program of the current frame: it once kept the first one, so a count raised at run time marched
with the old bound. The only fade is the screen border margin
(`SSREdgeFade`, in `SsrPassData.fades.x`): the march reaches the screen diagonal and its range is the far
plane, so neither end of the ray falls inside the frame where a fade could hide it, and the screen length
and hit distance fades that used to be settings are gone.

`SSRDebugView` / `SSRDebugViewMode` (Post Processing settings) switch the pass to a debug view:
reflection, confidence, scene depth, hit uv, ray length, hit error, march cost or sample. The resolve phase hands
debug views through unfiltered.

`ForwardSceneRenderPath::PreRender` settles the MSAA resolve target **before** `SetPassParams` runs, and
creates its color attachment when a reconstruction dropped it. `SetPassParams` is where the post chain
collects the pointers it sizes itself from (SSR and DoF `ColorRt`, the bloom and tone curve framebuffers,
`m_frameColorFb`), while `Framebuffer::ReconstructIfNeeded` on the resolve target builds a new render
target: a pointer taken before it keeps the previous frame's object, an orphan of the old size that
nothing writes that frame. On a resize frame that orphan still has the size the viewport used to have, so
the reflections sized their targets from it, `GetOutputFramebuffer` reported it, and the copy the editor
and the game renderer make into the viewport framebuffer tripped `Renderer::CopyTexture`'s size assert.
Anything that resizes a target the post chain points at belongs in that block, above `SetPassParams`.

#### Depth sharing between the pre process pass and the frame

The pre process pass borrows the frame's depth attachment, which is what gives it its early z test: it
draws the opaque geometry before the forward pass, and the forward pass then rejects what is behind it
without shading it. That only holds for a depth attachment two framebuffers may share. The pass builds a
depth buffer of its own when the pre process target is a different size (a framebuffer whose attachments
disagree is incomplete in GL ES), and also when the backend keeps the samples of a multisampled target in
a shadow buffer beside the texture - `IGraphicsBackend::UsesMultisampledRenderToTexture`, which is
`GL_EXT_multisampled_render_to_texture` on Mali. There the driver resolves that attachment when the
framebuffer that wrote it is unbound, so one depth attachment written by two framebuffers is resolved
twice, in an order the driver picks. On the Mali reference device (SM-G950F, MSAA on) the two resolves
alternate and every other frame is lit as if the environment were a low resolution capture of the scene
instead of the sky, over the whole picture - the g buffer keeps its own depth buffer instead
(`ForwardPreProcessPass::InitBuffers` takes the decision). Nothing else about the picture changes.

Whether the depth is shared (`SharesFrameDepth`) also decides who clears it. The frame has no clear of its own at the
start: whoever draws into it first, the sky or else the forward pass, clears color, depth and stencil, or only color
when the pre process pass has already cleared and filled the shared depth. A depth of the pass's own is thrown away
when it ends. On that same backend the driver has resolved the normal and depth target into its own texture, so SSAO,
SSR and DoF sample the target itself and nothing is copied; elsewhere they get the resolved copy
(`Texture::GetResolvedTexture`). To a tile based GPU every clear, load, store or copy more is a trip of the whole
target through memory: together they were 2.9 of the 34.5 ms of a frame on the reference phone.

#### The cost of ambient occlusion

On that phone the larger half of SSAO was not the occlusion but the second drawing of the scene, so the pre process
pass is kept lean. It orders its draws by mesh on its own (`ForwardPreProcessPass::RenderRange`), because the job list
comes sorted by material, and looks at the material only where a draw reads it: a normal map, an alpha mask, or the
roughness, which is written only while SSR is on. Its programs carry skinning and the tangent frame only for the
draws that need them. `SSAOPass` starts by copying the linear depth into a target of its own (`ssaoDepthFrag.shader`,
R16F, as large as the pre process target): the search and the blur read nothing else, up to 41 times a pixel, and one
channel is a quarter of the packed texel. The copy is exact, so the result does not depend on it with either of the two
half resolution options (`HalfResolutionForwardPreProcess` of the engine, `SSAOHalfResolution` of the scene; with both
on the occlusion runs at a quarter of the frame's width and height).

#### Depth grid occlusion culling (`OcclusionCulling` graphic setting, off by default)

`BuildDepthGrid` runs at the end of `ForwardSceneRenderPath::Render`, once the frame's passes are done, and reduces
the depth that frame drew to the farthest depth of every 8x8 pixel block (`DepthGridBlockSize`). The reduction is
`depthGridFrag.shader`, drawn in two levels by `ReduceDepth`, a `FullQuadPass` each: 4x4 pixels to a texel, then 2x2
of those. One pass with the same 64 fetches gives the same grid, but a fragment that long is what made the reduction
expensive on a phone (see the measurements below). Both targets are RGBA8 with the depth packed as 24 bits into the
color channels: GL ES 3.0 and WebGL 2 can render to that format and read it back without an extension, and it is a
quarter of the bytes of the RGBA32F target this used to be. A screen that is not a multiple of eight keeps the blocks
its edge cuts: the grid is rounded up, and `m_depthGridBlocksOnScreen` carries the screen's real size in blocks to
everything that turns a screen position into a cell. The read is asynchronous - `BeginReadPixels` into one of two
slots, polled by `ConsumeDepthGridReads` in the next frame's `PreRender` - so the frame overlaps the transfer instead
of waiting for it. Building it at the end of the frame rather than at the top of the next one starts the read a frame
earlier: where the GPU keeps up, the grid a frame culls against is one frame old instead of two (see the measurements
below); a GPU bound phone reads it two frames late either way, and neither point costs frame time. Two cullers read
that grid through `IsOccludedByGrid`, which projects a world space box, takes the volume's nearest depth along
the view, and answers true only when every grid block inside the on-screen footprint holds a depth nearer than that
point:

- **Lights** (`CullOccludedLights`) drop a local light from the frame entirely - no atlas slot, no shadow
  map. The box is the light's radius, and the nearest depth comes from the sphere that box encloses, which
  is nearer than any corner of it.
- **Meshes** (`CullOccludedEntities`) drop an entity from the visible entity list before its jobs are copied
  out of the cache, so it is neither batched nor drawn. The box is the entity's world bounding box and the
  nearest depth is the box's own nearest corner. Testing per entity is exact rather than approximate because
  `CreateRenderJobs` gives every submesh of an entity the same world box. Four things are never dropped: a
  skinned or animated entity (its geometry moves without the box following), an entity whose material is a
  shader material (its vertices are wherever its own code puts them), the editor's grid entity, and anything
  with an invalid box. An entity that straddles an occluder edge survives on its own: the test needs every
  block it covers to be nearer, and the block holding its visible part is not.

The third reader is the shadow pass, which asks another question: not whether a caster is hidden - one behind a wall
can well throw its shadow into the picture - but whether its shadow falls where the picture shows anything. See
`ShadowReceiverMask` in the shadow section.

An orthographic camera is not culled at all (`OcclusionCullingEnabled`). The test reads distances out of the
perspective division, and without one a volume in plain sight can read as hidden: in some orthographic views most of
the picture used to be missing.

**A grid is built on every frame while anything moves and on none while the scene stands still.**
`DepthGridRefreshNeeded` decides in `SetPassParams`, once the frame's jobs are known. A camera whose view projection
changed always gets a new grid. One that held still compares `FrameDepthSignature` - the view, the target's size and
the opaque jobs that survived the culling, each with its entity's spatial generation, its mesh and its material's
version - against the signature the grid in hand, or a read in flight, was built with, and an equal one skips the
reduction, the MSAA depth resolve and the read. A frame with a skinned, animated or shader material job in it has no
signature, because its depth can move without any of those changing, and always builds.
`DepthGridMaxIdleFrames` (30) bounds what the signature can not see, such as a vertex buffer written in place.

The same decision lets the forward pass throw its depth away. `SceneRenderPathParams::DiscardDepth` is set by a host
that tests nothing against the scene's depth afterwards - `GameRenderer`, not the editor, whose gizmos and volumes
do - and on a frame that builds no grid `ForwardRenderPassParams::invalidateDepthBuffer` then invalidates depth and
stencil at the end of the pass, **before** the MSAA color resolve: a tile based GPU writes out everything the
framebuffer still holds when the resolve reads it, so a depth invalidated after that has already been paid for.

Measured on the reference phone of this work (TECNO CL7, PowerVR MT6855, 2071x918, MSAA 2x, city scene), frame time:

| | before | now | culling off |
|---|---|---|---|
| still camera | 85.4 ms | 65.2 ms | 76.8 ms |
| walking camera | 85.6 ms | 70.7 ms | 71.1 ms |

Of the 21 ms the grid used to cost there whether it dropped anything or not, 17 were the reduction as one 8x8 loop,
1 the read and 2.5 the MSAA depth resolve together with the depth it needs kept. Unrolling the loop left 8 of the 17,
the two levels 3. Throwing the depth away is not measurable on that phone by itself: with culling off the frame takes
76.8 ms with it and without it. It is there for the devices whose memory bandwidth is the limit.

Lights and meshes both need `OcclusionStreakToCull` (3) consecutive hidden frames before the drop, and a camera
*switch* (a different camera looks through this path) invalidates the grid and the streaks, since a grid reduced from
another view proves nothing about this one. A camera that merely *moved* is handled by the reprojection described
below: the grid is carried into the frame being drawn, and the blocks that no depth lands on are treated as unknown.

A streak is reset only by evidence that the volume is in front: a depth test that fails. A verdict that says nothing
- the volume lands on an unknown cell, or a corner is behind the near plane - keeps the streak where it was. A moving
camera slides a strip of unknown cells under a mesh for a frame and takes it away the next, and resetting on that
kept such meshes from ever reaching three frames in a row.

The entity streak lives in `m_entityOcclusionStreak`, keyed by entity and deliberately outside the job ranges:
a range is a position in the cached job array, so any rebuild of that array - a material edit, a prefab
linked - renumbers every range while the entities did not move a pixel, and holding the count in the slot
reset the whole scene's history on such a rebuild. That is not theoretical: `CubeMapPass` used to assign its
sky material on every frame, which bumped `Material::GetAssignmentRevision`, which is part of the job cache
key, so the cache rebuilt every frame - re-paying the build (1.8 ms on a city) and wiping every streak, which
left mesh culling with nothing it could ever drop. An entity that really moved is erased from the map by the
rebuild that renumbers it.

The mesh test runs on the frame pool. `CullOccludedEntities` is three passes: the cheap per entity decisions and
the bounding box read on the calling thread (the box read can rebuild an entity's spatial caches, and that is a
write), the grid test itself on `TKExecByConditional(size > OcclusionParallelThreshold, FramePool)` with
`poolstl::iota_iter`, and then the streaks and the kept list back on the calling thread, walking the entities in
their original order. The grid test only reads - the read back grid, its size, the stored camera - and
each candidate owns its own verdict, so the pool needs no lock and the result does not depend on how the list was
split. Below `OcclusionParallelThreshold` (128) candidates the loop stays serial, because dispatching a few boxes
costs more than testing them; sweeping the candidate count on the city scene puts the crossover at about 64 boxes
in a release build and about 16 in a debug one, so 128 leaves a margin without shutting the pool out of mid sized
scenes. Lights are a handful per frame and stay on the calling thread.

The cost is measured by a `TK_PROFILE_SCOPE("CullOccludedEntities: grid test")` around the pool loop, not inferred
from frame deltas. City scene, 2729 candidates, 1280x720:

| build | test, calling thread | test, frame pool | frame | meshes dropped |
|-------|----------------------|------------------|-------|----------------|
| Debug (the editor) | 8.25 ms | 2.21 ms | 53.2 -> 46.1 ms | 1487, same either way |
| Release (a game)   | 0.13 ms | 0.07 ms | 6.29 -> 5.96 ms | 1487, same either way |

So the parallel loop is worth about 6 ms of a 53 ms editor frame, where a debug build makes the grid's bounds
checked reads expensive, and about sixty microseconds of a 6 ms release frame, which is inside that build's frame
to frame noise. Both builds drop the same 1487 meshes, so the scheduling changes the cost and not the answer.

The read itself is asynchronous, and that was the bigger half of the build. `BuildDepthGrid` starts the read with
`BeginReadPixels` into one of two slots and stops there; `PreRender` polls both slots with `ConsumeDepthGridReads`
before the frame culls, and installs the newest one that landed together with the view it was reduced with - the
pixels are a frame or two old by then, and comparing them against whichever camera is current would compare two
views. `InvalidateDepthGrid` marks the reads in flight so one cannot land later and reinstate a grid that was
dropped. A scene in motion reads every frame, with no interval between reads: the frame overlaps the transfer, two
slots keep one in flight every frame, and skipping one would save little and let a stale grid outlive a change by
longer. What the asynchronous read buys, same scene, measured with a scope around the issue and the old blocking
call:

A backend without the asynchronous form does not skip the read, it moves it: the slot is parked with the target the
grid was drawn into and the consume above does the blocking read, a frame after the frame that filled it (see 5.1).
The camera travels with the request either way, so the answer is installed against the view it was reduced with.

| build | blocking read, per read | starting the read, per read |
|-------|------------------------|-----------------------------|
| Debug | 1.4 to 7 ms, depending on how much the GPU still had queued | 35 to 60 us |
| Release | 0.13 ms | 33 to 41 us |

The Debug spread is the point of the change more than its average is: a blocking read costs whatever the GPU has
left to do, which on a heavier scene or a slower card is unbounded, and it lands as a spike in the frame that
issues it.

Three invariants make this work and are easy to break:

- **The depth the grid reduces has to survive the frame's passes.** The grid is reduced from the depth the
  forward pass drew, after the post process chain, so nothing in that chain may clear or discard it.
  `GammaTonemapFxaaPass` clears only `ColorStencilBits`, the post process passes write their own targets, and the
  forward pass keeps its depth (`invalidateDepthBuffer` is off) on every frame that builds a grid, which is why that
  is decided before the passes run. The reduction runs
  inside `ForwardSceneRenderPath::Render`, before it returns, which keeps the editor out of it: its gizmo pass
  clears depth for the overlays it draws afterwards. The next frame's first pass clears the depth, see "Depth
  sharing between the pre process pass and the frame".
- **The grid has to be the farthest depth per block**, which is what `depthGridFrag.shader` reduces. A
  single sample per block (a nearest blit) is optimistic: it can report a block as in front of a light while
  part of that block is beside or behind it, and a partly visible light then disappears.
- **A grid older than the picture it describes proves nothing.** The grid is at least a frame behind by
  construction, because the read lands after the frame that drew the depth, so the camera that drew that depth
  travels with the read and the warp carries the blocks into the frame being culled (below). Whatever moved since is what
  `OcclusionStreakToCull` covers: one frame that looks hidden is never enough to drop anything.

The source is the frame's depth attachment - the depth the projection encoded - and `depthGridFrag.shader` reads
its red channel: farther is the larger number there, and a texel nothing was drawn on already holds the far
plane, because that is what the attachment is cleared to, so the reduction is a plain max with no empty texel
case. While MSAA is on that attachment is a multisampled renderbuffer: it has no texture behind it, and neither
GL ES 3.0 nor WebGL 2 has a multisample sampler (`sampler2DMS` is ES 3.1) to fetch it with. `ResolveDepthBuffer`
therefore copies it into a single sample depth texture with one `BlitDepth` and the grid reduces that copy. The
blit has to be one to one with matching depth formats, because a multisampled source can be resolved but not
scaled, and `GLBackend::BlitDepth` refuses a scaled one instead of leaving the driver to report it
asynchronously. The copy is cleared to the far plane first, so a resolve that a driver refuses leaves a grid of
"behind everything" - no volume is found in front of it and the frame is drawn as if culling were off - rather
than whatever the allocation held. It carries one sample per pixel rather than all of them, so the block maximum
can differ from the per sample depths only within a pixel that a silhouette crosses.

The pre process pass's G buffer (blue channel, view space distance) was the other candidate and is no longer
read. That target is half the frame size by default, so a block covers sixteen frame pixels instead of eight,
and a thin surface seen at a shallow angle slides inside a block whose farthest depth comes from the surface in
front of it; the cull reads that as "behind what the frame shows" and drops a surface that is visible, which is
what made thin geometry flicker out. The depth attachment is always the frame size.

**The grid is in the screen space of the frame it was reduced from, so it is carried into the frame being drawn before
it is tested**, always: it used to be the `OcclusionReprojection` setting, removed because the only thing off did was
test against a stale grid, which drops what the camera has just revealed (`GraphicSettings` drops the value from a
settings file that still has it). A grid is at least one frame old, and a camera that moved in between slides the
whole picture across the blocks: a block that held a near occluder can end up under a volume that is in front of
nothing, and dropping that volume leaves a hole the next frame fills with sky. `WarpDepthGrid` reprojects every block
with its depth - back into a view space distance (one over the distance is linear in the window depth, from the near
plane at zero to the far plane at one, so `DepthDecoder` needs no inverse matrix), into the frame's view, and into
that view's clip space. The block is a square in the frame it was reduced from, so it is splatted as the quad its four
corners make at the block's farthest depth, not as a point: adjacent blocks share an edge, the quads scale with the
local stretch of the warp, and the cells between two block centres - which a point per block left empty whenever the
grid stretched - are covered. Per cell the farthest depth that lands on it wins. It is cached against the view
projection and the read it was built from, so a scene that stands still pays nothing after the first frame, and a grid
that was reduced in the very view being culled is decoded in place without a splat.

The warp runs on the calling thread. It used to hand the blocks to the frame pool and fold the results serially,
which did not make a frame shorter on the reference phone and cost 15 ms of processor time a frame over all cores.
The loop is written in single floats instead, and on the calling thread it now takes, moving camera, Ryzen 5 7535HS:

| build | screen | on the frame pool, before | on the calling thread, now |
|-------|--------|---------------------------|----------------------------|
| Release | 2071x918 | 0.79 ms | 0.89 ms |
| Release | 3840x2160 | 5.1 ms | 4.9 ms |
| Debug (the editor) | 1280x720 | 5.4 ms | 2.4 ms |
| Debug (the editor) | 2071x918 | 10.9 ms | 4.9 ms |

What the warp adds beyond moving the depths is the **answer for what it could not carry**: a cell the blocks cover
less than `DepthGridMinCoverage` (three quarters) of is a place the grid says nothing about, and a volume whose
footprint touches one is kept. That is the whole point - a column that has moved off what it covered leaves exactly
that region empty, so the geometry behind it is drawn on the frame it becomes visible, while the surfaces the warp did
place still cull. A still camera covers every cell and drops within about a percent of what a point per block did; a
pan trades culls for the places the picture genuinely lost. Measured on the city scene, 2729 candidates, a pan of 0.6
units per frame: 1411 to 1558 meshes dropped without reprojection (and holes where the camera uncovered geometry), 881
to 1440 with it, and 1539 either way under a smooth motion that keeps the blocks overlapping. Those pan numbers are
the point scatter's. Measured again with the quad on the insomnia city build (web, 1280x720, 4 s strafe): 185 to 682
meshes dropped during the move against 38 to 265 with the point, and 1386 on the still camera against 1406 - the
corner depth and the block boundary cells are a little more conservative than a centre point.

The three quarters are what keeps the picture of a moving camera whole. A cell used to count as known as soon as one
quad reached into it, however little, and a mesh that showed through the rest of it was dropped for a few frames.
Pixels of the city scene that differ from the same frame without culling, 957x541, 100 frames, grid read two frames
late:

| camera | wrong pixels a frame, before (worst frame) | now (worst frame) | meshes dropped, before and now |
|--------|--------------------------------------------|-------------------|--------------------------------|
| walk at 30 fps | 15.2 (366) | 1.0 (13) | 1350 and 1241 |
| strafe at 30 fps | 117.0 (152) | 0.3 (2) | 1832 and 1674 |
| turn at 30 fps | 6.0 (127) | 0.5 (3) | 1552 and 1533 |

The price is in the last column, and it grows with the distance between two frames: the phone above draws the same
walk at 14 frames a second and drops 1225 meshes a frame where it used to drop 1484.

The quad a block splats is the block's own, so the cells inside a single surface are covered by the quads of its
blocks and only a depth discontinuity - a real disocclusion - is left between them. Nothing is filled from the
neighbours: that was implemented and measured, both unconditionally and with a depth-consistency gate, and both
times it brought the artifact back. On a thin occluder - a railing, a ladder - the gap a pan opens is one or two
cells wide, and a fill closes it and hands the grid an opinion it does not have. The unconditional fill recovered
about 300 meshes per frame on the pan and cost 12% of the still camera's drops; the gated one recovered most of
that back and still closed the thin gaps. An uncovered cell stays unknown, and a volume that lands on one is drawn.

A quad's cell range is pulled in by `WarpRectEdgeTolerance`, a thousandth of a cell. An edge that lands on a cell
boundary - every edge does when the camera holds still - otherwise comes out of the projection a rounding error
past it, the neighbour gets the block's depth as well, and since the farthest depth wins every silhouette spread
its far side one cell outwards. On a still view of the city that kept 16 of 1626 hidden meshes drawn; with the
tolerance it is 0.3.

Measured with the insomnia `OcclusionRun` path (city scene, a repeatable walk + strafe + yaw, 600 moving frames;
"captured" is the share of the meshes the frame's own depth hides that the culler dropped, "false" a dropped mesh
that the frame's own depth shows, which the streak and the next grid recover):

| | still | moving 100% | moving 300% | moving 1000% | false / frame (100%) |
|---|---|---|---|---|---|
| PC, before (grid at the top of the frame, streak reset on unknown) | 98.9% | 91.0% | 77.5% | 43.3% | 1.30 |
| PC, now | 99.9% | 93.1% | 86.4% | 70.0% | 1.00 |
| Galaxy S8, before | 99.4% | 89.5% | - | - | 2.58 |
| Galaxy S8, now | 99.8% | 91.6% | 85.7% | - | 2.03 |

What is still missed while moving is almost all the strip of the screen the camera turned into since the grid was
drawn (the run reports it as edge holes: 0.7% of the cells at 100%, 22% at 1000%), which no reprojection of an old
grid can know about. Closing it means a grid wider than the frustum (a guard band, paid in GPU work on every frame)
or rasterizing occluders on the CPU. Dropping the streak to one or two frames buys 1 to 4 points and raises false
drops up to 3 per frame; shared-corner warping (gluing neighbouring blocks' quads) closed no edge cells and cost 1%
of the still camera's drops. Both were measured and left out.

The test itself works in the frame's own view: `m_occlusionTestView` and `m_occlusionTestViewProj` hold it,
`IsOccludedByGrid` projects the volume into it, and the comparison is in view space distance, which the warp
decodes from the depth the grid holds.

**The depth the comparison is made in is decoded rather than stored**, so it gives up a little instead of
trusting it: a volume's own nearest depth is computed exactly from the box in the frame's view, while the grid
holds depths that went through the frame's depth attachment and back out of the projection's third row, and the
two are close rather than bit identical. A surface sitting exactly at the volume's nearest point can then read
back as being in front of it, and a flat volume that fills its own footprint (a wall panel, a shelf front)
proves it is hidden by itself. `LinearDepthSlack` gives up 5e-4 of the volume's own depth for that, and the depth
is read back in 24 bits for the same reason: a single eight bit channel would put a decoded depth and a computed one
inside one quantization step near a far plane of a thousand. The packing rounds away from the camera, the side that
can only keep a volume drawn. A `lowp` fetch used to quantize a sampled depth to 1/2048
of the range as well, and the window depth path carried its own two step margin for it, until the highp default
described in 3.2.

### 4.4 Pass (Pass.h)

Base render pass. Holds a `GpuProgramPtr m_program` and a `StringView m_name` (RenderDoc label).

`RenderSubPass(pass)` for sub-passes (e.g. blur chains).

#### PassRequirements (declarative draw binding)

Passes declare what they need for a draw via a `PassRequirements` struct:

```cpp
struct PassRequirements
{
  ShaderPtr fragmentShader;
  ShaderPtr vertexShader;
  GpuProgramPtr program;          // optional pre-built program
  FramebufferPtr frameBuffer;
  GraphicBitFields clearBits;
  GraphicBitFields discardBits;   // thrown away when the pass ends, see Renderer::FinishPass
  std::unordered_map<int, TexturePtr>    textures;           // slot-indexed
  std::unordered_map<String, TexturePtr> semanticTextures;   // name-indexed, resolved AFTER program bind
  std::unordered_map<int, UniformBuffer*> customUbos;         // pass-specific UBOs (slot 7 in particular)
  std::unordered_map<String, String>     defines;
  RenderState passState;
  bool scissorEnabled; UVec4 scissor;
};
```

`Pass::ApplyRequirements(renderer)` walks this in a fixed 7-step order:
1. Shader defines -> recompile fragment shader.
2. Build or reuse `GpuProgramPtr` from vert+frag (fails loudly if either is missing).
3. Bind the program.
4. Bind the framebuffer + clear and discard bits.
5. Apply the passive RenderState (depth test/write, stencil, blend override, etc.).
6. Stage scissor (if enabled).
7. Bind custom UBOs by slot -> bind textures by slot -> bind textures by semantic name.

This deterministic order replaces the older "call `renderer->SetTexture` /
`SetFramebuffer` / `BindProgram` from inside the pass body" pattern. The old pattern
leaked descriptor-set bindings between passes on Vulkan (slot 7 in particular is
shared by Bloom, DoF, SSAO, gamma, outline, gradient sky, grid); ApplyRequirements
makes the binding deterministic per draw.

#### Sub-class flow

```cpp
class MyPass : public Pass {
  void Render() override {
    PassRequirements req;
    req.fragmentShader = m_shader;
    req.vertexShader   = m_subPass->m_material->GetVertexShaderVal();
    req.program        = m_subPass->GetProgram();
    req.frameBuffer    = m_output;
    req.customUbos[7]  = &m_ubo.GetBuffer();
    req.textures[0]    = m_input;
    ApplyRequirements(GetRenderer());   // 7-step bind
    m_subPass->Render();               // pure draw call
  }
};
```

See `AGENTS.md` section "Pass / PassRequirements Conventions" for the full pattern,
including the two-quad rule for passes that use two fragment shaders (Bloom, etc.).

A `FullQuadPass` merges its own state into the requirements on **every** draw:
`GatherRequirements` re-reads the material's diffuse texture into slot 0, so a quad whose source
changes (the frame's colour attachment after an MSAA toggle, a post process's copy target) picks the
new texture up as soon as the pass calls `material->SetDiffuseTextureVal(...)`. Slot 0 used to be
filled only while the map did not hold it yet, which pinned the first texture a quad ever bound:
Bloom kept sampling the resolved framebuffer MSAA had created, and after the viewport target was
rebuilt the previous frame's glow was composited over the live frame.

#### RenderJob & RenderData

#### RenderJob & RenderData

`RenderJob` = one drawcall's worth of data:
- `Entity*`, `Mesh*`, `Material*`
- `EnvironmentComponent* EnvironmentVolume` + `SecondaryEnvironmentVolume` (IBL blend)
- `bool ShadowCaster, frustumCulled, requireCullFlip`
- `BoundingBox`, `WorldTransform`, `AnimData`
- `LightRawPtrArray lights` (lights assigned to this job)

`RenderData` = partitioned job list:
```
[Culled | Deferred Opaque | Deferred AlphaMasked | Forward Opaque | Forward AlphaMasked | Forward Translucent]
                ^                    ^                    ^                      ^                       ^
                |                    |                    |                      |                       |
deferredJobsStartIndex   deferredAlphaMaskedJobsStartIndex   forwardOpaqueStartIndex  forwardAlphaMaskedJobsStartIndex  forwardTranslucentStartIndex
```

`RenderJobProcessor` provides: `CreateRenderJobs`, `SeperateRenderData`, `AssignLight`, `AssignEnvironment`, `PreSortLights` (puts directional lights first), `SortByDistanceToCamera`, `SortByMaterial`, `CalculateStdev`/`IsOutlier`.

#### Render job cache and invalidation

Building the jobs was 82 percent of `ForwardSceneRenderPath::SetPassParams` (1.8 ms of 2.2 ms on
the city scene), and nothing in a job depends on the camera: only which of them are visible does.
So the path builds the jobs once for the whole scene and keeps them in `m_cachedJobs`, mapped per
entity through `m_jobRanges` (`[begin, end)` plus the spatial generation the range was built at).

Two counters decide the rebuild:

- `Scene::GetCacheVersion()` moves when an entity is added or removed. A change rebuilds everything.
- `Entity::GetSpatialGeneration()` moves on `InvalidateSpatialCaches`, i.e. on a transform, mesh or
  component change. Only the dirty entities' ranges are rebuilt, in one `CreateRenderJobs` call; a
  quarter of the scene moving, or a submesh count change, falls back to a full rebuild in the same
  frame (deferring it to the next frame drew the dirty entities' stale jobs once, freed lightmap
  meshes included).
  `Entity::AddComponent` / `RemoveComponent` call it too: a component added to a live entity was
  otherwise invisible until something structural happened, and a removed one could leave a cached job
  pointing into it (a lightmapped job holds the component's mesh copy). `LightmapComponent` calls it
  whenever it drops its resolved bake.

Per object light and environment assignment follows the lights, and the two kinds of change are
kept apart because they cost very differently:

- `Light::InvalidateSpatialCaches` calls `Entity::InvalidateLightAssignment` on the entities within
  its radius at the position it is at and the one it left. That bumps
  `GetLightAssignmentGeneration()` only: the objects did not move, so the path just reruns
  `AssignLight` over their cached ranges (`m_lightDirtyEntities`) instead of rebuilding jobs.
- A transform or mesh change bumps `GetSpatialGeneration()` and does rebuild the range.

Directional lights reach everything from any position and skip the neighbourhood walk entirely.

`ShadowPass` keeps its caster jobs too (`m_casterVersion`, `m_casterLightSignature`). Building them
walks every entity in the scene and measured 2.8 ms a frame, so they are rebuilt only when the
scene version moves, the light set changes, or the render path sets `ShadowPassParams::castersDirty`
on a frame where an entity's geometry changed. Showing or hiding an entity bumps the scene version
(`Entity::ParameterEventConstructor`), otherwise a hidden entity kept casting. An animated caster whose
spatial generation did not move only gets its transform, bounds and pose refreshed in place
(`RefreshAnimatedCaster`). On a full rebuild the opaque parts of each skinned caster that cull alike are
merged into one job (`RenderJobProcessor::MergeSkinnedDepthParts`, drawing `SkinMesh::GetMergedParts`):
a depth draw reads nothing else from an opaque material, and skinned casters are never instanced.

Each frame `ShadowPass::CullShadowViews` culls the casters of every shadow map (each cascade, point
light map and spot) before the atlas pass opens, in the order `RenderShadowMaps` draws them, and keeps
the surviving matrices back to back (`m_keptInstances`). `RenderShadowCasters` then only draws the runs its
view recorded, through `Renderer::RenderInstances` (see 4.5).
A view keeps four run lists (opaque, opaque skinned, masked, masked skinned), each drawn with its own
variant of the depth shaders (`DrawAlphaMasked`, `Skinned`): the skinning path compiled into every
caster's vertex shader cost the directional depth pass 7-11 % even though no draw took it.
`defaultVertex.shader` has the same `Skinned` define for the forward pass: `ForwardRenderPass::ProgramFor`
builds the `Skinned 0` variant for every job whose mesh is not skinned (32 VGPR, 48 instanced, instead of 80 on a
Radeon 660M); its default `1` keeps the runtime check for every other user of the shader.

With `OcclusionCulling` on, a directional map also leaves out the casters whose shadow nobody sees
(`ShadowReceiverMask`; the stat is `DepthGridCulledShadowCaster`). A cascade covers its whole slice of the view, but
in a street most of that slice is behind the walls. The depth grid bounds what the picture shows: along the rays
through a block nothing is visible past the block's distance. The mask sweeps those ray bundles over the map, between
the view distances that read the cascade (`DirectionalLight::GetCascadeViewRange`), and keeps for each of its 64 x 64
cells how far from the light the visible space reaches. A caster is left out when, in every cell its box covers after
it is grown by the reach of the blur and the pcf kernel, it starts behind that. It errs towards drawing: a bundle
holds the empty space in front of the surface too, so a translucent surface or an object that has just moved there
finds its shadows, and a block the grid knows nothing about counts as open. Casters close behind the visible surfaces
stay as well (`DepthPerReach`), because the EVSM blur mixes their depth into the penumbras, and so do skinned ones.
There is no streak: the mask is rebuilt from the warped grid every frame. In the city scene 28 to 58 % of the
triangles are left and the picture stays the same; the exception found is a rim of up to 35 pixels in a 957 x 541
frame with the sun at 15 degrees. The reference phone went from 70.3 to 65.9 ms a frame, for about 1.2 ms of CPU on
its big core (0.5 ms on a desktop). Point and spot maps draw all their casters.

`ShadowSettings::CastShadow` is the master switch, off by default in a project that does not need
shadows. Off, `ShadowPass::PreRender` clears its light list and `ShadowPass::Render` returns before
touching the atlas, and `ForwardRenderPass` hands the fragment shader `CastShadow 0`, which compiles
the sampling path in `shadow.shader` out entirely (it returns 1.0 from both samplers). The point is
that the PCF and cascade blend settings keep their quality values while the feature is off: turning
the switch back on restores the authored shadows with exactly the filtering the settings asked for,
which hand-editing the PCF tap count to zero could not do. On the reference phone the difference is
30.9 fps to 60 (vsync) at the demo scene's 65 % resolution.

**Directional cascade fitting.** Each cascade is fitted to the view frustum's slice in light space
(`DirectionalLight::UpdateShadowFrustum`). With `ShadowSettings::StableShadowMap` on, the fit puts a
sphere around the slice instead of a box (`FitViewFrustumIntoLightFrustum`), so rotating the camera
does not change the volume, and the light camera's origin is snapped to the shadow map's texel grid. The
sphere's radius is quantised to a sixteenth of a world unit so that float noise in the centroid cannot
change the volume, and the quantised value is **held across frames**: crossing a step changes the world
size of a texel, i.e. the scale of the projection, and a radius that hovers on a step alternates between
two scales, which slides every shadow edge (measured as a cascade fitted at 9.5 for 635 frames and 9.562
for 155). The held value therefore only moves when the fit needs more room, or when it is more than ten
percent oversized; growing late would clip a shadow, so growth is prompt and the dead band sits on the
way down. The light camera's basis is derived from the light direction and a fixed world up, which was
measured not to flip while the camera moves (the threshold that switches to +X never engaged).

Scenes with a skinned or animated job disable the cache (`m_jobCacheUnusable`): those transforms
move without a spatial invalidation, which no counter can see.

**Reading a directional shadow.** What is the same for all pixels is worked out on the CPU:
`DirectionalLight::GetShadowData` fills a `DirectionalShadowData` per light (UBO slot 6). The cascades look
along the same axes, so `lighting.shader` takes a surface to the map of the first cascade once, and from there
by a scale and an offset to the one it needs; the atlas rectangle, the layer and the bleeding reduction of each
cascade come ready with them. In the graphic constants the last cascade has no end, so the distance along the
view axis alone picks the cascade. The blocks are read with constant indices wherever that is possible: an index
found in the shader costs a tile based GPU a memory access in the middle of it, and those took longer than the
shadow map lookup itself.

Code for lights that are not there costs time as well, though no pixel runs it: the registers it needs are taken
from the rest of the shader. `ForwardRenderPass` therefore builds the fragment shader for the lights of a draw:
`CascadeCount` (the shadow setting), `SingleDirectionalLight` (no loop over further directional lights) and
`LocalLights` (0 leaves out the point and spot lights with their shadows, picked per job in `ProgramFor`). In a
scene with point or spot lights both `LocalLights` programs are built together, so the game does not stop for a
compile when a lamp first reaches an object. `LocalVolumes` (`ibl.shader`) does the same for the reflection volumes: 0
leaves their code out for a draw no volume reaches, and a scene with volumes gets both programs. Every other user of
the shader keeps the defaults, which are right for any set of lights. With the caster matrices above, the city scene
went from 62.8 to 42.9 ms a frame on the reference phone, 6 of them the point and spot light code alone; about 8 ms of
the shadows are left.

**Shadow atlas placement.** Local lights take slots from a fixed atlas layout (4 Half for cascades, 12
Quarter and 16 Eighth for locals). The layout is ratio based (`ShadowAtlas`), so it follows the atlas size
and a slot scale: the 2x slots setting (`ShadowSettings::Use2XShadowAtlasSlots`) halves every slot's
resolution, which doubles the slot grid on each axis at the same atlas size and turns the layout into
16 Half, 48 Quarter and 64 Eighth slots. Slot coordinates are a row major grid because
`ShadowAtlasLut` in `shadow.shader` rebuilds the slot of a point light's map from its index; cascade runs
are allocated as one run that stays inside a row (`ShadowAtlas::AllocateRowRun`), and the shader gets the slot
of every cascade from `DirectionalLight::GetShadowData`. A light is ranked by the coverage it projects onto the screen weighted
by the irradiance it delivers (`intensity` over the square of the distance to its centre), quantised into
power-of-two buckets so camera drift does not reorder the list; ties resolve by distance and then id,
neither of which moves on its own. A light whose volume reaches past the last cascade distance gets no
slot. One that already holds a tier gets its exact slots back while they are still free, so a light
entering or leaving the view does not shuffle the atlas under the others.

**Point light shadows have two layouts, and the project picks one.** `ShadowSettings::PointShadowMode`
selects the algorithm for every point light; `PointLight::ForceCubemapShadow` lets one light raise its
own quality without moving the whole project. Both resolve through
`ShadowSettings::PointShadowUsesCubemap`, which is the single place the render side and the sample side
ask, so they cannot disagree: the resolved `PointShadowMode` value travels to the shader in
`LightCacheItem::CommonData::shadowMode` (an alignment slot, so the light UBO did not grow).

*Dual Paraboloid* (default) renders two maps, one per hemisphere, with the projection done in
`paraboloidDepthVert.shader` (a projection, not a camera matrix). Radii are divided by 1.02 so the rim,
where the projection stretches without bound, is barely sampled; a stronger crop leaves the last band of
each map empty and opens a gap along the seam. Sampling in `shadow.shader` picks the map by the sign of
the direction's z and mirrors the axis the render side turned. Culling for a paraboloid point light uses
the box around the hemisphere that map covers: a sphere lets the far side project into the near map and
occlude it, and the light camera's frustum is narrower than a hemisphere and drops the casters near the
rim. Two slots per light lets three times as many point lights into the atlas.

*Cube Map* renders six faces with `perspectiveDepthVert.shader` and the face orientations in
`ShadowPass::m_cubeMapRotations` (the same order as `UVWToUVLayer` in `textureUtil.shader`), so the
projection is the light camera's own and no special vertex shader exists. Each face covers exactly a 90
degree frustum, so the plain frustum cull is already correct and the hemisphere box is paraboloid only.
Sampling goes through `UVWToUVLayer`, with a V flip on Vulkan that the paraboloid path does not need and
cannot share. Six slots per light means three times the atlas cost for the same number of lights: the
quarter tier holds twelve slots, so a 1K atlas fits two cube point lights against six paraboloid ones,
and `Use2XShadowAtlasSlots` or a larger atlas is what buys the difference back.

Both layouts carry their depth as the euclidean distance to the light over the far plane
(`perspectiveDepthFrag.shader`, `paraboloidDepthVert.shader`), which is why one sampler body fits both
and only the direction-to-map-UV step differs.


### 4.5 Renderer (Renderer.h)

Heavyweight class that drives the GPU. Key responsibilities:

- **Backend ownership** via `SetBackend(IGraphicsBackend*)`. Backend lifetime transfers in.
- **Camera binding** (`SetCamera`) — also caches the `CameraCacheItem` and computes view/projection/inverse on the GPU side.
- **Light binding** (`SetLights`, `SetDirectionalLights`) — point + spot bound per-object via index lists, directional lights set once per pass.
- **Material/program binding** (`SetMaterial`, `BindProgramOfMaterial`).
- **Framebuffer ops** (`SetFramebuffer`, `ResolveFramebuffer` for MSAA, `CopyFrameBuffer`, `CopyTexture`). `CopyTexture` draws through a small cache of framebuffers keyed by size and sample count (`m_copyFrameBuffers`); one shared framebuffer was rebuilt for every differently sized copy of a frame.
- **Draw** (`Render(job)`, `Render(jobs)`, `RenderWithProgramFromMaterial`).
- **Cubemap utilities** (`GenerateCubemapFrom2DTexture`, `GenerateEquiRectengularProjection`, `CopyCubeMapToMipLevel`, `GenerateSpecularEnvMap`, `GenerateDiffuseEnvMap`, `RenderToCubeMap`).
- **Gaussian blur helpers** (`ApplyGaussianBlur`; `ApplyGaussianBlurToArrayLayerSlots` for the shadow atlas: every slot of one layer in one horizontal and one vertical draw, a quad per slot placed from a UBO rect array and clamped to its own slot, the VSM blur tap count folded into one binomial kernel with bilinear tap pairs; `shadowAtlasBlurVert/Frag.shader`).
- **BRDF LUT** generation (`GenerateBRDFLutTexture`).
- **Per-draw UBO and draw lists** (`Renderer::FeedUniforms` fills `PerDrawUboLayout`, slot 2; `UpdateUniformBuffer`
  skips slot 2 on both backends). `Renderer::Render` does not draw, it records the draw (program, state, textures, per draw
  block), and `FlushDrawList` makes what was recorded: one `UploadPerDrawData` with the blocks of all of them, then
  `BindPerDrawData(offset, size)` for each. The shadow maps, the forward pre-process and the forward pass open a list
  around their loops (`BeginDrawList` / `EndDrawList`); a draw outside of one is a list of its own. A change of camera,
  framebuffer, viewport or light buffer flushes, so does a clipped job. Nothing else a listed draw reads may be written
  while a list is open. GL takes a buffer for each list from pools of three frame sets, fences each set when its frame
  ends and waits on that fence before the set is written again. All of it is GL ES 3.0 / WebGL 2 core and the same path
  on every platform. What it replaced: a `glBufferSubData` per draw, a trip into the kernel each time on a Mali-G71 (city
  42.4 ms, now 37.5), and a `glMapBufferRange` per draw, which took small-scene from 28 to 67 ms on a PowerVR BXM-8-256.
  Vulkan copies each block into its per frame dynamic offset ring. The layout opens with `PerDrawGeometryLayout` (model, inverse transpose, skin / anim and material
  data). A program whose two stages declare the `PER_DRAW_GEOMETRY_ONLY` define (the shadow depth programs and the
  forward pre-process pair) ends its block after that head, and `GpuProgram::m_perDrawDataSize` makes its draws fill and
  upload only those bytes. Every other program takes the whole layout.
- **Instanced draws** (`Renderer::RenderInstances`, used by the shadow maps, the forward pre-process and the forward
  pass). The model matrices of a draw's instances, three rows each (`InstanceRows`), go up right behind what its program
  declares of the per draw block, `RHIConstants::MaxInstancesPerDraw` (20) at most; a longer run takes more draws. Only
  the vertex stage knows about them: it selects `PER_DRAW_INSTANCES` (always on in the shadow depth shaders, a variant of
  `defaultVertex` and `forwardPreProcessVert`) and declares the block as `PerDrawInstanceData`, a second name for slot 2.
  GL links no program whose stages declare one block in two ways, and a define in both stages would compile the forward
  fragment shader twice. `instanceRowsInc.shader` holds the accessors for both variants. Its position is the same matrix
  product as that of an object drawn alone, not three dot products: the forward pass tests its depth against the one the
  prepass wrote, and an object can be an instance in one and alone in the other. The matrices used to come from a texture, and on a tile based GPU every
  vertex waited for its texels: 6 of the 8 ms of the shadow maps on the reference phone, and in a map whose shared draws
  hold many vertices 3 of the 37 ms of the whole frame, 8 of 46 once the phone had slowed down.
  Only neighbours share a draw, so each pass sorts for it: `SortByMaterial` puts the mesh and the volumes a job reads
  behind the material, the pre-process and the opaque shadow casters sort by mesh and ignore the material (a caster
  still keeps the side it culls). A geometry only program also skips the light, environment and probe work of a draw,
  and in GL no material texture is bound for a sampler the linked program does not read.
- **Timer queries** (`StartTimerQuery`/`EndTimerQuery`/`GetElapsedTime` for CPU/GPU profiling).

#### Renderer global UBO layout

All bind at fixed slots (0-6 are the global engine buffers, 7 and up are pass specific - see
`ReservedUniformBufferSlots` in RHI.h):

| Layout | Slot | Used by |
|---|---|---|
| `CameraGpuBuffer` | 0 | every pass |
| `GraphicConstantsGpuBuffer` | 1 | every pass (shadow distance and fade, atlas size, IBL lod, cascades, specular AA amount and limit) |
| `DirectionalLightBuffer` | 3 / 6 | forward pass: the lights, and how to read their shadow maps (`DirectionalShadowData`) |
| `PointLightCache` / `SpotLightCache` | 4 / 5 | forward pass |
| `PerDrawUboBuffer` | 2 | per-draw (model matrix etc., mirror in `perDrawDataInc.shader`); geometry head first, ends with `lightmapScaleOffset` and `lightmapParams` (x enabled, y intensity) |
| `DilatePassDataLayout` | 7 | outline/dilate pass |
| `GammaTonemapFxaaPassDataLayout` | 7 | gamma/tonemap/fxaa pass |
| `BloomPassDataLayout` | 7 | bloom glow pass and composite (glow pyramid) |
| `GaussBlurPassDataLayout` | 7 | gaussian passes |
| `ShadowAtlasBlurPassDataLayout` | 7 | shadow atlas blur (taps + per-slot rects, mirror in `shadowAtlasBlurPassDataInc.shader`) |
| `CubemapEquirectPassDataLayout` | 7 | equirect -> cubemap conversion |
| `PreFilterEnvMapPassDataLayout` | 7 | specular IBL prefilter |
| `GridPassDataLayout` | 7 | editor grid |
| `SsaoBlurPassDataLayout` | 7 | SSAO blur |
| `DofPassDataLayout` | 7 | DoF pass |
| `GradientSkyboxPassDataLayout` | 7 | gradient skybox |
| `SsaoCalcPassDataLayout` | 7 | SSAO calc |
| `SsrPassDataLayout` | 7 | screen space reflections |

> **Std140 mirroring rule**: every `*Layout` struct in C++ MUST match its GLSL counterpart byte-for-byte. If you add a field, add it in the matching `.shader` include in the same order.

#### DrawCommand (Renderer.h)

The big per-object uniform block. Carries:
- `global0/1` — flags (IBL in use, AO in use, sky intensity, light counts)
- Two **environment volumes** (primary + secondary for the specular blend), each with 11 `Vec4`:
  - `vol[0|1]Params` (intensity, fadeDistance, interior, pccEnabled)
  - `vol[0|1]Min/Max` (AABB in local space)
  - `vol[0|1]InvT[0..3]` (inverse world transform)
  - `vol[0|1]WldT[0..3]` (world transform)

Both slots are filled by `RenderJobProcessor::AssignEnvironment` with the two smallest intersecting
non-sky volumes (sky owned volumes are filtered out and contribute through the global sky instead).
`ibl.shader` combines them as a weighted average: each volume's weight is its fade factor and the sky
takes only the weight the strongest volume did not cover (`skyWeight = 1 - max(blend)`). A pixel fully
covered by a volume therefore gets no sky specular at all, a pixel inside a fade band fades into the sky,
and `Interior` volumes keep the sky out of the pixel entirely. The fade distance is clamped per axis to
that axis' own half extent, so every volume keeps a full weight core however small or thin it is.

A local volume is a **reflection source**: its irradiance cache is not bound any more, so the average
above covers the specular term only. The sky's diffuse is the ambient term, an interior volume pins it
out, and the baked probe volume replaces it wherever one covers the pixel.

---

## 5. Graphics Backends

### 5.1 `IGraphicsBackend` (IGraphicsBackend.h)

Pure-virtual interface that all RHI calls funnel through. Both GL and Vulkan implement this.

Core API:
- Lifecycle: `InitBackend`, `BeginFrame`, `EndFrame`, `Present`
- Pass ops: `StartPass(PassDesc)`, `FinishPass`, `SetViewport`, `SetScissor`, `ClearBuffer`, `ClearColorBuffer`
- Draw: `BindPipeline`, `UploadPerDrawData`, `BindPerDrawData`, `BindTexture(slot, tex)`, `BindUniformBuffer(name, ub)`, `Draw(DrawDesc)`
- FB ops: `ResolveFramebuffer`, `CopyFramebuffer`, `BlitToScreen`
- Queries: `StartTimerQuery`, `EndTimerQuery`, `GetElapsedTime`
- Capability queries: `GetMaxArrayTextureLayers`, `GetMaxTextureUnits`, `GetMaxFragmentSamplers`, `GetMaxTextureSize`
- Texture mgmt: `CreateTexture`, `DestroyTexture`, `ApplyTextureSettings`, `GenerateMipmaps`, `UpdateTextureRegion`, `SetTextureMaxMipLevel`, `AllocateCubemapMipStorage`, `CopyCubemapFaceFromFramebuffer`, `SetTextureSwizzleAlpha`
- Mesh mgmt: `CreateMesh`, `DestroyMesh`

The GL backend stores a non skinned mesh's vertex buffer as one packed block of positions followed by the
other attributes interleaved (same size as the interleaved layout), and gives it a second VAO that enables only
location 0. `Draw` binds that VAO when the bound program's only vertex input is `vPosition`
(`GLProgramData::positionOnly`, read after link and after a cached binary load, built ins such as `gl_InstanceID`
excluded): the opaque shadow depth programs then fetch 12 bytes a vertex instead of 48 / 56. Skinned meshes stay
interleaved. Measured on unity-horror-mantion: directional depth 5.97 -> 4.59 ms on a Radeon 660M, +1.7 % fps on
the MT6855 phone, bit exact. Vulkan keeps its own interleaved layout.
- Read back: `ReadPixels` (blocking) and `BeginReadPixels` / `EndReadPixels`, the polled pair the depth grid uses

`ReadPixels` is the easy call and the wrong one whenever the data is not needed right away: it takes its pixels
from the GPU and does not return until they are in client memory, which means waiting for every command queued
before it - a whole frame, when the read sits at the end of one. `BeginReadPixels` binds a pixel pack buffer and
issues the same read with no client pointer, so the transfer runs on the GPU's own time, and returns a handle
that `EndReadPixels` polls with a zero timeout: false means still in flight, and the caller asks again on a later
frame. `EndReadPixels(handle, nullptr)` discards a read instead of waiting for it. Vulkan implements the pair as
"nothing read" because its `ReadPixels` is still a TODO, and the null backend has nothing to read at all
(see 5.3).

**A backend that cannot do that says so, and the caller reads later instead.** `SupportsAsyncReadPixels()` answers
whether `BeginReadPixels` can hand pixels over a frame after they were asked for. Both GL paths can. The desktop one
maps the pack buffer once its fence signals; WebGL 2 has no buffer mapping, but it does have sync objects
(`fenceSync` / `clientWaitSync`) and `getBufferSubData`, so its read is the same one-frame-later copy: the fence is
polled, and once it says the transfer landed the pixels are copied out of the pack buffer without a GPU wait. Vulkan
and the null backend cannot - Vulkan's `ReadPixels` is still a TODO - so there the engine decides: when the
capability is off, `BuildDepthGrid` does not start anything, it parks the request in its slot together with the
target the grid was drawn into, and `ConsumeDepthGridReads` performs the blocking read a frame later. That is the
cheap moment there: the frame that filled the target is behind the GPU by then, so the wait is a copy of
240 x 135 x 4 bytes rather than a whole frame of queued commands. Reading where the grid is drawn would be the
expensive spot, and it is the spot a naive "just read it synchronously" lands on.

The null backend answers false too, and Vulkan's `ReadPixels` is still a TODO, so on those the grid silently
never arrives - which is why the engine logs once when a grid read comes back empty rather than leaving culling off
with nothing said.

**Texture units are asked for, not assumed.** Two numbers, and they are not the same:

- `GetMaxTextureUnits()` is the range of unit numbers a bind can address. GL answers with
  `GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS` (at least 32 on GL ES 3.0 / WebGL 2). `Renderer` drops every
  bind at or above it, because `glActiveTexture` past the range is an error that leaves the previous
  unit selected and silently moves the next bind onto it.
- `GetMaxFragmentSamplers()` is how many samplers one fragment shader may declare:
  `GL_MAX_TEXTURE_IMAGE_UNITS`, 16 on many GL ES and WebGL devices. A program over it fails to link.

The forward shader numbers its samplers up to 18 (the probe L1 pool at 16, the lightmap at 17, the
probe visibility at 18) and declares 16 of them, exactly what a 16 sampler device allows: the next
sampler the forward pass needs has to replace one, not add one. The bind check used to compare unit numbers
against the sampler count and dropped units 16 and 17 on such a device: lightmaps and the probe L1
term vanished on the web with "Shader sampler slot 16 exceeds the 16 units". Vulkan numbers its
bindings freely and answers both with the smaller of the per-stage and per-set sampler limits; the
null backend reports the engine's slot table. `Renderer` logs all of them once at startup, which is
the only place a mobile target's budget can be read.

`GetMaxTextureSize()` answers the same way for the largest 2D texture, and the probe volume checks the
grid against it before uploading: the grid stacks its z slices vertically into `res.y * res.z` rows,
which is 5304 for the 80x52x102 bake in the test scene and over the 4096 a GL ES 3.0 device only
guarantees. A grid that does not fit is refused with an error naming the number, instead of uploading
an incomplete texture that samples black.

`PassDesc` = `{ target framebuffer, clearBits, discardBits, clearColor, loadColor, loadDepth }`
`DrawDesc` = `{ mesh, vertexLayout, indexed, elementCount, instanceCount, drawType }`
`BackendInitParams` = `{ getProcAddress, windowHandle, errorCallback, vkInstanceExtensions, vkCreateSurface }` — both backends, the editor fills platform-specific bits.

### 5.2 OpenGL Backend (GLBackend.h)
- Header: `ToolKit/Render/OpenGL/GLBackend.h`
- Defined in `TK_GL_ES_3_0` global define (set in top-level CMake)
- Uses `TKOpenGL.h` + `GlErrorReporter`

`DepthTexture` is a real `GL_TEXTURE_2D` in a depth format, so a pass can sample it (the light occlusion
grid does); a multisampled depth attachment stays a renderbuffer, because GL ES 3.0 / WebGL 2 has no
multisample texture and nothing samples one, and the grid resolves it into a single sample copy instead
(see 4.3). `AttachDepthTarget` / `DetachDepthTarget` therefore handle both kinds of attachment object, and
`ReadPixels` maps `FormatDepth24` / `FormatDepth24Stencil8` to `GL_DEPTH_COMPONENT`, because an internal
format is not a pixel format and passing one makes the whole read a `GL_INVALID_ENUM` that leaves the
destination untouched. `BlitDepth` copies a depth attachment into another framebuffer's, one to one, and
rejects a scaled copy of a multisampled source; it sets the destination's draw buffers first so a depth only
target can be blitted into regardless of the draw buffer state it was created with.

**WebGL 2 is GL ES 3.0, and three entry points the desktop backend takes for granted are missing or different there.**
`glObjectLabel` (GL 4.3 / ES 3.2) has no symbol at all, so referencing it -- even only to compare it with
`nullptr` -- is a link error; `HasObjectLabel()` / `SetObjectLabel()` in `TKOpenGL.h` hide the split and
route the web build through the `GL_EXT_debug_label` pointer the loader already resolves. `glGetString(
GL_EXTENSIONS)` returns null on ES 3.0 as well, so `LoadGlFunctions` enumerates `GL_NUM_EXTENSIONS` with
`glGetStringi` and matches names with or without the `GL_` prefix (WebGL reports the bare name).
`glMapBufferRange` is the third: a pack buffer can be filled on the web but never mapped for reading, so the
readback goes through `getBufferSubData` once the fence is polled - a frame later the transfer has landed and the
copy does not wait for the GPU (see 5.1). Emscripten's GLES header does not declare `getBufferSubData` even though
the WebGL 2 binding exists, so `GLBackend.cpp` declares the entry point itself.

**Compressed textures upload through `glCompressedTexImage2D`, and the capability list is built once at context
creation.** `ProbeCompressedTextureFormats` answers `GetSupportedCompressedFormats()` with an empty list or with
`ASTC_4x4` / `BC7` / `BC3` / `BC1` / `ETC2_RGBA` / `ETC2_RGB` in upload preference order; the texture loader
transcodes a KTX2 container into the first entry that can hold its channels and falls back to RGBA8 when the list
is empty. Two things about the probe are not obvious:

- **Desktop GL promotes these formats to core, and a driver that has them that way does not repeat them in the
  extension list.** BPTC (BC7) is core from 4.2 and S3TC with its sRGB enums from 4.4, so the probe checks the
  context version (`GL_MAJOR_VERSION` / `GL_MINOR_VERSION`) before the strings. On a plain string probe an
  NVIDIA 4.3 driver reports neither `EXT_texture_compression_bptc` nor `EXT_texture_compression_s3tc_srgb` and
  the engine would find no BC format at all on a capable GPU.
- **The sRGB variant has to be there.** A BC texture sampled as sRGB but uploaded through the linear enum comes out
  washed out, so a driver with plain S3TC and no sRGB enums is treated as having no BC. ETC2 is core in GL ES 3.0
  and needs no string on Android; on the web every format has to be enabled with `EnableGlExtension` first, because
  listing an extension is not having it.

`TKOpenGL.h` defines the S3TC / BPTC / ASTC enums itself: glad's generated header stops at the core GL 4.x set and
emscripten's GLES3 headers stop at the ETC2 enums that ES 3.0 made core. `HasGlExtension` / `EnableGlExtension`
there are the shared probe, replacing the three per-platform copies the file used to carry.

### 5.3 Vulkan Backend (Vulkan/ directory)
- `VulkanBackend.h` (main implementation)
- `VulkanBindings.h` (binding marshalling)
- `VulkanBuffer.h`
- `VulkanContext.h` (instance, device, queues)
- `VulkanDescriptor.h` (descriptor sets)
- `VulkanPipelineCache.h`
- `VulkanResources.h`
- `VulkanShader.h` (SPIR-V)
- `VulkanSwapchain.h`

**Important note from the code**: Editor fills `vkInstanceExtensions` and `vkCreateSurface` callbacks — ToolKit stays SDL-free. Editor uses `SDL_Vulkan_GetInstanceExtensions` and `SDL_Vulkan_CreateSurface`.

### 5.4 RHI Constants (RHI.h)
Single header for cross-backend constants (`TextureSlotCount`, `MaxPointLightPerObject`, `MaxSpotLightPerObject`, `MultiChoiceVariant`, `VertexLayout`, `DrawType`, `BlendFunction`, `MsaaSampleCount`, `GraphicBitFields`, `ShadingMode`).

---

## 6. Resources

### 6.1 Resource (Resource.h)

Base class for every loadable asset. Inherits Object. Has lifecycle: `Load()` (CPU memory), `Init()` (GPU memory), `UnInit()`, `Reload()`, `Save(onlyIfDirty)`. Has `m_dirty`/`m_loaded`/`m_initiated` flags and `m_file`/`_missingFile` (the latter is set when a file is missing and a default is used, which keeps the original file path intact on save). Serialization reads through `GetSerializeFile()`, which prefers `_missingFile`, and `Save()` refuses to write at all while `_missingFile` is set: a resource running on an engine default can not overwrite that default with fallback content.

`SerializeRef` / `DeserializeRef` write/read a `<ResourceRef Type=... File=... />` node.

### 6.2 ResourceManager (ResourceManager.h)

`unordered_map<String, ResourcePtr> m_storage` keyed by file path. Template `Create<T>(file)` checks for file existence, falls back to `GetDefaultResource` if missing (logs warning). `Copy<T>(source)` for in-memory clones. `Remove(file)` returns the resource.

`GetResourceManager(ClassMeta*)` returns the right manager for a given class — there's one per resource type: `MeshManager`, `TextureManager`, `MaterialManager`, `ShaderManager`, `AnimationManager`, `SkeletonManager`, `AudioManager`, `SpriteSheetManager`, `SceneManager`, `PluginManager`.

### 6.3 Concrete resources

- **Mesh** (Mesh.h): `Vertex{pos, norm, tex, tan}` (tangent.w is bitangent sign), `Face{Vertex* v[3]}`, indices, AABB, optional skinning data. `Init` uploads to GPU via backend's `CreateMesh`.
- **Material** (Material.h): holds `VertexShader` + `FragmentShader` (`ShaderPtr`), references to textures, `RenderState`, `MaterialCacheItem::Data` (std140: colorAlpha, emissiveThreshold, metallicRoughness, textureFlags). Implements `ICacheable` (cached data uploaded via `GetCacheItem()`).

  A material file has two shapes and the reader picks by **shape, not version**:
  `<Material version><Object Cl="Material"><PB>..</PB><Material><renderState/></Material></Object></Material>`
  (everything written from v0.4.9 on; every parameter is a `PB` entry, textures as `<ResourceRef>`) and the
  pre v0.4.9 flat shape, where the material element itself carries `<diffuseTexture>` / `<shader>` children.
  `Material::DeSerializeImp` keys off the presence of the `<Object>` child and hands the wrapped shape to
  `DeSerializeImpWrapped`, which runs `Resource::DeSerializeImp` (the `<PB>`) before `ReadRenderStateXml`.
  Version is the wrong discriminator here: a `m_version == TKV049` check sent every v0.5.0 file into the
  flat reader, which met the `<Object>` element, warned `Unknown material param: Object` and dropped the
  whole param block -- a freshly imported material loaded with nothing but its id and name.
- **Shader** (Shader.h): supports `VertexShader`, `FragmentShader`, `IncludeShader`. Has `ShaderDefine` + `ShaderDefineArray` for variants. Master vs include shader concept: master defines the entry + variant defines; include has no entry. Each shader has `ShaderResourceArray m_resources` declaring texture/UBO bindings with `ViewType` (`Tex2D`, `Tex2DArray`, `TexCube`, `Tex3D`, `Tex3DUint`) - used by Vulkan to pick the right dummy texture for unbound slots, and by `Renderer::GetDefaultTexture` on GL. `Tex3DUint` (`viewType = "3duint"`, a `usampler3D`) gets a one texel `RGBA32UI` stand-in: WebGL 2 refuses a draw whose unsigned sampler unit holds a float or normalized texture.
- **Texture** (Texture.h), **CubeMap** (Texture.h subclass), **RenderTarget** (offscreen target), **Audio**, **Animation** (`Animation.h` + `AnimationControllerComponent`), **Skeleton** (`Skeleton.h` + `SkeletonComponent`), **SpriteSheet**, **Prefab**, **Plugin**.
- **ProbeVolume** (`ProbeVolume.h`): not an `Object`, a plain struct that is the bake's dense working set,
  because the bake lives in `Modules/LightProbeBake` and needs a regular grid to fill, denoise and
  cast its axis rays on. Holds a dense grid (`resolution`), the volume box (`transform`, `boxMin`,
  `boxMax`), the quality (L1 = 4 or L2 = 9 coefficients), the coefficients
  (`probeCount * coefficientCount * 3` floats, probe major) and a per probe validity mask. The
  coefficients are the irradiance divided by pi and already convolved with the clamped cosine, i.e.
  the same quantity `Hdri::m_diffuseEnvMap` holds, which is what lets the shader multiply albedo with
  either. `ProbeBake.exe` (`--selftest` for the analytic checks) runs the bake. It is also the
  diagnosis tool for a baked pool: `--inspect <pbs> --sample x,y,z,nx,ny,nz` prints the lookup at a
  point, the probes it read with their weights and the 4x4x4 base probes around its cell (coverage,
  value); `--pick x,y,z,dx,dy,dz` with
  `--root` and `--scene` casts a ray into the scene and, with `--inspect`, samples where it hits, so
  a patch on a wall is found without knowing its coordinates; `--refine <levels>` runs the varying
  density refinement (`ProbeRefine.h`; finer bricks at a third of the spacing per level, stored in
  the pool behind a two level indirection, `.pbs` version 4) after a bake, the component's
  `RefineLevels` does the same in the editor. The default placement, `RefinePlacement::Light`, takes the
  children `RefinePlacement::Feature` finds and spends a budget on them by the light: `lightCandidates`
  (4) times the budget is traced, the air a character stands in (0.5 / 1.2 / 1.8 above every upward face)
  is read at each level and compared with the finest one around, and the bricks that take away the most
  error each are kept, over the whole tree at once (`ChooseByLight`). Error counts by the contrast to the
  power `lightSeverity` (2, `--refine-severity`), so a narrow doorway where a coarse cell sees none of its
  probes and reads the street comes before a wide mild error. On Lucy's Battle scene at 12 MB it read 1.04
  percent of that air wrong where `Feature` read 1.55. Without a budget the two are the same.
  `Feature` places by feature size: before anything is traced the whole octree is built from the geometry,
  a child kept where its visible faces stand next to something thinner than the parent spacing - a
  solid (ray behind the face), a sheet (nothing or a front face behind a non ground face, a sheet laid
  on another surface within a child cell excepted), or a gap (ray in front) - over `minFeatureCells`
  child cells (`--refine-feature`, default 1, the quality knob). Its own budget is spent over the whole tree
  at once by the feature area a brick buys along a path down, not coarse level first. Open ground and
  big solid faces stay coarse. On Lucy's Battle map (9 m base, three levels to 0.33 m, graded at
  character height against a 0.5 m bake of the middle 300 x 300 m) it read 0.64 percent of the air
  wrong at 60 MB where `RefinePlacement::Geometry` read 1.38, and unbounded it matched Geometry's
  quality at 288 MB against 1430. `--refine-placement geometry` keeps every child brick geometry
  reaches into (Unity's APV), `error` only the children the level above reads wrong against a finer
  trace (tuned by `--refine-area`, `--refine-share`, `--refine-weight`). With a `--refine-reference`
  the grading also reads the air above upward faces (0.5 / 1.2 / 1.8, six axes) and reports the wrong
  share and mean |ln| error there, the measure that matters where the surfaces are lightmapped. The lookup reads
  one level per pixel with no blend between levels; `AddProbeBrickLevels` stitches them instead: where
  a finer brick meets a region a coarser level answers, its outer probe layer and border are rewritten
  with the coarser level's trilinear reading (L1 carried as DC times ratio), and a border with a brick
  of its own level behind it copies that brick's probe. The coarser reading weighs its taps by their
  26 direction visibility as the lookup does; a probe the bake dropped (inside or against geometry) is
  never rewritten, and a measured probe no coarser tap sees keeps its value, so the seam does not
  carry the lit side of a wall through it. ProbeBake reads the files on disk, not the project's
  resource pak. `--report-probes x,y,z,r` logs how every bake (lattice and level regions) decided the
  probes near a point: traced, filled and from where, or dropped; `--voxel-probes x,y,z,r --voxel-box
  ...` lists a written pool's probes there with their voxel. `--level-seams <pbs>` measures the step across
  level brick faces, and `--place x,y,z,cell` prints the placement
  verdict for one lattice position; `--hide <name>` leaves an entity (a
  marker cube placed to point at the problem) out of the bake scene.

  **`ProbeBrickPool` (`ProbeBrickPool.h`)** is the only probe representation the GPU sees, and the
  `.pbs` format it travels in. A brick is 8x8x8 probes and the pool stores it as a bordered
  10x10x10 RGBA16F slab: the border holds the neighbouring brick's real edge probe (the brick's own
  edge at the volume boundary), so the eight taps of a trilinear sample never leave one slab. rgb is
  the DC harmonic, alpha is 1.0 for a probe that carries a value (plus its zone id once uploaded, see Probe zones) and zero for one the lookup drops
  (`PackProbeAlpha`; older bakes wrote other positive numbers, which still read as covered). The indirection is a separate R32F 3D texture, one texel per brick
  cell, slot zero meaning "no brick". The bake packs a `ProbeBrickPool` from its dense grid and the
  runtime never builds the dense grid again; the `.pgi` reader and writer are retired.

  **Neighbour visibility (`.pbs` version 5).** A third 3D texture, `RGBA32UI`, laid out exactly like
  the pool (same grid, same slab texel): for each of a probe's 26 lattice neighbours, how far along the
  step to it the first surface stands, 4 bits each (`ProbeBrickPool::visibility`,
  `EncodeProbeVisibility`; 15 is open, 0..14 a hit at that fifteenth of the step). The bake casts the
  26 rays per surface probe from the position it was traced at, along the lattice steps
  (`BuildProbeVisibility` in `LightProbeBake.cpp`), walks past the face a contact probe rests on
  (`ProbePlacementParams::surfaceContact`) and past materials that pass light. The lookup tests the
  surface point itself (`ProbeVisibilityNormalBias` is 0: along the normal, a foot's sole or a hand on
  a wall moved through the surface it touches), projects its offset from each tap onto the cube of that probe's neighbours, blends the four steps around it as
  inverse distances - exact for a plane, which is why the set is 26 and not the 8 octant diagonals -
  and weighs the tap by whether the pixel lies in front of that distance (`ProbeVisibilityWeight`,
  0.1 cell ramp). A hidden tap keeps `ProbeVisibilityMinWeight` (1e-4), never zero, so a cell whose
  every probe is hidden reads plain trilinear again instead of the sky: there is no snap and no
  fallback, the two things that sank the wall snap this replaces. Graded against a 0.45 m bake of
  `bat-min` (2.7 m base, feature placement), the faces read wrong went from 19.6 to 11.0 percent at the
  base and from 4.28 to 2.21 percent with two levels, at the same 25.7 MB; one level with visibility
  (4.4 MB, 4.66 percent) reads about as well as two without. A level brick copies the words of the
  trace that verified it (`ReadProbeVolumeVisibility`). Version 3 and 4 files load with every
  direction open, the old lookup. `BakeRequest::neighbourVisibility` / `ProbeBake --visibility 0`
  bakes and reads without it, to compare.

  **Probe zones.** A `ProbeZone` entity (`ToolKit/Entities/ProbeZone.h`) is a box that keeps the probes
  inside it apart from the ones outside, for the corners the visibility can not resolve. Zones are not
  in the `.pbs`: `StampProbeZones` writes each covered probe's zone id plus one into the alpha of the
  uploaded copy of the pool (1 is outside), and `LightProbeVolumeComponent::EnsureShaderTextures`
  uploads it again when a zone moves, so no bake is needed. Every frame
  `RenderJobProcessor::AssignProbeZones` gives each probe lit, not lightmapped job a `ProbeZoneFilter`
  from the centre of its box (`Scene::GetProbeZoneFilter`; the smallest zone owns an overlap). It
  reaches the shader in the w channels of `probeRes`, `probeMin` and `probeMax`, and the lookup sums
  the taps of that zone only. A cell with no probe of the zone reads every tap, as without zones. An
  object that changes zone blends between the two over 300 ms; one that touches a zone and is as long
  as it (`IsTooLargeForProbeZones`) is not filtered. Jobs of different zones do not share an instanced
  draw. The editor creates one from Light -> Probe Zone and edits its box with the box edit tool.
  `ProbeZone::FitToSurroundings` fits the box to the room the node stands in: it casts 1024 rays from the
  node, lifted off the surface it stands on, drops the hits far beyond the average that lie past a gap in
  depth (a street through a door), turns the node about the up axis to the walls' heading and puts each
  face on the wall that fills most of the view that way.
  P in a viewport adds a zone at the 3D cursor and fits it. The fit itself is `FitBoxToSurroundings`
  (`ToolKit/Source/BoxFit.h`). C fits the selected box whichever tool is on, for everything the box edit
  tool edits (volumes, zones, AABB overrides, meshes). X turns the box edit tool on, and once it is on
  switches see through walls for the selected boxes over the scene (`Editor::XRayBoxPass`, `Editor/Render/Pass/`).

  **The directional term (L1).** The pool carries band one as well (`.pbs` version 3), in a second 3D
  texture: RGBA8, three slabs per slotted brick, one per colour channel, packed in their own cube
  rounded grid (`ProbeBrickPool::l1Grid`). A texel holds that channel's L1 vector divided by its DC
  term and by `ProbeL1RatioMax` (2/sqrt 3, the largest ratio light that is never negative can have),
  as `128 + 127 s`, so zero is exact. With that scale the shader evaluates `E / pi = DC * (1 + 2 s.n)`
  per channel against the normal mapped world normal, folded into each tap as it is read, so the
  blend weights evaluated values; the sum is clamped at zero. Without it a probe
  touching a surface - and the surface contact rule keeps many of them - averages a sphere half of
  which is the surface itself, so the middle of a face read darker than its edges (Lucy's pillars:
  0.093 in the middle of a face against 0.119 in open air 0.4 m out; with L1 0.119). It is one
  sampler rather than three, at slot 16: every unit up to 15 is taken by the default program
  (slots 2 and 3 by the skinning samplers of the vertex stage), and GL ES 3.0 / WebGL 2 bound only the
  sampler count of a fragment shader to 16, not the unit numbers (the combined range is 32). At slot 2
  it shared a unit with `s_blendWeights`, a sampler2D, and WebGL refused every draw of the program. A texel costs 8 + 12 bytes, 2.5x the DC only pool.
  The renderer always applies the term in full (`probeParams.w` = 1); the `DirectionalStrength`
  parameter that scaled it is retired and dropped on load. `ProbeBake --directional 0` still reads
  the old DC only lookup, there to compare.

  **Spacing and budget.** `ProbeSpacing` is kept exactly as
  typed: `ProbeLatticeFor` gives each axis as many probes as cover the box at that spacing, rounded up
  to whole 8 probe bricks, and the bake grid grows around the box's centre to `resolution *
  spacing` (logged) - the grid grows, the spacing never shrinks to fit it. The lattice is world aligned and covers the
  world bounds of the drawn box (`ComputeWorldSize`), so its cells stay cubes when the node is turned or
  scaled. `Size` itself stays the box
  the author drew: the editor passes it as `BakeRequest::focusMin` / `focusMax` (ProbeBake: the
  `--box` before growing), and probes more than a cell outside it are neither traced nor slotted, and no
  refinement brick is kept there. At 27 m spacing a brick is 216 m, and writing the grown box back
  into `Size` spread probes over the land around a city and grew the next bake from there. There is no per axis cap any more; a
  grid is bounded by `MaxBakeProbes` (2^24, what the bake can hold densely, about 100 bytes a probe)
  and refused over it with the spacing that would fit.

  Every probe in the drawn box is traced, open air included: the dynamic objects that read the probes
  move through it. (A `ProbeTraceDistance` used to skip the probes far from every surface and copy a
  neighbour into them.) A probe the placement drops is filled from its nearest traced neighbour it can
  see. The validity mask is the record of what was traced - a filled probe keeps a zero in it.

  The `inBox` mask marks the probes in the drawn box, a cell around it included, before anything is
  traced; a brick with none of them earns no pool slot. Because the set is known up front,
  `MemoryBudget` (MB, entity and component; `--budget` on the CLI) is checked against exactly the
  pool the bake will write, and a bake over it is refused in about a second with the megabytes it
  needs, instead of after the trace. It bounds the whole pool, refinement levels included: the
  levels get what the base left (`ProbeBrickPoolBricksWithin` turns the rest into a brick count for
  `ProbeRefineParams::maxAddedBricks`), keep the octants that read the most surface wrong (error
  placement) or hold the most surface (geometry placement) first, and
  stop at the level that fills it (feature placement instead picks over all levels at once, see above); a base that fills the budget alone bakes with no level. The editor's point view reads the same pool back, so
  the points that appear are the ones a slotted brick actually holds. `VisualizeProbeStatus` colours
  them by what the bake did with each probe instead (`ProbeBakeStatus`): traced green, traced at a
  pushed position cyan, filled blue, blended with the coarser level purple; and the ones the shader
  drops, against a surface orange, inside geometry red, walled off from the traced probes yellow. The
  status sits in 4 bits of the visibility words no direction uses, so it costs no memory, no file
  size and no shader work, and the `.pbs` version did not change; a bake from before it shows only
  light grey (has a value) and dark red (dropped). The next 18 bits hold how far a pushed probe was
  moved (`GetProbePushOffset`, six bits an axis, in cells of its level): the point view draws it where
  it was measured, with a line to its lattice position, which is still where the shader reads it. A
  bake from before that shows its pushed probes on the lattice. The key is drawn in the viewport's lower left
  corner, right of the density key when both views are on (`EditorViewport::DrawProbeLegends`). Zero traces every probe.

  **`VisualizeProbeDensity`** (editor half of the volume, next to the other Visualize rows) paints the
  viewport by the lattice level `ProbeIrradiance` read for each pixel instead of lighting it: blue
  the base spacing, then green, yellow and red for levels 1 to 3, each a third of the spacing before
  it, and grey where the volume gives the pixel no GI (outside the box, no brick, nothing covered).
  It shows where the refinement made the lattice dense. While it is on the viewport draws a key in its
  lower left corner (`EditorViewport::DrawProbeLegends`): each level's colour and spacing, read
  from the first volume showing its density (`EditorRenderer::ProbeDensityBaseSpacing` /
  `ProbeDensityLevels`). The view applies to the whole viewport while
  any volume has it on. It is its own shader variant (`ProbeGIDensity`, declared in
  `probeGI.shader`): the default variant has no trace of it, so it costs nothing while off, and the
  editor sets `Renderer::m_probeGIDensity` for its own viewport frames only and clears it after. It
  replaced `VisualiseGIPath`, which coloured the exits of the wall snap and the cell and ring
  fallbacks; those are gone (see the normal offset below).

  The cells are laid out without looking at the geometry, so a probe can land inside a wall, and light
  measured there is light the wall never receives - which the trilinear filter then spreads over the
  whole cell. That is the wall leak. The bake places the probes by a voxel grid of the scene, below.
  (A ray test per probe used to do it, `ProbeValidity.h` with relocation and a GPU batch of it; it
  passed a probe in the middle of a rock, which sees open space all around, and it is gone, with
  `ProbeBake --placement` / `--place` and the editor's `VoxelPlacement`, which an old scene drops on
  load.)

  A probe with no position light can be measured at is not traced, the blocked mask records it as
  walled off, and the pool writes it uncovered; the shader then drops it and renormalises onto the
  probes around it that do hold a value (probeGI.shader), so the cell reads as absent rather than as
  black. Nothing is invented for it: an average of its neighbours would have to come from one side of
  the wall or the other, and that is the leak the placement removes.

  **Voxel placement** (`ProbeVoxels.h`, `BakeRequest::placement`, `ProbePlacementParams`) is a grid
  built once per bake. `ProbeVoxelGrid` marks every voxel a triangle touches
  (conservative separating axis test, materials that pass light left out) and floods the empty
  voxels from the grid's top layer, which is raised over the geometry in the box's footprint. A second
  fill starts from every point and spot light and from the side every emissive face looks at
  (`FloodFromLights`, emission over 1e-3; `m_litSeeds` counts the lights that opened space the sky
  does not reach), so a closed room with a light in it is open. A start must stand in air: none of
  six axis rays from it may meet the back of a face, so a sign flush on a wall or a glowing block on
  the ground does not open the solid behind it, and a block whose faces glow outwards, a building
  with lit windows, stays solid inside. Empty space neither fill reaches is Interior - inside a
  closed mesh, a thick wall, the ground, a closed room with no light. The grid
  is sparse: blocks of 8x8x8 voxels, where a block no triangle touches is one table entry (all Open or
  all Interior) and only a block with a surface keeps two bits a voxel; the fill walks blocks and
  spreads inside them with bit operations. `voxelSize` 0.1 m, grown only when the grid would take
  more than `maxBytes` (1 GB): Lucy's 216 m Battle box at 0.1 m is 4.4 billion voxels in 56 MB, built
  in 0.6 s. A fill that reaches under a tenth of the empty space, lights included, is taken as a
  closed sky and makes every empty voxel open. A probe whose lattice position falls in a Surface or an
  Interior voxel is measured from the nearest Open voxel on its own side, at most half a cell and
  0.5 m away (`ProbeVoxelGrid::FindPush`, `voxelPush`, `voxelPushMax`), so the voxel edge is also the
  margin a probe keeps from a mesh. Its own side is the voxel it sees; a probe inside geometry sees
  none and is pushed only when the open voxels around it hang together, as over a floor or a stair,
  never out of a wall with air on both sides. A probe with nowhere to go is dropped. The value stays at
  the lattice position, so a pushed probe's visibility is walked from there
  (`BuildPushedProbeVisibility`). Without the push a cell whose eight probes were all in or beside a
  stair read the sky. The base
  bake's grid is handed to every refinement region (`BakeRequest::voxels`, `BakeResult::voxels`). A
  region whose cell spans fewer than `voxelsPerCell` (3) of its voxels builds a finer grid over its own
  box (`ProbeVoxelGrid::BuildRegion`), since a push of half a cell finds nothing among voxels as wide as
  the cell. That grid is filled from the space the base grid holds open and kept out of what it holds
  interior. The voxel view still shows the base grid.
  `ProbeBake --voxel-size --voxel-push --voxels-per-cell` tunes it. The editor volume has `PlacementVoxelSize`, a
  Voxelize button and a voxel view (`VisualizeVoxels` grey surface skin, `VisualizeVoxelInterior`
  red interior skin; `EditorRenderer::GatherProbeVoxels`, which makes a block's voxels when it is first drawn, `probeVoxelVisVert.shader`).

  A brick earns a pool slot only when a probe the bake measured lies in its slab, its one probe
  border included (`BrickNeedsSlot` in `ProbeBrickPool.cpp`): a brick whose probes are all in a
  wall, a closed mesh or the ground weighs zero in the shader with a slot or without one, and the
  border keeps the slot of a brick whose face reads the measured probes next to it. The refinement
  leaves out a level octant whose slab holds no valued probe the same way
  (`ProbeRefineLevel::emptyDropped`), before it counts against the budget.

  The bake used to dim a probe by how much of its surroundings its rays left against its six
  neighbours (`BakeVisibility`); it is gone. A probe in a corner whose rays all stop within a
  cell read exactly zero, which split a lit wall into dark and bright patches, and the L1 term now
  carries the near surface correction it approximated. A scene saved with the parameter drops it on
  load (`DropRetiredProbeVolumeParams`) rather than keeping it as custom data.

  The runtime half is a fixed normal offset (`ProbeNormalOffset`), now 0: it used to move the lookup
  half a cell of the level that covers the surface along the geometric normal, so the trilinear
  footprint sat on the surface's side, but a face looking at a thin wall from closer than a cell then
  read only the probes behind that wall and showed one flat, bright patch. Unshifted, such a face
  blends both sides into a gradient; the neighbour visibility above is what now keeps the probes
  behind the wall out of it. It is a constant rather than a parameter because the refinement samples the
  pool through the same lookup (`SampleProbeBrickPoolCPU`) to decide where the lattice has to be
  finer, and the two must agree. The old `NormalOffset` parameter is not read; an old scene keeps it
  as custom data.

  Filling is for the shader, not for the view. It interpolates the grid trilinearly and has no
  notion of a probe being valid, so a skipped probe left at zero would pull every surface that
  shares its cell halfway to black. But a copy must only travel where the light could: one ray to
  the very neighbour the fill would take decides it, and when geometry stands between them the
  probe is recorded as blocked and stays zero. Without that check a probe in the four centimetre
  gap between two wall boxes took the sky-lit air from the far side of a face, and a re-bake of a
  closed box lit 134 of those across walls - measured on `closedbox.scene`, and the reason its
  interior read 0.0001 instead of 0.

  The denoise runs over the traced probes only, on both sides of the average. It used to relax the
  whole grid, filled copies included, and it was those copies that carried light around the outside
  of a wall into the inside: the same closed box measured 438 lit probes with eight passes and 56
  once the copies were out of the mean, and its interior went from 0.0001 to exactly zero. A probe
  that was never traced holds no measurement of its own, so it has no business in a mean either.

  A neighbour also has to be visible before it is averaged in (`BuildNeighbourVisibility`: six bits
  per probe, one ray per direction, cast once and shared by every pass). Excluding the filled copies
  was only half of it - the grid knows nothing about geometry and a cell can straddle a surface, so
  any face with no thickness, or a wall thinner than a cell, let the lit side blur into the dark
  side. On `lightroom` at 30x17x34 with six passes, 6477 of the 7365 probes that had traced to
  exactly zero came back non zero without the ray test and 532 with it; those 532 have a neighbour
  in the same open space, so the blur is doing its job. `closedbox` reads 0.000000 across its
  interior with eight passes either way.

  The sparsity is in the file and in the VRAM. The bake packs its dense grid into `ProbeBrickPool`
  and a brick with no traced probe (and none dropped against geometry) gets no slot: its indirection
  entry stays zero. A cell that straddles its face into a slotted brick reads that slab through its
  border; only a pixel with no slotted brick at any corner of its cell falls back to the sky. The bricks that do get a slot pay 36 bytes per texel for a bordered
  10x10x10 slab (8 for the DC pool, 12 for the L1 texture, 16 for the visibility), i.e. about 70 bytes
  per probe, and an
  empty brick is free, which is what keeps a volume affordable: most of a box is air. The
  border still carries the untraced neighbour's filled value, so dropping an air brick opens no seam;
  it only stops paying for light nothing samples. The running time cost is comparable: eight
  `texelFetch` taps and one indirection read instead of roughly eight filtered `texture()` calls, with
  less bandwidth. A file from an older layout is refused with a message rather than migrated: the bake
  is the migration.

  Each material's albedo and emissive come from its maps when it carries them -- the mean of the
  texture, linearized, because a probe only sees the radiance a surface carries per unit area -- and
  from `Color` / `EmissiveColor` otherwise, which is the same either/or `defaultFragment.shader` does.
  Reading the colours alone traced a city with no light in it: a night scene keeps its window glow in
  an emissive map next to a black `EmissiveColor`, and a textured wall keeps a white `Color` next to
  a dark map. The mean is decoded from the map's file (KTX2 through `Ktx2DecodeRgba8`, anything else
  through stb), never from the `Texture` object: `Texture::Init` drops the CPU pixels after upload and
  a block compressed KTX2 never had any. A map that is assigned but unreadable is reported by name.

  A blended material (`Material::IsTranslucent`: glass, water, an additive glow) does not block a
  path in the tracer - the ray carries on from the hit point and the surface still emits - and the
  `TriangleBvh::Occluded` test walks past it through `BakeScene::materialsPassingLight`, so a glass facade
  stops being a wall. Transmittance is not modelled: a blended surface passes light whole.

  The runtime half is `LightProbeVolumeComponent` (`ToolKit/Components/`), which loads the `.pbs`
  brick pool, uploads three 3D textures and registers itself in `Scene::m_probeVolumeCache`.
  `RenderJobProcessor::AssignEnvironment` gives each job the smallest baked volume containing it, the
  job carries it as `RenderJob::ProbeVolume`, and `Renderer::FeedUniforms` binds the pool, the L1
  texture and the indirection at slots 6, 2 and 15 and fills the `probe*` block of the `PerDrawData` UBO. The pool is
  uploaded first, then the indirection: a frame that reads the table must already see the bricks it
  names. `probeGI.shader` evaluates the DC and L1 terms and `IBLPBR` (`ibl.shader`) reports the sky's diffuse
  through an out parameter, which `defaultFragment.shader` swaps for the probe where the volume is
  active; the specular term keeps coming from the sky and the local volume cubemaps.

  Coverage rides in the pool alpha instead of a fourth array layer. Alpha is zero where the bake
  left a probe without a value, so the shader drops that tap; the surviving taps are renormalised by
  the sum of their weights, which is the same as dropping the empty probes and dividing by the weight
  that is left. Unreal's volumetric lightmap and Unity's adaptive probe
  volumes do the same, and it is what lets the bake leave a walled-off probe at zero instead of
  copying a value through a wall. When nothing is left - an **empty brick** (slot zero) or a sample
  whose eight taps are all uncovered - the weight goes to zero with the value, so the pixel keeps the
  sky the bake was made against.

  The sampler is nearest and the trilinear weights are computed by hand from eight `texelFetch` taps.
  A hardware filter could not drop an uncovered tap and renormalise the rest. The slab is chosen by the probe nearest the sample, so a two
  tap block that straddles a brick face stays in one slab: the tap across the face is that slab's
  border texel, which already holds the neighbour's real edge probe. The taps are clamped at the
  volume boundary, and the edge fade is measured from the unshifted position in cells of each axis.

  The lookup is one path: find the level that covers the surface, move `ProbeNormalOffset` of its
  cell along the geometric normal (0 today), find the level again where the shift lands, and blend the
  eight covered corners. The level is found twice because the shift is in cells of that level and
  can leave the brick the surface is in. There is no branch beyond that and no fallback: a sample
  with no covered corner reads the sky.

  The probe volume is the coarse diffuse term. Detail below the lattice spacing - an inner corner, a
  wall thinner than a cell, a contact - is the lightmap's job, and the bake answers a leak the lookup
  still makes by refining the lattice there (`ProbeRefine.h`), not by teaching the shader about the
  geometry. The shader used to: a per tap side test against the geometric normal, wall positions cast
  along the lattice lines (`BuildProbeWalls`) and packed into the pool alpha, a per axis snap of the
  trilinear fraction to the probe on the pixel's side of a wall, and a cell and a 4x4x4 ring fallback
  for a pixel whose taps the snap had all dropped. Each fixed one case and opened another - flat
  one tone bands where a snap stopped the blend, and dashed bright lines along inner corners where a
  pixel on the wall itself was sent to the probes behind the other wall - and the whole was removed in
  favour of the normal offset and the refinement. Older `.pbs` files still load: their alpha's sign
  is the coverage, and the wall bits are ignored.

  `MemoryBudget` replaced `ProbeCapacity`, which checked the 3D texture side a grid would need as if
  every brick were kept. With the per axis cap of 256 probes that side was at most 320 texels, under
  every preset, so the check never fired and the parameter did nothing. A grid over `MaxBakeProbes`
  is **refused**, not scaled down: `ProbeGridAdvice` names the `ProbeSpacing` that would fit, found by
  bisecting the same lattice function the bake uses, so the number it prints is the number that
  works. The load-time device limit check stays as the backstop for a pool wider than the device's
  texture side.

  **The authoring half.** A `LightProbe` entity (`ToolKit/Entities/LightProbe.h`) owns a volume the
  way a primitive owns its mesh: it creates the component through the object factory, so an editor
  build gets `EditorLightProbeVolumeComponent` (where the bake runner lives) instead of the engine
  type, mirrors the component's parameters into its own `Light Probe` group and hides the
  component's group with `ParameterBlock::ExposeByCategory`, so the inspector shows one block. The
  mirror pushes entity -> component on edit and is refreshed from the component once per frame,
  because the box edit tool writes `Size` straight onto the component. `FitToScene` sets the box to
  the scene bounds with the same padding `ProbeBake` applies when it is given none, in the node's
  local space.

  The bake itself is editor side: `EditorLightProbeVolumeComponent` runs `LightProbeBake::Bake` on a
  thread of its own with a progress callback and a cancel token, writes the `.pbs` and reloads it.
  The reload goes through `ApplyBakeFile`, which writes the path with the `BakeFile` callback's
  path guard suppressed and then loads and uploads once: the guard exists so an entity mirroring its
  parameters cannot re-read a multi million probe bake on every slider tick, but a re-bake writes a
  new file at the same path, and letting the guard see it kept the previous pool on screen until the
  scene was reopened. The per frame tick that joins that thread comes from
  `LightProbeVolumeComponent::Update`, which `Scene::Update` calls next to the `Init` it already ran
  - deliberately not from the main thread task queue, because a poll that re-schedules itself from
  inside a task extends the frame's task loop. The buttons reach the runner through `RequestBake` /
  `RequestCancelBake` / `IsBaking` / `GetBakeProgress` / `GetBakeStatus`, virtuals the engine base
  leaves empty, so `ToolKit` never links the baker and a game answers "not baked" without it.
  `BoxEditMod` hands the box the same handles an environment volume gets and `EditorRenderer` draws
  it; the console has `BakeLightProbe [<entity>]` for a headless trigger.

  **The sample point visual.** `VisualizeProbe` on `EditorLightProbeVolumeComponent` draws the
  volume's grid in the viewport, through `Editor::LightProbeVisualPass` (`Editor/Render/Pass/`). The
  flag is stored on the editor half - nothing in the renderer or the bake reads it, and a shipped
  game has no viewport to draw it in - and `EntityView` draws that one variant inside the entity's
  `Light Probe` block, lifting `m_exposed` for the call because `ExposeByCategory` hid the whole
  volume group behind the entity's mirror. So the row reads like any other value of the probe while
  the storage stays off the engine types. The pass draws every point
  as one instanced sphere - one mesh and one material for the whole grid, so sixteen by eight by
  sixteen points cost a draw call - with the position, the radius and the colour fetched per
  instance from a table the pass uploads. The colour is the DC term of the probe's spherical
  harmonics, the ambient light arriving there, drawn unlit; a volume with no bake shows the grid it
  would bake in neutral grey. The forward pass could not carry this: its batching needs identical
  materials (so no per-point colour) and it excludes shader materials outright.

  The sky a miss sees is either the `GradientSky` parameters, evaluated analytically, or an
  equirectangular HDRI resampled on the CPU into the snapshot (`BakeScene::BuildBakeScene`).
  The image is read from the file the sky names, not from the `Hdri` resource, whose pixels are a
  GPU cubemap by then; it goes through the same `1 - exp(-c)` curve
  `Renderer::GenerateCubemapFrom2DTexture` applies with an exposure of one and the same sky node
  orientation, so the baked ambient lands in the range the forward pass lights the frame with.
  The width is capped (`MaxSkyHdriWidth`) because a probe stores irradiance, not sky detail.

  **Reflection probes.** `ReflectionProbe` (`ToolKit/Entities/ReflectionProbe.h`) is the authoring
  entity for a local volume that supplies reflections only: it always owns an `EnvironmentComponent`,
  mirrors its parameters and hides the component's group the way `LightProbe` does, and starts with a
  fileless (dynamic) Hdri so the component captures the room on init. It exposes `Capture` and
  `CenterToArea`. The mirror pushes only the value that changed - every write fires the component's
  change events, and `Size` / `PositionOffset` are the two that mark its spatial caches dirty, which
  is the editor's cue to capture again - so a probe captures in exactly the cases a plain environment
  component does: a changed volume, the first init, or the `Capture` button. A capture builds the
  pre-filtered specular chain only (`Hdri::GenerateSpecularEnvCache`): the forward shader samples a
  local volume's specular cubemap and never its irradiance one, so the diffuse convolution the old
  `GenerateIrradianceCaches` did was work whose result nothing read. `EditorEnvironmentComponent`
  mirrors a capture's new Hdri and a box edit's volume back into the entity, because those reach the
  component without passing through it. The cube is captured at the probe's node origin, which is
  also the point `ibl.shader` projects its parallax corrected reflections from: the shader
  normalizes the box intersection as a direction from the local origin, so `PositionOffset` moves
  the box around that point and not the point itself. Selecting a probe draws an editor-only chrome
  ball on the same origin through `reflectionPreviewFrag.shader`, which samples the probe's own
  prefiltered cubemap at mip zero and adds no direct light, ambient, emissive or Fresnel: the
  preview shows the capture, not the room's lighting. The ball is cached on `EditorRenderer` and
  never enters the scene, so a game never draws it, and the probe entities carry their own
  billboards (`Icons/light_probe.png`, `Icons/reflection_probe.png`). The material manager exposes a
  plain `chrome.material` (white, metallic one, roughness zero) for levels.

  A texture's pixels arrive one of three ways: `m_image` holds 8 bit RGBA for the ordinary stb path,
  `m_imagef` holds float data for HDRI, and `m_compressedLevels` + `m_compressedFormat` hold GPU ready
  block data for a KTX2 container. `Texture::Load` reads the file as bytes
  (`FileManager::ReadFileBuffer`, which serves the pak and the disk the same way) and sniffs the KTX2
  identifier: a container is transcoded through `Ktx2Texture.h` into whatever
  `IGraphicsBackend::GetSupportedCompressedFormats()` offers, and into plain RGBA8 when the backend
  offers nothing (the null backend of the tools, and Vulkan until it grows a compressed upload path).
  `Texture::Init` uploads the levels with `glCompressedTexImage2D` and skips `GenerateMipmaps`,
  because the encoder already wrote the chain. sRGB is a property of the use, not of the file: the GL
  internal format comes from `TextureSettings::InternalFormat`, so the same blocks upload as
  `GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM` for an albedo and `GL_COMPRESSED_RGBA_BPTC_UNORM` for a
  normal or metallic-roughness map after `Material::MakeSureItsDataTexture` flips it to linear.

  A third target shape is **`Target3D`**. `TextureSettings::Depth` carries the slice count,
  `Texture::GetGpuDataSize` and the VRAM accounting multiply by it, GL creates a `GL_TEXTURE_3D` and
  uploads the volume in one `glTexSubImage3D`, Vulkan allocates a `VK_IMAGE_TYPE_3D` image with a 3D
  view and copies the volume in one region, and a shader declares the sampler as
  `viewType = "3d"` so an unbound slot falls back to the 3D dummy. The probe pool, its L1 texture,
  its indirection and its visibility texture are the users, and the sampler is nearest there because
  they hold packed indices and bits, not filtered colour. The visibility texture is the one integer
  format in the engine: `GraphicTypes::FormatRGBA32UI` with `FormatRGBAInteger` / `TypeUnsignedInt`
  for the upload (appended at the end of the enum, since the GL backend maps it through a table
  indexed by value), read through a `usampler3D` with `texelFetch`, which GL ES 3.0 and WebGL 2 have.

  The other direction, writing a container, is `TextureCompression.h`: Import and the pack step encode
  through it. It compiles on desktop only - Web and Android link `TextureCompressionStub.cpp` instead,
  because the encoder is an authoring feature that would only bloat a game payload, and the stub keeps
  the callers free of preprocessor guards. One image encodes deterministically (single threaded inside
  a texture), so the same source produces the same bytes from either tool, and `CompressFiles` gets its
  speed by encoding several textures at once. The encode path flips the rows into the same bottom-up
  order the stb path produces, which is what `glTexImage2D` expects of the first row it is handed.

### 6.3.1 Animation playback

An `Animation` (`.anim`) holds named `KeyArray` tracks, a `Key` being `{frame, position, rotation,
scale, interp}`. One track belongs to one animated node and is named after it, which is what the
importer writes (assimp node name) and what the dope sheet authors.

`Key::m_interp` (`KeyInterp`: `Stepped` / `Linear` / `Smooth` / `Flat`, default `Linear`) states how
the key takes part in the interpolation of the segments around it. A segment is shaped by **both** of
its endpoints and the hard modes win: `Stepped` beats `Linear`, `Linear` beats the cubic modes, and
two cubic endpoints use a Hermite whose tangents come from the neighbouring keys (`Smooth`), or are
pinned to zero (`Flat`, a settle or a soft start / stop). The math lives in `KeyInterpolation.h`,
free of engine types, so it can be compiled and asserted on its own.

`Animation::SampleTrack(keys, time, pos, rot, scale)` is the single sampling path of a node track:
the runtime pose, root motion and the editor's dope sheet preview all call it, so the preview and
playback cannot drift.

**Rotation is four component curves**, the way Blender interpolates a quaternion property: a cubic
segment runs `x` / `y` / `z` / `w` as four Hermites and normalises the result, and `Stepped` / `Linear`
stay a hold and a plain `slerp`. Position and scale keep the local auto tangent of `AutoTangent`; the
rotation components use the same one, clamped and flattened per component. Slerp with an eased
parameter was what the engine did before, and it cannot be fixed by tuning: slerp keeps the angular
*speed* continuous at a key but not its *direction*, because the segment before a key and the one after
it are different geodesics, so the rotation axis jumps where they meet. On
`PerformanceDemo/Resources/Meshes/roller.anim` (five Camera keys, all `Smooth`) that jump was 84 to 120
degrees per key, 100 to 450 rad/s^2 of jerk - the hard hit a fly through showed between keys. Four
component curves are C1 across a key, so the whole angular velocity vector stays continuous: the same
keys measure 3 to 15 degrees of axis turn and about 7 to 12 rad/s^2. A two key track keeps the plain
slerp, since there is no key between two segments and nothing to smooth.

The cost of a sample is unchanged - a handful of dot products, no allocation, nothing solved over the
track - which is deliberate. Blender's own formulation also solves the tangents of the whole track with
a tridiagonal system for continuous acceleration; that alignment lives on the
`feature/blender-like-key-interpolation` branch and was not merged, because the per segment cost of the
solve is not worth it when the rotation fix is what removes the visible hit.

Key modes are node track only. The skeleton path (`Animation::GetPose(SkeletonComponentPtr)`) and the
animation data texture that feeds GPU skinning are still straight two key interpolation, so a mode is
ignored there.

The key array is serialized as a raw struct dump, so `DeSerializeImp` derives the record size from the
block itself (a file written before `Key::m_interp` holds 44 bytes per key, this build 48) and copies
only the bytes the file holds: the members a newer build appended keep their defaults. `Key` members
are therefore only ever appended, never reordered -- a `static_assert` in `Animation.cpp` guards the
legacy prefix. The record is assembled field by field into a zeroed buffer on write: the one byte
interpolation mode leaves padding in `Key`, and dumping the struct as it lies in memory would put
whatever the allocator left in that padding into the file and make the same clip serialize differently
between runs.

A clip also carries **parameter tracks** (`ParamKeyArrayMap m_paramKeys`), for the `ParameterVariant`s
of an entity, a component or a material slot. They are a separate track space because a parameter is
not a transform: a light color, a material alpha or a visibility flag would otherwise only change in
the sheet's own readout. Track ids are `"<entity>.<param>"`, `"<entity>.<componentClass>.<param>"` or
`"<entity>.MaterialComponent.<index>.<param>"`, `Animation::ResolveParamTrack` resolves one against an
entity and `ApplyParamTracks` writes the sampled value through the variant, so the parameter's change
callbacks run. Only parameters a `UIHint` marks `animatable` are keyable, and the variant type decides
whether a curve interpolates (float, vec2, vec3, vec4) or steps (everything else). 9.7 covers the
sheet side of it, 16 lists the parameters that are still waiting to be marked animatable.

Reaching an entity at runtime needs an `AnimControllerComponent` on it: the component keeps a
signal -> `AnimRecord` map (one record = one entity + one clip + `ApplyRootMotion` + `m_loop`), and
`Play` hands the record to `AnimationPlayer`, which `Main::Frame` updates every frame. The component is
per entity: several entities playing the same clip carry one component and one record each, they
are not driven from a single place. Both per record flags are editable in the component's inspector,
as the `Root` and `Loop` columns of the record table: `Loop` wraps the record's time at the end of the
clip, while a record that does not loop holds its last frame (the curve of a one shot therefore ends
flat, which is what an animator expects from a walk-end clip). Both are saved with the scene
(`ParameterBlock` writes `ApplyRootMotion` and `Loop` per record; a scene written before `Loop` existed
reads back as one shot).

`AnimationPlayer::Update` then fills two kinds of target:

- **Skinned mesh** with a `SkeletonComponent`: `skComp->m_animData` (key frame indices, current and
  blend animation) feeds the animation data texture, which the shader uses to skin the mesh on the
  GPU. Blending of two clips happens there as well.
- **Any other entity**: `ntt->SetPose(record->m_animation, record->m_currentTime)` poses the entity
  node from its own track, and the parameter tracks of the clip are applied for the record's entity
  next to it (`ApplyParamTracks`). `Entity::SetPose` routes skinned entities to the skeleton path and
  plain entities to `Animation::GetPose(Node*, time, keyName)`, which resolves the track **by name**
  and falls back to the first track for clips that carry a single curve. Records that request root
  motion are skipped in this branch: they stay under `ApplyRootMotion`, which accumulates deltas on
  the node (from the track named in `Animation::m_rootKey`) instead of setting it. Node tracks are
  not pose blended -- during a fade the incoming record owns the node from the first frame, the
  fading one is skipped (see below).

While a fade runs, both records of the pair keep advancing their own times -- the outgoing clip
stays where it was when the fade started, which is what makes a transition pick the pose up instead
of restarting it -- but only the record that owns the pose writes it: `Update` skips every record
that another record is blending from. A replayed clip keeps its slot in the player's record array,
so without that skip a round trip (`A` -> `B` -> `A`) let the fading record overwrite the incoming
pose and dropped the blend until the countdown ended. The factor is eased, so a fade neither starts
nor ends with a visible step, and the two clips of a fade do not have to animate the same tracks:
the animation data texture is indexed by skeleton bone, and a bone a clip has no track for reads
back as its bind pose.

A clip does not have to animate every bone of its skeleton. `DynamicBoneMap::DynamicBone` captures
the bone's local bind translation / rotation / scale while the map is built, and
`AnimationPlayer::CreateAnimationDataTexture` writes that bind transform for a bone the clip has no
track for. Resetting such a bone to origin (the old behaviour) collapses every mesh part weighted to
it, which surfaces as detached hands, boots or facial parts on rigs whose clips animate a subset of
the skeleton. The local bind pose has to be captured at load time, not derived from
`StaticBone::m_inverseWorldMatrix`: that matrix does not carry the mesh-to-skeleton conversion, so
the inverse of it is not the bone's T-pose world transform. The texture buffer is sized for the
clip's longest track and zeroed, and a track that ends earlier than that holds its last key, so no
row of the texture is left to whatever the allocator had in the buffer.

Two entities that share a name (prefab instances) resolve to the same track by name.

`Animation::SetKey(trackName, frame, key)` is the one entry point that inserts, replaces or removes
a key, so a track stays ascending by frame, which both `GetNearestKeys` and the anim data texture
path assume.

### 6.3.2 Lightmaps

Baked indirect light per texel for static meshes, next to the probe volume rather than instead of
it: a lightmapped surface replaces the probe lookup (`probeWeight` 1), everything else keeps reading
the probes. Only indirect light, sky and emissive are baked, in the probe unit (E / pi, the mean of
cosine weighted radiance); direct lights and their shadows stay realtime, so moving a light does not
need a rebake to look right, only to bounce right.

`ForwardRenderPass` draws each job with the forward shader variant of its indirect source
(`IndirectLight` in `defaultFragment.shader`: 0 none, 1 lightmap, 2 probe volume, picked from
`RenderJob::Lightmap` / `ProbeVolume` in `ProgramFor`). The two lookups are the register peak of the
shader (96 VGPR with them, 64 without on a Radeon 660M), so a job that reads neither, or reads the
lightmap, does not carry the probe code. Every other user of the shader keeps the default `3`, which
decides at run time from the per draw block as before. An instanced run never mixes sources
(`CanShareDraw` keeps probe volumes apart and never batches a lightmapped job). `probeGI.shader` keeps
the normal offset's second lookup behind `PROBE_NORMAL_SHIFT` (0): with the offset at zero it read the
point the first lookup had already read. The same programs compile the occlusion lookup out (`SSAO 0` in
`AO.shader`) for a range drawn without an occlusion map: the translucent range, and both opaque ranges
when SSAO is off.

- **Data.** `LightmapData` (`ToolKit/Resources/LightmapData.h`, file `.lmp`, magic `TKLM`, read
  through `FileManager` so it travels in the pak) holds the RGBA16F atlases (alpha = coverage) and one
  unwrap per unique (mesh, scale shape): a remap of the source mesh (`xref`, uv in the mesh's unit
  square, new indices). Meshes are unwrapped in scaled space (`UnwrapScale`: per axis scale over its
  largest, quantized to 1/32), because a primitive cube stretched into a wall otherwise spends most of
  its texels on the thin faces buried in the next wall.
- **Components.** `LightmapComponent` (per entity: `LightmapScale`, 0 excludes it, `Intensity`, and the
  bake written fields `BakeFile`, `UnwrapIndex`, `AtlasIndex`, `ScaleOffset`). The bake settings are not
  a component: `LightmapSettings` (`ToolKit/Source/LightmapSettings.h`: `TexelsPerUnit`, `AtlasSize`,
  `MaxAtlases`, `BakeSamples`, `BakeBounces`, `BakeDenoise`, `BakeFile`, and `Intensity`, a
  live multiplier of every lightmapped draw that `ForwardSceneRenderPath` hands the renderer as
  `Renderer::m_lightmapIntensity`) is owned by the
  scene (`Scene::m_lightmapSettings`) and written into the scene file as a `LightmapSettings` node next
  to the post processing settings (not for prefabs). The old `LightmapSettingsComponent` and its
  "Lightmap Baker" entity are gone, with no migration. `EnsureReady` runs on the thread that builds
  the render jobs: it loads the file through a weak cache keyed by absolute path, uploads the atlases
  and builds a `LightmapMesh` per submesh from the first entity's mesh.
- **Vertex layout.** `VertexLayout::LightmapMesh` / `LightmapVertex` is `Vertex` plus a `Vec2` at
  offset 48 (stride 56), attribute location 6; Vulkan feeds a dummy location 6 to the other layouts.
  The varying is `v_lightmapUV` at location 6 (the tangent and bitangent take 4 and 5). The atlas is `s_lightmap`, sampler slot
  17 - a unit number above 15 is fine for the same reason slot 16 is for the probe L1 pool.
- **Jobs.** `RenderJob::Lightmap` is set by `CreateRenderJobs` for a non skinned entity whose component
  is ready, and the job draws the component's `LightmapMesh` instead of the submesh. Same positions,
  so shadow and depth passes are unaffected. Lightmapped jobs never share an instanced draw.
- **Bake.** `LightProbeBake::PrepareLightmapBake` (scene thread: snapshot, skips invisible, skinned,
  prefab instanced and all translucent entities), `BakeLightmaps` (any thread: xatlas charts per mesh
  in parallel, per mesh density from the most demanding entity, shelf packing with a 2 texel gap,
  rasterization with a conservative pass, a 16 ray inside-geometry test, the trace, an edge aware a
  trous denoise and 8 dilation passes) and `ApplyLightmapBake` (scene thread: adds or updates the
  components, clears entities the bake no longer covers).
  The denoise (`DenoiseAtlas`) stops at normals, positions and - as SVGF does - luminance: a tap is
  weighted down when it differs from the centre by more than 4 standard deviations of the noise,
  estimated from the raw trace over 3x3 texels and filtered along with the colour. Without the
  luminance stop the wide passes (16 and 32 texels apart at 4 and 5 iterations) copied chart edges
  across the chart as evenly spaced lines.
- **GPU tracer.** `GpuPathTracer` (`Modules/LightProbeBake/Source/GpuPathTracer.h`) runs the same
  transport as `TraceRadiance` - BVH, Lambert bounces with light sampling, Russian roulette, the same
  clamps - in a compute shader, `Modules/LightProbeBake/Shaders/GpuTrace.comp`. The work is split into
  chunks by `GpuPathTracer`; a `GpuTraceDevice` (`GpuTraceDevice.h`) uploads, dispatches one kernel
  and reads back, one per API:
  - **Vulkan** (`GpuVulkan.cpp`, preferred). `GpuBakeContext::Create` opens the loader at run time
    (`vulkan-1` through `SDL_LoadObject`, no link dependency), lists every GPU and takes the most
    capable (discrete over integrated, a compute queue, Vulkan 1.1) and among those the least busy:
    no display attached (DXGI outputs, matched by LUID), then ray tracing hardware, then the lower load (the Windows "GPU Engine"
    utilization counters, sampled for 250 ms), then the larger and emptier memory
    (`VK_EXT_memory_budget`). Every candidate and the choice are logged. A compute only queue family
    is used when the GPU has one. The build compiles the three kernels to SPIR-V with `glslc` from
    the Vulkan SDK (found through `VULKAN_SDK`); without `glslc` the module builds GL only
    (`TK_GPUBAKE_VULKAN` undefined). On a machine with a second GPU the bake no longer stalls the
    desktop and the game, which tracing on the display GPU did.
    **Ray tracing hardware.** On a GPU with Vulkan 1.2, `VK_KHR_ray_query` and
    `VK_KHR_acceleration_structure` (RTX, RDNA2 and later) the kernels are the `RAY_QUERY=1` variants
    of the same shader (`GpuTrace*Rq.spv.inc`): `Intersect` and `Occluded` cast hardware rays instead
    of walking the BVH buffer, everything else is shared. `Upload` builds two bottom level structures -
    the triangles that stop light and those it passes through, so a shadow ray masks the latter out -
    and a top level with one instance each; binding 10 is the top level, binding 11 maps an instance's
    primitives back to triangle slots. On `unity-battle-royale` (1.25 M triangles, 3 M texels, 128
    samples, 3 bounces) on an RTX 2060 an atlas traces in 0.11 s instead of 1.1 s and the whole
    lightmap bake takes 3.8 s instead of 17.6 s, with the same result up to float rounding.
    `TK_GPUBAKE_RT=0` falls back to the BVH walk for a comparison.
  - **OpenGL 4.3** (fallback, in `GpuPathTracer.cpp`). The engine's loader is GL 3.3 / GLES and has
    no compute, so the device loads its own functions, and `GpuBakeContext` creates its own hidden
    window and 4.3 core context through SDL, restoring whatever context and attributes the host had.
    GL can not choose the GPU (the driver hands out the display's), which is why Vulkan comes first.
  `TK_GPUBAKE_API=gl|vulkan` forces an API, `TK_GPUBAKE_DEVICE=<name part or index>` a Vulkan device.
  The shader text is embedded for GL by `CMake/EmbedShaderText.cmake`. The editor creates the context
  on the frame thread and the bake worker makes it current (a no-op for Vulkan); dispatches are sized
  by GPU timer queries (wall time would count the editor's frames too) to 30 ms on a GPU that drives
  a display and 100 ms on one that does not (`GpuDisplayDispatchSeconds` / `GpuHeadlessDispatchSeconds`),
  from the measured cost of one sample of one item, growing at most twofold per dispatch so a heavier
  atlas or region can not run into the 2 s TDR reset. The rate carries over between calls, so atlases
  and refinement regions start at full size, and a lightmap atlas filters on the CPU while the next one
  traces. The lightmap bake logs per atlas wall time against GPU time. `IsBakeGeometry` (`BakeScene.h`)
  keeps cameras and lights out of every bake: the editor gives them gizmo meshes, and an `EditorCamera`
  frustum walled the scene in and made editor bakes forty times slower than the same scene from disk.
  Node layout is the CPU tree with both child boxes in the parent, nearer child first, stack in shared
  memory, work groups of 32 (wave32 on RDNA). On a Radeon 660M against a Ryzen 5 7535HS it traces a
  2.4 M texel, 128 sample scene in 44 s against 151 s; the BVH leaf size moved from 8 to 2 in the same
  pass (faster on both). There is no GPU switch in the editor (the old `BakeOnGpu` is dropped from scene files on
  load): without Vulkan or a 4.3 context, when the tracer fails to start or a trace fails, or with
  `ProbeBake --cpu`, the CPU tracer runs. Both editor bakes (lightmaps, probe volume) save the scene
  once the result is applied (`App::SaveSceneAfterBake`), unless the game is running or the scene
  has no file yet. Vulkan and GL produce the same result up to float rounding.
- **Probe bake on the GPU.** `BakeRequest::gpu` puts the probe paths on the same tracer: a
  `PROBE_PASS` kernel traces each accepted probe over the whole sphere and projects onto SH9 as it
  goes (`GpuPathTracer::TraceProbes`, raw sums back, 4 pi / N and band factors on the CPU). The voxel
  placement, neighbour visibility, denoise and fill stay on the CPU. `SharedGpuTracer` uploads the
  snapshot once and serializes traces behind a lock, making the context current around each call,
  because the refinement verifies regions from several threads; the context must therefore be current
  on no thread while a bake runs (the editor's `GpuBakeContext::Create` restores the editor context,
  `ProbeBake` releases it). Region batches are a few thousand probes, so the samples per dispatch double
  while a dispatch is under a quarter of the target; seeds follow the sample index, so the split does
  not change the result. The editor probe bake always tries the GPU and falls back to the CPU; the
  command line follows `--cpu`. Lucy, three levels, 512 samples: 23.8 s CPU, 8.5 s GPU (Radeon 660M),
  of which about 4 s is the CPU side.
- **Entry points.** World Settings -> Lightmap: the current scene's settings, the `Intensity` slider,
  `Bake` / `Cancel` with a progress bar over all bake steps as on the probe volume, `Clear` (after a
  confirmation: unlinks every `LightmapComponent` and deletes the bake files they and the settings
  name, `LightmapBaker::ClearBake`) and a status line, run by `LightmapBaker` (`Editor/Source/LightmapBaker.h`, one per
  `App`, ticked by `App::Frame`, shut down in `App::Destroy`); console: `BakeLightmaps`; command line:
  `ProbeBake --lightmap <file.lmp> [--tpu --lm-atlas --lm-samples --lm-bounces --lm-denoise --lm-png
  --lm-apply --cpu]`. The bake writes the file at once; the links on the entities are scene data, so
  the scene has to be saved to keep them (`--lm-apply` saves it).
- **Limits.** No static flag yet (every visible non skinned mesh with `LightmapScale` > 0 is baked),
  prefab instanced entities are skipped (their components are not serialized with the scene), uv seams
  are not stitched.

### 6.4 ObjectFactory (ObjectFactory.h)
Reflection: given a `ClassMeta*`, creates instances. Used for serialization round-trips.

---

## 7. Scene & ECS

### 7.1 Entity (Entity.h)

The "thing in the scene". Inherits `Object`. Components attached for behavior:
- `MeshComponent` (visible mesh)
- `MaterialComponent`
- `AnimationControllerComponent`
- `SkeletonComponent`
- `EnvironmentComponent` (IBL volume, specular only: the probe volume owns diffuse)
- `DirectionComponent` (directional light, billboard etc.)
- `AABBOverrideComponent`
- `PhysicsBodyComponent` (collide and slide body, see section 7.5)
- `EditorLight`, `EditorCamera`, `EditorBillboard` (editor-only)
- `EditorEnvironmentComponent` (editor-only)

Has `ObjectPtr Copy()`, `RemoveResources()`, `Parent()`, `IsDrawable()`, `SetPose(anim, time)`, `GetBoundingBox(inWorld)`, `IsVisible()`, `SetVisibility(vis, deep)`.

**A sky entity owns the component; the entity keeps the authored values.** `SkyBase::Init` resolves
the Hdri: a null *or fileless* one falls back to `TextureManager::GetDefaultResource`
(`Textures/defaultHDRI.hdr`), because the scene loader turns an empty `Hdri` parameter into a default
constructed (dynamic) Hdri rather than a null one, and nothing can build a cubemap from that. The
same `Init` pushes the entity's `Illuminate` / `Intensity` into the component - the renderer and the
probe bake read the component - and `Sky` mirrors the resolved Hdri back into its own parameter, so a
save records the image the sky actually draws instead of an empty tag.

### 7.2 Node (Node.h)
Transform / hierarchy. `m_inheritScale`, `m_inheritTranslate`, `m_inheritRotate`. `Parent()` traverses up.

### 7.3 Component (Component.h)
Base component. Each `Component` belongs to an `Entity`. Parameter system (`TKDeclareParam`) for serialization.

### 7.4 Scene (Scene.h)

`Resource` subclass. Holds `m_entities` (EntityPtrArray) + BVH (`AABBTree m_aabbTree`).

The scene's `AABBTree` is a dynamic entity tree (one leaf per entity, incremental insert with
rotations, fattened boxes). Triangle level queries use `TriangleBvh` (`ToolKit/Source/TriangleBvh.h`)
instead: a static tree built once, top down with a binned SAH, over a fixed triangle set and stored
flat (32 byte nodes, a leaf of at most 2 triangles). The two stack like a ray tracer's top and bottom
level structures - the scene tree finds the entities, a triangle tree finds their triangles. Each
`BvhTriangle` carries a caller defined `group` (a material, a sub mesh) that `Occluded` can skip
through a per group byte mask; triangles keep their input index, so a caller stores extra per
triangle data in a parallel array. The light probe / lightmap baker keeps the shading data
(`BakeScene::triangles`) next to the tree (`bvh`) and `BakeScene::SetTriangles` builds both.
`Mesh::GetTriangleBvh()` builds one per mesh resource on first use (all sub meshes, the group is the
sub mesh index in `GetAllMeshes()`, line and point meshes skipped) and caches it until
`Mesh::InvalidateTriangleBvh` - which `ApplyTransform`, `CalculateAABB`, `UnInit` and loading call -
so a mesh that is only drawn never pays for one. CollideAndSlide's mesh colliders read it (7.5).
Measured on a 389 k triangle, 750 mesh scene: about 105 ms to build every tree (Release), 31 MB.

Key operations:
- Add/remove entities (with deep flag for hierarchy)
- Picking: `PickObject(Ray, ignoreList, extraList)` returns `PickData{pickPos, entity}`; also a frustum version returning `PickDataArray`.
- Queries: `GetEntity`, `GetFirstByName`, `GetByTag`, `GetFirstByTag`, `Filter(predicate)`.
- Lights/sky/env caching: `GetLights`, `GetDirectionalLights`, `GetSky`, `GetEnvironmentVolumes`.
- Serialization: `SerializeImp` / `DeSerializeImp` to XML; `DeSerializeImpV045` for legacy v0.4.5 files.
- Prefab support: `LinkPrefab`, `SavePrefab`.
- Update loop: `Update(deltaTime)`.

Caches maintained in `UpdateEntityCaches`:
- `m_lightCache`, `m_directionalLightCache`
- `m_environmentVolumeCache`
- `m_skyCache`
- `m_entityIdToIndex` (rebuilt by `_RebuildEntityIdMap` after bulk operations)

Per-scene: `m_postProcessSettings` (overrides engine's settings).
`SceneManager` (subclass of ResourceManager) tracks the current scene.

### 7.5 Collide and slide (`Modules/CollideAndSlide/`)

Kinematic collision without a rigid body simulation: convex shapes, a GJK / EPA kernel and the
classic collide and slide solver. The sources live under `Modules/` but are compiled **into the
engine library** (its `Module.cmake` declares `Source/` as engine sources and a public include
dir, see 2.1), so a game that links `TK::ToolKit` has the whole module and the editor gets the component
through the object factory.

| Piece | File | Role |
|---|---|---|
| `ConvexShape` | `ConvexShape.h` | Box, sphere, capsule, hull, triangle as support mappings; `MakeHullFromMesh` builds the hull of a mesh, `MakeBoxFromBounds` the box of an entity, `MakeTriangle` a mesh collider element by value |
| `ConvexCollision` | `ConvexCollision.h` | `ConvexDistance` (GJK), `ConvexPenetration` (EPA), `ConvexSweep` (conservative advancement) |
| `CollideAndSlide` | `CollideAndSlide.h` | Broad phase over `Scene::m_aabbTree`, depenetration, and the sweep + slide loop |
| `PhysicsBodyComponent` | `PhysicsBodyComponent.h` | Static / kinematic body marker, its cached shape and the shape's world space debug outline (`AppendDebugLines`) |
| `CharacterController` | `CharacterController.h` | Velocity, gravity, jump and ground state on top of the solver |
| `PhysicsSnapshot` | `PhysicsSnapshot.h` | Saves the active colliders and the latest solver moves to a `.tkphys` file and replays them without a scene |

Rules that make it behave:

- **A body is an entity plus the component.** `Motion = Static` marks an obstacle, `Motion =
  Kinematic` marks something code moves. `Shape = Bounds` is the default and wraps the entity's own
  bounding box, so a level needs no per object sizing; `Mesh Hull` builds the convex hull of the
  mesh instead, and `Mesh` collides with the mesh triangles (concave parts included).
- **A mesh collider is a triangle query, not a shape.** `PhysicsShapeType::Mesh` reads
  `Mesh::GetTriangleBvh()` (the `TriangleBvh` of 7.4, built on first use, owned by the mesh and
  shared by every entity drawing it, dropped by `Mesh::InvalidateTriangleBvh` on vertex edits).
  `GatherColliders` pulls the swept bounds into the entity's local space, asks the tree for the
  triangles inside and appends one `Collider` per triangle with the triangle stored inline
  (`Collider::Shape()`), so nothing is allocated per triangle. The `Move` gather also covers the step
  up's reach, because a mesh only hands over the triangles inside the query box. A mesh without
  client side triangles falls back to `Bounds`.
- **The editor draws what the solver tests.** A selected body shows its collision shape as lines
  (`ConvexShape::GetWireframe`, placed by the body's world transform): green static, orange kinematic,
  grey disabled. A mesh collider draws no outline of its own, only, in yellow, the triangles the solver handed
  to the narrow phase since the last frame (`CollideAndSlide::SetTriangleRecording` / `TakeTestedTriangles` /
  `AppendTestedTriangles`; recording is off unless the editor turns it on). The console command
  `ShowPhysicsBodies 1` (or the *Modules -> CollideAndSlide -> Show Physics Bodies* checkbox) draws every body
  in the scene. *Take Physics Snapshot* / `TakePhysicsSnapshot [label]` saves the last 5 seconds of solver moves to
  `<project>/Captures/Physics/*.tkphys`, with the static colliders once and the kinematic colliders each move saw,
  and *Verify Last Snapshot* / `VerifyPhysicsSnapshot [file]` runs those moves again and reports any that differ
  (`PhysicsSnapshot.h`; replay needs no scene, so a snapshot doubles as a test case). Only the editor records; a
  game pays one atomic load per move for it. All of it is the
  module's editor half (`Modules/CollideAndSlide/Editor/`, compiled into Editor.exe and registered
  through `EditorApi.h`), the Add Component entry (*Physics -> Physics Body Component*) included.
- **The scene BVH is the broad phase.** `GatherColliders` asks `AABBTree::VolumeQuery` for the
  entities the swept bounds reach and keeps the ones with a collidable `PhysicsBodyComponent`. An
  entity whose bounds are infinitesimal (no mesh, no `AABBOverrideComponent`) is invisible to the
  BVH and therefore to collision.
- **A touching contact is not a blocking one.** The sweep returns "no hit" when the mover only
  grazes the surface along its motion, which is the state of a body resting on the ground every
  frame. Without it a grounded body can not walk in any direction.
- **Contact normals near tangency come from EPA.** The GJK normal of a pair that barely touches is
  noise; the sweep nudges the mover a hair into the target and asks the penetration query instead,
  which is what keeps a resting body from climbing its own floor. A triangle is the exception: it
  has no inside, EPA answers with a sideways exit past an edge, and the mover sinks through the face.
  Against a triangle the sweep backs off along the motion and reads the GJK axis of a real gap.
- **Short moves are swept too.** A move shorter than the sweep tolerance used to be skipped, which
  let a grounded body with a little downward speed sink into the surface and bob on the depenetration
  push. Only a near zero displacement skips the sweep now.
- **A steep surface never carries the mover up.** For a contact steeper than `maxSlopeAngle` the
  upward part of the slide is removed, so a wall is a wall; climbing is the step offset's job.
- **A step is a placement, not speed.** `CollideAndSlideResult::stepped` tells a controller to keep
  its velocity, otherwise the vertical gain of a step would launch the character.
- **The depenetration push is not part of `displacement`.** `CollideAndSlideResult::displacement`
  is the slide only, so a controller deriving velocity from it does not gain speed from being
  pushed out of geometry.

`Modules/CollideAndSlide/README.md` documents the API and the settings; the probes under
`Intermediate/` (kernel, solver, scene) are the numeric verification.

---

## 8. Camera, Viewport, Renderer

### 8.1 Camera (Camera.h)
Standard projection camera. Fov, near, far, aspect, orthographic, is2D. `SetLens` for aspect adjust.

### 8.2 Viewport (Viewport.h)

`ViewportBase`: holds a `CameraPtr`. Has `m_viewportId` (unique ID) and an `m_attachedCamera` ObjectId.
`Viewport` extends with `m_framebuffer` (the FB that viewport renders into) and `m_size`.

`GameViewport` is the runtime viewport (`Update(dt)`).

`EditorViewport` (Editor/) + `EditorViewport2d` are editor versions with gizmos, picking, etc.

The image an editor viewport shows for a frame is recorded while the UI runs and rendered by the render task
that follows it, so the texture ImGui samples has to exist before that task runs.
`EditorViewport::GetImGuiTextureId` returns the resolved attachment of the viewport's multisampled target,
and on the frame a resize replaced that target it asks `EditorRenderer::PrepareViewportResolveTarget` for
one, which builds it and assigns it as the target's resolved texture right there. That is what keeps a
resizing viewport showing the frame it is drawing, at the new size, instead of the black texture the old
code fell back to, or the frame from before the resize stretched over the new area. Nothing may rebuild the
target afterwards: its handle is already in the draw list, which is why the resolve target is only created
when it is missing.
`FramebufferSettings` and `TextureSettings` compare field by field for the same reason - the byte comparison
they used to do also compared the padding their layout leaves, so two copies equal in every field could
report as different and make `ReconstructIfNeeded` replace a target under a handle already handed out.

`SwapCamera` for swapping attached camera (preserves ID).

### 8.3 GameRenderer (GameRenderer.h)

Used by **runtime game apps** (not editor). Pipeline:
1. `SceneRenderPathPtr` (a `ForwardSceneRenderPath`)
2. `ForwardRenderPassPtr m_uiPass` (the game's UI, with `m_uiRenderJobs` / `m_uiRenderData`)
3. `GammaTonemapFxaaPassPtr m_gammaPass`

Params: `viewport`, `scene`, `postProcessSettings`.

The composite reads `ForwardSceneRenderPath::GetOutputFramebuffer`, not the viewport's framebuffer: with
the reflection debug view on, the path leaves the picture in the reflection target and the viewport's
framebuffer still holds the frame from before it. The UI pass needs the picture in the buffer it draws
into for the same reason, so it is copied there first when the two differ.

**Present: the frame leaves through a copy, and that is settled.** `m_gammaPass` composites the rendered
target into `m_presentTarget` - a window sized RGBA8 framebuffer, `PreparePresentTarget()` creates and
resizes it - and `Renderer::CopyFrameBuffer` copies that into the window 1:1. The present target exists
for two reasons: sampling the rendered target *across* a window sized one is what makes a
`RenderResolutionScale` below 1 fill the window instead of leaving a reduced picture in its corner (the
copy this replaces copies at its source's size), and writing a target the pass does not read lets the
composite sample the rendered attachment directly, so the whole-target scratch copy an in-place
composite needs is not made. `GammaTonemapFxaaPass` takes a `sourceFrameBuffer` next to its
`frameBuffer` for that; a null source means the in-place case, which is what the editor's viewport and
`ProjectThumbnail` still do.
Drawing the composite straight into the window's back buffer instead - removing the copy, which is
what the blit costs on a mobile GPU - was implemented, measured and reverted; do not redo it without
reading `PerformanceDemo/PerfAnalysis/stage3-two-camera-report.md` first. The short version:

- **SM-G950F / Mali-G71 / Android 9**: the copy costs about 110 ms of the frame (162 ms against 59 ms
  with the composite drawing into the window), but the draw is not safe there. Measured with a two
  camera test - one camera change, nothing else moving - the view from before the change came back on
  screen 13 to 18 times per run with the draw and never with the copy. The app renders one correct
  image per frame (verified per frame from inside the renderer); the display is handed an older buffer.
  A `glReadPixels`, a `glFlush` or a `glFinish` before `SDL_GL_SwapWindow` each make it worse on that
  driver - black or half drawn frames - so there is no app side fix.
- **TECNO CL7 / PowerVR BXM-8-256 / Android 16**: both shapes present correctly, and the copy is free
  (157.6-159.7 ms against 158.3-159.5 ms, inside the run to run spread). The optimisation therefore
  buys nothing on a device that is not paying the Mali blit cost, and breaks the picture on the device
  that is - which is why the copy is the only shape that was kept.

Practical consequences for a host: ask for a real swap interval. `SDL_GL_SetSwapInterval(-1)`
(adaptive) is a desktop concept that EGL clamps to 0, i.e. no vsync at all, and an unpaced swap is
what lets the stale frame above reach the screen.

`EditorRenderer` (Editor/) is the editor's renderer with gizmo passes (`GizmoPass`).

### 8.4 2D UI: Surface, Text and clipping (ToolKit/UI/)

UI entities live in the scene of a `UILayer`, which `UIManager` attaches to a viewport; `GameRenderer`
draws them with `m_uiPass` and the UI camera (an orthographic camera at 1 unit = 1 pixel, origin at the
bottom left). `Surface` is a quad entity (`Size`, `PivotOffset`, `Material`, anchors);
`Button`, `Canvas` (logical, no mesh) and `Dpad` derive from it.

- **Text** (`Text.h`) is a `Surface` whose mesh is one quad per glyph. Its box (`Size`) is the layout box:
  `Text`, `Font`, `FontSize` (applied while dragging), `Color`, `Opacity`, `HorizontalAlignment`,
  `VerticalAlignment`, `WordWrap`, `AutoSize`, `ClipToBounds` and a `FitSize` button. Line feeds, greedy
  word wrap at spaces, kerning and alignment are handled; there is no shaping, so RTL and complex scripts
  are not supported. The alignment places the text inside the box. With `AutoSize` (on by default) the
  box follows the text - only its height when `WordWrap` fixes the width - and the pivot follows the
  alignment, so the text grows away from the entity position in the aligned direction; `Size` and
  `PivotOffset` are then read only in the inspector. `ClipToBounds` (on by default) scissors the glyphs to
  the text's own box. The material is the text's own, dynamic (never saved), alpha blended and drawn with
  `textFrag.shader` (coverage in the atlas' red channel, color and opacity from the material). Only the
  2D editor's add menu creates it. In the editor `EditorText` (`Editor/Entities/UI/EditorText.h`) keeps a
  filled quad over the box that `EditorRenderer::OutlineSelecteds` outlines instead of the glyphs.
  Picking still tests the glyph triangles, so a text is clicked on its letters.
- **FontAtlas** (`FontAtlas.h`) rasterizes a .ttf / .otf once per font and pixel height into an R8 texture
  with stb_truetype's packer (Basic Latin, Latin-1, Latin Extended-A - the Turkish letters -, general
  punctuation, euro; anything else draws as '?'). `UIManager::GetFontAtlas` shares atlases between texts
  and only holds them weakly, so an atlas dies with the last text using it; the cache is mutex guarded
  because the editor deserializes scenes on a worker thread. For the same reason the atlas texture is
  not uploaded by the atlas: the text's material is re initiated and uploads it with its first draw. The
  font is read through
  `FileManager::ReadFileBuffer`, so it works from the pak. `FontAtlas.cpp` compiles stb_truetype with
  `STB_TRUETYPE_STATIC`, like `SplashScreen.h`, so the two copies do not collide.
- **Font values** are relative to the Fonts folder: a project font is `name.ttf`, an engine font
  `ToolKit/name.ttf`, both resolved by `FontPath`. The inspector shows them as a pick list of the
  project's and the engine's Fonts folder (`UIHint::resourceFolder`, `ResourceFilePicker("Fonts")`);
  `UIHint::isMultiline` (`Multiline()`) gives the text a multi line box. The Packer packs the
  project's Fonts folder whole, since no resource manager tracks a font file.
- **ClipByParent** (a `Surface` parameter) scissors the surface's draws to its parent surface's world box,
  narrowed by the parent's own clip when it is clipped too. The parent need not be drawn - a `Canvas`
  clips by its size. The chain is `Entity::GetRenderClipBox` -> `RenderJob::clipEnabled` / `ClipBox`
  (filled by `RenderJobProcessor::CreateRenderJobs`) -> `Renderer::ApplyJobClip`, which projects the box
  with the bound camera and sets the backend scissor; `Renderer::Render` switches it off right after the
  draw, because a scissor left on also limits blits and resolves. The clip is axis aligned on screen.
  `UIManager::CheckMouseOver` ignores the clipped part of a surface. A cached render job keeps the clip box
  it was made with, so `Surface::InvalidateRenderClip` bumps the spatial generation of a surface and of
  every surface under it whenever a box or a clip flag changes.
- **Scissor convention**: `IGraphicsBackend::SetScissor` takes a bottom left origin rectangle (GL). The
  Vulkan backend flips it against the height of the open pass (`m_passHeight`), and
  `EnableScissorTest(false)` restores a full target scissor there.
- **Anchors and nesting**: `Canvas::ApplyRecursiveResizePolicy` positions and scales only the direct
  `Surface` children of a `Canvas` (recursing into child canvases). Anything deeper - a `Text` inside a
  `Button` - follows its parent's node transform, so it moves and scales with the button, but has no
  anchors of its own.

---

## 9. Editor Architecture

### 9.1 App (Editor/App.h)

The editor application. Owns `EditorScenePtr m_scene` (current scene), the `EditorRenderer`, the `Workspace`, `SimulationWindow` (PIE — Play-In-Editor), `DynamicMenu`, thumbnail system.

The editor window comes back with the geometry it was left with, and the rules that
keeps are worth knowing:

- `App::SerializeImp` writes the client size the window has **while it is not
  maximized** (`App::m_windowSize`, kept by `App::OnResize`) plus the maximized flag,
  read from SDL at save time. A maximized window reports the size of the screen, and
  saving that made the editor come back as big as the screen the next time it was
  un-maximized.
- `App::DeSerializeImp` only records those values (`m_recordedWindowSize`,
  `m_recordedWindowMaximized`); `App::RestoreWindowGeometry` (from `App::Init`) applies
  them to the renderer and to the OS window, so **only a start moves the window**. A
  project switch runs `App::ApplyProjectSettings` too and must not resize or re-center
  the window the user is working in, which is why that geometry restore is not part of
  it: the switch re-reads the running window's size for the renderer instead.
- The **maximize** itself runs from `Editor/Source/main.cpp`, after
  `SDL_SetWindowResizable`. `SDL_MaximizeWindow` refuses a window that is not resizable
  yet (`WIN_MaximizeWindow` checks `SDL_WINDOW_RESIZABLE`), and the window the editor
  creates only becomes resizable at that point, so maximizing it earlier (from
  `App::Init`) did nothing and the editor always came back at its un-maximized size.
- The editor window is **shown and raised before the splash window is destroyed**, and
  that order is what gives it the keyboard. The splash is a window of its own on its own
  thread and owns the foreground while the editor initializes, so `SDL_ShowWindow` +
  `SDL_RaiseWindow` still run inside the foreground process and the raise can take the
  foreground over. Destroying the splash first (`SplashScreen::Hide` joins the thread)
  hands the foreground to another window, and Windows then refuses `SetForegroundWindow`
  for the editor window that is shown right after: the window comes up with the OS focus
  inside its own, now background, thread but never becomes the foreground window.
  SDL's `WIN_UpdateFocus` only records a keyboard focus gain when
  `GetForegroundWindow()` returns the window, so SDL's keyboard focus stays `NULL` and
  every key event it posts carries window id 0 -- which `ImGui_ImplSDL2_ProcessEvent`
  drops as "not a known viewport". Mouse events keep the id of the window that received
  them, so the mouse worked while WASD and text input did not, until a taskbar click
  produced a real activation. The raise sets `SDL_HINT_FORCE_RAISEWINDOW` for that one
  call because a plain raise only reaches `SetForegroundWindow`, which Windows refuses
  while the calling process is not the foreground process; the forceful path attaches to
  the foreground thread, moves the window to the top and back, then focuses it.
  `SDL_SetWindowBordered`, `SDL_SetWindowResizable` and the maximize of the bullet above
  run **after** the splash is gone, so the SDL window events they produce are still
  queued for the editor's first frame instead of being consumed by the splash thread's
  poll loop; the maximize also has to stay after the raise, because the forceful path
  calls `ShowWindow(SW_RESTORE)` and would undo a maximize applied before it.
- Like every other setting, the geometry is written when the editor saves its settings,
  that is on a clean quit. A session that is killed leaves the last geometry unsaved.

Key entry points:
- `Init() / Destroy() / Frame(dt) / OnResize`
- `OnNewScene`, `OnSaveScene`, `OnSaveAsScene`, `OnQuit`
- `OnNewProject`, `OnNewPlugin(name)`
- `SetGameMod(GameMod mod)` — switch between edit and play mode
- `CompilePlugin(name, gamePlugin, async)` — invoke the C++ compiler on a plugin
- `LoadGamePlugin`, `LoadProjectPlugins`
- `Import(fullPath, subDir, overwrite)` — via assimp
- `OpenSceneAsync`, `MergeScene`, `LinkScene`
- `OpenProject(Project)`, `PackResources`, `SaveAllResources`
  (*Save All Resources* walks the mesh, material and animation managers and writes every resource
  whose dirty flag is set, so an engine asset edited in the editor is persisted by the same pass
  while an untouched one is left alone. Resources with no file at all -- runtime objects -- and
  resources that fell back to an engine default (`Resource::_missingFile`) are skipped, the latter
  because its fallback content would otherwise be written over that default)
- `ExecSysCommand(argv, async, showConsole, callback)` — spawns a child process directly from a tokenized `std::vector<String>` argv (no shell); platform backends are `posix_spawn` (Linux) and `CreateProcessW` with proper Microsoft command-line quoting (Windows); completion callback receives the exit code
- `IsWorkspaceSane`, `IsValidCppLibraryName`

`ClearSession(flushRenderTasks)` — must be called between project switches or when stopping PIE.
`ClearPlayInEditorSession()` — only PIE-created objects.

`Destroy()` is the editor's teardown entry point and must run before `Main::Uninit`. Besides
`DeleteWindows()` and the mod/action manager shutdown it releases every editor cache that holds
engine resources: `EditorViewport::ReleaseDragDropState()`, `ComponentView::ReleaseViewState()`
and `UI::UnInit()`. See "Shutdown order and outliving resources" in Section 3.

### 9.2 Workspace (Editor/ via `Workspace.h` project)
Manages the user's project directory inside the editor's app data. Stores project list, last opened project, workspace root.

`Workspace::Init(loadEngineSettings)` reads `Workspace.settings` from the user config
dir and, when the flag is `true` (the default), also pulls the active project's
`Config/Engine.settings` into the engine settings via `DeSerializeEngineSettings()`.
The editor wants that load -- the project owns its graphics and loaded plugin
settings -- while the launcher passes `false`, because it only browses the workspace
and the projects in it. See Section 11.3.

### 9.3 Editor windows
All ImGui-based: `OutlinerWindow`, `FolderWindow` (asset browser), `ConsoleWindow`, `MaterialView`, `MeshView`, `EntityView`, `ComponentView`, `EngineSettingsWindow`, `WorldSettingsWindow` (scene level: post processing), `MultiChoiceWindow`, `Anchor` / `AnchorMod`, `BoxEditGizmo` / `BoxEditMod` (transform gizmos), `ConsoleWindow`, `FolderWindow`, `Gizmo`, `Grid` (editor grid), `LightMeshGenerator`, `OverlayLighting`, `AndroidBuildWindow`, `CustomDataView`, `Thumbnail`, `SimulationWindow`.

Every editor viewport has its own lighting mode (`EditorViewport::m_litMode`, an `EditorLitMode` from `EditorTypes.h`), picked in the `OverlayLighting` combo or with the console command `LitMode 0|1|2|3` (editor lit, full lit, lighting only, game), which sets the active viewport, or the last used one while the console has the focus. Play switches every viewport to Game and gives each its own mode back on stop.

Double-clicking a resource in the asset browser opens a volatile view window:
`MaterialView`, `SkeletonView` (read-only hierarchical bone tree), `AnimationView`
(key grid with search/sort; the `IsRoot` checkbox writes the animation's root
key used for root motion). Clicking a record's drop zone in the animation controller
component opens the same view through `AnimationWindow::Open`, which focuses the window
already showing that clip instead of adding a second one. Root motion lives on the animation
(`Animation::m_rootKey`, serialized as `<anim rootKey="...">`), and
`AnimationPlayer::ApplyRootMotion` applies that key's displacement to the
entity node.

Persistent windows are the ones a user opens from the Windows menu
(`ShowPersistentWindow<T>` in `UI::ShowMenuWindows`): they are created on demand through
`App::CreateOrRetrieveWindow<T>` and serialized into the project's
`Config/Editor.settings`, so the class needs `TKDeclareClass` / `TKDefineClass` to be
restorable through `ObjectFactory` in `App::DeserializeWindows`.

The dock arrangement is stored **per project** as well, in the project's own
`Config/UILayout.ini` next to its `Editor.settings`. `UI::Init()` turns ImGui's automatic
ini handling off (`io.IniFilename = nullptr`), `UI::InitSettings()` reads the layout of
the active project and falls back to the stock `Config/UILayout.ini` (a `./imgui.ini` that
is an editor layout is still honoured, so an installation that predates the per project
layout keeps its panels), and `UI::SaveSettings()` writes it back -- from
`App::SerializeImp` whenever the project settings are saved, and from `UI::EndUI` for the
deferred save ImGui raises after the layout changed, so a killed session does not lose it.
The dock arrangement, the tab order and the tab that is in front are ImGui state, not a
window's: this file is what brings a project back with the same panels, and the same one
of them in front, as it was left. `App::ApplyProjectSettings` applies that state together
with the window set from `Editor.settings`; it runs at startup and again from
`App::OpenProject`, which saves the state of the project it is leaving first and defers
the apply to the end of the frame (the same reason Windows -> Reset Layout is deferred:
it rebuilds ImGui windows and dock nodes). It calls `App::DeleteWindows` before
deserializing, because `DeserializeWindows` appends to `App::m_windows` and a switch would
otherwise leave two of every panel behind. `App::ResetUI` (Windows -> Reset Layout)
deliberately loads the stock layout instead.

The asset browser restores the folder it was left on: `FolderWindow::SerializeImp` writes
it relative to the resource root that owns it and tags which root that is (project or
engine), and `DeSerializeImp` looks it up again after `Iterate`. The tab bar of a browser
is built from the path of the active folder down to its tree root, so that one path also
brings back the open tabs and the one in front. The folder tree is stored the same way, as
one `<OpenFolder root=.. path=..>` entry per expanded folder (`FolderWindow::m_openFolders`,
handed to ImGui with `SetNextItemOpen` on the first draw of each node after a load), because
an expanded tree node is ImGui state that no layout file holds. `showStructure` and the
legacy index of the active folder are still written alongside.

The asset browser has a second mode, the **unified view** (cube button next to the tree
header, `FolderWindow::SetUnifiedView`). An import with a subdir spreads one asset over the
resource folders (`Meshes/city`, `Textures/city`, `Materials/city`, ...); the unified view
inverts that and lists every subfolder path that exists under any resource folder as one
asset group (`FolderWindow::AssetGroup`, built by `ReconstructGroupTree`). The content is a
normal tab bar: the first tab is the group view (`FolderView::SetGroup`), which lists the
group's folders as entries named after their resource folder (`DirectoryEntry::m_displayName`,
`Meshes` for `Meshes/city`); opening one adds tabs for the real folder views
(`GetOrCreateView`), so every folder view operation works there unchanged. The group view
has no path of its own: a file pasted or dropped on it, or imported onto it, goes to the
group's folder in the resource folder its type belongs to (`FolderView::GetGroupTarget`,
first entry of `GetResourceLayers`), created on demand. "Delete Group" in the tree removes
the group's folder from every resource folder after a confirmation; deleting a folder drops
its resources from their managers first (`FolderView::RemoveFolder`). The mode and the
active group are stored as `unifiedView` / `activeGroup`.

Not every piece of editor state is ImGui's, and the ones that are not are stored by the
window that owns them, into the same `Editor.settings`:

| State | Where |
|---|---|
| Dock arrangement, tab order, tab in front | ImGui, in the project's `Config/UILayout.ini` |
| Window set, size, visibility, theme, recorded scene | `App::SerializeImp` |
| Folder the asset browser is on, expanded tree folders | `FolderWindow::SerializeImp` |
| Tab that is in front of the Engine Settings tabs | `EngineSettingsWindow::SerializeImp` (ImGui keeps the selected tab of a *docked* tab bar only) |
| Sections (collapsing headers) that are open | `EngineSettingsWindow::SerializeImp`, one `<OpenSection name=..>` per open section |
| Clip the Dope Sheet edits | `DopeSheetWindow::SerializeImp` (resource relative, like the scene) |

A window's own settings node is a child of the `<Window>` node, so a `DeSerializeImp`
override has to read it from the node `Window::DeSerializeImp` **returns** and not from the
node the caller passed in (that one is the `<Object>` wrapping the window). `FolderWindow`
searched the wrong one, so the folder a browser was left on was written but never read --
the shape `EditorViewport` and `SimulationWindow` use is the correct one.

The folder a browser is on only moves on a real click. ImGui hands out a tab's contents on
its own as well: the first tab of a tab bar that has just appeared is shown for one frame
(`TabItemEx`, "on the very first frame of a tab bar we let first tab contents be visible"),
and a bar that was rebuilt picks a tab again. `FolderView::Show` used to read that as the
user activating the tab and moved the active folder to the resources root the first time a
browser was drawn, which threw away the folder the browser had just been restored to.
`FolderView::m_clicked` keeps a click for the frame ImGui applies the queued focus, which is
where the tab comes up selected, and that is what separates a click from ImGui's own pick.

Collapsing headers are the same kind of state: ImGui holds a header's open state for the
session only. `EngineSettingsWindow::ShowSection` wraps the section headers of the window
(Post Processing draws all five of them), stores the ones that are open and hands each of
them back with `SetNextItemOpen` the first time it is drawn after a load, so a section that
sits in a tab that was not open yet keeps its state until it is.

`DopeSheetWindow::Show` deliberately names its ImGui window `m_name` and not a name with a
generated id: the layout file matches a window by name, and a name that changes every
session made the window a first use every time, which kept it floating and growing the
layout file with one stale entry per session.

`OutlinerWindow::RevealSelection(entities)` opens the branches a bulk selection lives in
for one frame and scrolls to its last entity, then drops the forced open set so the
author's own expansion state comes back. The console's `SelectSimilar` command
(`--by class|material|mesh`) ends every branch with it. The class branch matches `Class()`
exactly -- the registered name, so the editor's renamed `Camera` and the light overrides
match the scene's own classes -- and walks `Scene::GetEntities()` instead of render jobs,
because a job only exists for an entity with a mesh and the command has to reach lights,
cameras, probe volumes and empty nodes.

### 9.4 EditorRenderer (Editor/EditorRenderer.h)
Editor version of `Renderer` path. Adds `GizmoPass` and editor grid pass. Multiple viewports (4-up default).

### 9.5 EditorScene (Editor/EditorScene.h)
Subclass of `Scene` with editor-specific additions (e.g. handles entity picking + gizmo update each frame).

### 9.6 Application icon

The window / task bar icon is applied by one `PlatformHelpers::UpdateAppIcon(window, iconName)` call
per host, once its SDL window exists (SDL owns the window on both platforms, so the icon has to be
applied through SDL). The editor calls it from `Editor/Source/main.cpp` right after SDL shows the
window; the launcher calls it from `Utils/Launcher/Source/main.cpp` right after the window is
created. Only the image source differs:

| Platform | Source | Mechanism |
|---|---|---|
| Windows | `Resources/Engine/Textures/Icons/app.ico` (editor), `app_blue.ico` (launcher) | Embedded in the executable by `Editor/Editor.rc` and `Utils/Launcher/Launcher.rc`, re-sent with `WM_SETICON` (`ToolKit/Common/Win32Utils.h`). Both `.rc` files declare the icon as `MAIN_ICON`, id 102, because `UpdateAppIcon` loads that id from the running executable, so one implementation serves both hosts and the binary name is what decides the artwork |
| Linux | `Resources/Engine/Textures/Icons/<iconName>` | Loaded at runtime with `ImageLoadTopDown` and published through `SDL_SetWindowIcon` as `_NET_WM_ICON` (`ToolKit/Common/LinuxUtils.h`) |

The names live in `ToolKit/Common/PlatformHelper.h` so both call sites read the same:
`EditorAppIconFile` = `app_big.png` (270x248), `LauncherAppIconFile` = `app_big_blue.png` (270x270,
the blue variant, square). `app_blue.ico` is that same blue artwork converted for the Windows
resource: 32bpp DIB entries at 128, 64, 48, 32 and 16 px, the set `app.ico` carries minus the 256 px
entry the 270 px source does not need.

A window icon alone does not tell a desktop environment which application it is looking at: the
dock, the application menu and the file manager read `Icon=` from a `.desktop` entry and tie a
running window to that entry through `WM_CLASS`. `PlatformHelpers::RegisterAppDesktopEntry(appName,
iconName)`, called next to `UpdateAppIcon` by both hosts, writes
`$XDG_DATA_HOME/applications/<canonicalized exe name>.desktop` (`editor.desktop`,
`launcher.desktop`) with `Exec=` pointing at the running executable, `Icon=` at the engine PNG and
`StartupWMClass=` at the name SDL registers as `WM_CLASS` (`Editor`, `Launcher`). SDL derives that
name from the executable name (`Dependency/SDL2/src/video/x11/SDL_x11video.c`, `get_classname`), so
the entry is named after the executable as well -- lowercased, because GNOME canonicalizes the
window's `WM_CLASS` before it looks the entry up (`Shell.AppSystem.lookup_desktop_wmclass`). The
file is rewritten only when its content changed. On Windows the call is a no-op: the executable
carries its icon and a `.lnk` inherits it.

The Linux path loads through `ImageLoadTopDown` (`ToolKit/Render/Image.h`) rather than `ImageLoad`:
`RenderSystem::InitGraphics` turns the engine's vertical flip switch on for the GL texture path
(texture origin is bottom-left, see `ImageSetVerticalOnLoad`), so a plain `ImageLoad` hands back
bottom-up rows and the task bar would render the icon upside down. `ImageLoadTopDown` turns the
switch off for its own load and restores it immediately, so the GL path is unaffected.

`PlatformHelpers::GetAppIconFile()` resolves the PNG relative to the executable
(`<exe dir>/../Resources/Engine/Textures/Icons/<iconName>`) instead of the working directory, so
the icon also resolves when a host is started from a `.desktop` entry or a file manager.
`CreateProjectShortcutOnDesktop` writes the editor icon's absolute path into the `Icon=` key of the
desktop entry it generates. `app_big.png` and `app.png` are the same artwork; `app_big.png` is 2.8x
the resolution but a tight crop (aspect 1.089), while `app.png` is the same logo padded into a
square 96x96 canvas. The higher resolution is what the 64-256 px sizes of a HiDPI task bar need, so
`app_big.png` is the one wired up; swapping the name switches back.

Linux runs on X11 by design: SDL2 is configured with the X11 video driver and Wayland
intentionally off (see `Dependency/CMakeLists.txt`), which is what makes `SDL_SetWindowIcon`
work at all -- a Wayland native build would have to take the icon from a `.desktop` file matched
by app id instead.

### 9.7 Dope Sheet editor (Editor/UI/View/DopeSheetView.*)

`DopeSheetView` + `DopeSheetWindow` (`g_dopeSheetStr`, opened from the Windows menu) are the
frame based keyframe editor for entity node transforms. Non skinned entity nodes are covered, keys are
edited as a set (select, bulk move, copy / paste, delete, all undoable), and what is still open is
skeleton / bone rows and auto key writing.

Model:

- The sheet edits one clip (an `AnimationPtr`, an `.anim` file). **One track belongs to one
  entity** and stores translation, rotation and scale together, because `Key` carries the three
  channels in a single entry. The `T` / `R` / `S` toggles are a write mask for `Set Key`, not a
  storage layout.
- Tracks are linked to entities **by name** (`ResolveTracks`), the convention the importer already
  uses (track name == assimp node name == entity name). An entity claims one track, so two
  entities that share a name are disambiguated with a numeric suffix (`Cube_1`) instead of sharing
  a track. The runtime resolves by name too, so those instances play the same track (see 6.3).
  **A track exists while it holds keys**: deleting the last key of a track drops the track itself
  (`Animation::SetKey` / `SetParamKey` with a null key), so the sheet never keeps a row that can not
  be animated and the file never carries an empty track. Undo writes the key back, which creates the
  track again.
- `Set Key` (`K`) writes the local transform of every selected entity into its track at the
  playhead frame, creating the track on first use and growing the clip duration. Channels the mask
  leaves out keep the value the curve already holds at that frame. Every write goes through
  `Animation::SetKey`, which keeps a track ascending by frame -- what `Animation::GetNearestKeys`
  and the anim data texture path assume -- and creates the track on demand. A key the sheet writes is
  `Smooth`, the mode that blends through it, so a freshly keyed move does not arrive and leave on
  straight lines; the `New key` combo switches the next keys to `Linear`, `Stepped` or `Flat`, and an
  existing key is changed from the row context menu. The engine's own `Key::m_interp` default stays
  `Linear`, so clips authored by code or by an older build keep the motion they were made with.
- Key editing is undoable through `KeyEditAction` (`Editor/Source/Action.h`): it records what sat
  on the source and target frames before and after the edit, so insert, update, delete and a move
  that replaced another key all replay both ways. `Delete` / `Backspace` removes the selected key,
  dragging it moves it in time (clamped to `[0, End]`, `Esc` cancels), and one `Set Key` press over
  several entities is grouped into a single undo step. `Ctrl+Z` / `Ctrl+Shift+Z` work while the
  sheet is hovered: the sheet handles its own keys instead of calling `Window::ModShortCutSignals()`,
  and it steps the editor wide `ActionManager` stack, so an undo may also step back an edit made
  elsewhere.
- One key travels through the sheet's clipboard. `Ctrl+C` copies the selected key, `Ctrl+V` writes it
  at the playhead on the selected row -- or back on the row it came from when nothing is selected --
  so a key is duplicated in place or sent to another entity. The row context menu copies the key
  under the pointer and pastes onto that row, which needs no selection at all. Both key kinds travel
  (the transform payload or the parameter payload): a transform key and a parameter key cannot be
  mixed, and a parameter key has to match the type of the parameter it addresses. A paste is one
  `KeyEditAction` step and replaces whatever sits on the target frame.
- The sheet selects a **set** of keys: a click selects one, `Shift+click` adds or removes one, and
  `Shift+drag` in the lane area draws a rubber band that takes every key it covers, across rows, adding
  it to the selection (`Ctrl+drag` is the same box that starts over instead). `Ctrl+A` takes the whole
  clip and `Escape` drops the selection. A plain click still scrubs and a plain drag still moves the
  playhead, so the set is additive to what the sheet did before. Dragging a selected key carries the
  whole set: the frames are snapshotted on press, the moves are applied away from the direction of travel
  so a member of the group never overwrites one that has not moved yet, the offset is limited by the
  lowest frame of the group so nothing lands before frame 0, and the whole move is one undo step.
  `Delete` removes the set the same way, and one ghost marker per key shows where a bulk move lands.
- The sheet area has two views, switched by the `Curves` button (it always names the view it
  switches to). The curve view is **read only**. Its name column is a tree: one row per transform
  track, with a check box that plots that track and an arrow that unfolds it into one row per
  transform group (`Translation`, `Rotation (deg)`, `Scale`), each with a check box of its own. A
  track's box stands for its three groups -- it reads as a dash while only some of them are checked --
  and a group row plots just that group. Everything that is checked is drawn **in one area, overlaid**:
  there are no per channel strips, so two objects, or a translation and a scale curve, read against
  each other. Each checked group takes three colours in a row from a nine colour palette (the first
  three are x / y / z, the colours the sheet always plotted one group with), and a legend in the
  plot's top right names the track, the group and the value range it is mapped to.
  `Normalize` (on by default) maps every group onto the full height of the plot with its own value
  range, so lengths, degrees and scale factors are all readable at once; off, the plotted groups share
  one auto range and the axis is labelled with it, which is what comparing their values needs.
  The pose is sampled through `Animation::SampleTrack`, the call the preview plays, so the shape shows
  what the key modes do: Stepped holds, Smooth blends through the key, Flat eases into it. Rotation is
  read out as euler degrees and made continuous with the sample before it (`ContinuousEuler`): the
  angles wrap, and the same rotation can be written by two angle triples, so the one closer to the
  previous sample is taken. A track that sits at yaw +- 90 degrees stays ill conditioned there, because
  pitch and roll are not separately defined at that orientation. The motion itself is quaternion and
  gimbal free, only the three angle readout has that singularity.
  The timeline (`Ctrl+wheel` zoom, `Shift+wheel` pan, scrub, playhead) is shared with the lanes, a
  plain wheel scrolls the tree rows, and the frame under the pointer is read out in a tooltip that
  lists the value of every plotted curve. The check boxes and the unfolded rows belong to the clip and
  are reset when another clip is bound. Nothing is editable here and parameter tracks are not plotted.
- `K` also works from the editor viewport (`EditorViewport::DispatchSignals`), which keys the
  selected entities at the sheet's playhead through `App::GetDopeSheet()`; the frame and the clip
  live in the sheet, so the shortcut reports through the status bar when the sheet is not open.
- `New Clip` creates a clip under `Resources/Meshes` (`AnimationPath`), registers it with
  `AnimationManager::Manage` and refreshes the asset browsers; `Save` writes the keys. It stays
  available while a clip is loaded and binds the new one, so a taken name goes through
  `CreateIncrementalFileFullPath()` with an empty postfix (`NewAnimation(1).anim`) instead of
  overwriting a file; a replaced clip with unsaved keys is reported in the console (it stays in the
  animation manager, the drop zone brings it back).
- The clip row closes the clip with the red X left of the drop zone, the same X the material slots use.
  Closing unbinds the clip and stops the preview session first, so the entities go back to the pose they
  had before the sheet moved them, and the sheet returns to its empty state where nothing plays and no
  key can be written. The animation stays in the manager, so dropping it back in loads it again. The drop
  zone's label carries the file name of the bound clip.

Playback in the sheet is **editor side** on purpose: it samples the clip with the engine's own
`GetNearestKeys` and writes the pose to the matching entity nodes, and it applies the clip's parameter
tracks as well (`ApplyParamTracksAt` hands the work to `Animation::ApplyParamTracks`), so a light color
or a material parameter animates in the preview too -- a parameter track is not a transform and would
otherwise only change in the sheet's own value readout. The component path is how a game plays a clip,
see 6.3. Play advances the playhead with the frame delta and loops over
`[0, End]`, Pause freezes the pose so the gizmo can still move the entity, and Stop restores what the
preview session overwrote (`BeginPreviewSession` snapshots the local transforms and the parameter
values, `RestorePreviewState` writes both back). Scrub on the
ruler or by dragging a lane; the wheel scrolls the rows, `Shift+wheel` pans, `Ctrl+wheel` zooms.

---

### 9.8 RenderDoc capture (engine core + `Modules/RenderDoc`)

Frame capture is split in two on purpose, because two hosts need it and they
cannot share one implementation any other way:

```
Modules/RenderDoc/
  Source/RenderDocCapture.h/.cpp         the capture machinery, compiled INTO the
                                         engine (like Modules/CollideAndSlide/Source):
                                         bind the injected RenderDoc, drive the frame,
                                         write the .rdc and its JSON sidecar, serve
                                         the request file
  Editor/RenderDocModule.h/.cpp          editor glue (static lib in Editor.exe):
                                         capture directory, sidecar context, the
                                         four calls main.cpp makes
  Editor/RenderDocCommands.h/.cpp        CaptureFrame / CaptureStatus / CaptureOpen
  ThirdParty/renderdoc_app.h             RenderDoc's in-application API header (MIT),
                                         private to the capture core
  Scripts/                              the python report tooling
```

The core lives in the engine because a *published game* links only `TK::ToolKit`
and a game may still want to capture: `RenderDocCapture::Init` plus the two frame
hooks and `Shutdown` are all a host needs, and `ToolKit::RequestFrameCapture()`
then works there exactly as it does in the editor. The game template deliberately
does not call them - not every game wants capture - so opting in is documented in
`Modules/RenderDoc/README.md` rather than baked into every project. The
engine knows nothing about projects, so `Init()` takes two callbacks: one that
answers the capture directory (resolved per capture, so a project switch moves it)
and one that returns the extra sidecar fields. The editor answers
`<workspace>/<project>/Captures` plus workspace / project / scene; a game would
answer `<cwd>/Captures` and nothing else.

What stays host specific is everything the editor contributes on top: the console
commands, the **Modules -> RenderDoc** menu, and the `App`-shaped callbacks above.
That is `Modules/RenderDoc`, a static library the editor links (static, not a DLL,
because the capture hooks have to exist before the graphics device does, so it has
to come up with the host). Its TUs are built with `TK_EDITOR_DLL_EXPORT` so their
calls into the editor API link directly instead of becoming import thunks a static
library cannot satisfy - the same trick `Editor/CMakeLists.txt` uses for
`TK_WORKSPACE_DLL_EXPORT`, mirrored; the editor is built with
`TK_RENDERDOC_DLL_EXPORT` for the same reason.

Both are compiled into every config, Debug through MinSizeRel. What keeps
RenderDoc out of a shipped build is not a preprocessor switch: the library is only
ever looked up by name in the running process (`GetModuleHandle` /
`dlopen(RTLD_NOLOAD)`), never loaded, so a game that was not started through
RenderDoc runs the same code and captures nothing. The browser has no dynamic
libraries, so the module lookup compiles to "not found" there and the whole thing
is inert.

**The module talks back to the editor** through `Editor/Source/EditorApi.h`, the
editor's exported surface for modules:

```cpp
TK_EDITOR_API bool RegisterConsoleCommand(const String& name, const ConsoleCommandFn& fn,
                                          const String& owner = "");
TK_EDITOR_API bool UnregisterConsoleCommand(const String& name);
TK_EDITOR_API ConsoleCommandFn FindConsoleCommand(const String& name);
TK_EDITOR_API StringArray GetConsoleCommandNames();
TK_EDITOR_API void WriteConsoleLine(const String& message, LogType type = LogType::Memo);

TK_EDITOR_API bool RegisterModuleMenuItem(const String& moduleName, const String& label,
                                          const MenuActionFn& action,
                                          const MenuEnabledFn& enabled = nullptr,
                                          const String& shortcut = "");
TK_EDITOR_API bool RegisterModuleMenuCheckbox(const String& moduleName, const String& label,
                                              const MenuCheckedFn& checked, const MenuActionFn& toggle,
                                              const MenuEnabledFn& enabled = nullptr);
TK_EDITOR_API void UnregisterModuleMenu(const String& moduleName);
TK_EDITOR_API ModuleMenuItemArray GetModuleMenuItems();

TK_EDITOR_API bool RegisterEntityMenuItem(const String& menuPath, const String& className, const String& label,
                                          const String& owner = "");
TK_EDITOR_API bool RegisterComponentMenuItem(const String& menuPath, const String& className, const String& label,
                                             const String& owner = "");
TK_EDITOR_API bool UnregisterEntityMenuItem(const String& className);
TK_EDITOR_API bool UnregisterComponentMenuItem(const String& className);
TK_EDITOR_API DynamicMenuPtrArray GetEntityMenus();
TK_EDITOR_API DynamicMenuPtrArray GetComponentMenus();

TK_EDITOR_API bool RegisterDebugDrawFn(const String& name, const DebugDrawFn& fn, const String& owner = "");
TK_EDITOR_API bool UnregisterDebugDrawFn(const String& name);
TK_EDITOR_API void RunDebugDrawFns(Scene* scene, const EntityPtrArray& selected, EntityPtrArray& debugObjects);

TK_EDITOR_API void UnregisterOwner(const String& owner);
```

The command table behind it is editor wide (a `std::map` behind a mutex) and lives
outside `ConsoleWindow`, so a module can register before any window exists; the
console drains the same table for its command list, its auto complete and its
`ExecCommand`, which is why a module command behaves exactly like a built in one.

The second half of the surface is the menu: `RegisterModuleMenuItem` adds an entry
under **Modules -> `<moduleName>`** in the main menu bar, and
`UI::ShowMenuModules` draws that menu from the registry. The top level `Modules`
entry only exists while something is registered, a module that registers nothing
gets no submenu, and the `enabled` predicate is what greys an entry out (the
capture entries are disabled while RenderDoc is not in the process).
`RegisterModuleMenuCheckbox` adds an entry with a check mark: the module keeps the
state and answers it through `checked`, picking the entry runs `toggle`
(CollideAndSlide's *Show Physics Bodies*). Menus are
deliberately a separate, action based table from the Add menus below: a module
entry is a callback, not a class name. The `shortcut` argument is display text only;
the editor binds no key for it.

The Add menus take classes: `RegisterEntityMenuItem` puts a class in the scene's Add
menu (top bar), `RegisterComponentMenuItem` in the component view's **Add Component**
menu, under `menuPath` ("Menu" or "Menu/SubMenu") with `label` as the entry text.
Picking an entry creates the class through the ObjectFactory. The menus are built
(`ConstructDynamicMenu`) from the registry when it changes, and `TopBar` and
`ComponentView` draw `GetEntityMenus()` / `GetComponentMenus()`.

These functions are the only way into the Add menus; the former
`EntityMenuMetaKey` / `ComponentMenuMetaKey` class meta keys (`EditorMetaKeys.h`) are
gone. A game reaches them from its editor half (below).

The third part is debug geometry: `RegisterDebugDrawFn` hands a callback the scene and the
selection once per scene viewport and frame, and the callback appends the entities to draw
(LineBatch objects, built per call). `EditorRenderer` calls `RunDebugDrawFns` and does not know
which modules draw. The collide and slide module's collision shape lines use it.

**Owners.** Every registration takes an optional `owner`, and `UnregisterOwner(owner)`
removes all of that owner's commands, Add menu entries, debug draw callbacks and the
Modules menu entries whose module name is the owner. Code that can be unloaded (a game,
an editor plugin) registers under its own name and calls it from its unload, because an
entry left behind would point into a freed library. Code compiled into Editor.exe (the
editor halves of engine modules, which register from static initializers) is never
unloaded and leaves the owner empty; `UnregisterOwner("")` is ignored.

**The editor half of a game.** `Templates/Game/Codes/Editor/` is compiled only in the
`PLUGIN_BUILD` branch of `Codes/CMakeLists.txt`, i.e. into the DLL the editor loads,
which then links `TK::Editor` (`CMake/ToolKitEditor.cmake`) and gets `TK_GAME_EDITOR`
and `TK_GAME_NAME` defined. The standalone, web and Android builds never compile the
folder, so the shipped game carries no editor code and no `Editor.exe` import.
`Game::OnLoad` calls `GameEditor::Register()` and `Game::OnUnload` calls
`GameEditor::Unregister()` (= `UnregisterOwner(GameEditor::Owner)`, the project name),
under `#ifdef TK_GAME_EDITOR`, so a hot reload re-registers from the new library. The
folder is optional: a project without it (every project made before it existed) builds
as before. Such a plugin DLL can only be loaded by the editor, which is the only host
that loads game plugins.

The library is looked up by name (`renderdoc.dll` / `librenderdoc.so`, and
`libVkLayer_GLES_RenderDoc.so` on Android), which is how an injected RenderDoc
presents itself. Nothing loads it: the capture hooks have to be in place before the
graphics device is created, so the process has to be started through RenderDoc
(`renderdoccmd capture -w <exe> ...`, or `renderdoccmd inject <pid>` for a running
one - the API binds at startup, so an injected session keeps working only through
RenderDoc's own hotkey). `Init()` runs from `PreInit()`, before any graphics work;
with RenderDoc absent the editor still registers its commands (so `CaptureStatus`
can explain), reports false and every other entry point does nothing, which is
what a normal start looks like. In a game the same call reports false and
`RequestFrameCapture()` stays a no-op.

**A GL capture needs a frame without legacy fixed function.** RenderDoc drops the whole GL device
when it sees a call it cannot hook (`glMatrixMode`, `glOrtho`, the client state array functions):
every capture after that fails with "Couldn't find matching frame capturer". SDL's accelerated
window surface path is exactly such a caller, and the editor's splash screen was using it, which
made editor captures fail on a machine where SDL chose that renderer. `SplashScreen::Run()` pins
`SDL_HINT_FRAMEBUFFER_ACCELERATION` to `0` for that reason - the splash blits in software, and the
GL device survives. Symptoms to look for: `RenderDoc refused the capture` in the host log and
`Unsupported function ...` in `/tmp/RenderDoc/RenderDoc_<stamp>.log`.

Four ways to ask for a capture, all funnelling into one queue:

| From | Entry point |
|---|---|
| Game code / plugin | `ToolKit::RequestFrameCapture(label, frames)` (`ToolKit/Source/FrameCapture.h`) |
| Editor code | `ToolKit::RenderDocCapture::RequestCapture(label, frames)` |
| Console | `CaptureFrame <label> [frames]`, `CaptureStatus`, `CaptureOpen` |
| Anything outside the process | write `<capture dir>/request` with `label [frameCount]` |

The engine hook exists because a game build links only `TK::ToolKit` and the host
is the one that knows how to capture: routing the request through an installed
handler is what lets the same game code ask for a capture in the editor or in a
game, and compile to a no-op where no host installed one, without the game linking
host symbols or naming RenderDoc. `FrameCapture.cpp` holds one `std::function`
behind a mutex for that, and `RenderDocCapture::Init` is what installs (and
`Shutdown` what removes) the handler.

A request is queued, never acted on inside the call: `BeginFrame()` opens the
capture at the top of the next frame and `EndFrame()` closes it after the frame's
present, called from `TK_Loop` in `Editor/Source/main.cpp`. Starting a capture in
the middle of a frame would record half of it, and RenderDoc needs the present
inside the region. The queue is what makes a request from a game thread, a console
command or the request file all land on the render thread.

Captures and their metadata go to `<workspace>/<project>/Captures` in the editor,
and next to the game (`<cwd>/Captures`) in a standalone run; the editor passes the
first as a callback, the game the second:

```
<label>_<yyyymmdd-hhmmss>_capture.rdc      the capture
<label>_<yyyymmdd-hhmmss>_capture.json     engine sidecar: project, scene, frame, config
last_capture.json                          pointer to the capture that finished last
request                                    consumed request file
```

The sidecar is what lets the report say which project and scene a capture is of,
and the request file is what lets a tool that cannot call into the process (an AI
agent, a CI job) trigger a capture: `BeginFrame()` polls it first, deletes it
before acting, and rejects a request while another capture is queued or running.

The python side lives in `Modules/RenderDoc/Scripts/` and is not part of the
build (the module's CMake globs `*.cpp` only, so a `Scripts/` folder of python
is invisible to it). A distributed RenderDoc does not ship the standalone
`renderdoc` module, so the analysis runs inside the interpreter `qrenderdoc.exe`
embeds:
`rdc_report.py` locates `qrenderdoc`, sets `TK_RD_CAPTURE` / `TK_RD_OUTDIR` /
`TK_RD_RDCKIT` and runs `rdc_analyze.py` with `--python`, which replays the frame
and writes `<capture>.report/` - `capture.md` (pass table with images, one section
per pass with its targets, shaders and sampled textures, largest textures,
mechanical findings), `capture.json` (the full model) and `images/` + `shaders/`.
The script ends with `sys.exit()` because that is what tells qrenderdoc to skip
its UI and quit.

Because the engine wraps every pass in a GPU debug group (`Pass::PreRender`
opens one named after the pass), the pass table the report prints *is* the frame's
render graph - `ShadowPass`, `ForwardPreProcessPass`, `SSAOPass`, `BloomPass`,
`GammaTonemapFxaaPass`, `EditorUI` - which is the part that makes the report
useful for "why does this frame look wrong". Per pass images are taken at the last
action that wrote colour inside the region, not at the marker, because a pass that
switches targets hands back its input at the marker position.

---

## 10. Threading (Threads.h)

### 10.1 WorkerManager

Four executors:
- `MainThread` — runs at end of current frame, in `WorkerManager::ExecuteTasks` tick (sync with main).
- `FramePool` — for tasks that **must** complete in the current frame (uses `m_frameWorkers` thread pool, `min(cores, 4)`).
- `BackgroundPool` — for long-running async work (uses `m_backgroundWorkers` thread pool, `min(cores, 2)`).
- `BulkPool` - batch work that may take the whole machine (uses `m_bulkWorkers`, `min(16, cores - 2)`). The
  tools encode textures on it (`Import`'s window and `FileManager::ZipPack`); the frame and background
  pools stay small on purpose because they serve frames, not batch jobs. It does not exist on the web,
  where the pthread pool is fixed size and `GetPool(BulkPool)` returns the background pool.

`AsyncTask(Executor, F, args...)` returns a `std::future<R>`. If `Main::m_threaded == false`, falls back to MainThread regardless of choice.

Built on `task_thread_pool` (vendored `poolSTL/include/poolstl/poolstl.hpp`).

### 10.2 Macros

```cpp
TKExecBy(WorkerManager::FramePool)            // parallel for_each with FramePool
TKExecByConditional(cond, FramePool)          // parallel only when both `cond` and `m_threaded`
TKAsyncTask(BackgroundPool, Func, arg1, ...)  // fire-and-forget async
```

### 10.3 Synchronization primitives

- `Spinlock` (rigtorp's), `SpinlockGuard` (RAII), `SpinWaitBarrier(cond)` — for low-contention quick locks.
- `HyperThreadPause()` macro: `_mm_pause` on MSVC, `__builtin_ia32_pause` on GCC, `yield` on ARM, no-op on Emscripten.

### 10.4 ObjectRegistry
`GenerateId()` is thread-safe via `Spinlock m_uniqueIdWriteLock`. Returns a random `ObjectId` from the `m_randomXor[2]` seed; recycled on `ReleaseId()`. The same class keeps the live object bookkeeping for the teardown leak report (`LiveObjectCount()`, plus a debug only class registry behind `DescribeLiveObjects()`); the id set itself is not a liveness metric because `Node`, `Viewport`, `UILayer` and `AnimRecord` take ids without being `Object`s.

### 10.5 RenderSystem
`AddRenderTask` enqueues; `ExecuteRenderTasks` drains high queue then low queue. Tasks can be `High` or `Low` priority. `RenderTask::Callback` fires after.

---

## 11. Utils — Import / Packer / Launcher

All three utility projects live under `Utils/` and output to `Bin<Config>/`
alongside the engine.

### 11.1 Import (`Utils/Import/`)
Asset import CLI (assimp-based). Editor uses it via `App::Import`. Links
assimp, SDL2, ToolKit.

Skeleton import: bones are matched to scene nodes by name, and when several
nodes share a name the match is disambiguated with the inverse bind matrix
(`nodeWorldAtBind == meshWorld * inverse(aiBone::mOffsetMatrix)`). Distinct
bones that share a name are renamed with `_N` suffixes (first occurrence keeps
the original name), so the engine's unique-bone-name assumption holds. assimp
internal merges that cannot be recovered (same-name clusters on one mesh
collapse into one `aiBone`; same-name FBX animation channels collapse into one
`aiNodeAnim`) are logged as warnings.

Tangents are calculated during import (`aiProcess_CalcTangentSpace`). Most FBX
exports carry none, and the engine's normal mapped shader path builds its TBN
from them: a zero tangent makes `normalize()` return NaN, which turns every
normal mapped surface black in the lit view and in the normal debug view.
Meshes without UVs get no tangents, which is fine because they have no normal
map to sample.

Texture references are **encoded to KTX2** next to the imported asset and referenced
from the material as `Textures/<target>/<name>.ktx2`. The codec follows the material
slot: colour maps (diffuse / base colour / emissive) become ETC1S with sRGB metrics,
normal and metallic-roughness maps become UASTC with linear metrics, and only normals
get mip renormalisation - compressing a normal map as colour is what makes a surface
shade wrong. HDRI keeps its float format and is copied. `-tex none` restores the old
copy-the-image behaviour, `-tex uastc` forces UASTC everywhere and `-tq 1..100` sets
the quality (default 75).

stb_image has no DDS reader, so a DDS reference is decoded by the importer itself
(`Utils/Import/DdsLoader.*`, BC1 / BC3 / BC5) and those pixels go **straight into the
encoder** (`CompressImageTopDownToKtx2`, the variant that flips file order into the GL
upload order). There used to be a PNG detour here - decode to PNG, then let the encoder
decode that PNG again - which cost an encode and a decode of the same image for a file
that only existed to be read back. The PNG is now only written by the fallback below.
An embedded glTF/FBX texture's intermediate file is deleted once it has been encoded. A
DDS the loader cannot decode is reported once per file and skipped, so the material
imports without that map instead of carrying a path the engine can never load.

Compression is a size optimisation and never a correctness requirement: if an encode
fails the source image is copied (a DDS is written out as PNG, since the engine has no
DDS reader), the material points at that plain file and the importer warns. The same
rule keeps `Material::MakeSureItsDataTexture` from initializing a texture that has no
pixel data; that path warns and keeps the linear data settings.

Re-importing a project that predates KTX2 finds the old `.png` in the texture folder and
encodes from that when the source folder no longer has the image, so a re-import does
not silently drop textures whose originals were moved into the project.

**The encode runs on the engine's bulk pool, not inline.** Encoding a 2048x2048 normal map to UASTC is
ten seconds, and a scene sized asset references hundreds of them; done one at a time inside the
material loop, the Bistro exterior spent over forty minutes with one core busy. The loop now decodes
each source image (tens of milliseconds, and it decides the fallback) and queues the pixels; the
encodes run as one windowed `std::for_each(TKExecBy(WorkerManager::BulkPool), ...)` pass, so the width
follows the machine instead of a hard coded number. The window is bounded because a decoded 2K image is
16 MB: `EncodeWindowSize()` holds two images per pool thread. A texture is still encoded single
threaded, so the bytes do not depend on the pool width.
`-j N` overrides that width (`GetPool(BulkPool).set_num_threads(N)`); without it the pool runs at the
size `WorkerManager::Init` picked.

Same asset, same machine: 251 textures in ~39 minutes without finishing before, 274 textures in 232 s
on the bulk pool (16 threads by default) - the per texture CPU cost is unchanged at ~9 s, the win is entirely
overlap. The pool is capped at 16 threads because more does not pay: at 30 threads the same asset measured the
same wall clock at 5.2 GB peak RSS instead of 3 GB, the encode being memory bandwidth bound long before
it is core bound.

The importer also logs its phase timings (embedded images, materials, skeleton+animation, meshes,
scene) and reports the encode wall clock against the pool width, so a slow run names the stage instead
of leaving it to guesswork.

### 11.2 Packer (`Utils/Packer/`)
Release / publish CLI. Bundles projects for Windows, Web, Android. Links
SDL2, ToolKit (no assimp). The editor's Publish dialog drives it through
`PublishArguments.txt` (project, workspace, app name, platform, config, ...).

**Packing compresses textures as well.** Every image the pack meets that is not already a KTX2
container - a texture dropped into `Resources` by hand, or a project that predates KTX2 - is encoded
(`FileManager::SetPackCompressionOptions`) and stored **under its own entry name**, because the
material references inside the pak are written as `.png` paths and the runtime sniffs the container
instead of trusting the extension. The project on disk is never modified. HDRI and the engine's own
resources are skipped, and `Packer.exe --no-compress` packs everything as it is.

The pack step has no material slot to read, but the materials it just loaded know what each file is
used for: `CollectDataTexturePaths` records the paths a material uses as a normal or
metallic-roughness map, and those are encoded as UASTC with linear metrics while everything else takes
ETC1S. Compressing a normal map as colour is the one mistake this pipeline must not make on its own,
so that classification is not optional.

On a project whose textures are already JPEG, the pak can grow (ETC1S at quality 75 is roughly
0.75 bits per texel, a 1024x1024 JPEG is often smaller, and UASTC data maps are 8 bits per texel).
The win there is VRAM and load time, not download size: 1024x1024 RGBA8 is 4 MB on the GPU, the same
texture is 1.4 MB as BC7/ASTC 4x4 and 0.5-0.9 MB as ETC2. For a project shipping raw PNG/TGA sources
both numbers move in the right direction. Quality and RDO tuning per slot is the open follow-up.

**The pack encodes in parallel too.** `ZipPack` takes the path set in windows of `PackEncodeWindow`
(32), encodes each window on the engine's bulk pool (`std::for_each(TKExecBy(WorkerManager::BulkPool),
...)`) and then writes it in order - the zip writer stays the only thread that touches the archive, and
a window is the memory bound. `AddFileToZip` grew a `preEncoded` parameter for this: nullptr means
"decide yourself", an empty vector means "tried and failed", which is what stops a fallback from paying
for the same multi-second encode twice. A 22 texture project packs in 27 s serially and 11 s this way;
the rest of the wall clock is the scene load and zstd of the pak, which stay serial. --threads N overrides
the pool width for one run (4 threads measures 18 s on the same project).

One FileManager fix came out of this: the pak offset table used to be marked complete even when no
pak existed yet, so a lookup during packing poisoned every later read of the pak the pack had just
written. `GenerateOffsetTableForPakFiles` no longer caches a missing pak, and `CloseZipFile` /
`PackResources` drop the table when the pak is replaced.

**Not everything a scene references is a `Resource`.** The path set comes from the resource managers
(`GetAllUsedResourcePaths`) plus `ExtraFiles.txt`, and a light probe volume is neither: a
`LightProbeVolumeComponent` names its `.pbs` in a string parameter, a `LightmapComponent` its `.lmp`.
The pack step walks the loaded scenes for those components and adds the files, and `LoadProbeBrickPool` reads through
`FileManager::ReadFileBuffer` instead of an `ifstream`, so the bake travels inside the pak like every
other resource. The editor is not the host that proves this - it sets `m_ignorePakFile` and reads
loose files (`Editor/Source/main.cpp`, and the Launcher does the same), while the game template
leaves the flag alone and therefore reads the pak.

The same walk adds the baked irradiance caches (`Textures/EnvCacheMap/*.hdr`): the ones a sky names in
`IrradianceBakeFile`, and the ones that belong to the image of an `EnvironmentComponent`. They are read
only when the environment is drawn, which the pack never does, so the texture manager does not report
them. A sky that names a bake that is not on the disk gets a warning: that build still runs, but it
convolves the environment on the device at every start.

**A scene only code opens goes into `ExtraFiles.txt`.** The pack loads every scene under `Scenes/`
and `Layers/` and takes what they use, so a prefab that game code spawns by path (Lucy's character,
`Prefabs/Lucy/Lucy.scene`) is in no loaded scene and its meshes, skeleton and animations never
reach the pak; the game then finds no prefab at run time. A `.scene` / `.layer` line in
`Resources/ExtraFiles.txt` is therefore loaded too (`FileManager::LoadExtraScenes`, after the
layers), not only copied, so one line brings the prefab and everything it uses. Other lines are
still copied as they are.

**What a publish does about packing is a setting, not a rule in the Packer.** `Projects -> Publish ->
Packer` holds `Pack on Debug`, `Pack on Develop`, `Pack on Deploy` and `Compress textures`, plus a
`Pack Resources` action that packs immediately with those settings. They are stored in the project's
`Config/Editor.settings` as `<Settings><Packer debug="" develop="" deploy="" compress=""/>` (Deploy on,
the other two off, compress on) and read back by `App::DeSerializeImp`; a settings file without the
node keeps the defaults.

The settings of the Android Build window (`AndroidPublishSettings`: name, icon, SDK levels,
orientation, ABI, deploy) are stored next to it as `<Android name="" icon="" minSdk="" maxSdk=""
orientation="" abi="" deploy=""/>` by `PublishManager::SerializeSettings`. `Save` and `Build` write the
file, `Cancel` drops the edits, and a project without the node gets the defaults. The icon is kept
relative to the project folder when it is in there; without one, or when the file is missing, the
publish uses the engine's `app.png`.

`PublishManager::PackerCommand` turns them into the Packer's command line: `--pack` when the setting
for the config being published is on (and always for the `Pack Resources` action), `--no-compress`
when the textures should ship as they are. `Packer::Publish` no longer decides by config or by a
missing pak - `wantPack` is `--pack` or the pack-only mode, and a skipped pack logs which pak it
ships and warns when there is none.

The importer has its own switch, `ImportData.CompressTextures`, on the Import dialog: the editor
appends `-tex none` to the Import command line when it is off. It is deliberately not tied to the
publish setting - one import may have to keep the source images while the next publish still packs
compressed, and the other way round.

`Packer::WebPublish` is the web path: it runs `emcmake cmake -S . -B
./Intermediate/Web -DTK_PLATFORM=Web -DCMAKE_BUILD_TYPE=<cfg>` then `emmake cmake
--build ./Intermediate/Web` in the project directory, and copies
`Codes/Bin/<Project>.{html,js,wasm,data}` (plus `<Project>.worker.js` when the
installed emscripten emits a separate worker script -- current releases reuse the
main `.js`) into `Publish/Web`, together with a `Run.bat` that starts `emrun`.
The `PublishConfig` names map to `Debug` -> `Debug`, `Develop` ->
`RelWithDebInfo`, `Deploy` -> `Release`. **Packing is opt in**: `Packer.exe --pack`
packs before publishing, and a Debug or Develop publish without the flag ships the
pak already on disk, because most publishes during development are about the
binary and a 16 MB repack on each of them is time nobody gets back. Two cases pack
anyway - a `Deploy` publish, since that is the build that ships, and a publish
with no pak at all, since there would be nothing to run. Anything that must not
ship a stale pak (scripts, automation) passes `--pack` and stops thinking about
it.

The pak is identified by one hash. `Packer::WritePakHash` hashes the pak that
publishes this run - freshly packed or left over - with FNV-1a over the bytes, and
writes the result to `MinResources.pak.hash`, which `AndroidPublish` copies into
the assets beside the pak. The app compares it with the copy it keeps next to the
pak it unpacked (`CopyPakToDataPath` in `Codes/Platform/android_main.h`) and
re-copies only when the two differ, so a rebuild that produces the same pak does
not re-unpack 16 MB. Before this, the device copy was skipped whenever the file
existed, which pinned the first pak a package name ever wrote and made every later
publish invisible on the device.


`Packer::AndroidPublish` is the Android path: it packs, copies `MinResources.pak`
into `Android/app/src/main/assets`, rewrites `Android/app/build.gradle` from the
template (namespace, app name, `minSdkVersion`, orientation, ABI), replaces the
launcher icons under `Android/app/src/main/res`, runs the Gradle wrapper from
`Android/`, and copies the produced `app-{debug,release}.apk` to
`Publish/Android/<AppName>_{debug,release}.apk`. The wrapper is started through
the platform shell -- bare `gradlew` on Windows (cmd.exe resolves it from the
working directory) and `sh ./gradlew` elsewhere, because a checkout made on
Windows carries no exec bit and `./gradlew` then fails with "Permission denied".
With `m_deployAfterBuild` the packer installs and starts the APK with `adb` from
`$ANDROID_HOME/platform-tools` (`ANDROID_SDK_ROOT` is accepted as a fallback
name); the binary is named `./adb` off Windows, since `posix_spawnp` does not
search the working directory the way cmd.exe does.

The native half is Gradle's `externalNativeBuild`, so the toolchain comes from
the SDK rather than from the desktop build: AGP 8.1.1 wants JDK 17, NDK
25.1.8937393 (what AGP 8.1 picks when none is pinned) and CMake 3.22.1.
`Templates/Game/Android/app/jni/CMakeLists.txt` resolves the engine root from the
`TOOLKIT_DIR` cache variable, the `TOOLKIT_DIR` environment variable, or
`Path.txt` in the per-user config directory (`%APPDATA%` on Windows,
`$XDG_CONFIG_HOME` / `~/.config` elsewhere) -- the same order the project's own
`CMakeLists.txt` uses. Gradle passes no `-D` for it, and the file reads
`CMAKE_HOST_WIN32` rather than `WIN32` because the Android build cross compiles
from the host.

Two toolchain constraints worth knowing before changing the SDK levels: the NDK
ignores the template's `-DANDROID_APP_PLATFORM=android-19` (the modern
`ANDROID_PLATFORM` decides, and AGP fills it from `minSdkVersion`), and
`TKOpenGL::SetObjectLabel` calls `glObjectLabel` directly on Android, which the
NDK only declares from API 24 (GL ES 3.2) -- a `minSdkVersion` below 24 fails at
link time.

The packer process itself is headless (`RenderSystem::UseNullBackend()` plus the
dummy SDL video driver), which is why `RenderSystem::AddRenderTask` drops its
tasks there -- the HDRI bake a scene load schedules used to fault while packing.
A Debug packer cannot pack the same scenes: `Framebuffer::SetColorAttachment`
asserts on a render target with no GPU data, which every null backend target has.

### 11.3 Launcher (`Utils/Launcher/`)
Project browser / entry point (ImGui-based GUI). Links SDL2, imgui, ToolKit,
reuses Editor types. Publishes its own icon the same way the editor does: the
blue artwork `app_big_blue.png` on Linux and `app_blue.ico` compiled into
`Launcher.exe` by `Utils/Launcher/Launcher.rc` on Windows, both through the one
`PlatformHelpers::UpdateAppIcon()` helper -- see Section 9.6.

A project's card shows `<workspace>/<project>/thumbnail.png` when that file
exists and `/splash.png` otherwise (cached per project in `m_thumbnailCache`).
The editor writes it with the `SaveThumbnail` console command:
`SaveProjectThumbnail()` (`Editor/Source/ProjectThumbnail.*`) reads the image the
active viewport was last drawn into -- the resolved texture when the viewport is
multisampled, the one the editor shows -- back in a render task, and the task's
callback takes that image through a flip (GL hands the pixels back bottom up), a
center crop and a scale to `ProjectThumbnailSize` (512) before writing the PNG.
When `RenderSystem::IsGammaCorrectionNeeded()` reports that the backbuffer is not an
sRGB capable format, the task first runs `GammaTonemapFxaaPass` over the image, gamma
only (the scene render path already tonemapped and a thumbnail has no use for FXAA),
because the editor then leaves gamma out of the scene render path and lets the ImGui
backend encode the whole frame. That pass encodes in place, so it works on a copy and
the viewport image stays untouched.
Reading in a render task is what makes it a one shot command: the pixels are only
reachable while the graphics context the engine renders with is current.

Settings: the launcher reads the user config dir only -- `Engine.settings` before the
window is created, so the renderer comes up with the user's FPS / HDR / MSAA values,
`DarkTheme.settings` for the ImGui style, and `Workspace.settings` for the workspace
root, the active project and the project list (`RefreshProjects`). It deliberately
does **not** read the project's `Config/Engine.settings`: `Workspace::Init(false)`
skips the `DeSerializeEngineSettings()` inside the workspace deserializer, because
that file describes an editor session (the plugins to load, that project's graphics
settings) and the launcher has no surface for either. It never assigns
`PluginManager`'s platform hooks -- `LoadModule`, `FreeModule`, `GetFunction`,
`GetCreationTime`, set by `Editor/Source/main.cpp` -- so a project plugin list
reaching the `PluginManager::Init()` call in `Main::PostInit` used to abort on an
empty `std::function` (`std::bad_function_call`). `PluginManager::Load` now checks the
hooks before it uses them: it names the missing ones in a `TK_ERR` and raises
`TK_ASSERT_ONCE`, so a host that forgets the assignment gets a message in debug builds
and a skipped plugin in release builds instead of an anonymous abort.

---

## 12. Build & Run

### 12.1 Build deps
```bash
cd /path/to/GDTK
python3 BuildScripts/build_dependencies.py
```

Use `--configs Debug Release` (default), `--skip-assimp` / `--skip-imgui` to
drop deps you do not need right now, and `--clean` to wipe
`Dependency/Intermediate/<Platform>/` before configuring. The script is
cross-platform: on Windows it uses the Visual Studio generator when `cl.exe` is
reachable and falls back to `Ninja` otherwise; on Linux it picks `Ninja` or
`Unix Makefiles`.

The dependency build produces **flat** output names for assimp — `assimp.lib` /
`assimpd.lib` and `assimp.dll` / `assimpd.dll` (Debug vs Release split is via
`CMAKE_DEBUG_POSTFIX=d`). This is enforced from the wrapper in
`Dependency/CMakeLists.txt` (overrides `assimp` target's `OUTPUT_NAME` /
`ARCHIVE/LIBRARY/RUNTIME_OUTPUT_NAME` after `add_subdirectory`); assimp's own
CMake is NOT modified. The flat name is what the Import tool links
against (`assimp.lib` / `assimpd.lib` in `AdditionalDependencies`), and it is
stable across MSVC toolsets (vc142 / vc143 / vc145 all produce the same name).
Upstream assimp's compiler-suffixed name (`assimp-vc143-mt.lib`) is no longer
emitted into the dependency output directory.

**Basis Universal is the one dependency that builds a different library per
platform** (`Dependency/basis_universal`, submodule pinned to the `v2_50` tag of
the `Oyun-Teknolojileri` fork). Upstream ships a single static archive,
`basisu_encoder`, and it already contains `transcoder/basisu_transcoder.cpp`, so
a desktop build links that one archive and gets the KTX2 transcoder and the GPU
texture encoder together — there is no second archive, and no way to end up with
two copies of the `basist` symbols inside `libToolKit`. Web and Android build a
transcoder-only target from `transcoder/basisu_transcoder.cpp` directly in
`Dependency/CMakeLists.txt`; the encoder is a host tool feature and never enters
a game payload. `BASISU_ZSTD=OFF` (desktop) and `BASISD_SUPPORT_KTX2_ZSTD=0`
(everywhere) keep basisu's bundled zstd out of the tree: `ToolKit` already links
zstd through minizip, the pak applies zstd to every entry, and a second copy of
`ZSTD_*` inside one shared library is a duplicate symbol error on MSVC. The
define travels through the imported target's INTERFACE definitions because
`transcoder/basisu_transcoder.h` reads it at class-layout level, so a consumer
built with the header default (1) would disagree with the archive about the KTX2
classes. The CLI and the examples stay out of ALL and their runtime output is
redirected, so building one never writes into the submodule working tree.

### 12.2 Build engine + tools

**Cross-platform (recommended):**
```bash
# One command — configures, builds, installs shared deps
python3 BuildScripts/build_gdtk.py --configs Debug
```

**Manual cmake:**
```bash
cmake -S . -B Intermediate/Linux/Debug -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build Intermediate/Linux/Debug --parallel $(nproc)
cmake --install Intermediate/Linux/Debug --prefix .
```

All binaries and shared dependencies land in `Bin<Config>/` (e.g. `BinDebug/`).
After `cmake --install`, the directory is self-contained — `$ORIGIN` RPATH
covers every shared library.

**Windows:** same `build_gdtk.py` command. From a VS developer prompt (or when
`cl.exe` is resolvable via `vswhere`) it picks the matching Visual Studio
generator automatically; otherwise Ninja. With the MSVC generator the
solution/projects are generated under `Intermediate/Windows/` and can be
opened in Visual Studio from there. There is no checked-in `ToolKit.sln`.

**Windows pitfall -- a Low integrity label on the checkout.** Windows starts a
process at Low integrity when the image it runs carries a Low mandatory
integrity label, and a Low integrity process may only write inside the Low
labelled tree. When the checkout is labelled that way (the DSH sandbox labels
its workspace, so everything under it, including `Bin<Config>/`, does), every
binary built here inherits it: the editor runs Low, writes inside the checkout
(such as `BinDebug/Log.txt`) and is refused with `Permission denied` anywhere
else -- a project's `Config/Editor.settings`, a thumbnail, a plugin build into
the project. That is an environment condition, not a code or an ACL problem:
`icacls <path> /setintegritylevel (OI)(CI)Medium /T /C` raises the label of the
output folder so new builds inherit Medium again, and a copy of the same
executable placed outside the labelled tree runs Medium as expected.

### 12.3 First run
Editor asks for a workspace dir (e.g. `C:\Users\Cihan\Documents\TK-Workspace`). It writes to `%appdata%/ToolKit/Config/`. Delete that folder to reset.

### 12.4 Create project
Menu bar -> New project (name must be ASCII alphanumeric, no whitespace).

### 12.5 In project
VSCode opens `Workspace/Project/Codes` with template code. `F7` in VSCode compiles, "Build" button in editor also compiles, "Play" runs simulation in editor, attach VSCode to ToolKit for debugging.

### 12.6 CMake
Top-level `CMakeLists.txt` requires CMake >= 3.16 and pins C++17
(`CMAKE_CXX_STANDARD 17`) for every target. `TK_PLATFORM` is auto-detected
(Windows/Linux/Mac), and `EMSCRIPTEN` is checked first so a web configure is
classified as `Web` rather than `Linux` (the emscripten platform module reports
`UNIX=1`, `WIN32=0`). Prebuilt dependencies are consumed via
`find_package(<dep> REQUIRED CONFIG)` against wrapper configs
(`Dependency/Config/*-config.cmake`) that `build_dependencies.py` stages
under `Dependency/Intermediate/<Platform>/<Config>/<dep>/`. Engine binaries
are installed into `Bin<Config>/` via `cmake --install ... --prefix .`.

`build_gdtk.py`'s dependency gate keys off that same wrapper set: a config
whose tree is missing any staged `<dep>/<dep>Config.cmake` counts as stale,
and the script re-runs `build_dependencies.py` before configuring. The gate
reads `Dependency/Config/`, so adding a dep there needs no gate change --
a hand-written artifact list (the gate used to spot-check SDL2 only) let the
`basisu` addition through and surfaced instead as
`Could not find a package configuration file provided by "basisu"` during
the engine configure.

The root file is written to be usable as a subproject (`add_subdirectory`), which
is what the web path does: every source/build path in it is expressed with
`CMAKE_CURRENT_SOURCE_DIR` / `CMAKE_CURRENT_BINARY_DIR`, not `CMAKE_SOURCE_DIR`.

### 12.7 Web build (Emscripten)

There is no prebuilt web engine: emscripten artifacts cannot be shared with the
desktop `Bin<Config>/` libraries, so a web build compiles everything in one
toolchain pass and links one `.wasm`.

```
project CMakeLists (TK_PLATFORM=Web)
  add_subdirectory(${TOOLKIT_DIR})        engine root, EMSCRIPTEN branch
    add_subdirectory(Dependency)          minizip + zstd + basisu transcoder (static)
    add_subdirectory(ToolKit)             engine as a STATIC library
  add_subdirectory(Codes)                 game executable, -sUSE_SDL=2
```

- `Dependency/CMakeLists.txt` keeps a web branch that builds only `minizip`, the
  `zstd` it fetches and the Basis Universal transcoder target (SDL2 comes from
  the emscripten port, imgui / assimp / the basisu encoder are desktop-only), and
  returns before the SDL2/assimp/imgui subprojects.
- `ToolKit/CMakeLists.txt` builds `ToolKit` as a STATIC library on emscripten and
  carries `-pthread` on its PUBLIC compile/link interface, so the game inherits
  the threaded ABI. The engine, editor, workspace helper and CLI tools are not
  built for web (the root file guards them with `if(NOT EMSCRIPTEN)`).
- The game project adds a `TK_WEB` branch to its `Codes/CMakeLists.txt`: it sets
  `CMAKE_EXECUTABLE_SUFFIX ".html"`, links `TK::ToolKit`, pulls SDL2 in with
  `-sUSE_SDL=2`, preloads `Config@Config` and `MinResources.pak@MinResources.pak`,
  and passes the bundle flags (`-sMIN/MAX_WEBGL_VERSION=2 -sFULL_ES3
  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=268435456 -sSTACK_SIZE=1048576
  -sPTHREAD_POOL_SIZE=8`, `--shell-file Codes/Bin/shell_minimal.html`). When
  `MinResources.pak` is absent it falls back to preloading the loose `Resources`
  folder and warns, so a bare `cmake --build` still produces a runnable bundle.
- `-sPTHREAD_POOL_SIZE` has to cover every thread the engine spawns (the web
  branch of `WorkerManager` allocates two frame plus two background workers, plus
  audio and render system threads). A smaller pool logs "thread pool is
  exhausted" and can deadlock.

Build and publish:

```bash
# What Packer::WebPublish runs, from the project directory:
emcmake cmake -S . -B ./Intermediate/Web -DTK_PLATFORM=Web -DCMAKE_BUILD_TYPE=Debug
emmake cmake --build ./Intermediate/Web
```

In the editor: File -> Publish with platform `Web` and config `Debug` or
`Develop` (RelWithDebInfo). In a terminal: write `PublishArguments.txt` with
platform `0` and config `0` (Debug) / `1` (Develop) and run `Packer.exe` from
`Bin<Config>/` (its `../Resources/Engine` must resolve, which is how the engine
finds its default resources). Everything lands in the project's
`Publish/Web/`: `<Project>.html`, `.js`, `.wasm`, `.data` and `Run.bat`.

Serving: the bundle is built with pthreads, so it needs a cross origin isolated
context (`Cross-Origin-Opener-Policy: same-origin` and
`Cross-Origin-Embedder-Policy: require-corp`). `emrun` sets both; a plain static
file server or `file://` does not, and the page then fails on `SharedArrayBuffer`.

A standalone build has no editor to choose a startup scene, so the game's
`Main.cpp` has to load one itself (`Game::OnPlay` logs "no current scene to
play." otherwise); the game's `Config/Web/Engine.settings` has to be in the
current serialized format (`<Settings version="v0.5.0">` with `<Object Cl="...">`
blocks) or the engine reports "No settings node found" and boots on defaults.

---

## 13. Coding Style Reminders (cross-ref: ~/.mavis/memory/programming-rules.md)

When writing/editing any `.h`/`.cpp` in this repo:

- Comments and identifiers: **English only**, **ASCII only** (no Turkish, no emoji). If I find non-ASCII I MUST fix it and tell you.
- Members: `m_mymember` (lowercase, no underscore prefix aside from the leading `m_`).
- Functions: `MyLittleFunction()`.
- Struct members: `mystructmember` (lowercase, no `m_` prefix).
- Comments: `/** doc */` doxygen style for declarations.
- `if/for/while`: **always** open a brace on the next line. **Never** write a one-liner.
- No code duplication — if I see the same logic twice, I refactor.
- C++ standard observed in deps: C++11/14 (assimp draco = cxx_std_11, googletest = cxx_std_14).

---

## 14. Quick File Lookup

| What | File |
|---|---|
| Global access | `ToolKit/Source/ToolKit.h` |
| Engine settings | `ToolKit/Source/EngineSettings.h` |
| Cpu profiler, `TK_PROFILE_*` | `ToolKit/Source/Profiler.h` |
| Stats, gpu debug groups, pass gpu timing | `ToolKit/Source/Stats.h` |
| Averaged stats / pass rows for a stats panel | `ToolKit/Source/StatsSampler.h` |
| Render system | `ToolKit/Render/RenderSystem.h` |
| Renderer | `ToolKit/Render/Renderer.h` |
| Pass base | `ToolKit/Render/Pass.h` |
| Forward scene path | `ToolKit/Render/ForwardSceneRenderPath.h` |
| Depth grid reduction shader (light, mesh and shadow caster culling) | `Resources/Engine/Shaders/depthGridFrag.shader` |
| Shadow casters nobody sees the shadow of | `ToolKit/Render/ShadowReceiverMask.h` |
| Game renderer | `ToolKit/Render/GameRenderer.h` |
| Backend iface | `ToolKit/Render/IGraphicsBackend.h` |
| GL backend | `ToolKit/Render/OpenGL/GLBackend.h` |
| Vulkan backend | `ToolKit/Render/Vulkan/VulkanBackend.h` |
| Resource base | `ToolKit/Resources/Resource.h` |
| Resource manager | `ToolKit/Resources/ResourceManager.h` |
| Mesh | `ToolKit/Resources/Mesh.h` |
| Material | `ToolKit/Resources/Material.h` |
| Shader | `ToolKit/Resources/Shader.h` |
| GpuProgram | `ToolKit/Render/GpuProgram.h` |
| Framebuffer | `ToolKit/Render/Framebuffer.h` |
| Viewport | `ToolKit/Source/Viewport.h` |
| Entity | `ToolKit/Entities/Entity.h` |
| 2D UI surfaces (Surface, Button), canvas, UI manager | `ToolKit/UI/Surface.h`, `ToolKit/UI/Canvas.h`, `ToolKit/UI/UIManager.h` |
| UI text entity and its glyph atlas | `ToolKit/UI/Text.h`, `ToolKit/UI/FontAtlas.h` |
| Editor side of the text (selection box) | `Editor/Entities/UI/EditorText.h` |
| Reflection probe entity | `ToolKit/Entities/ReflectionProbe.h` |
| Node | `ToolKit/Source/Node.h` |
| Component | `ToolKit/Components/Component.h` |
| Scene | `ToolKit/Resources/Scene.h` |
| Convex collision shapes | `Modules/CollideAndSlide/Source/ConvexShape.h` |
| GJK / EPA / convex sweep | `Modules/CollideAndSlide/Source/ConvexCollision.h` |
| Collide and slide solver | `Modules/CollideAndSlide/Source/CollideAndSlide.h` |
| Static / kinematic body component | `Modules/CollideAndSlide/Source/PhysicsBodyComponent.h` |
| Kinematic character controller | `Modules/CollideAndSlide/Source/CharacterController.h` |
| Threads / Worker | `ToolKit/Source/Threads.h` |
| Editor app | `Editor/Source/App.h` |
| Animation resource / tracks / player | `ToolKit/Resources/Animation.h` |
| Key interpolation modes + sampling math | `ToolKit/Resources/KeyInterpolation.h` |
| Undoable editor actions (incl. key edits) | `Editor/Source/Action.h` |
| Dope sheet editor (view + window) | `Editor/UI/View/DopeSheetView.h` |
| Editor renderer | `Editor/Render/EditorRenderer.h` |
| RenderDoc capture core (compiled into the engine, any host) | `Modules/RenderDoc/Source/RenderDocCapture.h` |
| RenderDoc editor glue (commands, menu, capture directory) | `Modules/RenderDoc/Editor/RenderDocModule.h` |
| RenderDoc in-application API header (vendored) | `Modules/RenderDoc/ThirdParty/renderdoc_app.h` |
| Editor API for modules and games (console commands, console output, Modules menu, Add menus, debug draw, owners) | `Editor/Source/EditorApi.h` |
| Module contract (what a `Module.cmake` declares) | `CMake/ToolKitModules.cmake` |
| Editor half of a game (plugin build only) | `Templates/Game/Codes/Editor/GameEditor.h` |
| Frame capture request hook (game code) | `ToolKit/Source/FrameCapture.h` |
| Capture and its report tool (capture -> .rdc -> json / markdown / PNGs) | `Modules/RenderDoc/README.md` |
| Baked probe data (dense bake grid + `.pbs` brick pool format) | `ToolKit/Resources/ProbeVolume.h`, `ToolKit/Resources/ProbeBrickPool.h` |
| Static triangle BVH (binned SAH; baker, triangle queries) | `ToolKit/Source/TriangleBvh.h` |
| Probe zones (which probes an object may read) | `ToolKit/Entities/ProbeZone.h`, `StampProbeZones` in `ToolKit/Resources/ProbeBrickPool.h` |
| Probe bake entry point (snapshot, BVH, path tracer) | `Modules/LightProbeBake/Source/LightProbeBake.h` |
| Lightmap bake (unwrap, pack, trace, filter, apply) | `Modules/LightProbeBake/Source/LightmapBake.h` |
| GPU (Vulkan / GL 4.3 compute) bake tracer and its context | `Modules/LightProbeBake/Source/GpuPathTracer.h` |
| GPU tracer devices, Vulkan device choice | `Modules/LightProbeBake/Source/GpuTraceDevice.h`, `GpuVulkan.cpp` |
| GPU tracer kernels (GLSL, shared by both APIs) | `Modules/LightProbeBake/Shaders/GpuTrace.comp` |
| Lightmap file format (`.lmp`) | `ToolKit/Resources/LightmapData.h` |
| Lightmap runtime component / scene bake settings | `ToolKit/Components/LightmapComponent.h`, `ToolKit/Source/LightmapSettings.h` |
| Editor lightmap bake runner | `Editor/Source/LightmapBaker.h` |
| Probe refinement (varying density levels, written into the pool) | `Modules/LightProbeBake/Source/ProbeRefine.h` |
| Probe placement voxel grid (surface, open, interior) | `Modules/LightProbeBake/Source/ProbeVoxels.h` |
| Open work collected from the retired plan docs | `gdtk-overview.md` 16 |
| Host / platform glue (exec paths, shortcuts, app icon, local time) | `ToolKit/Common/PlatformHelper.h`; the engine reaches it only through host assigned hooks (`SetLocalTimeFn`, `SetEngineBuildStampFn`, `PluginManager` module hooks), see AGENTS.md "Platform-Specific Code" |
| Workspace (project and workspace management) | `Modules/Workspace/Source/Workspace.h` |
| Build deps | `BuildScripts/build_dependencies.py` |
| Dep wrapper (assimp name fix, output dirs) | `Dependency/CMakeLists.txt` |
| KTX2 container parse + transcode (Basis Universal) | `ToolKit/Resources/Ktx2Texture.h` |
| KTX2 encoding (host tools only) | `ToolKit/Resources/TextureCompression.h` |
| Compressed format list + level layout | `ToolKit/Source/Types.h` (`CompressedFormat`, `TextureLevel`) |
| Solution (generated by CMake, not checked in) | `Intermediate/<Platform>/<Config>/GDTK.slnx` |

---

## 15. First Reads in Any New Session

Before changing anything, open these in order:
1. `ToolKit/Source/ToolKit.h` — manager layout (the `Main` singleton is the map of the engine).
2. The relevant subsystem header for the task (e.g. `RenderSystem.h`, `Material.h`, `Scene.h`).
3. The corresponding `.cpp` in the same folder (use `Get-ChildItem -Filter *.cpp` if the impl file is named differently from the header).
4. If touching the editor: `Editor/Source/App.h` + the relevant `Editor/Editor*.h`.
5. If touching shaders: matching `.shader` file in `Resources/Engine/Shaders/`.

---

## 16. Pending Work (folded from the retired plan docs)

The per feature plans were retired once their work landed. What they still listed as open is collected
here, so a later session does not have to reintroduce a plan file to find it.

**Dope sheet.** Auto key writing and skeleton / bone rows; every other phase of the sheet is in (see
9.7 for what it does today).

**Editor only entities in a game pick.** A camera entity carries a gizmo mesh in an editor build, so a
game plugin that picks in PIE can hit the editor's representation of its own camera where the standalone
scene has nothing to hit (the third person camera boom did exactly that). `PickObject`'s
`includeEditorOverlays` flag covers the billboards; what is missing is a marker on editor only entities
and a pick that leaves them out for the whole PIE session. Not started, the plugins work around it.

**Animation interpolation.** Free mode (`KeyInterp::Free` with a per key `m_inTangent` / `m_outTangent`),
draggable handles in the curve view (read only today), and loop seam tangents, which need a loop flag on
`Animation` first. Everything else landed: `Stepped` / `Linear` / `Smooth` / `Flat`, `ResolveSegment`,
auto tangents, four component rotation sampling, the file format that carries the mode, the
`Interpolation` menu, the key shapes and the `New key` combo.

**Parameter animation.** `EnvironmentComponent` (`Intensity`, `Fade`, `Size`, `CaptureFar`) and `Light`
(`ShadowBias`, `BleedingReduction`) keep plain `{...}` hints, so they are not `animatable` and get no
diamond. A parameter track on a material that several entities share has no warning yet, and the diamond
menu has no `Show in Dope Sheet`. Optional: per channel parameter rows in the curve view, and parameter
tracks that follow a clip fade (`ApplyParamTracks` gets no blend factor today).

**Diffuse GI / probe volume.** The sparse brick pool replaced the dense `.pgi` path: the bake packs
`ProbeBrickPool` and the forward pass samples the bordered slabs through the indirection (see 6.3 and
`light-probe-apv-plan.md`). The voxel placement pushes a probe in or beside geometry at most half a cell
and 0.5 m into the open on its own side and drops it otherwise (see 6.3). Denoising can still lift some
probes sealed in a closed room. The lookup is the plain normal offset plus trilinear over the covered
corners (see 6.3); inner corners and walls thinner than the lattice still leak by design, and the
fine detail there is planned to come from a lightmap, with the refinement as the probe side answer. A bake
still carries no settings hash, so an out of date bake looks current, and there is no fit to selection
or probe budget. The Vulkan pool path is written but this tree is configured with `TK_VULKAN=OFF`, so
it has not been run on a device. The pool carries DC and L1 (version 3); L2 is baked on request but
not uploaded. Contact dimming (`BakeVisibility`) was removed with the L1 term. Phase 5 (dynamic probes) is untouched.

**Texture compression.** Phases 0-4 shipped (see 5.2, 6.3 and 11). Open: the forced RGBA32 fallback was
never exercised on desktop GL, there is no visual matrix for checker / arrow / normal / alpha cutout
textures, per slot quality and UASTC RDO are not exposed (one global import quality), and
`EngineSettings` has no compression block.
