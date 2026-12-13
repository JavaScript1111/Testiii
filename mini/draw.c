// SPDX-License-Identifier: GPL-2.0-only
#include "draw.h"
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

struct glyph {
	int width, height, dx, dy, advance;
	const char *alpha;
};

#include "assets.h"

static uint32_t frame[MAX_HEIGHT][MAX_WIDTH];
static struct rect pointer;
static bool repaint_pointer;

/* Scale positions, not pixels. The two edges of adjacent boxes must coincide. */
static int px(int v)
{
	return (v * fb_width + WIDTH / 2) / WIDTH;
}

static struct rect pixels(struct rect r)
{
	int x = px(r.x), y = px(r.y);

	return RECT(x, y, px(r.x + r.w) - x, px(r.y + r.h) - y);
}

static uint32_t blend(uint32_t bg, uint32_t fg, unsigned int a)
{
	const uint32_t rb = 0xff00ff, g = 0xff00;
	unsigned int b = 256 - a;

	if (a == 255)
		return fg;
	return ((((bg & rb) * b + (fg & rb) * a) >> 8) & rb) |
	       ((((bg & g) * b + (fg & g) * a) >> 8) & g);
}

static void fill(struct rect r, int radius, uint32_t color)
{
	for (int i = 0; i < r.h; i++) {
		uint32_t *row = &frame[r.y + i][r.x];
		int edge = i < r.h / 2 ? i : r.h - 1 - i;
		int start = 0;

		if (edge < radius) {
			double dy = radius - edge - 0.5;
			double cut = radius - sqrt(radius * radius - dy * dy);
			int l = (int)cut, right = r.w - 1 - l;
			unsigned int a = (unsigned int)((1 + l - cut) * 255);

			row[l] = blend(row[l], color, a);
			row[right] = blend(row[right], color, a);
			start = l + 1;
		}
		for (int j = start; j < r.w - start; j++)
			row[j] = color;
	}
}

void box(struct rect r, int radius, uint32_t color)
{
	fill(pixels(r), px(radius), color);
}

static void paint(const struct glyph *g, int x, int y, uint32_t color)
{
	const unsigned char *src = (const unsigned char *)g->alpha;

	x += g->dx;
	y += g->dy;
	for (int i = 0; i < g->height; i++) {
		for (int j = 0; j < g->width; j++, src++) {
			uint32_t *p;

			if (!*src || (unsigned int)(x + j) >= (unsigned int)fb_width ||
			    (unsigned int)(y + i) >= (unsigned int)fb_height)
				continue;
			p = &frame[y + i][x + j];
			*p = blend(*p, color, *src);
		}
	}
}

void icon(enum icon id, int cx, int cy, uint32_t color)
{
	const struct glyph *g = &icons[id][fb_width == MAX_WIDTH];

	paint(g, px(cx) - g->width / 2, px(cy) - g->height / 2, color);
}

static const struct glyph *letter(enum face face, wchar_t ch)
{
	/* ASCII, the contiguous Russian alphabet, then the two letters Yo. */
	const struct glyph *font = fonts[face][fb_width == MAX_WIDTH];

	if (ch >= 32 && ch <= 126)
		return &font[ch - 32];
	if (ch >= L'А' && ch <= L'я')
		return &font[95 + ch - L'А'];
	if (ch == L'Ё' || ch == L'ё')
		return &font[159 + (ch == L'ё')];
	return &font['?' - 32];
}

static int measure(enum face face, const wchar_t *s)
{
	int w = 0;

	for (; *s; s++)
		w += letter(face, *s)->advance;
	return w;
}

static int line(enum face face, int x, int cy, uint32_t color, const wchar_t *s)
{
	for (; *s; s++) {
		const struct glyph *g = letter(face, *s);

		paint(g, x, cy, color);
		x += g->advance;
	}
	return x;
}

void text(enum face face, int x, int cy, uint32_t color, const wchar_t *fmt, ...)
{
	wchar_t buf[100];
	va_list args;

	va_start(args, fmt);
	if (vswprintf(buf, ARRAY_SIZE(buf), fmt, args) >= 0)
		line(face, px(x), px(cy), color, buf);
	va_end(args);
}

void center(enum face face, struct rect r, uint32_t color, const wchar_t *label)
{
	r = pixels(r);
	line(face, r.x + (r.w - measure(face, label)) / 2, r.y + r.h / 2, color, label);
}

/* Keep the caret in view when typing, but elide the end of long list entries. */
void value(enum face face, int x, int cy, int width, uint32_t color, const char *s, bool editing)
{
	wchar_t buf[68], *start = buf;
	size_t n = mbstowcs(buf, s, ARRAY_SIZE(buf));
	int end, w;

	if (n >= ARRAY_SIZE(buf) - 3)
		return;
	w = measure(face, buf);
	if (editing) {
		while (w > px(width - 4))
			w -= letter(face, *start++)->advance;
	} else if (w > px(width)) {
		w += measure(face, L"...");
		while (n && w > px(width))
			w -= letter(face, buf[--n])->advance;
		wcscpy(buf + n, L"...");
	}
	end = line(face, px(x), px(cy), color, start);
	if (editing)
		fill(RECT(end + 1, px(cy - 12), px(2), px(24)), 0, 0x1559dc);
	explicit_bzero(buf, sizeof(buf));
}

void present(struct rect r)
{
	r = pixels(r);
	fb_present(frame, r.x, r.y, r.w, r.h);
	if (r.x < pointer.x + pointer.w && r.x + r.w > pointer.x &&
	    r.y < pointer.y + pointer.h && r.y + r.h > pointer.y)
		repaint_pointer = true;
}

/* The backing frame never contains the cursor. A move writes just the old
 * and new footprints, even when the pointer is clipped at a screen edge.
 */
void cursor(int x, int y)
{
	const struct glyph *g = &icons[POINTER][fb_width == MAX_WIDTH];
	uint32_t saved[32][32];
	int w = g->width + 1, h = g->height + 1;

	if (x < 0 || y < 0 || x >= fb_width || y >= fb_height ||
	    w > (int)ARRAY_SIZE(saved[0]) || h > (int)ARRAY_SIZE(saved))
		return;
	if (x == pointer.x && y == pointer.y && pointer.w && !repaint_pointer)
		return;
	if (pointer.w && (x != pointer.x || y != pointer.y))
		fb_present(frame, pointer.x, pointer.y, pointer.w, pointer.h);
	if (x + w > fb_width)
		w = fb_width - x;
	if (y + h > fb_height)
		h = fb_height - y;
	pointer = RECT(x, y, w, h);
	repaint_pointer = false;
	for (int i = 0; i < h; i++)
		memcpy(saved[i], &frame[y + i][x], w * sizeof(uint32_t));
	paint(g, x + 1, y + 1, 0xffffff);
	paint(g, x, y, 0x0a1121);
	fb_present(frame, x, y, w, h);
	for (int i = 0; i < h; i++)
		memcpy(&frame[y + i][x], saved[i], w * sizeof(uint32_t));
}
