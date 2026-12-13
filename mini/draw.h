/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_DRAW_H
#define MINI_DRAW_H

#include "fb.h"
#include <wchar.h>

struct rect {
	int x, y, w, h;
};

#define RECT(x, y, w, h) ((struct rect){ (x), (y), (w), (h) })

enum face { SMALL, BODY, BOLD, TITLE };
enum icon {
	NO_ICON = -1, MARK, POWER, REFRESH, RADIO, ETHERNET, TIMER, DOWN, UP, FORWARD,
	BACK, PLUS, SHIFT, ERASE, EYE, HIDE, POINTER, GLOBE
};

/* Drawing uses layout units, with text and icons centered vertically. */
void box(struct rect r, int radius, uint32_t color);
void icon(enum icon id, int cx, int cy, uint32_t color);
void text(enum face face, int x, int cy, uint32_t color, const wchar_t *fmt, ...);
void center(enum face face, struct rect r, uint32_t color, const wchar_t *label);
void value(enum face face, int x, int cy, int width, uint32_t color, const char *s, bool editing);
void present(struct rect r);
void cursor(int x, int y);

#endif
