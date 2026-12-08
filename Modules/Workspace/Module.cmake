# Workspace -- see CMake/ToolKitModules.cmake for what these lists mean.
#
# A static library of its own (CMakeLists.txt), linked into the Editor, the Launcher, the Packer and
# Import. Editor
# headers include Workspace.h, so its headers are a host include dir: the editor, the tools and
# editor plugins see them.

set(TK_MODULE_HOST_INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/Source)
set(TK_MODULE_TARGET ON)
