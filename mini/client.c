// SPDX-License-Identifier: GPL-2.0-only
/* Mini desktop window service. Each system app has its own process.
 * A private request/reply socket carries events; stderr is diagnostic only.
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
#include <sys/wait.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#define SETUP_FAILED 126

static bool prefer_native;
static struct client {
	struct session child;
	bool native, failed;
} clients[APP_COUNT] = { [0 ... APP_COUNT - 1] = { .child = SESSION_INIT } };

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
		[BROWSER] = APP_DIR "/Browser.exe",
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

static int stop(enum item item, int error)
{
	struct client *app = &clients[item];
	char detail[161] = { 0 };
	int status;

	fb_watch(WATCH_CLIENT + item, -1);
	/* Keep diagnostics off the binary socket and never give a controller
	 * the serial console. Log at most one printable line on failure. */
	if (error && app->child.request >= 0) {
		ssize_t n = read(app->child.request, detail, sizeof(detail) - 1);

		for (ssize_t i = 0; i < n; i++)
			if (detail[i] < ' ' || detail[i] > '~') {
				detail[i] = 0;
				break;
			}
	}
	status = session_stop(&app->child);
	app->failed = false;
	if (error) {
		fprintf(stderr, "Mini Linux | %s (%s): %s", client_path(item),
			app->native ? "deskapp" : "wibo", strerror(error));
		if (WIFSIGNALED(status))
			fprintf(stderr, ", signal %d", WTERMSIG(status));
		else if (WIFEXITED(status) && WEXITSTATUS(status))
			fprintf(stderr, ", exit %d", WEXITSTATUS(status));
		fprintf(stderr, "%s%s\n", *detail ? ": " : "", detail);
	}
	return status;
}

void client_close(enum item item)
{
	stop(item, 0);
}

bool client_active(enum item item)
{
	return clients[item].child.pid > 0;
}

/* No client packet is expected outside a synchronous exchange. A hangup
 * also wakes the panel for a paused game or a minimized terminal. */
bool client_failed(enum item item)
{
	if (clients[item].failed)
		clients[item].failed = false;
	else if (client_active(item) && fb_ready(WATCH_CLIENT + item))
		stop(item, EPIPE);
	else
		return false;
	return true;
}

static void run_client(int fd, int diagnostics, const char *path, bool native)
{
	/* Neither the interactive guest nor root. Even a privileged terminal
	 * has an unprivileged controller with no PTY, shell pipe or file FD.
	 */
	char *const env[] = { "PATH=/bin", "HOME=/", NULL };
	const char *loader = native ? "/bin/deskapp" : "/bin/wibo";
	gid_t id = 1001;
	struct stat st;

	if (dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(diagnostics, 2) < 0 ||
	    syscall(SYS_close_range, 3, ~0U, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
	    setgroups(1, &id) || setgid(id) || setuid(id) || chdir(APP_DIR))
		goto failed;
	/* The path passed to wibo must not be replaceable by either guest or
	 * the window clients. The live administrator controls system files.
	 */
	if (stat(".", &st))
		goto failed;
	if (st.st_uid || (st.st_mode & 022))
		goto invalid;
	fd = live_open(AT_FDCWD, path, 0);
	if (fd < 0 || fstat(fd, &st))
		goto failed;
	if (!S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 022) ||
	    pe_type(fd, st.st_size) != PE_CONSOLE)
		goto invalid;
	/* Only deskapp needs the open image to verify the exact build. */
	if (native && (dup2(fd, 3) < 0 || fcntl(3, F_SETFD, 0)))
		goto failed;
	execle(loader, native ? "deskapp" : "wibo", path, "--desktop", (char *)NULL, env);
	perror(loader);
	_exit(127);
invalid:
	errno = ENOEXEC;
failed:
	perror("desktop client setup");
	_exit(SETUP_FAILED);
}

static bool start(enum item item, bool native)
{
	struct session *s = &clients[item].child;
	int pair[2], diagnostics[2], error;

	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
		return false;
	if (pipe2(diagnostics, O_CLOEXEC | O_NONBLOCK)) {
		error = errno;
		close(pair[0]);
		close(pair[1]);
		errno = error;
		return false;
	}
	s->pid = fork();
	if (!s->pid)
		run_client(pair[1], diagnostics[1], client_path(item), native);
	error = errno;
	close(pair[1]);
	close(diagnostics[1]);
	if (s->pid < 0) {
		close(pair[0]);
		close(diagnostics[0]);
		errno = error;
		return false;
	}
	s->fd = pair[0];
	s->request = diagnostics[0];
	clients[item].native = native;
	clients[item].failed = false;
	fb_watch(WATCH_CLIENT + item, s->fd);
	return true;
}

/* Only discrete controller events cross the socket, never a stream of
 * display pixels, PTY output or animation frames. Bound the wait even if
 * a system file was replaced by root or an application stops responding.
 */
static int exchange(enum item item, const struct app_event *event, struct app_reply *reply)
{
	struct pollfd p = { .fd = clients[item].child.fd, .events = POLLIN };
	int timeout = event->kind == OPEN_WINDOW ? 1500 : 500;
	double deadline = glfwGetTime() + timeout / 1000.0;
	ssize_t n;

	do {
		n = send(p.fd, event, sizeof(*event), MSG_NOSIGNAL | MSG_DONTWAIT);
	} while (n < 0 && errno == EINTR);
	if (n != sizeof(*event))
		return n < 0 ? errno : EIO;
	while (poll(&p, 1, timeout) < 0) {
		if (errno != EINTR)
			return errno;
		timeout = (deadline - glfwGetTime()) * 1000;
		if (timeout <= 0)
			return ETIMEDOUT;
	}
	if (!p.revents)
		return ETIMEDOUT;
	do {
		n = recv(p.fd, reply, sizeof(*reply), MSG_TRUNC | MSG_DONTWAIT);
	} while (n < 0 && errno == EINTR);
	if (n <= 0)
		return n < 0 ? errno : EPIPE;
	if (n != sizeof(*reply))
		return EMSGSIZE;
	if (reply->version != CLIENT_VERSION || reply->item != (int)item)
		return EPROTO;
	return 0;
}

const struct app_reply *client_send(enum item item, struct app_event event)
{
	static struct app_reply replies[APP_COUNT];
	struct app_reply *r = &replies[item];
	bool opening = event.kind == OPEN_WINDOW;
	bool native = client_active(item) ? clients[item].native : prefer_native;
	int error, status;

	if (!opening && !client_active(item))
		return NULL;
	for (;;) {
		if (!client_active(item) && !start(item, native)) {
			perror(client_path(item));
			break;
		}
		error = exchange(item, &event, r);
		if (!error) {
			if (native && !prefer_native) {
				fprintf(stderr, "Mini Linux | desktop: native controllers active\n");
				prefer_native = true;
			}
			return r;
		}
		status = stop(item, error);
		/* Retry only a window's initial handshake, never a live command.
		 * A setup/validation failure is not a Win32 compatibility issue.
		 */
		if (!opening || native || (WIFEXITED(status) && WEXITSTATUS(status) == SETUP_FAILED))
			break;
		native = true;
	}
	clients[item].failed = true;
	return NULL;
}
