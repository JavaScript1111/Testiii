// SPDX-License-Identifier: GPL-2.0-only
/* One foreground window. Other launched applications keep their own state. */
#include "desktop.h"
#include "apps.h"
#include "gpu.h"
#include "rootfs.h"
#include "auth.h"
#include "restart.h"
#include "program.h"
#include "web.h"
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <time.h>

#define TITLE_H 32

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
	[IMPORTER] = { UI_IMPORTER, ART_IMPORTER },
	[BROWSER] = { UI_BROWSER, ART_BROWSER },
	[RESTART] = { .label = UI_REBOOT },
	[SHUTDOWN] = { .label = UI_SHUTDOWN },
};

/* The title bar is 32px tall now; the client areas below keep the very
 * same screen coordinates they had under the old 52px bar. */
static struct rect positions[] = {
	[COMPUTER] = { 180, 124, 488, 350 },
	[STYLE] = { 180, 124, 488, 312 },
	[FILES] = { 140, 38, FILES_W, TITLE_H + FILES_H },
	[TERMINAL] = { 144, 38, TERM_W, TITLE_H + TERM_H },
	[SNAKE] = { 278, 82, GAME_W, TITLE_H + GAME_H },
	[STUDIO] = { 146, 38, STUDIO_W, TITLE_H + STUDIO_H },
	[IMPORTER] = { 153, 48, IMPORT_W, TITLE_H + IMPORT_H },
	[BROWSER] = { 132, 60, WEB_W, TITLE_H + WEB_H },
};

static const enum message themes[] = { UI_OCEAN, UI_SUNSET, UI_GRAPHITE };

_Static_assert(ARRAY_SIZE(themes) == THEME_COUNT, "Appearance.exe theme count");

/* Taskbar, tray and the start menu, laid out like the reference desktop. */
static const struct rect start = { 6, 562, 100, 36 };
static const struct rect win_button = { 408, 565, 116, 30 };
static const struct rect tray = { 532, 560, 94, 40 };
static const struct rect key_box = { 628, 560, 48, 40 };
static const struct rect clock_box = { 676, 560, 120, 40 };
static const struct rect menu_box = { 6, 246, 216, 312 };
static struct rect window, saved_window;
static enum item opened = NONE, requested = NONE;
static bool running[APP_COUNT], russian[APP_COUNT];
static int focus = -1;
static size_t theme;
static bool menu, redraw, content, dragging, turning, admin, sliding, icons_dirty;
static bool maximized;
/* Browser fullscreen: the window covers the whole screen. browser_full
 * is the requested state, browser_full_on the applied one after the grow
 * animation lands. */
static bool browser_full, browser_full_on;
static struct rect full_saved;
static int grab_x, grab_y;
static int mouse_x = -1, mouse_y = -1; /* hover feedback in the menu */
static enum item shown = NONE;         /* app in the taskbar window button */
static int category = -1, sub_focus = -1; /* open start-menu category */
/* Animations: eased slides and a window grow, driven by frame steps. */
#define ANIM_NONE 0
#define ANIM_MENU 1
#define ANIM_WINDOW 2
#define ANIM_GROW 3
#define ANIM_TIME 0.22
#define ANIM_SLIDE 64
static int menu_dy, win_dy, anim_kind;
static int win_from;
static double anim_at, anim_time;
static struct rect grow_from, grow_to;
static bool closing, closing_close;

/* One column of shortcuts in the top-left corner, labels under icons,
 * like the reference desktop. */
_Static_assert(APP_COUNT == 9, "desktop icon column");

static struct rect shortcut(int i)
{
	return RECT(6, 6 + i * 61, 150, 59);
}

static struct rect pin(int i)
{
	return RECT(108 + i * 34, 565, 33, 30);
}

static struct rect control(int i)
{
	/* Minimize, maximize and close, left to right like the reference. */
	static const int dx[] = { 30, 94, 62 };

	return RECT(window.x + window.w - dx[i], window.y + 4, 26, 24);
}

/* --- Start menu: categories, their submenus and a power section ------ */

#define MENU_CATS 5
static const struct {
	enum message label;
	enum icon image;
	uint32_t color;
	const enum item apps[4];
} categories[MENU_CATS] = {
	{ UI_TOOLS, TOOLS, 0x7fd0a8, { FILES, TERMINAL, IMPORTER, NONE } },
	{ UI_INTERNET, GLOBE, 0x6db7e8, { BROWSER, NETWORK, NONE } },
	{ UI_MULTIMEDIA, PLAY, 0xc79be8, { SNAKE, STUDIO, NONE } },
	{ UI_SETTINGS, SLIDERS, 0x9ec7e8, { STYLE, NONE } },
	{ UI_SYSTEM, CHIP, 0xb8c4cc, { COMPUTER, NONE } },
};

static struct rect category_row(int i)
{
	return RECT(menu_box.x + 8, menu_box.y + 10 + menu_dy + i * 40,
		    menu_box.w - 16, 36);
}

static struct rect power_row(int i)
{
	return RECT(menu_box.x + 8, menu_box.y + menu_dy + 222 + i * 40,
		    menu_box.w - 16, 36);
}

static int category_apps(int c)
{
	int n = 0;

	while (c >= 0 && n < 4 && categories[c].apps[n] != NONE)
		n++;
	return n;
}

static struct rect submenu_box(void)
{
	return RECT(menu_box.x + menu_box.w + 2,
		    menu_box.y + 10 + menu_dy + (category < 0 ? 0 : category * 40),
		    176, category_apps(category) * 36 + 12);
}

static struct rect submenu_row(int i)
{
	struct rect b = submenu_box();

	return RECT(b.x + 6, b.y + 6 + i * 36, b.w - 12, 32);
}

/* Row ids for hover and keyboard focus: 0..4 categories, 5..6 power
 * entries, 10..13 items of the open submenu. */
static int menu_row_at(int x, int y)
{
	if (menu) {
		if (category >= 0)
			for (int i = 0; i < category_apps(category); i++)
				if (contains(submenu_row(i), x, y))
					return 10 + i;
		for (int i = 0; i < MENU_CATS; i++)
			if (contains(category_row(i), x, y))
				return i;
		for (int i = 0; i < 2; i++)
			if (contains(power_row(i), x, y))
				return MENU_CATS + i;
	}
	return -1;
}

static bool is_files_or_terminal(void)
{
	return opened == FILES || opened == TERMINAL;
}

static struct rect sample(int i)
{
	return RECT(window.x + 24 + 150 * i, window.y + 96, 140, 100);
}

static struct rect client(void)
{
	if (browser_full_on)
		return window; /* fullscreen: the page takes the whole screen */
	return RECT(window.x, window.y + TITLE_H, window.w, window.h - TITLE_H);
}

void desktop_init(void)
{
	admin = auth_resume();
}

void desktop_background(void)
{
	if (!wall_desktop(RECT(0, 0, WIDTH, HEIGHT)))
		gradient(RECT(0, 0, WIDTH, HEIGHT), theme);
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
	importer_close();
	client_close(IMPORTER);
	client_close(FILES);
	client_close(TERMINAL);
	running[IMPORTER] = false;
	if (opened == IMPORTER)
		opened = NONE;
	requested = NONE;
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

/* Only the terminal command reaches here; the guest script asked for
 * consent before 'o'. No key or button toggles the role any more.
 */
static void request_access(char request)
{
	bool enable = request == 'o';

	if (enable == admin)
		return;
	dragging = false;
	/* A switch must not silently discard an edit in a minimized
	 * window. An actual root shell exit still revokes access.
	 */
	if (!files_may_close()) {
		opened = FILES;
		window = positions[FILES];
		redraw = true;
		return;
	}
	switch_user(enable);
	redraw = true;
}

static void hide_window_now(bool close);

/* Slide the window back behind the taskbar, then run the real close. */
static void hide_window(bool close)
{
	if (opened == SNAKE)
		snake_pause();
	if (close && opened == FILES && !files_may_close()) {
		content = true;
		return;
	}
	if (opened != NONE && !closing) {
		closing = true;
		closing_close = close;
		win_from = win_dy;
		menu_dy = 0;
		anim_kind = ANIM_WINDOW;
		anim_at = glfwGetTime();
		anim_time = ANIM_TIME;
		redraw = true;
		return;
	}
	hide_window_now(close);
}

static void hide_window_now(bool close)
{
	if (close && opened != NONE) {
		running[opened] = russian[opened] = false;
		if (admin && (opened == TERMINAL || (opened == FILES && !running[TERMINAL])))
			switch_user(false);
		else if (opened == TERMINAL)
			terminal_close();
		else if (opened == FILES)
			files_close();
		else if (opened == IMPORTER)
			importer_close();
		else if (opened == BROWSER)
			web_close();
		client_close(opened);
	}
	opened = NONE;
	turning = dragging = false;
	maximized = false;
	browser_full = browser_full_on = false;
	web_fullscreen(false);
	closing = false;
	if (close && shown != NONE && !running[shown])
		shown = NONE;
	if (anim_kind == ANIM_WINDOW) {
		anim_kind = ANIM_NONE;
		win_dy = 0;
	}
	redraw = true;
}

static enum desktop_action launch(enum item item)
{
	focus = -1;
	menu = turning = dragging = false;
	if (closing) {
		closing = false;
		hide_window_now(closing_close);
	}
	redraw = true;
	if (anim_kind == ANIM_MENU) {
		anim_kind = ANIM_NONE;
		menu_dy = 0;
	}
	if (opened == SNAKE && item != SNAKE)
		snake_pause();
	if (item == NETWORK) {
		client_send(NETWORK, (struct app_event){ .kind = OPEN_WINDOW });
		return DESK_NETWORK;
	}
	if (item == SHUTDOWN)
		return DESK_POWER;
	if (item == RESTART) {
		restart_open();
		return DESK_NONE;
	}
	if (item == FILES)
		files_open();
	else if (!client_active(item)) {
		if (item == TERMINAL) {
			terminal_close();
			terminal_open();
		} else if (item == SNAKE) {
			snake_open();
		} else if (item == STUDIO) {
			studio_open();
		} else if (item == IMPORTER) {
			importer_close();
			importer_open();
		} else {
			client_send(item, (struct app_event){ .kind = OPEN_WINDOW, .theme = theme });
		}
	}
	running[item] = true;
	opened = item;
	if (item < APP_COUNT && item != NETWORK)
		shown = item;
	window = positions[item];
	maximized = false;
	browser_full = browser_full_on = false;
	web_fullscreen(false);
	anim_kind = ANIM_WINDOW;
	anim_at = glfwGetTime();
	anim_time = ANIM_TIME;
	win_dy = ANIM_SLIDE;
	return DESK_NONE;
}

int desktop_icon(enum item app)
{
	return items[app].image;
}

/* Defer app-to-app navigation until the input callback has returned. */
void desktop_request(enum item app)
{
	requested = app;
}

enum desktop_action desktop_pending(void)
{
	enum item item = requested;

	requested = NONE;
	if (item < APP_COUNT && !admin && !menu && !auth_visible() && !restart_visible())
		return launch(item);
	return DESK_NONE;
}

static void change_theme(int kind, int key)
{
	const struct app_reply *r = client_send(STYLE, (struct app_event){ .kind = kind, .key = key });

	if (r && (unsigned int)r->value < ARRAY_SIZE(themes))
		theme = r->value;
	redraw = true;
}

static void toggle_menu(bool keyboard)
{
	menu = !menu;
	turning = false;
	if (opened == SNAKE)
		snake_pause();
	dragging = false;
	category = -1;
	sub_focus = -1;
	focus = menu && keyboard ? 0 : -1;
	redraw = true;
	if (menu) {
		anim_kind = ANIM_MENU;
		anim_at = glfwGetTime();
		anim_time = ANIM_TIME;
		menu_dy = ANIM_SLIDE;
	} else if (anim_kind == ANIM_MENU) {
		anim_kind = ANIM_NONE;
		menu_dy = 0;
	}
}

/* Grow the window over the desktop and give it back on the second press. */
static void toggle_fullscreen(void)
{
	if (opened == NONE || closing || browser_full_on)
		return;
	if (anim_kind == ANIM_WINDOW) {
		anim_kind = ANIM_NONE;
		win_dy = 0;
	}
	if (anim_kind == ANIM_MENU) {
		anim_kind = ANIM_NONE;
		menu_dy = 0;
	}
	if (maximized) {
		grow_to = saved_window;
		maximized = false;
	} else {
		saved_window = window;
		grow_to = RECT(0, 0, WIDTH, BAR_Y);
		maximized = true;
	}
	grow_from = window;
	anim_kind = ANIM_GROW;
	anim_at = glfwGetTime();
	anim_time = ANIM_TIME;
	dragging = false;
	redraw = true;
	content = true;
}

/* The browser takes the whole screen; the second press gives it back.
 * Only the browser has the fullscreen control, so nothing else changes. */
void desktop_browser_fullscreen(void)
{
	if (opened != BROWSER || closing)
		return;
	if (anim_kind == ANIM_WINDOW) {
		anim_kind = ANIM_NONE;
		win_dy = 0;
	}
	if (anim_kind == ANIM_MENU) {
		anim_kind = ANIM_NONE;
		menu_dy = 0;
	}
	menu = false;
	dragging = false;
	if (browser_full) {
		grow_to = full_saved;
		browser_full = false;
		/* Leaving: the desktop comes back at once, so the window
		 * shrinks into a normal frame instead of a bare screen. */
		browser_full_on = false;
		web_fullscreen(false);
	} else {
		full_saved = window;
		grow_to = RECT(0, 0, WIDTH, HEIGHT);
		browser_full = true;
	}
	grow_from = window;
	anim_kind = ANIM_GROW;
	anim_at = glfwGetTime();
	anim_time = ANIM_TIME;
	redraw = true;
	content = true;
}

/* The grow landed: apply the requested fullscreen state to the browser. */
static void finish_grow(void)
{
	window = grow_to;
	if (browser_full_on != browser_full) {
		browser_full_on = browser_full;
		web_fullscreen(browser_full_on);
	}
	redraw = true;
}

enum desktop_action desktop_key(int key, int mods)
{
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
		if (browser_full_on || browser_full)
			desktop_browser_fullscreen();
		else
			toggle_menu(true);
	} else if (key == GLFW_KEY_ESCAPE) {
		if (browser_full_on || browser_full)
			desktop_browser_fullscreen();
		else if (menu)
			toggle_menu(false);
		else if (opened == FILES && client_active(FILES) && files_key(key, mods))
			content = true;
		else
			hide_window(true);
		focus = -1;
	} else if (!menu && opened != NONE) {
		if (!client_active(opened)) {
			if (key == GLFW_KEY_ENTER)
				return launch(opened);
			return DESK_NONE;
		}
		if (key == GLFW_KEY_F11) {
			if (opened == BROWSER)
				desktop_browser_fullscreen();
			else
				toggle_fullscreen();
		} else if (key == GLFW_KEY_F8 && is_files_or_terminal()) {
			russian[opened] = !russian[opened];
		} else if (opened == SNAKE) {
			snake_key(key);
		} else if (opened == STUDIO) {
			studio_key(key);
		} else if (opened == TERMINAL) {
			terminal_key(key, mods);
		} else if (opened == FILES) {
			files_key(key, mods);
		} else if (opened == BROWSER) {
			web_key(key, mods);
		} else if (opened == STYLE) {
			change_theme(KEY, key);
		} else if (opened == IMPORTER) {
			importer_key(key);
		}
		content = true;
	} else if (menu) {
		/* Categories with submenus, power entries below them. */
		if (key == GLFW_KEY_LEFT && category >= 0) {
			category = -1;
			sub_focus = -1;
		} else if (key == GLFW_KEY_RIGHT && focus >= 0 && focus < MENU_CATS) {
			category = focus;
			sub_focus = 0;
		} else if (key == GLFW_KEY_ENTER && category >= 0 && sub_focus >= 0) {
			enum item app = categories[category].apps[sub_focus];

			toggle_menu(false);
			return launch(app);
		} else if (key == GLFW_KEY_ENTER && focus >= MENU_CATS) {
			enum item item = focus == MENU_CATS ? RESTART : SHUTDOWN;

			toggle_menu(false);
			return launch(item);
		} else if (key == GLFW_KEY_ENTER && focus >= 0) {
			category = focus;
			sub_focus = 0;
		} else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
			if (category >= 0) {
				int n = category_apps(category);

				if (n > 0)
					sub_focus = (sub_focus + (key == GLFW_KEY_DOWN ? 1 : n - 1)) % n;
			} else {
				int total = MENU_CATS + 2;

				focus = focus < 0 ? 0 :
					(focus + (key == GLFW_KEY_DOWN ? 1 : total - 1)) % total;
			}
		} else if (key == GLFW_KEY_TAB) {
			focus = (focus + 1) % (MENU_CATS + 2);
			category = -1;
			sub_focus = -1;
		}
		redraw = true;
	} else if (key == GLFW_KEY_ENTER && focus >= 0) {
		return launch(focus);
	} else {
		/* One column of desktop shortcuts. */
		if (focus < 0)
			focus = COMPUTER;
		else if (key == GLFW_KEY_UP || key == GLFW_KEY_LEFT)
			focus = focus <= 0 ? APP_COUNT - 1 : focus - 1;
		else if (key == GLFW_KEY_DOWN || key == GLFW_KEY_RIGHT || key == GLFW_KEY_TAB)
			focus = (focus + 1) % APP_COUNT;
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
	if (menu || restart_visible() || opened == NONE || !client_active(opened))
		return;
	if (opened == TERMINAL)
		terminal_char(ch);
	else if (opened == FILES)
		files_char(ch);
	else if (opened == BROWSER)
		web_char(ch);
	else if (opened == SNAKE)
		snake_key(ch);
	else if (opened == STUDIO)
		studio_key(ch);
	content = true;
}

void desktop_scroll(int steps)
{
	if (menu || auth_visible() || restart_visible() || opened == NONE || !client_active(opened))
		return;
	if (opened == TERMINAL)
		terminal_scroll(steps);
	else if (opened == FILES)
		files_scroll(steps);
	else if (opened == BROWSER)
		web_scroll(steps);
	else if (opened == STUDIO)
		studio_key(steps > 0 ? '+' : '-');
	else if (opened == IMPORTER)
		importer_key(steps > 0 ? GLFW_KEY_UP : GLFW_KEY_DOWN);
	content = true;
}

void desktop_move(int x, int y)
{
	mouse_x = x;
	mouse_y = y;
	if (menu) {
		static int hover = -1;
		int now = menu_row_at(x, y);

		if (now != hover) {
			hover = now;
			redraw = true;
		}
	}
	if (turning && opened == STUDIO) {
		studio_turn(x - grab_x, y - grab_y);
		grab_x = x;
		grab_y = y;
	} else if (opened == FILES && !dragging && !menu && !restart_visible() &&
		   !browser_full_on && files_move(x - client().x, y - client().y)) {
		redraw = true;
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
	if (browser_full_on) {
		/* The fullscreen browser owns the screen: no title bar. */
		if (client_active(opened)) {
			x -= client().x;
			y -= client().y;
			if (opened == BROWSER)
				web_click(x, y);
			content = true;
		}
		return;
	}
	if (contains(control(0), x, y)) {
		hide_window(true);
	} else if (contains(control(1), x, y)) {
		hide_window(false);
	} else if (contains(control(2), x, y)) {
		toggle_fullscreen();
	} else if (!client_active(opened)) {
		if (contains(client(), x, y))
			launch(opened);
		return;
	} else if (y < window.y + TITLE_H) {
		if (!maximized) {
			dragging = true;
			grab_x = x - window.x;
			grab_y = y - window.y;
		}
	} else if (opened == STUDIO) {
		turning = studio_click(x - client().x, y - client().y);
		grab_x = x;
		grab_y = y;
		content = true;
	} else if (opened == STYLE) {
		for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
			struct rect r = sample(i);

			r.h += 40; /* Include the name below the sample. */
			if (contains(r, x, y))
				change_theme(SELECT, i);
		}
	} else {
		x -= client().x;
		y -= client().y;
		if (opened == SNAKE)
			snake_click(x, y);
		else if (opened == FILES)
			files_click(x, y);
		else if (opened == BROWSER)
			web_click(x, y);
		else if (opened == IMPORTER)
			importer_click(x, y);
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
	/* A press lands on settled surfaces, never mid-slide: finish the
	 * running animation before hit-testing so fast clicks aim at the
	 * final geometry. */
	if (anim_kind != ANIM_NONE) {
		int was = anim_kind;

		anim_kind = ANIM_NONE;
		if (closing) {
			closing = false;
			hide_window_now(closing_close);
		} else if (was == ANIM_GROW) {
			finish_grow();
		} else {
			menu_dy = win_dy = 0;
			redraw = true;
		}
	}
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
	if (browser_full_on) {
		/* The fullscreen browser owns every click on the screen. */
		click_window(x, y);
		return DESK_NONE;
	}
	if (contains(start, x, y)) {
		toggle_menu(false);
		return DESK_NONE;
	}
	if (menu) {
		if (category >= 0) {
			int n = category_apps(category);

			for (int i = 0; i < n; i++)
				if (contains(submenu_row(i), x, y)) {
					enum item app = categories[category].apps[i];

					toggle_menu(false);
					return launch(app);
				}
		}
		for (int i = 0; i < MENU_CATS; i++)
			if (contains(category_row(i), x, y)) {
				category = category == i ? -1 : i;
				sub_focus = -1;
				redraw = true;
				return DESK_NONE;
			}
		for (int i = 0; i < 2; i++)
			if (contains(power_row(i), x, y)) {
				toggle_menu(false);
				return launch(i ? SHUTDOWN : RESTART);
			}
		toggle_menu(false);
		if (y < BAR_Y)
			return DESK_NONE;
	}
	if (shown != NONE && running[shown] && contains(win_button, x, y)) {
		if (opened == shown)
			hide_window(false);
		else
			launch(shown);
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
		box(r, 10, HIGHLIGHT);
	artwork(items[i].image, r.x + r.w / 2, r.y + 21, SMALL_ICON);
	center(CAPTION, RECT(r.x, r.y + 38, r.w, 22), WHITE, tr(items[i].label));
}

static void draw_shortcuts(void)
{
	if (!wall_desktop(RECT(0, 0, WIDTH, BAR_Y)))
		gradient(RECT(0, 0, WIDTH, BAR_Y), theme);
	for (int i = 0; i < APP_COUNT; i++)
		draw_shortcut(i, false);
}

static void draw_system(const struct utsname *system)
{
	static const enum message names[] = {
		UI_KERNEL, UI_ARCH, UI_MEMORY, UI_DISPLAY, UI_RENDERER
	};
	int x = window.x + 28, y = window.y + 139;
	struct sysinfo info = { 0 };
	const struct app_reply *r;

	icon(MARK, x + 18, window.y + 78, BLUE);
	text(TITLE, x + 53, window.y + 78, INK, L"Corex");
	for (size_t i = 0; i < ARRAY_SIZE(names); i++)
		text(BODY, x, y + i * 42, GRAY, L"%ls", tr(names[i]));
	x += 181;
	value(BOLD, x, y, 245, INK, system->release, false);
	value(BOLD, x, y + 42, 245, INK, system->machine, false);
	sysinfo(&info);
	r = client_send(COMPUTER, (struct app_event){
		.kind = INFO_SAMPLE,
		.system = { info.totalram * info.mem_unit >> 10, info.freeram * info.mem_unit >> 10,
			    fb_width, fb_height }
	});
	if (!r || !memchr(r->system.display, 0, sizeof(r->system.display)))
		return;
	text(SMALL, x, y + 84, INK, tr(UI_MEM_SIZE), r->system.mb, r->system.percent);
	value(BOLD, x, y + 126, 245, INK, r->system.display, false);
	value(BOLD, x, y + 168, 245, INK, fb_renderer(), false);
	if (gpu_name()[0])
		value(DETAIL, window.x + 28, y + 192, window.w - 56, GRAY, gpu_name(), false);
}

static void draw_style(void)
{
	text(BOLD, window.x + 24, window.y + 66, INK, tr(UI_WALLPAPER));
	for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
		struct rect r = sample(i);
		bool active = i == theme;

		border(r, 6, 3, active ? BLUE : EDGE, CARD);
		gradient(RECT(r.x + 6, r.y + 6, r.w - 12, r.h - 12), i);
		center(BODY, RECT(r.x, r.y + r.h + 6, r.w, 34),
		       active ? BLUE : INK, tr(themes[i]));
	}
	text(SMALL, window.x + 24, window.y + 272, GRAY, tr(UI_UNTIL_RESTART));
}

static void draw_client(void)
{
	if (opened == SNAKE)
		snake_draw(client());
	else if (opened == STUDIO)
		studio_draw(client(), false, menu ? menu_box.x + menu_box.w : 0);
	else if (opened == IMPORTER)
		importer_draw(client());
	else if (opened == TERMINAL)
		terminal_draw(client(), russian[opened], false);
	else if (opened == FILES)
		files_draw(client(), russian[opened], false);
	else if (opened == BROWSER)
		web_draw(client());
}

static void draw_window(const struct utsname *system)
{
	int x = window.x, y = window.y, w = window.w;

	if (browser_full_on) {
		/* The page fills the screen; the browser keeps only its own
		 * exit button in the top-right corner. */
		if (client_active(opened))
			draw_client();
		else
			center(BOLD, RECT(0, 200, WIDTH, 42), RED, tr(UI_CLIENT_FAILED));
		return;
	}
	border(window, 8, 1, EDGE_SOFT, CARD);
	artwork(items[opened].image, x + 22, y + 16, SMALL_ICON);
	center(BOLD, RECT(x + 44, y + 1, w - 88, TITLE_H - 1), INK, tr(items[opened].label));
	for (int i = 0; i < 3; i++) {
		struct rect r = control(i);
		int cx = r.x + r.w / 2, cy = y + 16;

		if (contains(r, mouse_x, mouse_y))
			box(r, 5, MIST);
		if (i == 2) {
			/* Hollow square: the maximize control. */
			box(RECT(cx - 6, cy - 6, 12, 2), 0, INK);
			box(RECT(cx - 6, cy + 4, 12, 2), 0, INK);
			box(RECT(cx - 6, cy - 6, 2, 12), 0, INK);
			box(RECT(cx + 4, cy - 6, 2, 12), 0, INK);
		} else {
			icon(i ? MINIMIZE : CLOSE, cx, cy, INK);
		}
	}
	box(RECT(x + 1, y + TITLE_H, w - 2, 1), 0, EDGE_SOFT);
	if (!client_active(opened)) {
		wchar_t path[48];

		center(BOLD, RECT(x, y + 115, w, 42), RED, tr(UI_CLIENT_FAILED));
		swprintf(path, ARRAY_SIZE(path), L"%s", client_path(opened));
		center(MONO, RECT(x, y + 163, w, 42), INK, path);
		center(SMALL, RECT(x, y + 221, w, 42), GRAY, tr(UI_CLIENT_RETRY));
	} else if (opened == STYLE)
		draw_style();
	else if (opened == COMPUTER)
		draw_system(system);
	else
		draw_client();
}

static struct rect menu_row_rect(int which)
{
	if (which >= 10)
		return submenu_row(which - 10);
	return which < MENU_CATS ? category_row(which) : power_row(which - MENU_CATS);
}

/* One menu row: icon, label and the focus or hover highlight. */
static void draw_menu_row(int which)
{
	struct rect r;
	int cy;
	bool lit;

	if (which >= 10) {
		int i = which - 10;
		enum item app = category >= 0 ? categories[category].apps[i] : NONE;

		r = submenu_row(i);
		cy = r.y + r.h / 2;
		lit = sub_focus == i || contains(r, mouse_x, mouse_y);
		box(r, 7, lit ? HIGHLIGHT : MENU_BG);
		if (app != NONE) {
			artwork(items[app].image, r.x + 22, cy, SMALL_ICON);
			text(SMALL, r.x + 44, cy, INK, L"%ls", tr(items[app].label));
		}
		return;
	}
	r = which < MENU_CATS ? category_row(which) : power_row(which - MENU_CATS);
	cy = r.y + r.h / 2;
	lit = which == focus || contains(r, mouse_x, mouse_y);
	box(r, 7, lit ? HIGHLIGHT : MENU_BG);
	if (which < MENU_CATS) {
		icon(categories[which].image, r.x + 22, cy, categories[which].color);
		text(SMALL, r.x + 44, cy, INK, L"%ls", tr(categories[which].label));
		icon(FORWARD, r.x + r.w - 20, cy, GRAY);
	} else if (which == MENU_CATS) {
		icon(REFRESH, r.x + 22, cy, POWER_ORANGE);
		text(SMALL, r.x + 44, cy, INK, L"%ls", tr(UI_REBOOT));
	} else {
		icon(POWER, r.x + 22, cy, POWER_RED);
		text(SMALL, r.x + 44, cy, INK, L"%ls", tr(UI_SHUTDOWN));
	}
}

static void draw_menu(void)
{
	int y = menu_box.y + menu_dy;

	border(RECT(menu_box.x, y, menu_box.w, menu_box.h), 10, 1, EDGE_SOFT, MENU_BG);
	for (int i = 0; i < MENU_CATS; i++)
		draw_menu_row(i);
	box(RECT(menu_box.x + 16, y + 218, menu_box.w - 32, 1), 0, EDGE_SOFT);
	draw_menu_row(MENU_CATS);
	draw_menu_row(MENU_CATS + 1);
	if (category >= 0) {
		struct rect b = submenu_box();

		border(RECT(b.x, b.y, b.w, b.h), 10, 1, EDGE_SOFT, MENU_BG);
		for (int i = 0; i < category_apps(category); i++)
			draw_menu_row(10 + i);
	}
}

static void draw_bar(void)
{
	int cy = BAR_Y + 20;

	box(RECT(0, BAR_Y, WIDTH, HEIGHT - BAR_Y), 0, BAR_BG);
	/* Start: the logo and the system name, flat on the bar. */
	if (menu)
		box(start, 8, TITLE_BG);
	icon(MARK, 26, cy, BUTTON_MARK);
	text(BOLD, 46, cy, INK, L"Corex");
	for (int i = 0; i < APP_COUNT; i++) {
		struct rect r = pin(i);
		bool active = opened == (enum item)i;

		if (active)
			box(r, 8, TITLE_BG);
		artwork(items[i].image, r.x + r.w / 2, cy, SMALL_ICON);
		if (running[i])
			box(RECT(r.x + 8, r.y + r.h - 3, 17, 3), 1, active ? BUTTON_MARK : EDGE);
	}
	/* The open window keeps a titled button on the bar. */
	if (shown != NONE && running[shown]) {
		struct rect r = win_button;
		bool active = opened == shown;

		box(r, 8, active ? TITLE_BG : PANEL_BG);
		if (active)
			box(RECT(r.x + 8, r.y + r.h - 3, 20, 3), 1, BUTTON_MARK);
		artwork(items[shown].image, r.x + 18, cy, SMALL_ICON);
		text(DETAIL, r.x + 36, cy, active ? INK : GRAY, L"%ls", tr(items[shown].label));
	}
}

static void draw_tray(enum net_mode mode, bool leased)
{
	const wchar_t *name = mode == NET_OFFLINE ? tr(UI_TRAY_OFFLINE) : tr(UI_DISCONNECTED);
	enum icon image = DISCONNECTED;
	int cy = BAR_Y + 20;

	if (leased) {
		name = mode == NET_WIFI ? L"Wi-Fi" : L"Ethernet";
		image = mode == NET_WIFI ? RADIO : ETHERNET;
	}
	box(tray, 0, BAR_BG);
	icon(image, tray.x + 16, cy, GRAY);
	text(DETAIL, tray.x + 30, cy, GRAY, L"%ls", name);
	/* Keyboard layout, like the tray indicator of the reference. */
	box(key_box, 0, BAR_BG);
	icon(KEYBOARD, key_box.x + 10, cy, GRAY);
	text(DETAIL, key_box.x + 22, cy, INK, desktop_russian() ? L"РУ" : L"EN");
}

double desktop_update(bool visible)
{
	static double next_output;
	static bool output;
	bool granted;
	double delay = 0;

	/* The slide interpolates every frame on a fixed step so it never
	 * waits on the minute clock, then hands the last frame back to
	 * redraw; a closing window runs its teardown on the final frame. */
	if (anim_kind != ANIM_NONE) {
		double p = (glfwGetTime() - anim_at) / anim_time;

		if (p >= 1) {
			int was = anim_kind;

			anim_kind = ANIM_NONE;
			if (closing) {
				closing = false;
				hide_window_now(closing_close);
			} else if (was == ANIM_GROW) {
				finish_grow();
			} else {
				menu_dy = win_dy = 0;
				redraw = true;
			}
		} else {
			/* Ease-out: every animation decelerates into its end. */
			double e = 1.0 - (1.0 - p) * (1.0 - p) * (1.0 - p);

			if (anim_kind == ANIM_GROW) {
				window.x = grow_from.x + (int)((grow_to.x - grow_from.x) * e + 0.5);
				window.y = grow_from.y + (int)((grow_to.y - grow_from.y) * e + 0.5);
				window.w = grow_from.w + (int)((grow_to.w - grow_from.w) * e + 0.5);
				window.h = grow_from.h + (int)((grow_to.h - grow_from.h) * e + 0.5);
			} else if (anim_kind == ANIM_MENU)
				menu_dy = (int)(ANIM_SLIDE * (1.0 - e) + 0.5);
			else if (closing)
				win_dy = win_from + (int)((ANIM_SLIDE - win_from) * e + 0.5);
			else
				win_dy = (int)(ANIM_SLIDE * (1.0 - e) + 0.5);
			redraw = true;
			return 0.016;
		}
	}
	/* Drain changes even behind the network and password pages; load the
	 * images only when the desktop actually becomes visible again.
	 */
	icons_dirty |= fb_changed(WATCH_ICONS, ICON_DIR);
	for (int i = 0; i < APP_COUNT; i++) {
		if (i == NETWORK || !client_failed(i))
			continue;
		if (i == TERMINAL)
			terminal_close(); /* Also revokes root below. */
		if (i == IMPORTER)
			importer_close();
		if (opened == (enum item)i) {
			auth_cancel();
			turning = dragging = false;
			redraw = true;
		}
	}
	if (fb_ready(WATCH_REQUEST)) {
		char request = terminal_requested();

		if (request && visible && opened == TERMINAL && !menu &&
		    !auth_visible() && !restart_visible())
			request_access(request);
	}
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
	if (fb_ready(WATCH_PAGE) && web_read() && opened == BROWSER)
		content = true;
	if (web_tick() && opened == BROWSER)
		content = true;
	if (importer_update() && opened == IMPORTER)
		content = true;
	if (program_update() && opened == FILES)
		output = true;
	terminal_watch();
	fb_watch(WATCH_FILES, files_fd());
	fb_watch(WATCH_AUTH, auth_fd());
	fb_watch(WATCH_PAGE, web_fd());
	/* Parse every PTY packet, but during floods show only the newest
	 * state per display interval. Input and the first echo stay immediate.
	 * A hidden window gets a full repaint when restored.
	 */
	if (opened != STUDIO || !visible || dragging || menu || auth_visible() || restart_visible())
		studio_suspend();
	if (!visible || menu || auth_visible() || restart_visible()) {
		output = false;
		goto idle;
	}
	if (dragging || (opened != NONE && !client_active(opened)))
		goto idle;
	if (output && is_files_or_terminal()) {
		double now = glfwGetTime();

		if (!content && !redraw && next_output > now)
			return next_output - now;
		next_output = now + 1.0 / 60;
		content = true;
	}
	output = false;
	if (opened == STUDIO) {
		delay = studio_update(&content);
	} else if (opened == SNAKE) {
		content |= snake_step();
		delay = snake_wait();
	}
	if (delay > 0)
		return delay;
idle:
	/* Sockets, devices and directory watches wake ppoll even during
	 * pause. Only the minute clock still needs a desktop timer.
	 */
	return 60 - time(NULL) % 60;
}

void desktop_shutdown(void)
{
	auth_cancel();
	for (int i = 0; i < APP_COUNT; i++)
		client_close(i);
	importer_close();
	terminal_close();
	files_close();
	web_close();
}

void desktop_draw(const struct network *net, const struct utsname *system, bool full)
{
	static struct rect old;
	static int last_focus;
	static enum net_mode mode;
	static bool leased;
	static time_t minute;
	static size_t cached = SIZE_MAX;
	time_t now = time(NULL);
	bool moved = window.x != old.x || window.y != old.y;

	full |= redraw || (sliding && (!dragging || content)) ||
		(content && opened != NONE && !client_active(opened));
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
	if (icons_dirty) {
		icons_dirty = false;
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
		int save_y = window.y;

		sliding = false;
		if (cached != theme) {
			cache_wallpaper(draw_shortcuts);
			cached = theme;
		}
		/* Slide the window up from the taskbar while it opens; the
		 * bar is painted afterwards and hides the offset edge. */
		window.y += win_dy;
		restore_wallpaper(BAR_Y, window);
		if (!menu && focus >= 0 && !browser_full_on)
			draw_shortcut(focus, true);
		if (opened != NONE)
			draw_window(system);
		window.y = save_y;
		if (menu)
			draw_menu();
		if (full && !browser_full_on) {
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
			studio_draw(client(), true, 0);
		} else {
			draw_client();
			present(client());
		}
	} else if (menu && focus != last_focus) {
		if (last_focus >= 0) {
			draw_menu_row(last_focus);
			present(menu_row_rect(last_focus));
		}
		if (focus >= 0) {
			draw_menu_row(focus);
			present(menu_row_rect(focus));
		}
	}
	last_focus = focus;
	if (!browser_full_on && (full || leased != net->leased || mode != net->mode)) {
		leased = net->leased;
		mode = net->mode;
		draw_tray(mode, leased);
		if (!full) {
			present(tray);
			present(key_box);
		}
	}
	if (!browser_full_on && (full || minute != now / 60)) {
		struct tm tm;

		minute = now / 60;
		gmtime_r(&now, &tm);
		box(clock_box, 0, BAR_BG);
		if (admin) {
			box(RECT(682, 568, 8, 8), 4, DANGER);
			text(DETAIL, 694, 572, RED, L"root");
			text(SMALL, 742, 572, INK, L"%02d:%02d", tm.tm_hour, tm.tm_min);
		} else {
			text(BOLD, 706, 572, INK, L"%02d:%02d", tm.tm_hour, tm.tm_min);
		}
		text(SMALL, 686, 590, GRAY, L"%02d.%02d.%04d", tm.tm_mday,
		     tm.tm_mon + 1, tm.tm_year + 1900);
		if (!full)
			present(clock_box);
	}
	if (full)
		present(RECT(0, 0, WIDTH, HEIGHT));
	redraw = content = false;
}
