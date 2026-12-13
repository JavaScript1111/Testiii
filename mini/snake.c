// SPDX-License-Identifier: GPL-2.0-only
/* The game uses the desktop's monotonic clock, not a busy render loop. */
#include "apps.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GRID 18
#define TILE 18
#define CELLS (GRID * GRID)

enum direction { NORTH, EAST, SOUTH, WEST };
struct square {
	int x, y;
};

static const struct square delta[] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };
static const struct square initial[] = {
	{ 10, 8 }, { 9, 8 }, { 8, 8 }, { 7, 8 }, { 7, 9 }, { 7, 10 }, { 6, 10 }, { 5, 10 }
};
static const struct rect arrows[] = {
	{ 406, 160, 42, 39 }, { 452, 203, 42, 39 },
	{ 406, 203, 42, 39 }, { 360, 203, 42, 39 }
};
static const struct rect button = { 356, 270, 142, 45 };
static enum { READY, PLAYING, PAUSED, LOST, WON } state;
static struct square body[CELLS], apple;
static enum direction heading, turns[2];
static int queued, length, best;
static double deadline;

static int score(void)
{
	return length - (int)ARRAY_SIZE(initial);
}

static double period(void)
{
	return score() >= 25 ? 0.09 : 0.24 - score() * 0.006;
}

void snake_open(void)
{
	memcpy(body, initial, sizeof(initial));
	length = ARRAY_SIZE(initial);
	apple = (struct square){ 14, 8 };
	heading = EAST;
	queued = 0;
	state = READY;
	srand(time(NULL));
}

void snake_pause(void)
{
	if (state == PLAYING)
		state = PAUSED;
}

static void toggle(void)
{
	if (state == PLAYING) {
		snake_pause();
		return;
	}
	if (state == LOST || state == WON)
		snake_open();
	state = PLAYING;
	deadline = glfwGetTime() + period();
}

static void turn(enum direction direction)
{
	enum direction last = queued ? turns[queued - 1] : heading;

	if (state == READY)
		toggle();
	/* Buffer a quick corner, but never reverse into the neck. */
	if (state == PLAYING && queued < 2 && (last % 2 != direction % 2))
		turns[queued++] = direction;
}

void snake_key(int key)
{
	switch (key) {
	case GLFW_KEY_UP:
	case 'W':
	case 'w':
		turn(NORTH);
		break;
	case GLFW_KEY_RIGHT:
	case 'D':
	case 'd':
		turn(EAST);
		break;
	case GLFW_KEY_DOWN:
	case 'S':
	case 's':
		turn(SOUTH);
		break;
	case GLFW_KEY_LEFT:
	case 'A':
	case 'a':
		turn(WEST);
		break;
	case GLFW_KEY_ENTER:
	case ' ':
		toggle();
		break;
	}
}

void snake_click(int x, int y)
{
	if (contains(button, x, y))
		toggle();
	for (size_t i = 0; i < ARRAY_SIZE(arrows); i++)
		if (contains(arrows[i], x, y))
			turn(i);
}

static void place_apple(void)
{
	bool used[CELLS] = { false };
	int skip = rand() % (CELLS - length);

	for (int i = 0; i < length; i++)
		used[body[i].y * GRID + body[i].x] = true;
	/* Select a free square even when there's only one left. */
	for (int i = 0; i < CELLS; i++) {
		if (!used[i] && !skip--) {
			apple = (struct square){ i % GRID, i / GRID };
			return;
		}
	}
}

bool snake_step(void)
{
	struct square next;
	bool eat;

	if (state != PLAYING || glfwGetTime() < deadline)
		return false;
	if (queued) {
		heading = turns[0];
		turns[0] = turns[1];
		queued--;
	}
	next.x = body[0].x + delta[heading].x;
	next.y = body[0].y + delta[heading].y;
	eat = next.x == apple.x && next.y == apple.y;
	state = LOST;
	if (next.x < 0 || next.x >= GRID || next.y < 0 || next.y >= GRID)
		return true;
	/* The tail vacates its square on the same tick, unless we grow. */
	for (int i = 0; i < length - (eat ? 0 : 1); i++)
		if (body[i].x == next.x && body[i].y == next.y)
			return true;
	length += eat;
	memmove(body + 1, body, (length - 1) * sizeof(*body));
	body[0] = next;
	if (score() > best)
		best = score();
	state = length == CELLS ? WON : PLAYING;
	if (eat && state != WON)
		place_apple();
	deadline = glfwGetTime() + period();
	return true;
}

double snake_wait(void)
{
	double remaining = deadline - glfwGetTime();

	if (state != PLAYING)
		return 1;
	return remaining > 0 ? remaining : 0.001;
}

static void board(int x, int y)
{
	struct square d = delta[heading];
	int ax = x + apple.x * TILE, ay = y + apple.y * TILE;

	box(RECT(x - 4, y - 4, GRID * TILE + 8, GRID * TILE + 8), 7, 0x0a1b32);
	for (int j = 0; j < GRID; j++) {
		for (int i = 0; i < GRID; i++) {
			struct rect tile = RECT(x + i * TILE, y + j * TILE, TILE, TILE);

			box(tile, 0, (i + j) % 2 ? 0x152d45 : 0x1a374e);
		}
	}
	if (state != WON) {
		box(RECT(ax + 2, ay + 4, 14, 13), 6, 0xff4655);
		box(RECT(ax + 5, ay + 6, 3, 3), 1, WHITE);
		box(RECT(ax + 9, ay, 6, 4), 2, 0x98f448);
	}
	for (int i = length - 1; i >= 0; i--) {
		int bx = x + body[i].x * TILE, by = y + body[i].y * TILE;

		if (i) {
			box(RECT(bx + 1, by + 1, 16, 16), 5, i % 2 ? 0x41de96 : 0x23c99c);
			continue;
		}
		box(RECT(bx, by, TILE, TILE), 6, 0xb5fc46);
		for (int side = -4; side <= 4; side += 8) {
			int ex = bx + 7 + d.x * 3 + d.y * side;
			int ey = by + 7 + d.y * 3 + d.x * side;

			box(RECT(ex, ey, 4, 4), 2, INK);
		}
	}
}

void snake_draw(struct rect area)
{
	static const wchar_t *const labels[] = {
		L"Новая игра", L"В игре", L"Пауза",
		L"Конец игры", L"Победа!"
	};
	static const wchar_t *const actions[] = {
		L"Играть", L"Пауза", L"Продолжить",
		L"Ещё раз", L"Ещё раз"
	};
	static const wchar_t *const keys[] = { L"↑", L"→", L"↓", L"←" };
	int x = area.x, y = area.y;
	struct rect r = RECT(x + button.x, y + button.y, button.w, button.h);
	wchar_t number[24];

	/* Reset the text and antialiased corners even on a partial redraw. */
	box(RECT(x + 10, y + 8, GAME_W - 16, GAME_H - 18), 0, WHITE);
	board(x + 18, y + 18);
	center(CAPTION, RECT(r.x, y + 12, r.w, 28), GRAY, L"Счёт");
	swprintf(number, ARRAY_SIZE(number), L"%d", score());
	center(TITLE, RECT(r.x, y + 42, r.w, 42), INK, number);
	swprintf(number, ARRAY_SIZE(number), L"Рекорд: %d", best);
	center(DETAIL, RECT(r.x, y + 85, r.w, 28), GRAY, number);
	center(CAPTION, RECT(r.x, y + 118, r.w, 30), state == LOST ? RED : BLUE, labels[state]);
	for (size_t i = 0; i < ARRAY_SIZE(arrows); i++) {
		struct rect a = arrows[i];

		a.x += x;
		a.y += y;
		box(a, 9, PAPER);
		center(BOLD, a, INK, keys[i]);
	}
	box(r, 10, state == LOST ? RED : BLUE);
	center(CAPTION, r, WHITE, actions[state]);
	center(DETAIL, RECT(r.x, y + 319, r.w, 28), GRAY, L"Пробел / Enter");
}
