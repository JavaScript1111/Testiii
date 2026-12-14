// SPDX-License-Identifier: GPL-2.0-only
/* Snake.exe owns the entire board and game rules. The host supplies the
 * monotonic timer and paints the returned grid, including on restoration.
 */
#include "api.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const struct square initial[] = {
	{ 10, 8 }, { 9, 8 }, { 8, 8 }, { 7, 8 }, { 7, 9 }, { 7, 10 }, { 6, 10 }, { 5, 10 }
};
static struct game g;
static int turns[2], queued;

static void reset(void)
{
	memcpy(g.body, initial, sizeof(initial));
	g.length = sizeof(initial) / sizeof(*initial);
	g.apple = (struct square){ 14, 8 };
	g.heading = EAST;
	g.score = queued = 0;
	g.state = READY;
}

static void turn(int direction)
{
	int last = queued ? turns[queued - 1] : g.heading;

	if (g.state == READY)
		g.state = PLAYING;
	/* Buffer a quick corner, but never reverse into the neck. */
	if (g.state == PLAYING && queued < 2 && last % 2 != direction % 2)
		turns[queued++] = direction;
}

static void key(int code)
{
	switch (code) {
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
		if (g.state == LOST || g.state == WON)
			reset();
		g.state = g.state == PLAYING ? PAUSED : PLAYING;
		break;
	}
}

static void place_apple(void)
{
	char used[CELLS] = { 0 };
	int skip = rand() % (CELLS - g.length);

	for (int i = 0; i < g.length; i++)
		used[g.body[i].y * GRID + g.body[i].x] = 1;
	/* Select a free square even when there's only one left. */
	for (int i = 0; i < CELLS; i++) {
		if (!used[i] && !skip--) {
			g.apple = (struct square){ i % GRID, i / GRID };
			return;
		}
	}
}

static void step(void)
{
	struct square next = g.body[0];
	int eat;

	if (queued) {
		g.heading = turns[0];
		turns[0] = turns[1];
		queued--;
	}
	next.x += (g.heading == EAST) - (g.heading == WEST);
	next.y += (g.heading == SOUTH) - (g.heading == NORTH);
	eat = next.x == g.apple.x && next.y == g.apple.y;
	g.state = LOST;
	if (next.x >= GRID || next.y >= GRID)
		return;
	/* The tail vacates its square on the same tick, unless we grow. */
	for (int i = 0; i < g.length - !eat; i++)
		if (g.body[i].x == next.x && g.body[i].y == next.y)
			return;
	g.length += eat;
	memmove(g.body + 1, g.body, (g.length - 1) * sizeof(*g.body));
	g.body[0] = next;
	g.score += eat;
	if (g.score > g.best)
		g.best = g.score;
	g.state = g.length == CELLS ? WON : PLAYING;
	if (eat && g.state != WON)
		place_apple();
}

enum item update(const struct app_event *e, struct app_reply *out)
{
	if (e->kind == OPEN_WINDOW) {
		srand(time(NULL));
		g.best = e->best;
		reset();
	} else if (e->kind == KEY) {
		key(e->key);
	} else if (e->kind == TICK && g.state == PLAYING) {
		step();
	} else if (e->kind == SUSPEND && g.state == PLAYING) {
		g.state = PAUSED;
	}
	g.period_ms = g.score >= 25 ? 90 : 240 - g.score * 6;
	out->game = g;
	return SNAKE;
}
