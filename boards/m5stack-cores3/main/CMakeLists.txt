# SPDX-License-Identifier: AGPL-3.0-or-later
# A development CA is embedded under one fixed name, whatever the file is called.
set(embed "")
if(CONFIG_SG_DEV_EXTRA_CA)
  configure_file("${CONFIG_SG_DEV_EXTRA_CA}" "${CMAKE_BINARY_DIR}/sg_dev_ca.pem" COPYONLY)
  list(APPEND embed "${CMAKE_BINARY_DIR}/sg_dev_ca.pem")
endif()

idf_component_register(
  SRCS "app_main.c" "storage.c" "net.c" "hub_client.c" "setup_ap.c" "sg_glyph.c" "face_layout.c" "wifi_pair.c" "../../common/sg_strings.c" "../../common/sg_status_view.c" "ui.cpp" "third_party/u8g2_fonts/sg_fonts.c"
  INCLUDE_DIRS "." "../../common"
  PRIV_REQUIRES sg_core nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_http_server esp-tls mbedtls esp_timer lwip
  EMBED_TXTFILES ${embed})

# The hub origin is checked when the project is configured: a device must never be built to talk plain HTTP.
# The rule is in hub_url.cmake, where tests/hub_url_test.cmake checks it.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
  include("${CMAKE_CURRENT_LIST_DIR}/hub_url.cmake")
  sg_hub_url_valid("${CONFIG_SG_HUB_URL}" sg_hub_url_ok)
  if(NOT sg_hub_url_ok)
    message(FATAL_ERROR "CONFIG_SG_HUB_URL must be set to https://host[:port] without a path, the port 1 to 65535 (got: '${CONFIG_SG_HUB_URL}')")
  endif()
endif()
