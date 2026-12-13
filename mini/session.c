// SPDX-License-Identifier: GPL-2.0-only
/* Restart the desktop shell and file worker on identity changes. No setuid
 * executables, and no hooks into the independent ttyS0 guest console.
 */
#define _GNU_SOURCE
#include "session.h"
#include <errno.h>
#include <fcntl.h>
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
	bool ok;

	if (fd < 0)
		return false;
	ok = write(fd, &value, 1) == 1;
	close(fd);
	return ok;
}

/* A background job may keep the PTY slave open after the shell exits. */
bool session_ended(const struct session *child)
{
	siginfo_t info = { 0 };

	return child->pid > 0 &&
	       !waitid(P_PID, child->pid, &info, WEXITED | WNOHANG | WNOWAIT) && info.si_pid;
}

void session_stop(struct session *child)
{
	if (child->pid <= 0)
		return;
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
	kill(child->pid, SIGKILL);
	while (waitpid(child->pid, NULL, 0) < 0 && errno == EINTR)
		;
	*child = (struct session)SESSION_INIT;
}

static void launch(bool tty, bool root, int request)
{
	/* FD 3 is a write-only doorbell in the guest terminal. It can only
	 * ask the panel to show its own password dialog, never grant access.
	 */
	if (request >= 0 && (dup2(request, 3) < 0 || fcntl(3, F_SETFD, 0)))
		_exit(1);
	if (syscall(SYS_close_range, request >= 0 ? 4 : 3, ~0U, 0) ||
	    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		_exit(1);
	if (tty && !group_write(GROUP "cgroup.procs", '0'))
		_exit(1);
	execl("/bin/setuidgid", "setuidgid", root ? "0:0" : "1000:1000",
	      tty ? "/etc/console" : "/bin/fileops", !tty && root ? "--root" : NULL,
	      (char *)NULL);
	_exit(1);
}

bool session_start(struct session *child, const struct winsize *tty, bool root)
{
	int pair[2];

	if (tty) {
		if (!root && pipe2(pair, O_CLOEXEC | O_NONBLOCK))
			return false;
		child->pid = forkpty(&child->fd, NULL, NULL, tty);
		if (!child->pid)
			launch(true, root, root ? -1 : pair[1]);
		if (!root) {
			close(pair[1]);
			child->request = pair[0];
		}
	} else {
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
			return false;
		child->pid = fork();
		if (!child->pid) {
			for (int i = 0; i < 3; i++)
				if (dup2(pair[1], i) < 0)
					_exit(1);
			launch(false, root, -1);
		}
		close(pair[1]);
		child->fd = pair[0];
	}
	if (child->pid < 0) {
		if (!tty || !root)
			close(pair[0]);
		*child = (struct session)SESSION_INIT;
		return false;
	}
	child->terminal = tty != NULL;
	/* Wake the GUI on shell exit even if another job holds the slave. */
	if (tty)
		child->pidfd = syscall(SYS_pidfd_open, child->pid, 0);
	if ((tty && child->pidfd < 0) || fcntl(child->fd, F_SETFD, FD_CLOEXEC) ||
	    fcntl(child->fd, F_SETFL, O_NONBLOCK)) {
		session_stop(child);
		return false;
	}
	return true;
}
