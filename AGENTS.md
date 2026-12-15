# GDTK Coding Standards

This file defines the coding standards for the GDTK / ToolKit project. All code, comments, and documentation must follow these rules.

---

## Language & Character Set

- **English only** - all code, comments, variable names, documentation, and strings must be in English.
- **ASCII 128 only** - files must contain only ASCII characters (0-127). No Unicode, no non-English characters, no special symbols outside ASCII range.

---

## Code Style

### Formatting (.clang-format rules)

- Style: Microsoft-based
- Brace style: Allman (braces on their own line)
- Indentation: 2 spaces (tab width = 1)
- Column limit: 120 characters
- Pointer alignment: Left (`T* var`, not `T *var`)
- Namespace indentation: All (fully indented nested namespaces)
- C++ standard: C++17
- Bin pack arguments/parameters: false (one parameter per line)

### Naming Conventions

| Element              | Convention               | Example                     |
|----------------------|--------------------------|-----------------------------|
| Member variables     | `m_memberName`           | `m_node`, `m_components`     |
| Private/internal     | `_underscorePrefix`      | `_parentId`, `_prefabRoot`  |
| Class macros         | `TKDeclareClass`, `TKDeclareParam` | `TKDeclareClass(Entity, Object)` |
| API exports          | `TK_API`                 | `class TK_API Entity`       |
| Smart pointers       | `MakeNewPtr<T>()`        | `MakeNewPtr<Mesh>()`         |
| Base class calls     | `Super::Method()`        | `Super::NativeConstruct()`  |

### Class Structure

```cpp
class TK_API ClassName : public BaseClass
{
 public:
   ClassName();
   virtual ~ClassName();

   // Public methods
   void PublicMethod();

 protected:
   virtual void ProtectedMethod();
   virtual void AnotherProtected();

 public:
   // Public members
   int m_publicMember = 0;

 protected:
   // Protected members
   int m_protectedMember = 0;

 private:
   // Private members
   int m_privateMember = 0;
};
```

---

## Header Conventions

1. License header (copyright notice)
2. `#pragma once`
3. Docstring: `/** @file ClassName.h ... */`
4. System includes (alphabetically grouped)
5. Local includes
6. `namespace ToolKit { ... }`
7. Code

**Example header structure:**

```cpp
/*
 * Copyright (c) 2019-2025 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, please visit [otyazilim.com].
 */

#pragma once

/**
 * @file Entity.h Header for Entity
 */

#include "ToolKit.h"
#include "Types.h"

namespace ToolKit
{

  class TK_API Entity : public Object
  {
   public:
     TKDeclareClass(Entity, Object);

     Entity();
     virtual ~Entity();

     void NativeConstruct() override;

     /** Returns the parent entity if any exist. */
     EntityPtr Parent() const;

    public:
     TKDeclareParam(String, Name);
     Node* m_node;

   private:
     ComponentPtrArray m_components;
  };

} // namespace ToolKit
```

---

## Comments

- All comments must be in **English only**.
- Use Javadoc style for function documentation:
  ```cpp
  /** Returns the bounding box of the entity. */
  const BoundingBox& GetBoundingBox(bool inWorld = false);

  /**
   * Remove the given component from the components of the Entity.
   * @param componentId Id of the component to be removed.
   * @return Removed ComponentPtr. If nothing gets removed, returns nullptr.
   */
  ComponentPtr RemoveComponent(ClassMeta* Class);
  ```
- Section separators: `////////////////////////////////////////`

---

## File Organization

### Include Order

```cpp
// 1. Related header (implementation file only)
#include "Entity.h"

// 2. Project headers
#include "AABBTree.h"
#include "Animation.h"

// 3. System headers
#include <vector>
#include <string>

// 4. Third-party headers (with priority grouping via .clang-format)
#include "glad/gl.h"
```

### File Naming

- Header files: `ClassName.h`
- Implementation: `ClassName.cpp`
- Match class name to file name exactly.

---

## General Rules

1. **No magic numbers** - use named constants.
2. **No `using namespace` in headers** - always fully qualify names.
3. **Const correctness** - mark parameters and methods `const` where applicable.
4. **Override specifier** - always use `override` for overridden virtual methods.
5. **RAII** - use smart pointers (`std::shared_ptr`, `MakeNewPtr<T>()`) for dynamic allocation.
6. **No raw `new`/`delete`** - use `MakeNewPtr<T>()` and `SafeDel(obj)`.
7. **Header-only when possible** - simple template classes can be header-only.
8. **Serialization** - implement `SerializeImp` and `DeSerializeImp` for serializable classes.
9. **Thread safety** - mark thread-unsafe members and document mutex usage.
10. **No platform `#ifdef` in engine, module or editor code** - see "Platform-Specific Code" below.

---

## Platform-Specific Code

Engine, module and editor sources never branch on the platform themselves. A line such as

```cpp
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
```

does not belong in `ToolKit/Source`, `ToolKit/Render`, `Modules/*` or `Editor/`, whether it tests `_WIN32`,
`TK_WIN`, `__linux__`, `__ANDROID__` or `__EMSCRIPTEN__`. Platform code lives in exactly one place and is reached
through a hook.

### Where it goes

1. **The implementation** goes into the platform layer, `ToolKit/Common/Win32Utils.h` and
   `ToolKit/Common/LinuxUtils.h`, as a `PlatformHelpers::` function with the same signature in both. Callers include
   `ToolKit/Common/PlatformHelper.h`, which is the only file that picks one of the two.
2. **The engine** declares a hook for it - a function pointer or `std::function` plus a setter - and calls only the
   hook. It never includes the platform layer.
3. **The host** (`Editor/Source/main.cpp`, a game's `Main.cpp`, Packer, Launcher) assigns the hook from
   `PlatformHelpers` in its startup, next to the hooks already there.
4. **A hook nobody assigned** either has a portable fallback, or reports itself by name (`TK_ERR` plus
   `TK_ASSERT_ONCE`) instead of calling an empty function.

### Examples in the tree

| Hook | Engine side | Platform side | Assigned by |
|---|---|---|---|
| Local time | `SetLocalTimeFn` / `GetLocalTimeStamp` (`ToolKit.h`) | `PlatformHelpers::ToLocalTime` | `Editor/Source/main.cpp` |
| Engine build stamp | `SetEngineBuildStampFn` / `GetEngineBuildStamp` | `PlatformHelpers::GetModuleBuildStamp` | `Editor/Source/main.cpp` |
| Plugin loading | `PluginManager::LoadModule`, `FreeModule`, `GetFunction`, `GetCreationTime` | `PlatformHelpers::TKLoadModule` and friends | `Editor/Source/main.cpp` |
| Platform console | `Logger::SetPlatformConsoleFn` | `PlatformHelpers::OutputLog` | `Editor/Source/main.cpp` |

`GetLocalTimeStamp` shows the fallback: without the hook it returns the seconds since the epoch, which still sorts
and is still unique per second, so a game host that never assigns it still gets usable file names.

### Allowed exceptions

- `ToolKit/Source/Platform.h`, which defines the platform macros themselves (`TK_WIN`, `TK_API`, export rules).
- Choosing a graphics API or a third party header that only exists on one platform, where there is no behaviour
  to hook (for example which GL loader header to include).

### Existing code

Some `#ifdef`s predate this rule (`Modules/RenderDoc`, `Modules/LightProbeBake`, `Util.h`, a few editor
headers). They are debt to migrate when the file is touched next, not precedent: copying one is how the rule gets
broken. Before writing a new `#ifdef`, look for a `PlatformHelpers` function that already does the job, and add one
to both platform headers when none does.

---

## Version Control (Git)

1. **Never commit without being asked.** Writing code, editing files and running builds is the
   agent's job; `git commit` is not. A commit is made only when the user asks for that commit in
   the current task ("commit this", "komitle"), and only for the work the user pointed at. When a
   chunk of work is finished, report what changed and let the user decide when it becomes a commit.
   
   **Ask first, and once per chunk of work.** When a piece of work is done, say what changed and wait
   for the user to answer before running `git commit` - even if an earlier commit in the same session
   was requested. One request covers one commit: a fix that turns out to need three more edits is still
   one chunk, so either fold the extra work into a single commit or ask again. Committing each
   intermediate step leaves a trail of five commits for one change, which is the thing this rule exists
   to prevent.
2. **Staging counts as committing.** Do not run `git add` on its own either: staging is only done
   as part of a commit that was requested.
3. **No history rewriting on the agent's own initiative.** `git reset`, `git rebase`,
   `git commit --amend`, `git checkout -- <file>`, `git restore`, `git stash` and `git push` are
   run only when asked. Pushing is a separate request from committing: "commit" never means "push".
4. **Read-only git stays free.** `git status`, `git diff`, `git log`, `git show`, `git blame` and
   `git ls-files` are how the agent inspects the repository; use them freely.
5. **When a commit is requested**, follow the style already in the log: a `type(scope): subject`
   first line (`feat:`, `fix(editor):`, `chore(logs):`, ...), then a body explaining why the change
   was needed and what it does. Mention a `gdtk-overview.md` update in the message when one was
   made (see "Documentation Maintenance").
6. **Report the state afterwards**: commit hash, subject, files, and whether anything is still
   uncommitted or unpushed.

---

## Enforcement

- All rules in this file are enforced via Visual Studio's built-in formatter
  (driven by `.clang-format` at the repo root) and code review.
- Non-ASCII characters found in files must be reported and fixed.
- Non-English comments must be reported and fixed.
- **Formatting**: Visual Studio picks up the project's `.clang-format`
  automatically. After editing any C/C++ file the agent must trigger
  "Format Document" (Ctrl+K, Ctrl+D) on the touched file(s) -- VS's
  built-in clang-format is the formatter, no extra tooling required.
  Apply per-file, not per-folder, to keep diffs tight.
  - Edit > Advanced > "Format Document" applies the project rules to the
    active file. Configure "Format on Save" under
    Tools > Options > Text Editor > C/C++ > Formatting if desired.

---

## Pass / PassRequirements Conventions

A pass is a single step in the render pipeline (bloom downsample, gamma tonemap,
forward opaque draw, etc.). Passes declare **what they need** via `PassRequirements`
and `Renderer::ApplyRequirements` does the actual binding in a deterministic order.
This replaces the older ad-hoc pattern of calling `renderer->SetTexture` /
`SetFramebuffer` / `BindProgram` from inside the pass.

### Rule of thumb

- **Declare, don't mutate.** A pass populates `m_requirements` in `PreRender()` (or in
  a callback like `onPreRender`) and then calls `ApplyRequirements(GetRenderer())`
  once. `Render()` itself becomes a pure draw call.
- **No manual `BindUniformBuffer` for slot 7 unless the pass does not use
  `ApplyRequirements`.** The descriptor-set binding for shared slots (slot 7 is the
  pass-specific UBO slot shared by Bloom, DoF, SSAO, SSR, gamma, outline, grid, gradient
  sky) is managed by `ApplyRequirements` reading `m_requirements.customUbos`.
- **Two full-quad passes per phase** when a pass uses two fragment shaders that
  must stay attached to their programs (e.g. Bloom's `m_downPass` + `m_upPass`).
  Sharing one quad across both phases let downsample state leak into the upsample draw.

### `PassRequirements` fields

| Field             | When to set                                                    |
|-------------------|----------------------------------------------------------------|
| `fragmentShader`  | Always (must be non-null before ApplyRequirements)             |
| `vertexShader`    | Always (must be non-null before ApplyRequirements)             |
| `program`         | Only if you already have a built `GpuProgramPtr` to reuse       |
| `frameBuffer`     | Where the pass writes color/depth                              |
| `clearBits`       | Color/depth/stencil mask -- defaults to `None`                  |
| `textures`        | Slot-indexed sampler bindings (`std::unordered_map<int, TexturePtr>`) |
| `semanticTextures`| Name-indexed sampler bindings (`std::unordered_map<String, TexturePtr>`). Resolved to slot AFTER program is bound -- safer than `textures` for unknown binding order. |
| `customUbos`      | Slot-indexed pass-specific UBO bindings (`std::unordered_map<int, UniformBuffer*>`) |
| `defines`         | `std::unordered_map<String, String>` of `#define`s applied to fragment shader before program build |
| `passState`       | Passive pipeline state (`RenderState` -- depth, blend override, stencil, scissor) |
| `scissorEnabled` / `scissor` | Per-pass scissor rectangle                          |

### Standard pass template (sub-pass pattern, like SSAOPass)

```cpp
// Pass.h
class TK_API MyPass : public Pass
{
 public:
  MyPass();
  void Render() override;
  void PreRender() override;
  void PostRender() override;

  // Optional: populate m_requirements in PreRender, override the default
  // Gather() that the base class calls.
  void GatherRequirements(PassRequirements& reqs) override;

 private:
  // Sub-passes are usually a FullQuadPass per phase. Two fragment shaders ->
  // two quad instances, each pinned to its own program in the constructor.
  FullQuadPassPtr m_subPass     = nullptr;
  FullQuadPassPtr m_subPass2    = nullptr;
  ShaderPtr       m_shaderA     = nullptr;
  ShaderPtr       m_shaderB     = nullptr;
};

// Pass.cpp
MyPass::MyPass() : Pass("MyPass")
{
  m_shaderA = GetShaderManager()->Create<Shader>(ShaderPath("a.shader", true));
  m_shaderB = GetShaderManager()->Create<Shader>(ShaderPath("b.shader", true));

  // Pin each quad to its own shader ONCE in the constructor (renderer not alive
  // yet is fine -- SetFragmentShader only stages the program, BindProgram is no-op).
  // Or do this once in PreRender if the renderer must be live.
  m_subPass  = MakeNewPtr<FullQuadPass>();
  m_subPass2 = MakeNewPtr<FullQuadPass>();
}

void MyPass::Render()
{
  // Each phase: build requirements, Apply, draw.
  PassRequirements reqA;
  reqA.fragmentShader = m_shaderA;
  reqA.vertexShader   = m_subPass->m_material->GetVertexShaderVal();
  reqA.program        = m_subPass->GetProgram();
  reqA.frameBuffer    = m_outputFramebuffer;
  reqA.customUbos[7]  = &m_passDataBuffer.GetBuffer();
  reqA.textures[0]    = m_inputTexture;

  ApplyRequirements(GetRenderer());
  m_subPass->Render();
}

void MyPass::PreRender()
{
  Pass::PreRender();
  // Update UBO data, decide which sub-pass runs, etc.
  m_passDataBuffer.m_data.someField = ...;
  m_passDataBuffer.Invalidate();
  m_passDataBuffer.Map();
}
```

### Common mistakes

1. **Setting a framebuffer in the quad's `m_params.frameBuffer` instead of the
   outer pass's `m_requirements.frameBuffer`.** The outer pass owns the destination;
   the quad just consumes it. With the Gather fallback `reqs.frameBuffer = m_params.frameBuffer`,
   this leaks old framebuffer state from a prior sub-pass call.
2. **Forgetting `Map()` after writing UBO data.** `Map()` only uploads when
   `m_invalid == true`. Call `Invalidate()` first or your UBO silently keeps
   last frame's data.
3. **Re-using one `FullQuadPass` for two fragment shaders.** Drift bugs (e.g. the
   downsample shader lingering into an upsample draw) come from this. Use one quad
   per shader.
4. **Calling `renderer->BindUniformBuffer(slot, ub)` from `onPreRender` when the
   pass uses `ApplyRequirements`.** Set `m_requirements.customUbos[slot] = ub` instead
   and let Apply stage the descriptor set.
5. **Implicit sampler binding via material's diffuse texture when the shader binds a
   different sampler name.** When `BloomPass` lost `s_diffuseColor` to a default
   texture, it was because the quad material's diffuse texture was bound to slot 0
   independently of the explicit `SetTexture(0, srcTex)` call. Either set the
   material's diffuse to match (`SetDiffuseTextureVal(srcTex)`) or use a different
   sampler slot to avoid the collision.
6. **Driving a per-job stencil/depth prepass through `ApplyRequirements`.** The
   `StencilRenderPass` write phase renders `m_params.RenderJobs`, each of which
   carries its own `Material->GetProgram()` with its own uniforms. If you call
   `ApplyRequirements` with `m_requirements.program = m_program` (the solidOverride
   material's program), every job gets the wrong program and the wrong uniform
   layout -- visible symptom: outline goes missing on Vulkan because the outline
   pass's stencil-mask reads stale values. The write phase is one of the few places
   that stays on the older `renderer->SetPassState + renderer->Render(jobs)` flow.
   See "Exceptions to the declarative flow" below.
7. **Pinning `m_requirements` state across draws.** `PassRequirements` lives on the
   quad for its whole life, so anything that is only written when "not set yet" keeps
   the value it had on the first draw. Slot 0 is exactly that trap: a `FullQuadPass`
   re-reads the material's diffuse texture into it on every draw, which is what lets a
   pass change its source by calling `material->SetDiffuseTextureVal(newSource)`. A
   pass that leaves the material diffuse alone and writes `reqs.textures[0]` by hand
   keeps that texture until something overwrites it. The bug that found this: with
   MSAA on, Bloom's bright pass sampled the resolved framebuffer; toggling MSAA off
   rebuilt the viewport target, but slot 0 still held the old resolved texture, so the
   glow of the frame before the toggle was composited over the live frame. A pass that
   has to own the requirements per draw (see the depth grid) resets them with
   `reqs = PassRequirements()` first.

   `program` is pinned the same way (`if (reqs.program == nullptr) reqs.program = m_program`),
   so a pass that switches a fragment shader **define** - which builds a different program
   variant - has to write the new program into the requirements itself. `BloomPass` found this
   with its former `BLOOM_BICUBIC` filter switch: without the write the composite kept drawing the
   variant it compiled first and the setting looked dead.

### When to override `GatherRequirements` vs. populate manually

- **Sub-class populates `m_requirements` in `PreRender()` or `Render()`** when the
  requirements are computed per-frame (e.g. camera-dependent state, dynamic UBOs).
- **Override `GatherRequirements`** when the same pass can be called from multiple
  places (e.g. `RunSubPass` in SSAOPass) and you want a single canonical builder.
  Use `if (reqs.fragmentShader == nullptr) reqs.fragmentShader = ...` so callers can
  still override fields by populating them first.

### When Apply is called

- Once at the top of `Render()`, before any draws.
- Inside `RenderSubPass(subPass)` (via `FullQuadPass::PreRender`), so nested passes
  get a fresh descriptor-set flush before their draw.
- NOT called from `RenderSubPass` for `Pass`-derived sub-passes that don't extend
  `FullQuadPass` -- those must call `ApplyRequirements` themselves.

### Exceptions to the declarative flow

The declarative `ApplyRequirements` flow assumes the pass draws with **one** program
that the pass owns. Two cases break this assumption and stay on the older imperative
flow:

1. **Per-job stencil / depth prepass** (e.g. `StencilRenderPass` write phase,
   hypothetical depth-prepass). The phase takes a `RenderJobArray` and lets
   `renderer->Render(jobs)` select the program per job from `job.Material`. Binding a
   single program via `ApplyRequirements` would shadow the per-job programs and break
   the entire draw.
   ```cpp
   // StencilRenderPass::Render -- known exception, do not migrate.
   renderer->SetPassState(m_writePassState);
   renderer->Render(*m_params.RenderJobs);
   ```
   Framebuffer + clear still come from `PreRender`'s `renderer->SetFramebuffer`.
   The post-write copy sub-phase (`m_copyStencilSubPass`) is a separate quad and
   uses the normal declarative flow.

2. **Passes that call `renderer->Render(jobs)` with `m_program` deliberately
   pre-bound** to set a non-default state (e.g. wireframe overlay) before per-job
   draws take over. Same problem as #1: if you set `m_requirements.program` to
   `m_program` you shadow the per-job programs. Only do the pre-bind in `PreRender`
   so the actual `Render()` stays imperative.

If you find a new third exception, document it here with the failing symptom.

---

## Frame Capture (RenderDoc)

When a rendering problem is not explainable from the code - wrong colour, missing pass output,
a texture bound where another belongs - capture a frame instead of guessing. The module is
described in full in `Modules/RenderDoc/README.md`; this is the workflow and the pitfalls.

### Taking a capture (editor)

RenderDoc has to be in the process **before** the graphics device is created, so start the
editor through it (`renderdoccmd inject <pid>` afterwards leaves the API unbound):

```bash
cd <engine root>
renderdoccmd capture -w -d BinDebug \
  -c "$HOME/Documents/TKWorkspace/<Project>/Captures/tk" \
  "$PWD/BinDebug/Editor"
```

Then ask for a capture - the request file is the one an agent can drive:

```bash
printf 'tk_single 1' > "$HOME/Documents/TKWorkspace/<Project>/Captures/request"
```

Captures land in `<workspace>/<project>/Captures/` as `<label>_<timestamp>_capture.rdc` plus a
`.json` sidecar and `last_capture.json`. Inside the editor, the same queue is reachable with the
console commands `CaptureFrame <label> [frames]`, `CaptureStatus` and `CaptureOpen`, or the
**Modules -> RenderDoc** menu. `frameCount` (clamped to 1..60) spans several frames in one file.

### Reading it

```bash
python3 Modules/RenderDoc/Scripts/rdc_report.py <capture>.rdc [--out DIR] [--no-images]
```

`capture.md` is the file to open first: a frame summary, the pass table (the engine's debug marker
regions, i.e. the frame's render graph) with one PNG per pass, a section per pass with its targets,
shaders and sampled textures, and mechanical findings. Compare the pass images in recording order -
the first pass whose output is wrong is where the frame goes bad. `capture.json` has the full model
when a machine is reading it rather than a human.

`--no-images` skips the replay-heavy image export; a Debug frame of `unity-city.scene` is around
105 MB and the report itself takes 10-20 s for a few thousand draws.

A multi-frame capture (`request` with `label <n>`) records `n` frames in one file, but the report
bounds the images it writes: `MAX_IMAGES` (48) overall and `MAX_IMAGES_PER_ROOT` (4) per marker
root, both in `Scripts/rdckit/capture.py`. Comparing one pass across the frames of a ten frame
capture - the way a flicker in a single pass is measured - therefore silently exports only the
first frame or two. Raise both constants for the run and restore them after; the image names carry
the pass sequence number, so the same pass in frame `k` is `start + 24 * k` for a 24 pass frame.

### Pitfalls

- **`RenderDoc refused the capture. Was a frame presented inside it?`** means RenderDoc has no
  frame capturer left, which happens when the process called legacy fixed-function GL
  (`glMatrixMode`, `glOrtho`, client state arrays) - nothing in the engine does, but SDL's
  accelerated window surface path does, and the splash screen used it. `SplashScreen::Run()` pins
  `SDL_HINT_FRAMEBUFFER_ACCELERATION` to `0` for exactly this reason; if the symptom returns, check
  `/tmp/RenderDoc/RenderDoc_<stamp>.log` for `Unsupported function ... used` and look for a new
  surface or renderer based path.
- **A capture has to bracket the whole frame, present included.** `RenderDoc::BeginFrame()` /
  `EndFrame()` already do; a pass must never open a capture of its own.
- **A game host opts in explicitly** (`RenderDocCapture::Init` in `PreInit`, `BeginFrame` /
  `EndFrame` around the frame, `Shutdown` on exit). The game template does not call them, so a game
  started without that wiring captures only through RenderDoc's own hotkey, with no sidecar.
- **Replay needs a GPU** of the same family as the capture; a headless box cannot produce images.

---

## Object Lifetime & Shutdown Order

ToolKit owns every manager and the graphics backend inside the `Main` singleton. Host
applications tear it down in a fixed order, and **anything that holds an engine object
must be released before the host destroys the engine**. Getting this wrong does not fail
loudly at the point of the mistake: the offending object is destroyed later, during
`exit()`'s static destructors, and reaches into a `Main` that no longer exists.

The reported symptom of a violation is an abort on exit such as:

```
Main::GetInstance()   ToolKit.cpp    assert 'm_proxy && "ToolKit is not initialized."'
GetRenderSystem()     ToolKit.cpp
Mesh::UnInit          Mesh.cpp
Mesh::~Mesh           Mesh.cpp
std::_Sp_counted_ptr<Object*>::_M_dispose
__run_exit_handlers
```

### The teardown contract

```
App::Destroy            release application statics/caches holding engine objects
Main::PreUninit         engine still fully alive
Main::Uninit            managers release their resources, backend still alive
Main::PostUninit        destroys managers + RenderSystem, then sets m_proxy = nullptr
delete Main             ~Main asserts m_initiated == false
exit()                  static destructors run -- the engine is already gone here
```

`Main::PostUninit` nulls `m_proxy`, so from that point on `Main::GetInstance()` asserts by
design. `Main::PostUninit`'s own doc comment states the rule: *nothing is accessible from
this on*.

### Rules

1. **Never store engine objects in a static, global, or long lived cache.**
   Engine objects are `Object` derivatives (`Resource`, `Entity`, `Component`) plus the
   GPU types (`Framebuffer`, `UniformBuffer`, `GpuProgram`). A `shared_ptr` to any of them
   in a static keeps CPU and GPU state alive until process exit, which is after the engine
   is gone.

   ```cpp
   // WRONG: destroyed during exit(), after ToolKit is gone.
   void EditorViewport::HandleDrop()
   {
     static EntityPtr dwMesh = nullptr; // owns a MeshComponent, which owns a Mesh
   }

   // RIGHT: process lifetime state lives at file scope behind an accessor, so it can be
   // released on demand while the engine is still alive.
   namespace
   {
     struct DragDropCache { EntityPtr draggedMesh = nullptr; };
     DragDropCache& GetDragDropCache() { static DragDropCache cache; return cache; }
   }

   void EditorViewport::ReleaseDragDropState() { GetDragDropCache().draggedMesh = nullptr; }
   ```

   If the cached state genuinely has to outlive a single class instance, give it a
   `static void Release<Something>State()` entry point and call it from the host teardown.

2. **Prefer a member over a static.** Widget and window state (drag in progress, action
   being accumulated, pending selection) belongs to the class that draws it. Members die
   with the window, which is destroyed in `App::Destroy` / `DeleteWindows`, i.e. before
   `Main::Uninit`. A `static` in a member function is a process lifetime object no matter
   where it is written.

3. **Destructors reachable after `Main::PostUninit` must use the null safe accessors.**
   `Main::GetInstance_noexcep()`, `GetRenderSystem_noexcep()`, `GetBackend_noexcep()`,
   `GetAudioManager_noexcep()`, `GetObjectRegistry()` and `GetTKStats()` return `nullptr`
   once the engine is gone and must be checked. Skip GPU destruction in that case: the
   backend no longer exists, so there is nothing left to destroy.

   Reaching one of them after teardown is a contract violation, so it does not pass
   silently: `GetRenderSystem_noexcep()` and `GetAudioManager_noexcep()` raise
   `TK_ASSERT_ONCE`. Debug builds abort with a message; release builds log and continue,
   because a shipped game must not crash while exiting.

   ```cpp
   void Mesh::UnInit()
   {
     if (m_initiated)
     {
       // May run after the engine is gone (resource kept alive by an application cache).
       if (IGraphicsBackend* backend = GetBackend_noexcep())
       {
         backend->DestroyMesh(this);
       }
     }

     m_subMeshes.clear();
     m_initiated = false;
   }
   ```

   Hardened today: `Mesh::UnInit`, `Shader::UnInit`, `Texture::UnInit` and its overrides
   (`DepthTexture`, `DataTexture`, `CubeMap`, `Hdri`), `Framebuffer::UnInit`,
   `UniformBuffer::~UniformBuffer` / `UniformBuffer::Destroy`, `Audio::UnInit` (the
   miniaudio engine owns the sound data, so `ma_sound_uninit` is skipped once
   `AudioManager` is gone). `Object::~Object`, `GpuProgram::~GpuProgram` and
   `AnimRecord::~AnimRecord` already follow the pattern.

3b. **The same violation is also counted at its source.** `Main::PostUninit` reads
   `ObjectRegistry::LiveObjectCount()` right after the render system is destroyed and reports a
   non zero result: it logs the count and raises `TK_ASSERT_ONCE`, so a leaking static is named
   even when the objects it holds never run a destructor. Debug builds also log the class
   distribution, which is what tells you where the leak lives:

   ```
   Main PostUninit: 7 engine objects outlived the engine. See AGENTS.md, ...
     live objects by class (total=7): Entity=1 Material=1 Mesh=1 MeshComponent=1 Shader=2 Texture=1
   ```

   The count is maintained by `Object::Object()` and `Object::~Object()`, which run exactly
   once per object. Do **not** move that bookkeeping into `Object::ParameterConstructor()`:
   a derived class may call it a second time on an already constructed object (see
   `EditorCamera::Copy()`), which counts one object twice and leaks the first generated id.
   The debug class registry does live in `ParameterConstructor()`, because `Class()` still
   reports the base type while `Object::Object()` runs; it is keyed by address, so the repeat
   call cannot register the same object twice.

   **The two halves sit on opposite sides of `TK_DEBUG`, and the split is about cost.**
   `m_liveObjectCount` is a plain relaxed atomic, effectively free, so it survives into
   release builds and a shipped game still logs that it leaked. The registry behind the class
   distribution needs a mutex, an `unordered_map` node and a `String` copy per object --
   roughly 200-350 ns per object on the create/destroy pair, measured against a `GenerateId()`
   that costs a fraction of that -- so it exists in debug builds only. Keeping the map in
   release would also turn every object construction into a global serialization point,
   because `Object`s are created from worker threads.

   Because of that split there is no macro layer any more. `ObjectDestroyed(const Object*)`
   takes the address and both decrements the count and (in debug) erases the registry entry,
   and `Object::ParameterConstructor()` calls `TrackObject()` under a single local `#ifdef`.
   The old `TK_TRACK_LIVE_OBJECT()` / `TK_UNTRACK_LIVE_OBJECT()` pair is gone: a macro resolves
   `TK_DEBUG` at the **call site**, and the call sites are spread over ToolKit, `Modules/` and
   the templates, so a module built with a different debug switch would reference a
   `TrackObject` that does not exist and fail to link. An `#ifdef` inside the class keeps the
   decision in one translation unit.

   Class names in the dump follow the renames `ObjectFactory::Override()` applies. The editor
   renames `EditorCamera` to `Camera`, so an editor camera is reported as `Camera`.

   `TrackObject()` also asserts that the same address is not registered twice, which means
   `ParameterConstructor()` ran twice on one object and wasted the id the first run
   generated. That is not theoretical: `EditorCamera::Copy()` re-ran it just to re-bind its
   `Poses` callback, and `DirectionalLight` copies a camera for every shadow cascade, so an
   editor session allocated hundreds of ids it never used. The guard is what found it and
   it stays as a regression check.

   For the same reason `ObjectRegistry::m_uniqueIds` is not a liveness metric. It also holds
   ids for `Node`, `Viewport`, `UILayer` and `AnimRecord`, which are not `Object`s, so a non
   zero id set says nothing about live objects.

   Both hosts are measured clean, so any non zero report is a real leak: the editor and the
   Game template both reach `Main PostUninit` with 0 live objects.

   ```
   # Game template, real GL backend, normal exit
   Main Uninit -> Main PostUninit -> Main Destructed     (no "outlived" line)

   # Editor, normal exit
   Main Uninit -> Main PostUninit -> Main Destructed     (no "outlived" line)
   ```

4. **Keep the asserting accessors for creation, loading and render paths.**
   `GetRenderSystem()`, `GetMaterialManager()`, `GetMeshManager()` and friends must keep
   asserting there: a missing engine during `Init` / `Load` / `Render` is a real bug and
   must not be swallowed. Only destructor reachable cleanup uses the `_noexcep()` variants.

5. **Never hand a raw pointer to something you do not own into a static.**
   `FolderView`'s file operation state holds `DirectoryEntry*` into the `m_entries` of the
   folder views a `FolderWindow` owns; `FolderWindow::~FolderWindow` therefore calls
   `FolderView::ReleaseFileOperationState()`. Store an owning handle, an id, or a
   `weak_ptr` when the target can die first.

   An id counts as such a reference, because ids go back to the object registry for
   reuse. `ViewportBase` releases `m_viewportId` and `UILayer` releases `m_id` in their
   destructors, so anything keyed by one of them has to be dropped first:
   `ViewportBase::~ViewportBase()` calls `UIManager::RemoveViewportLayers()` before it releases
   the id, otherwise a viewport that later reuses the id would inherit the layers of the one
   that is gone. When you start storing an id somewhere new, ask where it is erased.

6. **When a class-scope static table of engine objects is unavoidable** (the editor
   toolbar icon table in `UI::m_*Icon`, `UI::m_volatileWindows`), it MUST have a single
   documented release point that the host teardown calls while the engine is alive:
   `UI::UnInit()` for the icons, `App::DeleteWindows()` for the volatile windows,
   `EditorImGuiTextureCache::Clear()` for the Vulkan descriptor cache. Adding a new entry
   to such a table without extending its release point is a bug.

### Checklist for a new cache, static or host side manager

- Does the stored type transitively own an `Object` / GPU resource? Check nested types:
  `MeshComponent` owns a `Mesh`, `AnimRecord` owns an `Animation`, `TransformAction` owns
  an `Entity`, `GamePlugin` owns a `Viewport` (which owns a render target and a
  framebuffer).
- Can it be a member of the owning class instead?
- If it must be static: where is it released, and is that called from `App::Destroy`,
  `Main::PreUninit` or `Main::Uninit` -- in other words, while the backend is alive?
- If it is released from a destructor that can run after `PostUninit`: does every engine
  access in that path go through a `_noexcep()` accessor?

### Verification

A shutdown order regression is cheapest to catch with a headless harness:

```cpp
SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
RenderSystem::UseNullBackend();       // no window or GPU needed
Main* proxy = new Main();
Main::SetProxy(proxy);
proxy->PreInit();
proxy->Init();
// ... build the offending cache while the engine is alive ...
proxy->PreUninit();
proxy->Uninit();
proxy->PostUninit();
delete proxy;                        // m_proxy is now gone
// release the cache here: this must not abort
```

With the `NullBackend` the crash reproduces identically, because the failing assert is
about the missing `Main`, not about the backend.

---

## Prefabs at runtime

`Prefab` is an `Entity` that loads a prefab scene and instantiates its root entities into
the current scene. It can be used while a scene is already initiated, but it has a strict
call order and two asserts guard it.

### Instantiating

```cpp
PrefabPtr prefab = MakeNewPtr<Prefab>();
prefab->SetPrefabPathVal("Folder/name.scene"); // Relative to the Prefabs resource root.
prefab->Load();                                // Loads the prefab scene.
prefab->Init(scene);                           // Deep copies the roots into an instance.
scene->AddEntity(prefab);                      // Adds it AND links the instance.
```

- `SetPrefabPathVal` takes the path relative to the Prefabs resource folder -- the same
  value `PrefabPath` builds -- not a full path.
- `Init` requires the prefab to be loaded; it loads it itself with a warning otherwise, so
  a stall is the least that a missing `Load` costs.
- The instance is readable from `GetInstancedEntities()`, or per entity with
  `GetFirstByName` / `GetFirstByTag` (both only answer once the prefab is linked).
- With no live scene `Link` still marks itself linked and attaches the instanced roots to
  the prefab entity, but adds nothing to a scene, so an instance that never shows up means
  the prefab was not initiated against a live scene.

### Linking

- `Scene::AddEntity` LINKS a prefab by itself whenever the scene is loaded: linking is
  handled by the deserialization path only while a scene is being loaded ("Don't link
  prefabs if the scene is in loading phase"). `AddEntity` is therefore the link step, and
  calling `Link` on top of it trips
  `assert(!m_linked && "Don't relink the same prefab. Create a new one.")`.
- `Link` is idempotent against itself (`m_linked`), but a prefab is linked ONCE: a second
  instance means a second `Prefab` object, never a second `Link` on the same one.
- Linking adds every instanced entity to the scene and parents the instanced ROOTS under
  the prefab entity's own node. Deleting, re-parenting or re-adding the prefab entity
  afterwards therefore moves the whole instance with it.

### Re-parenting an instanced entity

- An instanced entity can be taken out of its prefab and hung anywhere in the scene: the
  prefab keeps listing it, but `Unlink`'s removal is a no-op for an entity that has
  already left the scene, so nothing has to be un-registered by hand.
- `Node::InsertChild` asserts `child->m_parent == nullptr`, and `Link` already parented the
  instanced roots, so such a node has to be `OrphanSelf()`-ed before `AddChild`; calling
  `AddChild` on a still-parented node asserts instead of re-parenting.
- `AddChild` keeps the child's LOCAL transform (the default `preserveTransform = false`),
  so a node re-parented this way lands at the new parent's origin unless its local
  transform is set explicitly.

### Releasing

- `Scene::RemoveEntity(prefab)` unlinks the instance and removes the prefab entity in one
  step; `Prefab::Unlink` also runs from `Entity::As<Prefab>`-aware paths such as
  `RemoveEntity` itself and from `~Prefab` -> `UnInit`.
- Removing an entity that is not in the scene is a safe no-op (`RemoveEntity` returns
  null), so a child removed by hand first needs no bookkeeping.
- Dropping the last `PrefabPtr` frees the prefab entity and its instance; the entities only
  survive while something (the scene, or the prefab's own instance list) holds them.

### Animating an instance

- A clip whose track is named after an ENTITY (a node animation, no skeleton in the
  hierarchy) is applied to that entity's own node by the `AnimationPlayer`
  (`GetPose(entityNode, time, entityName)`), so an instanced prop animates with no rig as
  long as the clip's track name matches the entity name.
- `AnimControllerComponent::Play` needs the record to exist on the instanced copy's
  component: prefab records are copied with the instance, which is why the clip can be
  played by signal name right after spawning.

---

## Documentation Maintenance (`gdtk-overview.md`)

`gdtk-overview.md` is the project's architectural / context file. It is the first
thing read at the start of every working session, so it MUST stay in sync with the
codebase. The agent maintaining the repo (human or AI) is responsible for updating
it after every meaningful change.

### When to update

Update `gdtk-overview.md` after a change that affects any of:

- **Project layout / solution structure** -- new folder, new vcxproj, file moved
  out of its old module, project renamed, new template added.
- **Build / dependency pipeline** -- new vendored dep, dep swapped, build script
  behavior change (e.g. `BuildScripts/build_dependencies.py` flow, output
  naming, generator flags), toolchain version bump, new compile define that
  changes the public surface (`-DTK_GL_ES_3_0` etc.).
- **Core engine architecture** -- new manager on the `Main` singleton, new
  subsystem, new render path, new pass, new UBO slot, new RHI backend, new
  resource type, new scene/ECS concept, new threading primitive.
- **Editor / tool surface** -- new editor window, new command, new plugin type,
  new project template, new import format, new packer mode.
- **Public API breakage or rename** -- class/function/file renamed or removed,
  serialization format version bump, behavior contract change for an existing
  API.
- **Section 14 (Quick File Lookup) drift** -- a header listed there moved or no
  longer exists, or a new key header is missing from the table.
- **Section 13 / Section 1 paths or facts** -- repo path, solution path, license,
  supported platforms / publish targets, primary build environment.

### When NOT to update

Skip the update for purely local changes that don't affect any of the above:
typo fixes, internal refactors with no API change, bug fixes that don't touch
the public surface, formatting / `.clang-format` tweaks, comments-only edits,
single-file optimizations.

### How to update

1. Read the current `gdtk-overview.md` and locate the section(s) affected
   (Section 2 layout, Section 3 engine core, Section 4 rendering, Section 14
   file lookup, etc.).
2. Apply the minimal edit -- adjust the existing prose or table row, do not
   duplicate content into a new section if it belongs in an existing one.
3. If a new area is introduced that no current section covers, add a new
   subsection in the right place and link it from Section 14 if a key file
   is involved.
4. Keep the tone and structure consistent with the rest of the file (no
   marketing language, no speculation, no "TODO" placeholders that aren't
   actually TODO'd in the code).
5. If the change also touches a section in `AGENTS.md` (this file), update
   both in the same commit.
6. Mention the overview update in the commit message, e.g.
   `docs(overview): ...` or `chore(overview): sync after <change>`.

### Examples of "meaningful change" vs "not"

- Meaningful: assimp output name flattened from `assimp-vc143-mt.lib` to
  `assimp.lib` (build pipeline change, downstream link line affected).
  -> Update Section 12 (Build & Run) and Section 14 if a new wrapper file
  becomes notable.
- Not meaningful: a one-line typo fix in a comment, a 5% faster inner loop
  in a pass, fixing a use-after-free in `Mesh::Init`.

### Staleness check

At the start of a session, if the agent spots that `gdtk-overview.md` no
longer matches the codebase (e.g. a listed file no longer exists, a manager
on `Main` is missing, a referenced vcxproj is gone), it MUST fix the overview
in the same pass instead of silently working around the drift.

---

## Windows Build (one tree per configuration)

The build tree is **per configuration**: `build_gdtk.py --configs <Cfg>` configures
`Intermediate/Windows/<Cfg>`, and the root `CMakeLists.txt` bakes `TK_DEPS_DIR` in at configure
time as `Dependency/Intermediate/Windows/<Cfg>`. The Visual Studio generator is multi-config, so
`cmake --build Intermediate/Windows/Debug --config Release` succeeds - and links the **Debug**
dependency import libraries, because the dependency path was fixed by the Debug configure.

### Symptom

The resulting "Release" binary imports `SDL2d.dll` / `imguid.dll` / `assimpd.dll`
(`dumpbin /dependents BinRelease/Editor.exe`) and dies at startup with `0xC0000135`
(`STATUS_DLL_NOT_FOUND`) once those debug-named DLLs are not next to it. Copying them in makes it
start but mixes the debug and release CRT in one process (linker warning `LNK4098`), which is not a
release build and can fail later on heap ownership.

### Rule

Configure one tree per configuration and never build a configuration from another configuration's
tree:

```bash
python BuildScripts/build_gdtk.py --configs Release   # Intermediate/Windows/Release + Release deps
python BuildScripts/build_gdtk.py --configs Debug     # Intermediate/Windows/Debug + Debug deps
```

`build_fast.ps1 -Config <Cfg>` is safe because it targets `Intermediate/Windows/<Cfg>` itself; the
trap is calling `cmake --build` by hand on the wrong tree with `--config`.

### Verify

```bash
dumpbin /dependents BinRelease/Editor.exe    # SDL2.dll / imgui.dll, no "d" suffix
dumpbin /dependents BinDebug/Editor.exe      # SDL2d.dll / imguid.dll
```

A debug-named import in a release binary is the signature of this mistake. The correct release
runtime comes from `Dependency/Intermediate/Windows/Release/` (`SDL2.dll`, `imgui.dll`,
`assimp.dll`), which the install step of the same configuration copies into `BinRelease`.

---

## WSL / Linux Build

GDTK builds on Linux via WSL2. The build scripts (`BuildScripts/build_gdtk.py`
and `BuildScripts/build_dependencies.py`) handle both native Linux and WSL, but
WSL has one known pitfall: **Windows PATH leaks into the WSL session** and
CMake may find Windows binaries (e.g. `depot_tools/ninja`, a PE `.exe` wrapper
with CRLF line endings) before the Linux ones. The scripts now pass
`-DCMAKE_MAKE_PROGRAM=<resolved-ninja>` to every cmake configure call to pin
the correct ninja, but a clean PATH is still recommended.

### Prerequisites (Fedora)

```bash
# X11 dev headers (SDL2 video backend -- required)
sudo dnf install -y libX11-devel libXext-devel libXrandr-devel \
  libXcursor-devel libXi-devel libXinerama-devel libxkbcommon-devel

# Build tools
sudo dnf install -y cmake ninja-build gcc-c++ python3

# Optional: terminal emulator for showConsole testing
sudo dnf install -y xterm
```

### Clean build (recommended)

```bash
# From the GDTK root inside WSL:
rm -rf Dependency/Intermediate/Linux Intermediate/Linux

# Clean PATH -- strip Windows directories so CMake never sees host binaries.
# /usr/local/bin:/usr/bin:/usr/sbin:/bin:/sbin is the safe subset.
PATH='/usr/local/bin:/usr/bin:/usr/sbin:/bin:/sbin' \
  python3 BuildScripts/build_gdtk.py --configs Debug --generator ninja
```

### Generator notes

| Generator | WSL safe?      | Notes |
|-----------|----------------|-------|
| `ninja`   | Yes (with fix) | Fastest. Scripts pin `-DCMAKE_MAKE_PROGRAM` so CMake uses the right one. |
| `make`    | Yes            | Slower but immune to the ninja PATH problem. Fallback if ninja acts up. |
| `auto`    | Caution        | Avoid on WSL -- `detect_generator` picks ninja but PATH may resolve the Windows wrapper. Pass `--generator ninja` or `--generator make` explicitly. |

### Quick incremental build (after first clean build)

```bash
PATH='/usr/local/bin:/usr/bin:/usr/sbin:/bin:/sbin' \
  python3 BuildScripts/build_gdtk.py --configs Debug --generator ninja
```

The script skips deps if already built and only rebuilds changed sources.

### showConsole testing on WSL

The `SysComExec` `showConsole` path (see `ToolKit/Common/LinuxUtils.h`) wraps
commands in a terminal emulator window. WSLg provides `DISPLAY=:0` and
`WAYLAND_DISPLAY=wayland-0` automatically on Windows 11. Install a terminal
emulator that `ResolveTerminal()` knows about:

- `xterm` -- lightweight, always available (`sudo dnf install xterm`)
- `gnome-terminal`, `konsole`, `kitty`, `alacritty` -- also supported

The `ResolveTerminal()` function checks `$TERMINAL` first, then probes the
common emulators in order (see `LinuxUtils.h` for the full list).
Without any emulator installed, `showConsole` falls back to running the
command hidden -- the same as `showConsole=false`.

---

## Web (Emscripten) Build

A web build is a single emscripten pass driven from the game project, not a
variant of the desktop build: `Packer::WebPublish` runs
`emcmake cmake -S . -B ./Intermediate/Web -DTK_PLATFORM=Web
-DCMAKE_BUILD_TYPE=<Debug|RelWithDebInfo>` and then `emmake cmake --build`.
The project root adds the engine root as a subproject, the engine detects
`EMSCRIPTEN` and builds `ToolKit` as a STATIC library plus minizip/zstd from
source, and the game links the whole engine into one `.wasm`.

### Environment

`emcmake` / `emmake` / `emcc` must be on `PATH`. The session that runs the
Packer needs them too, because the Packer shells out with `std::system`:

```powershell
$emsdk = "C:\Users\Cihan\Documents\emsdk"
$env:EM_CONFIG = "$emsdk\.emscripten"
$env:PATH = "$emsdk;$emsdk\upstream\emscripten;$emsdk\node\20.18.0_64bit\bin;$emsdk\python\3.9.2-nuget_64bit;$env:PATH"
```

### Publishing

Write `PublishArguments.txt` (project name, workspace, app name, deploy flag,
min/max sdk, orientation, ABI, platform, icon, config, pack-only) and run
`Bin<Config>/Packer.exe` **from that Bin<Config> directory**: the process
resolves its default resources as `../Resources/Engine` relative to the working
directory, and a missing default resource asserts in Debug and logs
`No default for Class ...`.

- platform `0` = Web, config `0` = Debug, `1` = Develop (RelWithDebInfo),
  `2` = Deploy (Release).
- **The Packer does not decide to pack.** A publish packs only when the caller
  passes `--pack` (or `-p`), or when the last line (`only pack`) is `1`, which
  always packs and stops there. The editor adds `--pack` from Projects ->
  Publish -> Packer, one setting per config (on for Deploy, off for Debug and
  Develop by default). Running `Packer.exe` by hand without `--pack` ships the
  pak already on disk, or warns that the build starts without resources when
  there is none - pass `--pack` after any resource change.
- Use the **Release** Packer for packing. A Debug packer asserts in
  `Framebuffer::SetColorAttachment` while loading a scene, because a null
  backend render target has no GPU data.
- Output: `<project>/Publish/Web/` with `<Project>.html/.js/.wasm/.data` and
  `Run.bat`. The pak it preloads is `<project>/MinResources.pak`, the one
  `--pack` writes.

### Serving the bundle

The bundle is built with pthreads, so it needs a cross origin isolated context.
`emrun` (what `Run.bat` uses) sends
`Cross-Origin-Opener-Policy: same-origin` and
`Cross-Origin-Embedder-Policy: require-corp`; a plain static server or
`file://` does not, and the page fails on `SharedArrayBuffer`.

### Headless verification

Chrome runs the bundle with a software rasterizer, which is enough to boot the
engine, compile every shader and capture a frame:

```powershell
chrome --headless=new --remote-debugging-port=9222 --use-angle=swiftshader ^
       --enable-unsafe-swiftshader --user-data-dir=<tmp> about:blank
```

Then drive it over the DevTools protocol (a page per `PUT /json/new?<url>`,
`Runtime.enable` + `Log.enable`, `Page.captureScreenshot`). The engine's
`Logger` on web prints through `printf`, so every `TK_LOG` lands in the console
and a boot problem is visible without a GPU.

### Known engine-side constraints

- `-sPTHREAD_POOL_SIZE` must cover every thread the engine spawns (two frame
  plus two background workers on the web branch, plus audio/render threads);
  a short pool logs "thread pool is exhausted" and can deadlock.
- `glObjectLabel` does not exist on WebGL 2 / GL ES 3.0; use
  `HasObjectLabel()` / `SetObjectLabel()` from `TKOpenGL.h` instead.
- `glGetString(GL_EXTENSIONS)` returns null there; extension probing goes
  through `GL_NUM_EXTENSIONS` + `glGetStringi`.
- `RenderSystem::AddRenderTask` is a no-op on the `NullBackend`; do not depend
  on render tasks running in a headless host (Packer, benchmarks).

### Log noise on the web

The browser console is the slowest sink the engine has, and a boot writes a few
thousand memo lines into it. `SetLogLevel` (`Logger.h`) filters them: `0`
everything, `1` warnings and errors, `2` errors only; command output always
passes. From a page it is `LogLevel(1)` (the shell's helper, backed by the wasm
export `Module._LogLevel`); the shell reads `?loglevel=` and defaults to `1`, so
`?loglevel=0` restores the full log. In the editor it is the console command
`LogLevel 0|1|2`. When a web run looks slow, check the level before blaming the
renderer.

---

## Android Build (Linux)

Building an APK from Linux uses the SDK toolchain, not the desktop one: the
native code is compiled by Gradle's `externalNativeBuild` through the NDK, so
neither GCC nor the prebuilt `Dependency/Intermediate/Linux` tree is involved.
`Packer` is the only engine binary needed, and it is headless.

### Toolchain the templates expect

| Piece | Version | Why |
|-------|---------|-----|
| JDK | 17 | AGP 8.1.1 / Gradle 8.1.1 reject newer JDKs |
| NDK | 25.1.8937393 | AGP 8.1 default; API 21 is the lowest level it offers for `arm64-v8a` |
| CMake | 3.22.1 | AGP 8.1 default for `externalNativeBuild` |
| SDK platform | android-34 | `compileSdkVersion` / `targetSdkVersion` in the template |
| Build tools | 34.0.0 (33.0.1 for AGP's own default) | packaging / signing |

### Environment

```bash
export ANDROID_HOME=$HOME/Android/Sdk          # adb lives in $ANDROID_HOME/platform-tools
export JAVA_HOME=$HOME/Android/jdk-17.0.21+9   # Gradle honours JAVA_HOME, so PATH stays on the system JDK
export PATH="$ANDROID_HOME/platform-tools:$ANDROID_HOME/cmdline-tools/latest/bin:$PATH"
```

`ANDROID_HOME` (or `ANDROID_SDK_ROOT`) has to be exported for the deploy step:
`Packer::AndroidRunOnPhone` reads it to find `adb`.

### Publishing

From `Bin<Config>/` (its `../Resources/Engine` must resolve), with
`PublishArguments.txt` in the working directory - line order matters:

```
<project name>          # folder under the workspace
<workspace path>        # trailing separator included
<app name>              # resValue app_name
<deploy after build>    # 1 installs + starts on the attached device
<min sdk>               # 27 in the shipped projects; below 24 fails to link glObjectLabel
<max sdk>               # compile / target SDK
<orientation>           # 0 fullSensor, 1 landscape, 2 portrait
<abi>                   # 0 all, 1 armeabi-v7a, 2 arm64-v8a, 3 x86, 4 x86_64
<platform>              # 0 Web, 1 Windows, 2 Linux, 3 Android, 4 GamePlugin, 5 EditorPlugin
<icon path>             # absolute path to the source PNG
<config>                # 0 Debug, 1 Develop (RelWithDebInfo), 2 Deploy (Release)
<only pack>             # 1 packs and stops; otherwise packing needs --pack (see Web)
```

**Pack only when a resource changed.** A code-only change (the game's `Codes/`, the engine
sources) needs no `--pack`: run `Packer.exe` without it and the build ships the `MinResources.pak`
already on disk, which skips minutes of packing on a project with big scenes. Pass `--pack` when a
scene, prefab, material, texture, mesh, shader or config under the project's `Resources/` or
`Config/` changed since the last pack, or when no pak exists yet. When unsure, check the
timestamps (`find Resources Config -newer MinResources.pak`) instead of packing by default.

The project's `Android/` folder has to exist already - the packer rewrites
`Android/app/build.gradle` from the template but does not scaffold the folder.
Output lands in `<project>/Publish/Android/<AppName>_<config>.apk`.

The engine root reaches the Gradle-driven CMake through `TOOLKIT_DIR` (env var or
`Path.txt` under `$XDG_CONFIG_HOME/ToolKit/Config`), because Gradle passes no
`-D` for it. A project scaffolded by an older ToolKit still carries an
`Android/app/jni/CMakeLists.txt` that only looks in `%APPDATA%`; replace it with
the current template copy before publishing on Linux.

### Verifying without a device

The native half can be driven directly, which is faster than a full publish:

```bash
cmake -S <project>/Android/app/jni -B /tmp/tk-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-27 -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release -DTOOLKIT_DIR=<engine root>
cmake --build /tmp/tk-android
```

`-DANDROID_PLATFORM` is the one that counts; the template's
`-DANDROID_APP_PLATFORM=android-19` is ignored by the modern NDK toolchain, and
omitting `ANDROID_PLATFORM` falls back to API 21, where `glObjectLabel` does not
exist yet.

### adb

`adb devices` must report `device`, not `unauthorized` - an unauthorized entry
needs the RSA prompt accepted on the phone. `adb install` reports signature
mismatches as `INSTALL_FAILED_UPDATE_INCOMPATIBLE`; uninstall the old package
first.

