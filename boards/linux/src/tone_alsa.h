/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The device's sounds (spec/device.md, sections 7.6 and 8.4), as short tones on the default sound output. A machine
 * without one is silent; that is not a fault. */
#ifndef SG_TONE_ALSA_H
#define SG_TONE_ALSA_H
#include "sg/core.h"
/* Which output: an ALSA device name, as `aplay -L` lists them. NULL or empty: the system's default. Call before the
 * first sound. A name that is not a plain device name is ignored. */
void sg_tone_device(const char *name);
/* SG_FLOW_TONE_* bits, at a loudness of the settings (spec/device.md 7.8), which becomes the loudness in force: off
 * makes none; low, normal and high are levels of the samples (the output's own mixer is not touched). Returns at once; the sound is made on its own
 * thread. */
void sg_tone_play(unsigned tones, sg_loudness loudness);
/* The loudness in force now; the loop says it on every turn. Off drops every sound still waiting and stops one that
 * plays; another level applies to the notes still to play. */
void sg_tone_loudness(sg_loudness loudness);
#endif
