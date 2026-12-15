// SPDX-License-Identifier: GPL-2.0-only
/* App window embedded in Files. Its child cannot draw above the canvas,
 * request a password or replace an existing Terminal session.
 */
#include "program.h"
#include "canvas.h"
#include "desktop.h"
#include "vt.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define APP_ROWS 14
#define LEFT 28
#define TOP 72

static struct session child = SESSION_INIT;
static struct canvas frame;
static struct vt output;
static wchar_t status[96];
static bool graphical, waiting, failed, hangup;
static bool painted_tty, last_layout;
static const struct rect stop = { 522, 10, 120, 42 };

void program_close(void)
{
	session_stop(&child);
	graphical = waiting = failed = hangup = painted_tty = false;
	explicit_bzero(&frame, sizeof(frame));
	explicit_bzero(&output, sizeof(output));
	explicit_bzero(status, sizeof(status));
}

void program_start(const struct program *app)
{
	const struct winsize tty = { .ws_row = APP_ROWS, .ws_col = COLS };

	program_close();
	vt_init(&output, APP_ROWS);
	if (!session_start(&child, &tty, desktop_root(), app)) {
		describe_failure(status, ARRAY_SIZE(status), errno, 0);
		failed = true;
	}
}

static bool read_frame(void)
{
	struct canvas next;
	ssize_t n;

	if (child.request < 0 || waiting)
		return false;
	n = recv(child.request, &next, sizeof(next), MSG_DONTWAIT | MSG_TRUNC);
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return false;
	if (n != sizeof(next) || next.count < 0 || next.count > MAX_WIDGETS)
		goto disconnect;
	for (int i = 0; i < next.count; i++)
		if (!valid_widget(&next.items[i]))
			goto disconnect;
	frame = next;
	graphical = waiting = true;
	return true;
disconnect:
	close(child.request);
	child.request = -1;
	return false;
}

bool program_update(void)
{
	bool changed = fb_ready(WATCH_CANVAS) && read_frame();

	if (child.fd >= 0 && (fb_ready(WATCH_APP) || fb_ready(WATCH_APP_PID))) {
		unsigned char buffer[4096];
		bool ended = session_ended(&child);

		/* A job can close the PTY before exiting, or leave a writer
		 * behind. Wait for the actual exit status; on exit drain at
		 * most eight buffers before stopping the entire job group.
		 */
		for (int i = 0; !hangup && i < (ended ? 8 : 4); i++) {
			ssize_t n = read(child.fd, buffer, sizeof(buffer));

			if (n <= 0) {
				hangup = !n || (errno != EAGAIN && errno != EINTR);
				break;
			}
			vt_write(&output, buffer, n);
			changed = true;
			if (!ended && n < 512)
				break;
		}
		if (ended) {
			int result = session_stop(&child);

			failed = result != 0;
			if (failed) {
				describe_failure(status, ARRAY_SIZE(status), 0, result);
				graphical = false;
			} else {
				swprintf(status, ARRAY_SIZE(status), tr(UI_EXIT_STATUS), 0);
			}
			changed = true;
		}
	}
	fb_watch(WATCH_APP, hangup ? -1 : child.fd);
	fb_watch(WATCH_APP_PID, child.pidfd);
	fb_watch(WATCH_CANVAS, waiting ? -1 : child.request);
	return changed;
}

static void respond(int hit, int x, int y)
{
	struct canvas_event event = { hit, x, y };
	int flags = MSG_DONTWAIT | MSG_NOSIGNAL;

	if (waiting && child.request >= 0 &&
	    send(child.request, &event, sizeof(event), flags) == sizeof(event))
		waiting = false;
}

bool program_click(int x, int y)
{
	if (child.fd < 0)
		return contains(stop, x, y);
	if (contains(stop, x, y)) {
		session_stop(&child);
		swprintf(status, ARRAY_SIZE(status), L"%ls", tr(UI_APP_STOPPED));
		return false;
	}
	x -= LEFT;
	y -= TOP;
	if (!graphical || x < 0 || x >= CANVAS_W || y < 0 || y >= CANVAS_H)
		return false;
	for (int i = frame.count - 1; i >= 0; i--) {
		const struct widget *w = &frame.items[i];

		if (w->type == BUTTON && contains(RECT(w->x, w->y, w->w, w->h), x, y)) {
			respond(i + 1, x, y);
			return false;
		}
	}
	respond(0, x, y);
	return false;
}

void program_scroll(int steps)
{
	if (!graphical)
		vt_scroll(&output, steps);
}

void program_char(wchar_t ch)
{
	char bytes[MB_LEN_MAX];
	mbstate_t mb = { 0 };
	size_t n;

	if (child.fd < 0)
		return;
	if (graphical && ch != 3) {
		respond(-1, ch, 0);
		return;
	}
	n = wcrtomb(bytes, ch, &mb);
	output.offset = 0;
	if (n != (size_t)-1 && write(child.fd, bytes, n) != (ssize_t)n)
		swprintf(status, ARRAY_SIZE(status), L"%ls", tr(UI_TERM_INPUT));
	/* An interpreter waiting in show() may restart its socket read after
	 * SIGINT. Give it an event so the interrupt handler can take effect.
	 */
	if (graphical && ch == 3)
		respond(-1, ch, 0);
}

void program_key(int key, int mods)
{
	if ((mods & GLFW_MOD_CONTROL) && key >= GLFW_KEY_A && key <= GLFW_KEY_Z)
		program_char(key - GLFW_KEY_A + 1);
	else if (key == GLFW_KEY_ENTER)
		program_char('\r');
	else if (key == GLFW_KEY_BACKSPACE)
		program_char(127);
	else if (key == GLFW_KEY_TAB)
		program_char('\t');
	else if (key == GLFW_KEY_PAGE_DOWN || key == GLFW_KEY_PAGE_UP)
		program_scroll(key == GLFW_KEY_PAGE_DOWN ? -APP_ROWS : APP_ROWS);
}

static void draw_canvas(int x, int y)
{
	box(RECT(x, y, CANVAS_W, CANVAS_H), 0, PAPER);
	for (int i = 0; i < frame.count; i++) {
		const struct widget *w = &frame.items[i];
		struct rect r = RECT(x + w->x, y + w->y, w->w, w->h);

		if (w->type == BLOCK) {
			box(r, 0, w->color);
		} else if (w->type == BUTTON) {
			wchar_t label[128];
			/* Lua can override the default light button with a custom RGB. */
			uint32_t luma = 299 * (w->color >> 16) + 587 * (w->color >> 8 & 255) +
					114 * (w->color & 255);
			uint32_t fg = luma >= 140000 ? BUTTON_TEXT : WHITE;

			box(r, 8, w->color);
			if (mbstowcs(label, w->text, ARRAY_SIZE(label)) < ARRAY_SIZE(label) &&
			    text_width(SMALL, label) <= r.w - 12)
				center(SMALL, r, fg, label);
			else
				value(DETAIL, r.x + 4, r.y + r.h / 2, r.w - 8,
					      fg, w->text, false);
		} else {
			value(SMALL, r.x, r.y + r.h / 2, r.w, w->color, w->text, false);
		}
	}
}

static struct rect console(struct rect area)
{
	return RECT(area.x + 10, area.y + 62, 636, 300);
}

bool program_refresh(struct rect area, bool russian)
{
	if (!painted_tty || graphical || child.fd < 0 || *status || last_layout != russian)
		return false;
	vt_draw(&output, console(area), true, true);
	return true;
}

void program_draw(struct rect area, bool russian, bool exe)
{
	int x = area.x, y = area.y;
	struct rect button = RECT(x + stop.x, y + stop.y, stop.w, stop.h);

	last_layout = russian;
	painted_tty = !graphical && child.fd >= 0 && !*status;
	if (child.fd >= 0)
		button_label(button, 9, DANGER_BUTTON, SMALL, tr(UI_STOP));
	else
		button_label(button, 9, NORMAL_BUTTON, SMALL, tr(exe ? UI_BACK : UI_EDIT));
	if (graphical)
		draw_canvas(x + LEFT, y + TOP);
	else
		vt_draw(&output, console(area), child.fd >= 0, false);
	text(DETAIL, x + 16, y + 382, failed ? RED : GRAY, L"%ls",
	     *status ? status : tr(UI_APP_RUNNING));
	text(DETAIL, x + 554, y + 382, GRAY, russian ? tr(UI_RU_KEYS) : L"EN  F8");
}
