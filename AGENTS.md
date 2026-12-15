# GDTK Coding Standards

This file defines the coding standards for the GDTK / ToolKit project. All code, comments, and documentation must follow these rules.

---

## Task Guides

Task-specific guidance lives outside this file so it is read only when needed. Before starting one of these
tasks, read its guide - the rules in it are as binding as the ones here.

| Before you...                                                                 | Read                           |
|-------------------------------------------------------------------------------|--------------------------------|
| write or change a render pass, `PassRequirements` or `ApplyRequirements`      | `Docs/Agents/RenderPasses.md`  |
| debug a rendering problem with a RenderDoc frame capture                      | `Docs/Agents/FrameCapture.md`  |
| add a static, cache or host side manager, or touch a destructor or shutdown   | `Docs/Agents/ObjectLifetime.md`|
| spawn, link, re-parent, release or animate a prefab at runtime                | `Docs/Agents/Prefabs.md`       |
| build or publish for Windows, Linux / WSL, Web (Emscripten) or Android        | `Docs/Agents/Building.md`      |

---

## Language & Character Set

- **English only** - all code, comments, variable names, documentation, and strings must be in English.
- **ASCII 128 only** - files must contain only ASCII characters (0-127). No Unicode, no non-English characters, no special symbols outside ASCII range.

---

## Code Style

Formatting is defined by `.clang-format` at the repo root and applied by the formatter (see Enforcement).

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

## Object Lifetime & Shutdown Order

Anything that holds an engine object must be released before the host destroys the engine. A violation does not
fail where it is made: the object dies later, in `exit()`'s static destructors, and asserts in
`Main::GetInstance()` ("ToolKit is not initialized."). The full contract, examples, the live object counter and
the headless verification harness are in `Docs/Agents/ObjectLifetime.md`.

Teardown order: `App::Destroy` -> `Main::PreUninit` -> `Main::Uninit` -> `Main::PostUninit` (nulls `m_proxy`;
nothing is accessible after it) -> `delete Main` -> `exit()` static destructors.

1. **Never store engine objects** (`Object` derivatives, `Framebuffer`, `UniformBuffer`, `GpuProgram`) in a
   static, global or long lived cache. If one is unavoidable, give it a `Release<Something>State()` entry point
   that the host teardown calls while the engine is alive.
2. **Prefer a member over a static.** A `static` in a member function is a process lifetime object.
3. **Destructors reachable after `Main::PostUninit`** use the `_noexcep()` accessors, check for null and skip GPU
   destruction when the engine is gone.
4. **Creation, loading and render paths keep the asserting accessors.** Only destructor reachable cleanup uses
   the `_noexcep()` variants.
5. **Never hand a raw pointer or an id you do not own into a static.** Ids go back to the object registry for
   reuse; ask where a stored id is erased.
6. **A class-scope static table of engine objects** needs a single documented release point called from host
   teardown; adding an entry without extending it is a bug.

`Main::PostUninit` reports every engine object that outlived the engine. The editor and the Game template both
exit with 0 live objects, so any non zero report is a real leak.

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
