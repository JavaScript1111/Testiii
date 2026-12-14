// SPDX-License-Identifier: GPL-2.0-only
/* Format the live machine's display and RAM statistics. */
#include "api.h"
#include <stdio.h>

enum item update(const struct app_event *e, struct app_reply *out)
{
	unsigned int total = e->system.total;

	if (total) {
		out->system.mb = total / 1024;
		out->system.percent = (uint64_t)e->system.available * 100 / total;
	}
	snprintf(out->system.display, sizeof(out->system.display), "%d x %d",
		 e->system.width, e->system.height);
	return COMPUTER;
}
