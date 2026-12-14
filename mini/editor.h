/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_EDITOR_H
#define MINI_EDITOR_H

#include "draw.h"
#include "fileops.h"

enum editor_action { EDIT_NONE, EDIT_LEAVE, EDIT_SAVE };

bool editor_open(const char *path, const char *name, const struct document *doc);
void editor_exe(const char *path, const char *name, struct revision version);
void editor_close(void);
bool editor_active(void);
bool editor_dirty(void);
void editor_scroll(int lines);
void editor_char(wchar_t ch);
enum editor_action editor_key(int key, int mods);
enum editor_action editor_click(int x, int y);
void editor_save(struct file_request *request);
void editor_saved(const struct file_request *request, const struct revision *version);
bool editor_refresh(struct rect area, bool russian, const wchar_t *error);
void editor_draw(struct rect area, bool russian, const wchar_t *error);

#endif
