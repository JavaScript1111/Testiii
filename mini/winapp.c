// SPDX-License-Identifier: GPL-2.0-only
/* Files' guest-only Win32 runner. FD 3 is a sealed C source or a checked,
 * read-only file. Neither the compiler nor the PE loader runs in the panel.
 */
#define _GNU_SOURCE
#include "document.h"
#include "pe.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>

static int compile(const char *output)
{
	int status;
	pid_t pid = fork();

	if (pid < 0)
		return -1;
	if (!pid) {
		execl("/bin/tcc", "tcc", "-x", "c", "-I.", "/proc/self/fd/3", "-o", output,
		      (char *)NULL);
		perror("tcc");
		_exit(126);
	}
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return -1;
	return status != 0;
}

static int copy_bytes(int in, int out, off_t size)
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

static bool identical(int image, off_t size, const char *name)
{
	char a[4096], b[4096];
	struct stat st;
	int fd;
	bool same;

	fd = live_open(AT_FDCWD, name, 0);
	if (fd < 0)
		return false;
	same = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == size;
	for (off_t pos = 0; same && pos < size; pos += sizeof(a)) {
		ssize_t n = pread(image, a, sizeof(a), pos);

		same = n > 0 && pread(fd, b, sizeof(b), pos) == n && !memcmp(a, b, n);
	}
	close(fd);
	return same;
}

static int save_image(int image, off_t size, const char *name)
{
	int tmp = open(".", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600);
	int error;
	char path[64];

	if (tmp < 0)
		return -1;
	snprintf(path, sizeof(path), "/proc/self/fd/%d", tmp);
	if (!copy_bytes(image, tmp, size) &&
	    !linkat(AT_FDCWD, path, AT_FDCWD, name, AT_SYMLINK_FOLLOW))
		return close(tmp);
	error = errno;
	close(tmp);
	errno = error;
	return -1;
}

/* Publish complete images atomically, never replace an existing file or
 * follow a link. Repeated runs of unchanged source reuse the same name
 * without allocating a second copy in the RAM filesystem.
 */
static int publish(int image, off_t size, const char *source)
{
	int stem = strlen(source) - 2;
	char name[NAME_MAX + 1];

	for (int i = 1; i <= 32; i++) {
		struct stat st;
		int len;

		if (i == 1)
			len = snprintf(name, sizeof(name), "%.*s.exe", stem, source);
		else
			len = snprintf(name, sizeof(name), "%.*s-%d.exe", stem, source, i);
		if (len < 0 || (size_t)len >= sizeof(name)) {
			errno = ENAMETOOLONG;
			return -1;
		}
		if (!fstatat(AT_FDCWD, name, &st, AT_SYMLINK_NOFOLLOW)) {
			if (!S_ISREG(st.st_mode) || st.st_size != size ||
			    !identical(image, size, name))
				continue;
		} else if (errno != ENOENT || save_image(image, size, name)) {
			if (errno == EEXIST)
				continue;
			return -1;
		}
		printf("Win32  |  %s\n", name);
		fflush(stdout);
		return 0;
	}
	errno = EEXIST;
	return -1;
}

int main(void)
{
	const char *name = getenv("MINI_SCRIPT");
	struct stat st;
	char path[64];
	int image;
	bool build;

	if (geteuid() != 1000 || !name || strchr(name, '/') ||
	    fstat(3, &st) || !S_ISREG(st.st_mode))
		return 1;
	build = !exe_name(name);
	if (build && (strlen(name) < 3 || strcmp(name + strlen(name) - 2, ".c")))
		return 1;
	image = memfd_create("PE32", MFD_ALLOW_SEALING);
	if (image < 0)
		goto fail;
	snprintf(path, sizeof(path), "/proc/self/fd/%d", image);
	if (build) {
		int result = compile(path);

		if (result < 0)
			goto fail;
		if (result)
			return 1;
	} else {
		struct revision before = revision(&st);
		off_t size = st.st_size;

		if (size > PE_LIMIT) {
			errno = EFBIG;
			goto fail;
		}
		if (copy_bytes(3, image, size) || fstat(3, &st))
			goto fail;
		if (!same_revision(&st, &before) || st.st_size != size) {
			errno = ESTALE;
			goto fail;
		}
	}
	close(3);
	if (fcntl(image, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) ||
	    fstat(image, &st))
		goto fail;
	if (pe_type(image, st.st_size) != PE_CONSOLE) {
		fputs("Expected a Win32 x86 console EXE (up to 8 MiB).\n", stderr);
		return 1;
	}
	if (build && publish(image, st.st_size, name))
		goto fail;
	/* Use the sealed bytes, not a second lookup of an editable filename. */
	execl("/bin/wibo", "wibo", path, (char *)NULL);
fail:
	perror("winapp");
	return 1;
}
