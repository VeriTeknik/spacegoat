/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "tone_alsa.h"

#include <alsa/asoundlib.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>

#include "sg/core.h"

#define RATE 44100

typedef struct { unsigned hz, ms, gap_ms; } note;

/* The same notes as the first board. */
static const note ready[] = {{880, 120, 0}};
static const note paired[] = {{1175, 110, 20}, {1568, 180, 0}};
static const note error_[] = {{220, 250, 0}};
static const note critical[] = {{988, 160, 80}, {988, 160, 80}, {988, 160, 0}};
static const note recovered[] = {{784, 120, 20}, {1047, 200, 0}};
static const note reminder[] = {{988, 120, 0}};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static unsigned waiting; /* bits not yet played */
static char device[64] = "default";
static int started;

static void play(snd_pcm_t *pcm, const note *notes, size_t count) {
  static int16_t samples[RATE / 2];
  size_t i;
  for (i = 0; i < count; i++) {
    size_t n = (size_t)RATE * notes[i].ms / 1000u, gap = (size_t)RATE * notes[i].gap_ms / 1000u, k, fade = RATE / 200;
    if (n > sizeof samples / sizeof samples[0]) n = sizeof samples / sizeof samples[0];
    for (k = 0; k < n; k++) {
      double level = 0.35;
      /* A short ramp at both ends: a tone that starts at full level clicks. */
      if (k < fade) level *= (double)k / (double)fade;
      if (n - k < fade) level *= (double)(n - k) / (double)fade;
      samples[k] = (int16_t)(32767.0 * level * sin(2.0 * M_PI * (double)notes[i].hz * (double)k / (double)RATE));
    }
    if (snd_pcm_writei(pcm, samples, n) < 0) snd_pcm_prepare(pcm);
    if (gap) {
      memset(samples, 0, gap * sizeof samples[0]);
      if (snd_pcm_writei(pcm, samples, gap) < 0) snd_pcm_prepare(pcm);
    }
  }
}

static void *sound(void *arg) {
  (void)arg;
  for (;;) {
    unsigned bits;
    snd_pcm_t *pcm = NULL;
    pthread_mutex_lock(&lock);
    while (!waiting) pthread_cond_wait(&wake, &lock);
    bits = waiting;
    waiting = 0;
    pthread_mutex_unlock(&lock);
    /* Opened for each sound and closed after it: the output is not held while the device is quiet. */
    if (snd_pcm_open(&pcm, device, SND_PCM_STREAM_PLAYBACK, 0) < 0) continue;
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED, 1, RATE, 1, 200000) < 0) {
      snd_pcm_close(pcm);
      continue;
    }
    if (bits & SG_FLOW_TONE_ERROR) play(pcm, error_, sizeof error_ / sizeof error_[0]);
    if (bits & SG_FLOW_TONE_READY) play(pcm, ready, sizeof ready / sizeof ready[0]);
    if (bits & SG_FLOW_TONE_PAIRED) play(pcm, paired, sizeof paired / sizeof paired[0]);
    if (bits & SG_FLOW_TONE_CRITICAL) play(pcm, critical, sizeof critical / sizeof critical[0]);
    if (bits & SG_FLOW_TONE_RECOVERED) play(pcm, recovered, sizeof recovered / sizeof recovered[0]);
    if (bits & SG_FLOW_TONE_REMINDER) play(pcm, reminder, sizeof reminder / sizeof reminder[0]);
    snd_pcm_drain(pcm);
    snd_pcm_close(pcm);
  }
  return NULL;
}

void sg_tone_device(const char *name) {
  size_t i, len = name ? strlen(name) : 0;
  if (!len || len >= sizeof device) return;
  /* Letters, digits and the punctuation of a device name; nothing that could name a file or a program. */
  for (i = 0; i < len; i++) {
    char c = name[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':' || c == '=' || c == ',' || c == '_' || c == '-')) return;
  }
  memcpy(device, name, len + 1);
}

void sg_tone_play(unsigned tones) {
  pthread_mutex_lock(&lock);
  if (!started) {
    pthread_t thread;
    started = pthread_create(&thread, NULL, sound, NULL) == 0;
    if (started) pthread_detach(thread);
  }
  waiting |= tones;
  pthread_cond_signal(&wake);
  pthread_mutex_unlock(&lock);
}
