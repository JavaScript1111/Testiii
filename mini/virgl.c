// SPDX-License-Identifier: GPL-2.0-only
/* VirGL v1 command stream (virgl_protocol.h, virgl_hw.h). All objects and
 * command sizes are fixed here. Only vertex data changes during rotation.
 */
#include "virgl.h"
#include <string.h>

#define CMD(op, type, len) ((op) | ((type) << 8) | ((len) << 16))
#define CREATE(type, len) CMD(1, type, len)
#define BIND(type) CMD(2, type, 1)

enum object { BLEND = 1, RASTER = 2, DSA = 3, SHADER = 4, ELEMENTS = 5, SURFACE = 8 };
enum handle {
	TARGET = 1, ZBUF, VS, FS, ATTRIBUTES, OPAQUE, DEPTH_TEST, FILL, SCANOUT, NO_DEPTH
};

static unsigned int points;
static uint32_t view_x, view_y;

_Static_assert(sizeof(struct vertex) == 20, "Expected four floats and one packed color");

static uint32_t bits(float f)
{
	uint32_t word;

	memcpy(&word, &f, sizeof(word));
	return word;
}

static bool shader(uint32_t handle, uint32_t stage, const char *text)
{
	uint32_t bytes = strlen(text) + 1, words = (bytes + 3) / 4;
	uint32_t cmd[64] = {
		CREATE(SHADER, 5 + words), handle, stage, bytes, 64, 0,
	};

	if (words > 64 - 6)
		return false;
	memcpy(cmd + 6, text, bytes);
	return gpu_execute_mesh(cmd, (6 + words) * 4, false);
}

/* Cache the cursor in the unused end of the vertex buffer. Keep the
 * antialiased white fill over a solid black silhouette, like a hardware
 * pointer. Blending a translucent outline with the changing scene leaves
 * a tinted fringe that cannot be neutralized without sampling the scene.
 * Only the viewport translation changes when the pointer moves.
 */
static bool upload_pointer(uint32_t vertices, const struct pointer_shape *shape)
{
	static uint32_t cmd[12 + POINTER_SIDE * POINTER_SIDE * 5];
	uint32_t header[] = {
		0, vertices, 0, 0, 0, 0, POINTER_FIRST * sizeof(struct vertex), 0, 0, 0, 1, 1,
	};
	unsigned int bytes;

	if (shape->width > POINTER_SIDE || shape->height > POINTER_SIDE)
		return false;
	points = 0;
	for (int y = 0; y < shape->height; y++) {
		for (int x = 0; x < shape->width; x++) {
			int i = y * shape->width + x;
			unsigned int gray = shape->fill[i];
			struct vertex v;

			if (shape->outline[i] < 128 && gray < 128)
				continue;
			v = (struct vertex){
				(2 * x + 1.f) / POINTER_SIDE - 1, (2 * y + 1.f) / POINTER_SIDE - 1,
				0, 1, 0xff000000 | gray * 0x010101
			};
			memcpy(cmd + 12 + 5 * points++, &v, sizeof(v));
		}
	}
	bytes = points * sizeof(struct vertex);
	header[0] = CMD(9, 0, 11 + bytes / 4);
	header[4] = header[9] = bytes;
	memcpy(cmd, header, sizeof(header));
	return points && gpu_execute_mesh(cmd, sizeof(header) + bytes, false);
}

bool virgl_pointer(int x, int y)
{
	float half = POINTER_SIDE * .5f;
	uint32_t s = bits(half), z = bits(.5f);
	uint32_t cmd[] = {
		CMD(5, 0, 3), 1, 0, SCANOUT,
		CMD(4, 0, 7), 0, s, s, z, bits(x + half), bits(y + half), z,
		BIND(DSA), NO_DEPTH,
		CMD(8, 0, 12), POINTER_FIRST, points, 0, 0, 1, 0, 0, 0, 0,
		POINTER_FIRST, POINTER_FIRST + points - 1, 0,
		/* Keep both the scene texture and the depth attachment cursor-free. */
		CMD(5, 0, 3), 1, ZBUF, TARGET,
		CMD(4, 0, 7), 0, view_x, view_y, z, view_x, view_y, z,
		BIND(DSA), DEPTH_TEST,
	};

	return gpu_execute_mesh(cmd, sizeof(cmd), true);
}

bool virgl_setup(int w, int h, uint32_t color, uint32_t depth, uint32_t vertices,
		 uint32_t front, const struct pointer_shape *pointer)
{
	/* Projection, lighting and backface culling are shared with software.
	 * The host handles perspective division, clipping, raster and depth.
	 */
	const char *vs = "VERT\nDCL IN[0..1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
			 "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
	const char *fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\n"
			 "MOV OUT[0], IN[0]\nEND\n";
	uint32_t x = bits(w * .5f), y = bits(h * .5f), z = bits(.5f);
	uint32_t setup[] = {
		CREATE(SURFACE, 5), SCANOUT, front, BGRX8_UNORM, 0, 0,
		CREATE(DSA, 5), NO_DEPTH, 0, 0, 0, 0,
		CREATE(SURFACE, 5), TARGET, color, BGRX8_UNORM, 0, 0,
		CREATE(SURFACE, 5), ZBUF, depth, Z24X8_UNORM, 0, 0,
		CMD(5, 0, 3), 1, ZBUF, TARGET,
		CMD(4, 0, 7), 0, x, y, z, x, y, z,
		CREATE(ELEMENTS, 9), ATTRIBUTES,
		0, 0, 0, RGBA32_FLOAT,
		offsetof(struct vertex, rgba), 0, 0, RGBA8_UNORM,
		BIND(ELEMENTS), ATTRIBUTES,
		CMD(6, 0, 3), sizeof(struct vertex), 0, vertices,
		CREATE(BLEND, 11), OPAQUE, 0, 0, 15 << 27, 0, 0, 0, 0, 0, 0, 0,
		BIND(BLEND), OPAQUE,
		CREATE(DSA, 5), DEPTH_TEST, 1 | 2 | (1 << 2), 0, 0, 0, /* LESS + write */
		BIND(DSA), DEPTH_TEST,
		CREATE(RASTER, 9), FILL, 2 | (3 << 29), bits(1), 0, 0, bits(1), 0, 0, 0,
		BIND(RASTER), FILL,
		CMD(31, 0, 2), VS, 0, CMD(31, 0, 2), FS, 1,
	};

	view_x = x;
	view_y = y;
	return shader(VS, 0, vs) && shader(FS, 1, fs) &&
	       gpu_execute_mesh(setup, sizeof(setup), true) && upload_pointer(vertices, pointer);
}

bool virgl_draw(uint32_t vertices, const struct vertex *p, unsigned int count)
{
	/* CLEAR color + double-precision depth 1, RESOURCE_INLINE_WRITE the
	 * vertices, DRAW_VBO non-indexed TRIANGLES. No mapped VBO or per-face
	 * ioctls; this submission also owns the vertex data until consumed.
	 */
	unsigned int bytes = count * sizeof(*p);
	uint32_t header[] = {
		CMD(7, 0, 8), 5, bits((SKY >> 16) / 255.f), bits((SKY >> 8 & 255) / 255.f),
		bits((SKY & 255) / 255.f), bits(1), 0, 0x3ff00000, 0,
		CMD(9, 0, 11 + bytes / 4), vertices, 0, 0, bytes, 0, 0, 0, 0, bytes, 1, 1,
	};
	uint32_t draw[] = { CMD(8, 0, 12), 0, count, 4, 0, 1, 0, 0, 0, 0, 0, count - 1, 0 };
	static uint32_t cmd[(sizeof(header) + 3 * MAX_TRIANGLES * sizeof(*p) + sizeof(draw)) / 4];
	unsigned int end = sizeof(header) + bytes;

	if (!count || count > 3 * MAX_TRIANGLES || count % 3)
		return false;
	memcpy(cmd, header, sizeof(header));
	memcpy(cmd + sizeof(header) / 4, p, bytes);
	memcpy(cmd + end / 4, draw, sizeof(draw));
	return gpu_execute_mesh(cmd, end + sizeof(draw), false);
}
