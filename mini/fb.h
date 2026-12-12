/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FB_H
#define MINI_FB_H

#include <stdint.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

/* SeaBIOS VBE mode 0x143, selected by vga=0x343. */
#define WIDTH 800
#define HEIGHT 600
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

uint32_t *fb_attach(GLFWwindow *window);

#endif
