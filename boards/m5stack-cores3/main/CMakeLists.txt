# SPDX-License-Identifier: AGPL-3.0-or-later
# The platform layer (storage, network, HTTPS client, setup network) is the shared sg_esp component
# (boards/esp-common/sg_esp); this directory keeps the board's loop and its screen.
idf_component_register(
  SRCS "app_main.c" "sg_glyph.c" "../../common/sg_strings.c" "../../common/sg_status_view.c" "ui.cpp" "third_party/u8g2_fonts/sg_fonts.c"
  INCLUDE_DIRS "." "../../common"
  PRIV_REQUIRES sg_core sg_esp nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_http_server esp-tls mbedtls esp_timer lwip)
