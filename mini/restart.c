// SPDX-License-Identifier: GPL-2.0-only
/* A diskless live system can carry a login across a userspace restart,
 * and the QEMU launcher also provides private RAM for a full reboot.
 */
#include "restart.h"
#include "auth.h"
#include "draw.h"
#include <errno.h>
#include <unistd.h>

static const struct rect quick = { 130, 177, 540, 86 }, full = { 130, 275, 540, 86 };
static const struct rect cancel = { 130, 460, 181, 54 }, confirm = { 383, 460, 287, 54 };
static bool visible, cold;
static const char *failed;
static int error;

void restart_open(void)
{
	cold = false;
	failed = NULL;
	visible = true;
}

bool restart_visible(void)
{
	return visible;
}

enum desktop_action restart_key(int key)
{
	switch (key) {
	case GLFW_KEY_ESCAPE:
		visible = false;
		break;
	case GLFW_KEY_TAB:
	case GLFW_KEY_UP:
	case GLFW_KEY_DOWN:
	case GLFW_KEY_LEFT:
	case GLFW_KEY_RIGHT:
		cold = key == GLFW_KEY_TAB ? !cold : key == GLFW_KEY_DOWN || key == GLFW_KEY_RIGHT;
		failed = NULL;
		break;
	case GLFW_KEY_ENTER:
		if (cold)
			return DESK_REBOOT;
		/* BusyBox would halt after killing the services if exec fails,
		 * or offer a privileged serial shell without its inittab.
		 */
		if (access("/bin/init", X_OK))
			failed = "/bin/init";
		else if (access("/etc/inittab", R_OK))
			failed = "/etc/inittab";
		else if (!auth_save(desktop_root()))
			failed = "/run/start/login";
		else
			return DESK_RESTART;
		error = errno;
		break;
	}
	return DESK_NONE;
}

enum desktop_action restart_click(int x, int y)
{
	if (contains(cancel, x, y))
		return restart_key(GLFW_KEY_ESCAPE);
	if (contains(confirm, x, y))
		return restart_key(GLFW_KEY_ENTER);
	if (contains(quick, x, y) || contains(full, x, y)) {
		cold = contains(full, x, y);
		failed = NULL;
	}
	return DESK_NONE;
}

static void option(struct rect r, bool selected, enum message title, enum message line)
{
	uint32_t accent = cold ? BUTTON_RED : BUTTON_MARK;
	int x = r.x + 53, y = r.y;

	button_box(r, 14, selected ? CHOSEN_BUTTON : NORMAL_BUTTON);
	border(RECT(r.x + 18, y + 17, 22, 22), 11, 2, selected ? accent : EDGE, WHITE);
	if (selected)
		box(RECT(r.x + 23, y + 22, 12, 12), 6, accent);
	text(BOLD, x, y + 28, BUTTON_TEXT, tr(title));
	text(SMALL, x, y + 58, BUTTON_DIM, tr(line));
}

void restart_draw(void)
{
	enum message role = desktop_root() ? UI_KEEP_ROOT : UI_KEEP_GUEST;
	uint32_t color;

	if (cold && !auth_retained())
		role = UI_RESET_RAM;
	color = role == UI_KEEP_GUEST ? INK : RED;
	desktop_background();
	border(RECT(98, 54, 604, 492), 24, 1, EDGE, CARD);
	box(RECT(130, 82, 50, 50), 13, HIGHLIGHT);
	icon(REFRESH, 155, 107, BLUE);
	text(TITLE, 196, 107, INK, tr(UI_REBOOT));
	text(SMALL, 130, 151, GRAY, tr(UI_CLOSE_APPS));
	option(quick, !cold, UI_QUICK, UI_RESTART_SERVICES);
	option(full, cold, UI_FULL, UI_RELOAD_KERNEL);
	box(RECT(130, 373, 540, 44), 11, PAPER);
	icon(LOCK, 159, 395, color);
	text(SMALL, 183, 395, color, tr(role));
	if (failed) {
		wchar_t reason[96];

		describe_failure(reason, ARRAY_SIZE(reason), error, 0);
		text(DETAIL, 130, 438, RED, L"%s: %ls", failed, reason);
	} else {
		text(DETAIL, 130, 438, GRAY, tr(UI_RESTART_KEYS));
	}
	button_label(cancel, 12, NORMAL_BUTTON, BODY, tr(UI_CANCEL));
	button_label(confirm, 12, cold ? DANGER_BUTTON : NORMAL_BUTTON, BOLD, tr(UI_RESTART_NOW));
	present(RECT(0, 0, WIDTH, HEIGHT));
}
