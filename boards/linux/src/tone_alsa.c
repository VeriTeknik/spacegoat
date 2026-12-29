/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "tone_alsa.h"

#include <alsa/asoundlib.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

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
#define TONES 6
static uint64_t asked_ms[TONES]; /* when each of them was asked for */
/* The loudness in force now (spec/device.md 7.8), as the loop last said it. The sound thread reads it before every
 * note and every write: a sound still waiting or playing when sound turns off is dropped, and one whose loudness
 * changes plays its next notes at the new one. */
static sg_loudness loudness_now = SG_LOUDNESS_NORMAL;

/* The level of the samples for a loudness (spec/device.md 7.8). `normal` is the sound this board always made; `low`
 * a third of it and `high` twice it, as the other boards do, and still below full scale. */
#define LEVEL_LOW 0.12
#define LEVEL_NORMAL 0.35
#define LEVEL_HIGH 0.70
#define STALE_MS 5000u /* a sound that could not be made in time is not made later: a "critical" minutes late is a lie */

/* A clock that does not jump when the wall clock is set, and that goes on while the machine is suspended: a sound
 * asked for before a suspend is minutes old after it, and is not made. */
static uint64_t mono_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_BOOTTIME, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
static char device[64] = "default";
static int started;

/* All of `n` frames, from where the last write stopped. Before each write the sound's time is looked at: a device
 * that stalled is not given the rest of a sound whose five seconds are over. -1, and the rest is not made. */
/* The level of the samples now; 0 while sound is off. */
static double level_now(void) {
  sg_loudness l;
  pthread_mutex_lock(&lock);
  l = loudness_now;
  pthread_mutex_unlock(&lock);
  switch (l) {
    case SG_LOUDNESS_OFF: return 0;
    case SG_LOUDNESS_LOW: return LEVEL_LOW;
    case SG_LOUDNESS_HIGH: return LEVEL_HIGH;
    case SG_LOUDNESS_NORMAL:
    default: return LEVEL_NORMAL;
  }
}

/* Frames per write: a hundredth of a second, so that sound turning off stops a note within about that. */
#define WRITE_FRAMES (RATE / 100)

static int write_all(snd_pcm_t *pcm, const int16_t *s, size_t n, uint64_t until) {
  while (n) {
    snd_pcm_sframes_t w;
    if (mono_ms() >= until || level_now() == 0) return -1;
    w = snd_pcm_writei(pcm, s, n < WRITE_FRAMES ? n : WRITE_FRAMES);
    if (w < 0) {
      if (snd_pcm_recover(pcm, (int)w, 1) < 0) return -1;
      continue;
    }
    s += w;
    n -= (size_t)w;
  }
  return 0;
}

/* The notes of one sound, each before `until`: a note that cannot start in time is not played, nor is what follows.
 * Each note at the loudness in force when it starts; none once sound is off. -1: the rest of the sound is not made. */
static int play(snd_pcm_t *pcm, const note *notes, size_t count, uint64_t until) {
  static int16_t samples[RATE / 2];
  size_t i;
  for (i = 0; i < count; i++) {
    size_t n = (size_t)RATE * notes[i].ms / 1000u, gap = (size_t)RATE * notes[i].gap_ms / 1000u, k, fade = RATE / 200;
    if (n > sizeof samples / sizeof samples[0]) n = sizeof samples / sizeof samples[0];
    if (gap > sizeof samples / sizeof samples[0]) gap = sizeof samples / sizeof samples[0];
    const double loudness = level_now();
    if (loudness == 0) return -1;
    for (k = 0; k < n; k++) {
      double level = loudness;
      /* A short ramp at both ends: a tone that starts at full level clicks. */
      if (k < fade) level *= (double)k / (double)fade;
      if (n - k < fade) level *= (double)(n - k) / (double)fade;
      samples[k] = (int16_t)(32767.0 * level * sin(2.0 * M_PI * (double)notes[i].hz * (double)k / (double)RATE));
    }
    if (write_all(pcm, samples, n, until) != 0) return -1;
    if (gap) {
      memset(samples, 0, gap * sizeof samples[0]);
      if (write_all(pcm, samples, gap, until) != 0) return -1;
    }
  }
  return 0;
}

/* Silence written after the last note, longer than a period of the output (about 50 ms for the 200 ms asked for)
 * and than what a rate converter in front of it holds back (44.1 to 48 kHz under `plug`). */
#define TAIL_FRAMES (RATE / 10)

/* What was written is played out in steps of 5 ms, never in one blocking drain: sound turning off (or every sound's
 * time running out) drops what is left at the next step. Without a drain, a converter in the output's path would keep
 * the last milliseconds of the sound when the buffer reads empty and the output is dropped; so 100 ms of silence goes
 * after the sound first, and only silence is cut. That is the same on every plugin chain, where a drain polled
 * without blocking is not. Off is looked at first: a short sound that never reached the output's start threshold is
 * dropped unstarted, not started while sound is off. */
static void play_out(snd_pcm_t *pcm, uint64_t last) {
  static const int16_t silence[TAIL_FRAMES];
  const struct timespec step = {0, 5000000};
  if (level_now() != 0 && write_all(pcm, silence, TAIL_FRAMES, last) == 0 && level_now() != 0) {
    if (snd_pcm_state(pcm) == SND_PCM_STATE_PREPARED) snd_pcm_start(pcm);
    for (;;) {
      snd_pcm_sframes_t queued = 0;
      if (level_now() == 0 || mono_ms() >= last) break;
      if (snd_pcm_state(pcm) != SND_PCM_STATE_RUNNING) break;
      if (snd_pcm_delay(pcm, &queued) < 0 || queued <= 0) break;
      nanosleep(&step, NULL);
    }
  }
  snd_pcm_drop(pcm);
}

static void *sound(void *arg) {
  (void)arg;
  for (;;) {
    unsigned bits, b;
    uint64_t until[TONES], last = 0;
    snd_pcm_t *pcm = NULL;
    pthread_mutex_lock(&lock);
    while (!waiting) pthread_cond_wait(&wake, &lock);
    bits = waiting;
    waiting = 0;
    {
      /* Each sound by its own age: an old one that waited does not take a fresh one down with it. */
      uint64_t now = mono_ms();
      for (b = 0; b < TONES; b++) {
        until[b] = asked_ms[b] + STALE_MS;
        if ((bits & (1u << b)) && now >= until[b]) bits &= ~(1u << b);
        if ((bits & (1u << b)) && until[b] > last) last = until[b];
      }
    }
    pthread_mutex_unlock(&lock);
    if (!bits) continue;
    /* Opened for each sound and closed after it: the output is not held while the device is quiet. An output that is
     * busy is not waited for; once it is had, it is written to as it takes the samples, a hundredth of a second at a
     * time, and each note looks at its sound's time and the loudness first. */
    if (snd_pcm_open(&pcm, device, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) continue;
    snd_pcm_nonblock(pcm, 0);
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED, 1, RATE, 1, 200000) < 0) {
      snd_pcm_close(pcm);
      continue;
    }
    {
      /* In the order the first board plays them. */
      static const struct { unsigned bit; const note *notes; size_t count; } order[] = {
        {SG_FLOW_TONE_ERROR, error_, sizeof error_ / sizeof error_[0]},
        {SG_FLOW_TONE_READY, ready, sizeof ready / sizeof ready[0]},
        {SG_FLOW_TONE_PAIRED, paired, sizeof paired / sizeof paired[0]},
        {SG_FLOW_TONE_CRITICAL, critical, sizeof critical / sizeof critical[0]},
        {SG_FLOW_TONE_RECOVERED, recovered, sizeof recovered / sizeof recovered[0]},
        {SG_FLOW_TONE_REMINDER, reminder, sizeof reminder / sizeof reminder[0]},
      };
      size_t k;
      for (k = 0; k < sizeof order / sizeof order[0]; k++) {
        for (b = 0; b < TONES && order[k].bit != (1u << b); b++) {
        }
        /* Sound turned off while this one played: what is left of it, and every sound after it, is not made. */
        if (b < TONES && (bits & order[k].bit) && play(pcm, order[k].notes, order[k].count, until[b]) != 0 &&
            level_now() == 0)
          break;
      }
    }
    play_out(pcm, last);
    snd_pcm_close(pcm);
  }
  return NULL;
}

void sg_tone_device(const char *name) {
  size_t i, len = name ? strlen(name) : 0;
  /* Whatever was named before, what is said here is the default output unless a good name is given now. */
  memcpy(device, "default", sizeof "default");
  if (!len) return;
  if (len >= sizeof device) {
    fprintf(stderr, "sg: the sound device name is too long; the default output is used\n");
    return;
  }
  /* Letters, digits and the punctuation of a device name; nothing that could name a file or a program. */
  for (i = 0; i < len; i++) {
    char c = name[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':' || c == '=' || c == ',' || c == '_' || c == '-' || c == '.')) {
      fprintf(stderr, "sg: the sound device name has a character a device name does not have; the default output is used\n");
      return;
    }
  }
  memcpy(device, name, len + 1);
}

void sg_tone_loudness(sg_loudness loudness) {
  pthread_mutex_lock(&lock);
  loudness_now = loudness;
  /* Sound is off: what waits is not made, now or later; what plays stops at its next write. */
  if (loudness == SG_LOUDNESS_OFF) waiting = 0;
  pthread_mutex_unlock(&lock);
}

void sg_tone_play(unsigned tones, sg_loudness loudness) {
  sg_tone_loudness(loudness);
  if (loudness == SG_LOUDNESS_OFF || !tones) return;
  pthread_mutex_lock(&lock);
  if (!started) {
    pthread_t thread;
    started = pthread_create(&thread, NULL, sound, NULL) == 0;
    if (started) pthread_detach(thread);
  }
  {
    uint64_t now = mono_ms();
    unsigned b;
    for (b = 0; b < TONES; b++) {
      if (!(tones & (1u << b))) continue;
      if (!(waiting & (1u << b))) asked_ms[b] = now;
    }
  }
  waiting |= tones;
  pthread_cond_signal(&wake);
  pthread_mutex_unlock(&lock);
}
