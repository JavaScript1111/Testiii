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
	BGRX8_UNORM = 2, Z24X8_UNORM = 21, RGBA32_FLOAT = 31, R8_UNORM = 64, RGBA8_UNORM = 67,
};

#define POINTER_SIDE 32
#define POINTER_FIRST (3 * MAX_TRIANGLES)
#define VBO_BYTES ((POINTER_FIRST + POINTER_SIDE * POINTER_SIDE) * sizeof(struct vertex))

bool gpu_execute_mesh(const uint32_t *words, size_t bytes, bool scanout);
bool virgl_setup(int w, int h, uint32_t color, uint32_t depth, uint32_t vertices,
		 uint32_t front, const struct pointer_shape *pointer);
bool virgl_pointer(int x, int y);
bool virgl_draw(uint32_t vertices, const struct vertex *p, unsigned int count);

#endif
