/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_ROOTFS_H
#define MINI_ROOTFS_H

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/syscall.h>
#include <unistd.h>

#define ICON_DIR "/usr/share/icons/mini"
#define MAX_PNG 49152

/* Read only from this live rootfs. Never follow a link, cross a mount
 * (including /dev, /proc and /sys) or block opening a replaced FIFO.
 */
static inline int live_open(int parent, const char *path, int flags)
{
	const struct open_how how = {
		.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY | flags,
		.resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV,
	};

	return syscall(SYS_openat2, parent, path, &how, sizeof(how));
}

#endif
