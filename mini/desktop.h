/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_DESKTOP_H
#define MINI_DESKTOP_H

#include "network.h"
#include "clients/api.h"
#include <sys/utsname.h>
#include <wchar.h>

enum desktop_action { DESK_NONE, DESK_NETWORK, DESK_POWER, DESK_RESTART, DESK_REBOOT };

void desktop_request(enum item app);
enum desktop_action desktop_pending(void);
int desktop_icon(enum item app);
enum desktop_action desktop_key(int key, int mods);
bool desktop_russian(void);
bool desktop_root(void);
/* Browser fullscreen: the whole screen, exit button in the corner. */
void desktop_browser_fullscreen(void);
/* True while a window grow animation runs: clients defer re-layout
 * to the final size instead of wrapping at every intermediate width. */
bool desktop_growing(void);
void desktop_init(void);
void desktop_background(void);
void desktop_char(wchar_t code);
void desktop_scroll(int steps);
double desktop_update(bool visible);
void desktop_shutdown(void);
enum desktop_action desktop_click(int x, int y, bool pressed);
void desktop_move(int x, int y);
void desktop_draw(const struct network *net, const struct utsname *system, bool full);

#endif
