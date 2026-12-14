// SPDX-License-Identifier: GPL-2.0-only
/* Mini desktop window service. Each system app is a separate Win32 process.
 * Its only connection to the panel is this private request/reply socket.
 * Imported programs use winapp and a PTY, never this interface.
 */
#define _GNU_SOURCE
#include "fb.h"
#include "document.h"
#include "session.h"
#include <grp.h>
#include <poll.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/socket.h>

static bool failed[APP_COUNT];
static struct session clients[APP_COUNT] = { [0 ... APP_COUNT - 1] = SESSION_INIT };

const char *client_path(enum item item)
{
	static const char *const paths[] = {
		[COMPUTER] = APP_DIR "/Computer.exe",
		[NETWORK] = APP_DIR "/Network.exe",
		[STYLE] = APP_DIR "/Appearance.exe",
		[FILES] = APP_DIR "/Files.exe",
		[TERMINAL] = APP_DIR "/Terminal.exe",
		[SNAKE] = APP_DIR "/Snake.exe",
		[STUDIO] = APP_DIR "/Studio.exe",
		[IMPORTER] = APP_DIR "/Import.exe",
	};

	return paths[item];
}

enum item client_find(const char *path, const char *name)
{
	if (!strcmp(path, APP_DIR))
		for (int i = 0; i < APP_COUNT; i++)
			if (!strcmp(client_path(i) + sizeof(APP_DIR), name))
				return i;
	return NONE;
}

void client_close(enum item item)
{
	fb_watch(WATCH_CLIENT + item, -1);
	session_stop(&clients[item]);
	failed[item] = false;
}

bool client_active(enum item item)
{
	return clients[item].pid > 0;
}

/* No client packet is expected outside a synchronous exchange. A hangup
 * also wakes the panel for a paused game or a minimized terminal. */
bool client_failed(enum item item)
{
	if (!failed[item] && (!client_active(item) || !fb_ready(WATCH_CLIENT + item)))
		return false;
	client_close(item);
	return true;
}

static void run_client(int fd, const char *path)
{
	/* Neither the interactive guest nor root. Even a privileged terminal
	 * has an unprivileged controller with no PTY, shell pipe or file FD.
	 */
	char *const env[] = { "PATH=/bin", "HOME=/", NULL };
	gid_t id = 1001;
	struct stat st;

	if (dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0 ||
	    syscall(SYS_close_range, 3, ~0U, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
	    setgroups(1, &id) || setgid(id) || setuid(id) || chdir(APP_DIR))
		_exit(126);
	/* The path passed to wibo must not be replaceable by either guest or
	 * the window clients. The live administrator controls system files.
	 */
	if (stat(".", &st) || st.st_uid || (st.st_mode & 022))
		_exit(126);
	fd = live_open(AT_FDCWD, path, 0);
	if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 022) ||
	    pe_type(fd, st.st_size) != PE_CONSOLE)
		_exit(126);
	execle("/bin/wibo", "wibo", path, "--desktop", (char *)NULL, env);
	_exit(126);
}

static bool start(enum item item)
{
	struct session *s = &clients[item];
	int pair[2];

	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
		return false;
	s->pid = fork();
	if (!s->pid)
		run_client(pair[1], client_path(item));
	close(pair[1]);
	if (s->pid < 0) {
		close(pair[0]);
		return false;
	}
	s->fd = pair[0];
	failed[item] = false;
	fb_watch(WATCH_CLIENT + item, s->fd);
	return true;
}

/* Only discrete controller events cross the socket, never a stream of
 * display pixels, PTY output or animation frames. Bound the wait even if
 * a system file was replaced by root or an application stops responding.
 */
const struct app_reply *client_send(enum item item, struct app_event event)
{
	static struct app_reply replies[APP_COUNT];
	struct app_reply *r = &replies[item];
	struct pollfd p = { .events = POLLIN };
	bool opening = event.kind == OPEN_WINDOW;

	if (!client_active(item) && (!opening || !start(item)))
		return NULL;
	p.fd = clients[item].fd;
	if (send(p.fd, &event, sizeof(event), MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof(event) ||
	    poll(&p, 1, opening ? 3000 : 500) != 1 ||
	    recv(p.fd, r, sizeof(*r), MSG_TRUNC | MSG_DONTWAIT) != sizeof(*r) ||
	    r->version != CLIENT_VERSION || r->item != (int)item) {
		fprintf(stderr, "No valid reply from %s\n", client_path(item));
		client_close(item);
		failed[item] = true;
		return NULL;
	}
	return r;
}
