// SPDX-License-Identifier: GPL-2.0-only
/* Win32 end of the window service. The host passes a private packet socket
 * as the standard handles. A normal console is not a desktop connection.
 */
#include <windows.h>
#include "api.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
	HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
	struct app_event event;
	DWORD bytes;

	if (argc != 2 || strcmp(argv[1], "--desktop")) {
		puts("This application needs the Mini Linux desktop. Open /Apps in Files.");
		fflush(stdout);
		return 1;
	}
	while (ReadFile(input, &event, sizeof(event), &bytes, NULL) && bytes == sizeof(event)) {
		struct app_reply reply = { 0 };

		reply.version = CLIENT_VERSION;
		reply.item = update(&event, &reply);
		if (!WriteFile(output, &reply, sizeof(reply), &bytes, NULL) || bytes != sizeof(reply))
			return 1;
	}
	return 0;
}
