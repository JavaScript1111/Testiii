// SPDX-License-Identifier: GPL-2.0-only
/* Single-radio WPA2-Personal client. Only wpa_supplicant handles authentication. */
#define _GNU_SOURCE
#include "wifi.h"
#include <utils/includes.h>
#include <utils/common.h>
#include <common/wpa_ctrl.h>
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>

#define CTRL_DIR "/run/wpa"
#define CTRL_PATH CTRL_DIR "/wlan0"

struct wireless wifi;
static struct wpa_ctrl *commands, *events;
static char reply[8192];
static double scan_until, join_until, retry_at;
static pid_t supplicant;

/* Commands go directly to a private Unix socket, never a shell, file or argv. */
static bool request(const char *fmt, ...)
{
	char cmd[160];
	size_t len = sizeof(reply) - 1;
	va_list args;
	int n, rc = -1;

	va_start(args, fmt);
	n = vsnprintf(cmd, sizeof(cmd), fmt, args);
	va_end(args);
	if (commands && n > 0 && (size_t)n < sizeof(cmd))
		rc = wpa_ctrl_request(commands, cmd, (size_t)n, reply, &len, NULL);
	explicit_bzero(cmd, sizeof(cmd));
	reply[rc ? 0 : len] = 0;
	return !rc && strncmp(reply, "FAIL", 4) && strncmp(reply, "UNKNOWN", 7);
}

void wifi_disconnect(void)
{
	if (!commands)
		return;
	request("REMOVE_NETWORK all");
	wifi.state = WIFI_IDLE;
	wifi.current = (struct access_point){ 0 };
}

void wifi_join(const struct access_point *ap, const char *password, bool hidden, double now)
{
	char hex[65];
	size_t len = strlen(ap->ssid);
	long id;
	char *end;

	if (!commands || !len || len > 32)
		return;
	if (ap->secured && (strlen(password) < 8 || strlen(password) > 63 ||
			    strpbrk(password, "\n\r")))
		return;
	wifi_disconnect();
	/* SSIDs are arbitrary octets, not control-interface syntax. */
	wpa_snprintf_hex(hex, sizeof(hex), (const u8 *)ap->ssid, len);
	request("ADD_NETWORK");
	id = strtol(reply, &end, 10);
	if (end == reply || id < 0 || (*end && *end != '\n') ||
	    !request("SET_NETWORK %ld ssid %s", id, hex) ||
	    (hidden && !request("SET_NETWORK %ld scan_ssid 1", id)) ||
	    !request("SET_NETWORK %ld key_mgmt %s", id, ap->secured ? "WPA-PSK" : "NONE") ||
	    (ap->secured && (!request("SET_NETWORK %ld proto RSN", id) ||
			     !request("SET_NETWORK %ld psk \"%s\"", id, password))) ||
	    !request("SELECT_NETWORK %ld", id)) {
		request("REMOVE_NETWORK all");
		wifi.state = JOIN_FAILED;
		return;
	}
	wifi.current = *ap;
	wifi.state = JOINING;
	join_until = now + 25;
}

void wifi_scan(double now)
{
	if (!commands || wifi.scanning || wifi.state == JOINING)
		return;
	wifi.scanning = request("SCAN") || !strncmp(reply, "FAIL-BUSY", 9);
	wifi.scan_failed = !wifi.scanning;
	scan_until = now + 12;
}

static int strongest_first(const void *a, const void *b)
{
	const struct access_point *left = a, *right = b;

	return right->signal - left->signal;
}

static void add_result(char *line)
{
	struct access_point ap = { 0 };
	char *level, *flags;
	size_t len;

	/* SCAN_RESULTS: BSSID, frequency, level, flags and escaped SSID. */
	strsep(&line, "\t");
	strsep(&line, "\t");
	level = strsep(&line, "\t");
	flags = strsep(&line, "\t");
	if (!line || !*line || !strstr(flags, "[ESS]"))
		return;
	ap.secured = strstr(flags, "[WPA2-PSK") != NULL;
	if (!ap.secured && strcmp(flags, "[ESS]"))
		return; /* Do not treat enterprise, WPA3-only or WEP as open. */
	len = printf_decode((u8 *)ap.ssid, sizeof(ap.ssid), line);
	if (!len || len != strlen(ap.ssid) || strpbrk(ap.ssid, "\r\n\t") ||
	    mbstowcs(NULL, ap.ssid, 0) == (size_t)-1)
		return;
	ap.signal = atoi(level);
	for (int i = 0; i < wifi.count; i++) {
		struct access_point *old = &wifi.list[i];

		if (ap.secured == old->secured && !strcmp(ap.ssid, old->ssid)) {
			if (ap.signal > old->signal)
				*old = ap;
			return;
		}
	}
	if (wifi.count < (int)ARRAY_SIZE(wifi.list))
		wifi.list[wifi.count++] = ap;
}

static void scan_results(void)
{
	char *lines = reply, *line;

	wifi.scanning = false;
	wifi.scan_failed = !request("SCAN_RESULTS");
	if (wifi.scan_failed)
		return;
	wifi.count = 0;
	strsep(&lines, "\n"); /* Column names */
	while ((line = strsep(&lines, "\n")) != NULL)
		add_result(line);
	qsort(wifi.list, (size_t)wifi.count, sizeof(wifi.list[0]), strongest_first);
}

static void read_events(void)
{
	char message[1024];

	while (wpa_ctrl_pending(events) > 0) {
		size_t len = sizeof(message) - 1;
		char *event;

		if (wpa_ctrl_recv(events, message, &len) < 0)
			break;
		message[len] = 0;
		event = strchr(message, '>'); /* <priority>CTRL-EVENT-... */
		if (!event)
			continue;
		event++;
		if (wifi.scanning && !strncmp(event, WPA_EVENT_SCAN_RESULTS,
					     strlen(WPA_EVENT_SCAN_RESULTS)))
			scan_results();
		if (wifi.scanning && !strncmp(event, WPA_EVENT_SCAN_FAILED,
					     strlen(WPA_EVENT_SCAN_FAILED))) {
			wifi.scanning = false;
			wifi.scan_failed = true;
		}
		if (wifi.state == JOINING && !strncmp(event, WPA_EVENT_TEMP_DISABLED,
						     strlen(WPA_EVENT_TEMP_DISABLED))) {
			wifi_disconnect();
			wifi.state = strstr(event, "reason=WRONG_KEY") ? WRONG_KEY : JOIN_FAILED;
		}
	}
}

static void drop_radio(void)
{
	wpa_ctrl_close(events);
	wpa_ctrl_close(commands);
	events = commands = NULL;
	wifi = (struct wireless){ 0 };
}

int wifi_fd(void)
{
	return events ? wpa_ctrl_get_fd(events) : -1;
}

/* A VM can receive a USB radio over xHCI and still lack a driver for it:
 * the device is visible with wireless class e0 while wlan0 never appears.
 * Distinguish that from a VM that was simply started without an adapter.
 */
static bool usb_wireless(void)
{
	DIR *dir = opendir("/sys/bus/usb/devices");
	struct dirent *entry;
	bool found = false;

	if (!dir)
		return false;
	while (!found && (entry = readdir(dir))) {
		char path[288], kind[4];
		const char *node;
		int fd, n;

		if (entry->d_name[0] == '.')
			continue;
		node = strchr(entry->d_name, ':') ? "bInterfaceClass" : "bDeviceClass";
		n = snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/%s",
			     entry->d_name, node);
		if (n < 0 || (size_t)n >= sizeof(path))
			continue;
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		n = read(fd, kind, sizeof(kind));
		close(fd);
		found = n >= 2 && kind[0] == 'e' && kind[1] == '0';
	}
	closedir(dir);
	return found;
}

void wifi_poll(double now)
{
	bool complete;
	int status;

	if (supplicant > 0 && waitpid(supplicant, &status, WNOHANG) == supplicant) {
		supplicant = 0;
		drop_radio();
		wifi.state = STARTING;
		wifi.exit_status = status;
		retry_at = now + 2;
	}
	if (access("/sys/class/net/wlan0", F_OK)) {
		if (wifi.state != NO_ADAPTER)
			drop_radio();
		wifi.driverless = usb_wireless();
		return;
	}
	wifi.driverless = false;
	/* USB may appear after boot, including in a VM with a working eth0. */
	if (supplicant <= 0 && now >= retry_at) {
		static char *const args[] = {
			"wpa_supplicant", "-i", "wlan0", "-D", "nl80211", "-C", CTRL_DIR, NULL
		};

		wifi.state = STARTING;
		wifi.exit_status = 0;
		wifi.start_error = posix_spawn(&supplicant, SUPPLICANT, NULL, NULL, args, environ);
		if (wifi.start_error)
			supplicant = 0;
		retry_at = now + 2;
	}
	if (supplicant <= 0)
		return;
	if (!commands) {
		wifi.state = STARTING;
		if (access(CTRL_PATH, F_OK))
			return;
		commands = wpa_ctrl_open2(CTRL_PATH, CTRL_DIR);
		events = wpa_ctrl_open2(CTRL_PATH, CTRL_DIR);
		if (!commands || !events || wpa_ctrl_attach(events)) {
			drop_radio();
			return;
		}
		fcntl(wpa_ctrl_get_fd(commands), F_SETFD, FD_CLOEXEC);
		fcntl(wifi_fd(), F_SETFD, FD_CLOEXEC);
		wifi.state = WIFI_IDLE;
	}
	read_events();
	if (wifi.scanning && now >= scan_until) {
		wifi.scanning = false;
		wifi.scan_failed = true;
	}
	if (wifi.state != JOINING && wifi.state != ASSOCIATED)
		return;
	if (!request("STATUS")) {
		drop_radio();
		return;
	}
	/* Carrier can be up during the WPA handshake. Do not run DHCP yet. */
	complete = strstr(reply, "\nwpa_state=COMPLETED\n") != NULL;
	if (wifi.state == ASSOCIATED && !complete) {
		wifi.state = JOINING;
		join_until = now + 25;
	}
	if (wifi.state == JOINING) {
		if (complete) {
			wifi.state = ASSOCIATED;
		} else if (now >= join_until) {
			wifi_disconnect();
			wifi.state = JOIN_FAILED;
		}
	}
}
