/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "tone.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "sg/core.h"

static const char *TAG = "sg_tone";

/* The board's wiring, from DFRobot's example for the DFR1221 (a MAX98357 class-D amplifier). */
#define PIN_BCLK 18
#define PIN_WS 16
#define PIN_DOUT 17 /* the amplifier's DIN */
#define PIN_ENABLE 48
/* GPIO48 is most likely the amplifier's enable, and which level turns it on is not in the board's documents: high
 * unless a development build asks for low (main/Kconfig.projbuild), until a device run has settled it. A product build
 * never names the option and gets high. */
#if defined(CONFIG_SG_DEV_AMP_ENABLE_LOW) && CONFIG_SG_DEV_AMP_ENABLE_LOW
#define ENABLE_LEVEL 0
#else
#define ENABLE_LEVEL 1
#endif

#define RATE 16000
/* `normal`: about the loudness of the CoreS3's M5.Speaker.setVolume(90) out of 255. `low` and `high` (spec/device.md
 * 7.8) a third and twice that; high stays well below full scale, so no note clips. */
#define AMPLITUDE_NORMAL (0.32f * 32767.0f)
#define AMPLITUDE_LOW (0.11f * 32767.0f)
#define AMPLITUDE_HIGH (0.64f * 32767.0f)
/* The start and end of each note are ramped, so that it does not click. */
#define RAMP_MS 4
/* Frames per write: stereo, 16 bits each. The same note goes to both slots, whichever the amplifier plays. */
#define CHUNK 256
/* The DMA buffers are internal memory: kept small, 3 x 240 frames x 4 bytes. No ISR in IRAM is asked for. */
#define DMA_DESCS 3
#define DMA_FRAMES 240
/* The task only speaks to the I2S driver and its queue, never the flash: its stack may be in PSRAM, as the worker's. */
#define TASK_STACK 4096
#define TASK_PRIORITY 3
#define QUEUE_LEN 4

static i2s_chan_handle_t tx;
static QueueHandle_t queue;
static bool ready;
static EXT_RAM_BSS_ATTR int16_t chunk[CHUNK * 2];
/* The loudness in force (sg_tone_loudness), written by the loop and read by the tone task before every chunk: a change
 * reaches what is still to play, and off stops what plays. One aligned word: the write is atomic. */
static volatile sg_loudness level = SG_LOUDNESS_NORMAL;

static float amplitude_of(sg_loudness l) {
  switch (l) {
    case SG_LOUDNESS_LOW: return AMPLITUDE_LOW;
    case SG_LOUDNESS_HIGH: return AMPLITUDE_HIGH;
    case SG_LOUDNESS_OFF: return 0.0f;
    case SG_LOUDNESS_NORMAL:
    default: return AMPLITUDE_NORMAL;
  }
}

/* `ms` milliseconds of `hz` (0: silence) at the loudness in force, chunk by chunk. 0 when sound went off: the note is
 * cut there, and what is left of its set is not played. What the DMA buffers already hold (at most 3 x 240 frames,
 * 45 ms) still goes out. */
static int note(unsigned hz, unsigned ms) {
  const unsigned total = RATE * ms / 1000u, ramp = RATE * RAMP_MS / 1000u;
  const float step = 2.0f * 3.14159265f * (float)hz / (float)RATE;
  float phase = 0;
  unsigned done = 0;
  while (done < total) {
    unsigned n = total - done < CHUNK ? total - done : CHUNK, i;
    size_t written = 0;
    const sg_loudness now = level;
    const float amplitude = amplitude_of(now);
    if (now == SG_LOUDNESS_OFF) return 0;
    for (i = 0; i < n; i++, done++) {
      int16_t v = 0;
      if (hz) {
        float gain = 1.0f;
        if (done < ramp) gain = (float)done / (float)ramp;
        else if (total - done <= ramp) gain = (float)(total - done - 1) / (float)ramp;
        v = (int16_t)(sinf(phase) * amplitude * gain);
        phase += step;
        if (phase > 2.0f * 3.14159265f) phase -= 2.0f * 3.14159265f;
      }
      chunk[2 * i] = chunk[2 * i + 1] = v;
    }
    if (i2s_channel_write(tx, chunk, n * 2 * sizeof chunk[0], &written, portMAX_DELAY) != ESP_OK) return 0;
  }
  return 1;
}

/* The CoreS3 board's sg_ui_tone, note for note: there a note starts and the next waits, so a wait longer than the note
 * is the note and then a gap. */
static int play_one(unsigned bit) {
  int i;
  switch (bit) {
    case SG_FLOW_TONE_READY: return note(880, 120);
    case SG_FLOW_TONE_PAIRED: return note(1175, 110) && note(0, 20) && note(1568, 180);
    case SG_FLOW_TONE_ERROR: return note(220, 250);
    case SG_FLOW_TONE_CRITICAL:
      for (i = 0; i < 3; i++)
        if (!note(988, 160) || !note(0, 80)) return 0;
      return 1;
    case SG_FLOW_TONE_RECOVERED: return note(784, 120) && note(0, 20) && note(1047, 200);
    case SG_FLOW_TONE_REMINDER: return note(988, 120);
    default: return 1;
  }
}

static void tone_task(void *arg) {
  /* The CoreS3 board's order (play_tones in its app_main.c). */
  static const unsigned order[] = {SG_FLOW_TONE_READY, SG_FLOW_TONE_PAIRED, SG_FLOW_TONE_CRITICAL,
                                   SG_FLOW_TONE_RECOVERED, SG_FLOW_TONE_REMINDER, SG_FLOW_TONE_ERROR};
  unsigned tones, i;
  (void)arg;
  for (;;) {
    if (xQueueReceive(queue, &tones, portMAX_DELAY) != pdTRUE) continue;
    for (i = 0; i < sizeof order / sizeof order[0]; i++) {
      if (!(tones & order[i])) continue;
      /* Two tones of one set are told apart. Sound gone off: the rest of the set is dropped, never played later. */
      if (!play_one(order[i]) || !note(0, 40)) break;
    }
    /* After the last write the driver sends zeros by itself (auto_clear): the amplifier stays quiet. */
  }
}

void sg_tone_init(void) {
  size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), after;
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  i2s_std_config_t std = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = PIN_BCLK, .ws = PIN_WS, .dout = PIN_DOUT, .din = I2S_GPIO_UNUSED,
                   .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false}},
  };
  const gpio_config_t enable = {.pin_bit_mask = 1ULL << PIN_ENABLE, .mode = GPIO_MODE_OUTPUT};
  esp_err_t err;
  chan.dma_desc_num = DMA_DESCS;
  chan.dma_frame_num = DMA_FRAMES;
  chan.auto_clear = true;
  if ((err = gpio_config(&enable)) != ESP_OK || (err = gpio_set_level(PIN_ENABLE, ENABLE_LEVEL)) != ESP_OK) {
    ESP_LOGE(TAG, "the amplifier's enable pin cannot be set: %s; no sound", esp_err_to_name(err));
    return;
  }
  if ((err = i2s_new_channel(&chan, &tx, NULL)) != ESP_OK) {
    ESP_LOGE(TAG, "no I2S channel: %s; no sound", esp_err_to_name(err));
    return;
  }
  if ((err = i2s_channel_init_std_mode(tx, &std)) != ESP_OK || (err = i2s_channel_enable(tx)) != ESP_OK) {
    ESP_LOGE(TAG, "the I2S channel cannot be started: %s; no sound", esp_err_to_name(err));
    i2s_del_channel(tx);
    tx = NULL;
    return;
  }
  queue = xQueueCreate(QUEUE_LEN, sizeof(unsigned));
  if (!queue || xTaskCreatePinnedToCoreWithCaps(tone_task, "sg_tone", TASK_STACK, NULL, TASK_PRIORITY, NULL, 1,
                                                 MALLOC_CAP_SPIRAM) != pdPASS) {
    ESP_LOGE(TAG, "no memory for the tone task; no sound");
    return;
  }
  ready = true;
  after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  ESP_LOGI(TAG, "amplifier on (GPIO%d %s); the I2S driver, its DMA buffers, the queue and the task took %u bytes "
           "of internal memory (free %u -> %u, largest block %u)",
           PIN_ENABLE, ENABLE_LEVEL ? "high" : "low", (unsigned)(before > after ? before - after : 0), (unsigned)before,
           (unsigned)after, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

void sg_tone_loudness(sg_loudness loudness) {
  level = loudness;
  /* Sound off (7.8): what waits is dropped, never played later; what plays stops at its next chunk (note). */
  if (loudness == SG_LOUDNESS_OFF && ready) xQueueReset(queue);
}

void sg_tone_play(unsigned tones) {
  if (!ready || !tones || level == SG_LOUDNESS_OFF) return;
  if (xQueueSend(queue, &tones, 0) != pdTRUE)
    ESP_LOGW(TAG, "tones 0x%x dropped: %d sets already wait", tones, QUEUE_LEN);
}
