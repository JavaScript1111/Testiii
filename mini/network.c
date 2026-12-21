// SPDX-License-Identifier: GPL-2.0-only
/* Keep supplicant requests, DHCP teardown and file I/O off the input loop. */
#define _GNU_SOURCE
#include "network.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/rtnetlink.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct command {
	unsigned int id;
	enum net_action action;
	struct access_point ap;
	char password[64];
	bool hidden;
};

static struct network net = { .mode = NET_WIRED };
static pid_t dhcp, probe;
static ino_t lease;
static double deadline;

static double seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec + now.tv_nsec * 1e-9;
}

static unsigned long long number(const char *path)
{
	FILE *f = fopen(path, "r");
	unsigned long long value = 0;

	if (f) {
		fscanf(f, "%llu", &value);
		fclose(f);
	}
	return value;
}

/* A lease alone is not evidence of Internet access. Probe only on request. */
static int check_access(void)
{
	struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
	struct addrinfo *list, *ai;
	bool connected = false;

	alarm(6);
	if (getaddrinfo("github.com", "443", &hints, &list))
		return DNS_FAILED;
	for (ai = list; ai && !connected; ai = ai->ai_next) {
		int fd = socket(AF_INET, SOCK_STREAM, 0);

		if (fd < 0)
			continue;
		connected = connect(fd, ai->ai_addr, ai->ai_addrlen) == 0;
		close(fd);
	}
	freeaddrinfo(list);
	return connected ? REACHABLE : TCP_FAILED;
}

static void stop_child(pid_t *pid)
{
	if (*pid > 0) {
		kill(*pid, SIGTERM);
		while (waitpid(*pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
	*pid = 0;
}

/* There is one default route, resolver file and lease. Wait for udhcpc -R to
 * run its deconfig hook before allowing a different interface to use them.
 */
static void stop_link(void)
{
	stop_child(&probe);
	stop_child(&dhcp);
	unlink("/run/lease");
	lease = 0;
	net.leased = false;
	net.carrier = false;
	net.status = IDLE;
	net.dhcp_error = net.dhcp_status = 0;
	memset(net.address, 0, sizeof(net.address));
}

static void start_dhcp(void)
{
	char *const args[] = {
		"udhcpc", "-f", "-R", "-i", net.mode == NET_WIFI ? "wlan0" : "eth0",
		"-T", "1", "-A", "5", "-p", "/run/udhcpc.pid", NULL
	};

	/* musl reports the exec error separately from a later DHCP timeout. */
	net.dhcp_status = 0;
	net.dhcp_error = posix_spawn(&dhcp, DHCP_CLIENT, NULL, NULL, args, environ);
	if (net.dhcp_error)
		dhcp = 0;
	deadline = seconds() + 15;
	net.status = net.dhcp_error ? DHCP_FAILED : IDLE;
}

static void renew_ip(void)
{
	if (!net.carrier || probe > 0 || net.status == RENEWING)
		return;
	if (dhcp <= 0) {
		start_dhcp();
	} else {
		net.status = kill(dhcp, SIGUSR1) ? DHCP_FAILED : RENEWING;
		deadline = seconds() + 6;
	}
}

/* The hook atomically replaces the file on each ACK. Parse it only on change. */
static ino_t read_lease(void)
{
	struct stat st;
	FILE *f;
	ino_t current = 0;

	if (dhcp <= 0 || stat("/run/lease", &st))
		return 0;
	if (st.st_ino == lease)
		return lease;
	f = fopen("/run/lease", "r");
	if (!f)
		return 0;
	if (!fstat(fileno(f), &st) &&
	    fscanf(f, "%15s%15s%15s", net.address[0], net.address[1], net.address[2]) == 3)
		current = st.st_ino;
	fclose(f);
	return current;
}

static void update_link(void)
{
	bool wireless = net.mode == NET_WIFI;
	bool up;
	ino_t current;
	int result;

	/* Cable insertion and periodic carrier checks must not undo this choice. */
	if (net.mode == NET_OFFLINE)
		return;
	up = wireless ? wifi.state == ASSOCIATED :
	     net.ethernet && number("/sys/class/net/eth0/carrier");
	if (!up && net.carrier)
		stop_link();
	if (up && !net.carrier)
		start_dhcp();
	net.carrier = up;
	if (dhcp > 0 && waitpid(dhcp, &result, WNOHANG) == dhcp) {
		net.dhcp_status = result;
		dhcp = 0;
		net.status = DHCP_FAILED;
	}
	current = read_lease();
	if (current != lease) {
		if (current)
			net.status = net.status == RENEWING ? RENEWED : IDLE;
		else if (dhcp > 0)
			net.status = IDLE;
		lease = current;
		net.leased = current != 0;
	}
	if ((net.status == RENEWING || (up && !lease)) && seconds() >= deadline)
		net.status = DHCP_FAILED;
	if (probe > 0 && waitpid(probe, &result, WNOHANG) == probe) {
		probe = 0;
		if (net.status == CHECKING)
			net.status = WIFEXITED(result) ? WEXITSTATUS(result) : TCP_FAILED;
	}
	net.rx = number(wireless ? "/sys/class/net/wlan0/statistics/rx_bytes" :
				   "/sys/class/net/eth0/statistics/rx_bytes");
	net.tx = number(wireless ? "/sys/class/net/wlan0/statistics/tx_bytes" :
				   "/sys/class/net/eth0/statistics/tx_bytes");
}

static void handle(const struct command *cmd)
{
	net.receipt = cmd->id;
	switch (cmd->action) {
	case USE_ADAPTER:
		if (!net.ethernet)
			break;
		if (net.mode == NET_WIRED) {
			renew_ip();
			break;
		}
		stop_link();
		wifi_disconnect();
		net.mode = NET_WIRED;
		break;
	case SCAN_WIFI:
		wifi_scan(seconds());
		break;
	case JOIN_WIFI:
		if (wifi_fd() >= 0) {
			stop_link();
			net.mode = NET_WIFI;
			wifi_join(&cmd->ap, cmd->password, cmd->hidden, seconds());
		}
		break;
	case GO_OFFLINE:
		/* Publish the receipt only after DHCP deconfig and Wi-Fi teardown. */
		stop_link();
		wifi_disconnect();
		net.mode = NET_OFFLINE;
		net.rx = net.tx = 0;
		break;
	case PROBE_INTERNET:
		if (lease && probe <= 0 && net.status != RENEWING) {
			probe = fork();
			if (!probe)
				_exit(check_access());
			net.status = probe > 0 ? CHECKING : TCP_FAILED;
		}
		break;
	case RENEW_IP:
		renew_ip();
		break;
	}
}

/* Listen before the first scan, so an adapter plugged in between the
 * scan and poll cannot be missed. Messages are wake-ups only: recheck
 * sysfs and the supplicant instead of trusting notification contents.
 */
static int watch_links(void)
{
	struct sockaddr_nl addr = { .nl_family = AF_NETLINK, .nl_groups = RTMGRP_LINK };
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);

	if (fd >= 0 && bind(fd, (struct sockaddr *)&addr, sizeof(addr))) {
		close(fd);
		return -1;
	}
	return fd;
}

static void worker(int fd)
{
	struct network previous = { 0 };
	struct pollfd inputs[] = {
		{ .fd = fd, .events = POLLIN }, { .events = POLLIN },
		{ .fd = watch_links(), .events = POLLIN },
	};
	int quiet = open("/dev/null", O_WRONLY);

	if (quiet >= 0) {
		dup2(quiet, STDOUT_FILENO);
		dup2(quiet, STDERR_FILENO);
		close(quiet);
	}
	for (;;) {
		bool busy, idle;
		int ready;

		net.ethernet = !access("/sys/class/net/eth0", F_OK);
		wifi_poll(seconds());
		update_link();
		net.radio = wifi;
		if (memcmp(&net, &previous, sizeof(net))) {
			if (send(fd, &net, sizeof(net), MSG_NOSIGNAL) != sizeof(net))
				break;
			previous = net;
		}
		/* Radio events wake us immediately. Short polling is only for startup,
		 * a pending lease and the result of the optional connectivity probe.
		 */
		inputs[1].fd = wifi_fd();
		busy = wifi.state == STARTING || probe > 0 || net.status == RENEWING ||
		       (net.carrier && !lease && net.status != DHCP_FAILED);
		/* No traffic counters or supplicant deadlines while offline
		 * without a radio. Keep the 1 s poll if notifications failed.
		 */
		idle = inputs[2].fd >= 0 && !net.carrier && wifi.state == NO_ADAPTER;
		ready = poll(inputs, 3, busy ? 150 : idle ? 60000 : 1000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0 || (inputs[0].revents & (POLLHUP | POLLERR)))
			break;
		if (inputs[2].revents) {
			char byte;

			/* One datagram per pass, keeping commands responsive even
			 * during hotplug bursts. Loss of the socket is non-fatal.
			 */
			if (recv(inputs[2].fd, &byte, 1, 0) <= 0) {
				close(inputs[2].fd);
				inputs[2].fd = -1;
			}
		}
		if (inputs[0].revents & POLLIN) {
			struct command cmd;

			if (recv(fd, &cmd, sizeof(cmd), 0) != sizeof(cmd))
				break;
			handle(&cmd);
			explicit_bzero(&cmd, sizeof(cmd));
		}
	}
	stop_link();
	wifi_disconnect();
}

int network_start(void)
{
	int pair[2];
	pid_t pid;

	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
		return -1;
	pid = fork();
	if (!pid) {
		close(pair[0]);
		worker(pair[1]);
		_exit(0);
	}
	close(pair[1]);
	if (pid < 0) {
		close(pair[0]);
		return -1;
	}
	return pair[0];
}

bool network_read(int fd, struct network *state)
{
	return recv(fd, state, sizeof(*state), MSG_DONTWAIT) == sizeof(*state);
}

unsigned int network_send(int fd, enum net_action action, const struct access_point *ap,
			  const char *password, bool hidden)
{
	static unsigned int serial;
	struct command cmd = { .action = action, .hidden = hidden, .id = ++serial };
	ssize_t n;

	if (ap) {
		cmd.ap = *ap;
		snprintf(cmd.password, sizeof(cmd.password), "%s", password);
	}
	n = send(fd, &cmd, sizeof(cmd), MSG_DONTWAIT | MSG_NOSIGNAL);
	explicit_bzero(&cmd, sizeof(cmd));
	return n == sizeof(cmd) ? serial : 0;
}
