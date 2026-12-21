// SPDX-License-Identifier: GPL-2.0-only
/* Two sources, one destination. Installation and opening an installed
 * application are always two separate user decisions.
 */
#include "api.h"

enum item update(const struct app_event *e, struct app_reply *out)
{
	int key = e->key, index = e->inbox.index;

	if (e->kind == OPEN_WINDOW || key == GLFW_KEY_F5) {
		out->action = INBOX_REFRESH;
	} else if (e->kind == SELECT) {
		index = key;
	} else if (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT || key == GLFW_KEY_TAB) {
		out->action = INBOX_TAB;
	} else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
		index += key == GLFW_KEY_UP ? -1 : 1;
	} else if (key == GLFW_KEY_PAGE_UP || key == GLFW_KEY_PAGE_DOWN) {
		index += key == GLFW_KEY_PAGE_UP ? -IMPORT_ROWS : IMPORT_ROWS;
	} else if (key == GLFW_KEY_HOME || key == GLFW_KEY_END) {
		index = key == GLFW_KEY_HOME ? 0 : e->inbox.count - 1;
	} else if (key == GLFW_KEY_ENTER && e->inbox.compatible) {
		out->action = e->inbox.installed ? SHOW_APP : INSTALL;
	}
	if (index != e->inbox.index && e->inbox.count) {
		out->action = INBOX_SELECT;
		out->value = index < 0 ? 0 : index >= e->inbox.count ? e->inbox.count - 1 : index;
	}
	return IMPORTER;
}
