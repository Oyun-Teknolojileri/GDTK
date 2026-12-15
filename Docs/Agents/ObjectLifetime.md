# Object Lifetime & Shutdown Order

Moved out of `AGENTS.md` so it loads only when the task needs it; `AGENTS.md` points here.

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
