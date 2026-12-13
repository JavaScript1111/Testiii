// SPDX-License-Identifier: GPL-2.0-only
#include "fb.h"
#include "wifi.h"
#include <locale.h>
#include <math.h>
#include <netdb.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>

struct glyph {
	int width, height, dx, dy, advance;
	const char *alpha;
};

#include "assets.h"

#define PAPER 0xf3f6fb
#define INK   0x17243c
#define GRAY  0x53647c
#define BLUE  0x285de3
#define WHITE 0xffffff

static uint32_t frame[HEIGHT][WIDTH];
static struct utsname system_name;
static int mouse_x = -1, mouse_y = -1;

static uint32_t blend(uint32_t bg, uint32_t fg, unsigned int alpha)
{
	uint32_t result = 0;

	for (int s = 0; s <= 16; s += 8) {
		unsigned int a = (bg >> s) & 255, b = (fg >> s) & 255;

		result |= ((a * (255 - alpha) + b * alpha) / 255) << s;
	}
	return result;
}

static void box(int x, int y, int w, int h, int radius, uint32_t color)
{
	for (int i = 0; i < h; i++) {
		uint32_t *row = &frame[y + i][x];
		double dy = radius - (i < h / 2 ? i : h - 1 - i) - 0.5;
		double cut = dy > 0 ? radius - sqrt(radius * radius - dy * dy) : 0;
		int left = (int)cut, right = w - 1 - left;
		unsigned int alpha = (unsigned int)((1 + left - cut) * 255);

		row[left] = blend(row[left], color, alpha);
		row[right] = blend(row[right], color, alpha);
		for (int j = left + 1; j < right; j++)
			row[j] = color;
	}
}

static void paint(const struct glyph *g, int x, int y, uint32_t color)
{
	const unsigned char *src = (const unsigned char *)g->alpha;

	x += g->dx;
	y += g->dy;
	for (int i = 0; i < g->height; i++) {
		for (int j = 0; j < g->width; j++, src++) {
			uint32_t *p;

			if (!*src || (unsigned int)(x + j) >= WIDTH ||
			    (unsigned int)(y + i) >= HEIGHT)
				continue;
			p = &frame[y + i][x + j];
			*p = blend(*p, color, *src);
		}
	}
}

static int text(const struct glyph *font, int x, int y, uint32_t color, const wchar_t *fmt, ...)
{
	wchar_t buf[100];
	va_list args;
	int len;

	va_start(args, fmt);
	len = vswprintf(buf, ARRAY_SIZE(buf), fmt, args);
	va_end(args);
	for (int i = 0; i < len; i++) {
		unsigned int ch = (unsigned int)buf[i];
		const struct glyph *g = &font[ch < ARRAY_SIZE(small) && font[ch].alpha ? ch : '?'];

		paint(g, x, y, color);
		x += g->advance;
	}
	return x;
}

enum status { IDLE, CHECKING, REACHABLE, DNS_FAILED, TCP_FAILED, RENEWING, RENEWED, DHCP_FAILED };
static const wchar_t *const notes[] = {
	[IDLE] = L"Доступ в интернет не проверен",
	[CHECKING] = L"Проверяем доступ к github.com:443...",
	[REACHABLE] = L"Интернет доступен: github.com:443",
	[DNS_FAILED] = L"DNS не смог найти github.com",
	[TCP_FAILED] = L"Нет ответа от github.com:443",
	[RENEWING] = L"Запрашиваем адрес у DHCP...",
	[RENEWED] = L"Настройки DHCP обновлены",
	[DHCP_FAILED] = L"Нет ответа DHCP. Повторите запрос по F6.",
};
static enum status status;
static pid_t probe;
static double deadline;
static bool carrier, wifi_mode;
static ino_t lease;
static char address[3][16];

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

/*
 * A DHCP lease alone is not evidence of Internet access. Test DNS and TCP
 * only on request. Run both in a bounded child so input stays responsive.
 */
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

static void update_network(void)
{
	FILE *f = fopen("/run/lease", "r");
	struct stat st;
	ino_t current = 0;
	bool had_link = carrier;
	double now = glfwGetTime();
	int result;

	carrier = wifi_mode ? wifi.state == ASSOCIATED : number("/sys/class/net/eth0/carrier");
	if (f) {
		if (carrier && !fstat(fileno(f), &st) &&
		    fscanf(f, "%15s%15s%15s", address[0], address[1], address[2]) == 3)
			current = st.st_ino;
		fclose(f);
	}
	/* The DHCP hook atomically replaces this file on every successful ACK. */
	if (current != lease) {
		status = current && status == RENEWING ? RENEWED : IDLE;
		lease = current;
	}
	if (!carrier)
		status = IDLE;
	else if (!lease && !had_link)
		deadline = now + 15;
	else if ((status == RENEWING || (!lease && status == IDLE)) && now >= deadline)
		status = DHCP_FAILED;
	if (probe > 0 && waitpid(probe, &result, WNOHANG) == probe) {
		probe = 0;
		if (status == CHECKING)
			status = WIFEXITED(result) ? WEXITSTATUS(result) : TCP_FAILED;
	}
}

#define ROWS 5
#define ROW_Y 176
#define ROW_H 56

enum page { HOME, NETWORKS, LOGIN };
static enum page page;
static struct access_point chosen;
static int selected;
static bool manual, edit_name, submitting;
static char password[64];
static const wchar_t *error;

struct button {
	enum page page;
	int x, y, w, h, key;
	const wchar_t *label, *shortcut;
	const struct glyph *icon;
};

static const struct button buttons[] = {
	{ HOME, 398, 18, 148, 44, GLFW_KEY_F2, L"Wi-Fi", L"F2", &wifi_icon },
	{ HOME, 64, 230, 226, 44, GLFW_KEY_F5, L"Проверить связь", L"F5", NULL },
	{ HOME, 556, 321, 212, 44, GLFW_KEY_F6, L"Обновить IP", L"F6", &refresh },
	{ HOME, 355, 321, 186, 44, GLFW_KEY_F4, L"Отключить", L"F4", NULL },
	{ HOME, 556, 509, 212, 48, GLFW_KEY_F10, L"Выключить", L"F10", &power },
	{ NETWORKS, 556, 86, 212, 44, GLFW_KEY_F5, L"Обновить", L"F5", &refresh },
	{ NETWORKS, 32, 509, 154, 48, GLFW_KEY_ESCAPE, L"Назад", L"Esc", NULL },
	{ NETWORKS, 202, 509, 205, 48, GLFW_KEY_F3, L"Другая сеть", L"F3", NULL },
	{ NETWORKS, 425, 509, 48, 48, GLFW_KEY_LEFT, L"<", NULL, NULL },
	{ NETWORKS, 481, 509, 48, 48, GLFW_KEY_RIGHT, L">", NULL, NULL },
	{ LOGIN, 32, 509, 172, 48, GLFW_KEY_ESCAPE, L"Назад", L"Esc", NULL },
	{ LOGIN, 520, 509, 248, 48, GLFW_KEY_ENTER, L"Подключиться", L"Enter", NULL },
};

static bool visible(const struct button *b)
{
	if (b->key == GLFW_KEY_F10)
		return page != LOGIN;
	if (b->page != page)
		return false;
	if (b->key == GLFW_KEY_F4)
		return wifi_mode && carrier;
	if (page == NETWORKS && wifi.state == NO_ADAPTER)
		return b->key == GLFW_KEY_ESCAPE;
	if (b->key == GLFW_KEY_LEFT || b->key == GLFW_KEY_RIGHT)
		return wifi.count > ROWS;
	return true;
}

static bool hovered(const struct button *b)
{
	return mouse_x >= b->x && mouse_x < b->x + b->w &&
	       mouse_y >= b->y && mouse_y < b->y + b->h;
}

static void change_page(enum page to)
{
	explicit_bzero(password, sizeof(password));
	error = NULL;
	submitting = false;
	page = to;
}

static void update_wifi(void)
{
	wifi_poll(glfwGetTime());
	if (selected >= wifi.count)
		selected = 0;
	if (page == LOGIN && wifi.state == NO_ADAPTER) {
		change_page(NETWORKS);
	} else if (submitting && wifi.state != JOINING) {
		submitting = false;
		if (wifi.state == ASSOCIATED)
			change_page(HOME);
		else if (wifi.state == WRONG_KEY)
			error = L"Неверный пароль. Попробуйте ещё раз.";
		else
			error = L"Не удалось подключиться. Проверьте сеть и пароль.";
	}
}

static void network_key(int key)
{
	if (key == GLFW_KEY_ESCAPE) {
		change_page(HOME);
		return;
	}
	if (wifi.state == NO_ADAPTER)
		return;
	if (key == GLFW_KEY_F5) {
		wifi_scan(glfwGetTime());
	} else if (key == GLFW_KEY_UP && selected > 0) {
		selected--;
	} else if (key == GLFW_KEY_DOWN && selected + 1 < wifi.count) {
		selected++;
	} else if (key == GLFW_KEY_LEFT && selected >= ROWS) {
		selected -= ROWS;
	} else if (key == GLFW_KEY_RIGHT && (selected / ROWS + 1) * ROWS < wifi.count) {
		selected = (selected / ROWS + 1) * ROWS;
	} else if (key == GLFW_KEY_F3 || (key == GLFW_KEY_ENTER && wifi.count)) {
		manual = key == GLFW_KEY_F3;
		chosen = manual ? (struct access_point){ .secured = true } : wifi.list[selected];
		edit_name = manual;
		change_page(LOGIN);
	}
}

static void login_key(int key)
{
	if (key == GLFW_KEY_ESCAPE) {
		if (submitting)
			wifi_disconnect();
		change_page(NETWORKS);
		return;
	}
	if (submitting)
		return;
	if (key == GLFW_KEY_BACKSPACE) {
		char *input = edit_name ? chosen.ssid : password;

		if (*input)
			input[strlen(input) - 1] = 0;
		error = NULL;
	} else if (key == GLFW_KEY_TAB && manual) {
		edit_name = !edit_name;
	} else if (key == GLFW_KEY_ENTER) {
		if (!chosen.ssid[0]) {
			edit_name = true;
			error = L"Введите имя сети.";
		} else if (edit_name) {
			edit_name = false;
			error = NULL;
		} else if (chosen.secured && strlen(password) < 8) {
			error = L"Для WPA2 нужно от 8 до 63 символов.";
		} else {
			submitting = true;
			error = NULL;
			wifi_join(&chosen, password, manual, glfwGetTime());
			explicit_bzero(password, sizeof(password));
		}
	}
}

static void on_char(GLFWwindow *window, unsigned int code)
{
	char *input = edit_name ? chosen.ssid : password;
	size_t len;

	if (page != LOGIN || submitting || !chosen.secured || code < 32 || code > 126)
		return;
	len = strlen(input);
	if (len >= (edit_name ? sizeof(chosen.ssid) : sizeof(password)) - 1) {
		error = edit_name ? L"Имя сети: до 32 символов." : L"Пароль: до 63 символов.";
		return;
	}
	input[len] = (char)code;
	input[len + 1] = 0;
	error = NULL;
}

static void activate(GLFWwindow *window, int key)
{
	if (key == GLFW_KEY_F10) {
		glfwSetWindowShouldClose(window, GLFW_TRUE);
	} else if (page == NETWORKS) {
		network_key(key);
	} else if (page == LOGIN) {
		login_key(key);
	} else if (key == GLFW_KEY_F2 || (key == GLFW_KEY_F4 && wifi_mode && carrier)) {
		if (key == GLFW_KEY_F4)
			wifi_disconnect();
		change_page(NETWORKS);
		wifi_scan(glfwGetTime());
	} else if (!carrier || probe > 0 || status == RENEWING) {
		return;
	} else if (key == GLFW_KEY_F6) {
		pid_t client = (pid_t)number("/run/udhcpc.pid");

		status = client > 1 && !kill(client, SIGUSR1) ? RENEWING : DHCP_FAILED;
		deadline = glfwGetTime() + 6;
	} else if (lease && (key == GLFW_KEY_F5 || key == GLFW_KEY_ENTER)) {
		probe = fork();
		if (!probe)
			_exit(check_access());
		status = probe > 0 ? CHECKING : TCP_FAILED;
	}
}

static void on_key(GLFWwindow *window, int key, int scancode, int action, int mods)
{
	if (action == GLFW_PRESS || (action == GLFW_REPEAT && key == GLFW_KEY_BACKSPACE))
		activate(window, key);
}

static int row_under_pointer(void)
{
	if (mouse_x < 32 || mouse_x >= 768 || mouse_y < ROW_Y || mouse_y >= ROW_Y + ROWS * ROW_H)
		return -1;
	return selected / ROWS * ROWS + (mouse_y - ROW_Y) / ROW_H;
}

static void on_move(GLFWwindow *window, double x, double y)
{
	int row;

	mouse_x = (int)x;
	mouse_y = (int)y;
	row = row_under_pointer();
	if (page == NETWORKS && row >= 0 && row < wifi.count)
		selected = row;
}

static void on_click(GLFWwindow *window, int button, int action, int mods)
{
	if (button != GLFW_MOUSE_BUTTON_LEFT || action != GLFW_PRESS)
		return;
	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++) {
		if (visible(&buttons[i]) && hovered(&buttons[i])) {
			activate(window, buttons[i].key);
			return;
		}
	}
	if (page == NETWORKS) {
		int row = row_under_pointer();

		if (row >= 0 && row < wifi.count) {
			selected = row;
			network_key(GLFW_KEY_ENTER);
		}
	} else if (page == LOGIN && manual && !submitting && mouse_x >= 62 && mouse_x < 738) {
		if (mouse_y >= 218 && mouse_y < 270)
			edit_name = true;
		if (mouse_y >= 325 && mouse_y < 377)
			edit_name = false;
	}
}

static void draw_button(const struct button *b)
{
	bool busy = probe > 0 || status == RENEWING;
	int x = b->x + 16, y = b->y + (b->h - 20) / 2;
	int key_w = b->key == GLFW_KEY_ENTER ? 56 : 40;
	int key_x = b->x + b->w - key_w - 14;
	uint32_t ink = INK, bg = hovered(b) ? 0xdbe3f1 : 0xe6ebf4;

	if ((page == HOME && b->key == GLFW_KEY_F5) || b->key == GLFW_KEY_ENTER) {
		ink = WHITE;
		bg = hovered(b) ? 0x497bfc : 0x3269f1;
		if ((page == HOME && (!lease || busy)) || submitting)
			bg = 0x405271;
	} else if (b->key == GLFW_KEY_F10 || b->key == GLFW_KEY_F4) {
		if (hovered(b)) {
			ink = 0xbd3038;
			bg = 0xffe5e6;
		}
	} else if (b->key != GLFW_KEY_ESCAPE) {
		ink = BLUE;
		bg = hovered(b) ? 0xd9e5ff : 0xe5ecfd;
		if ((b->key == GLFW_KEY_F6 && (!carrier || busy)) ||
		    (b->key == GLFW_KEY_F5 && wifi.scanning))
			ink = GRAY;
	}
	box(b->x, b->y, b->w, b->h, 11, bg);
	if (b->icon) {
		paint(b->icon, x, y, ink);
		x += 30;
	}
	text(body, x, y, ink, L"%ls", b->label);
	if (b->shortcut) {
		box(key_x, y - 2, key_w, 24, 6, blend(bg, ink, ink == WHITE ? 45 : 18));
		text(small, key_x + (wcslen(b->shortcut) == 2 ? 11 : 8), y + 1, ink,
		     L"%ls", b->shortcut);
	}
}

static void transfer(int x, const struct glyph *icon, const wchar_t *label, const char *path)
{
	static const wchar_t *const units[] = {L"Б", L"КБ", L"МБ", L"ГБ", L"ТБ"};
	double n = (double)number(path);
	int unit = 0;

	while (n >= 1024 && unit < 4) {
		n /= 1024;
		unit++;
	}
	box(x, 513, 40, 40, 20, 0xe2ebff);
	paint(icon, x + 11, 524, BLUE);
	text(small, x + 54, 509, GRAY, L"%ls", label);
	text(bold, x + 54, 530, INK, L"%.*f %ls", unit ? 1 : 0, n, units[unit]);
}

/* Fit even a 32-byte SSID made of wide characters within its column. */
static int network_name(const char *ssid, const struct glyph *font, int x, int y, int w,
			uint32_t color)
{
	wchar_t name[33];
	size_t len = mbstowcs(name, ssid, ARRAY_SIZE(name));
	int end = x + w;

	if (len == (size_t)-1)
		return x;
	for (size_t i = 0; i < len; i++) {
		if (x + 30 >= end)
			return text(font, x, y, color, L"...");
		x = text(font, x, y, color, L"%lc", name[i]);
	}
	return x;
}

static void draw_home(void)
{
	static const wchar_t *const labels[] = {L"IPv4-адрес", L"Шлюз", L"DNS-сервер"};
	const wchar_t *headline = lease ? L"Сеть подключена" : L"Получение IP";
	const wchar_t *note = !lease && status == IDLE ? L"Ожидаем ответа DHCP..." : notes[status];
	const char *stats = wifi_mode ? "/sys/class/net/wlan0/statistics/" :
					"/sys/class/net/eth0/statistics/";
	char path[64];

	if (!lease && status == DHCP_FAILED)
		headline = L"Нет IP-адреса";
	if (!carrier) {
		headline = L"Нет подключения";
		note = wifi_mode ? L"Нажмите F2 и выберите сеть Wi-Fi" : L"Проверьте сетевой адаптер";
		if (wifi.state == JOINING)
			note = L"Восстанавливаем подключение...";
	}
	box(32, 82, 736, 220, 22, 0x142550);
	paint(&globe, 475, 92, 0x82b5ff);
	box(65, 111, 10, 10, 5, lease ? 0x51e6bd : 0xffb768);
	if (wifi_mode) {
		int x = text(small, 85, 107, 0xb6ccf8, L"Wi-Fi   /   wlan0");

		if (wifi.current.ssid[0]) {
			x = text(small, x, 107, 0xb6ccf8, L"   /   ");
			network_name(wifi.current.ssid, small, x, 107, 475 - x, 0xb6ccf8);
		}
	} else {
		text(small, 85, 107, 0xb6ccf8, L"Ethernet   /   eth0   /   DHCP");
	}
	text(title, 63, 132, WHITE, L"%ls", headline);
	text(body, 65, 181, 0xc3d5fa, L"%ls", note);

	text(bold, 33, 331, INK, L"Параметры сети");
	box(32, 380, 736, 100, 16, WHITE);
	for (int i = 0; i < 3; i++) {
		int x = 60 + i * 245;

		if (i)
			box(x - 28, 403, 1, 54, 0, 0xdfe6ef);
		text(small, x, 402, GRAY, L"%ls", labels[i]);
		text(bold, x, 432, INK, L"%s", lease ? address[i] : "-");
	}
	snprintf(path, sizeof(path), "%srx_bytes", stats);
	transfer(32, &down, L"Принято", path);
	snprintf(path, sizeof(path), "%stx_bytes", stats);
	transfer(266, &up, L"Отправлено", path);
}

static void draw_networks(void)
{
	int first = selected / ROWS * ROWS;
	const wchar_t *hint = L"Выберите сеть мышью или стрелками и нажмите Enter";

	if (wifi.state == NO_ADAPTER) {
		box(32, 82, 736, 220, 22, 0x142550);
		paint(&globe, 475, 92, 0x82b5ff);
		paint(&wifi_icon, 65, 119, 0xb6ccf8);
		text(small, 97, 120, 0xb6ccf8, L"Wi-Fi   /   USB");
		text(title, 64, 154, WHITE, wifi_mode ? L"Поиск адаптера" : L"Нужен адаптер");
		text(body, 65, 213, 0xc3d5fa, wifi_mode ? L"Ожидаем устройство wlan0..." :
		     L"Сейчас используется Ethernet через QEMU.");
		box(32, 328, 736, 152, 16, WHITE);
		if (wifi_mode) {
			text(bold, 61, 348, INK, L"Если адаптер не появляется");
			text(body, 62, 388, GRAY, L"Проверьте ID и доступ QEMU к USB-устройству.");
			text(body, 62, 421, GRAY, L"Чипы: AR9271, RTL8187, RTL8188EU, MT7601U.");
		} else {
			text(bold, 61, 348, INK, L"Как подключить Wi-Fi");
			text(body, 62, 388, GRAY, L"Узнайте ID USB-адаптера через lsusb на компьютере.");
			text(body, 62, 421, GRAY, L"Перезапустите ВМ с этим ID. Пример: ./run --wifi 0cf3:9271");
		}
		return;
	}
	text(title, 32, 78, INK, L"Сети Wi-Fi");
	if (wifi.scanning)
		hint = L"Идёт поиск сетей...";
	else if (wifi.scan_failed)
		hint = L"Не удалось обновить список. Нажмите F5.";
	text(body, 34, 131, GRAY, L"%ls", hint);
	if (wifi.count > ROWS)
		text(small, 685, 136, GRAY, L"%d / %d", selected / ROWS + 1,
		     (wifi.count + ROWS - 1) / ROWS);
	box(32, 168, 736, 296, 16, WHITE);
	if (!wifi.count) {
		paint(&wifi_icon, 390, 257, BLUE);
		text(bold, 276, 294, INK, wifi.scanning ? L"Поиск доступных сетей" :
		     L"Нет доступных сетей");
		text(body, 198, 335, GRAY, L"Для скрытой сети введите имя и пароль через F3.");
	}
	for (int i = first; i < wifi.count && i < first + ROWS; i++) {
		const struct access_point *ap = &wifi.list[i];
		int y = ROW_Y + (i - first) * ROW_H;

		if (i == selected)
			box(40, y, 720, ROW_H, 11, 0xeaf1ff);
		for (int bar = 0; bar < 4; bar++) {
			int h = 6 + 5 * bar;

			box(62 + bar * 7, y + 38 - h, 5, h, 2,
			    bar == 0 || ap->signal >= -90 + bar * 12 ? BLUE : 0xcfd8e8);
		}
		network_name(ap->ssid, bold, 112, y + 16, 392, INK);
		if (wifi.state == ASSOCIATED && wifi.current.secured == ap->secured &&
		    !strcmp(ap->ssid, wifi.current.ssid))
			text(small, 506, y + 19, 0x087954, L"Подключено");
		text(small, 632, y + 19, GRAY, ap->secured ? L"WPA2" : L"Открытая");
		text(bold, 720, y + 15, BLUE, L">");
	}
}

static void draw_login(void)
{
	const wchar_t *hint = L"Пароль не сохраняется на диск.";
	bool focused = !submitting && edit_name;
	int x;

	text(title, 32, 78, INK, L"Подключение к Wi-Fi");
	text(body, 34, 131, GRAY, chosen.secured ? L"WPA2-Personal   /   wlan0" :
	     L"Открытая сеть   /   wlan0");
	box(32, 168, 736, 296, 16, WHITE);
	text(body, 62, 188, INK, L"Имя сети (SSID)");
	if (chosen.secured)
		text(small, 580, 190, GRAY, L"Раскладка: EN (US)");
	box(62, 218, 676, 52, 11, focused ? BLUE : PAPER);
	box(64, 220, 672, 48, 9, focused ? WHITE : PAPER);
	x = network_name(chosen.ssid, bold, 80, 232, 640, INK);
	if (focused)
		box(x + 1, 232, 2, 24, 0, BLUE);
	if (chosen.secured) {
		focused = !submitting && !edit_name;
		text(body, 62, 294, INK, L"Пароль");
		text(small, 607, 296, GRAY, L"8-63 символа");
		box(62, 325, 676, 52, 11, focused ? BLUE : 0xdce4f0);
		box(64, 327, 672, 48, 9, WHITE);
		x = 80;
		for (size_t i = 0; password[i]; i++, x += 10)
			box(x, 348, 6, 6, 3, INK);
		if (focused)
			box(x + 1, 339, 2, 24, 0, BLUE);
	} else {
		text(bold, 62, 304, INK, L"Подключиться без пароля?");
		hint = L"В этой сети нет шифрования Wi-Fi.";
	}
	if (submitting)
		hint = L"Подключаемся к сети... Для отмены нажмите Esc.";
	text(body, 62, 404, error ? 0xb7313c : GRAY, L"%ls", error ? error : hint);
}

static void draw(void)
{
	struct sysinfo info;
	unsigned long t;

	sysinfo(&info);
	t = info.uptime;
	box(0, 0, WIDTH, HEIGHT, 0, PAPER);
	paint(&mark, 31, 24, BLUE);
	text(bold, 78, 28, INK, L"Mini Linux");
	box(206, 30, 1, 20, 0, 0xcbd3e0);
	text(small, 223, 31, GRAY, L"%s", system_name.release);
	paint(&clock_icon, 580, 30, GRAY);
	text(small, 610, 31, GRAY, L"В работе   %02lu:%02lu:%02lu", t / 3600, t / 60 % 60, t % 60);

	if (page == NETWORKS)
		draw_networks();
	else if (page == LOGIN)
		draw_login();
	else
		draw_home();
	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++)
		if (visible(&buttons[i]))
			draw_button(&buttons[i]);
	if (mouse_x >= 0) {
		paint(&pointer, mouse_x + 1, mouse_y + 1, WHITE);
		paint(&pointer, mouse_x, mouse_y, 0x0a1121);
	}
}

int main(void)
{
	GLFWwindow *window;
	uint32_t *display;

	setlocale(LC_CTYPE, "C.UTF-8");
	glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_NULL);
	if (!glfwInit())
		return 1;
	glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
	window = glfwCreateWindow(WIDTH, HEIGHT, "Mini Linux", NULL, NULL);
	display = window ? fb_attach(window) : NULL;
	if (!display) {
		glfwTerminate();
		return 1;
	}
	uname(&system_name);
	wifi_mode = access("/sys/class/net/eth0", F_OK) != 0;
	if (wifi_mode)
		page = NETWORKS;
	glfwSetCharCallback(window, on_char);
	glfwSetKeyCallback(window, on_key);
	glfwSetCursorPosCallback(window, on_move);
	glfwSetMouseButtonCallback(window, on_click);
	while (!glfwWindowShouldClose(window)) {
		if (wifi_mode)
			update_wifi();
		update_network();
		draw();
		memcpy(display, frame, sizeof(frame));
		glfwWaitEventsTimeout(status == CHECKING || status == RENEWING || submitting ||
				      wifi.scanning ? 0.2 : 1.0);
	}
	explicit_bzero(password, sizeof(password));
	if (wifi_mode)
		wifi_disconnect();
	glfwTerminate();
	execl("/bin/poweroff", "poweroff", (char *)NULL);
	perror("poweroff");
	return 1;
}
