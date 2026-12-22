# SPDX-License-Identifier: AGPL-3.0-or-later
# The ESP32 platform layer every ESP-IDF board shares: storage, network, clock, the HTTPS client, the setup network,
# the known networks and where the face is drawn. The board's own directory keeps its screen and its loop.

# A development CA is embedded under one fixed name, whatever the file is called. A relative path is read from the
# project directory (the board's directory), wherever this component lives.
set(embed "")
if(CONFIG_SG_DEV_EXTRA_CA)
  idf_build_get_property(project_dir PROJECT_DIR)
  get_filename_component(dev_ca "${CONFIG_SG_DEV_EXTRA_CA}" ABSOLUTE BASE_DIR "${project_dir}")
  configure_file("${dev_ca}" "${CMAKE_BINARY_DIR}/sg_dev_ca.pem" COPYONLY)
  list(APPEND embed "${CMAKE_BINARY_DIR}/sg_dev_ca.pem")
endif()

idf_component_register(
  SRCS "storage.c" "net.c" "hub_client.c" "setup_ap.c" "face_layout.c" "wifi_pair.c" "wifi_list.c" "wifi_seek.c"
       "known_networks.c"
  INCLUDE_DIRS "."
  REQUIRES sg_core
  PRIV_REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_http_server esp-tls mbedtls esp_timer lwip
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
