/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of when storage.c erases the NVS partition, against a stand-in NVS that counts every call.
 * Built twice: as a release build erases (no option), and with SG_DEV_KEEP_NVS, which must never erase.
 *   cc -Wall -Wextra -Werror -I tests/stubs -I . tests/storage_keep_nvs_test.c storage.c -o /tmp/skt && /tmp/skt
 *   cc -Wall -Wextra -Werror -DCONFIG_SG_DEV_KEEP_NVS=1 -I tests/stubs -I . tests/storage_keep_nvs_test.c storage.c -o /tmp/skt && /tmp/skt
 * (from boards/esp-common/sg_esp)
 */
#include <stdio.h>
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "storage.h"

static int failures;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) {                                                          \
      fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #c);       \
      failures++;                                                        \
    }                                                                    \
  } while (0)

/* What the stand-in NVS was asked to do, and what its first nvs_flash_init() answers. */
static struct {
  int init, deinit, erase, open, erase_key, commit, close;
  esp_err_t first_init;
  char erased[16][16]; /* the keys erased, in order */
} calls;

static void reset_calls(esp_err_t first_init) {
  memset(&calls, 0, sizeof calls);
  calls.first_init = first_init;
}

#if defined(CONFIG_SG_DEV_KEEP_NVS)
static int flash_touched(void) {
  return calls.init + calls.deinit + calls.erase + calls.open + calls.erase_key + calls.commit + calls.close;
}
#endif

esp_err_t nvs_flash_init(void) { return calls.init++ == 0 ? calls.first_init : ESP_OK; }
esp_err_t nvs_flash_deinit(void) { calls.deinit++; return ESP_OK; }
esp_err_t nvs_flash_erase(void) { calls.erase++; return ESP_OK; }
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out) {
  (void)name; (void)mode;
  calls.open++;
  *out = 1;
  return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len) {
  (void)h; (void)key; (void)out; (void)len;
  return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t len) {
  (void)h; (void)key; (void)value; (void)len;
  return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) {
  (void)h;
  if (calls.erase_key < 16) snprintf(calls.erased[calls.erase_key], sizeof calls.erased[0], "%s", key);
  calls.erase_key++;
  return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; calls.commit++; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; calls.close++; }

int main(void) {
  const esp_err_t unreadable[] = {ESP_ERR_NVS_NO_FREE_PAGES, ESP_ERR_NVS_NEW_VERSION_FOUND};
  size_t i;

  /* A readable partition opens the same way in both builds, and nothing is erased. */
  reset_calls(ESP_OK);
  CHECK(sg_store_init() == ESP_OK);
  CHECK(calls.init == 1 && calls.erase == 0);

  /* Any other failure is passed on as it is, never taken for a reason to erase. */
  reset_calls(ESP_FAIL);
  CHECK(sg_store_init() == ESP_FAIL);
  CHECK(calls.init == 1 && calls.erase == 0);

  for (i = 0; i < sizeof unreadable / sizeof unreadable[0]; i++) {
    reset_calls(unreadable[i]);
#if defined(CONFIG_SG_DEV_KEEP_NVS)
    /* A partition this firmware cannot read is left as it is, and the caller is told so. */
    CHECK(sg_store_init() == ESP_ERR_INVALID_STATE);
    CHECK(calls.init == 1 && calls.erase == 0 && calls.deinit == 0);
#else
    /* A release build starts empty: it erases and opens again. */
    CHECK(sg_store_init() == ESP_OK);
    CHECK(calls.init == 2 && calls.erase == 1);
#endif
  }

  reset_calls(ESP_OK);
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  /* Reset refuses before it reaches the flash: not even the key is erased. */
  CHECK(sg_store_wipe() == ESP_ERR_NOT_ALLOWED);
  CHECK(flash_touched() == 0);
#else
  /* Reset erases the key on its own first, then the whole partition, and opens it again. */
  CHECK(sg_store_wipe() == ESP_OK);
  CHECK(calls.erase_key == 1 && calls.deinit == 1 && calls.erase == 1 && calls.init == 1);
#endif

  /* A device that starts without a key forgets its last owner: the saved networks first (every form), then the
   * pairing values. With SG_DEV_KEEP_NVS the network stays, and the partition is never erased. */
  reset_calls(ESP_OK);
  CHECK(sg_store_forget_owner() == ESP_OK);
  CHECK(calls.erase == 0 && calls.deinit == 0);
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  CHECK(calls.erase_key == 3);
  CHECK(strcmp(calls.erased[0], "confirmed") == 0 && strcmp(calls.erased[1], "device_id") == 0 && strcmp(calls.erased[2], "code") == 0);
#else
  CHECK(calls.erase_key == 7);
  CHECK(strcmp(calls.erased[0], "wifi_known") == 0 && strcmp(calls.erased[1], "wifi") == 0);
  CHECK(strcmp(calls.erased[2], "ssid") == 0 && strcmp(calls.erased[3], "wifi_pass") == 0);
  CHECK(strcmp(calls.erased[4], "confirmed") == 0 && strcmp(calls.erased[5], "device_id") == 0 && strcmp(calls.erased[6], "code") == 0);
#endif

  if (failures) {
    fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  printf("storage, SG_DEV_KEEP_NVS: never erases; all checks passed\n");
#else
  printf("storage, release: erases an unreadable partition and on reset; all checks passed\n");
#endif
  return 0;
}
