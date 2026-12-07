# Writes the text of IN into OUT as a C++ string literal, so the OpenGL tracer compiles the same
# shader file the Vulkan build compiles to SPIR-V. Run as a script: cmake -DIN=... -DOUT=... -P.
#
# The text is split into raw string pieces the compiler concatenates: MSVC refuses a single literal
# piece longer than 16380 bytes (C2026), and the shader is larger than that.

file(READ "${IN}" text)
string(LENGTH "${text}" length)

set(piece 8000)
set(content "// Generated from ${IN} by EmbedShaderText.cmake. Do not edit.\n")
string(APPEND content "static const char* GpuTraceShaderSource =\n")

set(offset 0)
while(offset LESS length)
  string(SUBSTRING "${text}" ${offset} ${piece} chunk)
  string(APPEND content "R\"TKGLSL(${chunk})TKGLSL\"\n")
  math(EXPR offset "${offset} + ${piece}")
endwhile()
string(APPEND content ";\n")

# Only rewrite when the text changed, so an unrelated build does not recompile the tracer.
if(EXISTS "${OUT}")
  file(READ "${OUT}" previous)
  if(previous STREQUAL content)
    return()
  endif()
endif()
file(WRITE "${OUT}" "${content}")
