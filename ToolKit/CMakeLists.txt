# ToolKit engine -- shared library (ToolKit.so on Linux, ToolKit.dll on Windows).
#
# Source layout (mirrors the legacy ToolKit.vcxproj.filters groupings):
#   ToolKit/Source/                 Engine plumbing (Logger, FileManager, ...)
#   ToolKit/Resources/              Resource types (Material, Mesh, Texture, ...)
#   ToolKit/UI/                     ImGui / 2D UI (Canvas, Dpad, UIManager, ...)
#   ToolKit/Entities/               Game objects (Camera, Entity, Light, ...)
#   ToolKit/Components/             Components (Mesh, Skeleton, Material, ...)
#   --                              Collide and slide comes from Modules/CollideAndSlide,
#                                   which is compiled into this library (see below).
#   ToolKit/Render/                 Renderer core (Pass, Renderer, RenderSystem, ...)
#   ToolKit/Render/RenderPass/      Per-frame render passes
#   ToolKit/Render/PostProcessPass/ Post-process passes
#   ToolKit/Render/Vulkan/          Optional Vulkan backend (Phase 3)
#   ToolKit/Common/                 Cross-platform helpers (untouched)
#   ToolKit/toolkit.natvis          Visual Studio debugger view (untouched)

file(GLOB_RECURSE TOOLKIT_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
)

# Collide and slide lives under Modules/ next to the other modules, but it is compiled INTO the
# engine rather than built as a separate library: every game links TK::ToolKit and no extra
# target, the editor gets the PhysicsBodyComponent through the engine's object factory, and the
# Web / Android builds link the engine as one unit anyway. Modules/CollideAndSlide/README.md
# describes the module layout.
set(COLLIDE_AND_SLIDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../Modules/CollideAndSlide)
file(GLOB_RECURSE COLLIDE_AND_SLIDE_SOURCES
  ${COLLIDE_AND_SLIDE_DIR}/Source/*.cpp
)
list(APPEND TOOLKIT_SOURCES ${COLLIDE_AND_SLIDE_SOURCES})

# GLOB_RECURSE picks up the Vulkan backend too, but that backend needs
# the system <vulkan/vulkan.h> headers (only present when the Vulkan
# SDK is installed) and links against vulkan-1. Drop it from the source
# list when TK_VULKAN is OFF, matching the legacy ToolKit.sln behavior
# where the Vulkan .vcxproj was an optional sibling.
if(NOT TK_VULKAN)
  list(FILTER TOOLKIT_SOURCES EXCLUDE REGEX ".*/Render/Vulkan/.*\\.cpp$")
endif()

# The texture encoder is a host tool feature: Import and Packer write KTX2, a game only reads it.
# Desktop compiles the real encoder and drops the no-op TU; Web and Android are the other way round,
# so neither the wasm nor the APK carries a block encoder. The stub exists so callers (FileManager,
# the tools) need no preprocessor guard.
if(EMSCRIPTEN OR ANDROID)
  list(FILTER TOOLKIT_SOURCES EXCLUDE REGEX ".*/Resources/TextureCompression\\.cpp$")
else()
  list(FILTER TOOLKIT_SOURCES EXCLUDE REGEX ".*/Resources/TextureCompressionStub\\.cpp$")
endif()

# Emscripten has no dynamic library support without side modules, and a web
# game links the engine into the single .wasm anyway. Android loads one library per
# app (libmain.so) the same way. The engine is linked into the game project in both
# cases.
#
# As an OBJECT library rather than a STATIC one: classes register themselves with the
# ObjectFactory from static initializers (TKDefineClass), and a linker pulls a member
# out of an archive only when something references it. An entity nothing in the
# engine or the game names - LightProbe, which only the editor creates - was dropped,
# and a scene holding one failed with "Unknown object type". Object files are all
# linked, which is what the desktop DLL gives every class.
if(EMSCRIPTEN OR ANDROID)
  add_library(ToolKit OBJECT ${TOOLKIT_SOURCES})
else()
  add_library(ToolKit SHARED ${TOOLKIT_SOURCES})
endif()

# Each subfolder is added to the public include path so legacy unqualified
# `#include "X.h"` keeps resolving after the move into subfolders. PUBLIC
# because ToolKit is a shared library and downstream targets (Editor,
# Launcher, Packer, Import) build against its public headers.
foreach(toolkit_subdir
  Source
  Resources
  UI
  Entities
  Components
  Render
  Render/RenderPass
  Render/PostProcessPass
  Common)
  target_include_directories(ToolKit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/${toolkit_subdir}
  )
endforeach()

# Same for the module sources compiled into the engine.
target_include_directories(ToolKit PUBLIC
  ${COLLIDE_AND_SLIDE_DIR}/Source
)

if(TK_VULKAN)
  target_include_directories(ToolKit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/Render/Vulkan
  )

  # Vulkan Memory Allocator header lookup. The GDTK Vulkan backend
  # uses `#include <vk_mem_alloc.h>` (no `vma/` prefix) so the same
  # source compiles on both platforms; CMake fills in the path where
  # the header actually lives:
  #
  #   Linux:   Fedora's VulkanMemoryAllocator-devel installs it at
  #            /usr/include/vk_mem_alloc.h (no prefix), Debian's
  #            libvulkan-memory-allocator-dev follows the same layout.
  #            /usr/include is already on the system include path,
  #            so no extra include directory is needed.
  #
  #   Windows: LunarG SDK ships VMA under $(VULKAN_SDK)/Include/vma/
  #            so we add that subdir to the include path. The
  #            TK_VULKAN gate on WIN32 keeps the variable unset on
  #            machines without the SDK installed.
  if(WIN32)
    if(NOT DEFINED VULKAN_SDK AND DEFINED ENV{VULKAN_SDK})
      set(VULKAN_SDK $ENV{VULKAN_SDK})
    endif()
    if(VULKAN_SDK)
      # VULKAN_SDK/Include        vulkan/vulkan.h        (all platforms)
      # VULKAN_SDK/Include/vma    vk_mem_alloc.h         (Windows)
      target_include_directories(ToolKit SYSTEM PUBLIC
        ${VULKAN_SDK}/Include
        ${VULKAN_SDK}/Include/vma
      )
    else()
      message(FATAL_ERROR
        "TK_VULKAN=ON on Windows requires the Vulkan SDK (VULKAN_SDK "
        "env var or VULKAN_SDK CMake cache entry pointing at the SDK root)."
      )
    endif()
  endif()
endif()

target_include_directories(ToolKit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${GDTK_INCLUDE_DIRS}
)

# Compile definitions -- the public API uses these to switch between
# import / export and between desktop GL / GLES.
target_compile_definitions(ToolKit PUBLIC
  TK_GL_3_0
  $<$<CONFIG:Debug>:TK_DEBUG>
)
target_compile_definitions(ToolKit PRIVATE
  TK_DLL_EXPORT
)

# Opt-in: define TK_VULKAN so the #ifdef-guarded Vulkan branches in
# the engine (ToolKit/Render/Renderer.cpp, Resources/Shader.cpp, ...)
# compile in. Platform.h uses this same symbol to set TKVulkan=1.
# Without it, legacy behavior (GL-only backend) is preserved.
#
# PRIVATE so ToolKit's own sources compile with TK_VULKAN=1 but
# consumers (Editor, Packer, Import) do NOT inherit it through the
# shared public header set -- each consumer decides for itself whether
# to enable the Vulkan branches of its own UI bindings. The Launcher
# is hard-wired to GL via `#undef TK_VULKAN` in Launcher.h, and that
# undef actually takes effect only when TK_VULKAN is not also being
# pushed in via -D from the ToolKit consumer interface (precompiled
# stdafx.h would otherwise expand `Convert2ImGuiTexture` to the Vulkan
# macro branch before Launcher.h is even seen).
#
# Consumers that want the Vulkan path must re-declare TK_VULKAN on
# their own target -- Editor does this today.
if(TK_VULKAN)
  target_compile_definitions(ToolKit PRIVATE TK_VULKAN)
endif()

target_compile_features(ToolKit PUBLIC cxx_std_17)

# Precompiled header. stdafx.h is the project's shared "everything
# everyone needs" header (Platform.h, STL, GLM config, ...); without
# it being injected into every translation unit, files that omit a
# transitive include (e.g. Object.h via ToolKit.h) fail to compile.
# CMake's target_precompile_headers works on both MSVC (cl.exe's
# native /Yu+stdafx.cpp) and GCC/Clang (-include), so this is the
# single source of truth for both toolchains.
target_precompile_headers(ToolKit PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/Source/stdafx.h
)

# GCC 16 enables a handful of new warnings by default. Two of them bite
# the existing engine sources even though the MSVC build was clean:
#   - -Wchanges-meaning         in BillboardPass.h (member named Viewport)
#   - -Wdelete-incomplete       in Audio.cpp (SafeDel on void*)
# Both are noise for this phase; the code is otherwise well-behaved.
# These flags are GCC/Clang-only -- MSVC has its own /W<level> family
# and rejects unknown command-line arguments with D8021.
if(NOT MSVC AND NOT EMSCRIPTEN AND NOT ANDROID)
  target_compile_options(ToolKit PRIVATE
    -Wno-changes-meaning
    -Wno-delete-incomplete
  )
endif()

# GCC 16 (and modern Clang) treat `char*` -> `const char8_t*` conversions as
# hard errors by default, but ToolKit's Util.cpp / utf8.h bridge was written
# against the pre-C++20 relaxed rules. -fpermissive keeps the legacy code
# building on a modern compiler without rewriting the UTF-8 helpers.
# -fpermissive is GCC/Clang-only; MSVC has /permissive- which is the
# inverse and applied via CMAKE_CXX_EXTENSIONS / CMAKE_CXX_STANDARD
# elsewhere in the tree. Emscripten's clang does not know the flag.
if(NOT MSVC AND NOT EMSCRIPTEN AND NOT ANDROID)
  target_compile_options(ToolKit PRIVATE
    -fpermissive
  )
endif()

# Emscripten: thread support (pthreads) has to be requested on both the compile
# and the link line. PUBLIC because the game project links ToolKit and must
# carry the same flag through to its own link step, otherwise emscripten emits
# a single threaded bundle while the engine was compiled for threads.
if(EMSCRIPTEN)
  target_compile_options(ToolKit PUBLIC -pthread)
  target_link_options(ToolKit PUBLIC -pthread)
endif()

# Vendored dependency libraries.
#
# Static libs (minizip + zstd) are PRIVATE: ToolKit's FileManager.cpp
# uses the zip API and the ZSTD compression method
# (MZ_COMPRESS_METHOD_ZSTD), so the symbols must be embedded inside
# libToolKit.so -- this is the link edge that requires PIC on the
# dependency side (see Dependency/CMakeLists.txt's
# CMAKE_POSITION_INDEPENDENT_CODE). PRIVATE keeps them out of the
# public INTERFACE so consumers don't accidentally grow an undeclared
# dependency on minizip/zstd; if a future consumer needs them directly,
# it should declare its own link line.
#
# Shared libs (SDL2, SDL2main, imgui) are NOT linked here. ToolKit's
# public headers do not expose SDL2 or ImGui types, and none of
# ToolKit's source files include them -- adding them to ToolKit's link
# line would forward a transitive dependency that ToolKit itself does
# not have, which lies about the library's interface. Editor /
# Launcher / Import / Packer link SDL2 + imgui directly in their own
# CMakeLists.
target_link_libraries(ToolKit PRIVATE
  minizip
  zstd
)

# Basis Universal -- KTX2 texture compression.
#
# Desktop links `basisu_encoder`, upstream's single archive that contains both
# the encoder and the transcoder (Dependency/CMakeLists.txt documents why one
# archive per platform rather than two libraries). Web/Android link the
# transcoder-only target created in Dependency/CMakeLists.txt, so a game payload
# never carries the encoder.
#
# BASISD_SUPPORT_KTX2_ZSTD=0 arrives through both targets' interface
# definitions: the pak applies zstd to every entry, and a second zstd inside
# ToolKit would collide with the copy minizip already links.
if(EMSCRIPTEN OR ANDROID)
  target_link_libraries(ToolKit PRIVATE basisu_transcoder)
else()
  target_link_libraries(ToolKit PRIVATE basisu_encoder)
endif()

# Platform-specific link libraries.
# Note: GL is intentionally NOT linked here. ToolKit uses glad (vendored)
# which resolves OpenGL entry points dynamically at runtime. Linking
# libGL would force every consumer (Editor) to pull in the system OpenGL
# ABI, which is unnecessary and complicates distributions without
# mesa-libGL-devel installed.
if(EMSCRIPTEN)
  # Emscripten provides threads through the -pthread flag (see above); there is
  # no separate pthread / dl library to link against.
elseif(ANDROID)
  # Bionic carries pthread in libc and there is no separate dl library to ask for. The
  # engine also renders through GL ES 3 on Android, which flips GLBackend onto the ES
  # entry points (glInvalidateFramebuffer and friends).
  target_compile_definitions(ToolKit PUBLIC TK_GL_ES_3_0)
elseif(UNIX)
  target_link_libraries(ToolKit PUBLIC pthread dl)
  if(TK_VULKAN)
    # Linux distro packaging for Vulkan + shaderc is wildly
    # inconsistent; using -l<name> with the canonical "vulkan-1" /
    # "shaderc" SONAMEs breaks because the SONAMEs don't always
    # exist as unversioned .so files. The reliable cross-distro
    # strategy is to import each library directly by absolute path.
    #
    #   - vulkan-1     : libvulkan.so.1 (loader)
    #                   Debian/Ubuntu: /usr/lib/<triple>/libvulkan.so.1
    #                   Fedora/RHEL:  /usr/lib64/libvulkan.so.1
    #
    #   - shaderc     : libshaderc_shared.so.1 (the only shared build
    #                   most distros ship; libshaderc.so tends to be
    #                   static-only or absent on Linux). Pulled in
    #                   transitively from SPIRV-Tools at runtime.
    find_library(_TK_VULKAN_LOADER_LIB
      NAMES vulkan
      PATHS /usr/lib64 /usr/lib /usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu
      NO_DEFAULT_PATH
      REQUIRED
    )
    find_library(_TK_SHADERC_LIB
      NAMES shaderc_shared
      PATHS /usr/lib64 /usr/lib /usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu
      NO_DEFAULT_PATH
      REQUIRED
    )
    target_link_libraries(ToolKit PUBLIC
      ${_TK_VULKAN_LOADER_LIB}
      ${_TK_SHADERC_LIB}
    )
  endif()
elseif(WIN32)
  target_link_libraries(ToolKit PUBLIC OpenGL32)
  if(TK_VULKAN)
    # VULKAN_SDK/Lib contains vulkan-1.lib (the import library). The
    # VS linker does NOT automatically search VULKAN_SDK/Lib even
    # when the env var is set, so add it explicitly.
    target_link_directories(ToolKit PUBLIC "${VULKAN_SDK}/Lib")
    target_link_libraries(ToolKit PUBLIC vulkan-1)
    # shaderc: the LunarG SDK ships shaderc_combined[d].lib (a static
    # amalgamation of shaderc + glslang + SPIRV-Tools + SPIRV-Tools-opt).
    # Pick the Debug-suffixed variant for Debug configs so the CRT
    # (/MD vs /MDd + _ITERATOR_DEBUG_LEVEL) matches the rest of the tree.
    target_link_libraries(ToolKit PUBLIC
        shaderc_combined$<$<CONFIG:Debug>:d>)
    # The LunarG SDK ships prebuilt shaderc_combined[d].lib without the
    # matching .pdb files. The embedded PDB paths (glslangd.pdb,
    # SPIRV-Toolsd.pdb, ...) reference the builder's machine and the
    # linker warns (LNK4099) on every object -- an informational warning,
    # harmless, but noisy. Suppress it.
    if(MSVC)
      target_link_options(ToolKit PRIVATE "/ignore:4099")
    endif()
  endif()
endif()

# Output naming:
#   Unix    Debug:   libToolKitd.so
#   Unix    Release: libToolKit.so
#   Windows Debug:   ToolKitd.dll
#   Windows Release: ToolKit.dll
#
# CMake's default PREFIX handles the platform split automatically:
# empty on Windows (SHARED libs get no prefix), "lib" on Unix.
# We only override OUTPUT_NAME for the Debug 'd' suffix.
#
# The $<0:> trailer strips the multi-config generator's $<CONFIGURATION>
# suffix so binaries land flat in Bin<Config>/ instead of Bin<Config>/Debug/.
set_target_properties(ToolKit PROPERTIES
  OUTPUT_NAME "ToolKit$<$<CONFIG:Debug>:d>"
  RUNTIME_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
  LIBRARY_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
  ARCHIVE_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
)

# All binaries now live under Bin<Config>/ so Import and Packer find
# libToolKitd.so / ToolKitd.dll next to themselves at runtime. No
# POST_BUILD copy step is needed -- the Windows loader searches the
# exe directory first, and Linux RPATH handles the rest.
