// SPDX-License-Identifier: GPL-2.0-only
/* Terminal.exe: interactive session, VT100 input and scrollback controls.
 * Plain text is passed directly to the PTY by the host; it never needs
 * to traverse a second process, even in a privileged terminal.
 */
#include "api.h"
#include <string.h>

enum item update(const struct app_event *e, struct app_reply *out)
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
	int key = e->key, page = e->tty.rows - 2;

	if (e->kind == OPEN_WINDOW || (!e->tty.active && key == GLFW_KEY_ENTER)) {
		out->action = TTY_OPEN;
	} else if (key == GLFW_KEY_PAGE_UP || key == GLFW_KEY_PAGE_DOWN) {
		out->action = TTY_SCROLL;
		out->value = key == GLFW_KEY_PAGE_UP ? page : -page;
	} else if (e->tty.active) {
		if (e->tty.control && key >= GLFW_KEY_A && key <= GLFW_KEY_Z) {
			out->sequence[0] = key - GLFW_KEY_A + 1;
			out->action = TTY_SEND;
		} else if ((unsigned int)key < sizeof(seq) / sizeof(*seq) && seq[key]) {
			strcpy(out->sequence, seq[key]);
			out->action = TTY_SEND;
		}
	}
	return TERMINAL;
}
