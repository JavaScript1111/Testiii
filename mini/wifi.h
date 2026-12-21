/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_WIFI_H
#define MINI_WIFI_H

#include <stdbool.h>

#define SUPPLICANT "/bin/wpa_supplicant"

struct access_point {
	char ssid[33];
	int signal;
	bool secured;
};

enum wifi_state {
	NO_ADAPTER, STARTING, WIFI_IDLE, JOINING, ASSOCIATED, WRONG_KEY, JOIN_FAILED
};

struct wireless {
	enum wifi_state state;
	struct access_point list[32];
	int count;
	int start_error, exit_status;
	bool scanning, scan_failed;
	bool driverless; /* USB radio in the guest, but no driver bound. */
	struct access_point current;
};

extern struct wireless wifi;

int wifi_fd(void);
void wifi_poll(double now);
void wifi_scan(double now);
void wifi_join(const struct access_point *ap, const char *password, bool hidden, double now);
void wifi_disconnect(void);

#endif
