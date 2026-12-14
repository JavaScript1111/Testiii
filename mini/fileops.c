// SPDX-License-Identifier: GPL-2.0-only
/* Files' session helper. Only the worker resolves user-controlled paths. */
#define _GNU_SOURCE
#include "fileops.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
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
		if (!component(de->d_name))
			continue;
		if (fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW)) {
			if (errno == ENOENT)
				continue;
			return -errno;
		}
		if (out->count == MAX_ENTRIES) {
			out->truncated = true;
			break;
		}
		item = &out->entries[out->count++];
		snprintf(item->name, sizeof(item->name), "%s", de->d_name);
		item->bytes = st.st_size;
		item->inode = st.st_ino;
		item->type = S_ISDIR(st.st_mode) ? FOLDER : S_ISREG(st.st_mode) ? REGULAR : OTHER;
	}
	qsort(out->entries, out->count, sizeof(out->entries[0]), compare);
	return 0;
}

static int read_preview(int fd, struct file_reply *out)
{
	struct stat st;
	ssize_t n;

	if (fstat(fd, &st))
		return -errno;
	if (!S_ISREG(st.st_mode))
		return -EINVAL;
	n = read(fd, out->content, sizeof(out->content));
	if (n < 0)
		return -errno;
	if (n >= 8 && !memcmp(out->content, "\x89PNG\r\n\x1a\n", 8)) {
		if (st.st_size > MAX_PNG || st.st_size < n)
			return -ENOTSUP;
		if (n < st.st_size) {
			ssize_t rest = read(fd, out->png + n, st.st_size - n);

			if (rest < 0)
				return -errno;
			if (n + rest != st.st_size)
				return -EIO;
		}
		out->png_bytes = st.st_size;
	} else {
		if (memchr(out->content, 0, n))
			return -ENOEXEC;
		out->truncated = n == sizeof(out->content);
		out->content[sizeof(out->content) - 1] = 0;
	}
	return 0;
}

static int preview(int dir, const char *name, struct file_reply *out)
{
	int fd = live_open(dir, name, 0);
	int error;

	if (fd < 0)
		return -errno;
	error = read_preview(fd, out);
	close(fd);
	return error;
}

static int same_entry(int parent, const char *name, ino_t inode)
{
	struct stat st;

	if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW))
		return -errno;
	return st.st_ino == inode ? 0 : -ESTALE;
}

/* Descend by descriptor, not a path assembled in the panel. Try rmdir
 * first: in particular, don't empty someone else's directory if its
 * parent is protected. Never open links, devices or other filesystems.
 */
static int remove_tree(int parent, const char *name, ino_t inode, unsigned int *removed)
{
	struct stat st;
	int fd, error;
	DIR *dir;

	if (!unlinkat(parent, name, AT_REMOVEDIR))
		return 0;
	if (errno != ENOTEMPTY && errno != EEXIST)
		return -errno;
	fd = live_open(parent, name, O_DIRECTORY);
	if (fd < 0)
		return -errno;
	dir = fdopendir(fd);
	if (!dir) {
		error = -errno;
		close(fd);
		return error;
	}
	error = fstat(fd, &st) ? -errno : 0;
	if (!error && st.st_ino != inode)
		error = -ESTALE;
	while (!error) {
		struct dirent *de;

		errno = 0;
		de = readdir(dir);
		if (!de) {
			error = -errno;
			break;
		}
		if (!component(de->d_name))
			continue;
		if (fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW))
			error = -errno;
		else if (S_ISDIR(st.st_mode))
			error = remove_tree(fd, de->d_name, st.st_ino, removed);
		else if (unlinkat(fd, de->d_name, 0))
			error = -errno;
		if (!error)
			(*removed)++;
	}
	/* A rename during the walk must not remove a replacement directory. */
	if (!error)
		error = same_entry(parent, name, inode);
	if (!error && unlinkat(parent, name, AT_REMOVEDIR))
		error = -errno;
	closedir(dir);
	return error;
}

/* The rootfs lives in RAM. Never recursively copy a tree, consume unbounded
 * input, or truncate an existing destination. No file data crosses the GUI.
 */
static int copy_file(int dir, const char *name, int source)
{
	char block[8192];
	struct stat st;
	int dest, error = 0;

	if (fstat(source, &st))
		return -errno;
	if (!S_ISREG(st.st_mode))
		return -EINVAL;
	if (st.st_size > 8 * 1024 * 1024)
		return -EFBIG;
	dest = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (dest < 0)
		return -errno;
	while (st.st_size > 0) {
		size_t len = st.st_size > (off_t)sizeof(block) ? sizeof(block) : (size_t)st.st_size;
		ssize_t n = read(source, block, len);
		ssize_t written = n > 0 ? write(dest, block, n) : n;

		if (n <= 0 || written != n) {
			error = written < 0 ? -errno : -EIO;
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
	src = live_open(AT_FDCWD, req->from, O_DIRECTORY);
	if (src < 0)
		return -errno;
	if (req->action == MOVE) {
		if (syscall(SYS_renameat2, src, req->source, dest, req->name, RENAME_NOREPLACE))
			error = -errno;
	} else {
		int fd = live_open(src, req->source, 0);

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
	case REMOVE_DIR: {
		int err = same_entry(parent, req->source, req->inode);

		if (err)
			return err;
		if (req->action == REMOVE_DIR)
			err = remove_tree(parent, req->source, req->inode, &out->removed);
		else if (unlinkat(parent, req->source, 0))
			err = -errno;
		if (err)
			return err;
		break;
	}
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
	fd = live_open(AT_FDCWD, req->path, O_DIRECTORY);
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
