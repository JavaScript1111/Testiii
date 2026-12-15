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

static int compare(const struct entry *a, const struct entry *b)
{
	if (a->type != b->type)
		return a->type - b->type;
	return strcmp(a->name, b->name);
}

static enum file_type kind(mode_t mode)
{
	if (S_ISDIR(mode))
		return FOLDER;
	if (S_ISREG(mode))
		return REGULAR;
	return S_ISLNK(mode) ? LINK : OTHER;
}

/* Keep the nearest page on either side of the requested name. This
 * handles End, refresh and forward/backward paging without holding a
 * complete (potentially huge) directory or trusting readdir order.
 */
struct batch {
	struct entry items[PAGE_ENTRIES];
	int count;
};

static void insert(struct batch *b, const struct entry *e, bool reverse)
{
	int lo = 0, hi = b->count < PAGE_ENTRIES ? b->count : PAGE_ENTRIES;
	int last = hi == PAGE_ENTRIES ? hi - 1 : hi;

	b->count++;
	while (lo < hi) {
		int mid = (lo + hi) / 2;

		if ((compare(e, &b->items[mid]) < 0) != reverse)
			hi = mid;
		else
			lo = mid + 1;
	}
	if (lo > last)
		return;
	if (lo < last)
		memmove(&b->items[lo + 1], &b->items[lo], (last - lo) * sizeof(*e));
	b->items[lo] = *e;
}

static int list(DIR *dir, const struct file_request *req, struct file_reply *out)
{
	struct batch before, after;
	struct entry pivot = { 0 };
	struct stat st;
	int left;

	/* insert initializes the occupied prefix of each page. */
	before.count = after.count = 0;
	if (component(req->name) && !fstatat(dirfd(dir), req->name, &st, AT_SYMLINK_NOFOLLOW)) {
		memcpy(pivot.name, req->name, sizeof(pivot.name));
		pivot.type = kind(st.st_mode);
	}
	for (;;) {
		struct dirent *de;
		struct entry item = { 0 };
		bool earlier;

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
		snprintf(item.name, sizeof(item.name), "%s", de->d_name);
		item.bytes = st.st_size;
		item.inode = st.st_ino;
		item.mode = st.st_mode;
		item.type = kind(st.st_mode);
		if (req->action == INBOX && (item.type != REGULAR || !exe_name(item.name)))
			continue;
		earlier = req->end || (pivot.name[0] && compare(&item, &pivot) < 0);
		insert(earlier ? &before : &after, &item, earlier);
	}
	left = after.count < PAGE_ENTRIES / 2 ? PAGE_ENTRIES - after.count : PAGE_ENTRIES / 2;
	if (left > before.count)
		left = before.count;
	out->offset = before.count - left;
	out->total = before.count + after.count;
	out->count = out->total < PAGE_ENTRIES ? out->total : PAGE_ENTRIES;
	for (int i = 0; i < left; i++)
		out->entries[i] = before.items[left - 1 - i];
	memcpy(out->entries + left, after.items, (out->count - left) * sizeof(struct entry));
	return 0;
}

/* Only inspect the selected page. No EXE contents cross the GUI socket. */
static int inbox(DIR *dir, const struct file_request *req, struct file_reply *out)
{
	int error = list(dir, req, out);

	if (error)
		return error;
	for (int i = 0; i < out->count; i++) {
		struct entry *e = &out->entries[i];
		struct stat st;
		int fd = live_open(dirfd(dir), e->name, 0);

		e->pe = PE_INVALID;
		if (fd < 0)
			continue;
		if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_ino == e->inode) {
			e->version = revision(&st);
			e->bytes = st.st_size;
			e->pe = pe_type(fd, st.st_size);
		}
		close(fd);
	}
	return 0;
}

/* Import is the only operation allowed to copy *from* the read-only inbox.
 * Publish the complete, rechecked bytes in the guest's own directory, with
 * no overwrite or partial destination, even on error or cancellation.
 */
static int import_exe(int parent, const struct file_request *req, struct file_reply *out)
{
	int fd, tmp = -1, dest = -1, error = 0;
	struct stat st;
	char path[64];
	off_t bytes;

	if (!component(req->source) || !exe_name(req->source))
		return -EINVAL;
	fd = live_open(parent, req->source, 0);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) || !same_revision(&st, &req->original.version)) {
		error = -ESTALE;
		goto done;
	}
	bytes = st.st_size;
	if (bytes < 0 || bytes > PE_LIMIT) {
		error = -EFBIG;
		goto done;
	}
	dest = live_open(AT_FDCWD, GUEST_APPS, O_DIRECTORY);
	if (dest < 0) {
		error = -errno;
		goto done;
	}
	tmp = openat(dest, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
	if (tmp < 0 || copy_bytes(fd, tmp, bytes)) {
		error = -errno;
		goto done;
	}
	if (fstat(fd, &st) || !same_revision(&st, &req->original.version) || st.st_size != bytes) {
		error = -ESTALE;
		goto done;
	}
	out->pe = pe_type(tmp, bytes);
	if (out->pe != PE_CONSOLE) {
		error = -ENOEXEC;
		goto done;
	}
	snprintf(path, sizeof(path), "/proc/self/fd/%d", tmp);
	if (linkat(AT_FDCWD, path, dest, req->source, AT_SYMLINK_FOLLOW))
		error = -errno;
done:
	if (tmp >= 0)
		close(tmp);
	if (dest >= 0)
		close(dest);
	close(fd);
	return error;
}

static int preview(int dir, const struct file_request *req, struct file_reply *out)
{
	struct stat st;
	ssize_t n;
	int fd, error;

	if (fstatat(dir, req->source, &st, AT_SYMLINK_NOFOLLOW))
		return -errno;
	if (st.st_ino != req->inode)
		return -ESTALE;
	if (S_ISLNK(st.st_mode)) {
		n = readlinkat(dir, req->source, out->content, PATH_MAX - 1);
		if (n < 0)
			return -errno;
		out->bytes = n;
		return 0;
	}
	/* Never open a device, socket or FIFO to determine its contents. */
	if (!S_ISREG(st.st_mode))
		return -ENODEV;
	fd = live_open(dir, req->source, 0);
	if (fd < 0)
		return -errno;
	error = fstat(fd, &st) ? -errno : 0;
	if (!error && (!S_ISREG(st.st_mode) || st.st_ino != req->inode))
		error = -ESTALE;
	if (!error) {
		out->version = revision(&st);
		if (!out->mounted && exe_name(req->source))
			out->pe = pe_type(fd, st.st_size);
		n = read(fd, out->content, sizeof(out->content));
		if (n < 0)
			error = -errno;
		else if (n >= 8 && !memcmp(out->content, "\x89PNG\r\n\x1a\n", 8)) {
			out->png = true;
			if (n > MAX_PNG || n != st.st_size)
				error = -ENOTSUP;
			else
				out->bytes = n;
		} else {
			out->truncated = n > TEXT_LIMIT || (!out->mounted && n < st.st_size);
			out->bytes = n > TEXT_LIMIT ? TEXT_LIMIT : n;
			out->binary = memchr(out->content, 0, out->bytes) != NULL;
			out->content[out->bytes] = 0;
		}
	}
	close(fd);
	return error;
}

/* Write through the descriptor just checked, never by reopening a path
 * with O_TRUNC. Preserve owner, execute permissions and hard links.
 */
static int save(int parent, const struct file_request *req, struct file_reply *out)
{
	size_t len = strnlen(req->text, sizeof(req->text));
	int fd, error;
	struct stat st;

	if (len > TEXT_LIMIT)
		return -EFBIG;
	fd = live_open(parent, req->source, O_RDWR);
	if (fd < 0)
		return -errno;
	error = check_document(fd, &req->original);
	if (!error) {
		ssize_t n = pwrite(fd, req->text, len, 0);

		if (n < 0 || (size_t)n != len)
			error = n < 0 ? -errno : -EIO;
		else if (ftruncate(fd, len) || fstat(fd, &st))
			error = -errno;
		else
			out->version = revision(&st);
	}
	if (close(fd) && !error)
		error = -errno;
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
static int copy_file(int dir, const char *name, int source, mode_t mode)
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
	dest = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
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
	int src, error;

	if (!component(req->name) || req->from[0] != '/')
		return -EINVAL;
	src = live_open(AT_FDCWD, req->from, O_DIRECTORY);
	if (src < 0)
		return -errno;
	error = same_entry(src, req->source, req->inode);
	if (error) {
		close(src);
		return error;
	}
	if (req->action == MOVE) {
		if (syscall(SYS_renameat2, src, req->source, dest, req->name, RENAME_NOREPLACE))
			error = -errno;
	} else {
		int fd = live_open(src, req->source, 0);

		if (fd < 0) {
			error = -errno;
		} else {
			error = copy_file(dest, req->name, fd, 0600);
			close(fd);
		}
	}
	close(src);
	return error;
}

static int new_app(int dir, const char *name)
{
	const char *program = interpreter(name);
	const char *sample;
	int fd, error;

	if (!program)
		return -EINVAL;
	if (!strcmp(program, WIN_APP))
		sample = "/usr/share/mini/Calc.c";
	else if (!strcmp(program, LUA_BIN))
		sample = "/usr/share/mini/Counter.lua";
	else
		sample = "/usr/share/mini/Hello.sh";
	fd = live_open(AT_FDCWD, sample, 0);
	if (fd < 0)
		return -errno;
	error = copy_file(dir, name, fd, !strcmp(program, WIN_APP) ? 0600 : 0700);
	close(fd);
	return error;
}

static int perform(DIR *dir, const struct file_request *req, struct file_reply *out)
{
	int fd, parent = dirfd(dir);

	if ((req->action == RENAME || req->action == NEW_DIR || req->action == NEW_FILE ||
	     req->action == NEW_APP) && !component(req->name))
		return -EINVAL;
	if (req->action != LIST && req->action != NEW_DIR && req->action != NEW_FILE &&
	    req->action != NEW_APP && !component(req->source))
		return -EINVAL;
	switch (req->action) {
	case PREVIEW:
		return preview(parent, req, out);
	case SAVE_TEXT:
		return save(parent, req, out);
	case NEW_APP: {
		int err = new_app(parent, req->name);

		if (err)
			return err;
		break;
	}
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
	case RENAME: {
		int err = same_entry(parent, req->source, req->inode);

		if (err)
			return err;
		if (syscall(SYS_renameat2, parent, req->source, parent, req->name,
			    RENAME_NOREPLACE))
			return -errno;
		break;
	}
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
	return list(dir, req, out);
}

static int request(const struct file_request *req, struct file_reply *out)
{
	int fd, error;
	DIR *dir;

	if (req->path[0] != '/' || !memchr(req->source, 0, sizeof(req->source)) ||
	    ((req->action == COPY || req->action == MOVE) && !memchr(req->from, 0, sizeof(req->from))) ||
	    !memchr(req->name, 0, sizeof(req->name)))
		return -EINVAL;
	bool importing = req->action == INBOX || req->action == IMPORT_EXE;
	bool host = !strcmp(req->path, HOST_DIR);

	if (importing && (geteuid() != 1000 || (!host && strcmp(req->path, DOWNLOAD_DIR))))
		return -EPERM;
	fd = live_open(AT_FDCWD, req->path, O_DIRECTORY);
	if (fd < 0 && errno == EXDEV && (req->action == LIST || req->action == PREVIEW ||
					 (importing && host))) {
		/* Only browsing may enter other mounts. Mutation, recursive deletion,
		 * editing, running code and clipboard transfers still use live_open.
		 */
		const struct open_how how = {
			.flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NONBLOCK,
			.resolve = RESOLVE_NO_SYMLINKS,
		};

		fd = syscall(SYS_openat2, AT_FDCWD, req->path, &how, sizeof(how));
		out->mounted = true;
	}
	if (fd < 0)
		return -errno;
	dir = fdopendir(fd);
	if (!dir) {
		error = -errno;
		close(fd);
		return error;
	}
	if (req->action == INBOX)
		error = inbox(dir, req, out);
	else if (req->action == IMPORT_EXE)
		error = import_exe(fd, req, out);
	else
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
	for (;;) {
		ssize_t n = recv(STDIN_FILENO, &req, sizeof(req), MSG_TRUNC);

		if (!valid_request(&req, n))
			break;
		memset(&out, 0, REPLY_HEADER);
		out.error = -request(&req, &out);
		n = reply_bytes(&out);
		if (send(STDIN_FILENO, &out, n, MSG_NOSIGNAL) != n)
			break;
	}
	return 0;
}
