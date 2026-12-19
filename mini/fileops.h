/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_FILEOPS_H
#define MINI_FILEOPS_H

#include "document.h"
#include <limits.h>
#include <stddef.h>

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
	char source[256], name[256], path[PATH_MAX], from[PATH_MAX];
	struct document original;
	char text[TEXT_LIMIT + 1];
};

struct entry {
	char name[256];
	enum file_type type;
	uint32_t mode;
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

/* SOCK_SEQPACKET preserves boundaries. A list or preview ends at the
 * first path's NUL. Only transfers need another path, import needs a
 * revision, and only the editor sends the two 16 KiB documents.
 */
static inline void init_request(struct file_request *r, enum file_action action)
{
	memset(r, 0, offsetof(struct file_request, original));
	r->action = action;
}

static inline ssize_t request_bytes(const struct file_request *r)
{
	switch (r->action) {
	case SAVE_TEXT:
		return sizeof(*r);
	case IMPORT_EXE:
		return offsetof(struct file_request, original.text);
	case MOVE:
	case COPY:
		return offsetof(struct file_request, original);
	default:
		return offsetof(struct file_request, path) + strlen(r->path) + 1;
	}
}

static inline bool valid_request(const struct file_request *r, ssize_t n)
{
	const ssize_t header = offsetof(struct file_request, path);
	size_t len;

	/* Never use an old terminator beyond the end of this packet. */
	if (n <= header || n > (ssize_t)sizeof(*r))
		return false;
	len = n - header;
	return memchr(r->path, 0, len < sizeof(r->path) ? len : sizeof(r->path)) &&
	       n == request_bytes(r);
}

/* Send exactly one page, preview or empty result, not 48 KiB of padding. */
#define REPLY_HEADER offsetof(struct file_reply, entries)

static inline ssize_t reply_bytes(const struct file_reply *r)
{
	return REPLY_HEADER + (r->count ? r->count * sizeof(struct entry) : r->bytes);
}

static inline bool valid_reply(const struct file_reply *r, ssize_t n, enum file_action action)
{
	return n >= (ssize_t)REPLY_HEADER && r->count >= 0 && r->count <= PAGE_ENTRIES &&
	       r->offset >= 0 && r->total >= r->count && r->offset <= r->total - r->count &&
	       (unsigned int)r->pe <= PE_CONSOLE && r->bytes <= (r->png ? MAX_PNG : TEXT_LIMIT) &&
	       (action == PREVIEW ? !r->count : !r->bytes) && n == reply_bytes(r);
}

#endif
