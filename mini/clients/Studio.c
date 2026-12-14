// SPDX-License-Identifier: GPL-2.0-only
/* Interactive camera controller. A spin command describes continuous motion;
 * the graphics service samples it on its own clock, without per-frame IPC.
 */
#include "api.h"
#include "../models.h"

static struct camera view;

static void select_model(int model)
{
	view.model = model;
	view.zoom = 100;
	view.yaw = model == KNOT ? 30 : -450;
	view.pitch = model == ISLAND ? 330 : 120;
}

static void turn(int dx, int dy)
{
	view.speed = 0;
	view.yaw = (view.yaw + dx * 12) % 6283;
	view.pitch += dy * 12;
	if (view.pitch > 1550)
		view.pitch = 1550;
	if (view.pitch < -1550)
		view.pitch = -1550;
}

enum item update(const struct app_event *e, struct app_reply *out)
{
	int key = e->key;

	view.yaw = e->camera.yaw;
	if (e->kind == OPEN_WINDOW) {
		select_model(ISLAND);
		view.speed = 690;
	} else if (e->kind == TURN) {
		turn(e->camera.dx, e->camera.dy);
	} else if (key == GLFW_KEY_ENTER || key == ' ') {
		view.speed = view.speed ? 0 : 690;
	} else if (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT) {
		turn(key == GLFW_KEY_LEFT ? -13 : 13, 0);
	} else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
		turn(0, key == GLFW_KEY_UP ? -12 : 12);
	} else if (key == '+' || key == '=') {
		if (view.zoom < 160)
			view.zoom += 10;
	} else if (key == '-') {
		if (view.zoom > 50)
			view.zoom -= 10;
	} else if (key >= '1' && key < '1' + MODEL_COUNT) {
		select_model(key - '1');
	} else if (key == 'r' || key == 'R' || key == GLFW_KEY_HOME) {
		select_model(view.model);
	}
	out->camera = view;
	return STUDIO;
}
