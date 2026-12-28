# Converts a compiled .spv binary into a C++ header containing constexpr uint32_t[]
# Usage: cmake -DINPUT_SPV=... -DOUTPUT_HPP=... -DARRAY_NAME=... -P embed_spv.cmake

file(READ "${INPUT_SPV}" HEX_DATA HEX)
string(LENGTH "${HEX_DATA}" HEX_LEN)

math(EXPR WORD_COUNT "${HEX_LEN} / 8")

set(OUT_CONTENT "#pragma once\n#include <cstdint>\n#include <cstddef>\n\nnamespace pixelzero::shaders {\n\ninline constexpr std::uint32_t ${ARRAY_NAME}[${WORD_COUNT}] = {\n")

set(WORDS_LIST "")
set(IDX 0)
while(IDX LESS HEX_LEN)
    string(SUBSTRING "${HEX_DATA}" ${IDX} 8 WORD_LE)
    string(SUBSTRING "${WORD_LE}" 0 2 B0)
    string(SUBSTRING "${WORD_LE}" 2 2 B1)
    string(SUBSTRING "${WORD_LE}" 4 2 B2)
    string(SUBSTRING "${WORD_LE}" 6 2 B3)
    string(APPEND WORDS_LIST "    0x${B3}${B2}${B1}${B0}u,\n")
    math(EXPR IDX "${IDX} + 8")
endwhile()

string(APPEND OUT_CONTENT "${WORDS_LIST}};\n\n} // namespace pixelzero::shaders\n")
file(WRITE "${OUTPUT_HPP}" "${OUT_CONTENT}")
