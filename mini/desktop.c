// SPDX-License-Identifier: GPL-2.0-only
/* One foreground window. Other launched applications keep their own state. */
#include "desktop.h"
#include "apps.h"
#include "auth.h"
#include "restart.h"
#include "program.h"
#include <stdlib.h>
#include <sys/sysinfo.h>
#include <time.h>

#define BAR_Y 540
#define TITLE_H 52
#define PER_COLUMN 3

enum item {
	COMPUTER, NETWORK, STYLE, FILES, TERMINAL, SNAKE, STUDIO, APP_COUNT,
	RESTART = APP_COUNT, SHUTDOWN, NONE
};

static const struct {
	enum message label;
	enum artwork image;
} items[] = {
	[COMPUTER] = { UI_COMPUTER, ART_COMPUTER },
	[NETWORK] = { UI_NETWORK, ART_NETWORK },
	[STYLE] = { UI_STYLE, ART_APPEARANCE },
	[FILES] = { UI_FILES, ART_FILES },
	[TERMINAL] = { UI_TERMINAL, ART_TERMINAL },
	[SNAKE] = { UI_SNAKE, ART_SNAKE },
	[STUDIO] = { UI_STUDIO, ART_STUDIO },
	[RESTART] = { .label = UI_REBOOT },
	[SHUTDOWN] = { .label = UI_SHUTDOWN },
};

static struct rect positions[] = {
	[COMPUTER] = { 180, 104, 488, 370 },
	[STYLE] = { 180, 104, 488, 332 },
	[FILES] = { 140, 18, FILES_W, TITLE_H + FILES_H },
	[TERMINAL] = { 144, 18, TERM_W, TITLE_H + TERM_H },
	[SNAKE] = { 278, 62, GAME_W, TITLE_H + GAME_H },
	[STUDIO] = { 146, 18, STUDIO_W, TITLE_H + STUDIO_H },
};

static const struct {
	enum message name;
	uint32_t stops[3];
} themes[] = {
	{ UI_OCEAN, { 0x0e173d, 0x1f44b9, 0x4dc3e0 } },
	{ UI_SUNSET, { 0x29154b, 0x96368c, 0xff9c65 } },
	{ UI_GRAPHITE, { 0x141414, 0x555555, 0xcecece } },
};

static const struct rect start = { 10, 546, 122, 48 }, tray = { 508, 540, 164, 60 };
static const struct rect clock_box = { 674, 540, 126, 60 }, menu_box = { 10, 66, 288, 464 };
static struct rect window;
static enum item opened = NONE;
static bool running[APP_COUNT], russian[APP_COUNT];
static int focus = -1;
static size_t theme;
static bool menu, redraw, content, dragging, turning, admin, sliding;
static int grab_x, grab_y;

static struct rect shortcut(int i)
{
	if (i == STUDIO)
		return RECT(6, 369, 136, 108);
	return RECT(6 + i / PER_COLUMN * 138, 15 + i % PER_COLUMN * 118, 136, 108);
}

static struct rect pin(int i)
{
	return RECT(151 + i * 51, 546, 46, 48);
}

static struct rect entry(int i)
{
	return RECT(menu_box.x + 10, menu_box.y + 65 + 43 * i, menu_box.w - 20, 41);
}

static struct rect control(int i)
{
	return RECT(window.x + window.w - 54 - 46 * i, window.y + 4, 46, 44);
}

static bool has_access_button(void)
{
	return opened == FILES || opened == TERMINAL;
}

static struct rect access_button(void)
{
	int w = admin ? 208 : 140;

	return RECT(control(1).x - w - 12, window.y + 8, w, 36);
}

static struct rect sample(int i)
{
	return RECT(window.x + 24 + 150 * i, window.y + 116, 140, 100);
}

static struct rect client(void)
{
	return RECT(window.x, window.y + TITLE_H, window.w, window.h - TITLE_H);
}

void desktop_init(void)
{
	admin = auth_resume();
}

void desktop_background(void)
{
	gradient(RECT(0, 0, WIDTH, HEIGHT), themes[theme].stops);
}

bool desktop_root(void)
{
	return admin;
}

/* Never upgrade an existing process, PTY, working directory or file request.
 * Files can be the only open app, including after a live restart.
 */
static void switch_user(bool root)
{
	terminal_close();
	files_close();
	russian[TERMINAL] = russian[FILES] = false;
	admin = root;
	if (running[TERMINAL]) {
		terminal_open();
		if (admin && !terminal_active()) {
			admin = false;
			terminal_open();
		}
	}
	/* Also cover a normal reboot from the root shell. Record logout
	 * immediately, not just when the restart dialog is confirmed.
	 */
	if (auth_retained())
		auth_save(admin);
	if (running[FILES])
		files_open();
	redraw = true;
}

static void toggle_access(void)
{
	dragging = false;
	/* F6 or su in Terminal must not silently discard an edit in a
	 * minimized window. An actual root shell exit still revokes access.
	 */
	if (!files_may_close()) {
		opened = FILES;
		window = positions[FILES];
		redraw = true;
		return;
	}
	if (admin)
		switch_user(false);
	else
		auth_open();
	redraw = true;
}

static void hide_window(bool close)
{
	if (opened == SNAKE)
		snake_pause();
	if (close && opened == FILES && !files_may_close()) {
		content = true;
		return;
	}
	if (close && opened != NONE) {
		running[opened] = russian[opened] = false;
		if (admin && (opened == TERMINAL || (opened == FILES && !running[TERMINAL])))
			switch_user(false);
		else if (opened == TERMINAL)
			terminal_close();
		else if (opened == FILES)
			files_close();
	}
	opened = NONE;
	turning = dragging = false;
	redraw = true;
}

static enum desktop_action launch(enum item item)
{
	focus = -1;
	menu = turning = dragging = false;
	redraw = true;
	if (opened == SNAKE && item != SNAKE)
		snake_pause();
	if (item == NETWORK)
		return DESK_NETWORK;
	if (item == SHUTDOWN)
		return DESK_POWER;
	if (item == RESTART) {
		restart_open();
		return DESK_NONE;
	}
	if (item == FILES)
		files_open();
	if (!running[item]) {
		if (item == TERMINAL)
			terminal_open();
		else if (item == SNAKE)
			snake_open();
		else if (item == STUDIO)
			studio_open();
	}
	running[item] = true;
	opened = item;
	window = positions[item];
	return DESK_NONE;
}

static void toggle_menu(bool keyboard)
{
	menu = !menu;
	turning = false;
	if (opened == SNAKE)
		snake_pause();
	dragging = false;
	focus = menu && keyboard ? 0 : -1;
	redraw = true;
}

enum desktop_action desktop_key(int key, int mods)
{
	int count = menu ? NONE : APP_COUNT;

	if (auth_visible()) {
		auth_key(key);
		redraw |= !auth_visible();
		content = true;
		return DESK_NONE;
	}
	if (restart_visible()) {
		redraw = true;
		return restart_key(key);
	}
	if (key == GLFW_KEY_LEFT_SUPER || key == GLFW_KEY_RIGHT_SUPER) {
		toggle_menu(true);
	} else if (key == GLFW_KEY_ESCAPE) {
		if (menu)
			toggle_menu(false);
		else if (opened == FILES && files_key(key, mods))
			content = true;
		else
			hide_window(true);
		focus = -1;
	} else if (!menu && opened != NONE) {
		if (key == GLFW_KEY_F8 && has_access_button()) {
			russian[opened] = !russian[opened];
		} else if (opened == SNAKE) {
			snake_key(key);
		} else if (opened == STUDIO) {
			studio_key(key);
		} else if (has_access_button() && key == GLFW_KEY_F6) {
			toggle_access();
		} else if (opened == TERMINAL) {
			terminal_key(key, mods);
		} else if (opened == FILES) {
			files_key(key, mods);
		} else if (opened == STYLE) {
			if (key == GLFW_KEY_RIGHT)
				theme = (theme + 1) % ARRAY_SIZE(themes);
			else if (key == GLFW_KEY_LEFT)
				theme = theme ? theme - 1 : ARRAY_SIZE(themes) - 1;
			redraw = true;
		}
		content = true;
	} else if (key == GLFW_KEY_ENTER && focus >= 0) {
		return launch(focus);
	} else {
		if (!menu && (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT)) {
			if (focus < 0)
				focus = COMPUTER;
			else if (focus == STUDIO)
				focus = SNAKE;
			else
				focus = (focus + PER_COLUMN) % (2 * PER_COLUMN);
		} else if (key == GLFW_KEY_UP || key == GLFW_KEY_LEFT)
			focus = focus <= 0 ? count - 1 : focus - 1;
		else if (key == GLFW_KEY_DOWN || key == GLFW_KEY_RIGHT || key == GLFW_KEY_TAB)
			focus = (focus + 1) % count;
		if (!menu)
			redraw = true;
	}
	return DESK_NONE;
}

bool desktop_russian(void)
{
	return !auth_visible() && !restart_visible() && !menu && opened != NONE && russian[opened];
}

void desktop_char(wchar_t ch)
{
	if (auth_visible()) {
		auth_char(ch);
		content = true;
		return;
	}
	if (menu || restart_visible())
		return;
	if (opened == TERMINAL)
		terminal_char(ch);
	else if (opened == FILES)
		files_char(ch);
	else if (opened == SNAKE)
		snake_key(ch);
	else if (opened == STUDIO)
		studio_key(ch);
	content = true;
}

void desktop_scroll(int steps)
{
	if (menu || auth_visible() || restart_visible())
		return;
	if (opened == TERMINAL)
		terminal_scroll(steps);
	else if (opened == FILES)
		files_scroll(steps);
	else if (opened == STUDIO)
		studio_key(steps > 0 ? '+' : '-');
	content = true;
}

void desktop_move(int x, int y)
{
	if (turning && opened == STUDIO) {
		studio_turn(x - grab_x, y - grab_y);
		grab_x = x;
		grab_y = y;
		content = true;
	} else if (dragging) {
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
		positions[opened] = window;
	}
}

static void click_window(int x, int y)
{
	if (contains(control(0), x, y)) {
		hide_window(true);
	} else if (contains(control(1), x, y)) {
		hide_window(false);
	} else if (has_access_button() && contains(access_button(), x, y)) {
		toggle_access();
	} else if (y < window.y + TITLE_H) {
		dragging = true;
		grab_x = x - window.x;
		grab_y = y - window.y;
	} else if (opened == STUDIO) {
		turning = studio_click(x - client().x, y - client().y);
		grab_x = x;
		grab_y = y;
		content = true;
	} else if (opened == STYLE) {
		for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
			struct rect r = sample(i);

			r.h += 40; /* Include the name below the sample. */
			if (contains(r, x, y)) {
				theme = i;
				redraw = true;
			}
		}
	} else {
		x -= client().x;
		y -= client().y;
		if (opened == SNAKE)
			snake_click(x, y);
		else if (opened == FILES)
			files_click(x, y);
		else if (opened == TERMINAL && contains(RECT(TERM_W - 100, 390, 82, 28), x, y))
			russian[opened] = !russian[opened];
		content = true;
	}
}

enum desktop_action desktop_click(int x, int y, bool pressed)
{
	turning = dragging = false;
	if (!pressed)
		return DESK_NONE;
	if (auth_visible()) {
		auth_click(x, y);
		redraw |= !auth_visible();
		content = true;
		return DESK_NONE;
	}
	if (restart_visible()) {
		redraw = true;
		return restart_click(x, y);
	}
	if (contains(start, x, y)) {
		toggle_menu(false);
		return DESK_NONE;
	}
	if (menu) {
		for (int i = 0; i < NONE; i++)
			if (contains(entry(i), x, y))
				return launch(i);
		toggle_menu(false);
		if (y < BAR_Y)
			return DESK_NONE;
	}
	if (contains(tray, x, y))
		return launch(NETWORK);
	if (focus != -1) {
		focus = -1;
		redraw = true;
	}
	if (opened != NONE && contains(window, x, y)) {
		click_window(x, y);
		return DESK_NONE;
	}
	for (int i = 0; i < APP_COUNT; i++) {
		if (contains(shortcut(i), x, y))
			return launch(i);
		if (contains(pin(i), x, y)) {
			if (opened != (enum item)i)
				return launch(i);
			hide_window(false);
		}
	}
	return DESK_NONE;
}

static void draw_shortcut(int i, bool active)
{
	struct rect r = shortcut(i);

	if (active)
		box(r, 12, BLUE);
	artwork(items[i].image, r.x + r.w / 2, r.y + 39, LARGE_ICON);
	center(CAPTION, RECT(r.x, r.y + 74, r.w, 30), WHITE, tr(items[i].label));
}

static void draw_shortcuts(void)
{
	gradient(RECT(0, 0, WIDTH, BAR_Y), themes[theme].stops);
	for (int i = 0; i < APP_COUNT; i++)
		draw_shortcut(i, false);
}

static void draw_system(const struct utsname *system)
{
	static const enum message names[] = {
		UI_KERNEL, UI_ARCH, UI_MEMORY, UI_DISPLAY, UI_RENDERER
	};
	int x = window.x + 28, y = window.y + 159;
	struct sysinfo info = { 0 };

	icon(MARK, x + 18, window.y + 98, BLUE);
	text(TITLE, x + 53, window.y + 98, INK, L"Mini Linux");
	for (size_t i = 0; i < ARRAY_SIZE(names); i++)
		text(BODY, x, y + i * 42, GRAY, L"%ls", tr(names[i]));
	x += 181;
	value(BOLD, x, y, 245, INK, system->release, false);
	value(BOLD, x, y + 42, 245, INK, system->machine, false);
	sysinfo(&info);
	text(BOLD, x, y + 84, INK, tr(UI_MEM_SIZE), info.totalram * info.mem_unit >> 20);
	text(BOLD, x, y + 126, INK, L"%d x %d", fb_width, fb_height);
	value(BOLD, x, y + 168, 245, INK, fb_renderer(), false);
}

static void draw_style(void)
{
	text(BOLD, window.x + 24, window.y + 86, INK, tr(UI_WALLPAPER));
	for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
		struct rect r = sample(i);
		bool active = i == theme;

		border(r, 6, 3, active ? BLUE : EDGE, WHITE);
		gradient(RECT(r.x + 6, r.y + 6, r.w - 12, r.h - 12), themes[i].stops);
		center(BODY, RECT(r.x, r.y + r.h + 6, r.w, 34),
		       active ? BLUE : INK, tr(themes[i].name));
	}
	text(SMALL, window.x + 24, window.y + 292, GRAY, tr(UI_UNTIL_RESTART));
}

static void draw_client(void)
{
	if (opened == SNAKE)
		snake_draw(client());
	else if (opened == STUDIO)
		studio_draw(client(), false, menu);
	else if (opened == TERMINAL)
		terminal_draw(client(), russian[opened], false);
	else if (opened == FILES)
		files_draw(client(), russian[opened], false);
}

static void draw_window(const struct utsname *system)
{
	int x = window.x, y = window.y, w = window.w;

	border(window, 14, 1, EDGE, WHITE);
	artwork(items[opened].image, x + 30, y + 26, SMALL_ICON);
	text(BOLD, x + 56, y + 26, INK, L"%ls", tr(items[opened].label));
	if (has_access_button()) {
		struct rect r = access_button();

		box(r, 9, admin ? RED : PAPER);
		icon(LOCK, r.x + 24, y + 26, admin ? WHITE : GRAY);
		r.x += 36;
		r.w -= 42;
		center(DETAIL, r, admin ? WHITE : INK, tr(admin ? UI_ROOT_OFF : UI_ROOT_ON));
	}
	icon(MINIMIZE, control(1).x + 23, y + 26, INK);
	icon(CLOSE, control(0).x + 23, y + 26, INK);
	box(RECT(x + 1, y + TITLE_H, w - 2, 1), 0, EDGE);
	if (opened == STYLE)
		draw_style();
	else if (opened == COMPUTER)
		draw_system(system);
	else
		draw_client();
}

static void draw_entry(int i)
{
	struct rect r = entry(i);
	int cy = r.y + r.h / 2;

	box(r, 0, WHITE);
	if (i == focus)
		box(r, 9, MIST);
	if (i == SHUTDOWN)
		icon(POWER, 47, cy, RED);
	else if (i == RESTART)
		icon(REFRESH, 47, cy, INK);
	else
		artwork(items[i].image, 47, cy, SMALL_ICON);
	text(SMALL, 77, cy, INK, L"%ls", tr(items[i].label));
}

static void draw_menu(void)
{
	box(menu_box, 16, WHITE);
	icon(MARK, 47, menu_box.y + 32, BLUE);
	text(BOLD, 80, menu_box.y + 32, INK, L"Mini Linux");
	box(RECT(28, menu_box.y + 59, 250, 1), 0, EDGE);
	for (int i = 0; i < NONE; i++)
		draw_entry(i);
}

static void draw_bar(void)
{
	box(RECT(0, BAR_Y, WIDTH, HEIGHT - BAR_Y), 0, PAPER);
	if (menu)
		box(start, 10, WHITE);
	icon(MARK, 39, 570, BLUE);
	text(BOLD, 68, 570, INK, tr(UI_START));
	box(RECT(141, 554, 1, 32), 0, EDGE);
	for (int i = 0; i < APP_COUNT; i++) {
		struct rect r = pin(i);
		bool active = opened == (enum item)i;

		if (active)
			box(r, 9, WHITE);
		artwork(items[i].image, r.x + r.w / 2, 569, SMALL_ICON);
		if (running[i])
			box(RECT(r.x + 10, r.y + r.h - 3, 26, 3), 1, active ? BLUE : GRAY);
	}
	box(RECT(672, 554, 1, 32), 0, EDGE);
}

static void draw_tray(enum net_mode mode, bool leased)
{
	const wchar_t *name = mode == NET_OFFLINE ? tr(UI_TRAY_OFFLINE) : tr(UI_DISCONNECTED);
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

double desktop_update(bool visible)
{
	static double next_output;
	static bool output;
	bool granted;

	if (fb_ready(WATCH_REQUEST) && terminal_requested() && visible &&
	    opened == TERMINAL && !menu && !auth_visible() && !restart_visible())
		toggle_access();
	if (fb_ready(WATCH_AUTH) && auth_update(&granted)) {
		content = true;
		if (granted)
			switch_user(true);
	}
	if ((fb_ready(WATCH_PTY) || fb_ready(WATCH_SHELL)) && terminal_read() &&
	    opened == TERMINAL && !auth_visible())
		output = true;
	if (admin && running[TERMINAL] && !terminal_active())
		switch_user(false);
	if (fb_ready(WATCH_FILES) && files_read() && opened == FILES)
		content = true;
	if (program_update() && opened == FILES)
		output = true;
	terminal_watch();
	fb_watch(WATCH_FILES, files_fd());
	fb_watch(WATCH_AUTH, auth_fd());
	/* Parse every PTY packet, but during floods show only the newest
	 * state per display interval. Input and the first echo stay immediate.
	 * A hidden window gets a full repaint when restored.
	 */
	if (dragging)
		return 1;
	if (!visible || menu || auth_visible() || restart_visible()) {
		output = false;
		return 1;
	}
	if (output && has_access_button()) {
		double now = glfwGetTime();

		if (!content && !redraw && next_output > now)
			return next_output - now;
		next_output = now + 1.0 / 60;
		content = true;
	}
	output = false;
	if (opened == STUDIO)
		return studio_update(&content);
	if (opened != SNAKE)
		return 1;
	content |= snake_step();
	return snake_wait();
}

void desktop_shutdown(void)
{
	auth_cancel();
	terminal_close();
	files_close();
}

void desktop_draw(const struct network *net, const struct utsname *system, bool full)
{
	static struct rect old;
	static int last_focus;
	static enum net_mode mode;
	static bool leased;
	static time_t minute, icons_at;
	static size_t cached = SIZE_MAX;
	time_t now = time(NULL);
	bool moved = window.x != old.x || window.y != old.y;

	full |= redraw || (sliding && (!dragging || content));
	if (restart_visible()) {
		if (full)
			restart_draw();
		redraw = content = false;
		return;
	}
	if (auth_visible()) {
		/* No guest-rendered content on the password screen. */
		if (full)
			desktop_background();
		if (full || content)
			auth_draw(full);
		redraw = content = false;
		return;
	}
	/* Revalidate the live icons at most once per second, not on every
	 * key or mouse event. Changes also reach the taskbar.
	 */
	if (icons_at != now) {
		icons_at = now;
		if (reload_artwork()) {
			cached = SIZE_MAX;
			full = true;
		}
	}
	if (!full && moved && dragging && !content) {
		slide_window(window);
		sliding = true;
		old = window;
	} else if (full || moved) {
		sliding = false;
		if (cached != theme) {
			cache_wallpaper(draw_shortcuts);
			cached = theme;
		}
		restore_wallpaper(BAR_Y, window);
		if (!menu && focus >= 0)
			draw_shortcut(focus, true);
		if (opened != NONE)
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
	} else if (!menu && content && opened != NONE) {
		if (opened == TERMINAL) {
			terminal_draw(client(), russian[opened], true);
		} else if (opened == FILES) {
			files_draw(client(), russian[opened], true);
		} else if (opened == STUDIO) {
			studio_draw(client(), true, false);
		} else {
			draw_client();
			present(client());
		}
	} else if (menu && focus != last_focus) {
		if (last_focus >= 0) {
			draw_entry(last_focus);
			present(entry(last_focus));
		}
		draw_entry(focus);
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
		if (admin) {
			struct rect r = RECT(680, 546, 52, 24);

			box(r, 6, RED);
			center(DETAIL, r, WHITE, L"root");
		}
		text(admin ? SMALL : BOLD, admin ? 738 : 703, 557, INK,
		     L"%02d:%02d", tm.tm_hour, tm.tm_min);
		text(SMALL, 684, 583, GRAY, L"%02d.%02d.%04d", tm.tm_mday,
		     tm.tm_mon + 1, tm.tm_year + 1900);
		if (!full)
			present(clock_box);
	}
	if (full)
		present(RECT(0, 0, WIDTH, HEIGHT));
	redraw = content = false;
}
