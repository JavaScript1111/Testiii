// SPDX-License-Identifier: GPL-2.0-only
/* The live desktop has one local operator. Only the panel sees password
 * keystrokes. Keep a salted verifier for this boot, not a login in passwd.
 */
#define _GNU_SOURCE
#include "auth.h"
#include "draw.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define HASH_LENGTH 60

static const struct rect cancel = { 150, 424, 162, 51 }, accept = { 374, 424, 276, 51 };
static enum { HIDDEN, CREATE, CONFIRM, UNLOCK, CHECKING } stage;
static char typed[65], first[65], verifier[HASH_LENGTH + 1];
static enum message error;
static pid_t worker;
static int result = -1;
static double retry_at;

bool auth_visible(void)
{
	return stage != HIDDEN;
}

void auth_open(void)
{
	if (!auth_visible())
		stage = verifier[0] ? UNLOCK : CREATE;
}

static void clear_input(void)
{
	explicit_bzero(typed, sizeof(typed));
	explicit_bzero(first, sizeof(first));
	error = UI_NONE;
}

static void stop_worker(void)
{
	if (worker > 0) {
		close(result);
		kill(worker, SIGKILL);
		while (waitpid(worker, NULL, 0) < 0 && errno == EINTR)
			;
	}
	worker = 0;
	result = -1;
}

void auth_cancel(void)
{
	stop_worker();
	clear_input();
	stage = HIDDEN;
}

static bool equal(const char *a, const char *b, size_t n)
{
	unsigned char difference = 0;

	for (size_t i = 0; i < n; i++)
		difference |= a[i] ^ b[i];
	return !difference;
}

/* Use musl's bcrypt. 21 random base64 digits and the high two bits of the
 * last digit encode a 128-bit salt. The input limit is below bcrypt's 72.
 */
static bool new_salt(char salt[30])
{
	static const char digits[] =
		"./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
	unsigned char random[22];

	if (getrandom(random, sizeof(random), 0) != sizeof(random))
		return false;
	memcpy(salt, "$2b$10$", 7);
	random[21] &= 0x30;
	for (size_t i = 0; i < sizeof(random); i++)
		salt[7 + i] = digits[random[i] & 63];
	salt[29] = 0;
	return true;
}

/* Hash away from the event loop, especially on software-emulated CPUs.
 * No arguments, environment, files or shell-visible fds carry the secret.
 */
static void calculate(int fd)
{
	char salt[30], *hash;
	ssize_t n;

	if (dup2(fd, STDOUT_FILENO) < 0 || syscall(SYS_close_range, 2, ~0U, 0))
		_exit(1);
	close(STDIN_FILENO);
	if (!verifier[0] && !new_salt(salt))
		_exit(1);
	/* Each worker calls crypt() once, so musl's static result is private.
	 * Use its unistd.h declaration, not the build host's libcrypt headers.
	 */
	hash = crypt(typed, verifier[0] ? verifier : salt);
	clear_input();
	if (!hash || strlen(hash) != HASH_LENGTH || strncmp(hash, "$2b$10$", 7))
		_exit(1);
	n = write(STDOUT_FILENO, hash, HASH_LENGTH);
	explicit_bzero(hash, HASH_LENGTH);
	_exit(n != HASH_LENGTH);
}

static bool start_worker(void)
{
	int pair[2];

	if (pipe2(pair, O_CLOEXEC | O_NONBLOCK))
		return false;
	worker = fork();
	if (!worker)
		calculate(pair[1]);
	close(pair[1]);
	if (worker < 0) {
		close(pair[0]);
		worker = 0;
		return false;
	}
	result = pair[0];
	return true;
}

int auth_fd(void)
{
	return result;
}

bool auth_update(bool *granted)
{
	char hash[HASH_LENGTH + 1] = { 0 };
	ssize_t n;

	*granted = false;
	if (result < 0)
		return false;
	n = read(result, hash, sizeof(hash));
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return false;
	stop_worker();
	stage = verifier[0] ? UNLOCK : CREATE;
	if (n != HASH_LENGTH) {
		error = UI_AUTH_FAILED;
	} else if (verifier[0] && !equal(hash, verifier, HASH_LENGTH)) {
		retry_at = glfwGetTime() + 2;
		error = UI_WRONG_PASSWORD;
	} else {
		if (!verifier[0])
			memcpy(verifier, hash, sizeof(hash));
		stage = HIDDEN;
		*granted = true;
	}
	explicit_bzero(hash, sizeof(hash));
	return true;
}

static void submit(void)
{
	if (glfwGetTime() < retry_at) {
		error = UI_TRY_LATER;
		return;
	}
	if (strlen(typed) < 8 || !typed[strspn(typed, " ")]) {
		error = UI_TOO_SHORT;
		return;
	}
	if (stage == CREATE) {
		memcpy(first, typed, sizeof(first));
		explicit_bzero(typed, sizeof(typed));
		stage = CONFIRM;
		error = UI_NONE;
		return;
	}
	if (stage == CONFIRM && !equal(typed, first, sizeof(first))) {
		clear_input();
		stage = CREATE;
		error = UI_MISMATCH;
		return;
	}
	stage = start_worker() ? CHECKING : HIDDEN;
	clear_input();
	if (stage == HIDDEN) {
		auth_open();
		error = UI_AUTH_FAILED;
	}
}

void auth_char(wchar_t ch)
{
	size_t n = strlen(typed);

	if (!auth_visible() || stage == CHECKING || ch < 32 || ch > 126)
		return;
	if (n == sizeof(typed) - 1) {
		error = UI_TOO_MANY;
		return;
	}
	typed[n] = ch;
	error = UI_NONE;
}

void auth_key(int key)
{
	if (!auth_visible())
		return;
	if (key == GLFW_KEY_ESCAPE) {
		auth_cancel();
	} else if (stage != CHECKING) {
		if (key == GLFW_KEY_BACKSPACE && typed[0]) {
			typed[strlen(typed) - 1] = 0;
			error = UI_NONE;
		} else if (key == GLFW_KEY_ENTER && error != UI_TOO_MANY) {
			submit();
		}
	}
}

void auth_click(int x, int y)
{
	if (contains(cancel, x, y))
		auth_cancel();
	else if (contains(accept, x, y))
		auth_key(GLFW_KEY_ENTER);
}

void auth_draw(bool full)
{
	struct rect form = RECT(144, 270, 512, 212);
	bool busy = stage == CHECKING;
	const wchar_t *prompt = tr(UI_UNLOCK);
	int x = 169;

	if (stage == CREATE)
		prompt = tr(UI_SET_PASSWORD);
	else if (stage == CONFIRM)
		prompt = tr(UI_CONFIRM_PASSWORD);
	else if (busy)
		prompt = tr(UI_CHECK_PASSWORD);
	if (full) {
		box(RECT(118, 92, 564, 416), 22, WHITE);
		box(RECT(150, 122, 50, 50), 13, 0xe3efff);
		icon(LOCK, 175, 147, BLUE);
		text(TITLE, 217, 146, INK, tr(UI_ROOT_TITLE));
		text(BODY, 150, 209, INK, tr(UI_SWITCH_INFO));
		text(SMALL, 150, 239, GRAY, tr(UI_SWITCH_INFO_2));
	} else {
		box(form, 0, WHITE);
	}
	text(BOLD, 150, 292, INK, prompt);
	border(RECT(150, 315, 500, 55), 11, 2, error ? RED : BLUE, WHITE);
	for (size_t i = 0; typed[i]; i++, x += 7)
		box(RECT(x, 340, 5, 5), 2, INK);
	if (!busy)
		box(RECT(x, 330, 2, 25), 0, BLUE);
	text(DETAIL, 151, 392, error ? RED : GRAY, tr(error ? error : UI_KEY_HINT));
	box(cancel, 11, PAPER);
	center(SMALL, cancel, INK, tr(UI_CANCEL));
	box(accept, 11, busy ? GRAY : BLUE);
	center(SMALL, accept, WHITE, busy ? prompt : tr(stage == CREATE ? UI_NEXT : UI_ENABLE));
	present(full ? RECT(0, 0, WIDTH, HEIGHT) : form);
}
