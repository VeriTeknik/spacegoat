/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for ESP-IDF's esp_wifi.h: only what setup_ap.c uses. The test defines the functions. */
#ifndef SG_TEST_ESP_WIFI_H
#define SG_TEST_ESP_WIFI_H
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#define ESP_ERR_WIFI_STATE 0x3006
typedef enum { WIFI_MODE_NULL, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA } wifi_mode_t;
typedef enum { WIFI_IF_STA, WIFI_IF_AP } wifi_interface_t;
typedef enum { WIFI_AUTH_OPEN, WIFI_AUTH_WPA2_PSK = 3 } wifi_auth_mode_t;
typedef enum { WIFI_CIPHER_TYPE_CCMP = 4 } wifi_cipher_type_t;
typedef struct { uint8_t ssid[33]; } wifi_ap_record_t;
typedef union {
  struct {
    uint8_t ssid[32], password[64], ssid_len, channel, max_connection;
    wifi_auth_mode_t authmode;
    wifi_cipher_type_t pairwise_cipher;
  } ap;
} wifi_config_t;
esp_err_t esp_wifi_set_mode(wifi_mode_t mode);
esp_err_t esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *conf);
esp_err_t esp_wifi_scan_start(const void *config, bool block);
esp_err_t esp_wifi_scan_get_ap_records(uint16_t *number, wifi_ap_record_t *records);
esp_err_t esp_wifi_disconnect(void);
#endif
