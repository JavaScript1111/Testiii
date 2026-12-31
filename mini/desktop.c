// SPDX-License-Identifier: GPL-2.0-only
/* One foreground window. Other launched applications keep their own state. */
#include "desktop.h"
#include "apps.h"
#include "gpu.h"
#include "rootfs.h"
#include "auth.h"
#include "restart.h"
#include "program.h"
#include "sound.h"
#include "web.h"
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <time.h>

#define BAR_Y 540
#define TITLE_H 52
#define PER_ROW 3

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

static struct rect positions[] = {
	[COMPUTER] = { 180, 104, 488, 370 },
	[STYLE] = { 180, 104, 488, 332 },
	[FILES] = { 140, 18, FILES_W, TITLE_H + FILES_H },
	[TERMINAL] = { 144, 18, TERM_W, TITLE_H + TERM_H },
	[SNAKE] = { 278, 62, GAME_W, TITLE_H + GAME_H },
	[STUDIO] = { 146, 18, STUDIO_W, TITLE_H + STUDIO_H },
	[IMPORTER] = { 153, 28, IMPORT_W, TITLE_H + IMPORT_H },
	[BROWSER] = { 132, 40, WEB_W, TITLE_H + WEB_H },
};

static const enum message themes[] = { UI_OCEAN, UI_SUNSET, UI_GRAPHITE };

_Static_assert(ARRAY_SIZE(themes) == THEME_COUNT, "Appearance.exe theme count");

static const struct rect start = { 10, 546, 122, 48 }, tray = { 535, 540, 137, 60 };
static const struct rect clock_box = { 674, 540, 126, 60 }, menu_box = { 10, 60, 288, 476 };
/* Speaker button in the clock strip's left end; its popup sits above the bar. */
static const struct rect vol_btn = { 676, 552, 28, 36 }, vol_box = { 548, 428, 240, 112 };
static struct rect window, saved_window;
static enum item opened = NONE, requested = NONE;
static bool running[APP_COUNT], russian[APP_COUNT];
static int focus = -1;
static size_t theme;
static bool menu, redraw, content, dragging, turning, admin, sliding, icons_dirty;
static bool maximized;
/* True fullscreen (the leftmost control): the window covers the whole
 * screen including the taskbar area, keeping its title frame. */
static bool true_full, true_was_max;
static struct rect true_saved;
/* Browser fullscreen: the window covers the whole screen. browser_full
 * is the requested state, browser_full_on the applied one after the grow
 * animation lands. */
static bool browser_full, browser_full_on;
static struct rect full_saved;
static int grab_x, grab_y;
/* Animations: eased slides and a window grow, driven by frame steps. */
#define ANIM_NONE 0
#define ANIM_MENU 1
#define ANIM_WINDOW 2
#define ANIM_GROW 3
#define ANIM_TIME 0.22
#define ANIM_SLIDE 64
static int menu_dy, win_dy, anim_kind;
static int menu_from;
static bool menu_closing;
/* Volume popup: slides up from the bar like the Start menu. */
static bool vol_open, vol_drag, vol_anim;
static int vol_dy;
static double vol_at;
static void volume_click(int x, int y);
static void volume_close(void);
static void volume_set_at(int x);
static void volume_toggle(void);
static int win_from;
static double anim_at, anim_time;
static struct rect grow_from, grow_to;
static bool closing, closing_close;

/* Nine icons fill the grid left to right, row by row; the taskbar
 * keeps room for the tray. */
_Static_assert(APP_COUNT == PER_ROW * PER_ROW, "desktop icon grid");

static struct rect shortcut(int i)
{
	return RECT(6 + i % PER_ROW * 138, 15 + i / PER_ROW * 124, 136, 118);
}

static struct rect pin(int i)
{
	return RECT(151 + i * 42, 546, 40, 48);
}

static struct rect entry(int i)
{
	/* Six-pixel gaps keep the rows readable; menu_dy slides the open. */
	return RECT(menu_box.x + 10, menu_box.y + menu_dy + 63 + 37 * i,
		    menu_box.w - 20, 31);
}

static struct rect control(int i)
{
	return RECT(window.x + window.w - 62 - 56 * i, window.y + 4, 56, 44);
}

/* In fullscreen the window covers the screen and only the exit
 * button stays, in the same top-right corner as the title controls. */
static struct rect full_exit(void)
{
	return RECT(window.x + window.w - 62, window.y + 6, 50, 38);
}

/* Two different fullscreen glyphs, one per mode, and each keeps the
 * SAME shape whether the mode is active or not — activating a mode
 * must never redesign its button under the pointer.
 *
 * Maximize (control 2): a window frame — a hollow square — that fills
 * the button when maximized and shrinks to its centre when restored.
 *
 * True fullscreen (control 3): four corner brackets pointing OUTWARD
 * toward the screen edges; while active they collapse inward. */
static void maximize_glyph(struct rect r, uint32_t color, bool active)
{
	int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
	int o = active ? 9 : 5;

	box(RECT(cx - o, cy - o, 2 * o, 2), 0, color);
	box(RECT(cx - o, cy + o - 2, 2 * o, 2), 0, color);
	box(RECT(cx - o, cy - o, 2, 2 * o), 0, color);
	box(RECT(cx + o - 2, cy - o, 2, 2 * o), 0, color);
}

static void truefull_glyph(struct rect r, uint32_t color, bool active)
{
	int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
	int o = active ? 4 : 8;

	box(RECT(cx - o, cy - o, 6, 2), 0, color);
	box(RECT(cx - o, cy - o, 2, 6), 0, color);
	box(RECT(cx + o - 6, cy - o, 6, 2), 0, color);
	box(RECT(cx + o - 2, cy - o, 2, 6), 0, color);
	box(RECT(cx - o, cy + o - 2, 6, 2), 0, color);
	box(RECT(cx - o, cy + o - 6, 2, 6), 0, color);
	box(RECT(cx + o - 6, cy + o - 2, 6, 2), 0, color);
	box(RECT(cx + o - 2, cy + o - 6, 2, 6), 0, color);
}

static bool is_files_or_terminal(void)
{
	return opened == FILES || opened == TERMINAL;
}

/* Fixed-size clients keep their natural size. When the window grows
 * past it (maximize), the content is centered in the frame instead of
 * stranded in the top-left corner of a mostly empty window. */
static int content_off_x(void)
{
	int nat = opened < APP_COUNT ? positions[opened].w : window.w;

	return window.w > nat ? (window.w - nat) / 2 : 0;
}

static int content_off_y(void)
{
	int nat = opened < APP_COUNT ? positions[opened].h : window.h;

	return window.h > nat ? (window.h - nat) / 2 : 0;
}

static struct rect sample(int i)
{
	return RECT(window.x + content_off_x() + 24 + 150 * i,
		    window.y + content_off_y() + 116, 140, 100);
}

static struct rect client(void)
{
	if (browser_full_on)
		return window; /* fullscreen: the page takes the whole screen */
	if (opened == BROWSER || opened >= APP_COUNT)
		return RECT(window.x, window.y + TITLE_H, window.w,
			    window.h - TITLE_H);
	{
		struct rect nat = positions[opened];
		int w = nat.w < window.w ? nat.w : window.w;
		int h = nat.h - TITLE_H < window.h - TITLE_H ?
			nat.h - TITLE_H : window.h - TITLE_H;

		return RECT(window.x + (window.w - w) / 2,
			    window.y + TITLE_H + (window.h - TITLE_H - h) / 2,
			    w, h);
	}
}

void desktop_init(void)
{
	admin = auth_resume();
	sound_ready();
}

void desktop_background(void)
{
	if (!wall_desktop(RECT(0, 0, WIDTH, HEIGHT)))
		box(RECT(0, 0, WIDTH, HEIGHT), 0, theme_flat(theme));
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
		if (close)
			sound_beep(392, 55);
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
	maximized = true_full = false;
	browser_full = browser_full_on = false;
	web_fullscreen(false);
	closing = false;
	if (anim_kind == ANIM_WINDOW) {
		anim_kind = ANIM_NONE;
		win_dy = 0;
	}
	redraw = true;
}

static enum desktop_action launch(enum item item)
{
	focus = -1;
	menu = menu_closing = turning = dragging = false;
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
	window = positions[item];
	maximized = true_full = false;
	browser_full = browser_full_on = false;
	web_fullscreen(false);
	anim_kind = ANIM_WINDOW;
	anim_at = glfwGetTime();
	anim_time = ANIM_TIME;
	win_dy = ANIM_SLIDE;
	sound_click();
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
	turning = false;
	if (opened == SNAKE)
		snake_pause();
	dragging = false;
	if (!menu) {
		menu = true;
		menu_from = menu_closing ? menu_dy : ANIM_SLIDE;
		menu_closing = false;
		menu_dy = menu_from;
		focus = keyboard ? 0 : -1;
		anim_kind = ANIM_MENU;
		anim_at = glfwGetTime();
		anim_time = ANIM_TIME;
	} else if (!menu_closing) {
		/* Slide back down behind the taskbar before unmapping,
		 * mirroring the opening instead of vanishing at once. */
		menu_closing = true;
		menu_from = menu_dy;
		anim_kind = ANIM_NONE;
		anim_at = glfwGetTime();
		anim_time = ANIM_TIME * 0.8;
		focus = -1;
	} else {
		/* A second press mid-slide reverses into the opening. */
		menu_closing = false;
		menu_from = menu_dy;
		focus = keyboard ? 0 : -1;
		anim_kind = ANIM_MENU;
		anim_at = glfwGetTime();
		anim_time = ANIM_TIME * 0.8;
	}
	redraw = true;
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
	if (menu_closing) {
		menu_closing = false;
		menu = false;
		menu_dy = 0;
	}
	if (true_full) {
		/* The maximize control from true fullscreen: back to the
		 * maximized frame above the taskbar. */
		true_full = false;
		grow_to = RECT(0, 0, WIDTH, BAR_Y);
		maximized = true;
	} else if (maximized) {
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

/* True fullscreen: the window takes the whole screen, taskbar
 * included, but keeps its title frame with the controls. */
static void toggle_true_fullscreen(void)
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
	if (menu_closing) {
		menu_closing = false;
		menu = false;
		menu_dy = 0;
	}
	if (true_full) {
		grow_to = true_saved;
		maximized = true_was_max;
		true_full = false;
	} else {
		true_saved = window;
		true_was_max = maximized;
		grow_to = RECT(0, 0, WIDTH, HEIGHT);
		true_full = true;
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
	menu_closing = false;
	menu = false;
	menu_dy = 0;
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

bool desktop_growing(void)
{
	return anim_kind == ANIM_GROW;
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
		if (browser_full_on || browser_full)
			desktop_browser_fullscreen();
		else
			toggle_menu(true);
	} else if (key == GLFW_KEY_ESCAPE) {
		if (browser_full_on || browser_full)
			desktop_browser_fullscreen();
		else if (menu)
			toggle_menu(false);
		else if (true_full)
			toggle_true_fullscreen();
		else if (maximized)
			toggle_fullscreen();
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
				toggle_true_fullscreen();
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
	} else if (key == GLFW_KEY_ENTER && focus >= 0) {
		return launch(focus);
	} else {
		if (!menu && (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT ||
			      key == GLFW_KEY_UP || key == GLFW_KEY_DOWN)) {
			if (focus < 0)
				focus = COMPUTER;
			else {
				int col = focus % PER_ROW, row = focus / PER_ROW;

				if (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT)
					col = (col + (key == GLFW_KEY_RIGHT ? 1 : PER_ROW - 1)) %
					      PER_ROW;
				else
					row = (row + (key == GLFW_KEY_DOWN ? 1 : PER_ROW - 1)) %
					      PER_ROW;
				focus = row * PER_ROW + col;
			}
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
	if (vol_drag && vol_open) {
		volume_set_at(x);
	} else if (turning && opened == STUDIO) {
		studio_turn(x - grab_x, y - grab_y);
		grab_x = x;
		grab_y = y;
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
		if (contains(full_exit(), x, y)) {
			desktop_browser_fullscreen();
			return;
		}
		if (client_active(opened)) {
			x -= client().x;
			y -= client().y;
			if (opened == BROWSER)
				web_click(x, y);
			content = true;
		}
		return;
	}
	if (contains(control(3), x, y)) {
		/* The leftmost control: true fullscreen on every window.
		 * The browser already takes the whole screen there; other
		 * windows cover the taskbar too but keep their frame. */
		if (opened == BROWSER)
			desktop_browser_fullscreen();
		else
			toggle_true_fullscreen();
	} else if (contains(control(2), x, y)) {
		/* Fullscreen on every window. The browser takes the whole
		 * screen, others maximize over the desktop and keep the
		 * taskbar. */
		if (opened == BROWSER)
			desktop_browser_fullscreen();
		else
			toggle_fullscreen();
	} else if (contains(control(0), x, y)) {
		hide_window(true);
	} else if (contains(control(1), x, y)) {
		hide_window(false);
	} else if (!client_active(opened)) {
		if (contains(client(), x, y))
			launch(opened);
		return;
	} else if (y < window.y + TITLE_H) {
		if (!maximized && !true_full) {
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
	turning = dragging = vol_drag = false;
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
	if (vol_open && !contains(vol_btn, x, y)) {
		struct rect panel = RECT(vol_box.x, vol_box.y + vol_dy,
					 vol_box.w, vol_box.h);

		if (contains(panel, x, y)) {
			volume_click(x, y - vol_dy);
			return DESK_NONE;
		}
		volume_close();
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
	if (contains(vol_btn, x, y)) {
		volume_toggle();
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
		box(r, 12, PRIMARY);
	artwork(items[i].image, r.x + r.w / 2, r.y + 44, LARGE_ICON);
	center(CAPTION, RECT(r.x, r.y + 90, r.w, 26), WHITE, tr(items[i].label));
}

static void draw_shortcuts(void)
{
	if (!wall_desktop(RECT(0, 0, WIDTH, BAR_Y)))
		box(RECT(0, 0, WIDTH, BAR_Y), 0, theme_flat(theme));
	for (int i = 0; i < APP_COUNT; i++)
		draw_shortcut(i, false);
}

static void draw_system(const struct utsname *system)
{
	static const enum message names[] = {
		UI_KERNEL, UI_ARCH, UI_MEMORY, UI_DISPLAY, UI_RENDERER
	};
	int x = window.x + content_off_x() + 28;
	int y = window.y + content_off_y() + 159;
	struct sysinfo info = { 0 };
	const struct app_reply *r;

	icon(MARK, x + 18, window.y + content_off_y() + 98, BLUE);
	text(TITLE, x + 53, window.y + content_off_y() + 98, INK, L"Corex");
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
		value(DETAIL, window.x + content_off_x() + 28, y + 192,
		      window.w - content_off_x() - 56, GRAY, gpu_name(), false);
}

static void draw_style(void)
{
	text(BOLD, window.x + content_off_x() + 24,
	     window.y + content_off_y() + 86, INK, tr(UI_WALLPAPER));
	for (size_t i = 0; i < ARRAY_SIZE(themes); i++) {
		struct rect r = sample(i);
		bool active = i == theme;

		border(r, 6, 3, active ? BLUE : EDGE, CARD);
		gradient(RECT(r.x + 6, r.y + 6, r.w - 12, r.h - 12), i);
		center(BODY, RECT(r.x, r.y + r.h + 6, r.w, 34),
		       active ? BLUE : INK, tr(themes[i]));
	}
	text(SMALL, window.x + content_off_x() + 24,
	     window.y + content_off_y() + 292, GRAY, tr(UI_UNTIL_RESTART));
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
		/* The page fills the screen; only the exit button stays in
		 * the top-right corner, where the title controls were. */
		uint32_t fg;

		if (client_active(opened))
			draw_client();
		else
			center(BOLD, RECT(0, 200, WIDTH, 42), RED, tr(UI_CLIENT_FAILED));
		fg = button_box(full_exit(), 9, NORMAL_BUTTON);
		truefull_glyph(full_exit(), fg, true);
		return;
	}
	/* A window flush with the screen edge has square corners: the
	 * rounded radius would let the desktop wallpaper bleed through
	 * the four corners. Floating windows keep their rounding. */
	border(window, maximized || true_full ? 0 : 14, 1, EDGE, CARD);
	artwork(items[opened].image, x + 30, y + 26, SMALL_ICON);
	text(BOLD, x + 56, y + 26, INK, L"%ls", tr(items[opened].label));
	/* Four controls on every window, left to right: true fullscreen,
	 * maximize, minimize, close. control(3) is the leftmost slot. */
	for (int i = 0; i < 4; i++) {
		int cx = control(i).x + 28;
		struct rect r = RECT(cx - 20, y + 7, 40, 38);
		bool active = (i == 3 && true_full) ||
			      (i == 2 && (maximized || browser_full));
		uint32_t fg = button_box(r, 9, active ? CHOSEN_BUTTON : NORMAL_BUTTON);

		if (i == 3)
			truefull_glyph(r, fg, active);
		else if (i == 2)
			maximize_glyph(r, fg, active);
		else
			icon(i ? MINIMIZE : CLOSE, cx, y + 26, fg);
	}
	box(RECT(x + 1, y + TITLE_H, w - 2, 1), 0, EDGE);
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

static void draw_entry(int i)
{
	struct rect r = entry(i);
	int cy = r.y + r.h / 2;

	box(r, 0, CARD);
	if (i == focus)
		box(r, 9, HIGHLIGHT);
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
	int y = menu_box.y + menu_dy;

	border(RECT(menu_box.x, y, menu_box.w, menu_box.h), 16, 1, EDGE, CARD);
	icon(MARK, 47, y + 32, BLUE);
	text(BOLD, 80, y + 32, INK, L"Corex");
	box(RECT(28, y + 59, 250, 1), 0, EDGE);
	for (int i = 0; i < NONE; i++)
		draw_entry(i);
}

static void draw_bar(void)
{
	box(RECT(0, BAR_Y, WIDTH, HEIGHT - BAR_Y), 0, PAPER);
	button_box(start, 10, menu ? CHOSEN_BUTTON : NORMAL_BUTTON);
	icon(MARK, 42, 570, BUTTON_MARK);
	text(BOLD, 68, 570, BUTTON_TEXT, tr(UI_START));
	box(RECT(141, 554, 1, 32), 0, EDGE);
	for (int i = 0; i < APP_COUNT; i++) {
		struct rect r = pin(i);
		bool active = opened == (enum item)i;

		if (active)
			box(r, 9, MIST);
		artwork(items[i].image, r.x + r.w / 2, 569, SMALL_ICON);
		if (running[i])
			box(RECT(r.x + 10, r.y + r.h - 3, 26, 3), 1, active ? BLUE : GRAY);
	}
	box(RECT(672, 554, 1, 32), 0, EDGE);
}

/* A small loudspeaker drawn from boxes: body and horn, then either
 * the sound arcs or the mute cross. */
static void draw_speaker(struct rect r, bool muted)
{
	box(RECT(r.x, r.y + 7, 5, 6), 1, INK);
	box(RECT(r.x + 5, r.y + 4, 4, 12), 1, INK);
	box(RECT(r.x + 9, r.y + 1, 4, 18), 1, INK);
	box(RECT(r.x + 13, r.y + 4, 3, 12), 1, INK);
	if (muted) {
		for (int i = 0; i < 4; i++) {
			box(RECT(r.x + 14 + i * 3, r.y + 4 + i * 3, 2, 2), 0, RED);
			box(RECT(r.x + 14 + i * 3, r.y + 16 - i * 3, 2, 2), 0, RED);
		}
	} else {
		box(RECT(r.x + 17, r.y + 5, 2, 10), 1, INK);
		box(RECT(r.x + 20, r.y + 2, 2, 16), 1, INK);
	}
}

static struct rect vol_track(int base_y)
{
	return RECT(vol_box.x + 16, base_y + 48, vol_box.w - 32, 10);
}

static struct rect vol_mute(int base_y)
{
	return RECT(vol_box.x + 16, base_y + 72, vol_box.w - 32, 28);
}

static void volume_set_at(int x)
{
	struct rect track = vol_track(vol_box.y);
	int value = (x - track.x) * 100 / track.w;

	value = value < 0 ? 0 : value > 100 ? 100 : value;
	sound_set_volume(value);
	sound_beep(700, 25);
	redraw = true;
}

static void volume_close(void)
{
	if (!vol_open)
		return;
	vol_open = false;
	vol_drag = false;
	vol_anim = true;
	vol_at = glfwGetTime();
	redraw = true;
}

static void volume_toggle(void)
{
	if (vol_open) {
		volume_close();
		return;
	}
	vol_open = true;
	vol_dy = vol_box.h;
	vol_anim = true;
	vol_at = glfwGetTime();
	redraw = true;
}

/* y arrives in unshifted popup coordinates. */
static void volume_click(int x, int y)
{
	struct rect track = vol_track(vol_box.y);

	if (contains(RECT(track.x, track.y - 8, track.w, track.h + 16), x, y)) {
		vol_drag = true;
		volume_set_at(x);
	} else if (contains(vol_mute(vol_box.y), x, y)) {
		sound_set_muted(!sound_muted());
		if (!sound_muted())
			sound_beep(700, 40);
		redraw = true;
	}
}

static void draw_volume(void)
{
	struct rect r = RECT(vol_box.x, vol_box.y + vol_dy, vol_box.w, vol_box.h);
	struct rect track = vol_track(r.y);
	int shown = sound_muted() ? 0 : sound_volume();
	int fill = (track.w * shown + 50) / 100;

	border(r, 12, 1, EDGE, CARD);
	text(BOLD, r.x + 16, r.y + 24, INK, L"%ls", tr(UI_VOLUME));
	text(BOLD, r.x + r.w - 52, r.y + 24, INK, L"%d%%", shown);
	box(track, 5, EDGE);
	if (fill > 0)
		box(RECT(track.x, track.y, fill, track.h), 5, BLUE);
	box(RECT(track.x + fill - 5, track.y - 4, 10, 18), 4, INK);
	button_box(vol_mute(r.y), 9, NORMAL_BUTTON);
	center(SMALL, vol_mute(r.y), BUTTON_TEXT,
	       tr(sound_muted() ? UI_UNMUTE : UI_MUTE));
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
	x = tray.x + 43;
	box(tray, 0, PAPER);
	icon(image, x - 23, 570, INK);
	text(DETAIL, x, 570, INK, L"%ls", name);
}

double desktop_update(bool visible)
{
	static double next_output;
	static bool output;
	bool granted;
	double delay = 0;

	/* The Start menu slides back down on the same fixed step; only the
	 * final frame unmaps it, so a click mid-slide can still reverse. */
	if (menu_closing) {
		double p = (glfwGetTime() - anim_at) / anim_time;

		if (p >= 1) {
			menu_closing = false;
			menu = false;
			menu_dy = 0;
			redraw = true;
		} else {
			double e = p * p;

			menu_dy = menu_from + (int)((ANIM_SLIDE - menu_from) * e + 0.5);
			redraw = true;
			return 0.016;
		}
	}
	if (vol_anim) {
		double p = (glfwGetTime() - vol_at) / (ANIM_TIME * 0.8);

		if (p >= 1) {
			vol_anim = false;
			vol_dy = vol_open ? 0 : vol_box.h;
			redraw = true;
		} else {
			double e = 1.0 - (1.0 - p) * (1.0 - p) * (1.0 - p);

			vol_dy = vol_open ? (int)(vol_box.h * (1.0 - e) + 0.5)
					  : (int)(vol_box.h * e + 0.5);
			redraw = true;
			return 0.016;
		}
	}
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
				menu_dy = menu_from + (int)((0 - menu_from) * e + 0.5);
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
		sound_error();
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
		if (vol_open || vol_anim)
			draw_volume();
		if (full && !browser_full_on && !true_full) {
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
			draw_entry(last_focus);
			present(entry(last_focus));
		}
		draw_entry(focus);
		present(entry(focus));
	}
	last_focus = focus;
	if (!browser_full_on && !true_full && (full || leased != net->leased || mode != net->mode)) {
		leased = net->leased;
		mode = net->mode;
		draw_tray(mode, leased);
		if (!full)
			present(tray);
	}
	if (!browser_full_on && !true_full && (full || minute != now / 60)) {
		struct tm tm;

		minute = now / 60;
		gmtime_r(&now, &tm);
		box(clock_box, 0, PAPER);
		if (admin) {
			struct rect r = RECT(680, 546, 52, 24);

			box(r, 6, DANGER);
			center(DETAIL, r, WHITE, L"root");
		}
		draw_speaker(RECT(679, 561, 24, 20), sound_muted());
		text(admin ? SMALL : BOLD, admin ? 738 : 731, 557, INK,
		     L"%02d:%02d", tm.tm_hour, tm.tm_min);
		text(SMALL, 712, 583, GRAY, L"%02d.%02d.%04d", tm.tm_mday,
		     tm.tm_mon + 1, tm.tm_year + 1900);
		if (!full)
			present(clock_box);
	}
	if (full)
		present(RECT(0, 0, WIDTH, HEIGHT));
	redraw = content = false;
}
