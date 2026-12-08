# CollideAndSlide -- see CMake/ToolKitModules.cmake for what these lists mean.
#
# Runtime in the engine (every game gets it), editor half in Editor.exe, no target of its own.

file(GLOB_RECURSE TK_MODULE_ENGINE_SOURCES ${CMAKE_CURRENT_LIST_DIR}/Source/*.cpp)
set(TK_MODULE_ENGINE_INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/Source)

file(GLOB_RECURSE TK_MODULE_EDITOR_SOURCES ${CMAKE_CURRENT_LIST_DIR}/Editor/*.cpp)
