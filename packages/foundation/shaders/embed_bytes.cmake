# Converts a compiled binary (e.g. .metallib) into a C++ header containing constexpr uint8_t[]
# Usage: cmake -DINPUT_BIN=... -DOUTPUT_HPP=... -DARRAY_NAME=... -P embed_bytes.cmake

file(READ "${INPUT_BIN}" HEX_DATA HEX)
string(LENGTH "${HEX_DATA}" HEX_LEN)

math(EXPR BYTE_COUNT "${HEX_LEN} / 2")

set(OUT_CONTENT "#pragma once\n#include <cstdint>\n#include <cstddef>\n\nnamespace pixelzero::shaders {\n\ninline constexpr std::uint8_t ${ARRAY_NAME}[${BYTE_COUNT}] = {\n")

set(BYTES_LIST "")
set(IDX 0)
set(COL 0)
while(IDX LESS HEX_LEN)
    string(SUBSTRING "${HEX_DATA}" ${IDX} 2 B0)
    if(COL EQUAL 0)
        string(APPEND BYTES_LIST "    0x${B0}u,")
    else()
        string(APPEND BYTES_LIST " 0x${B0}u,")
    endif()
    math(EXPR COL "${COL} + 1")
    if(COL EQUAL 16)
        string(APPEND BYTES_LIST "\n")
        set(COL 0)
    endif()
    math(EXPR IDX "${IDX} + 2")
endwhile()

if(NOT COL EQUAL 0)
    string(APPEND BYTES_LIST "\n")
endif()

string(APPEND OUT_CONTENT "${BYTES_LIST}};\n\n} // namespace pixelzero::shaders\n")
file(WRITE "${OUTPUT_HPP}" "${OUT_CONTENT}")
