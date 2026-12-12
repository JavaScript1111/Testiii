// SPDX-License-Identifier: GPL-2.0-only
/*
 * Single-window fbdev/evdev adapter for the GLFW 3.4 Null platform.
 * Only this file uses GLFW internals. The application uses ordinary GLFW
 * callbacks and a software framebuffer, without a display server or Mesa.
 */
#include "internal.h"
#include "fb.h"
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static struct _GLFWwindow *screen;

static void dispatch(const struct input_event *ev)
{
	static const int keys[] = {
		[KEY_ENTER] = GLFW_KEY_ENTER,
		[KEY_F5] = GLFW_KEY_F5,
		[KEY_F6] = GLFW_KEY_F6,
		[KEY_F10] = GLFW_KEY_F10,
	};
	static int x, y;

	if (ev->type == EV_ABS) {
		/* QEMU's virtio-tablet axes run from 0 through 32767. */
		if (ev->code == ABS_X)
			x = ev->value * WIDTH / 32768;
		if (ev->code == ABS_Y)
			y = ev->value * HEIGHT / 32768;
		_glfwSetCursorPosNull(screen, x, y);
		_glfwInputCursorPos(screen, x, y);
	} else if (ev->type == EV_KEY && ev->value != 2) {
		int action = ev->value ? GLFW_PRESS : GLFW_RELEASE;

		if (ev->code == BTN_LEFT)
			_glfwInputMouseClick(screen, GLFW_MOUSE_BUTTON_LEFT, action, 0);
		else if (ev->code < ARRAY_SIZE(keys) && keys[ev->code])
			_glfwInputKey(screen, keys[ev->code], ev->code, action, 0);
	}
}

static void wait_events(double timeout)
{
	/* The PS/2 keyboard can finish probing after init has started. */
	static struct pollfd inputs[] = {
		{ .fd = -1, .events = POLLIN },
		{ .fd = -1, .events = POLLIN },
	};
	struct input_event events[32];
	size_t i, j;

	for (i = 0; i < ARRAY_SIZE(inputs); i++) {
		char path[32];

		if (inputs[i].fd >= 0)
			continue;
		snprintf(path, sizeof(path), "/dev/input/event%zu", i);
		inputs[i].fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	}
	if (poll(inputs, ARRAY_SIZE(inputs), (int)(timeout * 1000)) <= 0)
		return;
	for (i = 0; i < ARRAY_SIZE(inputs); i++) {
		ssize_t n;

		if (!inputs[i].revents)
			continue;
		n = read(inputs[i].fd, events, sizeof(events));
		if (n <= 0) {
			close(inputs[i].fd);
			inputs[i].fd = -1;
			continue;
		}
		for (j = 0; j < (size_t)n / sizeof(events[0]); j++)
			dispatch(&events[j]);
	}
}

uint32_t *fb_attach(GLFWwindow *window)
{
	struct fb_var_screeninfo mode;
	struct fb_fix_screeninfo info;
	size_t size = WIDTH * HEIGHT * sizeof(uint32_t);
	int fd = open("/dev/fb0", O_RDWR);
	void *pixels;

	if (fd < 0) {
		perror("/dev/fb0");
		return NULL;
	}
	if (ioctl(fd, FBIOGET_VSCREENINFO, &mode) < 0 ||
	    ioctl(fd, FBIOGET_FSCREENINFO, &info) < 0) {
		perror("fb0 ioctl");
		close(fd);
		return NULL;
	}
	if (mode.xres != WIDTH || mode.yres != HEIGHT || mode.bits_per_pixel != 32 ||
	    mode.red.offset != 16 || mode.green.offset != 8 || mode.blue.offset ||
	    info.line_length != WIDTH * 4 || info.smem_len < size) {
		fputs("Expected 800x600 XRGB8888 (vga=0x343)\n", stderr);
		close(fd);
		return NULL;
	}
	pixels = mmap(NULL, size, PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (pixels == MAP_FAILED) {
		perror("mmap fb0");
		return NULL;
	}

	screen = (_GLFWwindow *)window;
	_glfw.platform.waitEventsTimeout = wait_events;
	return pixels;
}
