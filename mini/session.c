// SPDX-License-Identifier: GPL-2.0-only
/* Restart the desktop shell and file worker on identity changes. No setuid
 * executables, and no hooks into the independent ttyS0 guest console.
 */
#define _GNU_SOURCE
#include "session.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define GROUP "/sys/fs/cgroup/terminal/"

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
	if (child->terminal && !group_write(GROUP "cgroup.kill", '1'))
		perror("terminal cgroup.kill");
	if (!exited)
		kill(child->pid, SIGKILL);
	while (waitpid(child->pid, &status, 0) < 0 && errno == EINTR)
		;
	*child = (struct session)SESSION_INIT;
	if (!exited && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
		return 0;
	return status;
}

/* Keep one close-on-exec pipe until the kernel has loaded the actual
 * program. The child reports errno on failure; success closes it without
 * sending any data. Never run an invalid executable as a shell script.
 */
static void launch(bool tty, bool root, int channel, int report)
{
	gid_t id = root ? 0 : 1000;
	int keep = tty && !root ? 4 : 3;
	int error;

	if (!tty) {
		for (int i = 0; i < 3; i++)
			if (dup2(channel, i) < 0)
				goto failed;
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
	if (tty && !group_write(GROUP "cgroup.procs", '0'))
		goto failed;
	if (setgroups(1, &id) || setgid(id) || setuid(id))
		goto failed;
	if (tty)
		execl(SHELL_PATH, SHELL_PATH, (char *)NULL);
	else
		execl(FILES_PATH, FILES_PATH, root ? "--root" : NULL, (char *)NULL);
failed:
	error = errno;
	while (write(report, &error, sizeof(error)) < 0 && errno == EINTR)
		;
	_exit(126);
}

bool session_start(struct session *child, const struct winsize *tty, bool root)
{
	int pair[2] = { -1, -1 }, report[2], error;
	ssize_t n;

	if (tty) {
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
		launch(tty != NULL, root, pair[1], report[1]);
	error = errno;
	close(report[1]);
	if (child->pid < 0) {
		close(report[0]);
		goto fail_pair;
	}
	if (pair[1] >= 0)
		close(pair[1]);
	child->terminal = tty != NULL;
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
