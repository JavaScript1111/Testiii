/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_DRAW_H
#define MINI_DRAW_H

#include "fb.h"
#include "language.h"
#include <wchar.h>

/* Neutral surfaces and type; reserve colour for icons, actions and feedback. */
#define BLACK 0x000000
#define WHITE 0xffffff
#define PAPER 0xf4f4f4
#define MIST  0xe8e8e8
#define EDGE  0xd2d2d2
#define GRAY  0x3b3b3b
#define INK   0x161616
#define BLUE  0x1559dc
#define RED   0xb92738

struct rect {
	int x, y, w, h;
};

#define RECT(x, y, w, h) ((struct rect){ (x), (y), (w), (h) })

static inline bool contains(struct rect r, int x, int y)
{
	return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

enum face { DETAIL, CAPTION, MONO, SMALL, BODY, BOLD, TITLE };
enum artwork {
	ART_COMPUTER, ART_NETWORK, ART_APPEARANCE, ART_FILES, ART_TERMINAL, ART_SNAKE,
	ART_DOCUMENT, ART_STUDIO
};
enum art_size { SMALL_ICON, LARGE_ICON, ORIGINAL_ICON };
enum icon {
	NO_ICON = -1, MARK, POWER, REFRESH, RADIO, ETHERNET, TIMER, DOWN, UP, FORWARD,
	BACK, PLUS, EYE, HIDE, POINTER, POINTER_FILL, LOCK, GLOBE, DISCONNECTED, CLOSE, MINIMIZE,
	DUPLICATE, CUT, PASTE
};

/* Drawing uses layout units, with text and icons centered vertically. */
void box(struct rect r, int radius, uint32_t color);
void border(struct rect r, int radius, int inset, uint32_t edge, uint32_t inside);
void gradient(struct rect r, const uint32_t colors[3]);
void icon(enum icon id, int cx, int cy, uint32_t color);
bool reload_artwork(void);
int match_png(const char *data, size_t bytes);
int icon_file(const char *name);
void artwork(enum artwork id, int cx, int cy, enum art_size size);
/* The native 1024-wide font needs one extra unit above the baseline for Й. */
#define CELL_ASCENT (fb_width == WIDTH ? 10 : 11)
void clear_cells(int x, int cy, int start, int end, uint32_t color);
void present_cells(int x, int cy, int start, int end, int rows);
void cell(int x, int cy, int column, wchar_t ch, uint32_t color, bool caret);
void text(enum face face, int x, int cy, uint32_t color, const wchar_t *fmt, ...);
int text_width(enum face face, const wchar_t *s);
void center(enum face face, struct rect r, uint32_t color, const wchar_t *label);
void value(enum face face, int x, int cy, int width, uint32_t color, const char *s, bool editing);
struct mesh;
bool draw_mesh(struct rect r, const struct mesh *mesh, bool partial, bool allow_gpu);
void cache_wallpaper(void (*draw)(void));
void restore_wallpaper(int height, struct rect window);
void slide_window(struct rect to);
void present(struct rect r);
bool cursor(int x, int y);

#endif
