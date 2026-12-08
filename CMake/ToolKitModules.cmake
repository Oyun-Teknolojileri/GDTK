# ToolKitModules.cmake -- collects what every module under Modules/ contributes to the build.
#
# A module is a folder Modules/<Name>/ with a Module.cmake at its root. Module.cmake only declares
# lists, it builds nothing; the engine, the editor, the root CMakeLists and the consumer helpers
# (ToolKitEngine.cmake, ToolKitEditor.cmake) read them from here, so adding a module never means
# editing those files. The variables a Module.cmake may set, all absolute paths
# (${CMAKE_CURRENT_LIST_DIR} is the module folder while it is read):
#
#   TK_MODULE_ENGINE_SOURCES       .cpp compiled INTO the engine library (every platform, games too)
#   TK_MODULE_ENGINE_INCLUDE_DIRS  public engine headers: the engine, the host tools and games see them
#   TK_MODULE_EDITOR_SOURCES       .cpp compiled INTO Editor.exe (an editor half that registers through
#                                  Editor/Source/EditorApi.h from a static initializer; a static library
#                                  would lose it, the linker drops an archive member nothing references)
#   TK_MODULE_HOST_INCLUDE_DIRS    headers of a host-only library, seen by the editor, the tools and
#                                  editor plugins
#   TK_MODULE_TARGET               ON when the module has a CMakeLists.txt with a target of its own.
#                                  Such a target is host-only: it is added on desktop builds, never on
#                                  Web or Android, where only the engine is built.
#
# Usage: include this file, then call tk_collect_modules(<engine root>). It sets, in the caller's
# scope, TK_MODULES_ENGINE_SOURCES, TK_MODULES_ENGINE_INCLUDE_DIRS, TK_MODULES_EDITOR_SOURCES,
# TK_MODULES_HOST_INCLUDE_DIRS, TK_MODULES_TARGET_DIRS (module folders with a target) and
# TK_MODULES_NAMES, in module name order.

include_guard(GLOBAL)

function(tk_collect_modules toolkitDir)
  file(GLOB _tk_module_files "${toolkitDir}/Modules/*/Module.cmake")
  list(SORT _tk_module_files)

  set(_engineSources)
  set(_engineIncludes)
  set(_editorSources)
  set(_hostIncludes)
  set(_targetDirs)
  set(_names)

  foreach(_tk_module_file ${_tk_module_files})
    # A module sets only what it has; clear the previous module's lists first.
    set(TK_MODULE_ENGINE_SOURCES)
    set(TK_MODULE_ENGINE_INCLUDE_DIRS)
    set(TK_MODULE_EDITOR_SOURCES)
    set(TK_MODULE_HOST_INCLUDE_DIRS)
    set(TK_MODULE_TARGET OFF)

    include(${_tk_module_file})

    get_filename_component(_tk_module_dir "${_tk_module_file}" DIRECTORY)
    get_filename_component(_tk_module_name "${_tk_module_dir}" NAME)

    list(APPEND _names ${_tk_module_name})
    list(APPEND _engineSources ${TK_MODULE_ENGINE_SOURCES})
    list(APPEND _engineIncludes ${TK_MODULE_ENGINE_INCLUDE_DIRS})
    list(APPEND _editorSources ${TK_MODULE_EDITOR_SOURCES})
    list(APPEND _hostIncludes ${TK_MODULE_HOST_INCLUDE_DIRS})
    if(TK_MODULE_TARGET)
      list(APPEND _targetDirs ${_tk_module_dir})
    endif()
  endforeach()

  set(TK_MODULES_ENGINE_SOURCES "${_engineSources}" PARENT_SCOPE)
  set(TK_MODULES_ENGINE_INCLUDE_DIRS "${_engineIncludes}" PARENT_SCOPE)
  set(TK_MODULES_EDITOR_SOURCES "${_editorSources}" PARENT_SCOPE)
  set(TK_MODULES_HOST_INCLUDE_DIRS "${_hostIncludes}" PARENT_SCOPE)
  set(TK_MODULES_TARGET_DIRS "${_targetDirs}" PARENT_SCOPE)
  set(TK_MODULES_NAMES "${_names}" PARENT_SCOPE)
endfunction()
