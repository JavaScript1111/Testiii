// SPDX-License-Identifier: GPL-2.0-only
/* Desktop browser. All directory operations go to a separate per-session process. */
#include "apps.h"
#include "fileops.h"
#include "session.h"
#include "desktop.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#define HOME "/home/guest"
#define ADMIN "/root"
#define ROWS 6
#define LINES 14
#define HIGHLIGHT 0xe3efff

static const struct {
	enum message label;
	const char *path[2];
	enum artwork image;
} places[] = {
	{ UI_HOME, { HOME, ADMIN }, ART_FILES },
	{ UI_DOCUMENTS, { HOME "/Documents", ADMIN "/Documents" }, ART_DOCUMENT },
	{ UI_DOWNLOADS, { HOME "/Downloads", ADMIN "/Downloads" }, ART_FILES },
	{ UI_ICONS, { ICON_DIR }, ART_APPEARANCE },
	{ UI_SYSTEM, { "/etc" }, ART_DOCUMENT },
	{ UI_ROOT_DIR, { "/" }, ART_COMPUTER },
};
static const struct {
	struct rect r;
	enum message label;
	int key;
} actions[] = {
	{ { 16, 358, 109, 38 }, UI_ADD_FOLDER, GLFW_KEY_N },
	{ { 132, 358, 100, 38 }, UI_ADD_FILE, GLFW_KEY_INSERT },
	{ { 239, 358, 164, 38 }, UI_RENAME, GLFW_KEY_F4 },
	{ { 410, 358, 105, 38 }, UI_DELETE, GLFW_KEY_DELETE },
	{ { 522, 358, 118, 38 }, UI_OPEN_FILE, GLFW_KEY_ENTER },
};
static const struct {
	struct rect r;
	enum icon image;
	int key;
} tools[] = {
	{ { 442, 10, 44, 42 }, DUPLICATE, GLFW_KEY_C },
	{ { 494, 10, 44, 42 }, CUT, GLFW_KEY_X },
	{ { 546, 10, 44, 42 }, PASTE, GLFW_KEY_V },
};
static const struct rect up = { 14, 10, 44, 42 }, reload = { 598, 10, 44, 42 };
static const struct rect cancel = { 132, 260, 160, 46 }, confirm = { 343, 260, 181, 46 };

static struct session helper = SESSION_INIT;
static struct file_request request;
static struct {
	enum file_action action;
	char path[sizeof(request.path)], name[sizeof(request.source)];
} clipboard;
static struct file_reply folder;
static char path[sizeof(request.path)];
static enum file_action view;
static int first, selected;
static bool pending, replace;
static const wchar_t *error;
static wchar_t detail[96];
static unsigned int removed;
static wchar_t lines[256][60];
static int count, offset, picture;
static bool clipped;

static const char *place_path(size_t i)
{
	if (desktop_root() && places[i].path[1])
		return places[i].path[1];
	return places[i].path[0];
}

static const wchar_t *message(int err)
{
	switch (err) {
	case EFBIG: return tr(UI_TOO_BIG);
	case ENOEXEC: return tr(UI_NOT_TEXT);
	case ENOTSUP: return tr(UI_BAD_PNG);
	case EXDEV:
	case ELOOP: return tr(UI_NO_LINKS);
	case EINVAL: return tr(UI_INVALID_NAME);
	default:
		describe_failure(detail, ARRAY_SIZE(detail), err, 0);
		return detail;
	}
}

static struct entry *current(void)
{
	return folder.count ? &folder.entries[selected] : NULL;
}

static void select_item(int index)
{
	selected = index;
	if (selected >= folder.count)
		selected = folder.count - 1;
	if (selected < 0)
		selected = 0;
	if (first > selected)
		first = selected;
	if (first + ROWS <= selected)
		first = selected - ROWS + 1;
	if (first && first + ROWS > folder.count)
		first = folder.count > ROWS ? folder.count - ROWS : 0;
	error = NULL;
}

static void worker_failed(int err)
{
	int status = session_stop(&helper);

	pending = false;
	view = LIST;
	first = selected = 0;
	folder = (struct file_reply){ 0 };
	describe_failure(detail, ARRAY_SIZE(detail), err, status);
	error = NULL;
}

static void send_request(void)
{
	ssize_t n;

	error = NULL;
	if (helper.fd < 0 && !session_start(&helper, NULL, desktop_root())) {
		worker_failed(errno);
		return;
	}
	n = send(helper.fd, &request, sizeof(request), MSG_NOSIGNAL);
	pending = n == sizeof(request);
	if (!pending)
		worker_failed(n < 0 ? errno : 0);
}

static void navigate(const char *to, const char *highlight)
{
	request = (struct file_request){ .action = LIST };
	if (strlen(to) >= sizeof(request.path)) {
		error = message(ENAMETOOLONG);
		return;
	}
	snprintf(request.path, sizeof(request.path), "%s", to);
	if (highlight)
		snprintf(request.name, sizeof(request.name), "%s", highlight);
	send_request();
}

static void parent_dir(void)
{
	char parent[sizeof(path)], *slash;

	memcpy(parent, path, sizeof(parent));
	slash = strrchr(parent, '/');
	if (slash && slash[1]) {
		*slash = 0;
		navigate(*parent ? parent : "/", slash + 1);
	}
}

void files_open(void)
{
	if (!path[0])
		snprintf(path, sizeof(path), "%s", place_path(0));
	if (view == LIST && !pending)
		navigate(path, current() ? current()->name : NULL);
}

void files_close(void)
{
	session_stop(&helper);
	pending = false;
	view = LIST;
	first = selected = count = offset = 0;
	picture = -1;
	clipped = replace = false;
	error = NULL;
	explicit_bzero(path, sizeof(path));
	explicit_bzero(&request, sizeof(request));
	explicit_bzero(&clipboard, sizeof(clipboard));
	explicit_bzero(&folder, sizeof(folder));
	explicit_bzero(lines, sizeof(lines));
}

int files_fd(void)
{
	return helper.fd;
}

static bool decode(const struct file_reply *reply)
{
	const char *p = reply->content;
	size_t left = strlen(p), column = 0;
	mbstate_t state = { 0 };

	clipped = reply->truncated;
	count = 1;
	memset(lines, 0, sizeof(lines));
	while (left) {
		wchar_t ch;
		size_t n = mbrtowc(&ch, p, left, &state);

		if (n == (size_t)-2 && clipped)
			break;
		if (n > left || !n)
			return false;
		p += n;
		left -= n;
		if (ch == '\r')
			continue;
		if (ch == '\n' || column == ARRAY_SIZE(lines[0])) {
			if (count == (int)ARRAY_SIZE(lines)) {
				clipped = true;
				break;
			}
			count++;
			column = 0;
			if (ch == '\n')
				continue;
		}
		if (ch == '\t')
			column += 4 - column % 4;
		else
			lines[count - 1][column++] = ch;
	}
	return true;
}

bool files_read(void)
{
	struct file_reply reply;
	ssize_t n;

	if (helper.fd < 0)
		return false;
	n = recv(helper.fd, &reply, sizeof(reply), 0);
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return false;
	if (!pending || n != sizeof(reply) || reply.count < 0 || reply.count > MAX_ENTRIES ||
	    reply.png_bytes > MAX_PNG) {
		worker_failed(n < 0 ? errno : 0);
		return true;
	}
	pending = false;
	if (reply.error) {
		if (request.action == LIST && !strcmp(request.path, path)) {
			first = selected = 0;
			folder = (struct file_reply){ 0 };
		}
		removed += reply.removed;
		error = message(reply.error);
	} else if (request.action == PREVIEW) {
		picture = -1;
		if (reply.png_bytes) {
			picture = match_png(reply.png, reply.png_bytes);
			if (picture < 0)
				error = tr(UI_BAD_PNG);
		} else {
			reply.content[sizeof(reply.content) - 1] = 0;
			if (!decode(&reply))
				error = tr(UI_NOT_TEXT);
		}
		if (!error) {
			view = PREVIEW;
			offset = 0;
		}
	} else {
		if (strcmp(path, request.path)) {
			memcpy(path, request.path, sizeof(path));
			first = selected = 0;
		}
		folder = reply;
		if (request.action == MOVE)
			clipboard.action = LIST;
		view = LIST;
		for (int i = 0; i < folder.count; i++) {
			char *name = folder.entries[i].name;

			name[sizeof(folder.entries[i].name) - 1] = 0;
			if (!strcmp(name, request.name))
				selected = i;
		}
		select_item(selected);
	}
	return true;
}

static void open_item(const struct entry *item)
{
	char to[sizeof(path) + sizeof(item->name) + 1];

	if (item->type == FOLDER) {
		snprintf(to, sizeof(to), "%s%s%s", path, strcmp(path, "/") ? "/" : "", item->name);
		navigate(to, NULL);
	} else if (item->type == REGULAR) {
		request.action = PREVIEW;
		memcpy(request.source, item->name, sizeof(request.source));
		memcpy(request.path, path, sizeof(path));
		send_request();
	} else {
		error = message(ELOOP);
	}
}

static void dialog(enum file_action action)
{
	view = action;
	removed = 0;
	error = NULL;
	request = (struct file_request){ .action = action };
	memcpy(request.path, path, sizeof(path));
	if (action == COPY || action == MOVE) {
		memcpy(request.from, clipboard.path, sizeof(request.from));
		memcpy(request.source, clipboard.name, sizeof(request.source));
	} else if (current()) {
		request.inode = current()->inode;
		memcpy(request.source, current()->name, sizeof(request.source));
	}
	replace = action == RENAME || action == COPY || action == MOVE;
	if (replace)
		memcpy(request.name, request.source, sizeof(request.name));
}

static bool editing(void)
{
	return view == RENAME || view == NEW_FILE || view == NEW_DIR ||
	       view == COPY || view == MOVE;
}

static void remember(const struct entry *item, int key)
{
	if (key == GLFW_KEY_C && item->type != REGULAR) {
		error = tr(UI_COPY_FILE_ONLY);
		return;
	}
	error = NULL;
	clipboard.action = key == GLFW_KEY_C ? COPY : MOVE;
	memcpy(clipboard.path, path, sizeof(clipboard.path));
	memcpy(clipboard.name, item->name, sizeof(clipboard.name));
}

void files_char(wchar_t ch)
{
	char bytes[MB_LEN_MAX];
	mbstate_t state = { 0 };
	size_t n, len;

	if (pending || !editing() || ch < 32)
		return;
	if (ch == '/') {
		error = tr(UI_SLASH);
		return;
	}
	n = wcrtomb(bytes, ch, &state);
	len = replace ? 0 : strlen(request.name);
	if (n >= sizeof(request.name) - len) {
		error = message(ENAMETOOLONG);
		return;
	}
	memcpy(request.name + len, bytes, n);
	request.name[len + n] = 0;
	error = NULL;
	replace = false;
}

void files_scroll(int steps)
{
	if (pending)
		return;
	if (view == LIST) {
		select_item(selected - steps);
	} else if (view == PREVIEW && picture < 0) {
		offset -= steps;
		if (offset > count - LINES)
			offset = count - LINES;
		if (offset < 0)
			offset = 0;
	}
}

/* Escape returns from the preview or cancels a dialog before closing Files. */
bool files_key(int key)
{
	struct entry *item = current();

	if (pending)
		return true;
	if (helper.fd < 0 && key != GLFW_KEY_F5 && key != GLFW_KEY_ESCAPE)
		return true;
	if (key == GLFW_KEY_ESCAPE || (view == PREVIEW && key == GLFW_KEY_BACKSPACE)) {
		if (view == LIST)
			return false;
		view = LIST;
		error = NULL;
	} else if (view != LIST && view != PREVIEW) {
		if (key == GLFW_KEY_ENTER) {
			if (editing() && !request.name[0])
				error = tr(UI_NEED_NAME);
			else
				send_request();
		} else if (editing() && key == GLFW_KEY_BACKSPACE) {
			size_t n = strlen(request.name);

			while (n && (request.name[--n] & 0xc0) == 0x80)
				;
			request.name[n] = 0;
			replace = false;
			error = NULL;
		}
	} else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
		files_scroll(key == GLFW_KEY_UP ? 1 : -1);
	} else if (key == GLFW_KEY_PAGE_UP || key == GLFW_KEY_PAGE_DOWN) {
		int page = view == LIST ? ROWS : LINES;

		files_scroll(key == GLFW_KEY_PAGE_UP ? page : -page);
	} else if (key == GLFW_KEY_HOME || key == GLFW_KEY_END) {
		files_scroll(key == GLFW_KEY_HOME ? 1000 : -1000);
	} else if (view == LIST) {
		if (key == GLFW_KEY_BACKSPACE)
			parent_dir();
		else if (key == GLFW_KEY_F5)
			files_open();
		else if (key == GLFW_KEY_N)
			dialog(NEW_DIR);
		else if (key == GLFW_KEY_INSERT)
			dialog(NEW_FILE);
		else if (item && (key == GLFW_KEY_C || key == GLFW_KEY_X))
			remember(item, key);
		else if (key == GLFW_KEY_V && clipboard.action != LIST)
			dialog(clipboard.action);
		else if (item && key == GLFW_KEY_ENTER)
			open_item(item);
		else if (item && key == GLFW_KEY_F4)
			dialog(RENAME);
		else if (item && key == GLFW_KEY_DELETE)
			dialog(item->type == FOLDER ? REMOVE_DIR : UNLINK);
	}
	return true;
}

static struct rect place(int i)
{
	return RECT(14, 66 + 43 * i, 158, 41);
}

static struct rect row(int i)
{
	return RECT(182, 87 + 39 * i, 456, 39);
}

void files_click(int x, int y)
{
	if (pending)
		return;
	if (helper.fd < 0 && !contains(reload, x, y))
		return;
	if (contains(up, x, y)) {
		files_key(view == LIST ? GLFW_KEY_BACKSPACE : GLFW_KEY_ESCAPE);
	} else if (view == LIST) {
		if (contains(reload, x, y)) {
			files_open();
			return;
		}
		for (size_t i = 0; i < ARRAY_SIZE(tools); i++) {
			if (contains(tools[i].r, x, y)) {
				files_key(tools[i].key);
				return;
			}
		}
		for (size_t i = 0; i < ARRAY_SIZE(places); i++) {
			if (contains(place(i), x, y)) {
				navigate(place_path(i), NULL);
				return;
			}
		}
		for (size_t i = 0; i < ARRAY_SIZE(actions); i++) {
			if (contains(actions[i].r, x, y)) {
				files_key(actions[i].key);
				return;
			}
		}
		for (int i = 0; i < ROWS && i + first < folder.count; i++) {
			if (contains(row(i), x, y)) {
				bool open = selected == first + i || x >= 598;

				select_item(first + i);
				if (open)
					open_item(current());
				return;
			}
		}
	} else if (view != PREVIEW) {
		if (contains(cancel, x, y))
			files_key(GLFW_KEY_ESCAPE);
		else if (contains(confirm, x, y))
			files_key(GLFW_KEY_ENTER);
	}
}

static struct rect at(struct rect area, struct rect r)
{
	r.x += area.x;
	r.y += area.y;
	return r;
}

static void draw_item(struct rect area, int i)
{
	struct rect r = at(area, row(i));
	const struct entry *item = &folder.entries[first + i];
	int cy = r.y + 19;
	int thumb = item->type == REGULAR && !strcmp(path, ICON_DIR) ? icon_file(item->name) : -1;
	enum artwork art = item->type == FOLDER ? ART_FILES : ART_DOCUMENT;

	if (first + i == selected)
		box(r, 8, HIGHLIGHT);
	if (thumb >= 0)
		art = thumb;
	artwork(art, r.x + 21, cy, SMALL_ICON);
	value(SMALL, r.x + 45, cy, 278, INK, item->name, false);
	if (item->type == REGULAR) {
		static const enum message units[] = { UI_BYTE, UI_KIB, UI_MIB, UI_GIB };
		long long size = item->bytes;
		size_t unit = 0;

		while (size >= 1024 && unit + 1 < ARRAY_SIZE(units)) {
			size /= 1024;
			unit++;
		}
		text(DETAIL, r.x + 332, cy, GRAY, L"%lld %ls", size, tr(units[unit]));
	} else {
		text(DETAIL, r.x + 332, cy, GRAY,
		     item->type == FOLDER ? tr(UI_FOLDER) : tr(UI_LINK));
	}
	icon(FORWARD, r.x + 436, cy, BLUE);
}

static void draw_list(struct rect area)
{
	int x = area.x, y = area.y;

	for (size_t i = 0; i < ARRAY_SIZE(tools); i++) {
		bool paste = tools[i].key == GLFW_KEY_V;
		bool enabled = helper.fd >= 0 && (paste ? clipboard.action != LIST : folder.count);
		struct rect r = at(area, tools[i].r);

		box(r, 9, paste && enabled ? HIGHLIGHT : PAPER);
		icon(tools[i].image, r.x + 22, r.y + 21, enabled ? BLUE : 0x777777);
	}
	box(at(area, reload), 9, PAPER);
	icon(REFRESH, x + 620, y + 31, BLUE);
	box(at(area, RECT(14, 65, 158, 258)), 9, PAPER);
	for (size_t i = 0; i < ARRAY_SIZE(places); i++) {
		struct rect r = at(area, place(i));
		bool here = !strcmp(place_path(i), path);

		if (here)
			box(r, 8, HIGHLIGHT);
		artwork(places[i].image, r.x + 21, r.y + 20, SMALL_ICON);
		text(DETAIL, r.x + 44, r.y + 20, here ? BLUE : INK, L"%ls", tr(places[i].label));
	}
	text(DETAIL, x + 227, y + 72, GRAY, tr(UI_NAME));
	text(DETAIL, x + 514, y + 72, GRAY, tr(UI_SIZE));
	for (int i = 0; i < ROWS && first + i < folder.count; i++)
		draw_item(area, i);
	if (helper.fd < 0) {
		center(BOLD, at(area, RECT(182, 135, 450, 36)), RED, tr(UI_FILES_FAILED));
		center(SMALL, at(area, RECT(182, 175, 450, 32)), INK, L"" FILES_PATH);
		center(DETAIL, at(area, RECT(182, 210, 450, 32)), INK, detail);
	} else if (!folder.count && !error && !pending) {
		center(BODY, at(area, RECT(182, 140, 450, 100)), GRAY, tr(UI_EMPTY));
	}
	if (folder.count > ROWS) {
		int top = 87 + first * 234 / folder.count;

		box(RECT(x + 643, y + top, 4, ROWS * 234 / folder.count), 2, BLUE);
	}
	if (helper.fd < 0)
		text(DETAIL, x + 16, y + 339, GRAY, tr(UI_FILES_RETRY));
	else if (error)
		text(DETAIL, x + 16, y + 339, RED, L"%ls", error);
	else if (clipboard.action != LIST) {
		text(DETAIL, x + 16, y + 339, BLUE, L"%ls · Ctrl+V",
		     clipboard.action == COPY ? tr(UI_COPY) : tr(UI_MOVE));
		value(DETAIL, x + 177, y + 339, 450, GRAY, clipboard.name, false);
	} else if (folder.truncated)
		text(DETAIL, x + 16, y + 339, GRAY, tr(UI_FIRST_ITEMS), folder.count);
	else
		text(DETAIL, x + 16, y + 339, GRAY, tr(UI_ITEM_COUNT), folder.count);
	for (size_t i = 0; i < ARRAY_SIZE(actions); i++) {
		struct rect r = at(area, actions[i].r);
		bool active = helper.fd >= 0 && (i < 2 || folder.count);
		bool primary = actions[i].key == GLFW_KEY_ENTER && active;
		uint32_t fg = actions[i].key == GLFW_KEY_DELETE ? RED : INK;

		box(r, 9, primary ? BLUE : PAPER);
		center(DETAIL, r, primary ? WHITE : active ? fg : 0x767676, tr(actions[i].label));
	}
}

static void draw_preview(struct rect area)
{
	int x = area.x, y = area.y;

	box(at(area, RECT(14, 62, 628, 300)), 10, PAPER);
	if (picture >= 0) {
		artwork(picture, x + 328, y + 190, ORIGINAL_ICON);
		center(BODY, at(area, RECT(14, 298, 628, 35)), INK, L"PNG · 192 × 192 · RGBA");
	} else {
		for (int j = 0; j < LINES && j + offset < count; j++)
			for (size_t i = 0; i < ARRAY_SIZE(lines[0]); i++)
				cell(x + 24, y + 81 + 20 * j, i, lines[offset + j][i], INK, false);
		text(DETAIL, x + 180, y + 382, GRAY, tr(UI_LINE),
		     offset + 1, count, clipped ? tr(UI_TRUNCATED) : L"PgUp / PgDn");
	}
	text(DETAIL, x + 16, y + 382, BLACK, tr(UI_TO_FOLDER));
}

static void draw_dialog(struct rect area, bool russian)
{
	static const enum message titles[] = {
		[NEW_DIR] = UI_NEW_FOLDER, [NEW_FILE] = UI_NEW_FILE,
		[RENAME] = UI_RENAME, [UNLINK] = UI_DELETE_FILE,
		[COPY] = UI_CREATE_COPY, [MOVE] = UI_MOVE_ITEM,
		[REMOVE_DIR] = UI_DELETE_FOLDER
	};
	const wchar_t *label = view == RENAME ? tr(UI_SAVE) : tr(UI_CREATE);
	struct rect button = at(area, confirm);
	int x = area.x, y = area.y;

	if (view == COPY || view == MOVE)
		label = tr(UI_PASTE);
	box(at(area, RECT(56, 82, 544, 264)), 15, PAPER);
	text(BOLD, x + 82, y + 121, INK, L"%ls", tr(titles[view]));
	if (editing()) {
		text(DETAIL, x + 494, y + 121, GRAY, russian ? tr(UI_RU_KEYS) : L"EN  F8");
		border(at(area, RECT(82, 151, 492, 53)), 9, 2, BLUE, WHITE);
		value(BODY, x + 95, y + 177, 460, replace ? BLUE : INK, request.name, true);
	} else {
		value(BOLD, x + 82, y + (removed ? 160 : 177), 492, INK, request.source, false);
		if (removed)
			text(DETAIL, x + 82, y + 197, RED, tr(UI_REMOVED), removed);
	}
	if (error)
		text(DETAIL, x + 82, y + 229, RED, L"%ls", error);
	else if (!editing())
		text(DETAIL, x + 82, y + 229, RED,
		     tr(view == REMOVE_DIR ? UI_DELETE_TREE : UI_NO_UNDO));
	else if (replace)
		text(DETAIL, x + 82, y + 229, GRAY, tr(UI_REPLACE_HINT));
	box(at(area, cancel), 9, WHITE);
	center(SMALL, at(area, cancel), INK, tr(UI_CANCEL));
	box(button, 9, editing() ? BLUE : RED);
	if (!editing())
		label = tr(pending ? UI_DELETING : UI_DELETE);
	center(SMALL, button, WHITE, label);
}

void files_draw(struct rect area, bool russian)
{
	int x = area.x, y = area.y;

	box(RECT(x + 1, y + 1, FILES_W - 2, FILES_H - 14), 0, WHITE);
	box(RECT(x + 14, y + FILES_H - 14, FILES_W - 28, 13), 0, WHITE);
	box(at(area, up), 9, PAPER);
	icon(BACK, x + 36, y + 31, BLACK);
	box(at(area, RECT(66, 10, view == LIST ? 368 : 575, 42)), 9, PAPER);
	value(SMALL, x + 79, y + 31, view == LIST ? 342 : 548, INK,
	      view == PREVIEW ? current()->name : path, false);
	if (view == LIST)
		draw_list(area);
	else if (view == PREVIEW)
		draw_preview(area);
	else
		draw_dialog(area, russian);
}
