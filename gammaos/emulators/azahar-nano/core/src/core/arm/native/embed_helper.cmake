# GammaOS: turns the built native execution helper into a C++ source (an array of its bytes),
# so the emulator's core library carries the helper that matches it.
#   cmake -DIN=<helper binary> -DOUT=<source file> -P embed_helper.cmake
file(READ "${IN}" bytes HEX)
string(LENGTH "${bytes}" hex_length)
math(EXPR byte_count "${hex_length} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${bytes}")
file(WRITE "${OUT}" "// Made by embed_helper.cmake from the helper binary: not edited by hand.\n#include <cstddef>\nnamespace Core::Native {\nextern const unsigned char helper_image[] = {${bytes}};\nextern const std::size_t helper_image_size = ${byte_count};\n}\n")
