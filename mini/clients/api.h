/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_CLIENT_API_H
#define MINI_CLIENT_API_H

/* Private window service, shared by the native host and the Win32 clients.
 * One event, one reply. No pointers, paths, credentials or display handles.
 * All scalar fields in the wire format are 32 bits except the grid pairs.
 */
#include <stdint.h>

#define CLIENT_VERSION 1
#define APP_DIR "/Apps"

enum item {
	COMPUTER, NETWORK, STYLE, FILES, TERMINAL, SNAKE, STUDIO, IMPORTER, BROWSER,
	APP_COUNT, RESTART = APP_COUNT, SHUTDOWN, NONE
};

enum event { OPEN_WINDOW, KEY, SELECT, TURN, TICK, SUSPEND, INFO_SAMPLE };

struct app_event {
	int kind, key;
	union {
		struct { int dx, dy, yaw; } camera;
		struct { int cols, rows, control, active; } tty;
		struct { int total, available, width, height; } system;
		struct { int list, wifi, selected, rows, count, proceed; } net;
		struct { int file, directory, mounted, clipboard; } browser;
		struct { int index, count, installed, compatible; } inbox;
		int theme, best;
	};
};

/* The native service owns the PTY, the privileged file worker, network
 * operations and password screen. Clients never supply a command line.
 */
enum tty_action { TTY_NONE, TTY_OPEN, TTY_SEND, TTY_SCROLL };
enum link_action {
	LINK_NONE, WIRED, SCAN, MANUAL, DISCONNECT, PROBE, RENEW, OFFLINE,
	PROCEED, REFRESH_LIST, SELECT_ROW, CONNECT
};
enum browser_action {
	BROWSE_NONE, PARENT_DIR, RELOAD, OPEN_ENTRY, READ_ONLY, ADD_DIR, ADD_APP,
	ADD_FILE, REMEMBER, INSERT_COPY, RENAME_ENTRY, REMOVE_ENTRY, REMOVE_FOLDER
};
enum import_action { INBOX_NONE, INBOX_TAB, INBOX_REFRESH, INBOX_SELECT, INSTALL, SHOW_APP };

#define THEME_COUNT 3
#define IMPORT_ROWS 5
#define GRID 18
#define CELLS (GRID * GRID)

enum direction { NORTH, EAST, SOUTH, WEST };
enum play_state { READY, PLAYING, PAUSED, LOST, WON };

struct square {
	uint8_t x, y;
};

struct game {
	int state, heading, length, score, best, period_ms;
	struct square apple, body[CELLS];
};

/* Angles and rates in milliradians and milliradians per second. */
struct camera {
	int model, zoom, yaw, pitch, speed;
};

struct app_reply {
	int version, item, action, value;
	union {
		struct camera camera;
		struct game game;
		struct { int mb, percent; char display[24]; } system;
		char sequence[8];
	};
};

/* Both ABIs must agree even though the clients use 32-bit pointers and
 * the host uses 64-bit ones. Bump the version on protocol changes.
 */
_Static_assert(sizeof(struct app_event) == 32, "event size");
_Static_assert(sizeof(struct app_reply) == 692, "reply size");

#if defined(_WIN32) || defined(MINI_NATIVE_CLIENT)
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

/* The PE and native builds share the same controller. Neither is in panel. */
enum item update(const struct app_event *event, struct app_reply *out);
#else
#include <stdbool.h>

const char *client_path(enum item item);
enum item client_find(const char *path, const char *name);
bool client_active(enum item item);
bool client_failed(enum item item);
void client_close(enum item item);
const struct app_reply *client_send(enum item item, struct app_event event);
#endif

#endif
