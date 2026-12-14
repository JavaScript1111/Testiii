/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_MESH_H
#define MINI_MESH_H

#include <stdint.h>
#include <stdbool.h>

/* Homogeneous clip coordinates, y down, and a flat RGBA8 material per
 * triangle. Both renderers consume this same bounded stream. No commands
 * or shader text from external files are sent to the DRM device.
 */
#define VIEW_W 425
#define VIEW_H 325
#define SKY 0x101b39
#define MAX_TRIANGLES 1536

struct vertex {
	float x, y, z, w;
	uint32_t rgba;
};

struct mesh {
	unsigned int count;
	struct vertex points[3 * MAX_TRIANGLES];
};

static inline uint32_t swap_channels(uint32_t color)
{
	return (color & 255) << 16 | (color & 0xff00) | (color >> 16 & 255);
}

struct coverage {
	int left, top, right, bottom;
};

struct coverage rasterize(uint32_t *dst, int width, int height, const struct mesh *mesh,
			   bool partial);

#endif
