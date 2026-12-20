// SPDX-License-Identifier: GPL-2.0-only
/* The address bar, page buffer and fetch belong to the native window
 * service; this controller only completes the window handshake.
 */
#include "api.h"

enum item update(const struct app_event *e, struct app_reply *out)
{
	(void)e;
	out->action = 0;
	return BROWSER;
}
