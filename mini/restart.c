// SPDX-License-Identifier: GPL-2.0-only
/* A diskless live system can carry a login across a userspace restart,
 * and the QEMU launcher also provides private RAM for a full reboot.
 */
#include "restart.h"
#include "auth.h"
#include "draw.h"

static const struct rect quick = { 130, 177, 540, 86 }, full = { 130, 275, 540, 86 };
static const struct rect cancel = { 130, 460, 181, 54 }, confirm = { 383, 460, 287, 54 };
static bool visible, cold, failed;

void restart_open(void)
{
	cold = failed = false;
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
		failed = false;
		break;
	case GLFW_KEY_ENTER:
		if (cold)
			return DESK_REBOOT;
		if (auth_save(desktop_root()))
			return DESK_RESTART;
		/* Never substitute a destructive reboot for a failed live restart. */
		failed = true;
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
		failed = false;
	}
	return DESK_NONE;
}

static void option(struct rect r, bool selected, enum message title, enum message line)
{
	uint32_t accent = cold ? RED : BLUE;
	int x = r.x + 53, y = r.y;

	border(r, 14, selected ? 2 : 1, selected ? accent : EDGE, WHITE);
	border(RECT(r.x + 18, y + 17, 22, 22), 11, 2, selected ? accent : GRAY, WHITE);
	if (selected)
		box(RECT(r.x + 23, y + 22, 12, 12), 6, accent);
	text(BOLD, x, y + 28, INK, tr(title));
	text(SMALL, x, y + 58, GRAY, tr(line));
}

void restart_draw(void)
{
	enum message role = desktop_root() ? UI_KEEP_ROOT : UI_KEEP_GUEST;
	uint32_t color;

	if (cold && !auth_retained())
		role = UI_RESET_RAM;
	color = role == UI_KEEP_GUEST ? INK : RED;
	desktop_background();
	box(RECT(98, 54, 604, 492), 24, WHITE);
	box(RECT(130, 82, 50, 50), 13, 0xe3efff);
	icon(REFRESH, 155, 107, BLUE);
	text(TITLE, 196, 107, INK, tr(UI_REBOOT));
	text(SMALL, 130, 151, GRAY, tr(UI_CLOSE_APPS));
	option(quick, !cold, UI_QUICK, UI_RESTART_SERVICES);
	option(full, cold, UI_FULL, UI_RELOAD_KERNEL);
	box(RECT(130, 373, 540, 44), 11, PAPER);
	icon(LOCK, 159, 395, color);
	text(SMALL, 183, 395, color, tr(role));
	if (failed)
		text(DETAIL, 130, 438, RED, tr(UI_RESTART_FAILED));
	else
		text(DETAIL, 130, 438, GRAY, tr(UI_RESTART_KEYS));
	box(cancel, 12, PAPER);
	center(BODY, cancel, INK, tr(UI_CANCEL));
	box(confirm, 12, cold ? RED : BLUE);
	center(BOLD, confirm, WHITE, tr(UI_RESTART_NOW));
	present(RECT(0, 0, WIDTH, HEIGHT));
}
