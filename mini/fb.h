/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FB_H
#define MINI_FB_H

#include "clients/api.h"
#include <stdbool.h>
#include <stdint.h>

/* Layout units, and the largest native set of font and icon masks. */
#define WIDTH 800
#define HEIGHT 600
/* Top edge of the taskbar; the window drag and slide stop here. */
#define BAR_Y 560
#define MAX_WIDTH 1024
#define MAX_HEIGHT 768
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

extern int fb_width, fb_height;

enum watch {
	WATCH_NET, WATCH_PTY, WATCH_SHELL, WATCH_REQUEST, WATCH_AUTH, WATCH_FILES,
	WATCH_APP, WATCH_APP_PID, WATCH_CANVAS, WATCH_IMPORT, WATCH_INPUT, WATCH_ICONS,
	WATCH_PAGE, WATCH_CLIENT, WATCH_COUNT = WATCH_CLIENT + APP_COUNT
};

struct GLFWwindow;
bool fb_attach(struct GLFWwindow *window, int wake_fd);
void fb_watch(enum watch source, int fd);
bool fb_ready(enum watch source);
bool fb_changed(enum watch source, const char *directory);

/* src points at the first RAM pixel, stride MAX_WIDTH. Only GPU blits
 * need the old coordinates as well. Redraw if the backend changes.
 */
enum fb_op { FB_PAINT, FB_CURSOR, FB_RESTORE, FB_MOVE, FB_MESH, FB_POINTER };
void fb_present(const uint32_t *src, int x, int y, int w, int h,
		enum fb_op op, int src_x, int src_y);
bool fb_flush(void);
const char *fb_renderer(void);

#endif
