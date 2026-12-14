/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_VT_H
#define MINI_VT_H

#include "draw.h"

#define COLS 60
#define MAX_ROWS 18
#define HISTORY 128

struct character {
	wchar_t ch;
	uint32_t ink;
};

struct vt {
	struct character lines[MAX_ROWS + HISTORY][COLS];
	int row, col, start, history, offset;
	uint32_t ink;
	mbstate_t utf8;
	enum { PLAIN, ESCAPE, CSI, OSC, OSC_ESC } parser;
	int args[8], last;
	bool ignore;
	int rows, caret_row, caret_col, scroll, last_offset;
	uint32_t dirty;
	struct character visible[MAX_ROWS][COLS];
};

void vt_init(struct vt *v, int rows);
void vt_scroll(struct vt *v, int lines);
void vt_write(struct vt *v, const unsigned char *buf, size_t len);
void vt_draw(struct vt *v, struct rect area, bool active, bool partial);

#endif
