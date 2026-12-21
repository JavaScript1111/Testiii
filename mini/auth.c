// SPDX-License-Identifier: GPL-2.0-only
/* The live desktop has one local operator. Only the panel sees password
 * keystrokes. Keep a salted verifier in RAM, not a login in passwd.
 */
#define _GNU_SOURCE
#include "auth.h"
#include "draw.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define HASH_PREFIX "$2b$10$"
#define HASH_LENGTH 60

static const struct rect cancel = { 150, 424, 162, 51 }, accept = { 374, 424, 276, 51 };
static enum { HIDDEN, CREATE, CONFIRM, UNLOCK, CHECKING } stage;
static char typed[65], first[65], verifier[HASH_LENGTH + 1];
static size_t excess;
static bool over_limit;
static enum message error;
static pid_t worker;
static int result = -1;
static double retry_at;

static const char digits[] = "./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";

/* The initramfs stays mounted when init re-execs itself. Pass the role
 * and salted verifier through a one-shot file in /run/start (0700 root).
 * Never save typed characters or a reusable password.
 */
#define HANDOFF "/run/start/login"

struct login {
	char hash[HASH_LENGTH + 1];
	unsigned char root;
};

static struct login *retained;
static bool invalid;

/* mini/run reserves exactly one private, anonymous page outside the RAM
 * that firmware resets. Do not probe or write other devices, disks or EFI
 * variables. Match the launcher-assigned slot, ACPI tag and ivshmem ID.
 */
#define SLOT "/sys/bus/pci/devices/0000:00:1c.0/"

static bool matches(const char *path, const char *expected)
{
	char buf[32];
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return false;
	n = read(fd, buf, sizeof(buf));
	close(fd);
	return n == (ssize_t)strlen(expected) && !memcmp(buf, expected, n);
}

static struct login *vm_page(void)
{
	struct stat st;
	void *page = MAP_FAILED;
	int fd;

	if (!matches(SLOT "acpi_index", "12777\n") || !matches(SLOT "vendor", "0x1af4\n") ||
	    !matches(SLOT "device", "0x1110\n") || !matches(SLOT "class", "0x050000\n"))
		return NULL;
	fd = open(SLOT "resource2", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return NULL;
	if (!fstat(fd, &st) && st.st_size == 4096 && !st.st_uid && !(st.st_mode & 077))
		page = mmap(NULL, st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	/* As with the verifier, exec discards this mapping before either
	 * the terminal or the file worker runs under its new identity.
	 */
	return page == MAP_FAILED ? NULL : page;
}

static bool restore(struct login *record)
{
	struct stat st;
	bool ok;
	int fd;

	retained = vm_page();
	if (retained) {
		*record = *retained;
		return true;
	}
	fd = open(HANDOFF, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		return errno == ENOENT;
	ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid && !(st.st_mode & 077) &&
	     st.st_nlink == 1 && st.st_size == sizeof(*record) && !unlink(HANDOFF) &&
	     read(fd, record, sizeof(*record)) == sizeof(*record);
	close(fd);
	return ok;
}

static bool valid_hash(const char *hash)
{
	const size_t n = sizeof(HASH_PREFIX) - 1;

	return strnlen(hash, HASH_LENGTH + 1) == HASH_LENGTH && !memcmp(hash, HASH_PREFIX, n) &&
	       strspn(hash + n, digits) == HASH_LENGTH - n;
}

bool auth_resume(void)
{
	static const struct login empty;
	struct login record = { 0 };

	/* Only a fresh, zeroed record permits first-time password creation.
	 * A corrupt handoff must never silently grant root or reset the login.
	 */
	if (restore(&record)) {
		if (!memcmp(&record, &empty, sizeof(empty)))
			return false;
		if (record.root <= 1 && valid_hash(record.hash)) {
			memcpy(verifier, record.hash, sizeof(verifier));
			return record.root;
		}
	}
	invalid = true;
	return false;
}

bool auth_retained(void)
{
	return retained != NULL;
}

bool auth_save(bool root)
{
	struct login record = { .root = root };
	int fd, error;
	ssize_t n;

	if (invalid || (root && !verifier[0])) {
		errno = EINVAL;
		return false;
	}
	if (!verifier[0])
		return true;
	memcpy(record.hash, verifier, sizeof(verifier));
	if (retained) {
		*retained = record;
		return true;
	}
	fd = open(HANDOFF, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	n = write(fd, &record, sizeof(record));
	error = n == sizeof(record) ? 0 : n < 0 ? errno : EIO;
	if (close(fd) && !error)
		error = errno;
	if (!error)
		return true;
	unlink(HANDOFF);
	errno = error;
	return false;
}

bool auth_visible(void)
{
	return stage != HIDDEN;
}

void auth_open(void)
{
	if (!auth_visible()) {
		stage = verifier[0] || invalid ? UNLOCK : CREATE;
		if (invalid)
			error = UI_BAD_LOGIN;
	}
}

static void clear_input(void)
{
	explicit_bzero(typed, sizeof(typed));
	explicit_bzero(first, sizeof(first));
	excess = 0;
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
	unsigned char random[22];

	if (getrandom(random, sizeof(random), 0) != sizeof(random))
		return false;
	memcpy(salt, HASH_PREFIX, 7);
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
	if (!hash || !valid_hash(hash))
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
	} else if (verifier[0] && (!equal(hash, verifier, HASH_LENGTH) || over_limit)) {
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
	if (invalid)
		return;
	if (glfwGetTime() < retry_at) {
		error = UI_TRY_LATER;
		return;
	}
	/* Password policy is for enrolment only. Every unlock attempt goes
	 * through bcrypt and the same failure path, even an empty one.
	 */
	if (stage == CREATE) {
		if (excess || strlen(typed) < 8 || !typed[strspn(typed, " ")]) {
			error = UI_PASSWORD_RULES;
			return;
		}
		memcpy(first, typed, sizeof(first));
		explicit_bzero(typed, sizeof(typed));
		stage = CONFIRM;
		error = UI_NONE;
		return;
	}
	if (stage == CONFIRM && (excess || !equal(typed, first, sizeof(first)))) {
		clear_input();
		stage = CREATE;
		error = UI_MISMATCH;
		return;
	}
	/* Never grant access on a truncated but otherwise correct prefix. */
	over_limit = excess != 0;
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

	if (invalid || !auth_visible() || stage == CHECKING || ch < 32 || ch > 126)
		return;
	error = UI_NONE;
	if (n == sizeof(typed) - 1) {
		excess++;
		if (stage == CREATE)
			error = UI_PASSWORD_RULES;
	} else {
		typed[n] = ch;
	}
}

void auth_key(int key)
{
	if (!auth_visible())
		return;
	if (key == GLFW_KEY_ESCAPE) {
		auth_cancel();
	} else if (stage != CHECKING) {
		if (key == GLFW_KEY_BACKSPACE && typed[0]) {
			if (excess)
				excess--;
			else
				typed[strlen(typed) - 1] = 0;
			error = UI_NONE;
		} else if (key == GLFW_KEY_ENTER) {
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
	enum message hint = verifier[0] ? UI_UNLOCK_HINT : UI_KEY_HINT;
	int x = 169;

	if (stage == CREATE)
		prompt = tr(UI_SET_PASSWORD);
	else if (stage == CONFIRM)
		prompt = tr(UI_CONFIRM_PASSWORD);
	else if (busy)
		prompt = tr(UI_CHECK_PASSWORD);
	if (full) {
		border(RECT(118, 92, 564, 416), 22, 1, EDGE, CARD);
		box(RECT(150, 122, 50, 50), 13, HIGHLIGHT);
		icon(LOCK, 175, 147, BLUE);
		text(TITLE, 217, 146, INK, tr(UI_ROOT_TITLE));
		text(BODY, 150, 209, INK, tr(UI_SWITCH_INFO));
		text(SMALL, 150, 239, GRAY, tr(UI_SWITCH_INFO_2));
	} else {
		box(form, 0, CARD);
	}
	text(BOLD, 150, 292, INK, prompt);
	border(RECT(150, 315, 500, 55), 11, 2, error ? RED : BLUE, PAPER);
	for (size_t i = 0; typed[i]; i++, x += 7)
		box(RECT(x, 340, 5, 5), 2, INK);
	if (!busy)
		box(RECT(x, 330, 2, 25), 0, BLUE);
	text(DETAIL, 151, 392, error ? RED : GRAY, tr(error ? error : hint));
	button_label(cancel, 11, NORMAL_BUTTON, SMALL, tr(UI_CANCEL));
	button_label(accept, 11, busy ? DISABLED_BUTTON : NORMAL_BUTTON, SMALL,
		     busy ? prompt : tr(stage == CREATE ? UI_NEXT : UI_ENABLE));
	present(full ? RECT(0, 0, WIDTH, HEIGHT) : form);
}
