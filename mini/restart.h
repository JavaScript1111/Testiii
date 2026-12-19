/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_RESTART_H
#define MINI_RESTART_H

#include "desktop.h"

void restart_open(void);
bool restart_visible(void);
enum desktop_action restart_key(int key);
enum desktop_action restart_click(int x, int y);
void restart_draw(void);

#endif
