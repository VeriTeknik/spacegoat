# SPDX-License-Identifier: AGPL-3.0-or-later
# Writes the bytes of IN as a C array in OUT: `const unsigned char NAME[]` and its length, NAME_len (NAME: sg_font_ttf
# when not given).
if(NOT NAME)
  set(NAME sg_font_ttf)
endif()
file(READ ${IN} hex HEX)
string(LENGTH "${hex}" hex_len)
math(EXPR len "${hex_len} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n" bytes "${bytes}")
file(WRITE ${OUT} "/* Generated from the font file; do not edit. */\n#include <stddef.h>\nconst unsigned char ${NAME}[] = {\n${bytes}};\nconst size_t ${NAME}_len = ${len};\n")
