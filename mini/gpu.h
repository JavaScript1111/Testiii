/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_GPU_H
#define MINI_GPU_H

#include "fb.h"

enum gpu_backend { NO_DRM, VIRTIO_2D, VIRGL };
enum gl_device { GL_UNKNOWN, GL_CPU, GL_GPU };

bool gpu_required(void);
enum gl_device gpu_device(void);
const char *gpu_name(void);

enum gpu_backend gpu_open(bool allow_3d);
void gpu_close(void);
bool gpu_present(const uint32_t *src, int x, int y, int w, int h,
		 enum fb_op op, int src_x, int src_y);
bool gpu_flush(void);
struct mesh;
struct pointer_shape {
	int width, height;
	const unsigned char *outline, *fill;
};
bool gpu_mesh(const struct mesh *mesh, int w, int h, const struct pointer_shape *pointer);

#endif
