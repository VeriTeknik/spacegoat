/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "storage.h"

#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#define NAMESPACE "sg"

static const char *const names[] = {"seed", "device_id", "code", "ssid", "wifi_pass", "lang", "confirmed", "wifi", "wifi_known"};

/* The project option promises encryption with the key held by the HMAC peripheral; ESP-IDF's options are what
 * provide it. The other key protection scheme keeps the keys in a flash partition that is plain text without flash
 * encryption, so it is refused here rather than taken for the same thing. */
#if defined(CONFIG_SG_SECURE_STORAGE) && (!defined(CONFIG_NVS_ENCRYPTION) || !defined(CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC))
#error "CONFIG_SG_SECURE_STORAGE needs CONFIG_NVS_ENCRYPTION=y and CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y; see the board README"
#endif

esp_err_t sg_store_init(void) {
  /* With CONFIG_NVS_ENCRYPTION the same call opens the partition encrypted. */
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
#if defined(CONFIG_SG_DEV_KEEP_NVS)
    /* A development build that keeps NVS leaves a partition it cannot read as it is: the key and the pairing in it
     * are worth more than a start, and the caller stops on a storage fault. */
    return ESP_ERR_INVALID_STATE;
#else
    /* A partition this firmware cannot read (other layout, or plain data under an encrypted build): start empty.
     * The device is then a new device with a new key. */
    err = nvs_flash_erase();
    if (err == ESP_OK) err = nvs_flash_init();
#endif
  }
  return err;
}

bool sg_store_is_secure(void) {
  /* Never true yet, whatever the build options say. With them, nvs_flash_init() should open the partition under the
   * HMAC-derived keys, but that has not been seen on a board: until it has, the banner stays, because a banner that
   * goes away on a promise is worse than one that stays on a fact (see the board README). */
  return false;
}

int sg_store_get(sg_store_key key, void *out, size_t cap) {
  nvs_handle_t h;
  size_t len = cap;
  int result = SG_STORE_FAULT;
  esp_err_t err;
  if (cap == 0) return SG_STORE_FAULT;
  memset(out, 0, cap);
  err = nvs_open(NAMESPACE, NVS_READONLY, &h);
  /* The namespace does not exist until the first value is written. */
  if (err == ESP_ERR_NVS_NOT_FOUND) return SG_STORE_ABSENT;
  if (err != ESP_OK) return SG_STORE_FAULT;
  err = nvs_get_blob(h, names[key], out, &len);
  if (err == ESP_OK && len < cap) {
    ((uint8_t *)out)[len] = 0;
    result = (int)len;
  } else {
    memset(out, 0, cap);
    if (err == ESP_ERR_NVS_NOT_FOUND) result = SG_STORE_ABSENT;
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
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  /* A development build that keeps NVS refuses before it reaches the flash: not even the key is erased. */
  return ESP_ERR_NOT_ALLOWED;
#else
  /* The key first, on its own: a partition erase cut short by a power cut leaves some pages as they were, and the
   * next start must not find the old key in them. With the key gone it makes a new one, and erases every pairing
   * value before it does (load_identity). A key that cannot be erased stops the wipe with nothing touched. */
  esp_err_t err = sg_store_erase(SG_KEY_SEED);
  if (err != ESP_OK) return err;
  /* Then the whole partition, not only the namespace: an erased key leaves its old bytes in the page until the page
   * is recycled, and a reset must leave nothing to read. */
  err = nvs_flash_deinit();
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_INITIALIZED) return err;
  err = nvs_flash_erase();
  if (err != ESP_OK) return err;
  return nvs_flash_init();
#endif
}

esp_err_t sg_store_forget_owner(void) {
  static const sg_store_key keys[] = {
#if !defined(CONFIG_SG_DEV_KEEP_NVS)
      SG_KEY_WIFI_KNOWN, SG_KEY_WIFI, SG_KEY_SSID, SG_KEY_WIFI_PASS,
#endif
      SG_KEY_CONFIRMED, SG_KEY_DEVICE_ID, SG_KEY_CODE};
  size_t i;
  for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
    esp_err_t err = sg_store_erase(keys[i]);
    if (err != ESP_OK) return err;
  }
  return ESP_OK;
}
