// SPDX-License-Identifier: GPL-2.0-only
/* Interactive 3D viewport. The desktop never calls the animation timer
 * when this window is covered, minimized or being dragged.
 */
#include "apps.h"
#include "models.h"

static const struct rect view = { 16, 17, VIEW_W, VIEW_H };
static const struct rect minus = { 457, 237, 48, 40 }, plus = { 580, 237, 48, 40 };
static const struct rect play = { 457, 296, 171, 46 };
static const struct rect reset = { 597, 19, 32, 32 };
static enum model model;
static bool spinning, accelerated, controls;
static int zoom;
static float yaw, pitch;
static double last_tick;

static void select_model(enum model which)
{
	model = which;
	make_model(model);
	zoom = 100;
	yaw = model == KNOT ? .03f : -.45f;
	pitch = model == ISLAND ? .33f : .12f;
	controls = true;
}

void studio_open(void)
{
	select_model(ISLAND);
	last_tick = glfwGetTime();
	spinning = true;
}

void studio_turn(int dx, int dy)
{
	controls |= spinning;
	spinning = false;
	yaw += dx * .012f;
	pitch += dy * .012f;
	if (pitch > 1.55f)
		pitch = 1.55f;
	if (pitch < -1.55f)
		pitch = -1.55f;
}

void studio_key(int key)
{
	if (key == GLFW_KEY_ENTER || key == ' ') {
		spinning = !spinning;
		last_tick = glfwGetTime();
	} else if (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT) {
		studio_turn(key == GLFW_KEY_LEFT ? -13 : 13, 0);
	} else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
		studio_turn(0, key == GLFW_KEY_UP ? -12 : 12);
	} else if (key == '+' || key == '=') {
		if (zoom < 160)
			zoom += 10;
	} else if (key == '-') {
		if (zoom > 50)
			zoom -= 10;
	} else if (key >= '1' && key < '1' + MODEL_COUNT) {
		select_model(key - '1');
	} else if (key == 'r' || key == 'R' || key == GLFW_KEY_HOME) {
		select_model(model);
	} else {
		return;
	}
	controls = true;
}

static struct rect choice(int i)
{
	return RECT(457, 60 + 46 * i, 171, 40);
}

bool studio_click(int x, int y)
{
	if (contains(view, x, y)) {
		studio_turn(0, 0);
		return true;
	}
	if (contains(play, x, y))
		studio_key(' ');
	else if (contains(minus, x, y))
		studio_key('-');
	else if (contains(plus, x, y))
		studio_key('+');
	else if (contains(reset, x, y))
		select_model(model);
	else
		for (int i = 0; i < MODEL_COUNT; i++)
			if (contains(choice(i), x, y))
				select_model(i);
	return false;
}

double studio_update(bool *dirty)
{
	double now, elapsed, period = 1.0 / (accelerated ? 60 : 30);

	if (!spinning)
		return 1;
	now = glfwGetTime();
	elapsed = now - last_tick;
	if (elapsed < period)
		return period - elapsed;
	/* Do not run catch-up frames after a slow display or a hidden window. */
	yaw += (elapsed > .1 ? period : elapsed) * .69;
	if (yaw > 6.2831853f)
		yaw -= 6.2831853f;
	last_tick = now;
	*dirty = true;
	return period;
}

static struct rect at(struct rect area, struct rect r)
{
	r.x += area.x;
	r.y += area.y;
	return r;
}

void studio_draw(struct rect area, bool partial, bool covered)
{
	static const enum message names[] = { UI_ISLAND, UI_KNOT, UI_ROBOT };
	int x = area.x, y = area.y;
	struct rect r = at(area, view);
	const struct mesh *mesh = project_model(yaw, pitch, zoom / 100.0f);
	wchar_t percent[8];
	bool gpu = draw_mesh(r, mesh, partial, !covered);

	if (!covered && gpu != accelerated) {
		accelerated = gpu;
		controls = true;
	}
	if (partial && !controls)
		return;
	controls = false;
	box(RECT(x + 450, y + 12, 188, 340), 0, WHITE);
	text(BOLD, x + 461, y + 34, INK, tr(UI_MODEL));
	box(at(area, reset), 8, PAPER);
	icon(REFRESH, x + 613, y + 35, BLUE);
	for (int i = 0; i < MODEL_COUNT; i++) {
		bool active = model == (enum model)i;
		struct rect button = at(area, choice(i));

		box(button, 9, active ? BLUE : PAPER);
		text(DETAIL, x + 471, button.y + 20, active ? WHITE : GRAY, L"%d", i + 1);
		text(SMALL, x + 495, button.y + 20, active ? WHITE : INK, tr(names[i]));
	}
	text(DETAIL, x + 461, y + 217, GRAY, tr(UI_ZOOM));
	box(at(area, minus), 8, PAPER);
	box(at(area, plus), 8, PAPER);
	center(BOLD, at(area, minus), BLUE, L"–");
	center(BOLD, at(area, plus), BLUE, L"+");
	swprintf(percent, ARRAY_SIZE(percent), L"%d%%", zoom);
	center(DETAIL, RECT(x + 505, y + 237, 75, 40), INK, percent);
	box(at(area, play), 10, spinning ? 0x162858 : BLUE);
	center(SMALL, at(area, play), WHITE, tr(spinning ? UI_PAUSE : UI_ROTATE));
	box(RECT(x + 16, y + 355, 612, 37), 0, WHITE);
	r = RECT(x + 16, y + 357, 127, 32);
	box(r, 8, accelerated ? 0xd4f6ed : 0xe3efff);
	center(DETAIL, r, accelerated ? 0x09624e : BLUE,
	       accelerated ? L"VirGL · 3D" : L"CPU · 3D");
	text(DETAIL, x + 157, y + 373, GRAY, tr(UI_VIEW_HINT));
	if (partial) {
		present(RECT(x + 450, y + 12, 188, 340));
		present(RECT(x + 16, y + 355, 612, 37));
	}
}
