/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_MESH_H
#define MINI_MESH_H

#include <stdint.h>
#include <stdbool.h>

#define VIEW_W 425
#define VIEW_H 325
#define SKY 0x101b39
#define MAX_TRIANGLES 1536

struct vec {
	float x, y, z;
};

static inline float dot(struct vec a, struct vec b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

struct triangle {
	struct vec normal;
	float plane;
	uint32_t color;
	uint16_t index[3];
};

/* Rows of the object-to-clip matrix (Y down), then directional light
 * in object space and ambient intensity. This is the entire frame update.
 */
struct vec4 {
	struct vec xyz;
	float w;
};

struct transform {
	struct vec4 x, y, z, w, light;
};

/* Geometry is immutable for each built-in model ID. Only the transform
 * changes while turning the model. No client-supplied vertices or shaders.
 */
struct mesh {
	unsigned int id, count, vertices;
	struct transform transform;
	struct vec positions[3 * MAX_TRIANGLES];
	struct triangle faces[MAX_TRIANGLES];
};

struct coverage {
	int left, top, right, bottom;
};

struct coverage rasterize(uint32_t *dst, int width, int height, const struct mesh *mesh,
			   bool partial);

#endif
