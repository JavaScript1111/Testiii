// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <string.h>

int main(void)
{
	char name[80];

	puts("Type your name:");
	fflush(stdout);
	if (!fgets(name, sizeof(name), stdin))
		return 1;
	name[strcspn(name, "\r\n")] = 0;
	printf("Welcome, %s!\n", name);
	fflush(stdout);
	return 0;
}
