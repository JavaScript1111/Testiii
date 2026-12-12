// SPDX-License-Identifier: GPL-2.0-only
#include "fb.h"
#include <locale.h>
#include <math.h>
#include <netdb.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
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

static void text(const struct glyph *font, int x, int y, uint32_t color, const wchar_t *fmt, ...)
{
	wchar_t buf[100];
	va_list args;
	int len;

	va_start(args, fmt);
	len = vswprintf(buf, ARRAY_SIZE(buf), fmt, args);
	va_end(args);
	for (int i = 0; i < len; i++) {
		const struct glyph *g = &font[(unsigned int)buf[i] < ARRAY_SIZE(small) ? buf[i] : '?'];

		paint(g, x, y, color);
		x += g->advance;
	}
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
	[DHCP_FAILED] = L"Не удалось обновить адрес",
};
static enum status status;
static pid_t probe;
static double deadline;
static bool carrier;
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
	int result;

	carrier = number("/sys/class/net/eth0/carrier");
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
	if (status == RENEWING && glfwGetTime() >= deadline)
		status = DHCP_FAILED;
	if (probe > 0 && waitpid(probe, &result, WNOHANG) == probe) {
		probe = 0;
		if (status == CHECKING)
			status = WIFEXITED(result) ? WEXITSTATUS(result) : TCP_FAILED;
	}
}

struct button {
	int x, y, w, h, key;
	const wchar_t *label, *shortcut;
	const struct glyph *icon;
};

static const struct button buttons[] = {
	{ 64, 230, 226, 44, GLFW_KEY_F5, L"Проверить связь", L"F5", NULL },
	{ 556, 321, 212, 44, GLFW_KEY_F6, L"Обновить IP", L"F6", &refresh },
	{ 556, 509, 212, 48, GLFW_KEY_F10, L"Выключить", L"F10", &power },
};

static bool hovered(const struct button *b)
{
	return mouse_x >= b->x && mouse_x < b->x + b->w &&
	       mouse_y >= b->y && mouse_y < b->y + b->h;
}

static void activate(GLFWwindow *window, int key)
{
	if (key == GLFW_KEY_F10) {
		glfwSetWindowShouldClose(window, GLFW_TRUE);
		return;
	}
	if (!carrier || probe > 0 || status == RENEWING)
		return;
	if (key == GLFW_KEY_F6) {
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
	if (action == GLFW_PRESS)
		activate(window, key);
}

static void on_move(GLFWwindow *window, double x, double y)
{
	mouse_x = (int)x;
	mouse_y = (int)y;
}

static void on_click(GLFWwindow *window, int button, int action, int mods)
{
	if (button != GLFW_MOUSE_BUTTON_LEFT || action != GLFW_PRESS)
		return;
	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++)
		if (hovered(&buttons[i]))
			activate(window, buttons[i].key);
}

static void draw_button(const struct button *b)
{
	bool busy = probe > 0 || status == RENEWING;
	int x = b->x + 16, y = b->y + (b->h - 20) / 2;
	int key_x = b->x + b->w - 54;
	uint32_t ink, bg, key_bg;

	if (b->key == GLFW_KEY_F5) {
		ink = WHITE;
		bg = hovered(b) ? 0x497bfc : 0x3269f1;
		if (!lease || busy)
			bg = 0x405271;
		key_bg = blend(bg, WHITE, 45);
	} else if (b->key == GLFW_KEY_F6) {
		ink = !carrier || busy ? GRAY : BLUE;
		bg = hovered(b) && carrier && !busy ? 0xe3ebff : PAPER;
		key_bg = blend(bg, ink, 20);
	} else {
		ink = hovered(b) ? 0xbd3038 : INK;
		bg = hovered(b) ? 0xffe5e6 : 0xe6ebf4;
		key_bg = blend(bg, ink, 16);
	}
	box(b->x, b->y, b->w, b->h, 11, bg);
	if (b->icon) {
		paint(b->icon, x, y, ink);
		x += 30;
	}
	text(body, x, y, ink, L"%ls", b->label);
	box(key_x, y - 2, 40, 24, 6, key_bg);
	text(small, key_x + (b->key == GLFW_KEY_F10 ? 7 : 11), y + 1, ink, L"%ls", b->shortcut);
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

static void draw(void)
{
	static const wchar_t *const labels[] = {L"IPv4-адрес", L"Шлюз", L"DNS-сервер"};
	const wchar_t *headline = lease ? L"Сеть подключена" : L"Получение IP";
	const wchar_t *note = !lease && status == IDLE ? L"Ожидаем ответа DHCP..." : notes[status];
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

	if (!carrier) {
		headline = L"Нет подключения";
		note = L"Проверьте сетевой адаптер";
	}
	box(32, 82, 736, 220, 22, 0x142550);
	paint(&globe, 475, 92, 0x82b5ff);
	box(65, 111, 10, 10, 5, lease ? 0x51e6bd : 0xffb768);
	text(small, 85, 107, 0xb6ccf8, L"Ethernet   /   eth0   /   DHCP");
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
	transfer(32, &down, L"Принято", "/sys/class/net/eth0/statistics/rx_bytes");
	transfer(266, &up, L"Отправлено", "/sys/class/net/eth0/statistics/tx_bytes");
	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++)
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
	glfwSetKeyCallback(window, on_key);
	glfwSetCursorPosCallback(window, on_move);
	glfwSetMouseButtonCallback(window, on_click);
	while (!glfwWindowShouldClose(window)) {
		update_network();
		draw();
		memcpy(display, frame, sizeof(frame));
		glfwWaitEventsTimeout(status == CHECKING || status == RENEWING ? 0.1 : 1.0);
	}
	glfwTerminate();
	execl("/bin/poweroff", "poweroff", (char *)NULL);
	perror("poweroff");
	return 1;
}
