// SPDX-License-Identifier: GPL-2.0-only
// Standalone Win32 console counterpart to the graphical JavaScript example.
#include <stdio.h>

int main(void)
{
	char line[32];
	unsigned int n = 0;

	puts("Enter or + adds one, r resets, q quits.");
	for (;;) {
		printf("Counter: %u  > ", n);
		fflush(stdout);
		if (!fgets(line, sizeof(line), stdin) || *line == 'q')
			return 0;
		if (*line == 'r')
			n = 0;
		else if (*line == '+' || *line == '\n')
			n++;
	}
}
