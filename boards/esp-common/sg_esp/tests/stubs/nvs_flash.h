/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for ESP-IDF's nvs_flash.h: only what storage.c uses. The test defines the functions. */
#ifndef SG_TEST_NVS_FLASH_H
#define SG_TEST_NVS_FLASH_H
#include "esp_err.h"
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_deinit(void);
esp_err_t nvs_flash_erase(void);
#endif
