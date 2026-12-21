/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PROGRAM_H
#define MINI_PROGRAM_H

#include "session.h"
#include "draw.h"

void program_start(const struct program *app);
void program_close(void);
bool program_update(void);
bool program_click(int x, int y);
void program_key(int key, int mods);
void program_char(wchar_t ch);
void program_scroll(int steps);
bool program_refresh(struct rect area, bool russian);
void program_draw(struct rect area, bool russian, bool exe);

#endif
