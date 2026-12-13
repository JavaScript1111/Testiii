/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FB_H
#define MINI_FB_H

#include <stdbool.h>
#include <stdint.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

/* Logical size of the panel; firmware can supply a larger framebuffer. */
#define WIDTH 800
#define HEIGHT 600
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

bool fb_attach(GLFWwindow *window);
void fb_present(const uint32_t frame[HEIGHT][WIDTH]);

#endif
