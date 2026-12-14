// SPDX-License-Identifier: GPL-2.0-only
/* Original low-poly models for the interactive viewer. Object-space faces
 * and unit normals are built once, not every time the camera moves.
 */
#include "models.h"
#include "fb.h"
#include <math.h>
#include <string.h>

#define TAU 6.28318530718f
#define V(x, y, z) ((struct vec){ (x), (y), (z) })

struct vec {
	float x, y, z;
};

struct face {
	struct vec normal;
	float plane;
	uint32_t color;
	uint16_t index[3];
};

static struct vec positions[3 * MAX_TRIANGLES];
static struct vertex projected[3 * MAX_TRIANGLES];
static unsigned int vertices;

static struct face faces[MAX_TRIANGLES];
static unsigned int count;
static struct mesh output;

static struct vec plus(struct vec a, struct vec b)
{
	return V(a.x + b.x, a.y + b.y, a.z + b.z);
}

static struct vec minus(struct vec a, struct vec b)
{
	return V(a.x - b.x, a.y - b.y, a.z - b.z);
}

static struct vec scale(struct vec a, float s)
{
	return V(a.x * s, a.y * s, a.z * s);
}

static float dot(struct vec a, struct vec b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

static struct vec cross(struct vec a, struct vec b)
{
	return V(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static struct vec unit(struct vec a)
{
	return scale(a, 1 / sqrtf(dot(a, a)));
}

/* Consecutive blocks, cone sides and rings share their corners. A short
 * backwards search at construction time also catches the closing seam.
 * Missing a duplicate only costs one extra vertex, never a missing face.
 */
static uint16_t index_of(struct vec p)
{
	unsigned int limit = vertices > 48 ? vertices - 48 : 0;

	for (unsigned int i = vertices; i > limit; i--)
		if (!memcmp(positions + i - 1, &p, sizeof(p)))
			return i - 1;
	positions[vertices] = p;
	return vertices++;
}

static void face(struct vec a, struct vec b, struct vec c, uint32_t color)
{
	struct vec n = cross(minus(b, a), minus(c, a));

	if (count < ARRAY_SIZE(faces) && dot(n, n) > 1e-12f) {
		n = unit(n);
		faces[count++] = (struct face){
			.normal = n, .plane = dot(n, a) * .25f, .color = color,
			.index = { index_of(a), index_of(b), index_of(c) }
		};
	}
}

static void quad(struct vec a, struct vec b, struct vec c, struct vec d, uint32_t color)
{
	face(a, b, c, color);
	face(a, c, d, color);
}

static void block(struct vec center, float w, float h, float d, uint32_t color)
{
	struct vec p[8];

	for (int i = 0; i < 8; i++)
		p[i] = plus(center, V(i & 1 ? w : -w, i & 2 ? h : -h, i & 4 ? d : -d));
	quad(p[4], p[5], p[7], p[6], color);
	quad(p[1], p[0], p[2], p[3], color);
	quad(p[5], p[1], p[3], p[7], color);
	quad(p[0], p[4], p[6], p[2], color);
	quad(p[6], p[7], p[3], p[2], color);
	quad(p[0], p[1], p[5], p[4], color);
}

/* A truncated cone. The end caps share the perimeter vertices. */
static void cone(struct vec base, float r, float top, float h, int sides, uint32_t color)
{
	struct vec lid = plus(base, V(0, h, 0));
	struct vec a = plus(base, V(0, 0, r)), b = plus(lid, V(0, 0, top));

	for (int i = 1; i <= sides; i++) {
		float angle = TAU * (i % sides) / sides;
		struct vec dir = V(sinf(angle), 0, cosf(angle));
		struct vec c = plus(base, scale(dir, r)), d = plus(lid, scale(dir, top));

		quad(a, c, d, b, color);
		face(base, c, a, color);
		face(lid, b, d, color);
		a = c;
		b = d;
	}
}

static void pine(float x, float z, float h)
{
	cone(V(x, -.25f, z), .04f, .03f, h * .55f, 5, 0x99503f);
	cone(V(x, -.25f + h * .22f, z), h * .32f, 0, h * .58f, 7, 0x129473);
	cone(V(x, -.25f + h * .44f, z), h * .26f, 0, h * .56f, 7, 0x22db95);
}

static void island(void)
{
	/* Basalt, surf and meadow. */
	cone(V(0, -.97f, 0), .10f, .79f, .36f, 11, 0x36408a);
	cone(V(0, -.62f, 0), .79f, 1.02f, .21f, 11, 0x6d63c7);
	cone(V(0, -.42f, 0), .98f, 1.06f, .09f, 15, 0x159eed);
	cone(V(0, -.34f, 0), .89f, .76f, .09f, 11, 0x5ee39d);
	/* Tapered striped tower, lantern and copper roof. */
	for (int i = 0; i < 5; i++)
		cone(V(.08f, -.25f + i * .17f, -.08f), .248f - .018f * i,
		     .23f - .018f * i, .17f, 12, i & 1 ? 0xff424b : 0xfff3d0);
	block(V(.08f, -.117f, .152f), .065f, .13f, .018f, 0x293565);
	cone(V(.08f, .60f, -.08f), .24f, .24f, .056f, 12, 0x343e70);
	cone(V(.08f, .656f, -.08f), .147f, .147f, .20f, 8, 0xffdf54);
	for (int i = 0; i < 4; i++)
		block(V(.08f + (i & 1 ? .11f : -.11f), .755f, -.08f + (i & 2 ? .11f : -.11f)),
		      .015f, .1f, .015f, 0x48335a);
	cone(V(.08f, .856f, -.08f), .235f, .025f, .16f, 12, 0xff5b37);
	pine(-.46f, .12f, .65f);
	pine(-.31f, .46f, .42f);
	pine(.51f, -.23f, .51f);
	pine(.38f, .41f, .34f);
	pine(-.22f, -.49f, .46f);
}

static struct vec curve(float t)
{
	float r = .70f + .27f * cosf(3 * t);

	return V(r * sinf(2 * t), r * cosf(2 * t), .36f * sinf(3 * t));
}

/* A trefoil repeatedly passes behind itself. Depth, not face order,
 * determines which ribbon is visible at the crossings.
 */
static void knot(void)
{
	static const uint32_t colors[] = {
		0x24d9ff, 0x278aff, 0x896aff, 0xe164ff, 0xff5480, 0xff8042,
		0xffcc43, 0x7dec76, 0x1bd6a4, 0x13dcca,
	};
	struct vec ring[2][10];

	for (int i = 0; i <= 60; i++) {
		float t = TAU * (i % 60) / 60;
		struct vec p = curve(t);
		struct vec axis = unit(minus(curve(t + .001f), curve(t - .001f)));
		struct vec u = unit(cross(axis, V(0, 0, 1))), v = cross(axis, u);
		struct vec *next = ring[i & 1], *last = ring[!(i & 1)];

		for (int j = 0; j < 10; j++) {
			float a = TAU * j / 10;

			next[j] = plus(p, plus(scale(u, .16f * cosf(a)), scale(v, .16f * sinf(a))));
		}
		for (int j = 0; i && j < 10; j++) {
			int k = (j + 1) % 10;

			quad(last[j], last[k], next[k], next[j], colors[(i - 1) / 6]);
		}
	}
}

static void robot(void)
{
	const uint32_t white = 0xe3f3ff, dark = 0x28315e, gold = 0xff9845, cyan = 0x2fe7ff;

	block(V(0, .41f, 0), .48f, .315f, .32f, white);
	block(V(0, .41f, .323f), .404f, .222f, .025f, 0x101438);
	block(V(0, .28f, .36f), .075f, .015f, .014f, cyan);
	block(V(0, .81f, 0), .027f, .115f, .027f, dark);
	block(V(0, .96f, 0), .075f, .075f, .075f, gold);
	block(V(0, .03f, 0), .14f, .12f, .14f, dark);
	block(V(0, -.30f, 0), .343f, .28f, .24f, white);
	block(V(0, -.30f, .25f), .235f, .148f, .02f, 0x2071ed);
	for (int i = -1; i <= 1; i++)
		block(V(i * .11f, -.30f, .28f), .025f, .064f, .013f, cyan);
	for (int s = -1; s <= 1; s += 2) {
		block(V(s * .179f, .45f, .36f), .047f, .063f, .014f, cyan);
		block(V(s * .516f, .41f, 0), .064f, .145f, .125f, gold);
		block(V(s * .40f, -.17f, 0), .10f, .08f, .08f, dark);
		block(V(s * .52f, -.25f, 0), .104f, .18f, .14f, gold);
		block(V(s * .52f, -.515f, 0), .087f, .085f, .114f, dark);
		block(V(s * .188f, -.72f, 0), .105f, .149f, .12f, dark);
		block(V(s * .188f, -.894f, .062f), .147f, .105f, .212f, gold);
	}
}

void make_model(enum model model)
{
	count = vertices = 0;
	if (model == ISLAND)
		island();
	else if (model == KNOT)
		knot();
	else
		robot();
}

/* Shade in object space. Project shared corners once. All models stay inside
 * a radius of 1.4 at a camera distance of 4, well clear of the near plane.
 */
const struct mesh *project_model(float yaw, float pitch, float zoom)
{
	float c = cosf(yaw), s = sinf(yaw), a = cosf(pitch), b = sinf(pitch);
	struct vec right = V(c, 0, s), up = V(b * s, a, -b * c), view = V(-s * a, b, c * a);
	struct vec light = plus(scale(right, -.46f), plus(scale(up, .72f), scale(view, .52f)));
	float f = 3.17f * zoom, fx = f * VIEW_H / VIEW_W;

	for (unsigned int i = 0; i < vertices; i++) {
		struct vec p = positions[i];
		float d = 4 - dot(view, p);

		projected[i] = (struct vertex){
			dot(right, p) * fx, -dot(up, p) * f, d - 2, d, 0
		};
	}
	output.count = 0;
	for (unsigned int i = 0; i < count; i++) {
		const struct face *face = &faces[i];
		uint32_t rgb = face->color;
		unsigned int k, rgba;
		float intensity;

		if (dot(face->normal, view) <= face->plane)
			continue;
		intensity = dot(face->normal, light);
		k = 126 + (unsigned int)(130 * (intensity > 0 ? intensity : 0));
		rgb = ((rgb & 0xff00ff) * k >> 8 & 0xff00ff) | ((rgb & 0xff00) * k >> 8 & 0xff00);
		rgba = swap_channels(rgb) | 0xff000000;
		for (int j = 0; j < 3; j++) {
			struct vertex *v = &output.points[output.count++];

			*v = projected[face->index[j]];
			v->rgba = rgba;
		}
	}
	return &output;
}
