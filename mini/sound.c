// SPDX-License-Identifier: GPL-2.0-only
/* Interface tones on the OSS PCM device. The kernel's OSS emulation
 * (/dev/dsp, /dev/mixer) keeps this to plain open/ioctl/write calls, with
 * no ALSA state to configure. Volume is applied here while rendering and
 * mirrored into the mixer control when one answers. */
#include "sound.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define AFMT_S16_LE 0x10
#define DSP_SETFMT _IOWR('P', 5, int)
#define DSP_SPEED _IOWR('P', 2, int)
#define DSP_CHANNELS _IOWR('P', 6, int)
/* SOUND_MIXER_VOLUME is device 0. */
#define MIXER_WRITE_VOLUME _IOWR('M', 0, int)
#define RATE 22050
#define STEPS 64

static int dsp = -2, mixer = -2;
static int volume = 80;
static bool muted;
static double phase;

static int device(bool mix)
{
	int *slot = mix ? &mixer : &dsp;

	if (*slot == -2) {
		*slot = open(mix ? "/dev/mixer" : "/dev/dsp",
			     O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (*slot < 0 && !mix)
			*slot = open("/dev/dsp1", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (*slot >= 0 && !mix) {
			int fmt = AFMT_S16_LE, channels = 1, speed = RATE;

			ioctl(*slot, DSP_SETFMT, &fmt);
			ioctl(*slot, DSP_CHANNELS, &channels);
			ioctl(*slot, DSP_SPEED, &speed);
		}
		if (*slot < 0)
			*slot = -1;
	}
	return *slot;
}

void sound_beep(int hertz, int millis)
{
	int16_t samples[STEPS];
	double step = 2.0 * 3.14159265358979323846 * hertz / RATE;
	int total = RATE * millis / 1000, done = 0;
	double gain = muted ? 0.0 : volume / 100.0;

	if (device(false) < 0 || gain == 0.0)
		return;
	while (done < total) {
		int chunk = total - done < STEPS ? total - done : STEPS;

		for (int i = 0; i < chunk; i++) {
			double at = (double)(done + i) / total;
			/* Fade both ends so the tone does not click. */
			double env = at < 0.1 ? at * 10 : at > 0.9 ? (1.0 - at) * 10 : 1.0;
			int sample = (int)(sin(phase) * 32767.0 * 0.6 * gain * env);

			phase += step;
			if (phase > 6.283185307179586)
				phase -= 6.283185307179586;
			samples[i] = (int16_t)sample;
		}
		ssize_t sent = write(dsp, samples, (size_t)chunk * sizeof(samples[0]));

		if (sent < 0) {
			if (errno == EINTR)
				continue;
			return; /* Busy or gone: silence beats a stalled frame. */
		}
		done += (int)(sent / (ssize_t)sizeof(samples[0]));
		if (sent < (ssize_t)chunk * (ssize_t)sizeof(samples[0]))
			return;
	}
}

void sound_click(void)
{
	sound_beep(660, 45);
}

void sound_error(void)
{
	sound_beep(185, 140);
}

void sound_bell(void)
{
	sound_beep(880, 110);
}

void sound_ready(void)
{
	sound_beep(784, 90);
}

static void apply_mixer(void)
{
	int fd = device(true);
	int value;

	if (fd < 0)
		return;
	value = muted ? 0 : volume;
	value = (value << 8) | value; /* Left in the low byte, right above. */
	ioctl(fd, MIXER_WRITE_VOLUME, &value);
}

void sound_set_volume(int percent)
{
	volume = percent < 0 ? 0 : percent > 100 ? 100 : percent;
	if (volume > 0)
		muted = false;
	apply_mixer();
}

int sound_volume(void)
{
	return volume;
}

void sound_set_muted(bool value)
{
	muted = value;
	apply_mixer();
}

bool sound_muted(void)
{
	return muted;
}
