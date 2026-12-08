# LightProbeBake -- path traced light probe and lightmap baker.
#
# The probe bake traces on the CPU. The lightmap bake traces on the GPU through an OpenGL 4.3
# compute context of its own (Source/GpuPathTracer.*, loaded through SDL, independent of the
# engine's GL 3.3 / GLES loader) and falls back to the CPU tracer when no such context exists.
#
# A STATIC library linked into the Editor and the ProbeBake tool, never into a game and never into the web
# build: a shipped game only samples the baked coefficients, and the wasm should not carry a
# ray tracer.
#
# Source layout: Source/ holds the module, Tools/ holds the ProbeBake command line front end.
# The bake owns no engine object after its synchronous scene snapshot, so the lifetime rules in
# AGENTS.md are satisfied by construction.

file(GLOB_RECURSE LIGHT_PROBE_BAKE_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/Source/*.cpp
)

# xatlas (MIT, vendored unmodified) generates the lightmap uv set. Built without the engine's
# precompiled header: it is plain C++ and must not see the engine's macros.
set(LIGHT_PROBE_BAKE_XATLAS ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/xatlas/xatlas.cpp)
# XA_MULTITHREADED=0: by default every xatlas::Atlas starts a worker pool of its own, and the bake
# holds one atlas per mesh while it packs, which reached two thousand idle threads on a 190 mesh
# scene. The bake runs the meshes in parallel on the engine's pool instead.
set_source_files_properties(${LIGHT_PROBE_BAKE_XATLAS} PROPERTIES
  SKIP_PRECOMPILE_HEADERS ON
  COMPILE_DEFINITIONS XA_MULTITHREADED=0
)

# The GPU tracer's shader lives in Shaders/GpuTrace.comp. OpenGL compiles its text at run time, so
# the build embeds it as a string; Vulkan takes SPIR-V, which glslc from the Vulkan SDK compiles here
# when it can be found. Without glslc the Vulkan tracer is left out and the bake uses OpenGL.
set(LIGHT_PROBE_BAKE_SHADER ${CMAKE_CURRENT_SOURCE_DIR}/Shaders/GpuTrace.comp)
set(LIGHT_PROBE_BAKE_GENERATED ${CMAKE_CURRENT_BINARY_DIR}/Generated)
file(MAKE_DIRECTORY ${LIGHT_PROBE_BAKE_GENERATED})

add_custom_command(
  OUTPUT ${LIGHT_PROBE_BAKE_GENERATED}/GpuTraceSource.inl
  COMMAND ${CMAKE_COMMAND}
          -DIN=${LIGHT_PROBE_BAKE_SHADER}
          -DOUT=${LIGHT_PROBE_BAKE_GENERATED}/GpuTraceSource.inl
          -P ${CMAKE_CURRENT_SOURCE_DIR}/CMake/EmbedShaderText.cmake
  DEPENDS ${LIGHT_PROBE_BAKE_SHADER} ${CMAKE_CURRENT_SOURCE_DIR}/CMake/EmbedShaderText.cmake
  COMMENT "Embedding GpuTrace.comp"
  VERBATIM)
set(LIGHT_PROBE_BAKE_SHADER_OUTPUTS ${LIGHT_PROBE_BAKE_GENERATED}/GpuTraceSource.inl)

find_program(TK_GLSLC glslc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
if(TK_GLSLC)
  # name, VALIDITY_PASS, PROBE_PASS
  foreach(variant "Validity;1;0" "Trace;0;0" "Probe;0;1")
    list(GET variant 0 name)
    list(GET variant 1 validity)
    list(GET variant 2 probe)
    set(output ${LIGHT_PROBE_BAKE_GENERATED}/GpuTrace${name}.spv.inc)
    add_custom_command(
      OUTPUT ${output}
      COMMAND ${TK_GLSLC} -fshader-stage=compute -std=450core --target-env=vulkan1.1 -O
              -DVALIDITY_PASS=${validity} -DPROBE_PASS=${probe} -mfmt=c -o ${output} ${LIGHT_PROBE_BAKE_SHADER}
      DEPENDS ${LIGHT_PROBE_BAKE_SHADER}
      COMMENT "Compiling GpuTrace.comp (${name}) to SPIR-V"
      VERBATIM)
    list(APPEND LIGHT_PROBE_BAKE_SHADER_OUTPUTS ${output})

    # The same kernel casting hardware rays (GL_EXT_ray_query), for GPUs with ray tracing.
    set(output ${LIGHT_PROBE_BAKE_GENERATED}/GpuTrace${name}Rq.spv.inc)
    add_custom_command(
      OUTPUT ${output}
      COMMAND ${TK_GLSLC} -fshader-stage=compute -std=460core --target-env=vulkan1.2 -O -DRAY_QUERY=1
              -DVALIDITY_PASS=${validity} -DPROBE_PASS=${probe} -mfmt=c -o ${output} ${LIGHT_PROBE_BAKE_SHADER}
      DEPENDS ${LIGHT_PROBE_BAKE_SHADER}
      COMMENT "Compiling GpuTrace.comp (${name}, ray query) to SPIR-V"
      VERBATIM)
    list(APPEND LIGHT_PROBE_BAKE_SHADER_OUTPUTS ${output})
  endforeach()
  set(LIGHT_PROBE_BAKE_VULKAN ON)
else()
  message(STATUS "LightProbeBake: glslc not found (install the Vulkan SDK), the GPU bake runs on OpenGL only.")
  set(LIGHT_PROBE_BAKE_VULKAN OFF)
endif()

add_library(LightProbeBake STATIC
  ${LIGHT_PROBE_BAKE_SOURCES}
  ${LIGHT_PROBE_BAKE_XATLAS}
  ${LIGHT_PROBE_BAKE_SHADER}
  ${LIGHT_PROBE_BAKE_SHADER_OUTPUTS}
)

target_include_directories(LightProbeBake PRIVATE
  ${LIGHT_PROBE_BAKE_GENERATED}
  # Vulkan headers only, vendored with SDL2; the loader is opened at run time.
  ${CMAKE_SOURCE_DIR}/Dependency/SDL2/src/video/khronos
)

if(LIGHT_PROBE_BAKE_VULKAN)
  target_compile_definitions(LightProbeBake PRIVATE TK_GPUBAKE_VULKAN)
endif()

if(WIN32)
  # GPU selection: DXGI tells which adapter drives a display, PDH how busy each one is.
  target_link_libraries(LightProbeBake PRIVATE dxgi pdh)
endif()

target_include_directories(LightProbeBake PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/Source
  ${GDTK_INCLUDE_DIRS}
)

target_compile_definitions(LightProbeBake PRIVATE
  TK_DLL_IMPORT
  TK_GL_3_0
  $<$<CONFIG:Debug>:TK_DEBUG>
)

# Mirror ToolKit's Vulkan gate: the engine headers this module includes expand their Vulkan
# branches too, and both sides have to agree on them.
if(TK_VULKAN)
  target_compile_definitions(LightProbeBake PRIVATE TK_VULKAN)
endif()

target_compile_features(LightProbeBake PUBLIC cxx_std_17)

# ToolKit's stdafx.h is the project's shared "everything everyone needs" header; without it
# being injected into every translation unit, files that omit a transitive include fail.
target_precompile_headers(LightProbeBake PRIVATE
  ${CMAKE_SOURCE_DIR}/ToolKit/Source/stdafx.h
)

# Same GCC/Clang workarounds the other ToolKit consumers need. MSVC rejects both flags.
if(NOT MSVC)
  target_compile_options(LightProbeBake PRIVATE
    -Wno-changes-meaning
    -fpermissive
  )
endif()

# SDL2: GpuBakeContext creates the hidden window and the GL 4.3 context the GPU tracer runs on.
target_link_libraries(LightProbeBake PUBLIC ToolKit SDL2)

# Output naming follows the other modules:
#   Windows Debug:   LightProbeBaked.lib      Unix Debug:   libLightProbeBaked.a
#   Windows Release: LightProbeBake.lib       Unix Release: libLightProbeBake.a
set_target_properties(LightProbeBake PROPERTIES
  OUTPUT_NAME "LightProbeBake$<$<CONFIG:Debug>:d>"
  RUNTIME_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
  LIBRARY_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
  ARCHIVE_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
)

# ---------------------------------------------------------------------------
# ProbeBake -- headless command line front end.
#
# Boots the engine with the null backend (no window) so a CI box can refresh a stale bake. The
# editor calls Bake() in process instead of shelling out to this. --lightmap opens a hidden GL 4.3
# context for the GPU tracer unless --cpu is given; SDL_VIDEODRIVER=offscreen serves a box with no
# display.
# ---------------------------------------------------------------------------
add_executable(ProbeBake
  ${CMAKE_CURRENT_SOURCE_DIR}/Tools/ProbeBakeMain.cpp
)

target_include_directories(ProbeBake PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/Source
  ${GDTK_INCLUDE_DIRS}
)

target_compile_definitions(ProbeBake PRIVATE
  TK_DLL_IMPORT
  TK_GL_3_0
  $<$<CONFIG:Debug>:TK_DEBUG>
)

if(TK_VULKAN)
  target_compile_definitions(ProbeBake PRIVATE TK_VULKAN)
endif()

target_compile_features(ProbeBake PRIVATE cxx_std_17)

target_precompile_headers(ProbeBake PRIVATE
  ${CMAKE_SOURCE_DIR}/ToolKit/Source/stdafx.h
)

if(NOT MSVC)
  target_compile_options(ProbeBake PRIVATE
    -Wno-changes-meaning
    -Wno-delete-incomplete
    -fpermissive
  )
endif()

# Same engine link surface Packer uses; the bake pulls in none of the optional libs itself.
target_link_libraries(ProbeBake PRIVATE
  LightProbeBake
  ToolKit
  SDL2
  SDL2main
  glm
  glad
  RapidXml
  stb
  miniaudio
  poolstl
  tkimgui
)

if(UNIX AND NOT APPLE)
  find_package(OpenGL REQUIRED)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GLX REQUIRED glx)

  target_link_libraries(ProbeBake PRIVATE
    OpenGL::GL
    ${GLX_LIBRARIES}
    pthread
    dl
  )
elseif(WIN32)
  target_link_libraries(ProbeBake PRIVATE OpenGL32)
endif()

add_dependencies(ProbeBake ToolKit LightProbeBake)

set_target_properties(ProbeBake PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
  LIBRARY_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
  ARCHIVE_OUTPUT_DIRECTORY "${GDTK_BIN_DIR}/$<0:>"
)

if(UNIX OR WIN32)
  set_target_properties(ProbeBake PROPERTIES
    BUILD_RPATH   "$ORIGIN"
    INSTALL_RPATH "$ORIGIN"
  )
endif()
