// SPDX-License-Identifier: GPL-2.0-only
/* Files' session helper. Only the worker resolves user-controlled paths. */
#define _GNU_SOURCE
#include "fileops.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/openat2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static bool component(const char *name)
{
	return name[0] && strcmp(name, ".") && strcmp(name, "..") && !strchr(name, '/');
}

static int compare(const void *left, const void *right)
{
	const struct entry *a = left, *b = right;

	if (a->type != b->type)
		return a->type - b->type;
	return strcmp(a->name, b->name);
}

static int list(DIR *dir, struct file_reply *out)
{
	for (;;) {
		struct dirent *de;
		struct stat st;
		struct entry *item;

		errno = 0;
		de = readdir(dir);
		if (!de) {
			if (errno)
				return -errno;
			break;
		}
		if (!component(de->d_name) ||
		    fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW))
			continue;
		if (out->count == MAX_ENTRIES) {
			out->truncated = true;
			break;
		}
		item = &out->entries[out->count++];
		snprintf(item->name, sizeof(item->name), "%s", de->d_name);
		item->bytes = st.st_size;
		item->type = S_ISDIR(st.st_mode) ? FOLDER : S_ISREG(st.st_mode) ? REGULAR : OTHER;
	}
	qsort(out->entries, out->count, sizeof(out->entries[0]), compare);
	return 0;
}

static int preview(int dir, const char *name, struct file_reply *out)
{
	int fd, error = 0;
	struct stat st;
	ssize_t n;

	fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
		error = -EINVAL;
	} else {
		n = read(fd, out->content, sizeof(out->content));
		if (n < 0)
			error = -errno;
		else if (memchr(out->content, 0, n))
			error = -ENOEXEC;
		else {
			out->truncated = n == sizeof(out->content);
			out->content[sizeof(out->content) - 1] = 0;
		}
	}
	close(fd);
	return error;
}

static int directory(const char *path)
{
	/* Stay on the live rootfs. Never traverse links or special mounts
	 * such as /dev, /proc and /sys, including during concurrent renames.
	 */
	const struct open_how how = {
		.flags = O_RDONLY | O_DIRECTORY,
		.resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV,
	};

	return syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how));
}

/* The rootfs lives in RAM. Never recursively copy a tree, consume unbounded
 * input, or truncate an existing destination. No file data crosses the GUI.
 */
static int copy_file(int dir, const char *name, int source)
{
	char block[8192];
	struct stat st;
	int dest, error = 0;

	if (fstat(source, &st) || !S_ISREG(st.st_mode))
		return -EINVAL;
	if (st.st_size > 8 * 1024 * 1024)
		return -EFBIG;
	dest = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (dest < 0)
		return -errno;
	while (st.st_size > 0) {
		size_t len = st.st_size > (off_t)sizeof(block) ? sizeof(block) : (size_t)st.st_size;
		ssize_t n = read(source, block, len);

		if (n <= 0 || write(dest, block, n) != n) {
			error = -EIO;
			break;
		}
		st.st_size -= n;
	}
	if (close(dest))
		error = -errno;
	if (error)
		unlinkat(dir, name, 0);
	return error;
}

static int transfer(int dest, const struct file_request *req)
{
	int src, error = 0;

	if (!component(req->name) || req->from[0] != '/')
		return -EINVAL;
	src = directory(req->from);
	if (src < 0)
		return -errno;
	if (req->action == MOVE) {
		if (syscall(SYS_renameat2, src, req->source, dest, req->name, RENAME_NOREPLACE))
			error = -errno;
	} else {
		int fd = openat(src, req->source, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_NOCTTY);

		if (fd < 0) {
			error = -errno;
		} else {
			error = copy_file(dest, req->name, fd);
			close(fd);
		}
	}
	close(src);
	return error;
}

static int perform(DIR *dir, const struct file_request *req, struct file_reply *out)
{
	int fd, parent = dirfd(dir);

	if ((req->action == RENAME || req->action == NEW_DIR || req->action == NEW_FILE) &&
	    !component(req->name))
		return -EINVAL;
	if (req->action != LIST && req->action != NEW_DIR && req->action != NEW_FILE &&
	    !component(req->source))
		return -EINVAL;
	switch (req->action) {
	case PREVIEW:
		return preview(parent, req->source, out);
	case NEW_DIR:
		if (mkdirat(parent, req->name, 0700))
			return -errno;
		break;
	case NEW_FILE:
		fd = openat(parent, req->name, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW, 0600);
		if (fd < 0)
			return -errno;
		close(fd);
		break;
	case MOVE:
	case COPY: {
		int err = transfer(parent, req);

		if (err)
			return err;
		break;
	}
	case RENAME:
		if (syscall(SYS_renameat2, parent, req->source, parent, req->name,
			    RENAME_NOREPLACE))
			return -errno;
		break;
	case UNLINK:
	case REMOVE_DIR:
		if (unlinkat(parent, req->source, req->action == REMOVE_DIR ? AT_REMOVEDIR : 0))
			return -errno;
		break;
	case LIST:
		break;
	default:
		return -EINVAL;
	}
	return list(dir, out);
}

static int request(const struct file_request *req, struct file_reply *out)
{
	int fd, error;
	DIR *dir;

	if (req->path[0] != '/' || !memchr(req->path, 0, sizeof(req->path)) ||
	    !memchr(req->source, 0, sizeof(req->source)) ||
	    !memchr(req->from, 0, sizeof(req->from)) ||
	    !memchr(req->name, 0, sizeof(req->name)))
		return -EINVAL;
	fd = directory(req->path);
	if (fd < 0)
		return -errno;
	dir = fdopendir(fd);
	if (!dir) {
		error = -errno;
		close(fd);
		return error;
	}
	error = perform(dir, req, out);
	closedir(dir);
	return error;
}

int main(int argc, char **argv)
{
	struct file_request req;
	struct file_reply out;
	uid_t uid = 1000;

	/* The flag checks the launcher's choice. It cannot change identity. */
	if (argc == 2 && !strcmp(argv[1], "--root"))
		uid = 0;
	else if (argc != 1)
		return 1;
	if (getuid() != uid || geteuid() != uid || getgid() != uid || getegid() != uid)
		return 1;
	while (recv(STDIN_FILENO, &req, sizeof(req), 0) == sizeof(req)) {
		memset(&out, 0, sizeof(out));
		out.error = -request(&req, &out);
		if (send(STDIN_FILENO, &out, sizeof(out), MSG_NOSIGNAL) != sizeof(out))
			break;
	}
	return 0;
}
