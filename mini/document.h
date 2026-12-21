/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_DOCUMENT_H
#define MINI_DOCUMENT_H

#include "rootfs.h"
#include "pe.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#define TEXT_LIMIT 16384
#define LUA_BIN "/bin/lua"

struct revision {
	uint64_t device, inode;
	struct timespec changed;
};

struct document {
	struct revision version;
	char text[TEXT_LIMIT + 1];
};

static inline struct revision revision(const struct stat *st)
{
	return (struct revision){ st->st_dev, st->st_ino, st->st_ctim };
}

static inline bool same_revision(const struct stat *st, const struct revision *v)
{
	return S_ISREG(st->st_mode) && v->device == st->st_dev && v->inode == st->st_ino &&
	       v->changed.tv_sec == st->st_ctim.tv_sec && v->changed.tv_nsec == st->st_ctim.tv_nsec;
}

/* Check both identity and bytes: timestamps alone can miss two writes
 * in the same clock tick. Called only after dropping to the session UID.
 */
static inline int check_document(int fd, const struct document *doc)
{
	char data[TEXT_LIMIT + 1];
	struct stat st;
	ssize_t n;

	if (fstat(fd, &st))
		return -errno;
	if (!same_revision(&st, &doc->version))
		return -ESTALE;
	n = pread(fd, data, sizeof(data), 0);
	if (n < 0)
		return -errno;
	if (n > TEXT_LIMIT || n != st.st_size ||
	    (size_t)n != strnlen(doc->text, sizeof(doc->text)) || memcmp(data, doc->text, n))
		return -ESTALE;
	return 0;
}

static inline int copy_bytes(int in, int out, off_t size)
{
	char buf[16384];

	for (off_t pos = 0; pos < size;) {
		size_t len = size - pos;
		ssize_t n = pread(in, buf, len < sizeof(buf) ? len : sizeof(buf), pos);
		ssize_t written = n > 0 ? write(out, buf, n) : n;

		if (written < 0)
			return -1;
		if (!n || written != n) {
			errno = EIO;
			return -1;
		}
		pos += n;
	}
	return 0;
}

static inline const char *interpreter(const char *name)
{
	const char *suffix = strrchr(name, '.');

	if (suffix && suffix != name && !strcmp(suffix, ".c"))
		return WIN_APP;
	if (suffix && !strcmp(suffix, ".lua"))
		return LUA_BIN;
	if (suffix && !strcmp(suffix, ".sh"))
		return "/bin/sh";
	return NULL;
}

#endif
