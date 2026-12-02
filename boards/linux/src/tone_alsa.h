/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The device's sounds (spec/device.md, sections 7.6 and 8.4), as short tones on the default sound output. A machine
 * without one is silent; that is not a fault. */
#ifndef SG_TONE_ALSA_H
#define SG_TONE_ALSA_H
/* SG_FLOW_TONE_* bits. Returns at once; the sound is made on its own thread. */
void sg_tone_play(unsigned tones);
#endif
