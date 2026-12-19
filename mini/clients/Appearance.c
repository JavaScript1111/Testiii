// SPDX-License-Identifier: GPL-2.0-only
#include "api.h"

enum item update(const struct app_event *e, struct app_reply *out)
{
	static int active;

	if (e->kind == OPEN_WINDOW)
		active = e->theme;
	else if (e->kind == SELECT && (unsigned int)e->key < THEME_COUNT)
		active = e->key;
	else if (e->key == GLFW_KEY_RIGHT)
		active = (active + 1) % THEME_COUNT;
	else if (e->key == GLFW_KEY_LEFT)
		active = (active + THEME_COUNT - 1) % THEME_COUNT;
	out->value = active;
	return STYLE;
}
