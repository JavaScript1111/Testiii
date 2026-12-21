// SPDX-License-Identifier: GPL-2.0-only
/* Restart the desktop shell and file worker on identity changes. No setuid
 * executables, and no hooks into the independent ttyS0 guest console.
 */
#define _GNU_SOURCE
#include "session.h"
#include "document.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define SHELL_GROUP "/sys/fs/cgroup/terminal/"
#define APP_GROUP "/sys/fs/cgroup/apps/"

static bool group_write(const char *path, char value)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	int error;
	ssize_t n;

	if (fd < 0)
		return false;
	n = write(fd, &value, 1);
	error = n == 1 ? 0 : n < 0 ? errno : EIO;
	close(fd);
	errno = error;
	return !error;
}

/* A background job may keep the PTY slave open after the shell exits. */
bool session_ended(const struct session *child)
{
	siginfo_t info = { 0 };

	return child->pid > 0 &&
	       !waitid(P_PID, child->pid, &info, WEXITED | WNOHANG | WNOWAIT) && info.si_pid;
}

int session_stop(struct session *child)
{
	int status = 0;
	bool exited;

	if (child->pid <= 0)
		return 0;
	exited = session_ended(child);
	close(child->fd);
	if (child->request >= 0)
		close(child->request);
	if (child->pidfd >= 0)
		close(child->pidfd);
	/* A shell can have multiple job-control process groups. Stop them all,
	 * but never signal the display, network service or serial console.
	 */
	if (child->terminal && !group_write(child->program ? APP_GROUP "cgroup.kill" :
					    SHELL_GROUP "cgroup.kill", '1'))
		perror("session cgroup.kill");
	if (!exited)
		kill(child->pid, SIGKILL);
	while (waitpid(child->pid, &status, 0) < 0 && errno == EINTR)
		;
	*child = (struct session)SESSION_INIT;
	if (!exited && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
		return 0;
	return status;
}

/* Only the child, with its final UID, resolves a user path. Seal the
 * reviewed source, or pass the open PE file for a bounded, sealed copy
 * in winapp. Never feed filenames or source through shell command parsing.
 * Stdin remains a real PTY.
 */
static void run_program(const struct program *app, bool root)
{
	bool exe = exe_name(app->name);
	const char *binary = exe ? WIN_APP : interpreter(app->name);
	const char *user = root ? "root" : "guest";
	int fd, error;
	ssize_t n;
	size_t len;

	if (!binary || strchr(app->name, '/') || app->path[0] != '/') {
		errno = EINVAL;
		return;
	}
	if (!strcmp(binary, WIN_APP)) {
		if (root) {
			errno = EPERM;
			return;
		}
		close(4); /* Windows console apps do not speak the Lua UI protocol. */
	}
	umask(077);
	if (setenv("HOME", root ? "/root" : "/home/guest", 1) || setenv("USER", user, 1) ||
	    setenv("LOGNAME", user, 1) || setenv("TERM", "vt100", 1) ||
	    setenv("MINI_SCRIPT", app->name, 1) || setenv("PWD", app->path, 1))
		return;
	fd = live_open(AT_FDCWD, app->path, O_DIRECTORY);
	if (fd < 0 || fchdir(fd))
		return;
	close(fd);
	fd = live_open(AT_FDCWD, app->name, 0);
	if (fd < 0)
		return;
	if (exe) {
		struct stat st;

		if (fstat(fd, &st))
			return;
		if (!same_revision(&st, &app->source->version)) {
			errno = ESTALE;
			return;
		}
		/* Pass the open file, not its path, to the unprivileged runner. */
		if (dup2(fd, 3) < 0 || fcntl(3, F_SETFD, 0))
			return;
		execl(binary, binary, (char *)NULL);
		return;
	}
	error = check_document(fd, app->source);
	close(fd);
	if (error) {
		errno = -error;
		return;
	}
	fd = memfd_create("source", MFD_ALLOW_SEALING);
	if (fd < 0)
		return;
	len = strlen(app->source->text);
	n = write(fd, app->source->text, len);
	if (n < 0)
		return;
	if ((size_t)n != len) {
		errno = EIO;
		return;
	}
	if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) ||
	    lseek(fd, 0, SEEK_SET) < 0 || dup2(fd, 3) < 0)
		return;
	if (fd != 3)
		close(fd);
	execl(binary, binary, "/proc/self/fd/3", (char *)NULL);
}

/* Keep one close-on-exec pipe until the kernel has loaded the actual
 * program. The child reports errno on failure; success closes it without
 * sending any data. Never run an invalid executable as a shell script.
 */
static void launch(bool tty, bool root, int channel, int report, const struct program *app)
{
	gid_t id = root ? 0 : 1000;
	int keep = app ? 5 : tty && !root ? 4 : 3;
	int error;

	if (!tty) {
		for (int i = 0; i < 3; i++)
			if (dup2(channel, i) < 0)
				goto failed;
	} else if (app) {
		/* Private UI socket, separate from both PTYs and the su pipe. */
		if (dup2(channel, 4) < 0 || fcntl(4, F_SETFD, 0))
			goto failed;
		close(3);
	} else if (!root) {
		/* FD 3 can only request the trusted password dialog. */
		if (dup2(channel, 3) < 0 || fcntl(3, F_SETFD, 0))
			goto failed;
	}
	if (report != keep && dup3(report, keep, O_CLOEXEC) < 0)
		goto failed;
	report = keep;
	if (syscall(SYS_close_range, keep + 1, ~0U, 0) ||
	    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		goto failed;
	if (tty && !group_write(app ? APP_GROUP "cgroup.procs" : SHELL_GROUP "cgroup.procs", '0'))
		goto failed;
	if (setgroups(1, &id) || setgid(id) || setuid(id))
		goto failed;
	if (app)
		run_program(app, root);
	else if (tty)
		execl(SHELL_PATH, SHELL_PATH, (char *)NULL);
	else
		execl(FILES_PATH, FILES_PATH, root ? "--root" : NULL, (char *)NULL);
failed:
	error = errno;
	while (write(report, &error, sizeof(error)) < 0 && errno == EINTR)
		;
	_exit(126);
}

bool session_start(struct session *child, const struct winsize *tty, bool root,
		   const struct program *app)
{
	int pair[2] = { -1, -1 }, report[2], error;
	ssize_t n;

	if (tty && !app) {
		if (!root && pipe2(pair, O_CLOEXEC | O_NONBLOCK))
			return false;
	} else if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) {
		return false;
	}
	if (pipe2(report, O_CLOEXEC)) {
		error = errno;
		goto fail_pair;
	}
	child->pid = tty ? forkpty(&child->fd, NULL, NULL, tty) : fork();
	if (!child->pid)
		launch(tty != NULL, root, pair[1], report[1], app);
	error = errno;
	close(report[1]);
	if (child->pid < 0) {
		close(report[0]);
		goto fail_pair;
	}
	if (pair[1] >= 0)
		close(pair[1]);
	child->terminal = tty != NULL;
	child->program = app != NULL;
	if (tty)
		child->request = pair[0];
	else
		child->fd = pair[0];
	do {
		n = read(report[0], &error, sizeof(error));
	} while (n < 0 && errno == EINTR);
	if (n < 0)
		error = errno;
	else if (n != 0 && n != sizeof(error))
		error = EIO;
	close(report[0]);
	if (n)
		goto fail;
	/* Wake the GUI on shell exit even if another job holds the slave. */
	if (tty)
		child->pidfd = syscall(SYS_pidfd_open, child->pid, 0);
	if ((tty && child->pidfd < 0) || fcntl(child->fd, F_SETFD, FD_CLOEXEC) ||
	    fcntl(child->fd, F_SETFL, O_NONBLOCK)) {
		error = errno;
		goto fail;
	}
	return true;
fail_pair:
	if (pair[0] >= 0) {
		close(pair[0]);
		close(pair[1]);
	}
	*child = (struct session)SESSION_INIT;
fail:
	session_stop(child);
	errno = error;
	return false;
}
