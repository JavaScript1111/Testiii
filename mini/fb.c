// SPDX-License-Identifier: GPL-2.0-only
/*
 * Single-window DRM/fbdev/evdev adapter for the GLFW 3.4 Null platform.
 * Only this file uses GLFW internals. The application uses ordinary GLFW
 * callbacks and a small compositor, without a guest display server or Mesa.
 */
#define _GNU_SOURCE
#include "internal.h"
#include "fb.h"
#include "gpu.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

int fb_width, fb_height;

static struct _GLFWwindow *screen;
static uint32_t *display;
static unsigned int stride;
static int left, top, xres, yres, cursor_x, cursor_y;
static bool swap_rb;
static enum gpu_backend backend;

/* The guest has no XKB. Translate the keyboard as US English. */
static void keyboard(unsigned int code, int value)
{
	static const int keys[] = {
		[KEY_ENTER] = GLFW_KEY_ENTER,
		[KEY_KPENTER] = GLFW_KEY_ENTER,
		[KEY_ESC] = GLFW_KEY_ESCAPE,
		[KEY_TAB] = GLFW_KEY_TAB,
		[KEY_BACKSPACE] = GLFW_KEY_BACKSPACE,
		[KEY_HOME] = GLFW_KEY_HOME,
		[KEY_END] = GLFW_KEY_END,
		[KEY_INSERT] = GLFW_KEY_INSERT,
		[KEY_DELETE] = GLFW_KEY_DELETE,
		[KEY_PAGEUP] = GLFW_KEY_PAGE_UP,
		[KEY_PAGEDOWN] = GLFW_KEY_PAGE_DOWN,
		[KEY_UP] = GLFW_KEY_UP,
		[KEY_DOWN] = GLFW_KEY_DOWN,
		[KEY_LEFT] = GLFW_KEY_LEFT,
		[KEY_RIGHT] = GLFW_KEY_RIGHT,
		[KEY_F1] = GLFW_KEY_F1,
		[KEY_F2] = GLFW_KEY_F2,
		[KEY_F3] = GLFW_KEY_F3,
		[KEY_F4] = GLFW_KEY_F4,
		[KEY_F5] = GLFW_KEY_F5,
		[KEY_F6] = GLFW_KEY_F6,
		[KEY_F7] = GLFW_KEY_F7,
		[KEY_F8] = GLFW_KEY_F8,
		[KEY_F9] = GLFW_KEY_F9,
		[KEY_F10] = GLFW_KEY_F10,
		[KEY_F11] = GLFW_KEY_F11,
		[KEY_LEFTMETA] = GLFW_KEY_LEFT_SUPER,
		[KEY_RIGHTMETA] = GLFW_KEY_RIGHT_SUPER,
	};
	static const char map[][2] = {
		[KEY_1] = "1!", "2@", "3#", "4$", "5%", "6^", "7&", "8*", "9(", "0)", "-_", "=+",
		[KEY_Q] = "qQ", "wW", "eE", "rR", "tT", "yY", "uU", "iI", "oO", "pP", "[{", "]}",
		[KEY_A] = "aA", "sS", "dD", "fF", "gG", "hH", "jJ", "kK", "lL", ";:", "'\"", "`~",
		[KEY_BACKSLASH] = "\\|",
		[KEY_Z] = "zZ", "xX", "cC", "vV", "bB", "nN", "mM", ",<", ".>", "/?",
		[KEY_SPACE] = "  ",
		[KEY_KP7] = "77", "88", "99", "--", "44", "55", "66", "++", "11", "22", "33", "00", "..",
	};
	static int left_shift, right_shift, left_ctrl, right_ctrl, caps;
	int shift, mods;

	if (code == KEY_LEFTSHIFT)
		left_shift = value;
	if (code == KEY_RIGHTSHIFT)
		right_shift = value;
	if (code == KEY_LEFTCTRL)
		left_ctrl = value;
	if (code == KEY_RIGHTCTRL)
		right_ctrl = value;
	if (code == KEY_CAPSLOCK && value == 1)
		caps = !caps;
	shift = left_shift || right_shift;
	mods = shift ? GLFW_MOD_SHIFT : 0;
	if (left_ctrl || right_ctrl)
		mods |= GLFW_MOD_CONTROL;
	if (code < ARRAY_SIZE(keys) && keys[code]) {
		_glfwInputKey(screen, keys[code], (int)code, value ? GLFW_PRESS : GLFW_RELEASE,
			      mods);
	} else if (code < ARRAY_SIZE(map) && map[code][0]) {
		bool letter = map[code][0] >= 'a' && map[code][0] <= 'z';

		if (letter && (!value || (mods & GLFW_MOD_CONTROL))) {
			_glfwInputKey(screen, map[code][1], (int)code,
				      value ? GLFW_PRESS : GLFW_RELEASE, mods);
		} else if (value && !(mods & GLFW_MOD_CONTROL)) {
			if (caps && letter)
				shift = !shift;
			_glfwInputChar(screen, (unsigned char)map[code][shift], mods, GLFW_TRUE);
		}
	}
}

struct pointer_state {
	struct input_absinfo axes[2];
	int click;
	bool moved;
};

static struct pointer_state devices[8];
/* The main loop drains service notifications and PTY output, including
 * while a window is minimized. No periodic polling for a shell prompt.
 */
enum { APP_FD = ARRAY_SIZE(devices), NET_FD = APP_FD + WATCH_NET, FD_COUNT = APP_FD + WATCH_COUNT };
static struct pollfd inputs[FD_COUNT] = {
	[0 ... FD_COUNT - 1] = { .fd = -1, .events = POLLIN },
};

void fb_watch(enum watch source, int fd)
{
	/* A key callback may replace a socket in this very event batch. */
	struct pollfd *p = &inputs[APP_FD + source];

	if (p->fd != fd)
		p->revents = 0;
	p->fd = fd;
}

bool fb_ready(enum watch source)
{
	return inputs[APP_FD + source].revents != 0;
}

/* Each of these tiny directories has its own descriptor. All notifications,
 * including queue overflow and a watch being removed, mean the same thing:
 * re-arm before scanning the current directory. Closing discards the whole
 * burst. Periodically re-resolve ancestors, or poll if watches aren't usable.
 */
bool fb_changed(enum watch source, const char *directory)
{
	static double expires[WATCH_COUNT];
	const unsigned int mask = IN_ONLYDIR | IN_DONT_FOLLOW | IN_ATTRIB | IN_CREATE |
		IN_DELETE | IN_MOVE | IN_MOVE_SELF | IN_DELETE_SELF | IN_MODIFY | IN_CLOSE_WRITE;
	double now = glfwGetTime();
	int fd = inputs[APP_FD + source].fd;

	if (!fb_ready(source) && now < expires[source])
		return false;
	/* Drain the burst on the descriptor we already hold. Closing and
	 * rebuilding it would destroy and recreate the kernel watch on every
	 * pass, racing the asynchronous mark reaper; re-adding the watch
	 * refreshes it in place and leaves the mark alone. */
	if (fd >= 0) {
		union {
			struct inotify_event ev;
			char buf[4096];
		} slot;
		while (read(fd, slot.buf, sizeof slot.buf) > 0)
			;
	} else {
		fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	}
	if (fd >= 0 && inotify_add_watch(fd, directory, mask) < 0) {
		close(fd);
		fd = -1;
	}
	fb_watch(source, fd);
	expires[source] = now + (fd >= 0 ? 60 : 1);
	return true;
}

static int position(const struct input_absinfo *axis, int value, int size)
{
	int64_t range = (int64_t)axis->maximum - axis->minimum;

	if (range <= 0)
		return 0;
	return (int)(((int64_t)value - axis->minimum) * (size - 1) / range);
}

static void dispatch(struct pointer_state *dev, const struct input_event *ev)
{
	if (ev->type == EV_KEY) {
		if (ev->code == BTN_LEFT || ev->code == BTN_TOUCH)
			dev->click = ev->value ? 1 : -1;
		else
			keyboard(ev->code, ev->value);
	} else if (ev->type == EV_ABS) {
		if (ev->code == ABS_X)
			cursor_x = position(&dev->axes[0], ev->value, xres) - left;
		else if (ev->code == ABS_Y)
			cursor_y = position(&dev->axes[1], ev->value, yres) - top;
		else
			return;
		dev->moved = true;
	} else if (ev->type == EV_REL && ev->code == REL_WHEEL) {
		_glfwInputScroll(screen, 0, ev->value);
	} else if (ev->type == EV_REL) {
		if (ev->code == REL_X)
			cursor_x += ev->value;
		else if (ev->code == REL_Y)
			cursor_y += ev->value;
		else
			return;
		dev->moved = true;
	} else if (ev->type == EV_SYN && ev->code == SYN_REPORT && (dev->moved || dev->click)) {
		/* BTN_TOUCH can precede the coordinates of the same tap. */
		cursor_x = cursor_x < 0 ? 0 : cursor_x >= fb_width ? fb_width - 1 : cursor_x;
		cursor_y = cursor_y < 0 ? 0 : cursor_y >= fb_height ? fb_height - 1 : cursor_y;
		_glfwSetCursorPosNull(screen, cursor_x, cursor_y);
		_glfwInputCursorPos(screen, cursor_x, cursor_y);
		if (dev->click)
			_glfwInputMouseClick(screen, GLFW_MOUSE_BUTTON_LEFT,
					     dev->click > 0 ? GLFW_PRESS : GLFW_RELEASE, 0);
		dev->moved = false;
		dev->click = 0;
	}
}

static void find_inputs(void)
{
	if (!fb_changed(WATCH_INPUT, "/dev/input"))
		return;
	/* PS/2, USB and VirtIO can appear in any order, even after init. */
	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		char path[32];
		int fd;

		if (inputs[i].fd >= 0)
			continue;
		snprintf(path, sizeof(path), "/dev/input/event%zu", i);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		inputs[i].fd = fd;
		devices[i] = (struct pointer_state){ 0 };
		ioctl(fd, EVIOCGABS(ABS_X), &devices[i].axes[0]);
		ioctl(fd, EVIOCGABS(ABS_Y), &devices[i].axes[1]);
	}
}

static void wait_events(double timeout)
{
	struct input_event events[64];
	struct timespec wait;

	if (timeout > 1 && (inputs[APP_FD + WATCH_INPUT].fd < 0 || inputs[APP_FD + WATCH_ICONS].fd < 0))
		timeout = 1;
	wait.tv_sec = (time_t)timeout;

	/* Preserve the fractional part of a display interval. Over budget,
	 * check for input without introducing an extra kernel tick of sleep.
	 */
	wait.tv_nsec = (timeout - wait.tv_sec) * 1e9;
	if (ppoll(inputs, ARRAY_SIZE(inputs), &wait, NULL) < 0)
		return;
	if (inputs[NET_FD].revents & (POLLHUP | POLLERR))
		inputs[NET_FD].fd = -1;
	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		ssize_t n;

		if (!inputs[i].revents)
			continue;
		n = read(inputs[i].fd, events, sizeof(events));
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		if (n <= 0) {
			close(inputs[i].fd);
			inputs[i].fd = -1;
			continue;
		}
		for (size_t j = 0; j < (size_t)n / sizeof(events[0]); j++)
			dispatch(&devices[i], &events[j]);
	}
	find_inputs();
}

static bool map_framebuffer(void)
{
	struct fb_var_screeninfo mode;
	struct fb_fix_screeninfo info;
	int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	uint32_t *pixels;
	size_t size;

	if (fd < 0) {
		perror("/dev/fb0");
		return false;
	}
	if (ioctl(fd, FBIOGET_VSCREENINFO, &mode) < 0 ||
	    ioctl(fd, FBIOGET_FSCREENINFO, &info) < 0) {
		perror("fb0 ioctl");
		close(fd);
		return false;
	}
	/* GOP may use a padded pitch, reversed channels, or a larger mode. */
	size = (size_t)info.line_length * mode.yres;
	stride = info.line_length / sizeof(*pixels);
	swap_rb = mode.red.offset == 0 && mode.blue.offset == 16;
	if (mode.xres < WIDTH || mode.yres < HEIGHT || mode.bits_per_pixel != 32 ||
	    mode.red.length != 8 || mode.green.length != 8 || mode.blue.length != 8 ||
	    mode.green.offset != 8 || (!swap_rb && (mode.red.offset != 16 || mode.blue.offset)) ||
	    info.line_length % sizeof(*pixels) || stride < mode.xres || info.smem_len < size) {
		fputs("Expected a 32-bit RGB or BGR framebuffer, at least 800x600\n", stderr);
		close(fd);
		return false;
	}
	pixels = mmap(NULL, size, PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (pixels == MAP_FAILED) {
		perror("mmap fb0");
		return false;
	}
	xres = (int)mode.xres;
	yres = (int)mode.yres;
	if (fb_width && (xres < fb_width || yres < fb_height)) {
		munmap(pixels, size);
		return false;
	}
	if (!fb_width)
		fb_width = xres >= MAX_WIDTH && yres >= MAX_HEIGHT ? MAX_WIDTH : WIDTH;
	fb_height = fb_width == MAX_WIDTH ? MAX_HEIGHT : HEIGHT;
	left = (xres - fb_width) / 2;
	top = (yres - fb_height) / 2;
	if (xres != fb_width || yres != fb_height)
		memset(pixels, 0, size);
	display = pixels + top * stride + left;
	return true;
}

const char *fb_renderer(void)
{
	if (backend == VIRGL) {
		if (gpu_device() == GL_GPU)
			return "VirGL / GPU";
		if (gpu_device() == GL_CPU)
			return "VirGL / CPU";
		return "VirtIO / VirGL";
	}
	if (backend == VIRTIO_2D)
		return "VirtIO / KMS 2D";
	return "CPU / fbdev";
}

bool fb_attach(GLFWwindow *window, int wake_fd)
{
	backend = gpu_open(true);
	if (gpu_required() && gpu_device() != GL_GPU)
		fputs("Mini Linux | GPU required: hardware OpenGL not confirmed; 3D disabled\n", stderr);
	if (backend != NO_DRM) {
		xres = fb_width;
		yres = fb_height;
	} else if (!map_framebuffer()) {
		return false;
	}
	fprintf(stderr, "Mini Linux | renderer: %s, %dx%d\n", fb_renderer(), fb_width, fb_height);
	screen = (_GLFWwindow *)window;
	glfwSetWindowSize(window, fb_width, fb_height);
	cursor_x = fb_width / 2;
	cursor_y = fb_height / 2;
	/* Queue input arriving during the first paint, not just after it. */
	find_inputs();
	fb_watch(WATCH_NET, wake_fd);
	_glfw.platform.waitEventsTimeout = wait_events;
	return true;
}

/* All coordinates are native pixels. Never read back from video memory. */
static void copy_frame(const uint32_t *src, int x, int y, int w, int h)
{
	if (!swap_rb && w == MAX_WIDTH && stride == MAX_WIDTH) {
		memcpy(display + y * stride, src, h * MAX_WIDTH * sizeof(*src));
		return;
	}
	for (int i = y; i < y + h; i++, src += MAX_WIDTH) {
		uint32_t *row = display + i * stride;

		if (!swap_rb) {
			memcpy(row + x, src, w * sizeof(*row));
			continue;
		}
		for (int j = x; j < x + w; j++) {
			uint32_t p = src[j - x];

			row[j] = ((p & 255) << 16) | (p & 0xff00) | ((p >> 16) & 255);
		}
	}
}

static int gpu_error;

void fb_present(const uint32_t *src, int x, int y, int w, int h,
		enum fb_op op, int src_x, int src_y)
{
	if (backend == NO_DRM) {
		if (display)
			copy_frame(src, x, y, w, h);
	} else if (!gpu_error && !gpu_present(src, x, y, w, h, op, src_x, src_y)) {
		gpu_error = errno ? errno : EIO;
	}
}

/* A frame can now contain translated layers. Recompose from application
 * state on failure, not from a stale RAM snapshot of a moving window.
 */
bool fb_flush(void)
{
	int w = fb_width, h = fb_height;

	if (backend == NO_DRM || (!gpu_error && gpu_flush()))
		return true;
	if (gpu_error)
		errno = gpu_error;
	perror(fb_renderer());
	gpu_error = 0;
	gpu_close();
	if (backend == VIRGL && gpu_open(false) && fb_width == w && fb_height == h) {
		backend = VIRTIO_2D;
	} else {
		gpu_close();
		backend = NO_DRM;
		fb_width = w;
		fb_height = h;
		map_framebuffer();
	}
	return false;
}
