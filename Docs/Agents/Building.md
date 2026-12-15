# Building and Publishing

Moved out of `AGENTS.md` so it loads only when the task needs it; `AGENTS.md` points here.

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
