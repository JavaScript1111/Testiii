/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_GPU_H
#define MINI_GPU_H

#include "fb.h"

enum gpu_backend { NO_DRM, VIRTIO_2D, VIRGL };

enum gpu_backend gpu_open(bool allow_3d);
void gpu_close(void);
bool gpu_present(const uint32_t frame[][MAX_WIDTH], int x, int y, int w, int h,
		 enum fb_op op, int src_x, int src_y);
bool gpu_flush(void);

#endif
