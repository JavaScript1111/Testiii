// SPDX-License-Identifier: GPL-2.0-only
/* A UTF-8 source editor. Positions are characters, the on-disk limit is
 * bytes. Tabs expand only for display. Never save a truncated preview.
 */
#include "editor.h"
#include "desktop.h"
#include "program.h"
#include <stdio.h>
#include <stdlib.h>
#include <wctype.h>

#define ROWS 14
#define COLS 54
#define CODE_BG 0x101c31
#define GUTTER 0x192b46
#define ACTIVE_LINE 0x213955
#define NUMBER 0x9eb3cd

static const struct rect save = { 402, 10, 116, 42 }, run = { 526, 10, 116, 42 };
static const struct rect cancel = { 128, 262, 175, 46 }, accept = { 348, 262, 182, 46 };
static const struct rect code = { 14, 62, 628, 300 };
struct code_cell {
	wchar_t ch;
	uint32_t ink;
	int caret;
};

static struct {
	enum { CLOSED, SOURCE, DISCARD, CONFIRM_ROOT, OUTPUT } mode;
	struct document saved;
	const char *path, *name;
	const wchar_t *note;
	wchar_t buf[TEXT_LIMIT + 1];
	int length, pos, top, left, row, col, lines;
	size_t bytes;
	bool runnable, lua, c, exe, dirty, all, run_after_save;
	bool painted, was_dirty, was_all, was_russian;
	int first, last;
	struct code_cell active[COLS];
	const wchar_t *old_note;
	bool had_error;
} edit;

static int advance(int col, wchar_t ch)
{
	return ch == '\t' ? col + 4 - col % 4 : col + 1;
}

static int position(int row, int col)
{
	int pos = 0, column = 0;

	while (row > 0 && pos < edit.length)
		if (edit.buf[pos++] == '\n')
			row--;
	while (pos < edit.length && edit.buf[pos] != '\n') {
		column = advance(column, edit.buf[pos]);
		if (column > col)
			break;
		pos++;
	}
	return pos;
}

static void locate(void)
{
	int row = 0, col = 0, old_row = edit.row, top = edit.top, left = edit.left;
	int lines = edit.lines;

	for (int i = 0; i <= edit.length; i++) {
		if (i == edit.pos) {
			edit.row = row;
			edit.col = col;
		}
		if (edit.buf[i] == '\n') {
			row++;
			col = 0;
		} else {
			col = advance(col, edit.buf[i]);
		}
	}
	edit.lines = row + 1;
	if (edit.row < edit.top)
		edit.top = edit.row;
	if (edit.row >= edit.top + ROWS)
		edit.top = edit.row - ROWS + 1;
	if (edit.col < edit.left)
		edit.left = edit.col;
	if (edit.col >= edit.left + COLS)
		edit.left = edit.col - COLS + 1;
	if (top != edit.top || left != edit.left || lines != edit.lines)
		edit.painted = false;
	if (old_row < edit.first)
		edit.first = old_row;
	if (edit.row < edit.first)
		edit.first = edit.row;
	if (old_row > edit.last)
		edit.last = old_row;
	if (edit.row > edit.last)
		edit.last = edit.row;
}

bool editor_active(void)
{
	return edit.mode != CLOSED;
}

bool editor_dirty(void)
{
	return edit.dirty;
}

void editor_close(void)
{
	program_close();
	explicit_bzero(&edit, sizeof(edit));
}

bool editor_open(const char *path, const char *name, const struct document *doc)
{
	const char *runtime = interpreter(name);
	size_t len;

	editor_close();
	len = mbstowcs(edit.buf, doc->text, ARRAY_SIZE(edit.buf));
	if (len > TEXT_LIMIT)
		return false;
	edit.mode = SOURCE;
	edit.path = path;
	edit.name = name;
	edit.saved = *doc;
	edit.length = len;
	edit.bytes = strlen(doc->text);
	edit.runnable = runtime != NULL;
	edit.lua = runtime && !strcmp(runtime, LUA_BIN);
	edit.c = runtime && !strcmp(runtime, WIN_APP);
	if (edit.c && desktop_root())
		edit.runnable = false;
	locate();
	return true;
}

static void launch(void)
{
	const struct program app = { edit.path, edit.name, &edit.saved };

	if (desktop_root() && (edit.c || edit.exe)) {
		edit.note = tr(UI_GUEST_EXE);
		return;
	}
	if (desktop_root() && edit.mode != CONFIRM_ROOT) {
		edit.mode = CONFIRM_ROOT;
		return;
	}
	program_start(&app);
	edit.mode = OUTPUT;
}

void editor_exe(const char *path, const char *name, struct revision version)
{
	editor_close();
	edit.exe = true;
	edit.path = path;
	edit.name = name;
	edit.saved.version = version;
	launch();
}

void editor_save(struct file_request *req)
{
	req->action = SAVE_TEXT;
	req->original = edit.saved;
	snprintf(req->path, sizeof(req->path), "%s", edit.path);
	snprintf(req->source, sizeof(req->source), "%s", edit.name);
	wcstombs(req->text, edit.buf, sizeof(req->text));
}

void editor_saved(const struct file_request *req, const struct revision *version)
{
	edit.saved.version = *version;
	memcpy(edit.saved.text, req->text, sizeof(edit.saved.text));
	edit.dirty = false;
	edit.note = tr(UI_SAVED);
	if (edit.run_after_save)
		launch();
}

static void remove_char(void)
{
	char data[MB_LEN_MAX];
	mbstate_t state = { 0 };

	if (edit.all) {
		edit.pos = edit.length = edit.bytes = 0;
		edit.buf[0] = 0;
		edit.all = false;
	} else if (edit.pos < edit.length) {
		edit.bytes -= wcrtomb(data, edit.buf[edit.pos], &state);
		wmemmove(&edit.buf[edit.pos], &edit.buf[edit.pos + 1], edit.length - edit.pos);
		edit.length--;
	} else {
		return;
	}
	edit.dirty = true;
}

void editor_char(wchar_t ch)
{
	char data[MB_LEN_MAX];
	mbstate_t state = { 0 };
	size_t n;

	if (edit.mode == OUTPUT) {
		program_char(ch);
		return;
	}
	if (edit.mode != SOURCE || (ch < 32 && ch != '\n' && ch != '\t'))
		return;
	n = wcrtomb(data, ch, &state);
	if (n > TEXT_LIMIT - (edit.all ? 0 : edit.bytes)) {
		edit.note = tr(UI_EDIT_LIMIT);
		return;
	}
	if (edit.all)
		remove_char();
	wmemmove(&edit.buf[edit.pos + 1], &edit.buf[edit.pos], edit.length - edit.pos + 1);
	edit.buf[edit.pos++] = ch;
	edit.length++;
	edit.bytes += n;
	edit.dirty = true;
	edit.note = NULL;
	locate();
}

void editor_scroll(int steps)
{
	if (edit.mode == OUTPUT) {
		program_scroll(steps);
	} else if (edit.mode == SOURCE) {
		edit.painted = false;
		edit.top -= steps;
		if (edit.top > edit.lines - ROWS)
			edit.top = edit.lines - ROWS;
		if (edit.top < 0)
			edit.top = 0;
	}
}

enum editor_action editor_key(int key, int mods)
{
	bool ctrl = mods & GLFW_MOD_CONTROL;
	int row = edit.row;

	if (edit.mode == OUTPUT) {
		if (key == GLFW_KEY_ESCAPE) {
			if (edit.exe)
				return EDIT_LEAVE;
			program_close();
			edit.mode = SOURCE;
		} else {
			program_key(key, mods);
		}
		return EDIT_NONE;
	}
	if (edit.mode != SOURCE) {
		if (key == GLFW_KEY_ESCAPE) {
			edit.mode = SOURCE;
		} else if (key == GLFW_KEY_ENTER) {
			if (edit.mode == DISCARD)
				return EDIT_LEAVE;
			launch();
		}
		return EDIT_NONE;
	}
	edit.note = NULL;
	if (key == GLFW_KEY_ESCAPE) {
		if (!edit.dirty)
			return EDIT_LEAVE;
		edit.mode = DISCARD;
	} else if (ctrl && (key == GLFW_KEY_S || (key == GLFW_KEY_ENTER && edit.runnable))) {
		edit.run_after_save = key == GLFW_KEY_ENTER;
		if (edit.dirty)
			return EDIT_SAVE;
		if (edit.run_after_save)
			launch();
		else
			edit.note = tr(UI_SAVED);
	} else if (ctrl && key == GLFW_KEY_A) {
		edit.all = true;
	} else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_TAB) {
		editor_char(key == GLFW_KEY_ENTER ? '\n' : '\t');
	} else if (key == GLFW_KEY_BACKSPACE || key == GLFW_KEY_DELETE) {
		if (key == GLFW_KEY_DELETE || edit.all || edit.pos) {
			if (!edit.all && key == GLFW_KEY_BACKSPACE)
				edit.pos--;
			remove_char();
		}
	} else {
		edit.all = false;
		switch (key) {
		case GLFW_KEY_LEFT:
			if (edit.pos)
				edit.pos--;
			break;
		case GLFW_KEY_RIGHT:
			if (edit.pos < edit.length)
				edit.pos++;
			break;
		case GLFW_KEY_HOME:
			edit.pos = ctrl ? 0 : position(row, 0);
			break;
		case GLFW_KEY_END:
			edit.pos = ctrl ? edit.length : position(row, INT_MAX);
			break;
		case GLFW_KEY_PAGE_UP:
		case GLFW_KEY_UP:
			row -= key == GLFW_KEY_UP ? 1 : ROWS;
			edit.pos = position(row < 0 ? 0 : row, edit.col);
			break;
		case GLFW_KEY_PAGE_DOWN:
		case GLFW_KEY_DOWN:
			row += key == GLFW_KEY_DOWN ? 1 : ROWS;
			edit.pos = position(row >= edit.lines ? edit.lines - 1 : row, edit.col);
			break;
		}
	}
	locate();
	return EDIT_NONE;
}

enum editor_action editor_click(int x, int y)
{
	if (edit.mode == OUTPUT) {
		if (program_click(x, y))
			return editor_key(GLFW_KEY_ESCAPE, 0);
	} else if (edit.mode != SOURCE) {
		if (contains(cancel, x, y))
			return editor_key(GLFW_KEY_ESCAPE, 0);
		if (contains(accept, x, y))
			return editor_key(GLFW_KEY_ENTER, 0);
	} else if (contains(save, x, y)) {
		return editor_key(GLFW_KEY_S, GLFW_MOD_CONTROL);
	} else if (contains(run, x, y) && edit.runnable) {
		return editor_key(GLFW_KEY_ENTER, GLFW_MOD_CONTROL);
	} else if (contains(code, x, y)) {
		int row = edit.top + (y - 71) / 20;
		int col = (x - 80) * fb_width / WIDTH;

		col = (col + (fb_width == WIDTH ? 5 : 6)) / (fb_width == WIDTH ? 10 : 13);
		edit.all = false;
		edit.pos = position(row, x < 80 ? 0 : col + edit.left);
		locate();
	}
	return EDIT_NONE;
}

static struct rect at(struct rect area, struct rect r)
{
	return RECT(area.x + r.x, area.y + r.y, r.w, r.h);
}

static bool starts_comment(int pos)
{
	if (edit.c)
		return edit.buf[pos] == '/' && edit.buf[pos + 1] == '/';
	if (!edit.lua)
		return edit.buf[pos] == '#';
	return (!pos && edit.buf[0] == '#' && edit.buf[1] == '!') ||
	       (edit.buf[pos] == '-' && edit.buf[pos + 1] == '-');
}

/* Even a one-character edit can recolor an entire string or comment.
 * Compare the styled cells, not just the old/new cursor positions.
 */
static void draw_line(int x, int cy, struct code_cell line[COLS], bool current, bool delta)
{
	int l = 0, r = COLS;

	if (current && !edit.all)
		line[edit.col - edit.left].caret = true;
	if (delta) {
		while (l < r && !memcmp(line + l, edit.active + l, sizeof(*line)))
			l++;
		while (l < r && !memcmp(line + r - 1, edit.active + r - 1, sizeof(*line)))
			r--;
		if (l == r)
			return;
		clear_cells(x, cy, l, r, ACTIVE_LINE);
	}
	for (int i = l; i < r; i++)
		if (line[i].ch || line[i].caret)
			cell(x, cy, i, line[i].ch, line[i].ink, line[i].caret);
	if (current)
		memcpy(edit.active, line, sizeof(edit.active));
	if (delta)
		present_cells(x, cy, l, r, 1);
}

static void draw_text(struct rect area, int first, int last, bool partial)
{
	int pos = position(first, 0);
	int top = area.y + 82 - CELL_ASCENT + (first - edit.top) * 20;
	struct rect dirty = RECT(area.x + 14, top, 628, (last - first + 1) * 20);
	bool delta = partial && first == last && first == edit.row && !edit.all;

	if (partial && !delta) {
		box(dirty, 0, CODE_BG);
		box(RECT(area.x + 22, dirty.y, 46, dirty.h), 0, GUTTER);
	} else if (!partial) {
		box(at(area, code), 8, CODE_BG);
		box(at(area, RECT(22, 62, 46, 300)), 0, GUTTER);
	}
	for (int i = first; i <= last && i < edit.lines; i++) {
		int cy = area.y + 82 + 20 * (i - edit.top), col = 0;
		bool current = i == edit.row, comment = false;
		wchar_t quote = 0, number[8];
		struct code_cell line[COLS] = { 0 };

		if (!delta) {
			if (current || edit.all)
				box(RECT(area.x + 68, cy - CELL_ASCENT, 569, 20), 0,
				    edit.all ? PRIMARY : ACTIVE_LINE);
			swprintf(number, ARRAY_SIZE(number), L"%d", i + 1);
			text(DETAIL, area.x + 62 - text_width(DETAIL, number), cy,
			     current ? WHITE : NUMBER, L"%ls", number);
		}
		for (; pos <= edit.length; pos++) {
			wchar_t ch = edit.buf[pos];
			uint32_t ink = INK;

			if (!ch || ch == '\n') {
				pos++;
				break;
			}
			if (edit.runnable && !edit.all) {
				if (!quote && starts_comment(pos))
					comment = true;
				if (comment) {
					ink = 0x96b6ca;
				} else if (quote || ch == '\'' || ch == '"') {
					ink = 0x80e7bc;
					if (!quote)
						quote = ch;
					else if (quote == ch && (!pos || edit.buf[pos - 1] != '\\'))
						quote = 0;
				} else if (iswdigit(ch)) {
					ink = 0xffc16e;
				}
			}
			if (col >= edit.left && col < edit.left + COLS && ch != '\t')
				line[col - edit.left] = (struct code_cell){ ch, ink, false };
			col = advance(col, ch);
		}
		draw_line(area.x + 80, cy, line, current, delta);
	}
	if (partial && !delta)
		present(dirty);
}

static void confirm(struct rect area)
{
	bool root = edit.mode == CONFIRM_ROOT;
	struct rect r = at(area, RECT(54, 86, 548, 260));

	box(r, 15, PAPER);
	center(BOLD, RECT(r.x, r.y + 16, r.w, 54), INK, tr(root ? UI_ROOT_RUN : UI_UNSAVED));
	value(SMALL, r.x + 32, r.y + 97, r.w - 64, INK, edit.name, false);
	text(DETAIL, r.x + 32, r.y + 140, RED, L"%ls", tr(root ? UI_ROOT_WARNING : UI_NO_UNDO));
	box(at(area, cancel), 9, CARD);
	center(SMALL, at(area, cancel), INK, tr(UI_CANCEL));
	box(at(area, accept), 9, DANGER);
	center(SMALL, at(area, accept), WHITE, tr(root ? UI_RUN : UI_DISCARD));
}

static void draw_status(struct rect area, const wchar_t *error, bool partial)
{
	int x = area.x, y = area.y;
	bool hint = !partial || error || edit.had_error || edit.note != edit.old_note;
	struct rect status = at(area, RECT(14, 364, hint ? 628 : 236, 32));

	if (partial)
		box(status, 0, CARD);
	if (error) {
		text(DETAIL, x + 16, y + 382, RED, L"%ls", error);
	} else {
		text(DETAIL, x + 16, y + 382, GRAY, tr(UI_EDIT_POS), edit.row + 1, edit.col + 1);
		if (hint) {
			enum message help = edit.runnable ? UI_EDIT_KEYS : UI_TEXT_KEYS;

			if (edit.c && !edit.runnable)
				help = UI_GUEST_EXE;
			text(DETAIL, x + 254, y + 382, edit.note ? BLUE : GRAY, L"%ls",
			     edit.note ? edit.note : tr(help));
		}
	}
	edit.old_note = edit.note;
	edit.had_error = error != NULL;
	if (partial)
		present(status);
}

static void painted(bool russian)
{
	edit.painted = true;
	edit.was_dirty = edit.dirty;
	edit.was_all = edit.all;
	edit.was_russian = russian;
	edit.first = INT_MAX;
	edit.last = -1;
}

/* Retain the toolbar, gutter and unchanged lines across key events. */
bool editor_refresh(struct rect area, bool russian, const wchar_t *error)
{
	if (edit.mode == OUTPUT)
		return program_refresh(area, russian);
	if (edit.mode != SOURCE || !edit.painted || edit.was_dirty != edit.dirty ||
	    edit.was_all != edit.all || edit.was_russian != russian)
		return false;
	if (edit.first <= edit.last) {
		if (edit.first < edit.top || edit.last >= edit.top + ROWS)
			return false;
		draw_text(area, edit.first, edit.last, true);
	}
	draw_status(area, error, true);
	painted(russian);
	return true;
}

void editor_draw(struct rect area, bool russian, const wchar_t *error)
{
	int x = area.x, y = area.y;

	edit.painted = false;
	if (edit.dirty)
		text(BOLD, x + 69, y + 31, BLUE, L"*");
	value(SMALL, x + 86, y + 31, 230, INK, edit.name, false);
	if (edit.mode == OUTPUT) {
		program_draw(area, russian, edit.exe);
		return;
	}
	if (edit.mode != SOURCE) {
		confirm(area);
		return;
	}
	text(DETAIL, x + 333, y + 31, GRAY, russian ? tr(UI_RU_KEYS) : L"EN  F8");
	box(at(area, save), 9, edit.runnable ? PAPER : PRIMARY);
	center(DETAIL, at(area, save), edit.runnable ? INK : WHITE, tr(UI_SAVE));
	if (edit.runnable) {
		box(at(area, run), 9, PRIMARY);
		center(SMALL, at(area, run), WHITE, tr(edit.c ? UI_BUILD_EXE : UI_RUN));
	}
	draw_text(area, edit.top, edit.top + ROWS - 1, false);
	draw_status(area, error, false);
	painted(russian);
}
