/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_WEB_H
#define MINI_WEB_H

#include "draw.h"

/* Window content size, matching positions[BROWSER] in desktop.c. */
#define WEB_W 640
#define WEB_H 420

void web_key(int key, int mods);
void web_char(wchar_t ch);
void web_scroll(int steps);
void web_click(int x, int y);
void web_draw(struct rect area);
/* Fullscreen: page only, no address bar or status line. */
void web_fullscreen(bool on);
/* Drain the fetch pipe; true when the page state changed. */
bool web_read(void);
int web_fd(void);
void web_close(void);
/* Frame-driven watchdog for a hung fetch; true when it fired. */
bool web_tick(void);

#endif
