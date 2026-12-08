# LightProbeBake -- see CMake/ToolKitModules.cmake for what these lists mean.
#
# A static library of its own (CMakeLists.txt) plus the ProbeBake tool; the Editor links the library,
# a game never does. Its consumers get the include dir from the target.

set(TK_MODULE_TARGET ON)
