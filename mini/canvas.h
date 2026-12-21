/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_CANVAS_H
#define MINI_CANVAS_H

#include <stdbool.h>
#include <stdint.h>

/* A single frame and a single input event per exchange over FD 4. Neither
 * side sends pointers, drawing opcodes outside this set, or system actions.
 */
#define CANVAS_FD 4
#define CANVAS_W 600
#define CANVAS_H 280
#define MAX_WIDGETS 48

enum widget_type { LABEL, BUTTON, BLOCK };

struct widget {
	enum widget_type type;
	int x, y, w, h;
	uint32_t color;
	char text[128];
};

struct canvas {
	int count;
	struct widget items[MAX_WIDGETS];
};

struct canvas_event {
	int hit, x, y;
};

/* Validate on receipt too. The program can be arbitrary user code. */
static inline bool valid_widget(const struct widget *w)
{
	return (w->type == LABEL || w->type == BUTTON || w->type == BLOCK) &&
	       w->w >= (w->type == BLOCK ? 1 : 24) && w->w <= CANVAS_W &&
	       w->h >= (w->type == BLOCK ? 1 : 28) && w->h <= CANVAS_H &&
	       w->x >= 0 && w->x <= CANVAS_W - w->w &&
	       w->y >= 0 && w->y <= CANVAS_H - w->h &&
	       w->color <= 0xffffff && !w->text[sizeof(w->text) - 1];
}

#endif
