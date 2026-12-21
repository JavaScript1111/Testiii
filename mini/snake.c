// SPDX-License-Identifier: GPL-2.0-only
/* Native grid widget and clock for the Win32 Snake application. */
#include "apps.h"
#include "clients/api.h"

#define TILE 18

static const struct { int x, y; } delta[] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };
static const struct rect arrows[] = {
	{ 406, 160, 42, 39 }, { 452, 203, 42, 39 },
	{ 406, 203, 42, 39 }, { 360, 203, 42, 39 }
};
static const struct rect button = { 356, 270, 142, 45 };
static struct game game;
static double deadline;

static bool inside(struct square point)
{
	return point.x < GRID && point.y < GRID;
}

/* Coordinates supplied by a client must never escape the game widget. */
static void send_event(int kind, int key)
{
	const struct app_reply *r = client_send(SNAKE, (struct app_event){
		.kind = kind, .key = key, .best = game.best
	});
	const struct game *g;

	if (!r)
		return;
	g = &r->game;
	if ((unsigned int)g->state > WON || (unsigned int)g->heading > WEST ||
	    g->length < 1 || g->length > CELLS || !inside(g->apple) ||
	    g->period_ms < 90 || g->period_ms > 240)
		goto invalid;
	for (int i = 0; i < g->length; i++)
		if (!inside(g->body[i]))
			goto invalid;
	if (game.state != PLAYING || kind == TICK)
		deadline = glfwGetTime() + g->period_ms / 1000.0;
	game = *g;
	return;
invalid:
	client_close(SNAKE);
}

void snake_open(void)
{
	send_event(OPEN_WINDOW, 0);
}

void snake_pause(void)
{
	if (game.state == PLAYING)
		send_event(SUSPEND, 0);
}

void snake_key(int key)
{
	send_event(KEY, key);
}

void snake_click(int x, int y)
{
	static const int keys[] = { GLFW_KEY_UP, GLFW_KEY_RIGHT, GLFW_KEY_DOWN, GLFW_KEY_LEFT };

	if (contains(button, x, y))
		snake_key(' ');
	for (size_t i = 0; i < ARRAY_SIZE(arrows); i++)
		if (contains(arrows[i], x, y))
			snake_key(keys[i]);
}

bool snake_step(void)
{
	if (game.state != PLAYING || glfwGetTime() < deadline)
		return false;
	send_event(TICK, 0);
	return true;
}

double snake_wait(void)
{
	double remaining = deadline - glfwGetTime();

	if (game.state != PLAYING || !client_active(SNAKE))
		return 0;
	return remaining > 0 ? remaining : 0.001;
}

static void board(int x, int y)
{
	int dx = delta[game.heading].x, dy = delta[game.heading].y;
	int ax = x + game.apple.x * TILE, ay = y + game.apple.y * TILE;

	box(RECT(x - 4, y - 4, GRID * TILE + 8, GRID * TILE + 8), 7, 0x0a1b32);
	for (int j = 0; j < GRID; j++) {
		for (int i = 0; i < GRID; i++) {
			struct rect tile = RECT(x + i * TILE, y + j * TILE, TILE, TILE);

			box(tile, 0, (i + j) % 2 ? 0x152d45 : 0x1a374e);
		}
	}
	if (game.state != WON) {
		box(RECT(ax + 2, ay + 4, 14, 13), 6, 0xff4655);
		box(RECT(ax + 5, ay + 6, 3, 3), 1, WHITE);
		box(RECT(ax + 9, ay, 6, 4), 2, 0x98f448);
	}
	for (int i = game.length - 1; i >= 0; i--) {
		int bx = x + game.body[i].x * TILE, by = y + game.body[i].y * TILE;

		if (i) {
			box(RECT(bx + 1, by + 1, 16, 16), 5, i % 2 ? 0x41de96 : 0x23c99c);
			continue;
		}
		box(RECT(bx, by, TILE, TILE), 6, 0xb5fc46);
		for (int side = -4; side <= 4; side += 8) {
			int ex = bx + 7 + dx * 3 + dy * side;
			int ey = by + 7 + dy * 3 + dx * side;

			box(RECT(ex, ey, 4, 4), 2, BLACK);
		}
	}
}

void snake_draw(struct rect area)
{
	static const enum message labels[] = {
		UI_NEW_GAME, UI_PLAYING, UI_PAUSED,
		UI_LOST, UI_WON
	};
	static const enum message actions[] = {
		UI_PLAY, UI_PAUSE, UI_RESUME,
		UI_RETRY, UI_RETRY
	};
	static const wchar_t *const keys[] = { L"↑", L"→", L"↓", L"←" };
	int x = area.x, y = area.y;
	struct rect r = RECT(x + button.x, y + button.y, button.w, button.h);
	wchar_t number[24];

	/* Reset the text and antialiased corners even on a partial redraw. */
	box(RECT(x + 10, y + 8, GAME_W - 16, GAME_H - 18), 0, CARD);
	board(x + 18, y + 18);
	center(CAPTION, RECT(r.x, y + 12, r.w, 28), GRAY, tr(UI_SCORE));
	swprintf(number, ARRAY_SIZE(number), L"%d", game.score);
	center(TITLE, RECT(r.x, y + 42, r.w, 42), INK, number);
	swprintf(number, ARRAY_SIZE(number), tr(UI_BEST), game.best);
	center(DETAIL, RECT(r.x, y + 85, r.w, 28), GRAY, number);
	center(CAPTION, RECT(r.x, y + 118, r.w, 30), game.state == LOST ? RED : BLUE, tr(labels[game.state]));
	for (size_t i = 0; i < ARRAY_SIZE(arrows); i++) {
		struct rect a = arrows[i];

		a.x += x;
		a.y += y;
		button_label(a, 9, NORMAL_BUTTON, BOLD, keys[i]);
	}
	button_label(r, 10, game.state == LOST ? DANGER_BUTTON : NORMAL_BUTTON,
		     CAPTION, tr(actions[game.state]));
	center(DETAIL, RECT(r.x, y + 319, r.w, 28), GRAY, tr(UI_SPACE));
}
