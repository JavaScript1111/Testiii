// SPDX-License-Identifier: GPL-2.0-only
/* Browser commands for both toolbar clicks and keyboard shortcuts. */
#include "api.h"

enum item update(const struct app_event *e, struct app_reply *out)
{
	int key = e->key;

	if (e->kind == OPEN_WINDOW || key == GLFW_KEY_F5)
		out->action = RELOAD;
	else if (key == GLFW_KEY_BACKSPACE)
		out->action = PARENT_DIR;
	else if (e->browser.file && key == GLFW_KEY_ENTER)
		out->action = OPEN_ENTRY;
	else if (e->browser.mounted)
		out->action = READ_ONLY;
	else if (key == GLFW_KEY_N)
		out->action = ADD_DIR;
	else if (key == GLFW_KEY_P)
		out->action = ADD_APP;
	else if (key == GLFW_KEY_INSERT)
		out->action = ADD_FILE;
	else if (e->browser.file && (key == GLFW_KEY_C || key == GLFW_KEY_X))
		out->action = REMEMBER;
	else if (key == GLFW_KEY_V && e->browser.clipboard)
		out->action = INSERT_COPY;
	else if (e->browser.file && key == GLFW_KEY_F4)
		out->action = RENAME_ENTRY;
	else if (e->browser.file && key == GLFW_KEY_DELETE)
		out->action = e->browser.directory ? REMOVE_FOLDER : REMOVE_ENTRY;
	return FILES;
}
