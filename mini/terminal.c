// SPDX-License-Identifier: GPL-2.0-only
/* A bounded VT-style display for an actual interactive BusyBox ash session. */
#include "apps.h"
#include "clients/api.h"
#include "session.h"
#include "desktop.h"
#include "vt.h"
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

static struct vt vt;
static struct session shell = SESSION_INIT;
static const wchar_t *notice;
static wchar_t detail[96];

void terminal_open(void)
{
	const struct winsize tty = { .ws_row = MAX_ROWS, .ws_col = COLS };
	const struct app_reply *r = client_send(TERMINAL, (struct app_event){
		.kind = OPEN_WINDOW, .tty = { .cols = COLS, .rows = MAX_ROWS }
	});

	if (!r || r->action != TTY_OPEN) {
		client_close(TERMINAL);
		return;
	}
	vt_init(&vt, MAX_ROWS);
	notice = NULL;
	if (!session_start(&shell, &tty, desktop_root(), NULL)) {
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

char terminal_requested(void)
{
	char buf[64];
	ssize_t n;

	if (shell.request < 0)
		return 0;
	n = read(shell.request, buf, sizeof(buf));
	if (!n) {
		close(shell.request);
		shell.request = -1;
	}
	for (ssize_t i = 0; i < n; i++)
		if (buf[i] == 'o' || buf[i] == 'f')
			return buf[i];
	return 0;
}

bool terminal_read(void)
{
	unsigned char buf[4096];

	if (shell.fd < 0)
		return false;
	/* Drain a burst without a poll per packet, but bound work before
	 * returning to the input loop even for continuous output.
	 */
	for (int i = 0; i < 4; i++) {
		ssize_t n = read(shell.fd, buf, sizeof(buf));

		if (n < 0 && (errno == EAGAIN || errno == EINTR) && !session_ended(&shell))
			return i != 0;
		if (n <= 0 || (desktop_root() && session_ended(&shell))) {
			int status = session_stop(&shell);

			notice = tr(UI_TERM_ENDED);
			if (status) {
				describe_failure(detail, ARRAY_SIZE(detail), 0, status);
				notice = detail;
			}
			break;
		}
		vt_write(&vt, buf, n);
		if (n < 512)
			break;
	}
	return true;
}

void terminal_scroll(int lines)
{
	vt_scroll(&vt, lines);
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
	const struct app_reply *r = client_send(TERMINAL, (struct app_event){
		.kind = KEY, .key = key,
		.tty = { COLS, MAX_ROWS, mods & GLFW_MOD_CONTROL, shell.fd >= 0 }
	});

	if (!r)
		return;
	if (r->action == TTY_OPEN && shell.fd < 0 && key == GLFW_KEY_ENTER) {
		terminal_open();
	} else if (r->action == TTY_SCROLL && r->value >= -MAX_ROWS && r->value <= MAX_ROWS) {
		terminal_scroll(r->value);
	} else if (r->action == TTY_SEND) {
		const char *seq = r->sequence;
		size_t n = strnlen(seq, sizeof(r->sequence));

		/* Allow one control key or one cursor sequence, never a
		 * client-provided string of printable terminal input.
		 */
		if ((n == 1 && ((unsigned char)*seq < 32 || *seq == 127)) ||
		    (n == 3 && !memcmp(seq, "\033[", 2) && strchr("ABCDFH", seq[2])) ||
		    (n == 4 && !memcmp(seq, "\033[3~", 4)))
			send_input(seq, n);
	}
}

void terminal_draw(struct rect area, bool russian, bool partial)
{
	static bool last_layout;
	static const wchar_t *last_notice;
	int x = area.x, y = area.y;
	struct rect layout = RECT(x + TERM_W - 100, y + 390, 82, 28);
	bool full = !partial || notice != last_notice || notice == tr(UI_TERM_FAILED);

	vt_draw(&vt, RECT(x + 1, y + 1, TERM_W - 2, 380), shell.fd >= 0, !full);
	if (!full && russian == last_layout)
		return;
	last_notice = notice;
	last_layout = russian;
	if (notice == tr(UI_TERM_FAILED)) {
		text(MONO, x + 18, y + 28, WHITE, L"" SHELL_PATH);
		text(MONO, x + 18, y + 56, WHITE, L"%ls", detail);
	}
	box(RECT(x + 12, y + 383, TERM_W - 24, 38), 0, CARD);
	if (notice)
		text(DETAIL, x + 18, y + 404, RED, L"%ls%ls", notice,
		     shell.fd < 0 ? tr(UI_RESTART) : L"");
	else
		text(DETAIL, x + 18, y + 404, GRAY, tr(UI_TERM_HINT));
	button_label(layout, 7, NORMAL_BUTTON, DETAIL, russian ? tr(UI_RU_KEYS) : L"EN  F8");
	if (partial)
		present(full ? area : layout);
}
