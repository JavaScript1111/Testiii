/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_SESSION_H
#define MINI_SESSION_H

#include <stdbool.h>
#include <sys/ioctl.h>
#include <sys/types.h>

#define SHELL_PATH "/etc/console"
#define FILES_PATH "/bin/fileops"

struct program {
	const char *path, *name;
	const struct document *source;
};

struct session {
	pid_t pid;
	int fd, request, pidfd;
	bool terminal, program;
};

#define SESSION_INIT { .fd = -1, .request = -1, .pidfd = -1 }

/* On failure errno is from the actual setup/exec, not a subsequent send. */
bool session_start(struct session *child, const struct winsize *tty, bool root,
		   const struct program *app);
/* Return the child wait status, not a signal sent by the panel itself. */
int session_stop(struct session *child);
bool session_ended(const struct session *child);

#endif
