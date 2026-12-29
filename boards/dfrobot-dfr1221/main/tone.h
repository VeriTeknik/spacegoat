/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The tones of spec/device.md section 7.6 on the board's I2S amplifier (BCLK 18, WS 16, DIN 17; enable on GPIO48), the
 * same notes, lengths and gaps as the CoreS3 board's sg_ui_tone (boards/m5stack-cores3/main/ui.cpp). They are played
 * on a task of their own: the loop hands them over and goes on turning.
 */
#ifndef SG_TONE_H
#define SG_TONE_H

#include "sg/core.h"

/* Brings up the amplifier and its task. On a failure the log says why and every later sg_tone_play is nothing: the
 * device works without sound. Logs the internal memory the I2S driver took. */
void sg_tone_init(void);
/* The loudness in force (sg_flow_sound, spec/device.md 7.8), given by the loop every turn; normal until then. Low,
 * normal and high scale every note still to play, the one playing included. SG_LOUDNESS_OFF is no sound at all: the
 * sets waiting are dropped and the one playing stops at once (what the DMA buffers hold, at most 45 ms, still goes
 * out); none is played later. */
void sg_tone_loudness(sg_loudness loudness);
/* Plays the SG_FLOW_TONE_* bits in `tones`, in the order of their bits, after whatever is playing, at the loudness in
 * force; nothing while it is off. 0 is nothing. Never blocks: when four sets already wait, this one is dropped and
 * the log says so. */
void sg_tone_play(unsigned tones);
#endif
