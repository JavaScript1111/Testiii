/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FB_H
#define MINI_FB_H

#include <stdbool.h>
#include <stdint.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

/* Layout units, and the largest native set of font and icon masks. */
#define WIDTH 800
#define HEIGHT 600
#define MAX_WIDTH 1024
#define MAX_HEIGHT 768
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

extern int fb_width, fb_height;

enum watch { WATCH_PTY, WATCH_SHELL, WATCH_REQUEST, WATCH_AUTH, WATCH_FILES, WATCH_COUNT };

bool fb_attach(GLFWwindow *window, int wake_fd);
void fb_watch(enum watch source, int fd);
void fb_present(const uint32_t frame[][MAX_WIDTH], int x, int y, int w, int h);

#endif
