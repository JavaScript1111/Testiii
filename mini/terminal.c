// SPDX-License-Identifier: GPL-2.0-only
/* A bounded VT-style display for an actual interactive BusyBox ash session. */
#include "apps.h"
#include "session.h"
#include "desktop.h"
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#define COLS 60
#define ROWS 18
#define HISTORY 128

struct character {
	wchar_t ch;
	uint32_t ink;
};

static struct session shell = SESSION_INIT;
static const wchar_t *notice;
static wchar_t detail[96];
static struct {
	struct character lines[ROWS + HISTORY][COLS];
	int row, col, start, history, offset;
	uint32_t ink;
	mbstate_t utf8;
	enum { PLAIN, ESCAPE, CSI, OSC, OSC_ESC } parser;
	int args[8], last;
	bool ignore;
} vt;

static int clamp(int n, int max)
{
	return n < 0 ? 0 : n > max ? max : n;
}

/* A negative row indexes scrollback. Only clear the line being recycled. */
static struct character *line_at(int row)
{
	int n = ROWS + HISTORY;

	return vt.lines[(vt.start + row + n) % n];
}

static void newline(void)
{
	if (vt.row < ROWS - 1) {
		vt.row++;
		return;
	}
	vt.start = (vt.start + 1) % (ROWS + HISTORY);
	vt.history = clamp(vt.history + 1, HISTORY);
	if (vt.offset)
		vt.offset = clamp(vt.offset + 1, vt.history);
	memset(line_at(vt.row), 0, sizeof(vt.lines[0]));
}

static void colors(void)
{
	static const uint32_t palette[] = {
		0x8995b2, 0xff7779, 0x67e798, 0xffcf77, 0x81aaff, 0xe6aaff, 0x61d9ed, 0xe6ebff,
		0xa1b0cb, 0xff8996, 0x84f9b8, 0xffdf89, 0x9cbbff, 0xeeadff, 0x8eeeff, WHITE
	};

	for (int i = 0; i <= vt.last; i++) {
		int code = vt.args[i];

		if (!code || code == 39)
			vt.ink = WHITE;
		else if (code >= 30 && code <= 37)
			vt.ink = palette[code - 30];
		else if (code >= 90 && code <= 97)
			vt.ink = palette[code - 90 + 8];
	}
}

/* The editing sequences emitted by ash, plus the usual clear and color
 * commands. Ignore unsupported commands; output never triggers input or I/O.
 */
static void control(unsigned char command)
{
	int mode = vt.args[0], count = mode ? mode : 1;
	int x = clamp(vt.col, COLS - 1);

	switch (command) {
	case 'A':
		vt.row = clamp(vt.row - count, ROWS - 1);
		break;
	case 'B':
		vt.row = clamp(vt.row + count, ROWS - 1);
		break;
	case 'C':
		vt.col = clamp(x + count, COLS - 1);
		break;
	case 'D':
		vt.col = clamp(x - count, COLS - 1);
		break;
	case 'G':
		vt.col = clamp(count - 1, COLS - 1);
		break;
	case 'f':
	case 'H':
		vt.row = clamp(count - 1, ROWS - 1);
		vt.col = clamp(vt.args[1] - 1, COLS - 1);
		break;
	case 'K':
	case 'J':
		for (int y = 0; y < ROWS; y++) {
			if (command == 'K' && y != vt.row)
				continue;
			for (int i = 0; i < COLS; i++) {
				int pos = (y - vt.row) * COLS + i - x;

				if (mode == 2 || (!mode && pos >= 0) || (mode == 1 && pos <= 0))
					line_at(y)[i].ch = 0;
			}
		}
		break;
	case 'm':
		colors();
		break;
	}
}

static void escape(unsigned char c)
{
	int *value = &vt.args[vt.last];

	if (vt.parser == ESCAPE) {
		vt.parser = c == '[' ? CSI : c == ']' ? OSC : PLAIN;
		vt.ignore = false;
		vt.last = 0;
		memset(vt.args, 0, sizeof(vt.args));
	} else if (vt.parser == OSC || vt.parser == OSC_ESC) {
		if (c == '\a' || (vt.parser == OSC_ESC && c == '\\'))
			vt.parser = PLAIN;
		else
			vt.parser = c == 27 ? OSC_ESC : OSC;
	} else if (c >= 0x40 && c <= 0x7e) {
		if (!vt.ignore)
			control(c);
		vt.parser = PLAIN;
	} else if (c >= '0' && c <= '9' && *value < 1000) {
		*value = *value * 10 + c - '0';
	} else if (c == ';' && vt.last < (int)ARRAY_SIZE(vt.args) - 1) {
		vt.last++;
	} else {
		vt.ignore = true;
	}
}

static void consume(unsigned char c)
{
	wchar_t ch;
	size_t n;

	if (vt.parser != PLAIN) {
		escape(c);
		return;
	}
	if (c < 32 || c == 127) {
		vt.utf8 = (mbstate_t){ 0 };
		switch (c) {
		case 27:
			vt.parser = ESCAPE;
			break;
		case '\r':
			vt.col = 0;
			break;
		case '\n':
			newline();
			break;
		case '\b':
			vt.col = clamp(vt.col - 1, COLS - 1);
			break;
		case '\t':
			vt.col = clamp((vt.col / 8 + 1) * 8, COLS - 1);
			break;
		}
		return;
	}
	n = mbrtowc(&ch, (const char *)&c, 1, &vt.utf8);
	if (n == (size_t)-2)
		return;
	if (n == (size_t)-1) {
		vt.utf8 = (mbstate_t){ 0 };
		ch = L'?';
	}
	if (vt.col == COLS) {
		vt.col = 0;
		newline();
	}
	line_at(vt.row)[vt.col++] = (struct character){ ch, vt.ink };
}

void terminal_open(void)
{
	const struct winsize tty = { .ws_row = ROWS, .ws_col = COLS };

	memset(&vt, 0, sizeof(vt));
	vt.ink = WHITE;
	notice = NULL;
	if (!session_start(&shell, &tty, desktop_root())) {
		describe_failure(detail, ARRAY_SIZE(detail), errno, 0);
		notice = tr(UI_TERM_FAILED);
	}
}

void terminal_close(void)
{
	session_stop(&shell);
	explicit_bzero(&vt, sizeof(vt));
}

bool terminal_active(void)
{
	return shell.fd >= 0;
}

void terminal_watch(void)
{
	fb_watch(WATCH_PTY, shell.fd);
	fb_watch(WATCH_SHELL, shell.pidfd);
	fb_watch(WATCH_REQUEST, shell.request);
}

bool terminal_requested(void)
{
	char buf[64];
	ssize_t n;

	if (shell.request < 0)
		return false;
	n = read(shell.request, buf, sizeof(buf));
	if (!n) {
		close(shell.request);
		shell.request = -1;
	}
	return n > 0 && memchr(buf, 's', n);
}

bool terminal_read(void)
{
	unsigned char buf[4096];
	ssize_t n;

	if (shell.fd < 0)
		return false;
	/* Bound work per input cycle even for continuous output. */
	n = read(shell.fd, buf, sizeof(buf));
	if (n < 0 && (errno == EAGAIN || errno == EINTR) && !session_ended(&shell))
		return false;
	if (n <= 0 || (desktop_root() && session_ended(&shell))) {
		int status = session_stop(&shell);

		notice = tr(UI_TERM_ENDED);
		if (status) {
			describe_failure(detail, ARRAY_SIZE(detail), 0, status);
			notice = detail;
		}
	} else {
		for (ssize_t i = 0; i < n; i++)
			consume(buf[i]);
	}
	return true;
}

void terminal_scroll(int lines)
{
	vt.offset = clamp(vt.offset + lines, vt.history);
}

static void send_input(const char *data, size_t len)
{
	if (shell.fd < 0)
		return;
	vt.offset = 0;
	notice = write(shell.fd, data, len) == (ssize_t)len ? NULL : tr(UI_TERM_INPUT);
}

void terminal_char(wchar_t ch)
{
	char data[MB_LEN_MAX];
	mbstate_t state = { 0 };
	size_t n = wcrtomb(data, ch, &state);

	if (n != (size_t)-1)
		send_input(data, n);
}

void terminal_key(int key, int mods)
{
	static const char *const seq[] = {
		[GLFW_KEY_ENTER] = "\r",
		[GLFW_KEY_BACKSPACE] = "\177",
		[GLFW_KEY_TAB] = "\t",
		[GLFW_KEY_UP] = "\033[A",
		[GLFW_KEY_DOWN] = "\033[B",
		[GLFW_KEY_RIGHT] = "\033[C",
		[GLFW_KEY_LEFT] = "\033[D",
		[GLFW_KEY_HOME] = "\033[H",
		[GLFW_KEY_END] = "\033[F",
		[GLFW_KEY_DELETE] = "\033[3~",
	};

	if (key == GLFW_KEY_PAGE_UP || key == GLFW_KEY_PAGE_DOWN) {
		terminal_scroll(key == GLFW_KEY_PAGE_UP ? ROWS - 2 : 2 - ROWS);
		return;
	}
	if (shell.fd < 0) {
		if (key == GLFW_KEY_ENTER)
			terminal_open();
		return;
	}
	if ((mods & GLFW_MOD_CONTROL) && key >= GLFW_KEY_A && key <= GLFW_KEY_Z) {
		terminal_char(key - GLFW_KEY_A + 1);
		return;
	}
	if ((unsigned int)key < ARRAY_SIZE(seq) && seq[key])
		send_input(seq[key], strlen(seq[key]));
}

void terminal_draw(struct rect area, bool russian)
{
	int x = area.x, y = area.y;
	struct rect layout = RECT(x + TERM_W - 100, y + 390, 82, 28);

	box(RECT(x + 1, y + 1, TERM_W - 2, 380), 0, BLACK);
	for (int j = 0; j < ROWS; j++) {
		const struct character *line = line_at(j - vt.offset);

		for (int i = 0; i < COLS; i++) {
			bool caret = !vt.offset && shell.fd >= 0 && vt.row == j &&
				i == clamp(vt.col, COLS - 1);

			if (line[i].ch || caret)
				cell(x + 17, y + 21 + 20 * j, i, line[i].ch, line[i].ink, caret);
		}
	}
	if (notice == tr(UI_TERM_FAILED)) {
		text(MONO, x + 18, y + 28, WHITE, L"" SHELL_PATH);
		text(MONO, x + 18, y + 56, WHITE, L"%ls", detail);
	}
	if (vt.history) {
		int top = (vt.history - vt.offset) * 320 / vt.history;

		box(RECT(x + TERM_W - 9, y + 10 + top, 4, 40), 2, 0x909090);
	}
	box(RECT(x + 12, y + 383, TERM_W - 24, 38), 0, WHITE);
	if (notice)
		text(DETAIL, x + 18, y + 404, RED, L"%ls%ls", notice,
		     shell.fd < 0 ? tr(UI_RESTART) : L"");
	else
		text(DETAIL, x + 18, y + 404, GRAY, tr(UI_TERM_HINT));
	box(layout, 7, MIST);
	center(DETAIL, layout, INK, russian ? tr(UI_RU_KEYS) : L"EN  F8");
}
