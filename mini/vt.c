// SPDX-License-Identifier: GPL-2.0-only
/* Terminal and user programs have independent PTYs, parsers and scrollback. */
#include "vt.h"
#include "sound.h"
#include <string.h>

static int clamp(int n, int max)
{
	return n < 0 ? 0 : n > max ? max : n;
}

/* A negative row indexes scrollback. Only clear the line being recycled. */
static struct character *line_at(struct vt *v, int row)
{
	int n = v->rows + HISTORY;

	return v->lines[(v->start + row + n) % n];
}

static void changed(struct vt *v, int row)
{
	if (row + v->offset < v->rows)
		v->dirty |= 1U << (row + v->offset);
}

static void newline(struct vt *v)
{
	if (v->row < v->rows - 1) {
		v->row++;
		return;
	}
	v->dirty = (1U << v->rows) - 1;
	v->start = (v->start + 1) % (v->rows + HISTORY);
	v->history = clamp(v->history + 1, HISTORY);
	if (v->offset)
		v->offset = clamp(v->offset + 1, v->history);
	memset(line_at(v, v->row), 0, sizeof(v->lines[0]));
}

static void colors(struct vt *v)
{
	static const uint32_t palette[] = {
		0x8995b2, 0xff7779, 0x67e798, 0xffcf77, 0x81aaff, 0xe6aaff, 0x61d9ed, 0xe6ebff,
		0xa1b0cb, 0xff8996, 0x84f9b8, 0xffdf89, 0x9cbbff, 0xeeadff, 0x8eeeff, WHITE
	};

	for (int i = 0; i <= v->last; i++) {
		int code = v->args[i];

		if (!code || code == 39)
			v->ink = WHITE;
		else if (code >= 30 && code <= 37)
			v->ink = palette[code - 30];
		else if (code >= 90 && code <= 97)
			v->ink = palette[code - 90 + 8];
	}
}

/* The editing sequences emitted by ash, plus the usual clear and color
 * commands. Ignore unsupported commands; output never triggers input or I/O.
 */
static void control(struct vt *v, unsigned char command)
{
	int mode = v->args[0], count = mode ? mode : 1;
	int x = clamp(v->col, COLS - 1);

	switch (command) {
	case 'A':
		v->row = clamp(v->row - count, v->rows - 1);
		break;
	case 'B':
		v->row = clamp(v->row + count, v->rows - 1);
		break;
	case 'C':
		v->col = clamp(x + count, COLS - 1);
		break;
	case 'D':
		v->col = clamp(x - count, COLS - 1);
		break;
	case 'G':
		v->col = clamp(count - 1, COLS - 1);
		break;
	case 'f':
	case 'H':
		v->row = clamp(count - 1, v->rows - 1);
		v->col = clamp(v->args[1] - 1, COLS - 1);
		break;
	case 'K':
	case 'J':
		for (int y = 0; y < v->rows; y++) {
			if (command == 'K' && y != v->row)
				continue;
			changed(v, y);
			for (int i = 0; i < COLS; i++) {
				int pos = (y - v->row) * COLS + i - x;

				if (mode == 2 || (!mode && pos >= 0) || (mode == 1 && pos <= 0))
					line_at(v, y)[i].ch = 0;
			}
		}
		break;
	case 'm':
		colors(v);
		break;
	}
}

static void escape(struct vt *v, unsigned char c)
{
	int *value = &v->args[v->last];

	if (v->parser == ESCAPE) {
		v->parser = c == '[' ? CSI : c == ']' ? OSC : PLAIN;
		v->ignore = false;
		v->last = 0;
		memset(v->args, 0, sizeof(v->args));
	} else if (v->parser == OSC || v->parser == OSC_ESC) {
		if (c == '\a' || (v->parser == OSC_ESC && c == '\\'))
			v->parser = PLAIN;
		else
			v->parser = c == 27 ? OSC_ESC : OSC;
	} else if (c >= 0x40 && c <= 0x7e) {
		if (!v->ignore)
			control(v, c);
		v->parser = PLAIN;
	} else if (c >= '0' && c <= '9' && *value < 1000) {
		*value = *value * 10 + c - '0';
	} else if (c == ';' && v->last < (int)ARRAY_SIZE(v->args) - 1) {
		v->last++;
	} else {
		v->ignore = true;
	}
}

static void consume(struct vt *v, unsigned char c)
{
	wchar_t ch;
	size_t n;

	if (v->parser != PLAIN) {
		escape(v, c);
		return;
	}
	if (c < 32 || c == 127) {
		v->utf8 = (mbstate_t){ 0 };
		switch (c) {
		case '\a':
			sound_bell();
			break;
		case 27:
			v->parser = ESCAPE;
			break;
		case '\r':
			v->col = 0;
			break;
		case '\n':
			newline(v);
			break;
		case '\b':
			v->col = clamp(v->col - 1, COLS - 1);
			break;
		case '\t':
			v->col = clamp((v->col / 8 + 1) * 8, COLS - 1);
			break;
		}
		return;
	}
	n = mbrtowc(&ch, (const char *)&c, 1, &v->utf8);
	if (n == (size_t)-2)
		return;
	if (n == (size_t)-1) {
		v->utf8 = (mbstate_t){ 0 };
		ch = L'?';
	}
	if (v->col == COLS) {
		v->col = 0;
		newline(v);
	}
	changed(v, v->row);
	line_at(v, v->row)[v->col++] = (struct character){ ch, v->ink };
}

void vt_init(struct vt *v, int rows)
{
	memset(v, 0, sizeof(*v));
	v->rows = rows;
	v->ink = WHITE;
}

void vt_scroll(struct vt *v, int lines)
{
	v->offset = clamp(v->offset + lines, v->history);
}

void vt_write(struct vt *v, const unsigned char *buf, size_t len)
{
	/* Decode a printable ASCII run directly into the ring. Never skip
	 * the parser inside a control sequence or a split UTF-8 character.
	 */
	for (size_t i = 0; i < len;) {
		struct character *line;

		if (v->parser != PLAIN || buf[i] < 32 || buf[i] > 126 ||
		    v->col == COLS || !mbsinit(&v->utf8)) {
			consume(v, buf[i++]);
			continue;
		}
		changed(v, v->row);
		line = line_at(v, v->row);
		do {
			line[v->col++] = (struct character){ buf[i++], v->ink };
		} while (i < len && v->col < COLS && buf[i] >= 32 && buf[i] < 127);
	}
}

/* The parser marks candidate rows. Compare only those, retaining the
 * previous viewport so scrolling through blank columns stays inexpensive.
 * Most key echoes dirty just two cells, including the old and new caret.
 */
void vt_draw(struct vt *v, struct rect area, bool active, bool partial)
{
	int row = active && !v->offset ? v->row : -1, col = clamp(v->col, COLS - 1);
	int scroll = v->history ? (v->history - v->offset) * (area.h - 60) / v->history : -1;
	int x = area.x + 16, y = area.y + 20;
	int first = v->rows, last = -1, left = COLS, right = 0;
	bool moved = row != v->caret_row || col != v->caret_col;

	if (!partial)
		box(area, 0, BLACK);
	if (!partial || v->offset != v->last_offset)
		v->dirty = (1U << v->rows) - 1;
	if (moved && row >= 0)
		v->dirty |= 1U << row;
	if (moved && v->caret_row >= 0)
		v->dirty |= 1U << v->caret_row;
	while (v->dirty) {
		int j = __builtin_ctz(v->dirty);
		const struct character *line = line_at(v, j - v->offset);
		struct character *prev = v->visible[j];
		int l = 0, r = COLS;

		v->dirty &= v->dirty - 1;
		if (partial) {
			while (l < r && !memcmp(line + l, prev + l, sizeof(*line)))
				l++;
			while (l < r && !memcmp(line + r - 1, prev + r - 1, sizeof(*line)))
				r--;
			if (l == r)
				r = 0;
			if (moved && j == row) {
				if (col < l)
					l = col;
				if (col >= r)
					r = col + 1;
			}
			if (moved && j == v->caret_row) {
				if (v->caret_col < l)
					l = v->caret_col;
				if (v->caret_col >= r)
					r = v->caret_col + 1;
			}
			if (l >= r)
				continue;
			if (first > j)
				first = j;
			last = j;
			if (l < left)
				left = l;
			if (r > right)
				right = r;
			clear_cells(x, y + j * 20, l, r, BLACK);
		}
		memcpy(prev + l, line + l, (r - l) * sizeof(*line));
		for (int i = l; i < r; i++) {
			bool caret = row == j && col == i;

			if (line[i].ch || caret)
				cell(x, y + 20 * j, i, line[i].ch, line[i].ink, caret);
		}
	}
	if (partial && first <= last)
		present_cells(x, y + 20 * first, left, right, last - first + 1);
	v->last_offset = v->offset;
	if (!partial || v->scroll != scroll) {
		struct rect bar = RECT(area.x + area.w - 8, area.y, 4, area.h);

		if (partial)
			box(bar, 0, BLACK);
		if (scroll >= 0)
			box(RECT(bar.x, area.y + 9 + scroll, 4, 40), 2, 0x909090);
		if (partial)
			present(bar);
	}
	v->caret_row = row;
	v->caret_col = col;
	v->scroll = scroll;
}
