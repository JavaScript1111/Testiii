/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_NETWORK_H
#define MINI_NETWORK_H

#include "wifi.h"

enum net_action { USE_ADAPTER, SCAN_WIFI, JOIN_WIFI, LEAVE_WIFI, PROBE_INTERNET, RENEW_IP };
enum net_status { IDLE, CHECKING, REACHABLE, DNS_FAILED, TCP_FAILED, RENEWING, RENEWED, DHCP_FAILED };

/* Only public connection state crosses back to the panel, never the key. */
struct network {
	struct wireless radio;
	unsigned int receipt;
	enum net_status status;
	bool ethernet, wireless, carrier, leased;
	char address[3][16];
	unsigned long long rx, tx;
};

int network_start(void);
bool network_read(int fd, struct network *state);
unsigned int network_send(int fd, enum net_action action, const struct access_point *ap,
			  const char *password, bool hidden);

#endif
