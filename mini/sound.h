// SPDX-License-Identifier: GPL-2.0-only
#ifndef MINI_SOUND_H
#define MINI_SOUND_H

#include <stdbool.h>

/* Short interface tones over the OSS device (/dev/dsp). Every call is a
 * no-op when the machine has no sound card, and writes never block the
 * panel: a busy device drops the tone instead of stalling the frame. */
void sound_beep(int hertz, int millis);
void sound_click(void);
void sound_error(void);
void sound_bell(void);
void sound_ready(void);

void sound_set_volume(int percent);
int sound_volume(void);
void sound_set_muted(bool muted);
bool sound_muted(void);

#endif
