/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "storage.h"

#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#define NAMESPACE "sg"

static const char *const names[] = {"seed", "device_id", "code", "ssid", "wifi_pass", "setup_pass", "lang"};

esp_err_t sg_store_init(void) {
  /* With CONFIG_SG_SECURE_STORAGE the same call opens the partition encrypted (CONFIG_NVS_ENCRYPTION and the HMAC
   * key protection scheme are selected by that option in sdkconfig). */
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    /* A partition this firmware cannot read (other layout, or plain data under an encrypted build): start empty.
     * The device is then a new device with a new key. */
    err = nvs_flash_erase();
    if (err == ESP_OK) err = nvs_flash_init();
  }
  return err;
}

bool sg_store_is_secure(void) {
#ifdef CONFIG_SG_SECURE_STORAGE
  return true;
#else
  return false;
#endif
}

int sg_store_get(sg_store_key key, void *out, size_t cap) {
  nvs_handle_t h;
  size_t len = cap;
  int result = -1;
  if (cap == 0 || nvs_open(NAMESPACE, NVS_READONLY, &h) != ESP_OK) return -1;
  if (nvs_get_blob(h, names[key], out, &len) == ESP_OK && len < cap) {
    ((uint8_t *)out)[len] = 0;
    result = (int)len;
  } else {
    memset(out, 0, cap);
  }
  nvs_close(h);
  return result;
}

esp_err_t sg_store_set(sg_store_key key, const void *value, size_t len) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
  if (err != ESP_OK) return err;
  err = nvs_set_blob(h, names[key], value, len);
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  return err;
}

esp_err_t sg_store_erase(sg_store_key key) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
  if (err != ESP_OK) return err;
  err = nvs_erase_key(h, names[key]);
  if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  return err;
}

esp_err_t sg_store_wipe(void) {
  /* The whole partition, not only the namespace: an erased key leaves its old bytes in the page until the page is
   * recycled, and a reset must leave nothing to read. */
  esp_err_t err = nvs_flash_deinit();
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_INITIALIZED) return err;
  err = nvs_flash_erase();
  if (err != ESP_OK) return err;
  return nvs_flash_init();
}
