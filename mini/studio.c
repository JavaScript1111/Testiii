// SPDX-License-Identifier: GPL-2.0-only
/* Interactive 3D viewport. The desktop never calls the animation timer
 * when this window is covered, minimized or being dragged.
 */
#include "apps.h"
#include "clients/api.h"
#include "models.h"
#include "gpu.h"

static const struct rect view = { 16, 17, VIEW_W, VIEW_H };
static const struct rect minus = { 457, 237, 48, 40 }, plus = { 580, 237, 48, 40 };
static const struct rect play = { 457, 296, 171, 46 };
static const struct rect reset = { 597, 19, 32, 32 };
static struct camera camera;
static bool virgl, controls, turning;
static float yaw;
static int move_x, move_y;
static double last_tick, deadline;

#define FRAME_TIME (1.0 / 60)

static void command(int kind, int key)
{
	const struct app_reply *r = client_send(STUDIO, (struct app_event){
		.kind = kind, .key = key,
		.camera = { move_x, move_y, (int)(yaw * 1000 + (yaw < 0 ? -.5f : .5f)) }
	});
	const struct camera *c;

	turning = false;
	move_x = move_y = 0;
	if (!r)
		return;
	c = &r->camera;
	if ((unsigned int)c->model >= MODEL_COUNT || c->zoom < 50 || c->zoom > 160 ||
	    c->yaw < -6284 || c->yaw > 6284 || c->pitch < -1550 || c->pitch > 1550 ||
	    (unsigned int)c->speed > 1000) {
		client_close(STUDIO);
		return;
	}
	controls |= kind == OPEN_WINDOW || c->model != camera.model ||
		    c->speed != camera.speed || c->zoom != camera.zoom;
	camera = *c;
	yaw = c->yaw / 1000.0f;
	last_tick = glfwGetTime();
	deadline = last_tick + FRAME_TIME;
}

void studio_open(void)
{
	command(OPEN_WINDOW, 0);
}

void studio_suspend(void)
{
	/* Time behind a menu or in a minimized window isn't animation time. */
	deadline = 0;
}

/* Even when a tablet reports hundreds of samples per second, send one
 * accumulated rotation to Studio.exe per frame, preserving the final drag.
 */
void studio_turn(int dx, int dy)
{
	turning = true;
	move_x += dx;
	move_y += dy;
}

void studio_key(int key)
{
	if (turning)
		command(TURN, 0);
	command(KEY, key);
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
		studio_key('r');
	else
		for (int i = 0; i < MODEL_COUNT; i++)
			if (contains(choice(i), x, y))
				studio_key('1' + i);
	return false;
}

double studio_update(bool *dirty)
{
	double now, elapsed;

	if ((gpu_required() && gpu_device() != GL_GPU) || (!camera.speed && !turning))
		return 0;
	now = glfwGetTime();
	if (turning) {
		if (!*dirty && now < deadline)
			return deadline - now;
		command(TURN, 0);
		*dirty = true;
		return 0;
	}
	if (!deadline) {
		last_tick = now;
		deadline = now + FRAME_TIME;
	}
	if (now < deadline)
		return deadline - now;
	/* Keep the display on a steady time grid. One late wake-up shouldn't
	 * shift every later frame. Skip missed frames, never replay a backlog.
	 */
	elapsed = now - last_tick;
	/* Don't abruptly drop to a fraction of normal angular speed if the
	 * display takes 100 ms. Bound only long host stalls / VM resumes.
	 */
	yaw += (elapsed > .25 ? .25 : elapsed) * camera.speed * .001;
	if (yaw > 6.2831853f)
		yaw -= 6.2831853f;
	last_tick = now;
	deadline += FRAME_TIME;
	if (deadline < now + FRAME_TIME * .5)
		deadline = now + FRAME_TIME;
	*dirty = true;
	return deadline - now;
}

static struct rect at(struct rect area, struct rect r)
{
	r.x += area.x;
	r.y += area.y;
	return r;
}

void studio_draw(struct rect area, bool partial, int clip_left)
{
	static const enum message names[] = { UI_ISLAND, UI_KNOT, UI_ROBOT };
	int x = area.x, y = area.y;
	struct rect r = at(area, view);
	const struct mesh *mesh;
	wchar_t percent[8];
	const wchar_t *badge = L"CPU · 3D";
	bool hardware, rendered;

	if (gpu_required() && gpu_device() != GL_GPU) {
		/* The desktop remains usable. Never silently reroute a strict
		 * 3D session through the software rasterizer on a device loss.
		 */
		center(BOLD, RECT(x, y + 132, area.w, 42), RED, tr(UI_GPU_REQUIRED));
		center(SMALL, RECT(x, y + 179, area.w, 42), INK, tr(UI_GPU_HELP));
		if (gpu_name()[0]) {
			wchar_t name[64];
			int left;

			swprintf(name, ARRAY_SIZE(name), L"%s", gpu_name());
			left = (area.w - text_width(DETAIL, name)) / 2;
			value(DETAIL, x + (left > 36 ? left : 36), y + 251, area.w - 72,
			      GRAY, gpu_name(), false);
		}
		return;
	}
	mesh = model_frame(camera.model, yaw, camera.pitch * .001f, camera.zoom * .01f);
	rendered = draw_mesh(r, mesh, partial, clip_left);
	if (rendered != virgl) {
		virgl = rendered;
		controls = true;
	}
	if (partial && !controls)
		return;
	controls = false;
	box(RECT(x + 450, y + 12, 188, 340), 0, CARD);
	text(BOLD, x + 461, y + 34, INK, tr(UI_MODEL));
	box(at(area, reset), 8, PAPER);
	icon(REFRESH, x + 613, y + 35, BLUE);
	for (int i = 0; i < MODEL_COUNT; i++) {
		bool active = camera.model == i;
		struct rect button = at(area, choice(i));

		box(button, 9, active ? PRIMARY : PAPER);
		text(DETAIL, x + 471, button.y + 20, active ? WHITE : GRAY, L"%d", i + 1);
		text(SMALL, x + 495, button.y + 20, active ? WHITE : INK, tr(names[i]));
	}
	text(DETAIL, x + 461, y + 217, GRAY, tr(UI_ZOOM));
	box(at(area, minus), 8, PAPER);
	box(at(area, plus), 8, PAPER);
	center(BOLD, at(area, minus), BLUE, L"–");
	center(BOLD, at(area, plus), BLUE, L"+");
	swprintf(percent, ARRAY_SIZE(percent), L"%d%%", camera.zoom);
	center(DETAIL, RECT(x + 505, y + 237, 75, 40), INK, percent);
	box(at(area, play), 10, camera.speed ? HIGHLIGHT : PRIMARY);
	center(SMALL, at(area, play), WHITE, tr(camera.speed ? UI_PAUSE : UI_ROTATE));
	box(RECT(x + 16, y + 355, 612, 37), 0, CARD);
	r = RECT(x + 16, y + 357, 127, 32);
	hardware = virgl && gpu_device() == GL_GPU;
	if (virgl)
		badge = hardware ? L"VirGL · GPU" : gpu_device() == GL_CPU ? L"VirGL · CPU" : L"VirGL · 3D";
	box(r, 8, hardware ? 0x153b32 : HIGHLIGHT);
	center(DETAIL, r, hardware ? SUCCESS : BLUE, badge);
	text(DETAIL, x + 157, y + 373, GRAY, tr(UI_VIEW_HINT));
	if (partial) {
		present(RECT(x + 450, y + 12, 188, 340));
		present(RECT(x + 16, y + 355, 612, 37));
	}
}
