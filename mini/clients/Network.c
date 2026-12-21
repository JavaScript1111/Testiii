// SPDX-License-Identifier: GPL-2.0-only
/* Choose link actions and navigate the paginated scan results. Credentials
 * are always edited and submitted on a separate, native screen.
 */
#include "api.h"

enum item update(const struct app_event *e, struct app_reply *out)
{
	int key = e->key, row = e->net.selected, rows = e->net.rows;

	if (key == GLFW_KEY_F1) {
		out->action = WIRED;
	} else if (key == GLFW_KEY_F2) {
		out->action = SCAN;
	} else if (key == GLFW_KEY_F3) {
		out->action = MANUAL;
	} else if (e->net.list && rows > 0) {
		if (key == GLFW_KEY_F5)
			out->action = REFRESH_LIST;
		else if (key == GLFW_KEY_ENTER && e->net.count)
			out->action = CONNECT;
		else if (key == GLFW_KEY_UP)
			row--;
		else if (key == GLFW_KEY_DOWN)
			row++;
		else if (key == GLFW_KEY_LEFT)
			row -= rows;
		else if (key == GLFW_KEY_RIGHT)
			row = (row / rows + 1) * rows;
		if (row != e->net.selected && row >= 0 && row < e->net.count) {
			out->action = SELECT_ROW;
			out->value = row;
		}
	} else if (key == GLFW_KEY_ENTER && e->net.proceed) {
		out->action = PROCEED;
	} else if (key == GLFW_KEY_F7) {
		out->action = OFFLINE;
	} else if (key == GLFW_KEY_F4 && e->net.wifi) {
		out->action = DISCONNECT;
	} else if (key == GLFW_KEY_F6) {
		out->action = RENEW;
	} else if (key == GLFW_KEY_F5) {
		out->action = PROBE;
	}
	return NETWORK;
}
