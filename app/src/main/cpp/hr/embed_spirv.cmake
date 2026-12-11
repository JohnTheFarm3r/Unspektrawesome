# Writes SPIR-V files into a C++ header as uint32 arrays named spv_<file name>.
#   cmake -DOUT=<header> -DINPUTS=<a.spv|b.spv|...> -P embed_spirv.cmake
string(REPLACE "|" ";" inputs "${INPUTS}")
list(SORT inputs)
set(text "// Generated from the GLSL compute shaders by embed_spirv.cmake. Do not edit.\n#pragma once\n#include <cstdint>\n\n")
foreach(spv ${inputs})
    get_filename_component(name "${spv}" NAME_WE)
    file(READ "${spv}" hex HEX)
    # Bytes to little endian 32 bit words.
    string(REGEX REPLACE "(..)(..)(..)(..)" "0x\\4\\3\\2\\1u, " words "${hex}")
    string(APPEND text "static const uint32_t spv_${name}[] = {\n    ${words}\n};\n\n")
endforeach()
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL text)
    file(WRITE "${OUT}" "${text}")
endif()
