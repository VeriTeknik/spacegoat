/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for ESP-IDF's esp_log.h: only the macros this component uses. Every argument is taken and nothing is
 * written. */
#ifndef SG_TEST_ESP_LOG_H
#define SG_TEST_ESP_LOG_H
static inline void sg_test_log(const char *tag, const char *format, ...) {
  (void)tag;
  (void)format;
}
#define ESP_LOGE(tag, ...) sg_test_log(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) sg_test_log(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) sg_test_log(tag, __VA_ARGS__)
#endif
