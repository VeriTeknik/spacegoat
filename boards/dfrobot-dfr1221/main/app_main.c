/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* DFRobot DFR1221, first step: the panel, LVGL and the touch controller. The shared "starting" screen is drawn in round
 * mode, and every touch is written to the console as "touch x y". The hub loop comes after (sg_flow, as the CoreS3
 * board), and so do the dial, sleep and tones. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "panel.h"
#include "sdkconfig.h"
#include "sg/core.h"
#include "storage.h"
#include "touch.h"
#include "ui.h"

/* LVGL read the shared configuration (boards/common/lvgl/lv_conf.h), not a default of its own: only that one turns
 * TinyTTF on, and the screens need it. */
_Static_assert(LV_USE_TINY_TTF == 1, "LVGL is not built with boards/common/lvgl/lv_conf.h");

static const char *TAG = "sg";

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* Opens storage beside whatever else the partition holds (our own namespace) and says how it went. Returns false when
 * the device must stop: with SG_DEV_KEEP_NVS a partition that cannot be read without erasing it is left alone. */
static bool open_store(sg_lang *lang) {
  char lang_text[4];
  esp_err_t err = sg_store_init();
  if (err != ESP_OK) {
#if defined(CONFIG_SG_DEV_KEEP_NVS)
    if (err == ESP_ERR_INVALID_STATE) {
      ESP_LOGE(TAG, "storage cannot be read without erasing it, and this build keeps NVS (SG_DEV_KEEP_NVS): stopped");
      return false;
    }
#endif
    ESP_LOGE(TAG, "storage cannot be opened: %s", esp_err_to_name(err));
    return false;
  }
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  ESP_LOGI(TAG, "store opened, NVS kept (SG_DEV_KEEP_NVS): nothing is erased");
#else
  ESP_LOGI(TAG, "store opened");
#endif
  /* Read only: nothing is written to storage at this step. */
  if (sg_store_get(SG_KEY_LANG, lang_text, sizeof lang_text) > 0 && strcmp(lang_text, "en") == 0) *lang = SG_LANG_EN;
  return true;
}

void app_main(void) {
  sg_lang lang = SG_LANG_TR;
  bool down_before = false;
  int32_t x_before = -1, y_before = -1;

  lv_init();
  lv_tick_set_cb(tick_ms);
  lv_display_t *disp = sg_panel_start();
  sg_panel_backlight(CONFIG_SG_BACKLIGHT_LEVEL);
  /* The screens stand in the square inside the circle and leave the rest of the screen transparent: beneath them the
   * bottom layer is the round screen's ground, dark, or text on the glass's undefined pixels would be unreadable. */
  sg_ui_set_round(1);
  if (sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) {
    ESP_LOGE(TAG, "the screen layer cannot be made (fonts)");
    abort();
  }
  lv_obj_t *ground = lv_display_get_layer_bottom(disp);
  lv_obj_set_style_bg_color(ground, lv_color_hex(SG_UI_COLOR_BG), 0);
  lv_obj_set_style_bg_opa(ground, LV_OPA_COVER, 0);

  const bool store_ok = open_store(&lang);
  esp_err_t touch_err = sg_touch_start();
  if (touch_err != ESP_OK) ESP_LOGE(TAG, "touch controller cannot be reached: %s", esp_err_to_name(touch_err));

  sg_flow_view view;
  memset(&view, 0, sizeof view);
  view.screen = store_ok ? SG_SCREEN_STARTING : SG_SCREEN_HALT;
  view.reason = store_ok ? SG_REASON_NONE : SG_REASON_STORAGE;
  view.remaining_s = -1;
  sg_ui_frame frame;
  memset(&frame, 0, sizeof frame);
  frame.view = &view;
  frame.fingerprint = "";
  frame.lang = lang;
  /* Stored secrets are not encrypted in any build yet (sg_store_is_secure), and this one keeps NVS besides. */
  frame.dev_mode = 1;
  sg_ui_draw(&frame);
  lv_timer_handler();
  ESP_LOGI(TAG, "drawn: %s; free internal %u, PSRAM %u bytes; stack left %u bytes", store_ok ? "starting" : "stopped",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)uxTaskGetStackHighWaterMark(NULL));

  for (;;) {
    bool down;
    int32_t x, y;
    lv_timer_handler();
    /* A finger on the glass: its position, once for every place it moves to. */
    if (touch_err == ESP_OK && sg_touch_read(&down, &x, &y)) {
      if (down && (!down_before || x != x_before || y != y_before)) {
        ESP_LOGI(TAG, "touch %ld %ld", (long)x, (long)y);
        x_before = x;
        y_before = y;
      }
      down_before = down;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
