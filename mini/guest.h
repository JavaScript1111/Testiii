/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_GUEST_H
#define MINI_GUEST_H

#include <stdbool.h>
#include <sys/ioctl.h>
#include <sys/types.h>

struct guest {
	pid_t pid;
	int fd;
};

bool guest_start(struct guest *child, const struct winsize *tty);
void guest_stop(struct guest *child);

#endif
