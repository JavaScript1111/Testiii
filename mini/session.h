/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_SESSION_H
#define MINI_SESSION_H

#include <stdbool.h>
#include <sys/ioctl.h>
#include <sys/types.h>

struct session {
	pid_t pid;
	int fd, request, pidfd;
	bool terminal;
};

#define SESSION_INIT { .fd = -1, .request = -1, .pidfd = -1 }

bool session_start(struct session *child, const struct winsize *tty, bool root);
void session_stop(struct session *child);
bool session_ended(const struct session *child);

#endif
