/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "panel.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st77916.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel_init_table.h"

/* The board's wiring (DFRobot DFR1221, measured on a device: boards/dfrobot-dfr1221/README.md). */
#define PIN_SCLK 9
#define PIN_D0 11
#define PIN_D1 12
#define PIN_D2 13
#define PIN_D3 14
#define PIN_CS 10
#define PIN_RESET 47
#define PIN_BACKLIGHT 15 /* active high */
#define PANEL_HOST SPI2_HOST

#define LINES 36
#define BUF_PX (SG_PANEL_SIDE * LINES)
#define BUF_BYTES (BUF_PX * 2)

#define BACKLIGHT_TIMER LEDC_TIMER_0
#define BACKLIGHT_CHANNEL LEDC_CHANNEL_0
#define BACKLIGHT_HZ 20000

static esp_lcd_panel_handle_t panel;
static uint8_t backlight_level;
static bool lit; /* the first frame has been sent: the backlight follows sg_panel_backlight from then on */
/* Buffers handed to the panel, and buffers it has taken: equal when nothing is on its way. */
static volatile uint32_t queued_count, sent_count;

static void backlight_set(uint8_t level) {
  ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, BACKLIGHT_CHANNEL, level));
  ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, BACKLIGHT_CHANNEL));
}

void sg_panel_backlight(uint8_t level) {
  backlight_level = level;
  if (lit) backlight_set(level);
}

/* The panel has taken a buffer: LVGL may draw into it again. Called from the SPI driver's interrupt. */
static bool sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx) {
  (void)io;
  (void)event;
  sent_count = sent_count + 1u;
  lv_display_flush_ready((lv_display_t *)ctx);
  return false;
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  /* LVGL draws RGB565 low byte first; the panel takes the high byte first. */
  lv_draw_rgb565_swap(px, lv_area_get_size(area));
  /* Queued, not sent: sent() tells LVGL when the buffer is free again. */
  queued_count = queued_count + 1u;
  ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px));
  if (!lit && lv_display_flush_is_last(disp)) {
    /* The whole first frame is queued: the light comes on with it, never on what the panel held before. */
    lit = true;
    backlight_set(backlight_level);
  }
}

static void backlight_start(void) {
  const ledc_timer_config_t timer = {
      .speed_mode = LEDC_LOW_SPEED_MODE,
      .duty_resolution = LEDC_TIMER_8_BIT,
      .timer_num = BACKLIGHT_TIMER,
      .freq_hz = BACKLIGHT_HZ,
      .clk_cfg = LEDC_AUTO_CLK,
  };
  const ledc_channel_config_t channel = {
      .gpio_num = PIN_BACKLIGHT,
      .speed_mode = LEDC_LOW_SPEED_MODE,
      .channel = BACKLIGHT_CHANNEL,
      .timer_sel = BACKLIGHT_TIMER,
      .duty = 0,
  };
  ESP_ERROR_CHECK(ledc_timer_config(&timer));
  ESP_ERROR_CHECK(ledc_channel_config(&channel));
}

lv_display_t *sg_panel_start(void) {
  backlight_start();

  lv_display_t *disp = lv_display_create(SG_PANEL_SIDE, SG_PANEL_SIDE);
  ESP_ERROR_CHECK(disp ? ESP_OK : ESP_ERR_NO_MEM);

  /* QSPI at 40 MHz with 32-bit commands, as the driver's QSPI macros set it. The largest transfer is one buffer. */
  const spi_bus_config_t bus = ST77916_PANEL_BUS_QSPI_CONFIG(PIN_SCLK, PIN_D0, PIN_D1, PIN_D2, PIN_D3, BUF_BYTES);
  ESP_ERROR_CHECK(spi_bus_initialize(PANEL_HOST, &bus, SPI_DMA_CH_AUTO));
  esp_lcd_panel_io_handle_t io;
  const esp_lcd_panel_io_spi_config_t io_config = ST77916_PANEL_IO_QSPI_CONFIG(PIN_CS, sent, disp);
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)PANEL_HOST, &io_config, &io));

  const st77916_vendor_config_t vendor = {
      .init_cmds = sg_panel_init_cmds,
      .init_cmds_size = sizeof sg_panel_init_cmds / sizeof sg_panel_init_cmds[0],
      .flags = {.use_qspi_interface = 1},
  };
  /* RGB order with the table's own settings: MADCTL 0. */
  const esp_lcd_panel_dev_config_t dev = {
      .reset_gpio_num = PIN_RESET,
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
      .bits_per_pixel = 16,
      .vendor_config = (void *)&vendor,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_st77916(io, &dev, &panel));
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

  /* Two buffers, so that LVGL draws the next band while the panel takes this one. Internal memory: the SPI DMA
   * reads it directly. A full frame in PSRAM is not needed for partial drawing. */
  void *buf1 = heap_caps_malloc(BUF_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  void *buf2 = heap_caps_malloc(BUF_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  ESP_ERROR_CHECK(buf1 && buf2 ? ESP_OK : ESP_ERR_NO_MEM);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(disp, buf1, buf2, BUF_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp, flush);
  return disp;
}

bool sg_panel_wait_sent(void) {
  const int64_t until_us = esp_timer_get_time() + 100000;
  while (sent_count != queued_count && esp_timer_get_time() < until_us) vTaskDelay(1);
  return sent_count == queued_count;
}
