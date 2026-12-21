// SPDX-License-Identifier: GPL-2.0-only
#include "language.h"
#include "fb.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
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

void describe_failure(wchar_t *out, size_t len, int error, int status)
{
	static const enum message reasons[] = {
		[ENOENT] = UI_MISSING, [EACCES] = UI_DENIED, [EPERM] = UI_DENIED,
		[ENOEXEC] = UI_BAD_FORMAT, [EIO] = UI_IO_ERROR, [ENOMEM] = UI_NO_MEMORY,
		[ENOTDIR] = UI_NOT_DIR, [EISDIR] = UI_IS_DIR, [EEXIST] = UI_EXISTS,
		[EBUSY] = UI_BUSY, [EROFS] = UI_READ_ONLY, [ENOSPC] = UI_NO_SPACE,
		[EMFILE] = UI_TOO_MANY_FILES, [ENFILE] = UI_TOO_MANY_FILES,
		[ESTALE] = UI_ITEM_CHANGED, [ENOTEMPTY] = UI_ITEM_CHANGED,
		[ENAMETOOLONG] = UI_TOO_LONG,
	};

	if (WIFSIGNALED(status))
		swprintf(out, len, tr(UI_SIGNAL), WTERMSIG(status));
	else if (WIFEXITED(status) && WEXITSTATUS(status))
		swprintf(out, len, tr(UI_EXIT_STATUS), WEXITSTATUS(status));
	else if (!error)
		swprintf(out, len, L"%ls", tr(UI_NO_REPLY));
	else if ((unsigned int)error < ARRAY_SIZE(reasons) && reasons[error])
		swprintf(out, len, L"%ls  (errno %d)", tr(reasons[error]), error);
	else
		swprintf(out, len, L"%s  (errno %d)", strerror(error), error);
}
