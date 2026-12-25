/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_DRAW_H
#define MINI_DRAW_H

#include "fb.h"
#include "language.h"
#include "palette.h"
#include <wchar.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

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
	ART_DOCUMENT, ART_STUDIO, ART_IMPORTER, ART_BROWSER
};
enum art_size { SMALL_ICON, LARGE_ICON, ORIGINAL_ICON };
enum icon {
	NO_ICON = -1, MARK, POWER, REFRESH, RADIO, ETHERNET, TIMER, DOWN, UP, FORWARD,
	BACK, PLUS, EYE, HIDE, POINTER, POINTER_FILL, LOCK, GLOBE, DISCONNECTED, CLOSE, MINIMIZE,
	DUPLICATE, CUT, PASTE, TOOLS, PLAY, SLIDERS, CHIP, KEYBOARD, FOLDER_ICON,
	HOME_ICON
};

enum button_style { NORMAL_BUTTON, CHOSEN_BUTTON, DISABLED_BUTTON, DANGER_BUTTON };
/* button_box returns the matching foreground for custom labels and icons. */
uint32_t button_box(struct rect r, int radius, enum button_style style);
void button_label(struct rect r, int radius, enum button_style style, enum face font,
		  const wchar_t *label);
/* Last pointer position in layout units, for hover feedback. */
void draw_hot(int x, int y);

/* Drawing uses layout units, with text and icons centered vertically. */
void box(struct rect r, int radius, uint32_t color);
/* Repaint a background strip so it matches a surface drawn elsewhere. */
void paint_bg(struct rect r, int radius, uint32_t color, int base_y, int base_h);
void border(struct rect r, int radius, int inset, uint32_t edge, uint32_t inside);
void gradient(struct rect r, int theme);
void icon(enum icon id, int cx, int cy, uint32_t color);
bool reload_artwork(void);
int match_png(const char *data, size_t bytes);
/* Imported desktop background: decode, stage, promote and paint. */
bool wall_stage(const void *data, size_t bytes, int *width, int *height);
void wall_apply(void);
void wall_clear(void);
void wall_paint(struct rect r);
bool wall_desktop(struct rect r);
int icon_file(const char *name);
void artwork(enum artwork id, int cx, int cy, enum art_size size);
/* The native 1024-wide font needs one extra unit above the baseline for Й. */
#define CELL_ASCENT (fb_width == WIDTH ? 10 : 11)
void clear_cells(int x, int cy, int start, int end, uint32_t color);
void present_cells(int x, int cy, int start, int end, int rows);
void cell(int x, int cy, int column, wchar_t ch, uint32_t color, bool caret);
void text(enum face face, int x, int cy, uint32_t color, const wchar_t *fmt, ...);
int text_width(enum face face, const wchar_t *s);
/* Line box height of a face, used by the browser layout. */
int face_height(enum face face);
void center(enum face face, struct rect r, uint32_t color, const wchar_t *label);
void value(enum face face, int x, int cy, int width, uint32_t color, const char *s, bool editing);
struct mesh;
bool draw_mesh(struct rect r, const struct mesh *mesh, bool partial, int clip_left);
void cache_wallpaper(void (*draw)(void));
void restore_wallpaper(int height, struct rect window);
void slide_window(struct rect to);
void present(struct rect r);
bool cursor(int x, int y);

#endif
