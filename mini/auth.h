/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_AUTH_H
#define MINI_AUTH_H

#include <stdbool.h>
#include <wchar.h>

/* Restore an existing login, never a running process. A VM memory page
 * can track role changes even across a kernel reboot. Otherwise save only
 * on a confirmed userspace restart and consume the record on startup.
 */
bool auth_resume(void);
bool auth_retained(void);
bool auth_save(bool root);

bool auth_visible(void);
void auth_open(void);
void auth_cancel(void);
void auth_char(wchar_t ch);
void auth_key(int key);
void auth_click(int x, int y);
void auth_draw(bool full);
int auth_fd(void);
/* A completed check may change the dialog without granting access. */
bool auth_update(bool *granted);

#endif
