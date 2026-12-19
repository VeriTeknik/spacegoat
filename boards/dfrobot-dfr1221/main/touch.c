/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "touch.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The board's wiring (boards/dfrobot-dfr1221/README.md). The interrupt line (41) is not used: the loop polls. */
#define PIN_SDA 7
#define PIN_SCL 8
#define PIN_RESET 40
#define ADDRESS 0x15
#define BUS_HZ 100000
#define TIMEOUT_MS 20
#define SIDE 360

/* The first of the registers read together: the number of fingers, then X and Y, 12 bits each. */
#define REG_FINGERS 0x02
/* DisAutoSleep: 0 (after a reset) lets the controller sleep by itself when nothing touches it; non-zero keeps it
 * answering (spec/device.md 8.5, sg_touch_keeper in sleep_rule.h). */
#define REG_DIS_AUTO_SLEEP 0xFE

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t dev;

/* What a start that failed, or the one before a new start, left open. */
static void touch_close(void) {
  if (dev) {
    (void)i2c_master_bus_rm_device(dev);
    dev = NULL;
  }
  if (bus) {
    (void)i2c_del_master_bus(bus);
    bus = NULL;
  }
}

#if CONFIG_SG_DEV_INPUT_TRACE
static unsigned trace_bus_errors, trace_outside;
static esp_err_t trace_last_bus_error = ESP_OK, trace_last = ESP_OK;
#define TOUCH_FAILED(err) (trace_last = (err), (err) == ESP_ERR_INVALID_SIZE ? (void)trace_outside++ : (void)(trace_bus_errors++, trace_last_bus_error = (err)))

void sg_touch_trace_take(unsigned *bus_errors, esp_err_t *last_bus_error, unsigned *outside) {
  *bus_errors = trace_bus_errors;
  *last_bus_error = trace_last_bus_error;
  *outside = trace_outside;
  trace_bus_errors = trace_outside = 0;
}

esp_err_t sg_touch_trace_last(void) { return trace_last; }
#else
#define TOUCH_FAILED(err) ((void)0)
#endif

esp_err_t sg_touch_start(void) {
  const gpio_config_t reset = {.pin_bit_mask = 1ULL << PIN_RESET, .mode = GPIO_MODE_OUTPUT};
  esp_err_t err;
  /* Tried again after a failure (sg_touch_starter): whatever the last try opened is closed first. */
  touch_close();
  err = gpio_config(&reset);
  if (err != ESP_OK) return err;
  gpio_set_level(PIN_RESET, 0);
  vTaskDelay(pdMS_TO_TICKS(10));
  gpio_set_level(PIN_RESET, 1);
  vTaskDelay(pdMS_TO_TICKS(50));

  const i2c_master_bus_config_t bus_config = {
      .i2c_port = I2C_NUM_0,
      .sda_io_num = PIN_SDA,
      .scl_io_num = PIN_SCL,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = true,
  };
  err = i2c_new_master_bus(&bus_config, &bus);
  if (err != ESP_OK) {
    bus = NULL;
    return err;
  }
  const i2c_device_config_t dev_config = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = ADDRESS,
      .scl_speed_hz = BUS_HZ,
  };
  err = i2c_master_bus_add_device(bus, &dev_config, &dev);
  if (err != ESP_OK) {
    dev = NULL;
    touch_close();
    return err;
  }
  /* While the screen is dark the controller sleeps when nothing touches it and does not answer then; the driver would
   * log every such poll as an error. The caller sees each failed reading in the return value. */
  esp_log_level_set("i2c.master", ESP_LOG_NONE);
  return ESP_OK;
}

bool sg_touch_read(bool *down, int32_t *x, int32_t *y) {
  const uint8_t reg = REG_FINGERS;
  uint8_t b[5];
  int32_t px, py;
  esp_err_t err = dev ? i2c_master_transmit_receive(dev, &reg, 1, b, sizeof b, TIMEOUT_MS) : ESP_ERR_INVALID_STATE;
  if (err != ESP_OK) {
    TOUCH_FAILED(err);
    return false;
  }
  if ((b[0] & 0x0F) == 0) {
    *down = false;
    return true;
  }
  px = ((b[1] & 0x0F) << 8) | b[2];
  py = ((b[3] & 0x0F) << 8) | b[4];
  if (px >= SIDE || py >= SIDE) {
    TOUCH_FAILED(ESP_ERR_INVALID_SIZE);
    return false;
  }
  *down = true;
  *x = px;
  *y = py;
  return true;
}

esp_err_t sg_touch_set_awake(bool awake) {
  const uint8_t write[2] = {REG_DIS_AUTO_SLEEP, awake ? 0x01 : 0x00};
  const uint8_t reg = REG_DIS_AUTO_SLEEP;
  uint8_t back = 0;
  esp_err_t err;
  if (!dev) return ESP_ERR_INVALID_STATE;
  err = i2c_master_transmit(dev, write, sizeof write, TIMEOUT_MS);
  if (err != ESP_OK) return err;
  err = i2c_master_transmit_receive(dev, &reg, 1, &back, 1, TIMEOUT_MS);
  if (err != ESP_OK) return err;
  return (back != 0) == awake ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}
