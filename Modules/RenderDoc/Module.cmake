# RenderDoc -- see CMake/ToolKitModules.cmake for what these lists mean.
#
# The capture core is in the engine (a game captures too); the editor glue is a static library of
# its own (CMakeLists.txt), whose API editor plugins may call, hence the host include dir.
# ThirdParty/renderdoc_app.h is included by relative path from the capture core and is on no
# include path.

file(GLOB_RECURSE TK_MODULE_ENGINE_SOURCES ${CMAKE_CURRENT_LIST_DIR}/Source/*.cpp)
set(TK_MODULE_ENGINE_INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/Source)

set(TK_MODULE_HOST_INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/Editor)
set(TK_MODULE_TARGET ON)
