// SPDX-License-Identifier: GPL-2.0-only
/* Neither shell input nor file operations may run as the display owner. */
#include "guest.h"
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

void guest_stop(struct guest *child)
{
	if (child->pid <= 0)
		return;
	/* Closing a PTY hangs up the foreground process group. Reap only this
	 * window's child, never the network service or another application.
	 */
	close(child->fd);
	kill(child->pid, SIGKILL);
	while (waitpid(child->pid, NULL, 0) < 0 && errno == EINTR)
		;
	child->fd = -1;
	child->pid = 0;
}

bool guest_start(struct guest *child, const struct winsize *tty)
{
	int pair[2];

	if (tty) {
		child->pid = forkpty(&child->fd, NULL, NULL, tty);
	} else {
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
			return false;
		child->pid = fork();
		if (!child->pid) {
			for (int i = 0; i < 3; i++)
				if (dup2(pair[1], i) < 0)
					_exit(1);
		}
		close(pair[1]);
		child->fd = pair[0];
	}
	if (!child->pid) {
		/* Do not inherit evdev, another session or the privileged network
		 * channel. Only exec fixed programs through the console's UID drop.
		 */
		if (syscall(SYS_close_range, 3, ~0U, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
			_exit(1);
		execl("/bin/setuidgid", "setuidgid", "1000:1000",
		      tty ? "/etc/console" : "/bin/fileops", (char *)NULL);
		_exit(1);
	}
	if (child->pid < 0) {
		if (!tty)
			close(child->fd);
		child->fd = -1;
		return false;
	}
	if (fcntl(child->fd, F_SETFD, FD_CLOEXEC) || fcntl(child->fd, F_SETFL, O_NONBLOCK)) {
		guest_stop(child);
		return false;
	}
	return true;
}
