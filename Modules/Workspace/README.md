# Workspace

Project management for the host executables: where the workspace is, which projects it holds, which
one is active, and where that project keeps its code, binaries, plugins, resources and settings. The
Editor, the Launcher, the Packer and Import all link it; a game never does.

```
Modules/Workspace/
  Module.cmake              declares the target and the include dir (CMake/ToolKitModules.cmake)
  CMakeLists.txt            the static library: Workspaced.lib / libWorkspaced.a in Bin<Config>/
  Source/
    Workspace.h/.cpp        the Workspace class and the Project record
    WorkspaceTypes.h        TK_WORKSPACE_API and the forward declarations
```

## What it does

- **Workspace and active project.** `Init()` reads `Workspace.settings` from the engine's config
  folder (`ConfigPath()`, which the hosts point at the per-user `ToolKit/Config` folder, e.g.
  `%APPDATA%/ToolKit/Config` on Windows), which names the workspace folder and the last project, and
  lists the projects in that folder (`m_projects`, `RefreshProjects()`). `SetActiveProject()` / `SetScene()` switch and write the settings back.
- **Project paths.** `GetCodeDirectory()`, `GetConfigDirectory()`, `GetBinPath()` (the game plugin the
  editor loads), `GetPluginDirectory()` and `GetResourceRoot()` resolve against the active project, so
  no host builds those paths by hand.
- **Project settings.** `Init(true)` - the editor - also loads the project's `Config/Engine.settings`
  into the engine, because the project owns its graphics and plugin settings. A host that only browses
  projects (the Launcher) passes `false` and keeps the settings from the user config.
  `SerializeEngineSettings()` / `DeSerializeEngineSettings()` save and load them explicitly.
- **New projects and plugins.** `OnNewProject()` copies `Templates/Game`, `OnNewPlugin()` copies
  `Templates/Plugin`, and both write the project name into the copied `Codes/CMakeLists.txt`.
  `DeleteProject()` removes a project folder, and refuses a path outside the active workspace.
- **Sanity.** `IsWorkspaceSane()` answers whether a workspace (and, if asked, an active project with a
  scene) exists before a host acts on it.

## Building and linking

The module is a host-only static library (`TK_MODULE_TARGET ON` in `Module.cmake`): the root
CMakeLists adds it on desktop builds and never on Web or Android. `Source/` is a host include dir, so
the editor, the tools and editor plugins (`CMake/ToolKitEditor.cmake`) can include `Workspace.h`;
editor headers do (`App.h`).

The API is exported with `TK_WORKSPACE_API`. The library is compiled with `TK_WORKSPACE_DLL_EXPORT`
and the editor defines it as well, so `Editor.exe` exports the workspace symbols and an editor plugin
that calls `Workspace` resolves them from the editor (dllimport on its side). A static library linked
into an executable cannot export through dllimport, which is why the define is the inverse of what a
consumer normally gets.

The library holds no engine object across the engine teardown: it is strings, paths and an XML
settings file, so the lifetime rules in `AGENTS.md` are satisfied by construction.
