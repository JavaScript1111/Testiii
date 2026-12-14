// SPDX-License-Identifier: GPL-2.0-only
/* Software triangle backend for fbdev, plain KMS and VirGL fallback.
 * Convert projected positions to 16.16 once. Walk both edges with integer
 * additions and interpolate reciprocal depth, not z, across each span.
 */
#include "mesh.h"
#include "fb.h"
#include <string.h>

#define VIEW_MAX_W (VIEW_W * MAX_WIDTH / WIDTH)
#define VIEW_MAX_H (VIEW_H * MAX_HEIGHT / HEIGHT)
#define ONE (1 << 16)

static int depth[VIEW_MAX_H][VIEW_MAX_W];
static const uint32_t sky[VIEW_MAX_W] = { [0 ... VIEW_MAX_W - 1] = SKY };
static struct span {
	int left, right;
} touched[VIEW_MAX_H];

struct point {
	int x, y, z;
};

struct edge {
	int x, z, dx, dz;
};

static inline void sort_y(struct point *a, struct point *b)
{
	if (a->y > b->y) {
		struct point tmp = *a;

		*a = *b;
		*b = tmp;
	}
}

static inline int clip(int x, int limit)
{
	int i = (x + ONE / 2) >> 16;

	return i < 0 ? 0 : i > limit ? limit : i;
}

/* Only called for a nonempty interval, hence dy > 0. A subpixel edge
 * crossing a single sample row doesn't need a potentially huge step.
 */
static struct edge edge(struct point a, struct point b, int first, int end)
{
	int64_t dx = b.x - a.x, dz = b.z - a.z;
	int dy = b.y - a.y, offset = first * ONE + ONE / 2 - a.y;
	struct edge e = { .x = a.x + dx * offset / dy, .z = a.z + dz * offset / dy };

	if (end - first > 1) {
		e.dx = dx * ONE / dy;
		e.dz = dz * ONE / dy;
	}
	return e;
}

static inline void span(uint32_t *dst, int w, int y, struct edge a, struct edge b, uint32_t rgb)
{
	int l = clip(a.x, w), r = clip(b.x, w);
	int64_t slope;
	int z, dz;

	if (l >= r)
		return;
	if (touched[y].left > l)
		touched[y].left = l;
	if (touched[y].right < r)
		touched[y].right = r;
	slope = (int64_t)(b.z - a.z) * ONE / (b.x - a.x);
	z = a.z + ((l * ONE + ONE / 2 - a.x) * slope >> 16);
	dz = r - l > 1 ? (int)slope : 0;
	for (int x = l; x < r; x++, z += dz) {
		if (z > depth[y][x]) {
			depth[y][x] = z;
			dst[y * MAX_WIDTH + x] = rgb;
		}
	}
}

static void triangle(uint32_t *dst, int w, int h, const struct vertex *v)
{
	uint32_t rgb = swap_channels(v[0].rgba);
	struct point p[3];
	struct edge a;
	int y, bottom;

	for (int i = 0; i < 3; i++) {
		float scale = 1.0f / v[i].w;

		p[i].x = (1 + v[i].x * scale) * (w * (ONE / 2));
		p[i].y = (1 + v[i].y * scale) * (h * (ONE / 2));
		p[i].z = (1 - v[i].z * scale) * (1 << 24);
	}
	sort_y(&p[0], &p[1]);
	sort_y(&p[1], &p[2]);
	sort_y(&p[0], &p[1]);
	y = clip(p[0].y, h);
	bottom = clip(p[2].y, h);
	if (y >= bottom)
		return;
	a = edge(p[0], p[2], y, bottom);
	for (int half = 0; half < 2; half++) {
		int end = clip(p[half + 1].y, h);
		struct edge b;

		if (y >= end)
			continue;
		b = edge(p[half], p[half + 1], y, end);
		for (; y < end; y++) {
			if (a.x < b.x)
				span(dst, w, y, a, b, rgb);
			else
				span(dst, w, y, b, a, rgb);
			a.x += a.dx;
			a.z += a.dz;
			b.x += b.dx;
			b.z += b.dz;
		}
	}
}

/* On a turn, erase only the previous silhouette. Return the union of the
 * old and new damage so shrinking/rotating never leaves stale pixels on
 * scanout. Full exposures (including a move or mode change) reset both.
 */
struct coverage rasterize(uint32_t *dst, int width, int height, const struct mesh *mesh,
			   bool partial)
{
	static int old_width, old_height;
	struct coverage dirty = { width, height, 0, 0 };

	if (width > VIEW_MAX_W || height > VIEW_MAX_H || width <= 0 || height <= 0)
		return (struct coverage){ 0 };
	partial &= width == old_width && height == old_height;
	old_width = width;
	old_height = height;
	for (int pass = 0; pass < 2; pass++) {
		if (pass)
			for (unsigned int i = 0; i + 2 < mesh->count; i += 3)
				triangle(dst, width, height, mesh->points + i);
		for (int y = 0; y < height; y++) {
			int l = partial ? touched[y].left : 0;
			int r = partial ? touched[y].right : width;

			if (l >= r)
				continue;
			if (!pass) {
				memset(depth[y] + l, 0, (r - l) * sizeof(int));
				memcpy(dst + y * MAX_WIDTH + l, sky, (r - l) * sizeof(*dst));
				touched[y] = (struct span){ width, 0 };
			}
			if (l < dirty.left)
				dirty.left = l;
			if (r > dirty.right)
				dirty.right = r;
			if (y < dirty.top)
				dirty.top = y;
			if (y >= dirty.bottom)
				dirty.bottom = y + 1;
		}
	}
	return dirty;
}
