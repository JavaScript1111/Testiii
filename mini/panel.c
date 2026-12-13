// SPDX-License-Identifier: GPL-2.0-only
#include "draw.h"
#include "network.h"
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <wctype.h>

#define PAPER 0xf1f5fc
#define INK   0x14233f
#define GRAY  0x445672
#define BLUE  0x1559dc
#define NAVY  0x122750
#define LILAC 0xe1ebff
#define WHITE 0xffffff
#define RED   0xb92738

#define ROWS 5
#define ROW_Y 134
#define ROW_H 68
#define KEYS_TOP 320

/* Shared geometry for painting and hit testing, in 800x600 layout units. */
static const struct rect adapter = { 24, 78, 368, 88 }, manual_wifi = { 408, 78, 368, 88 };
static const struct rect power = { 594, 13, 182, 50 }, clock_box = { 410, 13, 170, 50 };
static const struct rect check = { 50, 313, 244, 48 }, scan = { 308, 313, 196, 48 };
static const struct rect leave = { 518, 313, 232, 48 }, renew = { 526, 519, 250, 56 };
static const struct rect back = { 24, 14, 143, 52 }, more = { 550, 14, 226, 52 };
static const struct rect add = { 24, 513, 370, 60 };
static const struct rect prev = { 548, 513, 64, 60 }, next = { 712, 513, 64, 60 };
static const struct rect name_box = { 24, 78, 518, 74 }, security = { 554, 78, 222, 74 };
static const struct rect pass_box = { 24, 162, 752, 74 }, reveal = { 704, 163, 70, 72 };
static const struct rect join = { 529, 249, 247, 56 };

enum page { HOME, NETWORKS, LOGIN };
enum damage {
	PAGE = 1, LINK = 2, COUNTERS = 4, SELECTION = 8,
	NAME = 16, PASSWORD = 32, MESSAGE = 64, KEYBOARD = 128, INPUT = 256, SEARCH = 512
};

static unsigned int dirty = PAGE;
static enum page page, return_page;
static struct utsname system_name;
static unsigned long uptime;
static int mouse_x = -1, mouse_y = -1;
static int channel;
static struct network net;
static unsigned int submitting, scanning;
static int selected;
static bool manual, edit_name, show, shift, symbols, russian;
static struct access_point chosen;
static char password[64];
static const wchar_t *error;

static bool hit(struct rect r)
{
	int x = mouse_x * WIDTH / fb_width, y = mouse_y * HEIGHT / fb_height;

	return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static bool radio_ready(void)
{
	return net.radio.state != NO_ADAPTER && net.radio.state != STARTING;
}

static unsigned int command(enum net_action action)
{
	return network_send(channel, action, NULL, NULL, false);
}

static void forget_password(void)
{
	explicit_bzero(password, sizeof(password));
	show = false;
	dirty |= PASSWORD;
}

static void change_page(enum page to)
{
	forget_password();
	submitting = 0;
	error = NULL;
	shift = symbols = russian = false;
	page = to;
	dirty = PAGE;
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
	return_page = page == HOME ? HOME : NETWORKS;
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
		bool radio_changed = net.radio.state != current.radio.state;

		if (page == HOME) {
			if (net.rx != current.rx || net.tx != current.tx)
				dirty |= COUNTERS;
			if (net.status != current.status || net.carrier != current.carrier ||
			    net.leased != current.leased || net.ethernet != current.ethernet ||
			    net.wireless != current.wireless || radio_changed ||
			    memcmp(net.address, current.address, sizeof(net.address)))
				dirty |= LINK;
		}
		if (page == NETWORKS && (radio_changed || net.radio.count != current.radio.count ||
		    memcmp(net.radio.list, current.radio.list, sizeof(net.radio.list))))
			dirty |= LINK;
		net = current;
		if (net.receipt == scanning)
			scanning = 0;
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
			error = L"Неверный пароль. Попробуйте ещё раз.";
		else if (radio_ready())
			error = L"Проверьте имя сети и пароль.";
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
	shift = symbols = russian = false;
	error = NULL;
	dirty |= NAME | PASSWORD | MESSAGE | KEYBOARD;
}

static void submit(void)
{
	if (!radio_ready())
		return;
	dirty |= MESSAGE;
	if (!chosen.ssid[0]) {
		focus_name(true);
		error = L"Введите имя сети.";
	} else if (chosen.secured && strlen(password) < 8) {
		focus_name(false);
		error = L"Пароль WPA2: от 8 до 63 символов.";
	} else {
		submitting = network_send(channel, JOIN_WIFI, &chosen, password, manual);
		forget_password();
		error = submitting ? NULL : L"Не удалось отправить запрос.";
		dirty |= NAME;
	}
}

static void edit_key(int key)
{
	if (key == GLFW_KEY_BACKSPACE && (edit_name || chosen.secured)) {
		char *input = edit_name ? chosen.ssid : password;
		size_t len = strlen(input);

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
	n = wcrtomb(bytes, (wchar_t)code, &state);
	if (n == (size_t)-1 || len + n >= (edit_name ? sizeof(chosen.ssid) : sizeof(password))) {
		error = edit_name ? L"Имя сети: до 32 байт." : L"Пароль: до 63 символов.";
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
	if (page == LOGIN && !submitting)
		type_char(code);
}

static void activate(GLFWwindow *window, int key)
{
	if (key == GLFW_KEY_F10) {
		glfwSetWindowShouldClose(window, GLFW_TRUE);
	} else if (key == GLFW_KEY_ESCAPE) {
		if (submitting)
			command(LEAVE_WIFI);
		change_page(page == LOGIN ? return_page : HOME);
	} else if (submitting) {
		return;
	} else if (key == GLFW_KEY_F1) {
		change_page(HOME);
		command(USE_ADAPTER);
	} else if (key == GLFW_KEY_F2) {
		change_page(NETWORKS);
		refresh();
	} else if (key == GLFW_KEY_F3) {
		login(true);
	} else if (page == NETWORKS) {
		if (key == GLFW_KEY_F5)
			refresh();
		else if (key == GLFW_KEY_UP)
			select_row(selected - 1);
		else if (key == GLFW_KEY_DOWN)
			select_row(selected + 1);
		else if (key == GLFW_KEY_LEFT)
			select_row(selected - ROWS);
		else if (key == GLFW_KEY_RIGHT)
			select_row((selected / ROWS + 1) * ROWS);
		else if (key == GLFW_KEY_ENTER && net.radio.count)
			login(false);
	} else if (page == LOGIN) {
		edit_key(key);
	} else if (key == GLFW_KEY_F4 && net.wireless) {
		command(LEAVE_WIFI);
	} else if (key == GLFW_KEY_F6) {
		command(RENEW_IP);
	} else if (key == GLFW_KEY_F5 || key == GLFW_KEY_ENTER) {
		command(PROBE_INTERNET);
	}
}

static void on_key(GLFWwindow *window, int key, int scancode, int action, int mods)
{
	if (action == GLFW_PRESS || (action == GLFW_REPEAT && key == GLFW_KEY_BACKSPACE))
		activate(window, key);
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
	if (page == NETWORKS)
		select_row(row_under_pointer());
}

static void badge(struct rect r, const wchar_t *key, uint32_t fg, uint32_t bg)
{
	box(r, 7, bg);
	center(SMALL, r, fg, key);
}

static void button(struct rect r, enum icon image, const wchar_t *label, const wchar_t *key,
		   uint32_t fg, uint32_t bg)
{
	bool primary = fg == WHITE;
	int cy = r.y + r.h / 2;

	box(r, 13, bg);
	if (image != NO_ICON) {
		icon(image, r.x + 28, cy, fg);
		r.x += 43;
		r.w -= 43;
	}
	if (key) {
		badge(RECT(r.x + r.w - 53, cy - 14, 40, 28), key, fg,
		      primary ? 0x3c6fc9 : 0xdce7fd);
		r.w -= 56;
	}
	center(BODY, r, fg, label);
}

/* The touch keyboard and its hit targets are built from the same layout. */
enum special_key { CASE = -5, DELETE, LANGUAGE, SYMBOLS, ENTER };
struct keycap {
	struct rect bounds;
	int code;
	const wchar_t *label;
};

static struct keycap keys[64];
static size_t key_count;

static void keycap(struct rect r, int code, const wchar_t *label)
{
	if (key_count < ARRAY_SIZE(keys))
		keys[key_count++] = (struct keycap){ r, code, label };
}

static void draw_key(const struct keycap *key)
{
	struct rect r = key->bounds;
	int code = key->code;
	uint32_t bg = code > 0 ? WHITE : 0xc7d6ee;
	uint32_t fg = INK;

	if (code == ENTER || (code == CASE && shift)) {
		bg = BLUE;
		fg = WHITE;
	}
	box(r, 9, bg);
	if (code == CASE || code == DELETE)
		icon(code == CASE ? SHIFT : ERASE, r.x + r.w / 2, r.y + r.h / 2, fg);
	else
		center(code > 32 ? BOLD : BODY, r, fg,
		       key->label ? key->label : (wchar_t[]){ code, 0 });
}

static void letters(const wchar_t *s, int y, int inset)
{
	int count = (int)wcslen(s);
	int width = WIDTH - 2 * inset;

	for (int i = 0; i < count; i++) {
		int x = inset + width * i / count, end = inset + width * (i + 1) / count;
		wchar_t ch = shift ? (wchar_t)towupper(s[i]) : s[i];

		keycap(RECT(x + 3, y, end - x - 6, 46), ch, NULL);
	}
}

static void layout_keys(void)
{
	key_count = 0;
	letters(L"1234567890", 330, 16);
	letters(symbols ? L"!@#$%^&*()_" : russian ? L"йцукенгшщзхъ" : L"qwertyuiop", 383, 16);
	letters(symbols ? L"-=+[]{}\\|:;\"" : russian ? L"фывапролджэ" : L"asdfghjkl", 436, 46);
	keycap(RECT(19, 489, 76, 46), symbols ? '`' : CASE, NULL);
	letters(symbols ? L"~',./?<>" : russian ? L"ячсмитьбюё" : L"zxcvbnm", 489, 98);
	keycap(RECT(705, 489, 76, 46), DELETE, NULL);
	keycap(RECT(19, 542, 96, 46), SYMBOLS, symbols ? (russian ? L"АБВ" : L"ABC") : L"?123");
	if (edit_name)
		keycap(RECT(122, 542, 72, 46), LANGUAGE, russian ? L"EN" : L"РУ");
	else
		keycap(RECT(122, 542, 72, 46), '_', L"_");
	keycap(RECT(201, 542, 263, 46), ' ', L"Пробел");
	keycap(RECT(471, 542, 64, 46), '-', L"-");
	keycap(RECT(542, 542, 64, 46), '.', L".");
	keycap(RECT(613, 542, 168, 46), ENTER, edit_name && chosen.secured ? L"Далее" : L"Войти");
}

static void draw_keyboard(void)
{
	layout_keys();
	box(RECT(0, KEYS_TOP, WIDTH, HEIGHT - KEYS_TOP), 0, 0xdfe7f5);
	for (size_t i = 0; i < key_count; i++)
		draw_key(&keys[i]);
}

static void tap_key(void)
{
	/* Several taps (e.g. Shift and a letter) can arrive in one evdev read. */
	if (dirty & (PAGE | KEYBOARD))
		layout_keys();
	for (size_t i = 0; i < key_count; i++) {
		if (!hit(keys[i].bounds))
			continue;
		switch (keys[i].code) {
		case CASE:
			shift = !shift;
			dirty |= KEYBOARD;
			break;
		case DELETE:
			edit_key(GLFW_KEY_BACKSPACE);
			break;
		case LANGUAGE:
			russian = !russian;
			shift = symbols = false;
			dirty |= KEYBOARD;
			break;
		case SYMBOLS:
			symbols = !symbols;
			shift = false;
			dirty |= KEYBOARD;
			break;
		case ENTER:
			edit_key(GLFW_KEY_ENTER);
			break;
		default:
			type_char(keys[i].code);
			if (shift) {
				shift = false;
				dirty |= KEYBOARD;
			}
		}
		return;
	}
}

static void on_click(GLFWwindow *window, int code, int action, int mods)
{
	if (code != GLFW_MOUSE_BUTTON_LEFT || action != GLFW_PRESS)
		return;
	if (page == HOME) {
		if (hit(adapter))
			activate(window, GLFW_KEY_F1);
		else if (hit(manual_wifi))
			activate(window, GLFW_KEY_F3);
		else if (hit(scan))
			activate(window, GLFW_KEY_F2);
		else if (hit(power))
			activate(window, GLFW_KEY_F10);
		else if (hit(check))
			activate(window, GLFW_KEY_F5);
		else if (hit(renew))
			activate(window, GLFW_KEY_F6);
		else if (hit(leave) && net.wireless && net.carrier)
			activate(window, GLFW_KEY_F4);
	} else if (hit(back)) {
		activate(window, GLFW_KEY_ESCAPE);
	} else if (page == NETWORKS) {
		int row = row_under_pointer();

		if (hit(more))
			refresh();
		else if (hit(add))
			login(true);
		else if (hit(prev))
			activate(window, GLFW_KEY_LEFT);
		else if (hit(next))
			activate(window, GLFW_KEY_RIGHT);
		else if (row >= 0 && row < net.radio.count) {
			selected = row;
			login(false);
		}
	} else if (!submitting) {
		if (hit(more)) {
			activate(window, manual ? GLFW_KEY_F2 : GLFW_KEY_F3);
		} else if (hit(join)) {
			submit();
		} else if (hit(name_box)) {
			focus_name(true);
		} else if (hit(security) && manual) {
			forget_password();
			chosen.secured = !chosen.secured;
			edit_name = true;
			error = NULL;
			dirty |= PAGE;
		} else if (hit(reveal) && chosen.secured) {
			show = !show;
			dirty |= PASSWORD;
		} else if (hit(pass_box)) {
			focus_name(false);
		} else if (edit_name || chosen.secured) {
			tap_key();
		}
	}
}

static void choice(struct rect r, enum icon image, const wchar_t *title, const wchar_t *detail,
		   const wchar_t *key, bool active)
{
	struct rect inside = RECT(r.x + 2, r.y + 2, r.w - 4, r.h - 4);

	box(r, 18, active ? BLUE : 0xd6e0ee);
	box(inside, 16, WHITE);
	box(RECT(r.x + 17, r.y + 17, 54, 54), 16, active ? BLUE : LILAC);
	icon(image, r.x + 44, r.y + 44, active ? WHITE : BLUE);
	text(BOLD, r.x + 86, r.y + 30, INK, L"%ls", title);
	text(SMALL, r.x + 86, r.y + 59, GRAY, L"%ls", detail);
	badge(RECT(r.x + r.w - 56, r.y + 15, 40, 28), key, BLUE, LILAC);
}

static void draw_link(void)
{
	static const wchar_t *const notes[] = {
		[IDLE] = L"Доступ в интернет не проверен",
		[CHECKING] = L"Проверяем доступ к github.com...",
		[REACHABLE] = L"Интернет доступен: github.com:443",
		[DNS_FAILED] = L"DNS не смог найти github.com",
		[TCP_FAILED] = L"Нет ответа от github.com:443",
		[RENEWING] = L"Запрашиваем адрес у DHCP...",
		[RENEWED] = L"Настройки DHCP обновлены",
		[DHCP_FAILED] = L"Нет ответа DHCP. Обновите IP.",
	};
	static const wchar_t *const labels[] = { L"IPv4-адрес", L"Шлюз", L"DNS-сервер" };
	const wchar_t *headline = net.leased ? L"Сеть подключена" : L"Получение IP";
	const wchar_t *note = notes[net.status];
	bool busy = net.status == CHECKING || net.status == RENEWING;
	bool wired = net.ethernet && !net.wireless;

	if (!net.carrier) {
		headline = L"Нет подключения";
		if (net.radio.state == JOINING)
			note = L"Восстанавливаем подключение...";
		else if (wired)
			note = L"Проверьте соединение адаптера.";
		else if (radio_ready())
			note = L"Выберите сеть или введите имя и пароль.";
		else
			note = L"Включите сетевую карту с NAT в ВМ.";
	} else if (!net.leased) {
		if (net.status == DHCP_FAILED)
			headline = L"Нет IP-адреса";
		else
			note = L"Ожидаем ответа DHCP...";
	}
	box(RECT(24, 78, 752, 416), 0, PAPER);
	choice(adapter, ETHERNET, L"Через адаптер", net.ethernet ? L"Ethernet  /  DHCP" :
	       L"Нет сетевой карты", L"F1", wired);
	choice(manual_wifi, RADIO, L"Wi-Fi по паролю", L"Имя сети и пароль", L"F3",
	       net.wireless && net.carrier);

	box(RECT(24, 182, 752, 198), 20, NAVY);
	icon(GLOBE, 632, 281, 0x83bbff);
	box(RECT(52, 206, 12, 12), 6, net.leased ? 0x51e6bd : 0xffb768);
	if (net.wireless && net.radio.current.ssid[0]) {
		text(SMALL, 76, 212, 0xc9dcff, L"Wi-Fi   /");
		value(SMALL, 147, 212, 334, 0xc9dcff, net.radio.current.ssid, false);
	} else {
		text(SMALL, 76, 212, 0xc9dcff, wired ? L"Ethernet   /   eth0" : L"Состояние сети");
	}
	text(TITLE, 50, 251, WHITE, L"%ls", headline);
	text(BODY, 52, 287, 0xd4e4ff, L"%ls", note);
	button(check, NO_ICON, L"Проверить связь", L"F5", WHITE,
	       net.leased && !busy ? 0x2864ed : 0x405478);
	button(scan, NO_ICON, L"Сети Wi-Fi", L"F2", BLUE, WHITE);
	if (net.wireless && net.carrier)
		button(leave, NO_ICON, L"Отключить", L"F4", RED, WHITE);

	box(RECT(24, 396, 752, 98), 17, WHITE);
	for (int i = 0; i < 3; i++) {
		int x = 49 + i * 250;

		if (i)
			box(RECT(x - 25, 416, 1, 58), 0, 0xcbd7eb);
		text(SMALL, x, 425, GRAY, L"%ls", labels[i]);
		text(BOLD, x, 462, INK, L"%s", net.leased ? net.address[i] : "-");
	}
	button(renew, REFRESH, L"Обновить IP", L"F6", net.carrier && !busy ? BLUE : GRAY, LILAC);
}

static void transfer(int x, enum icon arrow, const wchar_t *label, unsigned long long bytes)
{
	static const wchar_t *const units[] = { L"Б", L"КБ", L"МБ", L"ГБ", L"ТБ" };
	double n = bytes;
	int unit = 0;

	while (n >= 1024 && unit < 4) {
		n /= 1024;
		unit++;
	}
	box(RECT(x, 523, 48, 48), 24, 0xdde9ff);
	icon(arrow, x + 24, 547, BLUE);
	text(SMALL, x + 62, 532, GRAY, L"%ls", label);
	text(BOLD, x + 62, 562, INK, L"%.*f %ls", unit ? 1 : 0, n, units[unit]);
}

static void draw_home(void)
{
	static unsigned long last;
	unsigned long t = uptime + (unsigned long)glfwGetTime();
	struct rect counters = RECT(24, 515, 490, 65);

	if (dirty & PAGE) {
		icon(MARK, 42, 38, BLUE);
		text(BOLD, 74, 38, INK, L"Mini Linux");
		box(RECT(207, 27, 1, 22), 0, 0xbecbe2);
		text(SMALL, 224, 39, GRAY, L"%s", system_name.release);
		button(power, POWER, L"Выключить", NULL, INK, 0xe1e8f5);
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
			present(RECT(24, 78, 752, 416));
			present(renew);
		}
	}
	if (dirty & (PAGE | COUNTERS)) {
		box(counters, 0, PAPER);
		transfer(24, DOWN, L"Принято", net.rx);
		transfer(274, UP, L"Отправлено", net.tx);
		if (!(dirty & PAGE))
			present(counters);
	}
}

static void draw_row(int index, bool partial)
{
	const struct access_point *ap = &net.radio.list[index];
	int y = ROW_Y + index % ROWS * ROW_H;
	struct rect r = RECT(32, y, 736, ROW_H);

	box(r, 0, WHITE);
	if (index == selected)
		box(r, 13, 0xe1ecff);
	for (int bar = 0; bar < 4; bar++) {
		int h = 7 + 6 * bar;

		box(RECT(54 + bar * 8, y + 46 - h, 6, h), 2,
		    bar == 0 || ap->signal >= -90 + bar * 12 ? BLUE : 0xbecde2);
	}
	value(BOLD, 107, y + 34, 358, INK, ap->ssid, false);
	if (net.radio.state == ASSOCIATED && net.radio.current.secured == ap->secured &&
	    !strcmp(ap->ssid, net.radio.current.ssid))
		text(SMALL, 483, y + 34, 0x006948, L"Подключено");
	text(SMALL, 623, y + 34, GRAY, ap->secured ? L"WPA2" : L"Открытая");
	icon(FORWARD, 739, y + 34, BLUE);
	if (partial)
		present(r);
}

static void draw_search(bool looking)
{
	const wchar_t *hint = L"Выберите сеть или введите её имя вручную.";
	struct rect message = RECT(24, 73, 752, 47);

	box(message, 0, PAPER);
	box(more, 0, PAPER);
	button(more, REFRESH, L"Обновить", L"F5", !looking && radio_ready() ? BLUE : GRAY, LILAC);
	if (looking)
		hint = L"Идёт поиск сетей...";
	else if (net.radio.scan_failed)
		hint = L"Не удалось обновить список. Нажмите F5.";
	else if (!radio_ready())
		hint = L"Для поиска сетей нужен Wi-Fi-адаптер в самой системе.";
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
		button(back, BACK, L"Назад", NULL, INK, 0xe1e8f5);
		text(TITLE, 192, 40, INK, L"Сети Wi-Fi");
		button(add, PLUS, L"Ввести имя и пароль", L"F3", WHITE, BLUE);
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
	box(list, 18, WHITE);
	if (net.radio.state == NO_ADAPTER) {
		icon(RADIO, 400, 215, BLUE);
		center(BOLD, RECT(24, 245, 752, 46), INK, L"Нет Wi-Fi-адаптера");
		center(BODY, RECT(24, 300, 752, 36), GRAY,
		       L"Для NAT выберите подключение через адаптер на главной.");
		center(BODY, RECT(24, 341, 752, 36), GRAY,
		       L"Для Wi-Fi передайте в ВМ USB-адаптер через xHCI.");
	} else if (!net.radio.count) {
		icon(RADIO, 400, 258, BLUE);
		center(BOLD, RECT(24, 291, 752, 46), INK, net.radio.state == STARTING ?
		       L"Включаем Wi-Fi..." : looking ? L"Ищем сети..." : L"Сети не найдены");
	}
	for (int i = first; i < net.radio.count && i < first + ROWS; i++)
		draw_row(i, false);
	box(navigation, 0, PAPER);
	if (net.radio.count > ROWS) {
		int pages = (net.radio.count + ROWS - 1) / ROWS;

		box(prev, 13, LILAC);
		box(next, 13, LILAC);
		icon(BACK, 580, 543, first ? BLUE : GRAY);
		icon(FORWARD, 744, 543, first + ROWS < net.radio.count ? BLUE : GRAY);
		text(BODY, 639, 543, INK, L"%d / %d", first / ROWS + 1, pages);
	}
	if (!(dirty & PAGE)) {
		present(list);
		present(navigation);
	}
}

static void field(struct rect r, bool focus, const wchar_t *title)
{
	box(r, 0, PAPER);
	box(r, 13, focus ? BLUE : 0xc1cfe4);
	box(RECT(r.x + 2, r.y + 2, r.w - 4, r.h - 4), 11, WHITE);
	text(SMALL, r.x + 20, r.y + 21, focus ? BLUE : GRAY, L"%ls", title);
}

static void draw_name(void)
{
	bool focus = edit_name && !submitting;
	struct rect input = RECT(39, 110, 489, 34);

	if (dirty & (PAGE | NAME))
		field(name_box, focus, L"Имя сети (SSID)");
	else
		box(input, 0, WHITE);
	if (!chosen.ssid[0])
		text(BODY, 49, 126, GRAY, L"Введите название сети");
	value(BOLD, 44, 126, 476, INK, chosen.ssid, focus);
	if (dirty & PAGE) {
		field(security, false, L"Защита");
		text(BOLD, 574, 126, manual ? BLUE : INK, chosen.secured ? L"WPA2" : L"Без пароля");
		if (manual)
			icon(FORWARD, 748, 115, BLUE);
	} else {
		present(dirty & NAME ? name_box : input);
	}
}

static void draw_password(void)
{
	bool focus = !edit_name && !submitting;
	struct rect input = RECT(39, 194, 660, 34);

	if (!chosen.secured) {
		box(pass_box, 0, PAPER);
		box(pass_box, 13, 0xffefd1);
		center(BODY, pass_box, 0x744109, L"Открытая сеть. Данные Wi-Fi не зашифрованы.");
		return;
	}
	if (dirty & (PAGE | PASSWORD)) {
		field(pass_box, focus, L"Пароль");
		icon(show ? HIDE : EYE, 739, 199, GRAY);
	} else {
		box(input, 0, WHITE);
	}
	if (!password[0] && !submitting)
		text(BODY, 49, 210, GRAY, L"От 8 до 63 символов");
	if (show) {
		value(BOLD, 44, 210, 648, INK, password, focus);
	} else {
		int x = 44;

		for (size_t i = 0; password[i]; i++, x += 10)
			box(RECT(x, 207, 7, 7), 3, INK);
		if (focus)
			box(RECT(x + 1, 198, 2, 24), 0, BLUE);
	}
	if (!(dirty & PAGE))
		present(dirty & PASSWORD ? pass_box : input);
}

static void draw_message(void)
{
	const wchar_t *hint = L"Профиль хранится только в памяти.";
	bool available = radio_ready() && !submitting;
	uint32_t color = GRAY;

	if (submitting)
		hint = L"Подключаемся... Назад для отмены.";
	else if (net.radio.state == STARTING)
		hint = L"Включаем Wi-Fi...";
	else if (!radio_ready())
		hint = L"Для Wi-Fi подключите USB-адаптер.";
	else if (error) {
		hint = error;
		color = RED;
	}
	box(RECT(24, 249, 752, 56), 0, PAPER);
	text(BODY, 25, 277, color, L"%ls", hint);
	button(join, NO_ICON, submitting ? L"Подключение..." : L"Подключиться", NULL,
	       WHITE, available ? BLUE : 0x577092);
}

static void draw_login(void)
{
	if (dirty & PAGE) {
		button(back, BACK, L"Назад", NULL, INK, 0xe1e8f5);
		text(TITLE, 188, 40, INK, manual && chosen.secured ? L"Wi-Fi по паролю" :
		     L"Подключение");
		button(more, NO_ICON, manual ? L"Сети Wi-Fi" : L"Ввести имя",
		       manual ? L"F2" : L"F3", BLUE, LILAC);
	}
	if ((dirty & (PAGE | NAME)) || (edit_name && (dirty & INPUT)))
		draw_name();
	if ((dirty & (PAGE | PASSWORD)) || (!edit_name && (dirty & INPUT)))
		draw_password();
	if (dirty & (PAGE | MESSAGE)) {
		draw_message();
		if (!(dirty & PAGE))
			present(RECT(24, 249, 752, 56));
	}
	if ((dirty & (PAGE | KEYBOARD)) && (manual || chosen.secured)) {
		draw_keyboard();
		if (!(dirty & PAGE))
			present(RECT(0, KEYS_TOP, WIDTH, HEIGHT - KEYS_TOP));
	}
}

static void draw(void)
{
	if (dirty & PAGE)
		box(RECT(0, 0, WIDTH, HEIGHT), 0, PAPER);
	if (page == HOME)
		draw_home();
	else if (page == NETWORKS)
		draw_networks();
	else
		draw_login();
	if (dirty & PAGE)
		present(RECT(0, 0, WIDTH, HEIGHT));
	dirty = 0;
	cursor(mouse_x, mouse_y);
}

int main(void)
{
	GLFWwindow *window;
	struct sysinfo info;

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
	uname(&system_name);
	sysinfo(&info);
	uptime = info.uptime;
	glfwSetCharCallback(window, on_char);
	glfwSetKeyCallback(window, on_key);
	glfwSetCursorPosCallback(window, on_move);
	glfwSetMouseButtonCallback(window, on_click);
	while (!glfwWindowShouldClose(window)) {
		update_network();
		draw();
		glfwWaitEventsTimeout(1.0);
	}
	forget_password();
	close(channel);
	glfwTerminate();
	execl("/bin/poweroff", "poweroff", (char *)NULL);
	perror("poweroff");
	return 1;
}
