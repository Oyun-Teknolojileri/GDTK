cmake_minimum_required(VERSION 3.16)

# Builds all dependencies for the ToolKit.
project(ToolKitDependencies)

#---- WEB (EMSCRIPTEN) ----
#
# A web build needs exactly three compiled dependencies: minizip (zip / pak
# access), the zstd it decompresses with, and the Basis Universal transcoder
# that reads KTX2 textures. SDL2 comes from emscripten's own port (-sUSE_SDL=2),
# and the desktop-only libraries below (imgui, assimp, the basisu encoder) are
# not part of a web game: ToolKit does not reference them, only the editor /
# launcher / importer / packer do.
#
# The web tree is always configured as a subproject of a game project, so the
# artifacts stay in that project's build tree instead of the engine's
# Dependency/Intermediate tree, which only holds prebuilt desktop artifacts.
if(ANDROID)
    # An Android build needs the same compiled libraries as the web one (minizip for the pak, zstd
    # for the compression method it uses, the Basis Universal transcoder for KTX2 textures) plus
    # SDL2 itself: the NDK has no emscripten style port, so the vendored source is compiled here
    # with the Android backends SDL2 enables on its own (SDL_VIDEO_DRIVER_ANDROID,
    # SDL_AUDIODRIVER_OPENSLES / AAUDIO). Everything else is header only (glm, stb, RapidXml,
    # poolstl, glad) and needs no build step.
    set(TK_DEPENDECY_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/lib")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)

    set(MZ_COMPAT ON)
    set(ZSTD_BUILD_STATIC ON)
    set(ZSTD_BUILD_SHARED OFF)
    set(ZSTD_BUILD_PROGRAMS OFF)
    # minizip-ng fetches zstd from its floating "release" branch. zstd 1.6.0 changed its CMake export
    # sets and fails the generate step next to minizip, so the fetch is pinned to the last release
    # that builds here.
    set(ZSTD_TAG v1.5.7)
    set(BUILD_SHARED_LIBS OFF)
    set(MZ_ZLIB OFF)
    set(MZ_BZIP2 OFF)
    set(MZ_LZMA OFF)
    set(MZ_FETCH_LIBS ON)
    set(MZ_FORCE_FETCH_LIBS ON)
    set(MZ_PKCRYPT OFF)
    set(MZ_WZAES OFF)
    set(MZ_ICONV OFF)
    set(MZ_OPENSSL OFF CACHE BOOL "" FORCE)
    set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}/minizip-ng/_deps" CACHE STRING "" FORCE)
    set(CMAKE_DEBUG_POSTFIX "")
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/minizip-ng ${CMAKE_CURRENT_BINARY_DIR}/minizip-ng)

    if(TARGET libzstd_static AND NOT TARGET zstd)
        add_library(zstd ALIAS libzstd_static)
    endif()

    # SDL2 as a shared library: the Java SDLActivity loads libSDL2.so, and SDL2main hands the
    # activity over to the game's libmain.so.
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/SDL2 ${CMAKE_CURRENT_BINARY_DIR}/SDL2)

    # Basis Universal transcoder only -- the engine's KTX2 reader. The encoder is
    # a host tool feature and never enters a game payload. See the desktop basisu
    # block further down for why KTX2 zstd is off.
    add_library(basisu_transcoder STATIC
        ${CMAKE_CURRENT_LIST_DIR}/basis_universal/transcoder/basisu_transcoder.cpp)
    target_include_directories(basisu_transcoder PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}/basis_universal/transcoder)
    target_compile_definitions(basisu_transcoder PUBLIC
        BASISD_SUPPORT_KTX2=1
        BASISD_SUPPORT_KTX2_ZSTD=0)

    return()
endif()

if(EMSCRIPTEN)
    set(TK_DEPENDECY_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/lib")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)

    set(MZ_COMPAT ON)
    set(ZSTD_BUILD_STATIC ON)
    set(ZSTD_BUILD_SHARED OFF)
    set(ZSTD_BUILD_PROGRAMS OFF)
    # minizip-ng fetches zstd from its floating "release" branch. zstd 1.6.0 changed its CMake export
    # sets and fails the generate step next to minizip, so the fetch is pinned to the last release
    # that builds here.
    set(ZSTD_TAG v1.5.7)
    set(BUILD_SHARED_LIBS OFF)
    set(MZ_ZLIB OFF)
    set(MZ_BZIP2 OFF)
    set(MZ_LZMA OFF)
    set(MZ_FETCH_LIBS ON)
    set(MZ_FORCE_FETCH_LIBS ON)
    set(MZ_PKCRYPT OFF)
    set(MZ_WZAES OFF)
    set(MZ_ICONV OFF)
    set(MZ_OPENSSL OFF CACHE BOOL "" FORCE)
    # zstd is fetched by minizip-ng into this build tree on the first configure.
    set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}/minizip-ng/_deps" CACHE STRING "" FORCE)
    # Emscripten builds are single config; the "d" postfix only exists so the
    # desktop tree can host four configurations side by side.
    set(CMAKE_DEBUG_POSTFIX "")
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/minizip-ng ${CMAKE_CURRENT_BINARY_DIR}/minizip-ng)

    # minizip-ng pulls zstd in as `libzstd_static`; the engine links a plain
    # `zstd` target on every platform, so alias it here.
    if(TARGET libzstd_static AND NOT TARGET zstd)
        add_library(zstd ALIAS libzstd_static)
    endif()

    # Basis Universal transcoder only -- the engine's KTX2 reader. The encoder is
    # a host tool feature and never enters the wasm. See the desktop basisu block
    # further down for why KTX2 zstd is off.
    add_library(basisu_transcoder STATIC
        ${CMAKE_CURRENT_LIST_DIR}/basis_universal/transcoder/basisu_transcoder.cpp)
    target_include_directories(basisu_transcoder PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}/basis_universal/transcoder)
    target_compile_definitions(basisu_transcoder PUBLIC
        BASISD_SUPPORT_KTX2=1
        BASISD_SUPPORT_KTX2_ZSTD=0)

    return()
endif()

#---- COMMON OUTPUT DIR ----#
if(CMAKE_BUILD_TYPE)
    set(TK_DEPENDECY_OUT_DIR "${TOOLKIT_DIR}/Dependency/Intermediate/${TK_PLATFORM}/${CMAKE_BUILD_TYPE}")
else()
    set(TK_DEPENDECY_OUT_DIR "${TOOLKIT_DIR}/Dependency/Intermediate/${TK_PLATFORM}/$<CONFIG>")
endif()

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}")

# Build static libraries (minizip, zstd, SDL2main) with -fPIC so they
# can be linked into the shared ToolKit.so. The previous Phase 2 design
# linked these static libs directly into the Editor executable (which
# does not require PIC); Phase 3+ moved the linkage up into ToolKit so
# the editor / launcher / import / packer inherit the deps transitively.
# That change makes ToolKit -> minizip / ToolKit -> zstd a shared->static
# edge, which requires PIC on Linux (and on Windows when building with
# Ninja/clang-cl). Shared libs (SDL2, tkimgui, assimp) are unaffected --
# they are already PIC because they are built as shared.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

#---- MINIZIP ----#
set(MZ_COMPAT ON)
set(ZSTD_BUILD_STATIC ON)
set(BUILD_SHARED_LIBS OFF)
set(ZSTD_BUILD_SHARED OFF)
set(MZ_ZLIB OFF)
set(MZ_BZIP2 OFF)
set(MZ_LZMA OFF)
set(MZ_FETCH_LIBS ON)
set(MZ_FORCE_FETCH_LIBS ON)
set(MZ_PKCRYPT OFF)
set(MZ_WZAES OFF)
set(MZ_ICONV OFF)
# Disable OpenSSL backend: we don't need its encryption here and Linux dev
# boxes without openssl-devel installed shouldn't fail to build the tree.
set(MZ_OPENSSL OFF CACHE BOOL "" FORCE)
set(FETCHCONTENT_BASE_DIR ${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/minizip-ng/_deps CACHE STRING "" FORCE)
set(CMAKE_DEBUG_POSTFIX d)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/minizip-ng ${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/minizip-ng)

#---- IMGUI ----#
if (NOT ${SKIP_IMGUI})
    set(CMAKE_DEBUG_POSTFIX d)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/tkimgui ${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/tkimgui)
endif()

#---- ASSIMP ----#
if (NOT ${SKIP_ASSIMP})
    # Modern GCC (>= 16) flags a long-standing `set but not used` variable
    # in MS3DLoader.cpp and turns it into a hard error because assimp enables
    # -Werror. We are not patching upstream assimp; instead we just disable
    # that specific upgrade here. The warning itself is still emitted, just
    # not fatal.
    set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_TESTS OFF)
    set(ASSIMP_INJECT_DEBUG_POSTFIX ON)
    set(BUILD_SHARED_LIBS ON)
    set(CMAKE_DEBUG_POSTFIX d)
    
    # Force Assimp to use our output directories
    set(ASSIMP_LIBRARY_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}" CACHE STRING "" FORCE)
    set(ASSIMP_RUNTIME_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}" CACHE STRING "" FORCE)
    set(ASSIMP_ARCHIVE_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}" CACHE STRING "" FORCE)
    
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/assimp ${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/assimp)

    # ---- ToolKit: stabilize assimp output names ----
    # Upstream assimp injects a compiler/toolset suffix (e.g. "-vc143-mt") into
    # LIBRARY_SUFFIX, which lands in the final library name (assimp-vc143-mt.lib
    # / assimpd-vc143-mt.lib). That breaks downstream projects whenever the
    # MSVC toolset changes (vc142 <-> vc143 <-> vc14x). The Import project links
    # against the unsuffixed "assimp.lib" / "assimpd.lib", so we override the
    # output name here, on the wrapper level only -- assimp's own CMakeLists
    # files are NOT modified. Platform-specific prefixes/suffixes (.lib/.dll on
    # Windows, .a/.so + SONAME on Linux/macOS, .a/.bc on Emscripten) are still
    # applied by CMake automatically; we only strip the *internal* suffix.
    if(TARGET assimp)
        # Force a flat name: assimp (Release) / assimpd (Debug, via CMAKE_DEBUG_POSTFIX).
        set_target_properties(assimp PROPERTIES
            OUTPUT_NAME              "assimp"
            ARCHIVE_OUTPUT_NAME      "assimp"
            LIBRARY_OUTPUT_NAME      "assimp"
            RUNTIME_OUTPUT_NAME      "assimp"
            # Reuse the same name for PDB / versioned outputs to keep them
            # discoverable next to the .lib/.dll. SONAME on POSIX is left
            # intact via VERSION/SOVERSION already set by assimp.
            COMPILE_PDB_NAME         "assimp"
            COMPILE_PDB_NAME_DEBUG   "assimpd"
        )
    endif()
endif()

#---- BASIS UNIVERSAL (KTX2 transcoder + GPU texture encoder) ----#
#
# One basisu static library per platform, never two:
#
#   desktop    basisu_encoder -- upstream's library, which already contains
#              transcoder/basisu_transcoder.cpp (upstream CMakeLists.txt:259).
#              Linking it gives ToolKit the transcoder and the encoder from a
#              single archive, so there is no way to end up with two copies of
#              the basist symbols inside libToolKit.
#   Web/Android a transcoder-only target built in the early-return blocks at
#              the top of this file (see there). The encoder is a host tool
#              feature; a game payload has no use for it.
#
# BASISU_ZSTD=OFF is not a size optimisation. basisu compiles zstd into the same
# static library and ToolKit already links zstd through minizip, so a second
# copy of ZSTD_* inside one shared library is a duplicate symbol error on MSVC.
# The pak applies zstd to every entry anyway, which leaves KTX2 supercompression
# with nothing to gain for shipped data. Upstream's own comment requires the
# matching BASISD_SUPPORT_KTX2_ZSTD=0 define, which this switch sets (see
# basis_universal/CMakeLists.txt:435).
#
# The CLI and the examples are not part of the engine: they stay out of ALL and
# their runtime output is redirected, so building one never writes into the
# submodule working tree (upstream points CMAKE_RUNTIME_OUTPUT_DIRECTORY at
# <source>/bin).
set(BASISU_DIR "${CMAKE_CURRENT_LIST_DIR}/basis_universal")
set(BASISU_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BASISU_OPENCL OFF CACHE BOOL "" FORCE)
set(BASISU_ZSTD OFF CACHE BOOL "" FORCE)
set(BASISU_SAN OFF CACHE BOOL "" FORCE)
set(BASISU_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
set(CMAKE_DEBUG_POSTFIX d)
add_subdirectory(${BASISU_DIR} ${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/basis_universal)

if(TARGET basisu_encoder)
    set_target_properties(basisu_encoder PROPERTIES
        OUTPUT_NAME              "basisu_encoder"
        ARCHIVE_OUTPUT_NAME      "basisu_encoder"
        ARCHIVE_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}"
        LIBRARY_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${TK_DEPENDECY_OUT_DIR}"
    )
endif()

if(TARGET basisu)
    # Upstream points CMAKE_RUNTIME_OUTPUT_DIRECTORY at <source>/bin, and a multi-config generator
    # bakes that into the per-config properties at target creation, so the generic property below
    # is not enough: building the CLI would drop its binary into the submodule working tree.
    set_target_properties(basisu PROPERTIES EXCLUDE_FROM_ALL TRUE)
    foreach(_basisu_cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        set_target_properties(basisu PROPERTIES RUNTIME_OUTPUT_DIRECTORY_${_basisu_cfg} "${TK_DEPENDECY_OUT_DIR}")
    endforeach()
endif()

#---- SDL2 ----#
set(SDL_SHARED ON)
set(SDL_STATIC OFF)
set(SDL_TEST OFF)
set(BUILD_SHARED_LIBS ON)
set(CMAKE_DEBUG_POSTFIX d)

# On Linux, force-enable the native video backends. SDL2's defaults already
# turn SDL_WAYLAND / SDL_X11 / SDL_KMSDRM on for UNIX_SYS, but their
# CheckWayland() / CheckX11() / CheckKMSDRM() macros silently disable the
# driver when pkg-config can't locate the corresponding .pc files (e.g. on
# Fedora when only the runtime wayland/X11 packages are installed, not the
# *-devel ones). Pinning these here makes the configure step fail loudly
# instead of producing a working-looking libSDL2.so that has no usable video
# driver -- which is exactly the situation that hit us on Fedora: the editor
# loaded libSDL2-2.0d.so.0 and ran "fine" but only because the dummy video
# driver was being selected, leaving the window invisible.
if(UNIX AND NOT APPLE)
    # X11 is the primary Linux backend. We want the same windowing
    # behavior on Linux that we already have on Windows, and Wayland's
    # input / focus / coordinate semantics differ enough from Win32 that
    # the editor behaves inconsistently between the two. Wayland is
    # intentionally left off so SDL_CreateWindow() goes straight to X11
    # instead of preferring Wayland when both are available.
    # KMSDRM is for embedded/headless; leave it off too.
    set(SDL_WAYLAND  OFF CACHE BOOL "" FORCE)
    set(SDL_X11      ON  CACHE BOOL "" FORCE)
    set(SDL_KMSDRM   OFF CACHE BOOL "" FORCE)
    set(SDL_OPENGL   ON CACHE BOOL "" FORCE)
    set(SDL_OPENGLES ON CACHE BOOL "" FORCE)
    # offscreen / dummy are only useful for CI; keep them available but don't
    # let them silently mask a missing real driver.
    set(SDL_OFFSCREEN ON CACHE BOOL "" FORCE)
    set(SDL_DUMMYVIDEO ON CACHE BOOL "" FORCE)
endif()

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/SDL2 ${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/SDL2)

# SDL2's CheckWayland() / CheckX11() / CheckKMSDRM() macros silently
# disable the driver when pkg-config can't locate the corresponding
# *.pc files. SDL_WAYLAND=ON in the cache then *lies* about what's
# compiled in: the resulting libSDL2.so is a working-looking library
# that only has the dummy / offscreen video drivers, which means an
# app that calls SDL_CreateWindow() gets an internal "window" that
# never reaches the compositor -- a *silent* failure mode.
#
# Guard against that. Note that `SDL_VIDEO_DRIVER_WAYLAND` etc. are
# set inside the SDL2 subdirectory scope and are NOT visible here
# (add_subdirectory does not propagate plain set() values), so we
# have to inspect the generated SDL_config.h that SDL2 wrote into
# its own binary dir to know which video drivers actually got
# compiled in.
if(UNIX AND NOT APPLE)
    string(TOLOWER "${CMAKE_BUILD_TYPE}" _tk_lower_cfg)
    # SDL2 writes two config files during configure:
    #   - SDL2_BINARY_DIR/SDL_config.h.intermediate
    #     Written at CONFIGURE time by configure_file(); always present
    #     once SDL2's CMakeLists finishes, even if the rest of the build
    #     later errors out. This is the one we should read.
    #   - SDL2_BINARY_DIR/include-config-<cfg>/SDL2/SDL_config.h
    #     Written by file(GENERATE) at GENERATION time (i.e. when make
    #     runs). NOT available during configure when something else in
    #     the build errored out -- so we cannot rely on it here.
    set(_sdl_cfg_h "${CMAKE_CURRENT_LIST_DIR}/Intermediate/${TK_PLATFORM}/SDL2/SDL_config.h.intermediate")
    if(NOT EXISTS "${_sdl_cfg_h}")
        message(FATAL_ERROR
            "GDTK dependency build: SDL2's intermediate SDL_config.h is missing\n"
            "at ${_sdl_cfg_h}. This means SDL2's CMakeLists did not finish\n"
            "configure_file() -- check the cmake output above for the actual\n"
            "error inside SDL2."
        )
    endif()

    set(_SDL_REAL_DRIVERS "")
    file(STRINGS "${_sdl_cfg_h}" _sdl_cfg_lines)
    foreach(_line IN LISTS _sdl_cfg_lines)
        if(_line MATCHES "^#define SDL_VIDEO_DRIVER_WAYLAND 1$")
            list(APPEND _SDL_REAL_DRIVERS "wayland")
        elseif(_line MATCHES "^#define SDL_VIDEO_DRIVER_X11 1$")
            list(APPEND _SDL_REAL_DRIVERS "x11")
        elseif(_line MATCHES "^#define SDL_VIDEO_DRIVER_KMSDRM 1$")
            list(APPEND _SDL_REAL_DRIVERS "kmsdrm")
        endif()
    endforeach()

    if(NOT _SDL_REAL_DRIVERS)
        # No real video driver got compiled in. Probe pkg-config to figure
        # out *which* -devel package the user needs to install. The probe
        # is best-effort: a "found" here doesn't mean SDL2 will accept
        # it, but a "missing" is actionable.
        find_package(PkgConfig REQUIRED)
        set(_SDL_MISSING "")
        foreach(_m IN ITEMS
                x11 xext xrandr xcursor xi xinerama xkbcommon
                wayland-client wayland-egl wayland-cursor egl
                libdrm gbm)
            execute_process(
                COMMAND pkg-config --exists ${_m}
                RESULT_VARIABLE _rc
                ERROR_QUIET
            )
            if(NOT _rc EQUAL 0)
                list(APPEND _SDL_MISSING "  - ${_m}")
            endif()
        endforeach()

        message(FATAL_ERROR
            "\n"
            "GDTK dependency build: no usable SDL2 video driver was compiled in.\n"
            "SDL2's CheckWayland() / CheckX11() / CheckKMSDRM() silently turned\n"
            "off the requested drivers because pkg-config could not find the\n"
            "required development files. The following modules are missing on\n"
            "this system:\n"
            "\n"
            "${_SDL_MISSING}\n"
            "\n"
            "Install the corresponding *-devel / -dev packages (e.g.\n"
            "  dnf install libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXinerama-devel libxkbcommon-devel\n"
            "on Fedora, or\n"
            "  apt install libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxinerama-dev libxkbcommon-dev\n"
            "on Debian/Ubuntu) and re-run the dependency build.\n"
            "\n"
            "If you actually want a headless / CI build, pass\n"
            "  -DSDL_WAYLAND=OFF -DSDL_X11=OFF -DSDL_KMSDRM=OFF\n"
            "on the cmake command line and the build will proceed with the\n"
            "dummy / offscreen drivers only.\n"
        )
    endif()

    message(STATUS "GDTK: SDL2 video drivers enabled: ${_SDL_REAL_DRIVERS}")
endif()

#---- Runtime dependency staging ----#
#
# Shared runtime dependencies (SDL2, imgui, assimp) are staged into
# Bin<Config>/ via `cmake --install`. See the "Install rules" block in
# the root CMakeLists.txt for the install() invocations. On both Linux
# and Windows the install step copies every shared library the binaries
# need at runtime alongside them, so $ORIGIN in RPATH is all that's
# needed.
#
# No POST_BUILD copy_dll or CopyDependencies target is necessary any
# more -- the install() rules in the root CMakeLists are the single
# source of truth for staging.
#
# What's handled by install and not here:
#   - ToolKit.so / ToolKit.dll already builds into Bin<Config>/ via
#     RUNTIME_OUTPUT_DIRECTORY.
#   - SDL2, imgui, assimp shared libs are installed from TK_DEPS_DIR
#     via install(DIRECTORY ...) in the root CMakeLists.
#   - minizip and zstd are static libs -- they're linked into ToolKit,
#     not dlopen'd, so they don't need a runtime copy.