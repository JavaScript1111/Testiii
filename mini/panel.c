// SPDX-License-Identifier: GPL-2.0-only
#include "draw.h"
#include "desktop.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <unistd.h>

#define ROWS 5
#define ROW_Y 134
#define ROW_H 68

/* Shared geometry for painting and hit testing, in 800x600 layout units. */
static const struct rect adapter = { 24, 74, 240, 118 }, manual_wifi = { 280, 74, 240, 118 };
static const struct rect offline = { 536, 74, 240, 118 }, proceed = { 510, 516, 266, 60 };
static const struct rect power = { 584, 12, 192, 50 }, clock_box = { 400, 12, 170, 50 };
static const struct rect check = { 46, 328, 166, 44 }, scan = { 222, 328, 162, 44 };
static const struct rect renew = { 394, 328, 181, 44 }, leave = { 585, 328, 169, 44 };
static const struct rect back = { 24, 14, 143, 52 }, more = { 550, 14, 226, 52 };
static const struct rect add = { 24, 513, 370, 60 };
static const struct rect prev = { 548, 513, 64, 60 }, next = { 712, 513, 64, 60 };
static const struct rect method = { 478, 98, 218, 52 }, cancel = { 104, 446, 192, 54 };
static const struct rect name_box = { 104, 181, 380, 84 }, security = { 496, 181, 200, 84 };
static const struct rect layout = { 390, 189, 82, 28 };
static const struct rect pass_box = { 104, 280, 592, 84 }, reveal = { 630, 281, 64, 82 };
static const struct rect feedback = { 104, 372, 592, 60 }, join = { 437, 446, 259, 54 };

static const struct rect language_power = { 539, 446, 94, 46 };
static const struct rect choices[] = {
	[ENGLISH] = { 176, 256, 448, 78 },
	[RUSSIAN] = { 176, 350, 448, 78 },
};
static enum language selection;

enum page { LANGUAGE, HOME, NETWORKS, LOGIN, DESKTOP };
enum damage {
	PAGE = 1, LINK = 2, COUNTERS = 4, SELECTION = 8,
	NAME = 16, PASSWORD = 32, MESSAGE = 64, INPUT = 128, SEARCH = 256
};

static unsigned int dirty = PAGE;
static enum page page, return_page;
static enum desktop_action finish = DESK_POWER;
static struct utsname system_name;
static unsigned long uptime;
static int mouse_x = -1, mouse_y = -1;
static int channel;
static struct network net;
static unsigned int submitting, scanning, offlining;
static int selected;
static bool manual, edit_name, show, russian, desktop_started;
static struct access_point chosen;
static char password[64];
static size_t excess;
static const wchar_t *error;

static bool hit(struct rect r)
{
	int x = mouse_x * WIDTH / fb_width, y = mouse_y * HEIGHT / fb_height;

	return contains(r, x, y);
}

static bool radio_ready(void)
{
	return net.radio.state != NO_ADAPTER && net.radio.state != STARTING;
}

/* Why the radio is not ready, for a rejected attempt. */
static const wchar_t *not_ready(void)
{
	if (net.radio.state == STARTING)
		return tr(UI_WIFI_START);
	return tr(net.radio.driverless ? UI_USB_NO_DRIVER : UI_NO_WIFI);
}

static unsigned int command(enum net_action action)
{
	return network_send(channel, action, NULL, NULL, false);
}

static void forget_password(void)
{
	explicit_bzero(password, sizeof(password));
	excess = 0;
	show = false;
	dirty |= PASSWORD;
}

static void change_page(enum page to)
{
	forget_password();
	submitting = 0;
	error = NULL;
	russian = false;
	if (to == DESKTOP) {
		desktop_started = true;
		client_close(NETWORK);
	}
	page = to;
	dirty = PAGE;
}

static void choose(enum language lang)
{
	set_language(lang);
	client_send(NETWORK, (struct app_event){ .kind = OPEN_WINDOW });
	change_page(HOME);
}

static void refresh(void)
{
	if (radio_ready() && !scanning && !net.radio.scanning) {
		scanning = command(SCAN_WIFI);
		dirty |= SEARCH;
	}
}

static void login(bool by_name)
{
	if (page != LOGIN)
		return_page = page;
	manual = edit_name = by_name;
	chosen = manual ? (struct access_point){ .secured = true } : net.radio.list[selected];
	change_page(LOGIN);
}

static void update_network(void)
{
	struct network current;

	while (network_read(channel, &current)) {
		bool ready = radio_ready();
		bool looking = scanning || net.radio.scanning;
		bool radio_changed = net.radio.state != current.radio.state ||
			net.radio.start_error != current.radio.start_error ||
			net.radio.exit_status != current.radio.exit_status ||
			net.radio.driverless != current.radio.driverless;

		if (page == HOME) {
			if (net.rx != current.rx || net.tx != current.tx)
				dirty |= COUNTERS;
			if (net.status != current.status || net.carrier != current.carrier ||
			    net.leased != current.leased || net.ethernet != current.ethernet ||
			    net.mode != current.mode || radio_changed ||
			    net.dhcp_error != current.dhcp_error ||
			    net.dhcp_status != current.dhcp_status ||
			    memcmp(net.address, current.address, sizeof(net.address)))
				dirty |= LINK;
		}
		if (page == NETWORKS && (radio_changed || net.radio.count != current.radio.count ||
		    memcmp(net.radio.list, current.radio.list, sizeof(net.radio.list))))
			dirty |= LINK;
		net = current;
		if (net.receipt == scanning)
			scanning = 0;
		if (offlining && net.receipt == offlining) {
			offlining = 0;
			if (net.mode == NET_OFFLINE)
				change_page(DESKTOP);
		}
		if (selected >= net.radio.count)
			selected = 0;
		if (page == NETWORKS) {
			if (looking != (scanning || net.radio.scanning))
				dirty |= SEARCH;
			if (!ready && radio_ready())
				refresh();
		}
		if (page != LOGIN)
			continue;
		if (radio_changed) {
			dirty |= MESSAGE;
			if (ready && !radio_ready())
				forget_password();
		}
		/* Ignore snapshots queued before the join command was processed. */
		if (!submitting || submitting != net.receipt || net.radio.state == JOINING)
			continue;
		submitting = 0;
		dirty |= NAME | MESSAGE | PASSWORD;
		if (net.radio.state == ASSOCIATED)
			change_page(HOME);
		else if (net.radio.state == WRONG_KEY)
			error = tr(UI_WRONG_PASSWORD);
		else if (radio_ready())
			error = tr(UI_CHECK_DETAILS);
		else
			error = not_ready();
	}
}

static void select_row(int row)
{
	if (row < 0 || row >= net.radio.count || row == selected)
		return;
	dirty |= row / ROWS == selected / ROWS ? SELECTION : LINK;
	selected = row;
}

static void focus_name(bool name)
{
	if (!manual || !chosen.secured || edit_name == name)
		return;
	edit_name = name;
	error = NULL;
	dirty |= NAME | PASSWORD | MESSAGE;
}

static void submit(void)
{
	if (!radio_ready()) {
		/* A grey button must still answer the click: say why nothing
		 * happened instead of swallowing the attempt silently.
		 */
		error = not_ready();
		dirty |= MESSAGE;
		return;
	}
	dirty |= MESSAGE;
	if (!chosen.ssid[0]) {
		focus_name(true);
		error = tr(UI_ENTER_SSID);
	} else if (chosen.secured && (excess || strlen(password) < 8)) {
		focus_name(false);
		forget_password();
		error = tr(UI_WRONG_PASSWORD);
	} else {
		submitting = network_send(channel, JOIN_WIFI, &chosen, password, manual);
		forget_password();
		error = submitting ? NULL : tr(UI_SEND_FAILED);
		dirty |= NAME;
	}
}

static void edit_key(int key)
{
	if (key == GLFW_KEY_BACKSPACE && (edit_name || chosen.secured)) {
		char *input = edit_name ? chosen.ssid : password;
		size_t len = strlen(input);

		if (!edit_name && excess) {
			excess--;
			return;
		}
		/* Names are UTF-8. Remove a whole character, not the last byte. */
		while (len && (input[--len] & 0xc0) == 0x80)
			;
		input[len] = 0;
		dirty |= INPUT;
		if (error) {
			error = NULL;
			dirty |= MESSAGE;
		}
	} else if (key == GLFW_KEY_TAB) {
		focus_name(!edit_name);
	} else if (key == GLFW_KEY_F8 && manual) {
		focus_name(true);
		russian = !russian;
		dirty |= NAME;
	} else if (key == GLFW_KEY_F9 && manual) {
		forget_password();
		chosen.secured = !chosen.secured;
		edit_name = true;
		error = NULL;
		dirty |= PAGE;
	} else if (key == GLFW_KEY_ENTER) {
		if (edit_name && chosen.ssid[0] && chosen.secured)
			focus_name(false);
		else
			submit();
	}
}

static void type_char(unsigned int code)
{
	char *input = edit_name ? chosen.ssid : password;
	size_t len = strlen(input);
	char bytes[MB_LEN_MAX];
	mbstate_t state = { 0 };
	size_t n;

	if ((!edit_name && !chosen.secured) || code < 32 || (!edit_name && code > 126))
		return;
	/* Don't silently submit the first 63 characters of a longer key. */
	if (!edit_name && len == sizeof(password) - 1) {
		excess++;
		return;
	}
	n = wcrtomb(bytes, (wchar_t)code, &state);
	if (n == (size_t)-1 || (edit_name && len + n >= sizeof(chosen.ssid))) {
		error = tr(UI_SSID_LIMIT);
		dirty |= MESSAGE;
		return;
	}
	memcpy(input + len, bytes, n);
	input[len + n] = 0;
	dirty |= INPUT;
	if (error) {
		error = NULL;
		dirty |= MESSAGE;
	}
}

static void on_char(GLFWwindow *window, unsigned int code)
{
	/* evdev supplies US key positions. Translate text entry in the desktop
	 * and the SSID, but never change a Wi-Fi password or a control chord.
	 */
	static const wchar_t us[] =
		L"`qwertyuiop[]asdfghjkl;'zxcvbnm,./~QWERTYUIOP{}ASDFGHJKL:\"ZXCVBNM<>?";
	static const wchar_t ru[] =
		L"ёйцукенгшщзхъфывапролджэячсмитьбю.ЁЙЦУКЕНГШЩЗХЪФЫВАПРОЛДЖЭЯЧСМИТЬБЮ,";

	_Static_assert(ARRAY_SIZE(us) == ARRAY_SIZE(ru), "layout mismatch");
	if (page == LANGUAGE) {
		if (code == '1' || code == '2')
			choose(code == '1' ? ENGLISH : RUSSIAN);
		return;
	}
	if (page != DESKTOP && (page != LOGIN || submitting))
		return;
	if (page == DESKTOP ? desktop_russian() : edit_name && russian) {
		const wchar_t *key = wcschr(us, code);

		if (key)
			code = ru[key - us];
	}
	if (page == DESKTOP)
		desktop_char(code);
	else
		type_char(code);
}

static void desktop_action(GLFWwindow *window, enum desktop_action action)
{
	if (action == DESK_NETWORK)
		change_page(HOME);
	else if (action == DESK_POWER || action == DESK_RESTART || action == DESK_REBOOT) {
		finish = action;
		glfwSetWindowShouldClose(window, GLFW_TRUE);
	}
}

static void network_key(int key)
{
	const struct app_reply *r = client_send(NETWORK, (struct app_event){
		.kind = KEY, .key = key,
		.net = { page == NETWORKS, net.mode == NET_WIFI, selected, ROWS, net.radio.count,
			 net.leased || desktop_started }
	});

	/* Preserve an offline way out even if a live system file was removed. */
	if (!r) {
		if (key == GLFW_KEY_F7)
			offlining = command(GO_OFFLINE);
		dirty |= PAGE;
		return;
	}
	switch (r->action) {
	case WIRED:
		change_page(HOME);
		command(USE_ADAPTER);
		break;
	case SCAN:
		change_page(NETWORKS);
		refresh();
		break;
	case MANUAL:
		login(true);
		break;
	case REFRESH_LIST:
		refresh();
		break;
	case SELECT_ROW:
		select_row(r->value);
		break;
	case CONNECT:
		if (page == NETWORKS && net.radio.count)
			login(false);
		break;
	case PROCEED:
		if (net.leased || desktop_started)
			change_page(DESKTOP);
		break;
	case OFFLINE:
		offlining = command(GO_OFFLINE);
		dirty |= LINK;
		break;
	case DISCONNECT:
		command(GO_OFFLINE);
		break;
	case RENEW:
		command(RENEW_IP);
		break;
	case PROBE:
		command(PROBE_INTERNET);
		break;
	}
}

static void activate(GLFWwindow *window, int key)
{
	if (key == GLFW_KEY_F10) {
		glfwSetWindowShouldClose(window, GLFW_TRUE);
	} else if (page == LANGUAGE) {
		if (key == GLFW_KEY_ENTER)
			choose(selection);
		else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN ||
			 key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT || key == GLFW_KEY_TAB) {
			selection = selection == ENGLISH ? RUSSIAN : ENGLISH;
			dirty = PAGE;
		}
	} else if (offlining) {
		return;
	} else if (key == GLFW_KEY_ESCAPE) {
		if (submitting)
			command(GO_OFFLINE);
		if (page == LOGIN)
			change_page(return_page);
		else if (page == HOME && desktop_started)
			change_page(DESKTOP);
		else
			change_page(HOME);
	} else if (submitting) {
		return;
	} else if (page == LOGIN && key != GLFW_KEY_F1 && key != GLFW_KEY_F2 &&
		   key != GLFW_KEY_F3) {
		edit_key(key);
	} else {
		network_key(key);
	}
}

static void on_key(GLFWwindow *window, int key, int scancode, int action, int mods)
{
	bool repeat = key == GLFW_KEY_BACKSPACE || key == GLFW_KEY_UP || key == GLFW_KEY_DOWN ||
		      key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT || key == GLFW_KEY_DELETE;

	if (action != GLFW_PRESS && !(repeat && action == GLFW_REPEAT))
		return;
	if (page == DESKTOP && key != GLFW_KEY_F10)
		desktop_action(window, desktop_key(key, mods));
	else
		activate(window, key);
}

static void on_scroll(GLFWwindow *window, double x, double y)
{
	if (page == DESKTOP && y)
		desktop_scroll(y > 0 ? 3 : -3);
}

static int row_under_pointer(void)
{
	if (!hit(RECT(24, ROW_Y, 752, ROW_H * ROWS)))
		return -1;
	return selected / ROWS * ROWS + (mouse_y * HEIGHT / fb_height - ROW_Y) / ROW_H;
}

static void on_move(GLFWwindow *window, double x, double y)
{
	mouse_x = (int)x;
	mouse_y = (int)y;
	if (fb_width)
		draw_hot(mouse_x * WIDTH / fb_width, mouse_y * HEIGHT / fb_height);
	if (page == DESKTOP)
		desktop_move(mouse_x * WIDTH / fb_width, mouse_y * HEIGHT / fb_height);
}

static void badge(struct rect r, const wchar_t *key, uint32_t fg, uint32_t bg)
{
	box(r, 7, bg);
	center(SMALL, r, fg, key);
}

static void button(struct rect r, enum icon image, const wchar_t *label, const wchar_t *key,
		   enum button_style style)
{
	int cy = r.y + r.h / 2;
	uint32_t fg = button_box(r, 13, style);

	if (image != NO_ICON) {
		icon(image, r.x + 28, cy, fg);
		r.x += 43;
		r.w -= 43;
	}
	if (key) {
		int width = text_width(SMALL, key) + 16;
		uint32_t shade = style == DISABLED_BUTTON ? BUTTON_OFF : KEYCAP;

		badge(RECT(r.x + r.w - width - 10, cy - 14, width, 28), key,
		      style == DISABLED_BUTTON ? fg : BUTTON_INK, shade);
		r.w -= width + 12;
	}
	center(r.h < 46 ? SMALL : BODY, r, fg, label);
}

static void on_click(GLFWwindow *window, int code, int action, int mods)
{
	if (code != GLFW_MOUSE_BUTTON_LEFT)
		return;
	if (page == DESKTOP) {
		int x = mouse_x * WIDTH / fb_width, y = mouse_y * HEIGHT / fb_height;

		desktop_action(window, desktop_click(x, y, action == GLFW_PRESS));
		return;
	}
	if (action != GLFW_PRESS)
		return;
	if (page == LANGUAGE) {
		if (hit(choices[ENGLISH]))
			choose(ENGLISH);
		else if (hit(choices[RUSSIAN]))
			choose(RUSSIAN);
		else if (hit(language_power))
			activate(window, GLFW_KEY_F10);
	} else if (page == HOME) {
		if (hit(adapter))
			activate(window, GLFW_KEY_F1);
		else if (hit(manual_wifi))
			activate(window, GLFW_KEY_F3);
		else if (hit(offline))
			activate(window, GLFW_KEY_F7);
		else if (hit(proceed))
			activate(window, GLFW_KEY_ENTER);
		else if (hit(scan))
			activate(window, GLFW_KEY_F2);
		else if (hit(power))
			activate(window, GLFW_KEY_F10);
		else if (hit(check))
			activate(window, GLFW_KEY_F5);
		else if (hit(renew))
			activate(window, GLFW_KEY_F6);
		else if (hit(leave) && net.mode == NET_WIFI && net.carrier)
			activate(window, GLFW_KEY_F4);
	} else if (hit(page == LOGIN ? cancel : back)) {
		activate(window, GLFW_KEY_ESCAPE);
	} else if (page == NETWORKS) {
		int row = row_under_pointer();

		if (hit(more))
			network_key(GLFW_KEY_F5);
		else if (hit(add))
			network_key(GLFW_KEY_F3);
		else if (hit(prev))
			activate(window, GLFW_KEY_LEFT);
		else if (hit(next))
			activate(window, GLFW_KEY_RIGHT);
		else if (row >= 0 && row < net.radio.count) {
			selected = row;
			network_key(GLFW_KEY_ENTER);
		}
	} else if (!submitting) {
		if (hit(method)) {
			activate(window, manual ? GLFW_KEY_F2 : GLFW_KEY_F3);
		} else if (hit(join)) {
			submit();
		} else if (hit(layout) && manual) {
			edit_key(GLFW_KEY_F8);
		} else if (hit(name_box)) {
			focus_name(true);
		} else if (hit(security) && manual) {
			edit_key(GLFW_KEY_F9);
		} else if (hit(reveal) && chosen.secured) {
			show = !show;
			dirty |= PASSWORD;
		} else if (hit(pass_box)) {
			focus_name(false);
		}
	}
}

static void choice(struct rect r, enum icon image, const wchar_t *title, const wchar_t *detail,
		   const wchar_t *key, bool active)
{
	button_box(r, 16, active ? CHOSEN_BUTTON : NORMAL_BUTTON);
	icon(image, r.x + 34, r.y + 31, active ? BUTTON_MARK : BUTTON_TEXT);
	badge(RECT(r.x + r.w - 56, r.y + 15, 40, 28), key, BUTTON_INK, KEYCAP);
	text(BOLD, r.x + 18, r.y + 66, BUTTON_TEXT, L"%ls", title);
	text(SMALL, r.x + 18, r.y + 94, GRAY, L"%ls", detail);
}

static void service_error(int x, int y, uint32_t color, const char *path, int err, int status)
{
	wchar_t detail[96];

	describe_failure(detail, ARRAY_SIZE(detail), err, status);
	text(DETAIL, x, y, color, L"%s: %ls", path, detail);
}

static void draw_link(void)
{
	static const enum message notes[] = {
		[IDLE] = UI_UNCHECKED,
		[CHECKING] = UI_CHECKING,
		[REACHABLE] = UI_REACHABLE,
		[DNS_FAILED] = UI_DNS_FAILED,
		[TCP_FAILED] = UI_TCP_FAILED,
		[RENEWING] = UI_RENEWING,
		[RENEWED] = UI_RENEWED,
		[DHCP_FAILED] = UI_DHCP_FAILED,
	};
	static const enum message labels[] = { UI_IP, UI_GATEWAY, UI_DNS };
	const wchar_t *headline = net.leased ? tr(UI_CONNECTED) : tr(UI_GETTING_IP);
	const wchar_t *note = tr(notes[net.status]);
	bool busy = net.status == CHECKING || net.status == RENEWING;
	bool probe = net.leased && !busy, can_renew = net.carrier && !busy;
	bool wired = net.ethernet && net.mode == NET_WIRED;
	bool wireless = net.mode == NET_WIFI && net.carrier;
	bool enter = (net.leased || desktop_started) && !offlining;

	if (offlining) {
		headline = tr(UI_DISCONNECTING);
		note = tr(UI_GOING_OFFLINE);
	} else if (net.mode == NET_OFFLINE) {
		headline = tr(UI_OFFLINE);
		note = tr(UI_CHOOSE_NETWORK);
	} else if (!net.carrier) {
		headline = tr(UI_NO_LINK);
		if (net.radio.state == JOINING)
			note = tr(UI_RECONNECTING);
		else if (wired)
			note = tr(UI_CHECK_CABLE);
		else if (radio_ready())
			note = tr(UI_SELECT_WIFI);
		else
			note = tr(UI_PRESS_F7);
	} else if (!net.leased) {
		if (net.status == DHCP_FAILED)
			headline = tr(UI_NO_ADDRESS);
		else
			note = tr(UI_WAIT_DHCP);
	}
	box(RECT(24, 74, 752, 420), 0, PAPER);
	choice(adapter, ETHERNET, tr(UI_ADAPTER), net.ethernet ? tr(UI_ETHERNET) :
	       tr(UI_NO_ADAPTER), L"F1", wired);
	choice(manual_wifi, RADIO, tr(UI_WIFI_PASSWORD), tr(UI_SSID_PASSWORD), L"F3", wireless);
	choice(offline, DISCONNECTED, tr(UI_OFFLINE), tr(UI_OFFLINE_MODE), L"F7",
	       net.mode == NET_OFFLINE);

	box(RECT(24, 206, 752, 184), 18, 0x263f5b);
	icon(GLOBE, 664, wireless ? 267 : 297, BLUE);
	if (net.mode == NET_WIFI && net.radio.current.ssid[0]) {
		text(SMALL, 47, 234, GRAY, L"Wi-Fi   /");
		value(SMALL, 122, 234, 360, GRAY, net.radio.current.ssid, false);
	} else {
		text(SMALL, 47, 234, GRAY, wired ? L"Ethernet   /   eth0" : tr(UI_STATUS));
	}
	text(TITLE, 45, 269, WHITE, L"%ls", headline);
	if (!offlining && net.status == DHCP_FAILED && (net.dhcp_error || net.dhcp_status))
		service_error(47, 303, RED, DHCP_CLIENT, net.dhcp_error, net.dhcp_status);
	else
		text(BODY, 47, 303, INK, L"%ls", note);
	button(check, NO_ICON, tr(UI_CHECK), L"F5", probe ? NORMAL_BUTTON : DISABLED_BUTTON);
	button(scan, NO_ICON, tr(UI_SCAN), L"F2", NORMAL_BUTTON);
	button(renew, NO_ICON, tr(UI_RENEW), L"F6", can_renew ? NORMAL_BUTTON : DISABLED_BUTTON);
	if (wireless)
		button(leave, NO_ICON, tr(UI_DISCONNECT), L"F4", DANGER_BUTTON);

	box(RECT(24, 404, 752, 90), 16, CARD);
	for (int i = 0; i < 3; i++) {
		int x = 49 + i * 250;

		if (i)
			box(RECT(x - 25, 422, 1, 54), 0, EDGE);
		text(SMALL, x, 432, GRAY, L"%ls", tr(labels[i]));
		text(BOLD, x, 466, INK, L"%s", net.leased ? net.address[i] : "-");
	}
	box(proceed, 0, PAPER);
	button(proceed, NO_ICON, desktop_started ? tr(UI_TO_DESKTOP) : tr(UI_CONTINUE),
	       L"Enter", enter ? NORMAL_BUTTON : DISABLED_BUTTON);
}

static void transfer(int x, enum icon arrow, const wchar_t *label, unsigned long long bytes)
{
	static const enum message units[] = { UI_BYTE, UI_KB, UI_MB, UI_GB, UI_TB };
	double n = bytes;
	int unit = 0;

	while (n >= 1024 && unit < 4) {
		n /= 1024;
		unit++;
	}
	box(RECT(x, 523, 48, 48), 24, MIST);
	icon(arrow, x + 24, 547, BLUE);
	text(SMALL, x + 62, 532, GRAY, L"%ls", label);
	text(BOLD, x + 62, 562, INK, L"%.*f %ls", unit ? 1 : 0, n, tr(units[unit]));
}

static void draw_home(void)
{
	static unsigned long last;
	unsigned long t = uptime + (unsigned long)glfwGetTime();
	struct rect counters = RECT(24, 515, 470, 65);

	if (dirty & PAGE) {
		icon(MARK, 42, 38, BLUE);
		text(BOLD, 74, 38, INK, L"Mini Linux");
		box(RECT(207, 27, 1, 22), 0, EDGE);
		if (desktop_root())
			badge(RECT(224, 23, 70, 30), L"root", WHITE, DANGER);
		else
			value(SMALL, 224, 39, 172, GRAY, system_name.release, false);
		button(power, POWER, tr(UI_SHUTDOWN), NULL, NORMAL_BUTTON);
	}
	if ((dirty & PAGE) || last != t) {
		last = t;
		box(clock_box, 0, PAPER);
		icon(TIMER, 444, 38, GRAY);
		text(SMALL, 466, 39, GRAY, L"%02lu:%02lu:%02lu", t / 3600, t / 60 % 60, t % 60);
		if (!(dirty & PAGE))
			present(clock_box);
	}
	if (dirty & (PAGE | LINK)) {
		draw_link();
		if (!(dirty & PAGE)) {
			present(RECT(24, 74, 752, 420));
			present(proceed);
		}
	}
	if (dirty & (PAGE | COUNTERS)) {
		box(counters, 0, PAPER);
		transfer(24, DOWN, tr(UI_RECEIVED), net.rx);
		transfer(258, UP, tr(UI_SENT), net.tx);
		if (!(dirty & PAGE))
			present(counters);
	}
}

static void draw_row(int index, bool partial)
{
	const struct access_point *ap = &net.radio.list[index];
	int y = ROW_Y + index % ROWS * ROW_H;
	struct rect r = RECT(32, y, 736, ROW_H);

	box(r, 0, CARD);
	if (index == selected)
		box(r, 13, HIGHLIGHT);
	for (int bar = 0; bar < 4; bar++) {
		int h = 7 + 6 * bar;

		box(RECT(54 + bar * 8, y + 46 - h, 6, h), 2,
		    bar == 0 || ap->signal >= -90 + bar * 12 ? BLUE : EDGE);
	}
	value(BOLD, 107, y + 34, 358, INK, ap->ssid, false);
	if (net.radio.state == ASSOCIATED && net.radio.current.secured == ap->secured &&
	    !strcmp(ap->ssid, net.radio.current.ssid))
		text(SMALL, 483, y + 34, SUCCESS, tr(UI_ACTIVE));
	text(SMALL, 623, y + 34, GRAY, ap->secured ? L"WPA2" : tr(UI_OPEN));
	icon(FORWARD, 739, y + 34, BLUE);
	if (partial)
		present(r);
}

static void draw_search(bool looking)
{
	const wchar_t *hint = tr(UI_CHOOSE_WIFI);
	struct rect message = RECT(24, 73, 752, 47);

	box(message, 0, PAPER);
	box(more, 0, PAPER);
	button(more, REFRESH, tr(UI_REFRESH), L"F5",
	       !looking && radio_ready() ? NORMAL_BUTTON : DISABLED_BUTTON);
	if (net.radio.start_error || net.radio.exit_status)
		hint = tr(UI_WIFI_FAILED);
	else if (looking)
		hint = tr(UI_SCANNING);
	else if (net.radio.scan_failed)
		hint = tr(UI_REFRESH_FAILED);
	else if (!radio_ready())
		hint = tr(UI_SCAN_ADAPTER);
	text(BODY, 26, 96, GRAY, L"%ls", hint);
	if (!(dirty & PAGE)) {
		present(more);
		present(message);
	}
}

static void draw_networks(void)
{
	static int previous;
	bool looking = scanning || net.radio.scanning;
	bool rebuild = (dirty & (PAGE | LINK)) || ((dirty & SEARCH) && !net.radio.count);
	int first = selected / ROWS * ROWS;
	struct rect list = RECT(24, 126, 752, 356), navigation = RECT(548, 513, 228, 60);

	if (dirty & PAGE) {
		button(back, BACK, tr(UI_BACK), NULL, NORMAL_BUTTON);
		text(TITLE, 192, 40, INK, tr(UI_WIFI_LIST));
		if (desktop_root())
			badge(RECT(478, 25, 60, 30), L"root", WHITE, DANGER);
		button(add, PLUS, tr(UI_MANUAL_LOGIN), L"F3", NORMAL_BUTTON);
	}
	if (dirty & (PAGE | LINK | SEARCH))
		draw_search(looking);
	if (!rebuild) {
		if (dirty & SELECTION) {
			draw_row(previous, true);
			draw_row(selected, true);
			previous = selected;
		}
		return;
	}
	previous = selected;
	box(list, 0, PAPER);
	box(list, 18, CARD);
	if (net.radio.start_error || net.radio.exit_status) {
		service_error(75, 292, RED, SUPPLICANT, net.radio.start_error,
			      net.radio.exit_status);
	} else if (net.radio.state == NO_ADAPTER) {
		icon(RADIO, 400, 215, BLUE);
		center(BOLD, RECT(24, 245, 752, 46), INK,
		       tr(net.radio.driverless ? UI_USB_NO_DRIVER : UI_NO_WIFI));
		center(BODY, RECT(24, 300, 752, 36), GRAY,
		       tr(UI_NAT_HINT));
		center(BODY, RECT(24, 341, 752, 36), GRAY,
		       tr(net.radio.driverless ? UI_USB_OTHER : UI_WIFI_HINT));
	} else if (!net.radio.count) {
		icon(RADIO, 400, 258, BLUE);
		center(BOLD, RECT(24, 291, 752, 46), INK, net.radio.state == STARTING ?
		       tr(UI_WIFI_START) : looking ? tr(UI_SEARCH) : tr(UI_NO_NETWORKS));
	}
	for (int i = first; i < net.radio.count && i < first + ROWS; i++)
		draw_row(i, false);
	box(navigation, 0, PAPER);
	if (net.radio.count > ROWS) {
		int pages = (net.radio.count + ROWS - 1) / ROWS;
		bool more_rows = first + ROWS < net.radio.count;

		icon(BACK, 580, 543, button_box(prev, 13, first ? NORMAL_BUTTON : DISABLED_BUTTON));
		icon(FORWARD, 744, 543,
		     button_box(next, 13, more_rows ? NORMAL_BUTTON : DISABLED_BUTTON));
		text(BODY, 639, 543, INK, L"%d / %d", first / ROWS + 1, pages);
	}
	if (!(dirty & PAGE)) {
		present(list);
		present(navigation);
	}
}

static void field(struct rect r, bool focus, const wchar_t *title)
{
	box(r, 0, CARD);
	border(r, 12, focus ? 2 : 1, focus ? BLUE : EDGE, PAPER);
	text(SMALL, r.x + 19, r.y + 23, focus ? BLUE : GRAY, L"%ls", title);
}

static void draw_name(void)
{
	bool focus = edit_name && !submitting;
	struct rect input = RECT(118, 221, 354, 34);

	if (dirty & (PAGE | NAME)) {
		field(name_box, focus, tr(UI_SSID));
		if (manual)
			badge(layout, russian ? tr(UI_RU_KEYS) : L"EN  F8", BUTTON_TEXT, BUTTON_BG);
	} else {
		box(input, 0, PAPER);
	}
	if (!chosen.ssid[0])
		text(BODY, 129, 238, GRAY, tr(UI_NAME_HINT));
	value(BOLD, 123, 238, 342, INK, chosen.ssid, focus);
	if (dirty & PAGE) {
		field(security, false, tr(UI_SECURITY));
		text(BOLD, 515, 238, manual ? BLUE : INK,
		     chosen.secured ? L"WPA2" : tr(UI_NO_PASSWORD));
		if (manual)
			badge(RECT(646, 189, 38, 28), L"F9", BUTTON_TEXT, BUTTON_BG);
	} else {
		present(dirty & NAME ? name_box : input);
	}
}

static void draw_password(void)
{
	bool focus = !edit_name && !submitting;
	struct rect input = RECT(118, 320, 512, 34);

	if (!chosen.secured) {
		box(pass_box, 13, 0x453117);
		center(BODY, pass_box, 0xffd38a, tr(UI_UNSECURED));
		return;
	}
	if (dirty & (PAGE | PASSWORD)) {
		field(pass_box, focus, tr(UI_PASSWORD));
		button_box(RECT(641, 301, 42, 42), 10, NORMAL_BUTTON);
		icon(show ? HIDE : EYE, 662, 322, BUTTON_TEXT);
	} else {
		box(input, 0, PAPER);
	}
	if (!password[0] && !submitting)
		text(BODY, 129, 337, GRAY, tr(UI_PASSWORD_HINT));
	if (show) {
		value(BOLD, 123, 337, 504, INK, password, focus);
	} else {
		int x = 123;

		for (size_t i = 0; password[i]; i++, x += 8)
			box(RECT(x, 334, 6, 6), 3, INK);
		if (focus)
			box(RECT(x + 1, 325, 2, 24), 0, BLUE);
	}
	if (!(dirty & PAGE))
		present(dirty & PASSWORD ? pass_box : input);
}

static void draw_message(void)
{
	const wchar_t *hint = tr(UI_PROFILE_MEMORY);
	bool available = radio_ready() && !submitting;
	uint32_t color = GRAY;

	if (submitting)
		hint = tr(UI_ESC_CANCEL);
	else if (error) {
		/* An explicit result outranks the passive state hints, so a
		 * rejected attempt stays visible even without a ready radio.
		 */
		hint = error;
		color = RED;
	} else if (net.radio.state == STARTING)
		hint = tr(UI_WIFI_START);
	else if (!radio_ready())
		hint = tr(net.radio.driverless ? UI_USB_NO_DRIVER : UI_PLUG_ADAPTER);
	box(feedback, 0, CARD);
	if (net.radio.start_error || net.radio.exit_status)
		service_error(106, 401, RED, SUPPLICANT, net.radio.start_error,
			      net.radio.exit_status);
	else
		text(BODY, 106, 401, color, L"%ls", hint);
	box(join, 0, CARD);
	button(join, NO_ICON, submitting ? tr(UI_CONNECTING) : tr(UI_CONNECT), L"Enter",
	       available ? NORMAL_BUTTON : DISABLED_BUTTON);
}

static void draw_login(void)
{
	if (dirty & PAGE) {
		if (desktop_root())
			badge(RECT(656, 22, 70, 30), L"root", WHITE, DANGER);
		box(RECT(72, 70, 656, 460), 20, CARD);
		icon(RADIO, 121, 124, BLUE);
		text(TITLE, 154, 124, INK, manual && chosen.secured ? tr(UI_WIFI_PASSWORD) :
		     tr(UI_CONNECTION));
		button(method, NO_ICON, manual ? tr(UI_WIFI_LIST) : tr(UI_MANUAL_NAME),
		       manual ? L"F2" : L"F3", NORMAL_BUTTON);
		button(cancel, BACK, tr(UI_BACK), L"Esc", NORMAL_BUTTON);
	}
	if ((dirty & (PAGE | NAME)) || (edit_name && (dirty & INPUT)))
		draw_name();
	if ((dirty & (PAGE | PASSWORD)) || (!edit_name && (dirty & INPUT)))
		draw_password();
	if (dirty & (PAGE | MESSAGE)) {
		draw_message();
		if (!(dirty & PAGE)) {
			present(feedback);
			present(join);
		}
	}
}

/* The welcome screen is bilingual before there is an interface language. */
static void draw_language(void)
{
	static const wchar_t *const names[] = { L"English", L"Русский" };

	desktop_background();
	border(RECT(144, 87, 512, 426), 24, 1, EDGE, CARD);
	icon(MARK, 198, 136, BLUE);
	text(BOLD, 229, 136, INK, L"Mini Linux");
	if (desktop_root())
		badge(RECT(550, 121, 74, 30), L"root", WHITE, DANGER);
	text(TITLE, 176, 191, INK, L"Choose your language");
	text(BODY, 177, 226, GRAY, L"Выберите язык системы");
	for (size_t i = 0; i < ARRAY_SIZE(choices); i++) {
		struct rect r = choices[i];
		bool active = selection == i;
		int cy = r.y + r.h / 2;

		button_box(r, 15, active ? CHOSEN_BUTTON : NORMAL_BUTTON);
		badge(RECT(r.x + 18, cy - 18, 36, 36), i ? L"2" : L"1", BUTTON_INK, KEYCAP);
		text(BOLD, r.x + 74, cy, BUTTON_TEXT, L"%ls", names[i]);
		icon(FORWARD, r.x + r.w - 35, cy, BUTTON_TEXT);
	}
	text(SMALL, 178, 469, GRAY, L"↑  ↓     Enter");
	button_box(language_power, 12, NORMAL_BUTTON);
	icon(POWER, 568, 469, BUTTON_TEXT);
	text(DETAIL, 588, 469, BUTTON_TEXT, L"F10");
}

static void draw(void)
{
	if (page == DESKTOP) {
		desktop_draw(&net, &system_name, dirty & PAGE);
	} else {
		if (dirty & PAGE)
			box(RECT(0, 0, WIDTH, HEIGHT), 0, PAPER);
		if (page == LANGUAGE) {
			if (dirty & PAGE)
				draw_language();
		} else if (page == HOME)
			draw_home();
		else if (page == NETWORKS)
			draw_networks();
		else
			draw_login();
		if (page != LANGUAGE && !client_active(NETWORK)) {
			box(RECT(24, 205, 752, 185), 12, CARD);
			center(BOLD, RECT(24, 249, 752, 38), RED, tr(UI_CLIENT_FAILED));
			center(SMALL, RECT(24, 306, 752, 38), INK, L"/Apps/Network.exe  ·  F7");
		}
		if (dirty & PAGE)
			present(RECT(0, 0, WIDTH, HEIGHT));
	}
	dirty = 0;
	if (!cursor(mouse_x, mouse_y))
		dirty |= PAGE;
}

/* A damaged system fails here instead of drawing a half-working desktop.
 * /etc/integrity leaves /run/system-broken behind, so repairing the files
 * from the root shell clears the flag and the desktop comes back.
 */
static int broken_screen(void)
{
	char line[200];
	wchar_t wide[200];
	FILE *log = fopen("/run/system-broken.log", "r");
	int y = 300;

	box(RECT(0, 0, WIDTH, HEIGHT), 0, BUTTON_RED);
	center(TITLE, RECT(0, 150, WIDTH, 48), WHITE, tr(UI_BROKEN_TITLE));
	center(BODY, RECT(0, 210, WIDTH, 32), WHITE, tr(UI_BROKEN_HELP));
	if (log) {
		center(DETAIL, RECT(0, 262, WIDTH, 24), WHITE, tr(UI_BROKEN_DETAIL));
		while (y < HEIGHT - 40 && fgets(line, sizeof(line), log)) {
			line[strcspn(line, "\n")] = '\0';
			if (mbstowcs(wide, line, sizeof(wide) / sizeof(wide[0])) == (size_t)-1)
				continue;
			center(DETAIL, RECT(0, y, WIDTH, 20), WHITE, wide);
			y += 22;
		}
		fclose(log);
	}
	present(RECT(0, 0, WIDTH, HEIGHT));
	/* present() only queues the damage: the scene-to-front blit and
	 * the dirty ioctl live in fb_flush, which the normal frame path
	 * reaches through cursor(). Without it the red frame never
	 * reaches the scanout. The result travels to the smoke test
	 * through /tmp/panel-drew.
	 */
	return fb_flush() ? 0 : -1;
}

int main(void)
{
	GLFWwindow *window;
	struct sysinfo info;
	bool broken_seen = false;

	setlocale(LC_CTYPE, "C.UTF-8");
	channel = network_start();
	if (channel < 0) {
		perror("network");
		return 1;
	}
	glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_NULL);
	if (!glfwInit())
		return 1;
	glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
	window = glfwCreateWindow(WIDTH, HEIGHT, "Mini Linux", NULL, NULL);
	if (!window || !fb_attach(window, channel)) {
		glfwTerminate();
		return 1;
	}
	desktop_init();
	uname(&system_name);
	sysinfo(&info);
	uptime = info.uptime;
	glfwSetCharCallback(window, on_char);
	glfwSetKeyCallback(window, on_key);
	glfwSetCursorPosCallback(window, on_move);
	glfwSetMouseButtonCallback(window, on_click);
	glfwSetScrollCallback(window, on_scroll);
	while (!glfwWindowShouldClose(window)) {
		bool root = desktop_root();
		double timeout, begin;

		/* A failed integrity check owns the screen until it passes again.
		 * The state probe lands in /tmp: the panel may not be allowed to
		 * create files in /run, and the serial smoke test reads it back.
		 */
		{
			static unsigned long loop;
			static FILE *history;
			int flag = access("/run/system-broken", F_OK);
			/* One fd held open for the panel's lifetime: appending
			 * keeps working even if later fopens fail with EMFILE,
			 * and every loop's flag value survives as history for
			 * the smoke test to read after the window closes.
			 */
			if (!history)
				history = fopen("/tmp/panel-hb", "a");
			if (history) {
				int fds = -1;
				DIR *dir = opendir("/proc/self/fd");
				if (dir) {
					fds = 0;
					while (readdir(dir))
						fds++;
					closedir(dir);
				}
				fprintf(history, "%lu %d %d %d %d\n",
					loop++, flag, errno, fds, (int)getpid());
				fflush(history);
			}
			if (!flag) {
				/* Two panel processes have been observed; the
				 * probes record which one saw the flag, how
				 * often it painted, and whether the flush
				 * reached the scanout.
				 */
				FILE *probe = fopen("/tmp/panel-saw", "a");
				int flushed;
				if (probe) {
					fprintf(probe, "%d %lu\n",
						(int)getpid(), loop);
					fclose(probe);
				}
				broken_seen = true;
				flushed = broken_screen();
				probe = fopen("/tmp/panel-drew", "a");
				if (probe) {
					fprintf(probe, "%d %lu %d\n",
						(int)getpid(), loop, flushed);
					fclose(probe);
				}
				glfwWaitEventsTimeout(1);
				continue;
			}
		}
		if (broken_seen) {
			broken_seen = false;
			dirty |= PAGE;
		}
		if (client_failed(NETWORK) && page != DESKTOP && page != LANGUAGE)
			change_page(HOME);
		if (fb_ready(WATCH_NET))
			update_network();
		if (page == DESKTOP)
			desktop_action(window, desktop_pending());
		begin = glfwGetTime();
		timeout = desktop_update(page == DESKTOP);
		if (page == HOME && timeout > 1)
			timeout = 1; /* Uptime with seconds, unlike the desktop clock. */
		/* The shell can exit while the network page is in front. */
		if (root != desktop_root())
			dirty |= PAGE;
		draw();
		/* A frame budget includes the paint and scanout, not just sleep. */
		if (!dirty) {
			timeout -= glfwGetTime() - begin;
			/* Never sleep past the next broken-flag check: the clock
			 * may want a whole minute, but a damaged system must own
			 * the screen within a second of the flag appearing.
			 */
			if (timeout > 1)
				timeout = 1;
			glfwWaitEventsTimeout(timeout > 0 ? timeout : 0);
		}
	}
	desktop_shutdown();
	forget_password();
	close(channel);
	glfwTerminate();
	/* Ask the running BusyBox init, just as its reboot and poweroff
	 * applets do. A full reboot can still recover a damaged /bin.
	 */
	if (kill(1, finish == DESK_RESTART ? SIGQUIT :
		 finish == DESK_REBOOT ? SIGTERM : SIGUSR2)) {
		perror("init");
		return 1;
	}
	return 0;
}
