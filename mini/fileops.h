/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FILEOPS_H
#define MINI_FILEOPS_H

#include "document.h"
#include <limits.h>

#define DOWNLOAD_DIR "/home/guest/Downloads"
#define GUEST_APPS "/home/guest/Apps"
#define HOST_DIR "/Import"

/* Bounded messages over the private session socket. The worker never
 * executes files or shell commands. The panel never opens these paths.
 */
enum file_action {
	LIST, PREVIEW, NEW_FILE, NEW_DIR, RENAME, UNLINK, REMOVE_DIR, COPY, MOVE,
	NEW_APP, SAVE_TEXT, LOCATION, INBOX, IMPORT_EXE
};
enum file_type { FOLDER, REGULAR, LINK, OTHER };

struct file_request {
	enum file_action action;
	bool end;
	uint64_t inode;
	char path[PATH_MAX], from[PATH_MAX], source[256], name[256];
	struct document original;
	char text[TEXT_LIMIT + 1];
};

struct entry {
	char name[256];
	enum file_type type;
	uint32_t mode, uid, gid;
	int64_t bytes;
	uint64_t inode;
	/* Populated only by the import worker, not for ordinary listings. */
	enum pe_type pe;
	struct revision version;
};

/* A sliding window on a sorted directory, not a maximum directory size. */
#define PAGE_ENTRIES 64

struct file_reply {
	int error, count, offset, total;
	unsigned int removed, bytes;
	bool truncated, mounted, binary, png;
	enum pe_type pe;
	struct revision version;
	union {
		struct entry entries[PAGE_ENTRIES];
		char content[MAX_PNG + 1];
	};
};

#endif
