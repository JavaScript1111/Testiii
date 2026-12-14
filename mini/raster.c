// SPDX-License-Identifier: GPL-2.0-only
/* Software triangle backend for fbdev, plain KMS and VirGL fallback.
 * Interpolate reciprocal depth along spans; no division per fragment.
 */
#include "mesh.h"
#include "fb.h"
#include <string.h>

#define VIEW_MAX_W (VIEW_W * MAX_WIDTH / WIDTH)
#define VIEW_MAX_H (VIEW_H * MAX_HEIGHT / HEIGHT)

static int depth[VIEW_MAX_W * VIEW_MAX_H];

struct point {
	float x, y, z;
};

static inline void sort_y(struct point *a, struct point *b)
{
	if (a->y > b->y) {
		struct point tmp = *a;

		*a = *b;
		*b = tmp;
	}
}

static inline int clip(float x, int limit)
{
	int i = (int)(x + 0.5f);

	return i < 0 ? 0 : i > limit ? limit : i;
}

static inline struct point edge(struct point a, struct point b, float y)
{
	float t = (y - a.y) / (b.y - a.y);

	return (struct point){ a.x + (b.x - a.x) * t, y, a.z + (b.z - a.z) * t };
}

static void triangle(uint32_t *dst, int w, int h, const struct vertex *v)
{
	uint32_t rgb = swap_channels(v[0].rgba);
	struct point p[3];
	int bottom;

	for (int i = 0; i < 3; i++) {
		float scale = 1.0f / v[i].w;

		p[i].x = (1 + v[i].x * scale) * (w * 0.5f);
		p[i].y = (1 + v[i].y * scale) * (h * 0.5f);
		p[i].z = (1 - v[i].z * scale) * (1 << 24);
	}
	sort_y(&p[0], &p[1]);
	sort_y(&p[1], &p[2]);
	sort_y(&p[0], &p[1]);
	bottom = clip(p[2].y, h);
	for (int y = clip(p[0].y, h); y < bottom; y++) {
		float cy = y + 0.5f;
		int half = cy > p[1].y;
		struct point a = edge(p[0], p[2], cy);
		struct point b = edge(p[half], p[half + 1], cy);
		int l, r, z, dz;
		float slope;

		if (a.x > b.x) {
			struct point tmp = a;

			a = b;
			b = tmp;
		}
		l = clip(a.x, w);
		r = clip(b.x, w);
		if (r == l)
			continue;
		slope = (b.z - a.z) / (b.x - a.x);
		z = (int)(a.z + (l + 0.5f - a.x) * slope);
		dz = r - l > 1 ? (int)slope : 0;
		for (int x = l; x < r; x++, z += dz) {
			if (depth[y * w + x] < z) {
				depth[y * w + x] = z;
				dst[y * MAX_WIDTH + x] = rgb;
			}
		}
	}
}

void rasterize(uint32_t *dst, int width, int height, const struct mesh *mesh)
{
	if (width > VIEW_MAX_W || height > VIEW_MAX_H || width <= 0 || height <= 0)
		return;
	memset(depth, 0, width * height * sizeof(*depth));
	for (int x = 0; x < width; x++)
		dst[x] = SKY;
	for (int y = 1; y < height; y++)
		memcpy(dst + y * MAX_WIDTH, dst, width * sizeof(*dst));
	for (unsigned int i = 0; i + 2 < mesh->count; i += 3)
		triangle(dst, width, height, mesh->points + i);
}
