// SPDX-License-Identifier: GPL-2.0-only
/* A small desktop in the same framebuffer as the network setup screens. */
#include "desktop.h"
#include "draw.h"
#include <stdlib.h>
#include <sys/sysinfo.h>
#include <time.h>

#define BAR_Y 540
#define TITLE_H 52

enum item { COMPUTER, NETWORK, STYLE, SHUTDOWN, NONE };

static const struct {
	const wchar_t *label;
	enum icon large, small;
} items[] = {
	[COMPUTER] = { L"Компьютер", PC_BIG, MONITOR },
	[NETWORK] = { L"Сеть", WORLD_BIG, WORLD },
	[STYLE] = { L"Оформление", PALETTE_BIG, PALETTE },
	[SHUTDOWN] = { L"Выключить", NO_ICON, POWER },
};

static const struct {
	const wchar_t *name;
	uint32_t stops[3];
} themes[] = {
	{ L"Океан", { 0x101a46, 0x244fd7, 0x59e1ff } },
	{ L"Закат", { 0x29154b, 0x96368c, 0xff9c65 } },
	{ L"Графит", { 0x141414, 0x555555, 0xcecece } },
};

static const struct rect start = { 10, 546, 122, 48 }, tray = { 462, 540, 210, 60 };
static const struct rect clock_box = { 674, 540, 126, 60 }, menu_box = { 10, 224, 286, 306 };
static struct rect window = { 180, 104, 488, 332 };
static enum item opened = NONE;
static int focus = -1;
static size_t theme;
static bool menu, minimized, redraw, dragging;
static int grab_x, grab_y;

static struct rect shortcut(int i)
{
	return RECT(8, 16 + i * 112, 142, 104);
}

static struct rect pin(int i)
{
	return RECT(154 + i * 58, 546, 50, 48);
}

static struct rect entry(int i)
{
	return RECT(menu_box.x + 10, menu_box.y + 76 + 55 * i, menu_box.w - 20, 51);
}

static struct rect control(int i)
{
	return RECT(window.x + window.w - 54 - 46 * i, window.y + 4, 46, 44);
}

static struct rect sample(int i)
{
	return RECT(window.x + 24 + 150 * i, window.y + 116, 140, 100);
}

static enum desktop_action launch(enum item item)
{
	focus = -1;
	menu = dragging = false;
	redraw = true;
	if (item == NETWORK)
		return DESK_NETWORK;
	if (item == SHUTDOWN)
		return DESK_POWER;
	opened = item;
	minimized = false;
	return DESK_NONE;
}

static void toggle_menu(void)
{
	menu = !menu;
	dragging = false;
	focus = menu ? 0 : -1;
	redraw = true;
}

enum desktop_action desktop_key(int key)
{
	int count = menu ? NONE : SHUTDOWN;
	bool visible = opened != NONE && !minimized;

	if (key == GLFW_KEY_F9)
		return launch(NETWORK);
	if (key == GLFW_KEY_LEFT_SUPER || key == GLFW_KEY_RIGHT_SUPER) {
		toggle_menu();
	} else if (key == GLFW_KEY_ESCAPE) {
		if (menu)
			toggle_menu();
		else if (visible)
			return launch(NONE);
		focus = -1;
	} else if (!menu && visible) {
		if (opened != STYLE || (key != GLFW_KEY_RIGHT && key != GLFW_KEY_LEFT))
			return DESK_NONE;
		if (key == GLFW_KEY_RIGHT)
			theme = (theme + 1) % ARRAY_SIZE(themes);
		else
			theme = theme ? theme - 1 : ARRAY_SIZE(themes) - 1;
	} else if (key == GLFW_KEY_ENTER && focus >= 0) {
		return launch(focus);
	} else if (key == GLFW_KEY_UP || key == GLFW_KEY_LEFT) {
		focus = focus <= 0 ? count - 1 : focus - 1;
	} else if (key == GLFW_KEY_DOWN || key == GLFW_KEY_RIGHT || key == GLFW_KEY_TAB) {
		focus = (focus + 1) % count;
	} else {
		return DESK_NONE;
	}
	if (!menu)
		redraw = true;
	return DESK_NONE;
}

void desktop_move(int x, int y)
{
	if (dragging) {
		window.x = x - grab_x;
		window.y = y - grab_y;
		if (window.x < 0)
			window.x = 0;
		if (window.y < 0)
			window.y = 0;
		if (window.x + window.w > WIDTH)
			window.x = WIDTH - window.w;
		if (window.y + window.h > BAR_Y)
			window.y = BAR_Y - window.h;
	} else if (menu) {
		for (int i = 0; i < NONE; i++)
			if (contains(entry(i), x, y))
				focus = i;
	}
}

enum desktop_action desktop_click(int x, int y, bool pressed)
{
	dragging = false;
	if (!pressed)
		return DESK_NONE;
	if (contains(start, x, y)) {
		toggle_menu();
		return DESK_NONE;
	}
	if (menu) {
		for (int i = 0; i < NONE; i++)
			if (contains(entry(i), x, y))
				return launch(i);
		toggle_menu();
		if (y < BAR_Y)
			return DESK_NONE;
	}
	if (contains(tray, x, y))
		return launch(NETWORK);
	if (focus != -1) {
		focus = -1;
		redraw = true;
	}
	if (opened != NONE && !minimized && contains(window, x, y)) {
		if (contains(control(0), x, y))
			return launch(NONE);
		if (contains(control(1), x, y)) {
			minimized = redraw = true;
		} else if (y < window.y + TITLE_H) {
			dragging = true;
			grab_x = x - window.x;
			grab_y = y - window.y;
		} else if (opened == STYLE) {
			for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
				struct rect r = sample(i);

				r.h += 40; /* Include the name below the sample. */
				if (contains(r, x, y)) {
					theme = i;
					redraw = true;
				}
			}
		}
		return DESK_NONE;
	}
	for (int i = 0; i < SHUTDOWN; i++) {
		if (contains(shortcut(i), x, y))
			return launch(i);
		if (contains(pin(i), x, y)) {
			if (opened != (enum item)i)
				return launch(i);
			minimized = !minimized;
			redraw = true;
		}
	}
	return DESK_NONE;
}

static void draw_shortcuts(void)
{
	gradient(RECT(0, 0, WIDTH, BAR_Y), themes[theme].stops);
	for (int i = 0; i < SHUTDOWN; i++) {
		struct rect r = shortcut(i);
		int x = r.x + r.w / 2;

		if (!menu && focus == i)
			box(r, 12, BLUE);
		icon(items[i].large, x, r.y + 39, INK);
		icon(items[i].large, x, r.y + 38, WHITE);
		center(SMALL, RECT(r.x, r.y + 70, r.w, 28), INK, items[i].label);
		center(SMALL, RECT(r.x, r.y + 69, r.w, 28), WHITE, items[i].label);
	}
}

static void draw_system(const struct utsname *system)
{
	static const wchar_t *const names[] = { L"Ядро", L"Архитектура", L"Память", L"Экран" };
	int x = window.x + 28, y = window.y + 159;
	struct sysinfo info = { 0 };

	icon(MARK, x + 18, window.y + 98, BLUE);
	text(TITLE, x + 53, window.y + 98, INK, L"Mini Linux");
	for (size_t i = 0; i < ARRAY_SIZE(names); i++)
		text(BODY, x, y + i * 42, GRAY, L"%ls", names[i]);
	x += 181;
	value(BOLD, x, y, 245, INK, system->release, false);
	value(BOLD, x, y + 42, 245, INK, system->machine, false);
	sysinfo(&info);
	text(BOLD, x, y + 84, INK, L"%lu МиБ", info.totalram * info.mem_unit >> 20);
	text(BOLD, x, y + 126, INK, L"%d x %d", fb_width, fb_height);
}

static void draw_style(void)
{
	text(BOLD, window.x + 24, window.y + 86, INK, L"Фон рабочего стола");
	for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
		struct rect r = sample(i);
		bool active = i == theme;

		border(r, 6, 3, active ? BLUE : EDGE, WHITE);
		gradient(RECT(r.x + 6, r.y + 6, r.w - 12, r.h - 12), themes[i].stops);
		center(BODY, RECT(r.x, r.y + r.h + 6, r.w, 34), active ? BLUE : INK, themes[i].name);
	}
	text(SMALL, window.x + 24, window.y + 292, GRAY, L"Выбор действует до выключения.");
}

static void draw_window(const struct utsname *system)
{
	int x = window.x, y = window.y, w = window.w;

	border(window, 14, 1, EDGE, WHITE);
	icon(items[opened].small, x + 30, y + 26, BLUE);
	text(BOLD, x + 54, y + 26, INK, L"%ls", items[opened].label);
	icon(MINIMIZE, control(1).x + 23, y + 26, INK);
	icon(CLOSE, control(0).x + 23, y + 26, INK);
	box(RECT(x + 1, y + TITLE_H, w - 2, 1), 0, EDGE);
	if (opened == STYLE)
		draw_style();
	else
		draw_system(system);
}

static void draw_entry(int i)
{
	struct rect r = entry(i);
	int cy = r.y + r.h / 2;

	box(r, 0, WHITE);
	if (i == focus)
		box(r, 9, MIST);
	icon(items[i].small, 47, cy, i == SHUTDOWN ? RED : BLUE);
	text(BODY, 80, cy, INK, L"%ls", items[i].label);
	if (i == SHUTDOWN || i == NETWORK)
		text(SMALL, 237, cy, GRAY, i == SHUTDOWN ? L"F10" : L"F9");
}

static void draw_menu(void)
{
	box(menu_box, 16, WHITE);
	icon(MARK, 47, 261, BLUE);
	text(BOLD, 80, 261, INK, L"Mini Linux");
	box(RECT(28, 289, 250, 1), 0, EDGE);
	for (int i = 0; i < NONE; i++)
		draw_entry(i);
}

static void draw_bar(void)
{
	box(RECT(0, BAR_Y, WIDTH, HEIGHT - BAR_Y), 0, PAPER);
	if (menu)
		box(start, 10, WHITE);
	icon(MARK, 39, 570, BLUE);
	text(BOLD, 68, 570, INK, L"Пуск");
	box(RECT(141, 554, 1, 32), 0, EDGE);
	for (int i = 0; i < SHUTDOWN; i++) {
		struct rect r = pin(i);

		if (opened == (enum item)i) {
			if (!minimized)
				box(r, 9, WHITE);
			box(RECT(r.x + 11, r.y + r.h - 3, 28, 3), 1, minimized ? GRAY : BLUE);
		}
		icon(items[i].small, r.x + r.w / 2, 570, INK);
	}
	box(RECT(672, 554, 1, 32), 0, EDGE);
}

static void draw_tray(enum net_mode mode, bool leased)
{
	const wchar_t *name = mode == NET_OFFLINE ? L"Без интернета" : L"Нет сети";
	enum icon image = DISCONNECTED;
	int x;

	if (leased) {
		name = mode == NET_WIFI ? L"Wi-Fi" : L"Ethernet";
		image = mode == NET_WIFI ? RADIO : ETHERNET;
	}
	x = tray.x + tray.w - 20 - text_width(SMALL, name);
	box(tray, 0, PAPER);
	icon(image, x - 27, 570, INK);
	text(SMALL, x, 570, INK, L"%ls", name);
}

void desktop_draw(const struct network *net, const struct utsname *system, bool full)
{
	static struct rect old;
	static int last_focus;
	static enum net_mode mode;
	static bool leased;
	static time_t minute;
	time_t now = time(NULL);
	bool moved = window.x != old.x || window.y != old.y;

	full |= redraw;
	if (full || moved) {
		draw_shortcuts();
		if (opened != NONE && !minimized)
			draw_window(system);
		if (menu)
			draw_menu();
		if (full) {
			draw_bar();
		} else {
			/* Send the overlap only once when moving a window. */
			int x = old.x < window.x ? old.x : window.x;
			int y = old.y < window.y ? old.y : window.y;

			present(RECT(x, y, window.w + abs(old.x - window.x),
				     window.h + abs(old.y - window.y)));
		}
		old = window;
	} else if (menu && focus != last_focus) {
		draw_entry(last_focus);
		draw_entry(focus);
		present(entry(last_focus));
		present(entry(focus));
	}
	last_focus = focus;
	if (full || leased != net->leased || mode != net->mode) {
		leased = net->leased;
		mode = net->mode;
		draw_tray(mode, leased);
		if (!full)
			present(tray);
	}
	if (full || minute != now / 60) {
		struct tm tm;

		minute = now / 60;
		gmtime_r(&now, &tm);
		box(clock_box, 0, PAPER);
		text(BOLD, 703, 557, INK, L"%02d:%02d", tm.tm_hour, tm.tm_min);
		text(SMALL, 686, 583, GRAY, L"%02d.%02d.%04d", tm.tm_mday,
		     tm.tm_mon + 1, tm.tm_year + 1900);
		if (!full)
			present(clock_box);
	}
	if (full)
		present(RECT(0, 0, WIDTH, HEIGHT));
	redraw = false;
}
