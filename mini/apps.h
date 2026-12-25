/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_APPS_H
#define MINI_APPS_H

#include "draw.h"
#include "pe.h"

/* Window content sizes; mouse coordinates are relative to that content. */
#define GAME_W 510
#define GAME_H 360
#define TERM_W 644
#define TERM_H 426
#define FILES_W 656
#define FILES_H 406

#define IMPORT_W 634
#define IMPORT_H 397

void importer_open(void);
void importer_close(void);
bool importer_update(void);
void importer_click(int x, int y);
void importer_key(int key);
void importer_draw(struct rect area);

#define STUDIO_W 646
#define STUDIO_H 405

void studio_open(void);
void studio_suspend(void);
void studio_turn(int dx, int dy);
void studio_key(int key);
bool studio_click(int x, int y);
double studio_update(bool *dirty);
void studio_draw(struct rect area, bool partial, int clip_left);

void snake_open(void);
void snake_pause(void);
void snake_key(int key);
void snake_click(int x, int y);
bool snake_step(void);
double snake_wait(void);
void snake_draw(struct rect area);

void terminal_open(void);
void terminal_close(void);
bool terminal_active(void);
void terminal_watch(void);
char terminal_requested(void);
bool terminal_read(void);
void terminal_key(int key, int mods);
void terminal_char(wchar_t ch);
void terminal_scroll(int lines);
void terminal_draw(struct rect area, bool russian, bool partial);

void files_open(void);
bool files_reveal(const char *name);
const wchar_t *exe_hint(enum pe_type type);
void files_close(void);
int files_fd(void);
bool files_read(void);
bool files_may_close(void);
bool files_key(int key, int mods);
void files_char(wchar_t ch);
void files_click(int x, int y);
bool files_move(int x, int y);
void files_scroll(int lines);
void files_draw(struct rect area, bool russian, bool partial);

#endif
