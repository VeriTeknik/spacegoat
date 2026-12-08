# SPDX-License-Identifier: AGPL-3.0-or-later
# The two release public keys a build embeds (spec/update.md, sections 3 and 11), from their text to the bytes the
# core takes: cmake -DIN=<keys file> -DOUT=<header> -P release-keys.cmake
#
# The keys file has one key per line, `<key id> ed25519:<base64url>`; empty lines and lines starting with # are
# skipped. A build is refused, and no header written, unless the file holds exactly the two ids of one set (test:
# test-release-primary and test-release-backup; production: release-primary and release-backup), each with a key
# whose text is 32 bytes in canonical base64url without padding, whose y is below p, that is not of small order, and
# that is not the other key. Public keys only: a private key has no place in this file or anywhere in the build.
cmake_minimum_required(VERSION 3.16)
if(NOT IN OR NOT OUT)
  message(FATAL_ERROR "usage: cmake -DIN=<keys file> -DOUT=<header> -P release-keys.cmake")
endif()

set(alphabet "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_")
# The encodings of the points of small order, and the two of them with the sign bit set that name no point; RFC 8032
# leaves no other spelling of these below p.
set(small_order
  0100000000000000000000000000000000000000000000000000000000000000 0100000000000000000000000000000000000000000000000000000000000080
  ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff
  0000000000000000000000000000000000000000000000000000000000000000 0000000000000000000000000000000000000000000000000000000000000080
  c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac03fa
  26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05 26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc85)

function(refuse why)
  message(FATAL_ERROR "release keys ${IN}: ${why}; nothing is embedded")
endfunction()

# 32 bytes as 64 lowercase hex digits, from 43 base64url characters whose last two bits are 0.
function(decode text out)
  string(LENGTH "${text}" n)
  if(NOT n EQUAL 43)
    refuse("a key is not 43 base64url characters")
  endif()
  set(acc 0)
  set(bits 0)
  set(hex "")
  math(EXPR last "${n} - 1")
  foreach(i RANGE ${last})
    string(SUBSTRING "${text}" ${i} 1 ch)
    string(FIND "${alphabet}" "${ch}" v)
    if(v LESS 0)
      refuse("a key holds a character that is not base64url")
    endif()
    math(EXPR acc "((${acc} << 6) | ${v}) & 4095")
    math(EXPR bits "${bits} + 6")
    if(bits GREATER_EQUAL 8)
      math(EXPR bits "${bits} - 8")
      math(EXPR byte "(${acc} >> ${bits}) & 255" OUTPUT_FORMAT HEXADECIMAL)
      string(SUBSTRING "${byte}" 2 -1 byte)
      string(LENGTH "${byte}" bl)
      if(bl EQUAL 1)
        set(byte "0${byte}")
      endif()
      string(APPEND hex "${byte}")
    endif()
  endforeach()
  # 43 characters carry 258 bits: the two left over are 0 in the one canonical spelling.
  math(EXPR rest "${acc} & ((1 << ${bits}) - 1)")
  if(NOT bits EQUAL 2 OR NOT rest EQUAL 0)
    refuse("a key is not in its canonical spelling")
  endif()
  string(TOLOWER "${hex}" hex)
  set(${out} "${hex}" PARENT_SCOPE)
endfunction()

file(STRINGS "${IN}" lines)
set(ids "")
set(body "")
foreach(line IN LISTS lines)
  string(STRIP "${line}" line)
  if(line STREQUAL "" OR line MATCHES "^#")
    continue()
  endif()
  if(NOT line MATCHES "^([a-z0-9][a-z0-9-]+) ed25519:([A-Za-z0-9_-]+)$")
    refuse("a line is not `<key id> ed25519:<base64url>`")
  endif()
  set(id "${CMAKE_MATCH_1}")
  set(text "${CMAKE_MATCH_2}")
  if(NOT id MATCHES "^(test-)?release-(primary|backup)$")
    refuse("`${id}` is not a release key id")
  endif()
  if(id IN_LIST ids)
    refuse("`${id}` is there twice")
  endif()
  decode("${text}" hex)
  # y below p = 2^255 - 19: the top byte without its sign bit, and the 30 below it, all 0xff, the lowest 0xed or more.
  string(SUBSTRING "${hex}" 0 2 low)
  string(SUBSTRING "${hex}" 2 60 middle)
  string(SUBSTRING "${hex}" 62 2 top)
  string(REPEAT "f" 60 all_f)
  if(middle STREQUAL all_f AND (top STREQUAL "7f" OR top STREQUAL "ff"))
    math(EXPR lowv "0x${low}")
    if(lowv GREATER_EQUAL 237)
      refuse("`${id}` has a y that is not below p")
    endif()
  endif()
  if(hex IN_LIST small_order)
    refuse("`${id}` is of small order")
  endif()
  if(hex IN_LIST hexes)
    refuse("the two keys are the same key")
  endif()
  list(APPEND hexes "${hex}")
  list(APPEND texts "${text}")
  list(APPEND ids "${id}")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " bytes "${hex}")
  string(APPEND body "    {.key_id = \"${id}\", .public_key = {${bytes}}, .bad_text = 0},\n")
endforeach()

list(SORT ids)
if(ids STREQUAL "test-release-backup;test-release-primary")
  set(test 1)
elseif(ids STREQUAL "release-backup;release-primary")
  set(test 0)
else()
  refuse("the file must hold exactly the two ids of one set, test or production")
endif()

# A production set never holds a published key, whatever its id: every ed25519 key the published vectors name
# (spec/vectors/update.json: the two test release keys, the unknown signer, the vectors' other keys) is refused by its
# bytes. Without the vectors file nothing can be told apart, so a production set is refused then too.
if(NOT test)
  set(vectors "${CMAKE_CURRENT_LIST_DIR}/../../../spec/vectors/update.json")
  if(NOT EXISTS "${vectors}")
    refuse("the published keys to refuse (spec/vectors/update.json) are not there")
  endif()
  file(READ "${vectors}" published)
  string(REGEX MATCHALL "ed25519:[A-Za-z0-9_-]+" published "${published}")
  # The set's keys are canonical (checked above), and a canonical spelling names its 32 bytes alone: the text is compared.
  foreach(p IN LISTS published)
    string(SUBSTRING "${p}" 8 -1 ptext)
    if(ptext IN_LIST texts)
      refuse("a production set holds a published test key (${ptext}); its private bytes are public")
    endif()
  endforeach()
endif()

get_filename_component(source "${IN}" NAME)
file(WRITE "${OUT}.tmp" "/* Generated from ${source} by cmake/release-keys.cmake: do not edit. */\n#ifndef SG_RELEASE_KEYS_H\n#define SG_RELEASE_KEYS_H\n#include \"sg/release.h\"\n/* 1: this build embeds the published test keys, never a production one (spec/update.md section 11). */\n#define SG_RELEASE_KEYS_TEST ${test}\nstatic const sg_release_key sg_release_keys[2] = {\n${body}};\n#endif\n")
file(RENAME "${OUT}.tmp" "${OUT}")
