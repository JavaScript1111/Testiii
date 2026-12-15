/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_VIRGL_H
#define MINI_VIRGL_H

#include "mesh.h"
#include "gpu.h"
#include <stdbool.h>
#include <stddef.h>

/* Small VirGL v1 encoder. The KMS adapter owns the context and buffers.
 * Format ids from virgl_hw.h; use the same ids for surfaces and storage.
 */
enum virgl_format {
	BGRX8_UNORM = 2, Z24X8_UNORM = 21, RGB32_FLOAT = 30, R8_UNORM = 64, RGBA8_UNORM = 67,
};

struct vertex {
	struct vec position, normal;
	uint32_t rgba;
};

#define POINTER_SIDE 32
#define POINTER_FIRST (3 * MAX_TRIANGLES)
#define VBO_BYTES ((POINTER_FIRST + POINTER_SIDE * POINTER_SIDE) * sizeof(struct vertex))
#define PROBE_RGB 0x764020

/* Wire prefix of virgl_caps_v2 through GL_RENDERER. The host can
 * return less on older versions, so the caller zeroes the whole prefix.
 */
struct virgl_caps {
	uint32_t max_version, reserved[173];
	char renderer[64];
};

enum gl_device virgl_device(const struct virgl_caps *caps, char name[64]);
bool gpu_commands(const uint32_t *words, size_t bytes);
bool virgl_setup(int w, int h, uint32_t color, uint32_t depth, uint32_t vertices,
		 uint32_t front, const struct pointer_shape *pointer);
bool virgl_pointer(int x, int y);
bool virgl_draw(uint32_t vertices, const struct mesh *mesh);

#endif
