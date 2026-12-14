// SPDX-License-Identifier: GPL-2.0-only
#include "language.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

static const wchar_t *const messages[][2] = {
#define MSG(key, en, ru) \
	[UI_##key] = { L##en, L##ru },
#include "messages.def"
#undef MSG
};
static enum language current;

void set_language(enum language choice)
{
	const char *welcome = choice == ENGLISH ? "/run/start/en.txt" : "/run/start/ru.txt";

	current = choice;
	setenv("LANG", current == ENGLISH ? "en_US.UTF-8" : "ru_RU.UTF-8", 1);
	/* These templates already belong to guest. Never open or clobber a
	 * destination the serial user may have made while choosing a language.
	 * A live restart may have already consumed this template.
	 */
	if (syscall(SYS_renameat2, AT_FDCWD, welcome, AT_FDCWD, "/home/guest/Welcome.txt",
		    RENAME_NOREPLACE) && errno != EEXIST && errno != ENOENT)
		perror("Welcome.txt");
}

const wchar_t *tr(enum message key)
{
	return messages[key][current];
}
