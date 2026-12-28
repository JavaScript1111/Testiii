// SPDX-License-Identifier: GPL-2.0-only
#include "draw.h"
#include "rootfs.h"
#include "mesh.h"
#include "gpu.h"
#include <sys/stat.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static int hot_x = -1, hot_y = -1;

void draw_hot(int x, int y)
{
	hot_x = x;
	hot_y = y;
}

struct glyph {
	int width, height, dx, dy, advance;
	const char *alpha;
};

struct sprite {
	int side;
	const char *rgba;
};

struct artwork_set {
	const char *path, *png;
	size_t bytes;
	struct sprite icons[2][2], original;
};

#include "assets.h"

static uint32_t surface[MAX_HEIGHT][MAX_WIDTH], wallpaper[MAX_HEIGHT][MAX_WIDTH];
static uint32_t (*frame)[MAX_WIDTH] = surface;
static struct rect snapshot, placed;
static bool translated;
static uint32_t patch[32][MAX_WIDTH];
static struct rect viewport, pointer;
static bool pending_mesh;
static int view_offset;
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

/* Even an antialiased blue edge can leave a faint tint on a grey surface.
 * Snap only near-neutrals, at paint time, not in a pass over the display.
 */
static uint32_t neutral(uint32_t color)
{
	int r = color >> 16, g = (color >> 8) & 255, b = color & 255;

	if (abs(r - g) > 12 || abs(r - b) > 12 || abs(g - b) > 12)
		return color;
	return ((r + g + b + 1) / 3) * 0x010101;
}

static uint32_t blend(uint32_t bg, uint32_t fg, unsigned int a)
{
	const uint32_t rb = 0xff00ff, g = 0xff00;
	unsigned int b;

	if (a == 255)
		return fg;
	a += a >> 7;
	b = 256 - a;
	return neutral(((((bg & rb) * b + (fg & rb) * a + 0x800080) >> 8) & rb) |
		       ((((bg & g) * b + (fg & g) * a + 0x8000) >> 8) & g));
}

static int corner(int radius, int edge, unsigned int *alpha)
{
	double dy = radius - edge - 0.5;
	double cut = radius - sqrt(radius * radius - dy * dy);
	int inset = (int)cut;

	*alpha = (unsigned int)((1 + inset - cut) * 255);
	return inset;
}

/* Sliding surfaces legitimately pass the bottom edge (the volume
 * popup and opening windows rise from behind the taskbar), and the
 * fill helpers write straight into the frame allocation. Intersect
 * every painted rectangle with that allocation so a slide can never
 * paint over whatever static storage follows the frame. */
static struct rect frame_clip(struct rect r)
{
	if (r.x < 0) {
		r.w += r.x;
		r.x = 0;
	}
	if (r.y < 0) {
		r.h += r.y;
		r.y = 0;
	}
	if (r.w <= 0 || r.h <= 0 || r.x >= MAX_WIDTH || r.y >= MAX_HEIGHT)
		return RECT(0, 0, 0, 0);
	if (r.x + r.w > MAX_WIDTH)
		r.w = MAX_WIDTH - r.x;
	if (r.y + r.h > MAX_HEIGHT)
		r.h = MAX_HEIGHT - r.y;
	return r;
}

static void fill(struct rect r, int radius, uint32_t color)
{
	r = frame_clip(r);
	/* Solid rows dominate large windows. Use the libc bulk fill for
	 * black, and copy the first row for other flat rectangles.
	 */
	if (!radius && (r.w >= 32 || !color) && r.h > 0) {
		uint32_t *first = &frame[r.y][r.x];

		if (!color) {
			for (int i = 0; i < r.h; i++)
				memset(&frame[r.y + i][r.x], 0, r.w * sizeof(*first));
		} else {
			for (int j = 0; j < r.w; j++)
				first[j] = color;
			for (int i = 1; i < r.h; i++)
				memcpy(&frame[r.y + i][r.x], first, r.w * sizeof(*first));
		}
		return;
	}

	for (int i = 0; i < r.h; i++) {
		uint32_t *row = &frame[r.y + i][r.x];
		int edge = i < r.h / 2 ? i : r.h - 1 - i;
		int start = 0;

		if (edge < radius) {
			unsigned int a;
			int l = corner(radius, edge, &a), right = r.w - 1 - l;

			row[l] = blend(row[l], color, a);
			row[right] = blend(row[right], color, a);
			start = l + 1;
		}
		for (int j = start; j < r.w - start; j++)
			row[j] = color;
	}
}

/* The large background families and their deeper stops; box() and
 * border() turn them into vertical gradients automatically. */
static bool bg_stops(uint32_t color, uint32_t *top, uint32_t *deep)
{
	switch (color) {
	case CARD:       *top = CARD;       *deep = CARD_DEEP;       return true;
	case PAPER:      *top = PAPER;      *deep = PAPER_DEEP;      return true;
	case GRAY:       *top = GRAY;       *deep = GRAY_DEEP;       return true;
	case PAGE_BG:    *top = PAGE_BG;    *deep = PAGE_BG_DEEP;    return true;
	case PANEL_BLUE: *top = PANEL_BLUE; *deep = PANEL_BLUE_DEEP; return true;
	case WARN_BG:    *top = WARN_BG;    *deep = WARN_BG_DEEP;    return true;
	case CODE_BG:    *top = CODE_BG;    *deep = CODE_BG_DEEP;    return true;
	default:         return false;
	}
}

/* Vertical ramp across [base_y, base_h] in layout units, clipped to r:
 * a partial repaint of a strip keeps the phase of the whole surface. */
static void shade_at(struct rect r, int radius, uint32_t top, uint32_t bottom,
		     int base_y, int base_h)
{
	int first = px(base_y), span = px(base_h) - 1;

	r = frame_clip(pixels(r));
	if (span < 1)
		span = 1;
	for (int i = 0; i < r.h; i++) {
		uint32_t *row = &frame[r.y + i][r.x];
		int t = (r.y + i - first) * 255 / span;
		uint32_t color;
		int edge, start = 0;

		if (t < 0)
			t = 0;
		if (t > 255)
			t = 255;
		color = blend(top, bottom, (unsigned int)t);
		edge = i < r.h / 2 ? i : r.h - 1 - i;
		if (edge < radius) {
			unsigned int a;
			int l = corner(radius, edge, &a), right = r.w - 1 - l;

			row[l] = blend(row[l], color, a);
			row[right] = blend(row[right], color, a);
			start = l + 1;
		}
		for (int j = start; j < r.w - start; j++)
			row[j] = color;
	}
}

/* A background repaint that must match an already drawn surface. */
void paint_bg(struct rect r, int radius, uint32_t color, int base_y, int base_h)
{
	uint32_t top, deep;

	if (bg_stops(color, &top, &deep))
		shade_at(r, radius, top, deep, base_y, base_h);
	else
		fill(pixels(r), px(radius), neutral(color));
}

void box(struct rect r, int radius, uint32_t color)
{
	uint32_t top, deep;

	if (bg_stops(color, &top, &deep))
		shade_at(r, radius, top, deep, r.y, r.h);
	else
		fill(pixels(r), px(radius), neutral(color));
}

uint32_t button_box(struct rect r, int radius, enum button_style style)
{
	struct rect face = r;

	/* The painted face stays exactly at the layout rectangle: pressing a
	 * button must not resize it under the pointer. */
	if (style == DISABLED_BUTTON) {
		shade_at(r, radius, BUTTON_OFF, BUTTON_OFF_DEEP, r.y, r.h);
		return BUTTON_DIM;
	}
	if (style == DANGER_BUTTON) {
		shade_at(r, radius, BUTTON_RISK, BUTTON_RISK_DEEP, r.y, r.h);
		return WHITE;
	}
	shade_at(r, radius, style == CHOSEN_BUTTON ? BUTTON_ON : BUTTON_BG,
		  style == CHOSEN_BUTTON ? BUTTON_ON_DEEP : BUTTON_BG_DEEP,
		  r.y, r.h);
	if (style == CHOSEN_BUTTON)
		box(RECT(face.x + 5, face.y + 8, 4, face.h - 16), 2, BUTTON_MARK);
	return BUTTON_TEXT;
}

void button_label(struct rect r, int radius, enum button_style style, enum face font,
		  const wchar_t *label)
{
	uint32_t fg = button_box(r, radius, style);

	center(font, r, fg, label);
}

/* Inset in physical pixels: all four sides keep the same stem width even
 * when the layout scale (e.g. 1024 / 800) is fractional.
 */
void border(struct rect r, int radius, int inset, uint32_t edge, uint32_t inside)
{
	int n = px(inset);
	int base_y = r.y, base_h = r.h;
	uint32_t top, deep;
	/* shade_at scales layout units itself; the inner rectangle must
	 * stay in layout units or a 1024-wide scanout scales it twice. */
	struct rect inner = RECT(r.x + inset, r.y + inset,
				 r.w - 2 * inset, r.h - 2 * inset);
	struct rect fill_rect;

	r = pixels(r);
	fill(r, px(radius), neutral(edge));
	fill_rect = RECT(r.x + n, r.y + n, r.w - 2 * n, r.h - 2 * n);
	if (bg_stops(inside, &top, &deep))
		shade_at(inner, px(radius) - n, top, deep, base_y, base_h);
	else
		fill(fill_rect, px(radius) - n, neutral(inside));
}

/* One diagonal colour ramp supplies every scan line, including previews. */
void gradient(struct rect r, int theme)
{
	const uint32_t *colors = palettes[theme];
	uint32_t ramp[MAX_WIDTH + MAX_HEIGHT];
	int span;

	r = frame_clip(pixels(r));
	span = r.w - 1 + (r.h - 1) / 2;
	for (int i = 0; i <= span; i++) {
		int t = span ? i * 510 / span : 0;
		int segment = t > 255;

		ramp[i] = blend(colors[segment], neutral(colors[segment + 1]), t - segment * 255);
	}
	for (int y = 0; y < r.h; y++)
		memcpy(&frame[r.y + y][r.x], &ramp[(r.h - y - 1) / 2], r.w * sizeof(*ramp));
}

static void paint(const struct glyph *g, int x, int y, uint32_t color)
{
	const unsigned char *src = (const unsigned char *)g->alpha;

	color = neutral(color);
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

/* A cache of the bundled PNGs, not a decoder for arbitrary images. Files
 * passes bytes read by its worker; desktop resources have fixed paths.
 * A missing or changed file must not display the old image by name.
 */
static int loaded[ARRAY_SIZE(sprites)];

int match_png(const char *data, size_t bytes)
{
	for (size_t i = 0; i < ARRAY_SIZE(sprites); i++)
		if (sprites[i].bytes == bytes && !memcmp(data, sprites[i].png, bytes))
			return i;
	return -1;
}

int icon_file(const char *name)
{
	for (size_t i = 0; i < ARRAY_SIZE(sprites); i++)
		if (!strcmp(name, strrchr(sprites[i].path, '/') + 1))
			return i;
	return -1;
}

bool reload_artwork(void)
{
	char data[MAX_PNG];
	bool changed = false;

	for (size_t i = 0; i < ARRAY_SIZE(sprites); i++) {
		int fd = live_open(AT_FDCWD, sprites[i].path, 0);
		struct stat st;
		int id = -1;

		if (fd >= 0) {
			if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
			    st.st_size <= MAX_PNG && read(fd, data, st.st_size) == st.st_size)
				id = match_png(data, st.st_size);
			close(fd);
		}
		changed |= loaded[i] != id;
		loaded[i] = id;
	}
	return changed;
}

/* Both sizes are native RGBA, even at the fractional 1024/800 scale. */
void artwork(enum artwork id, int cx, int cy, enum art_size size)
{
	const struct sprite *image;
	const unsigned char *src;
	int x, y;

	if (size == ORIGINAL_ICON) {
		image = &sprites[id].original;
	} else if (loaded[id] >= 0) {
		image = &sprites[loaded[id]].icons[fb_width == MAX_WIDTH][size];
	} else {
		struct rect r = RECT(cx - 13, cy - 13, 26, 26);

		border(r, 5, 1, EDGE, PAPER);
		center(SMALL, r, GRAY, L"?");
		return;
	}
	src = (const unsigned char *)image->rgba;
	x = px(cx) - image->side / 2;
	y = px(cy) - image->side / 2;

	for (int i = 0; i < image->side; i++) {
		for (int j = 0; j < image->side; j++, src += 4) {
			uint32_t *p, rgb;

			if (!src[3] || (unsigned int)(x + j) >= (unsigned int)fb_width ||
			    (unsigned int)(y + i) >= (unsigned int)fb_height)
				continue;
			p = &frame[y + i][x + j];
			rgb = (src[0] << 16) | (src[1] << 8) | src[2];
			*p = blend(*p, neutral(rgb), src[3]);
		}
	}
}

static const struct glyph *letter(enum face face, wchar_t ch)
{
	const struct glyph *font = fonts[face][fb_width == MAX_WIDTH];
	const wchar_t *extra;

	if (ch >= 32 && ch <= 126)
		return &font[ch - 32];
	if (ch >= L'А' && ch <= L'я')
		return &font[95 + ch - L'А'];
	extra = wcschr(extras, ch);
	if (extra && ch)
		return &font[159 + (extra - extras)];
	return &font['?' - 32];
}

/* Place an entire row on a fixed grid in physical pixels. */
void cell(int x, int cy, int column, wchar_t ch, uint32_t color, bool caret)
{
	const struct glyph *g = letter(MONO, ch);
	int w = letter(MONO, L'0')->advance;

	x = px(x) + column * w;
	cy = px(cy);
	if (caret)
		fill(RECT(x, cy - px(9), w, px(18)), 0, WHITE);
	if (ch && ch != L' ')
		paint(g, x, cy, caret ? BLACK : color);
}

static int measure(enum face face, const wchar_t *s)
{
	int w = 0;

	for (; *s; s++)
		w += letter(face, *s)->advance;
	return w;
}

int text_width(enum face face, const wchar_t *s)
{
	return (measure(face, s) * WIDTH + fb_width / 2) / fb_width;
}

/* Tallest glyph of the face: the browser layout sizes its lines from this. */
int face_height(enum face face)
{
	int h = 0;

	for (wchar_t c = 32; c < 127; c++) {
		const struct glyph *g = letter(face, c);

		if (g->height > h)
			h = g->height;
	}
	for (wchar_t c = L'А'; c <= L'я'; c++) {
		const struct glyph *g = letter(face, c);

		if (g->height > h)
			h = g->height;
	}
	for (const wchar_t *e = extras; *e; e++) {
		const struct glyph *g = letter(face, *e);

		if (g->height > h)
			h = g->height;
	}
	return h;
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
	wchar_t buf[516], *start = buf;
	size_t n = mbstowcs(buf, s, ARRAY_SIZE(buf));
	int end, w;

	if (n >= ARRAY_SIZE(buf) - 3) {
		/* A directory may also contain a name which is not valid UTF-8. */
		n = 1;
		wcscpy(buf, L"?");
	}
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
		fill(RECT(end + 1, px(cy - 12), px(2), px(24)), 0, BLUE);
	explicit_bzero(buf, sizeof(buf));
}

static void commit(struct rect r)
{
	{ FILE *lf = fopen("/run/full.log", "a");
	  if (lf) { fprintf(lf, "commit> %d,%d %dx%d\n", r.x, r.y, r.w, r.h); fclose(lf); } }
	fb_present(&frame[r.y][r.x], r.x, r.y, r.w, r.h, FB_PAINT, 0, 0);
	{ FILE *lf = fopen("/run/full.log", "a");
	  if (lf) { fprintf(lf, "commit<\n"); fclose(lf); } }
	if (r.x < pointer.x + pointer.w && r.x + r.w > pointer.x &&
	    r.y < pointer.y + pointer.h && r.y + r.h > pointer.y)
		repaint_pointer = true;
}

void present(struct rect r)
{
	if (r.w == WIDTH && r.h == HEIGHT) {
		translated = false;
		if (!pending_mesh)
			viewport.w = 0;
	}
	commit(pixels(r));
}

/* Monospace columns have a fixed physical pitch, not 10 layout units at
 * fractional scale. Include the accent on Ё in the row above the baseline.
 */
static struct rect grid(int x, int cy, int start, int end, int rows)
{
	int w = letter(MONO, L'0')->advance;
	int y = px(cy - CELL_ASCENT);

	return RECT(px(x) + w * start, y, w * (end - start), px(cy - CELL_ASCENT + rows * 20) - y);
}

void clear_cells(int x, int cy, int start, int end, uint32_t color)
{
	fill(grid(x, cy, start, end, 1), 0, color);
}

void present_cells(int x, int cy, int start, int end, int rows)
{
	commit(grid(x, cy, start, end, rows));
}

bool draw_mesh(struct rect r, const struct mesh *mesh, bool partial, int clip_left)
{
	int scale = fb_width == MAX_WIDTH;
	const struct glyph *g = &icons[POINTER][scale];
	const struct pointer_shape shape = {
		g->width, g->height, (const unsigned char *)g->alpha,
		(const unsigned char *)icons[POINTER_FILL][scale].alpha
	};
	struct coverage dirty;

	r = pixels(r);
	if (gpu_mesh(mesh, r.w, r.h, &shape)) {
		/* Start can cover the left of the scene. Composite only the
		 * visible part, without reading back or rendering it on the CPU.
		 */
		view_offset = px(clip_left) > r.x ? px(clip_left) - r.x : 0;
		viewport = RECT(r.x + view_offset, r.y, r.w - view_offset, r.h);
		pending_mesh = viewport.w > 0;
		return true;
	}
	if (gpu_required())
		return false;
	dirty = rasterize(&frame[r.y][r.x], r.w, r.h, mesh, partial && !viewport.w);
	viewport.w = 0;
	if (partial && dirty.left < dirty.right)
		commit(RECT(r.x + dirty.left, r.y + dirty.top, dirty.right - dirty.left,
			    dirty.bottom - dirty.top));
	return false;
}

/* --- imported background ------------------------------------------------ */

uint32_t *png_load(const void *data, size_t bytes, int *out_w, int *out_h);

static uint32_t *wall_px;	/* promoted background */
static int wall_w, wall_h, wall_stride;
static bool wall_have;
static uint32_t *wall_stg;	/* decoded by the previewer, not yet applied */
static int stg_w, stg_h, stg_stride;

static int padded(int w)
{
	return (w + 3) & ~3;
}

/* Decode a preview reply into the staging buffer. */
bool wall_stage(const void *data, size_t bytes, int *width, int *height)
{
	uint32_t *px = png_load(data, bytes, &stg_w, &stg_h);

	free(wall_stg);
	wall_stg = px;
	if (!px) {
		stg_w = stg_h = stg_stride = 0;
		return false;
	}
	stg_stride = padded(stg_w);
	if (width)
		*width = stg_w;
	if (height)
		*height = stg_h;
	return true;
}

/* Promote the staged image to the active background. */
void wall_apply(void)
{
	if (!wall_stg)
		return;
	free(wall_px);
	wall_px = wall_stg;
	wall_w = stg_w;
	wall_h = stg_h;
	wall_stride = stg_stride;
	wall_stg = NULL;
	wall_have = true;
}

static void paint_rows(uint32_t *img, int w, int h, int stride, struct rect r)
{
	struct rect p = frame_clip(pixels(r));
	int ox = (w - p.w) / 2, oy = (h - p.h) / 2;

	if (ox < 0)
		ox = 0;
	if (oy < 0)
		oy = 0;
	fill(p, 0, PAGE_BG);
	if (!img)
		return;
	for (int y = 0; y < p.h; y++) {
		uint32_t *row = &frame[p.y + y][p.x];
		int sy = oy + y;

		if (sy >= h || ox >= w)
			break;
		for (int x = 0; x < p.w && ox + x < w; x++)
			row[x] = neutral(img[(size_t)sy * stride + ox + x]);
	}
}

/* Give the desktop back to the theme gradient. */
void wall_clear(void)
{
	free(wall_px);
	wall_px = NULL;
	wall_w = wall_h = wall_stride = 0;
	wall_have = false;
}

/* Preview cells show the staged image while the promo button is offered. */
void wall_paint(struct rect r)
{
	if (wall_stg)
		paint_rows(wall_stg, stg_w, stg_h, stg_stride, r);
	else if (wall_have)
		paint_rows(wall_px, wall_w, wall_h, wall_stride, r);
	else
		fill(pixels(r), 0, PAGE_BG);
}

/* The desktop paints the promoted image, or reports that the theme
 * gradient should be used instead. */
bool wall_desktop(struct rect r)
{
	if (!wall_have)
		return false;
	paint_rows(wall_px, wall_w, wall_h, wall_stride, r);
	return true;
}

void cache_wallpaper(void (*draw)(void))
{
	frame = wallpaper;
	draw();
	frame = surface;
}

static void uncover(struct rect r)
{
	if (r.w > 0 && r.h > 0)
		fb_present(&wallpaper[r.y][r.x], r.x, r.y, r.w, r.h, FB_PAINT, 0, 0);
}

void restore_wallpaper(int height, struct rect window)
{
	viewport.w = 0;
	placed = snapshot = pixels(window);
	translated = false;
	memcpy(frame, wallpaper, px(height) * sizeof(*frame));
}

/* Sample the layers only for the tiny areas that require alpha blending:
 * pointer and rounded corners. Neither layer contains a cursor. The backing
 * image of a grabbed window stays at its original, immutable coordinates.
 */
static void sample(struct rect r)
{
	int radius = px(14);

	for (int i = 0; i < r.h; i++) {
		int y = r.y + i, dy = y - placed.y;
		int cut = 0, edge, left, right, start, end;
		unsigned int a = 0;
		uint32_t *row = patch[i];

		if (!translated || y >= px(540)) {
			memcpy(row, &frame[y][r.x], r.w * 4);
			continue;
		}
		memcpy(row, &wallpaper[y][r.x], r.w * 4);
		if (dy < 0 || dy >= placed.h)
			continue;
		edge = dy < placed.h / 2 ? dy : placed.h - 1 - dy;
		if (edge < radius)
			cut = corner(radius, edge, &a);
		left = placed.x + cut;
		right = placed.x + placed.w - cut;
		start = r.x > left ? r.x : left;
		end = r.x + r.w < right ? r.x + r.w : right;
		if (end <= start)
			continue;
		memcpy(row + (start - r.x), &frame[snapshot.y + dy][snapshot.x + start - placed.x],
		       (end - start) * 4);
		if (edge < radius && start == left)
			row[start - r.x] = blend(wallpaper[y][start], EDGE, a);
		if (edge < radius && end == right)
			row[end - r.x - 1] = blend(wallpaper[y][end - 1], EDGE, a);
	}
}

/* One direct copy from the original layer to scanout on the CPU, or two
 * overlapping-safe blits between host textures on VirGL. No full-window
 * memmove in guest RAM. Release redraws at the final fractional phase.
 */
void slide_window(struct rect to)
{
	struct rect old = placed;
	int x = px(to.x), y = px(to.y), w = old.w, h = old.h;
	int top, bottom, radius = px(14);

	if (x + w > fb_width)
		x = fb_width - w;
	if (y + h > px(540))
		y = px(540) - h;
	fb_present(&frame[snapshot.y][snapshot.x], x, y, w, h, FB_MOVE, old.x, old.y);
	placed = RECT(x, y, w, h);
	translated = repaint_pointer = true;
	top = y > old.y ? y : old.y;
	bottom = (y < old.y ? y : old.y) + h;
	if (top >= bottom || abs(x - old.x) >= w) {
		uncover(old);
	} else {
		uncover(RECT(old.x, old.y, w, top - old.y));
		uncover(RECT(old.x, bottom, w, old.y + h - bottom));
		uncover(RECT(old.x, top, x - old.x, bottom - top));
		uncover(RECT(x + w, top, old.x - x, bottom - top));
	}
	for (int i = 0; i < 4; i++) {
		int cx = x + (i & 1 ? w - radius : 0);
		int cy = y + (i & 2 ? h - radius : 0);

		sample(RECT(cx, cy, radius, radius));
		fb_present(patch[0], cx, cy, radius, radius, FB_PAINT, 0, 0);
	}
}

static bool over_view(struct rect r)
{
	int x = viewport.x + placed.x - snapshot.x, y = viewport.y + placed.y - snapshot.y;

	return viewport.w && r.x < x + viewport.w && r.x + r.w > x &&
	       r.y < y + viewport.h && r.y + r.h > y;
}

static void paint_cursor(int x, int y)
{
	const struct glyph *g = &icons[POINTER][fb_width == MAX_WIDTH];
	int w = g->width, h = g->height;

	if (x < 0 || y < 0 || x >= fb_width || y >= fb_height || h > (int)ARRAY_SIZE(patch))
		return;
	if (x == pointer.x && y == pointer.y && pointer.w && !repaint_pointer)
		return;
	/* The GPU cursor is opaque. At a fixed position the new mesh and
	 * pointer already replace it; no extra restore blit under the mouse.
	 */
	if (pointer.w && (x != pointer.x || y != pointer.y)) {
		const uint32_t *src = &frame[pointer.y][pointer.x];

		if (translated) {
			sample(pointer);
			src = patch[0];
		}
		fb_present(src, pointer.x, pointer.y, pointer.w, pointer.h,
			   FB_RESTORE, pointer.x, pointer.y);
	}
	if (x + w > fb_width)
		w = fb_width - x;
	if (y + h > fb_height)
		h = fb_height - y;
	pointer = RECT(x, y, w, h);
	repaint_pointer = false;
	if (over_view(pointer)) {
		/* Overlay on the GPU. Reading even a single pixel serializes
		 * the CPU and GPU on every animation frame under the pointer.
		 */
		fb_present(NULL, x, y, w, h, FB_POINTER, 0, 0);
		return;
	}
	sample(pointer);
	frame = patch;
	paint(g, 0, 0, BLACK);
	paint(&icons[POINTER_FILL][fb_width == MAX_WIDTH], 0, 0, WHITE);
	frame = surface;
	fb_present(patch[0], x, y, w, h, FB_CURSOR, 0, 0);
}

bool cursor(int x, int y)
{
	{ FILE *lf = fopen("/run/full.log", "a");
	  if (lf) { fprintf(lf, "cursor> %d,%d\n", x, y); fclose(lf); } }
	if (pending_mesh) {
		/* Compose after any full desktop paint, before the pointer. */
		fb_present(NULL, viewport.x, viewport.y, viewport.w, viewport.h, FB_MESH,
			   view_offset, 0);
		repaint_pointer |= over_view(pointer);
		pending_mesh = false;
	}
	paint_cursor(x, y);
	{ FILE *lf = fopen("/run/full.log", "a");
	  if (lf) { fprintf(lf, "flush>\n"); fclose(lf); } }
	{
		bool ok = fb_flush();
		FILE *lf = fopen("/run/full.log", "a");

		if (lf) { fprintf(lf, "flush< ok=%d\n", ok); fclose(lf); }
		return ok;
	}
}
