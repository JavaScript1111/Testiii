/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FILEOPS_H
#define MINI_FILEOPS_H

#include "rootfs.h"
#include <stdbool.h>
#include <stdint.h>

/* One bounded request/reply per user action over the private sequenced
 * socket. No shell commands, inherited directory handles or file execution.
 */
enum file_action { LIST, PREVIEW, NEW_FILE, NEW_DIR, RENAME, UNLINK, REMOVE_DIR, COPY, MOVE };
enum file_type { FOLDER, REGULAR, OTHER };

struct file_request {
	enum file_action action;
	uint64_t inode;
	char path[512], from[512], source[256], name[256];
};

struct entry {
	char name[256];
	enum file_type type;
	int64_t bytes;
	uint64_t inode;
};

#define MAX_ENTRIES 192

struct file_reply {
	int error, count;
	unsigned int removed, png_bytes;
	bool truncated;
	union {
		struct entry entries[MAX_ENTRIES];
		char content[16384];
		char png[MAX_PNG];
	};
};

#endif
