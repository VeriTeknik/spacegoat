# SPDX-License-Identifier: AGPL-3.0-or-later
# Host check of the hub origin rule (hub_url.cmake). Run from boards/esp-common/sg_esp: cmake -P tests/hub_url_test.cmake
include("${CMAKE_CURRENT_LIST_DIR}/../hub_url.cmake")

set(failures 0)
foreach(url
    "https://hub.example" "https://hub.example:443" "https://hub.example:1" "https://hub.example:65535"
    "https://localhost" "https://192.168.1.10:8443" "https://a-b.c-d.example" "https://x1.example")
  sg_hub_url_valid("${url}" ok)
  if(NOT ok)
    message("FAIL refused a good origin: ${url}")
    math(EXPR failures "${failures} + 1")
  endif()
endforeach()
foreach(url
    "" "http://hub.example" "https://hub.example/path" "https://" "https://hub.example:"
    "https://hub.example:0" "https://hub.example:65536" "https://hub.example:99999" "https://hub.example:0443"
    "https://-" "https://..." "https://." "https://hub..example" "https://.hub.example" "https://hub.example."
    "https://-hub.example" "https://hub-.example" "https://hub.-example"
    "https://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.example")
  sg_hub_url_valid("${url}" ok)
  if(ok)
    message("FAIL accepted a bad origin: '${url}'")
    math(EXPR failures "${failures} + 1")
  endif()
endforeach()
if(failures)
  message(FATAL_ERROR "${failures} failures")
endif()
message("hub origin rule: all checks passed")
