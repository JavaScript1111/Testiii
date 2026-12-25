// SPDX-License-Identifier: GPL-2.0-only
/* Desktop browser. All directory operations go to a separate per-session process. */
#include "apps.h"
#include "fileops.h"
#include "session.h"
#include "desktop.h"
#include "editor.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/statvfs.h>

#define HOME "/home/guest"
#define ADMIN "/root"
#define COLS 5
#define GRID_ROWS 3
#define PER_PAGE (COLS * GRID_ROWS)
#define LINES 14
#define MENU_TITLES 5
#define DROP_W 196

static const struct {
	enum message label;
	const char *path[2];
	enum artwork image;
} places[] = {
	{ UI_HOME, { HOME, ADMIN }, ART_FILES },
	{ UI_DOCUMENTS, { HOME "/Documents", ADMIN "/Documents" }, ART_DOCUMENT },
	{ UI_DOWNLOADS, { HOME "/Downloads", ADMIN "/Downloads" }, ART_FILES },
	{ UI_ICONS, { ICON_DIR }, ART_APPEARANCE },
	{ UI_ETC, { "/etc" }, ART_DOCUMENT },
	{ UI_ROOT_DIR, { "/" }, ART_COMPUTER },
};
/* Layout units relative to the Files area; the window may sit anywhere.
 * The list view is a menu bar, a flat toolbar, a places sidebar, a grid of
 * icons with captions and a status bar, like the reference desktop. Preview,
 * editor and dialog views keep the original chrome. */
static const struct rect menu_titles[MENU_TITLES] = {
	{ 8, 0, 54, 26 }, { 66, 0, 72, 26 }, { 142, 0, 50, 26 },
	{ 196, 0, 76, 26 }, { 276, 0, 84, 26 },
};
static const enum message menu_names[MENU_TITLES] = {
	UI_FILE_MENU, UI_EDIT_MENU, UI_VIEW_MENU, UI_GO_MENU, UI_HELP_MENU,
};
static const struct rect up = { 8, 30, 40, 34 }, reload = { 52, 30, 40, 34 },
		 home_btn = { 96, 30, 40, 34 }, address = { 142, 30, 374, 34 },
		 system_apps = { 520, 30, 56, 34 };
static const struct rect status_box = { 8, 374, 640, 28 };
/* Preview and dialog views keep the original chrome. */
static const struct rect up_p = { 14, 10, 44, 42 }, address_p = { 66, 10, 302, 42 },
		 edit = { 522, 10, 120, 42 };
static const struct rect cancel = { 132, 260, 160, 46 }, confirm = { 343, 260, 181, 46 };
static const struct { enum message label; int key; } file_actions[] = {
	{ UI_ADD_FOLDER, GLFW_KEY_N },
	{ UI_ADD_FILE, GLFW_KEY_INSERT },
	{ UI_ADD_APP, GLFW_KEY_P },
	{ UI_RENAME, GLFW_KEY_F4 },
	{ UI_DELETE, GLFW_KEY_DELETE },
	{ UI_OPEN_FILE, GLFW_KEY_ENTER },
};
static const struct { enum message label; int key; } edit_actions[] = {
	{ UI_COPY, GLFW_KEY_C },
	{ UI_CUT, GLFW_KEY_X },
	{ UI_PASTE, GLFW_KEY_V },
};
static struct session helper = SESSION_INIT;
static struct file_request request;
static struct {
	enum file_action action;
	uint64_t inode;
	char path[sizeof(request.path)], name[sizeof(request.source)];
} clipboard;
static struct file_reply folder;
static char path[sizeof(request.path)], reveal[sizeof(request.name)];
static enum file_action view;
static int first, selected;
static bool pending, replace, help_open;
static int menu = -1, menu_hot = -1, mouse_x = -1, mouse_y = -1;
static wchar_t space_text[96];
static char space_path[PATH_MAX];
static struct rect last_area;
static const wchar_t *error;
static wchar_t detail[96];
static unsigned int removed;
static wchar_t lines[256][60];
static int count, offset, picture, picture_w, picture_h;
static char wallpaper_file[64];
static bool clipped, can_edit, binary;
static enum pe_type pe;
static struct document document;
static int page_step;
static char link_to[PATH_MAX];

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
	case ENODEV: return tr(UI_SPECIAL_FILE);
	default:
		describe_failure(detail, ARRAY_SIZE(detail), err, 0);
		return detail;
	}
}

static struct entry *current(void)
{
	return folder.count ? &folder.entries[selected] : NULL;
}

/* True while this entry is the promoted desktop background. */
static bool applied(void)
{
	return wallpaper_file[0] && current() &&
	       !strcmp(wallpaper_file, current()->name);
}

static void select_item(int index)
{
	link_to[0] = 0;
	selected = index;
	if (selected >= folder.count)
		selected = folder.count - 1;
	if (selected < 0)
		selected = 0;
	if (first > selected)
		first = selected - selected % COLS;
	if (first + PER_PAGE <= selected)
		first = selected - selected % COLS - (GRID_ROWS - 1) * COLS;
	if (first && first + PER_PAGE > folder.count)
		first = folder.count > PER_PAGE ? folder.count - PER_PAGE : 0;
	if (first < 0)
		first = 0;
	error = NULL;
}

static void worker_failed(int err)
{
	int status = session_stop(&helper);

	pending = false;
	describe_failure(detail, ARRAY_SIZE(detail), err, status);
	if (editor_active()) {
		error = detail;
		return;
	}
	view = LIST;
	first = selected = 0;
	folder = (struct file_reply){ 0 };
	error = NULL;
}

static void send_request(void)
{
	ssize_t n, bytes;

	error = NULL;
	if (helper.fd < 0 && !session_start(&helper, NULL, desktop_root(), NULL)) {
		worker_failed(errno);
		return;
	}
	bytes = request_bytes(&request);
	n = send(helper.fd, &request, bytes, MSG_NOSIGNAL);
	pending = n == bytes;
	if (!pending)
		worker_failed(n < 0 ? errno : 0);
}

static void load_page(const char *to, const char *highlight, bool end, int step)
{
	page_step = step;
	init_request(&request, LIST);
	request.end = end;
	if (strlen(to) >= sizeof(request.path)) {
		error = message(ENAMETOOLONG);
		return;
	}
	snprintf(request.path, sizeof(request.path), "%s", to);
	if (highlight)
		snprintf(request.name, sizeof(request.name), "%s", highlight);
	send_request();
}

static void navigate(const char *to, const char *highlight)
{
	load_page(to, highlight, false, 0);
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

/* A second application can ask to reveal a guest import, not to execute
 * it. Do not replace an editor, a dialog or a running user program.
 */
bool files_reveal(const char *name)
{
	if (pending || editor_active() || (view != LIST && view != PREVIEW) || desktop_root())
		return false;
	snprintf(reveal, sizeof(reveal), "%s", name);
	desktop_request(FILES);
	return true;
}

void files_open(void)
{
	const struct app_reply *r = client_send(FILES, (struct app_event){ .kind = OPEN_WINDOW });

	if (!r || r->action != RELOAD) {
		client_close(FILES);
		return;
	}
	if (reveal[0] && !desktop_root()) {
		view = LOCATION;
		navigate(HOME "/Apps", reveal);
		reveal[0] = 0;
		return;
	}
	if (!path[0])
		snprintf(path, sizeof(path), "%s", place_path(0));
	if (view == LIST && !pending)
		navigate(path, current() ? current()->name : NULL);
}

bool files_may_close(void)
{
	if (!editor_dirty())
		return true;
	if (!pending)
		editor_key(GLFW_KEY_ESCAPE, 0);
	return false;
}

void files_close(void)
{
	editor_close();
	explicit_bzero(&document, sizeof(document));
	explicit_bzero(link_to, sizeof(link_to));
	session_stop(&helper);
	pending = false;
	view = LIST;
	first = selected = count = offset = 0;
	picture = -1;
	clipped = replace = false;
	error = NULL;
	explicit_bzero(path, sizeof(path));
	explicit_bzero(reveal, sizeof(reveal));
	explicit_bzero(&request, sizeof(request));
	explicit_bzero(&clipboard, sizeof(clipboard));
	explicit_bzero(&folder, sizeof(folder));
	explicit_bzero(lines, sizeof(lines));
	menu = menu_hot = -1;
	help_open = false;
	mouse_x = mouse_y = -1;
	space_text[0] = 0;
	space_path[0] = 0;
}

static void editor_action(enum editor_action action)
{
	if (action == EDIT_LEAVE) {
		editor_close();
		view = LIST;
		files_open();
	} else if (action == EDIT_SAVE) {
		editor_save(&request);
		send_request();
	}
}

static void start_editor(void)
{
	if (!editor_open(path, current()->name, &document))
		error = tr(UI_NOT_TEXT);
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
		/* Validate the entire document even if the preview runs out of lines. */
		if (ch == '\r' || count > (int)ARRAY_SIZE(lines))
			continue;
		if (ch == '\n' || column == ARRAY_SIZE(lines[0])) {
			if (++count > (int)ARRAY_SIZE(lines))
				continue;
			column = 0;
			if (ch == '\n')
				continue;
		}
		if (ch == '\t')
			column += 4 - column % 4;
		else
			lines[count - 1][column++] = ch;
	}
	if (count > (int)ARRAY_SIZE(lines)) {
		clipped = true;
		count = ARRAY_SIZE(lines);
	}
	return true;
}

/* Binary files are inspectable, not silently interpreted as scripts. */
static void hex_preview(const struct file_reply *reply)
{
	const unsigned char *data = (const unsigned char *)reply->content;
	const wchar_t *hex = L"0123456789abcdef";

	memset(lines, 0, sizeof(lines));
	count = 0;
	for (unsigned int i = 0; i < reply->bytes && count < (int)ARRAY_SIZE(lines); i += 12) {
		wchar_t *row = lines[count++];

		swprintf(row, 8, L"%06x", i);
		for (unsigned int j = 0; j < 12 && i + j < reply->bytes; j++) {
			unsigned char byte = data[i + j];

			row[8 + 3 * j] = hex[byte >> 4];
			row[9 + 3 * j] = hex[byte & 15];
			row[46 + j] = byte >= 32 && byte < 127 ? byte : '.';
		}
	}
	clipped = reply->truncated || reply->bytes > ARRAY_SIZE(lines) * 12;
}

static void preview(struct file_reply *reply)
{
	if (!current())
		return;
	if (current()->type == LINK) {
		size_t n = reply->bytes < sizeof(link_to) ? reply->bytes : sizeof(link_to) - 1;

		memcpy(link_to, reply->content, n);
		link_to[n] = 0;
		return;
	}
	picture = -1;
	pe = reply->pe;
	document.version = reply->version;
	can_edit = binary = false;
	if (reply->png) {
		if (wall_stage(reply->content, reply->bytes, &picture_w, &picture_h))
			picture = -2;
		else
			error = tr(UI_BAD_PNG);
	} else {
		reply->content[reply->bytes] = 0;
		binary = reply->binary || !decode(reply);
		if (binary) {
			hex_preview(reply);
		} else if (!reply->truncated && !reply->mounted) {
			can_edit = true;
			memcpy(document.text, reply->content, reply->bytes + 1);
			if (interpreter(current()->name))
				start_editor();
		}
	}
	view = PREVIEW;
	offset = 0;
}

static void open_item(const struct entry *item);

static void listed(const struct file_reply *reply)
{
	bool direct = view == LOCATION && request.name[0];

	if (strcmp(path, request.path) || reply->offset != folder.offset || view == LOCATION) {
		memcpy(path, request.path, sizeof(path));
		first = selected = 0;
	}
	memcpy(&folder, reply, reply_bytes(reply));
	if (request.action == MOVE)
		clipboard.action = LIST;
	view = LIST;
	if (request.end)
		selected = folder.count - 1;
	else if (request.action == LIST && !request.name[0])
		selected = 0;
	for (int i = 0; i < folder.count; i++) {
		char *name = folder.entries[i].name;

		name[sizeof(folder.entries[i].name) - 1] = 0;
		if (!strcmp(name, request.name))
			selected = i + (request.action == LIST ? page_step : 0);
	}
	select_item(selected);
	if (direct || request.action == NEW_APP) {
		if (current() && !strcmp(current()->name, request.name))
			open_item(current());
		else
			error = tr(UI_ITEM_CHANGED);
	}
}

bool files_read(void)
{
	struct file_reply reply;
	ssize_t n;

	if (helper.fd < 0)
		return false;
	n = recv(helper.fd, &reply, sizeof(reply), MSG_TRUNC);
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return false;
	if (!pending || !valid_reply(&reply, n, request.action)) {
		worker_failed(n < 0 ? errno : 0);
		return true;
	}
	pending = false;
	if (reply.error) {
		/* An absolute filename in the address bar: locate its entry in
		 * the parent before previewing it. Never follow a link.
		 */
		if (view == LOCATION && !request.name[0] &&
		    (reply.error == ENOTDIR || reply.error == ELOOP)) {
			char parent[sizeof(path)], *slash;

			memcpy(parent, request.path, sizeof(parent));
			slash = strrchr(parent, '/');
			if (slash && slash[1]) {
				*slash = 0;
				navigate(*parent ? parent : "/", slash + 1);
				return true;
			}
		}
		if (request.action == LIST && !strcmp(request.path, path)) {
			first = selected = 0;
			folder = (struct file_reply){ 0 };
		}
		removed += reply.removed;
		error = message(reply.error);
		if (view == LOCATION)
			memcpy(request.from, request.path, sizeof(request.from));
	} else if (request.action == PREVIEW) {
		preview(&reply);
	} else if (request.action == SAVE_TEXT) {
		editor_saved(&request, &reply.version);
	} else {
		listed(&reply);
	}
	return true;
}

static void open_item(const struct entry *item)
{
	char to[sizeof(path) + sizeof(item->name) + 1];

	if (item->type == FOLDER) {
		snprintf(to, sizeof(to), "%s%s%s", path, strcmp(path, "/") ? "/" : "", item->name);
		navigate(to, NULL);
	} else if (item->type == REGULAR || item->type == LINK) {
		init_request(&request, PREVIEW);
		request.inode = item->inode;
		memcpy(request.source, item->name, sizeof(request.source));
		memcpy(request.path, path, sizeof(path));
		send_request();
	} else {
		error = message(ENODEV);
	}
}

static void dialog(enum file_action action)
{
	view = action;
	removed = 0;
	error = NULL;
	init_request(&request, action);
	memcpy(request.path, path, sizeof(path));
	if (action == COPY || action == MOVE) {
		request.inode = clipboard.inode;
		memcpy(request.from, clipboard.path, sizeof(request.from));
		memcpy(request.source, clipboard.name, sizeof(request.source));
	} else if (current()) {
		request.inode = current()->inode;
		memcpy(request.source, current()->name, sizeof(request.source));
	}
	replace = action == RENAME || action == COPY || action == MOVE;
	if (replace)
		memcpy(request.name, request.source, sizeof(request.name));
	if (action == LOCATION) {
		memcpy(request.from, path, sizeof(path));
		replace = true;
	} else if (action == NEW_APP) {
		memcpy(request.name, "app.lua", sizeof("app.lua"));
		replace = true;
	}
}

static char *input(void)
{
	return view == LOCATION ? request.from : request.name;
}

static bool editing(void)
{
	return view == RENAME || view == NEW_FILE || view == NEW_DIR ||
	       view == COPY || view == MOVE || view == NEW_APP || view == LOCATION;
}

static void remember(const struct entry *item, int key)
{
	if (key == GLFW_KEY_C && item->type != REGULAR) {
		error = tr(UI_COPY_FILE_ONLY);
		return;
	}
	error = NULL;
	clipboard.action = key == GLFW_KEY_C ? COPY : MOVE;
	clipboard.inode = item->inode;
	memcpy(clipboard.path, path, sizeof(clipboard.path));
	memcpy(clipboard.name, item->name, sizeof(clipboard.name));
}

void files_char(wchar_t ch)
{
	char bytes[MB_LEN_MAX];
	mbstate_t state = { 0 };
	size_t n, len, limit = view == LOCATION ? sizeof(request.from) : sizeof(request.name);

	if (pending || ch < 32)
		return;
	if (editor_active()) {
		error = NULL;
		editor_char(ch);
		return;
	}
	if (!editing())
		return;
	if (ch == '/' && view != LOCATION) {
		error = tr(UI_SLASH);
		return;
	}
	n = wcrtomb(bytes, ch, &state);
	len = replace ? 0 : strlen(input());
	if (n >= limit - len) {
		error = message(ENAMETOOLONG);
		return;
	}
	memcpy(input() + len, bytes, n);
	input()[len + n] = 0;
	error = NULL;
	replace = false;
}

static void scroll_list(int step)
{
	int next = selected + step;

	if ((next < 0 && folder.offset) ||
	    (next >= folder.count && folder.offset + folder.count < folder.total)) {
		if (current())
			load_page(path, current()->name, false, step);
	} else {
		select_item(next);
	}
}

static int preview_lines(void)
{
	return pe == NOT_EXE ? LINES : LINES - 3;
}

void files_scroll(int steps)
{
	if (pending)
		return;
	if (editor_active()) {
		editor_scroll(steps);
	} else if (view == LIST) {
		scroll_list(-steps);
	} else if (view == PREVIEW && picture < 0) {
		offset -= steps;
		if (offset > count - preview_lines())
			offset = count - preview_lines();
		if (offset < 0)
			offset = 0;
	}
}

static void submit_dialog(void)
{
	if (editing() && !input()[0]) {
		error = tr(UI_NEED_NAME);
		return;
	}
	if (view == LOCATION) {
		char to[sizeof(path)];
		size_t len = strlen(input());

		if (input()[0] != '/') {
			error = tr(UI_ABSOLUTE_PATH);
			return;
		}
		memcpy(to, input(), len + 1);
		while (len > 1 && to[len - 1] == '/')
			to[--len] = 0;
		navigate(to, NULL);
		return;
	}
	if (view == NEW_APP) {
		if (!strchr(request.name, '.') && strlen(request.name) + 4 < sizeof(request.name))
			strcat(request.name, ".lua");
		/* A new .exe starts as editable C, not a renamed text file. */
		if (exe_name(request.name) && strlen(request.name) > 4)
			memcpy(strrchr(request.name, '.'), ".c", sizeof(".c"));
		if (!interpreter(request.name)) {
			error = tr(UI_APP_TYPE);
			return;
		}
	}
	send_request();
}

static void list_key(int key)
{
	struct entry *item = current();
	const struct app_reply *r = client_send(FILES, (struct app_event){
		.kind = KEY, .key = key,
		.browser = { item != NULL, item && item->type == FOLDER, folder.mounted,
			     clipboard.action != LIST }
	});

	if (!r)
		return;
	switch (r->action) {
	case PARENT_DIR:
		parent_dir();
		break;
	case RELOAD:
		files_open();
		break;
	case OPEN_ENTRY:
		if (item)
			open_item(item);
		break;
	case READ_ONLY:
		error = tr(UI_READ_ONLY);
		break;
	case ADD_DIR:
		dialog(NEW_DIR);
		break;
	case ADD_APP:
		dialog(NEW_APP);
		break;
	case ADD_FILE:
		dialog(NEW_FILE);
		break;
	case REMEMBER:
		if (item)
			remember(item, key);
		break;
	case INSERT_COPY:
		if (clipboard.action == COPY || clipboard.action == MOVE)
			dialog(clipboard.action);
		break;
	case RENAME_ENTRY:
		dialog(RENAME);
		break;
	case REMOVE_FOLDER:
		dialog(REMOVE_DIR);
		break;
	case REMOVE_ENTRY:
		dialog(UNLINK);
		break;
	}
}

/* Escape returns from the preview or cancels a dialog before closing Files. */
bool files_key(int key, int mods)
{
	if (pending)
		return true;
	if (key == GLFW_KEY_ESCAPE && (menu >= 0 || help_open)) {
		menu = menu_hot = -1;
		help_open = false;
		return true;
	}
	if (editor_active()) {
		error = NULL;
		editor_action(editor_key(key, mods));
		return true;
	}
	if (helper.fd < 0 && key != GLFW_KEY_F5 && key != GLFW_KEY_ESCAPE)
		return true;
	if (key == GLFW_KEY_ESCAPE || (view == PREVIEW && key == GLFW_KEY_BACKSPACE)) {
		if (view == LIST)
			return false;
		view = LIST;
		error = NULL;
	} else if ((view == LIST || view == PREVIEW) && key == GLFW_KEY_L) {
		dialog(LOCATION);
	} else if (view != LIST && view != PREVIEW) {
		if (key == GLFW_KEY_ENTER) {
			submit_dialog();
		} else if (editing() && key == GLFW_KEY_BACKSPACE) {
			size_t n = strlen(input());

			while (n && (input()[--n] & 0xc0) == 0x80)
				;
			input()[n] = 0;
			replace = false;
			error = NULL;
		}
	} else if (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT) {
		if (view == LIST)
			files_scroll(key == GLFW_KEY_LEFT ? 1 : -1);
	} else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
		files_scroll(key == GLFW_KEY_UP ? (view == LIST ? COLS : 1) :
						  (view == LIST ? -COLS : -1));
	} else if (key == GLFW_KEY_PAGE_UP || key == GLFW_KEY_PAGE_DOWN) {
		int page = view == LIST ? PER_PAGE : preview_lines();

		files_scroll(key == GLFW_KEY_PAGE_UP ? page : -page);
	} else if (key == GLFW_KEY_HOME || key == GLFW_KEY_END) {
		bool end = key == GLFW_KEY_END;

		if (view == PREVIEW)
			files_scroll(end ? -count : count);
		else if (end ? folder.offset + folder.count < folder.total : folder.offset > 0)
			load_page(path, NULL, end, 0);
		else
			select_item(end ? folder.count - 1 : 0);
	} else if (view == LIST) {
		list_key(key);
	} else if (pe == PE_CONSOLE && key == GLFW_KEY_ENTER &&
		   (mods & GLFW_MOD_CONTROL) && !desktop_root()) {
		enum item app = client_find(path, current()->name);

		if (app == FILES) {
			view = LIST;
			navigate(place_path(0), NULL);
		} else if (app != NONE) {
			desktop_request(app);
		} else {
			editor_exe(path, current()->name, document.version);
		}
	} else if (can_edit && key == GLFW_KEY_E) {
		start_editor();
	}
	return true;
}

static struct rect place(int i)
{
	return RECT(8, 90 + 38 * i, 158, 34);
}

static struct rect cell_rect(int i)
{
	return RECT(178 + i % COLS * 94, 74 + i / COLS * 98, 90, 92);
}

static struct rect at(struct rect area, struct rect r);

static int menu_count(int which)
{
	switch (which) {
	case 0: return (int)ARRAY_SIZE(file_actions);
	case 1: return (int)ARRAY_SIZE(edit_actions);
	case 2: return 1;
	case 3: return (int)ARRAY_SIZE(places);
	}
	return 0;
}

static const wchar_t *menu_label(int which, int i)
{
	switch (which) {
	case 0: return tr(file_actions[i].label);
	case 1: return tr(edit_actions[i].label);
	case 2: return tr(UI_REFRESH);
	case 3: return tr(places[i].label);
	}
	return L"";
}

static int menu_key(int which, int i)
{
	switch (which) {
	case 0: return file_actions[i].key;
	case 1: return edit_actions[i].key;
	case 2: return GLFW_KEY_F5;
	}
	return 0;
}

static struct rect dropdown_rect(struct rect area, int which)
{
	struct rect t = menu_titles[which];
	int n = menu_count(which);
	int x = t.x;

	if (x + DROP_W > 648)
		x = 648 - DROP_W;
	return at(area, RECT(x, 26, DROP_W, n * 32 + 8));
}

static struct rect dropdown_entry(struct rect area, int which, int i)
{
	struct rect d = dropdown_rect(area, which);

	return RECT(d.x + 4, d.y + 4 + i * 32, d.w - 8, 30);
}

/* True when the hover target changed and the list view needs a repaint. */
bool files_move(int x, int y)
{
	int old = menu_hot, omenu = menu;
	bool over_title = false, over_entry = false;

	x -= last_area.x;
	y -= last_area.y;
	if (x == mouse_x && y == mouse_y)
		return false;
	mouse_x = x;
	mouse_y = y;
	menu_hot = -1;
	if (view == LIST && !editor_active()) {
		for (int i = 0; i < MENU_TITLES; i++)
			over_title |= contains(menu_titles[i], x, y);
		if (menu >= 0) {
			struct rect d = dropdown_rect(RECT(0, 0, 0, 0), menu);

			over_entry = contains(d, x, y);
			if (over_entry)
				for (int i = 0; i < menu_count(menu); i++)
					if (contains(dropdown_entry(RECT(0, 0, 0, 0), menu, i), x, y))
						menu_hot = i;
			if (!over_title && !over_entry)
				menu = -1;
		}
	}
	return omenu != menu || old != menu_hot || over_title;
}

void files_click(int x, int y)
{
	if (pending)
		return;
	if (helper.fd < 0 && !editor_active() && !contains(reload, x, y))
		return;
	/* The original chrome keeps its up button in the editor, preview and
	 * dialog views; the list view uses the flat toolbar button. */
	if ((editor_active() || view != LIST) ? contains(up_p, x, y) : contains(up, x, y)) {
		files_key(view == LIST ? GLFW_KEY_BACKSPACE : GLFW_KEY_ESCAPE, 0);
	} else if (editor_active()) {
		error = NULL;
		editor_action(editor_click(x, y));
	} else if (view == LIST) {
		if (help_open) {
			help_open = false;
			if (x >= 176 && y >= 74 && y < 372)
				return;
		}
		if (contains(reload, x, y)) {
			files_open();
			return;
		}
		if (contains(home_btn, x, y)) {
			navigate(place_path(0), NULL);
			return;
		}
		if (contains(system_apps, x, y)) {
			navigate(APP_DIR, NULL);
			return;
		}
		if (contains(address, x, y)) {
			dialog(LOCATION);
			return;
		}
		for (int i = 0; i < MENU_TITLES; i++) {
			if (contains(menu_titles[i], x, y)) {
				if (i == 4) {
					help_open = !help_open;
					menu = menu_hot = -1;
				} else {
					menu = menu == i ? -1 : i;
					menu_hot = -1;
					help_open = false;
				}
				return;
			}
		}
		if (menu >= 0) {
			int which = menu;

			for (int i = 0; i < menu_count(which); i++) {
				if (!contains(dropdown_entry(RECT(0, 0, 0, 0), which, i), x, y))
					continue;
				menu = menu_hot = -1;
				if (which == 3)
					navigate(place_path(i), NULL);
				else
					files_key(menu_key(which, i), 0);
				return;
			}
			if (!contains(dropdown_rect(RECT(0, 0, 0, 0), which), x, y))
				menu = menu_hot = -1;
			return;
		}
		for (size_t i = 0; i < ARRAY_SIZE(places); i++) {
			if (contains(place(i), x, y)) {
				navigate(place_path(i), NULL);
				return;
			}
		}
		for (int i = 0; i < PER_PAGE && i + first < folder.count; i++) {
			if (contains(cell_rect(i), x, y)) {
				bool open = selected == first + i;

				select_item(first + i);
				if (open)
					open_item(current());
				return;
			}
		}
	} else if (view == PREVIEW) {
		if (contains(edit, x, y)) {
			if (picture == -2 && current()) {
				if (applied()) {
					wall_clear();
					wallpaper_file[0] = 0;
				} else {
					wall_apply();
					snprintf(wallpaper_file, sizeof(wallpaper_file),
						 "%s", current()->name);
				}
			} else if (pe == PE_CONSOLE)
				files_key(GLFW_KEY_ENTER, GLFW_MOD_CONTROL);
			else if (can_edit)
				start_editor();
		}
	} else {
		if (contains(cancel, x, y))
			files_key(GLFW_KEY_ESCAPE, 0);
		else if (contains(confirm, x, y))
			files_key(GLFW_KEY_ENTER, 0);
	}
}

static struct rect at(struct rect area, struct rect r)
{
	r.x += area.x;
	r.y += area.y;
	return r;
}

/* Long absolute paths keep their final components in view. */
static const char *tail(const char *name)
{
	size_t len = strlen(name);

	if (len > 480) {
		name += len - 480;
		while ((*name & 0xc0) == 0x80)
			name++;
	}
	return name;
}

static enum message type_name(const struct entry *item)
{
	if (item->type == FOLDER)
		return UI_FOLDER;
	if (item->type == LINK)
		return UI_LINK;
	if (S_ISCHR(item->mode) || S_ISBLK(item->mode))
		return UI_DEVICE;
	if (S_ISFIFO(item->mode))
		return UI_PIPE;
	return S_ISSOCK(item->mode) ? UI_SOCKET : UI_OTHER;
}

/* Formats a byte count like the reference status bar: "1.4 ГиБ". */
static void format_bytes(wchar_t *buf, size_t size, unsigned long long bytes)
{
	static const unsigned long long div[] = {
		1, 1024, 1024ULL * 1024, 1024ULL * 1024 * 1024,
	};
	static const enum message units[] = { UI_BYTE, UI_KIB, UI_MIB, UI_GIB };
	size_t unit = 0;

	while (unit + 1 < ARRAY_SIZE(div) && bytes >= div[unit + 1])
		unit++;
	if (!unit)
		swprintf(buf, size, L"%llu %ls", bytes, tr(units[0]));
	else
		swprintf(buf, size, L"%llu.%llu %ls", bytes / div[unit],
			 bytes % div[unit] * 10 / div[unit], tr(units[unit]));
}

/* "68 элементов" with the correct plural form for the active language. */
static const wchar_t *items_text(int n)
{
	static wchar_t buf[64];
	bool ru = tr(UI_ITEMS5)[0] > 127;
	int m10 = n % 10, m100 = n % 100;
	enum message id;

	if (ru)
		id = m10 == 1 && m100 != 11 ? UI_ITEMS1 :
		     m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14) ? UI_ITEMS2 : UI_ITEMS5;
	else
		id = n == 1 ? UI_ITEMS1 : UI_ITEMS2;
	swprintf(buf, ARRAY_SIZE(buf), tr(id), n);
	return buf;
}

/* The free-space caption, refreshed when the shown directory changes. */
static void update_space(void)
{
	struct statvfs s;
	wchar_t free_[32], total[32];

	if (!strcmp(space_path, path) && space_text[0])
		return;
	snprintf(space_path, sizeof(space_path), "%s", path);
	space_text[0] = 0;
	if (helper.fd < 0 || statvfs(path, &s))
		return;
	format_bytes(free_, ARRAY_SIZE(free_), s.f_bavail * (unsigned long long)s.f_frsize);
	format_bytes(total, ARRAY_SIZE(total), s.f_blocks * (unsigned long long)s.f_frsize);
	swprintf(space_text, ARRAY_SIZE(space_text), tr(UI_FREE_SPACE), free_, total);
}

static void draw_item(struct rect area, int i)
{
	struct rect r = at(area, cell_rect(i));
	const struct entry *item = &folder.entries[first + i];
	int cx = r.x + r.w / 2;
	int thumb = item->type == REGULAR && !strcmp(path, ICON_DIR) ? icon_file(item->name) : -1;
	enum item app = client_find(path, item->name);
	wchar_t label[272];
	int width;

	if (first + i == selected)
		box(r, 6, HIGHLIGHT);
	else if (contains(cell_rect(i), mouse_x, mouse_y))
		box(r, 6, MIST);
	if (item->type == FOLDER) {
		icon(FOLDER_ICON, cx, r.y + 34, FOLDER_BLUE);
	} else {
		enum artwork art = item->type == LINK ? ART_DOCUMENT : ART_DOCUMENT;

		if (item->type == REGULAR && app != NONE)
			art = desktop_icon(app);
		if (thumb >= 0)
			art = thumb;
		artwork(art, cx, r.y + 34, SMALL_ICON);
	}
	swprintf(label, ARRAY_SIZE(label), L"%hs", item->name);
	width = text_width(DETAIL, label);
	if (width <= r.w - 8)
		text(DETAIL, cx - width / 2, r.y + 74, INK, L"%ls", label);
	else
		value(DETAIL, r.x + 4, r.y + 74, r.w - 8, INK, item->name, false);
}

static void draw_menu_bar(struct rect area)
{
	for (int i = 0; i < MENU_TITLES; i++) {
		struct rect r = at(area, menu_titles[i]);
		bool lit = menu == i || contains(menu_titles[i], mouse_x, mouse_y);

		if (lit)
			box(r, 5, HIGHLIGHT);
		text(DETAIL, r.x + 10, r.y + 13, INK, L"%ls", tr(menu_names[i]));
	}
	box(at(area, RECT(8, 26, 640, 1)), 0, EDGE_SOFT);
}

static void draw_dropdown(struct rect area)
{
	struct rect d;
	int which = menu;

	if (which < 0)
		return;
	d = dropdown_rect(area, which);
	border(d, 6, 1, EDGE_SOFT, MENU_BG);
	for (int i = 0; i < menu_count(which); i++) {
		struct rect e = dropdown_entry(area, which, i);
		bool hot = menu_hot == i ||
			   contains(dropdown_entry(RECT(0, 0, 0, 0), which, i), mouse_x, mouse_y);
		bool enabled = which == 3 || helper.fd >= 0;

		if (hot)
			box(e, 4, HIGHLIGHT);
		text(DETAIL, e.x + 8, e.y + 15, enabled ? INK : GRAY, L"%ls", menu_label(which, i));
	}
}

static void draw_help(struct rect area)
{
	int x = area.x + 190, y = area.y + 100;

	box(at(area, RECT(176, 74, 474, 298)), 10, PAPER);
	text(BOLD, x, y, INK, L"%ls", tr(UI_HELP_MENU));
	text(SMALL, x, y + 44, GRAY, L"%ls", tr(UI_HELP_LINE1));
	text(SMALL, x, y + 78, GRAY, L"%ls", tr(UI_HELP_LINE2));
	text(SMALL, x, y + 112, GRAY, L"%ls", tr(UI_HELP_LINE3));
}

static void draw_status(struct rect area)
{
	int x = area.x, y = area.y + 388;

	box(at(area, status_box), 0, CARD);
	if (helper.fd < 0)
		text(DETAIL, x + 14, y, GRAY, tr(UI_FILES_RETRY));
	else if (error)
		text(DETAIL, x + 14, y, RED, L"%ls", error);
	else if (link_to[0]) {
		text(DETAIL, x + 14, y, RED, L"%ls", tr(UI_LINK_TO));
		value(DETAIL, x + 96, y, 400, GRAY, tail(link_to), false);
	} else if (!folder.mounted && clipboard.action != LIST) {
		text(DETAIL, x + 14, y, BLUE, L"%ls · Ctrl+V",
		     clipboard.action == COPY ? tr(UI_COPY) : tr(UI_MOVE));
		value(DETAIL, x + 170, y, 300, GRAY, clipboard.name, false);
	} else if (folder.mounted) {
		text(DETAIL, x + 14, y, GRAY, tr(UI_MOUNTED));
	} else if (!pending) {
		text(DETAIL, x + 14, y, GRAY, L"%ls", items_text(folder.total));
	}
	if (!pending && space_text[0] && !error && !link_to[0] &&
	    (folder.mounted || clipboard.action == LIST)) {
		int w = text_width(DETAIL, space_text);

		text(DETAIL, x + 632 - w, y, GRAY, L"%ls", space_text);
	}
}

static void draw_list(struct rect area)
{
	int x = area.x, y = area.y;

	draw_menu_bar(area);
	button_box(at(area, up), 8, NORMAL_BUTTON);
	icon(BACK, x + 28, y + 47, BUTTON_TEXT);
	button_box(at(area, reload), 8, NORMAL_BUTTON);
	icon(REFRESH, x + 72, y + 47, BUTTON_TEXT);
	button_box(at(area, home_btn), 8, NORMAL_BUTTON);
	icon(HOME_ICON, x + 116, y + 47, BUTTON_TEXT);
	box(at(area, address), 8, PAPER);
	value(SMALL, x + 152, y + 47, address.w - 16, INK, tail(path), false);
	button_label(at(area, system_apps), 8, NORMAL_BUTTON, CAPTION, L"EXE");
	text(DETAIL, x + 12, y + 76, GRAY, L"%ls", tr(UI_PLACES));
	for (size_t i = 0; i < ARRAY_SIZE(places); i++) {
		struct rect r = at(area, place(i));
		bool here = !strcmp(place_path(i), path);
		bool hot = contains(place(i), mouse_x, mouse_y);

		if (here)
			box(r, 6, HIGHLIGHT);
		else if (hot)
			box(r, 6, MIST);
		artwork(places[i].image, r.x + 26, r.y + r.h / 2, SMALL_ICON);
		text(DETAIL, r.x + 48, r.y + r.h / 2, INK, L"%ls", tr(places[i].label));
	}
	if (help_open) {
		draw_help(area);
	} else {
		for (int i = 0; i < PER_PAGE && first + i < folder.count; i++)
			draw_item(area, i);
		if (helper.fd < 0) {
			center(BOLD, at(area, RECT(182, 135, 450, 36)), RED, tr(UI_FILES_FAILED));
			center(SMALL, at(area, RECT(182, 175, 450, 32)), INK, L"" FILES_PATH);
			center(DETAIL, at(area, RECT(182, 210, 450, 32)), INK, detail);
		} else if (!folder.count && !error && !pending) {
			center(BODY, at(area, RECT(182, 150, 450, 100)), GRAY, tr(UI_EMPTY));
		}
		if (folder.total > PER_PAGE) {
			int span = 294, h = PER_PAGE * span / folder.total, top;

			if (h < 6)
				h = 6;
			top = (int64_t)(first + folder.offset) * (span - h) /
			      (folder.total - PER_PAGE);
			box(RECT(x + 648, y + 78 + top, 4, h), 2, BLUE);
		}
	}
	update_space();
	draw_status(area);
	draw_dropdown(area);
}

const wchar_t *exe_hint(enum pe_type type)
{
	static const enum message kind[] = {
		[PE_INVALID] = UI_PE_BAD, [PE_ARCH] = UI_PE_ARCH,
		[PE_SUBSYSTEM] = UI_PE_TYPE, [PE_MANAGED] = UI_PE_CLR,
		[PE_LARGE] = UI_PE_LARGE, [PE_CONSOLE] = UI_PE_RUN,
	};

	return tr(kind[type]);
}

static void draw_preview(struct rect area)
{
	int x = area.x, y = area.y;

	if (can_edit || (pe == PE_CONSOLE && !desktop_root())) {
		button_label(at(area, edit), 9, NORMAL_BUTTON, DETAIL,
			     tr(pe == PE_CONSOLE ? UI_RUN : UI_EDIT));
	}
	box(at(area, RECT(14, 62, 628, 300)), 10, PAPER);
	if (picture >= 0) {
		artwork(picture, x + 328, y + 190, ORIGINAL_ICON);
		center(BODY, at(area, RECT(14, 298, 628, 35)), INK, L"PNG · 192 × 192 · RGBA");
	} else if (picture == -2) {
		wchar_t caption[64];

		wall_paint(at(area, RECT(14, 62, 628, 300)));
		swprintf(caption, ARRAY_SIZE(caption), L"PNG · %d × %d",
			 picture_w, picture_h);
		center(DETAIL, at(area, RECT(14, 298, 628, 35)), INK, caption);
		button_label(at(area, edit), 9, NORMAL_BUTTON, SMALL,
			     tr(applied() ? UI_RESET_BG : UI_SET_BG));
	} else {
		int top = 81, rows = preview_lines();

		if (pe != NOT_EXE) {
			bool supported = pe == PE_CONSOLE;
			const wchar_t *hint = supported && desktop_root() ? tr(UI_GUEST_EXE) : exe_hint(pe);

			text(BOLD, x + 30, y + 87, INK, supported ? L"Win32 · x86" : L"EXE");
			text(DETAIL, x + (supported ? 204 : 103), y + 87,
			     supported && !desktop_root() ? BLUE : RED, L"%ls", hint);
			text(DETAIL, x + 30, y + 115, GRAY, tr(UI_PE_WARNING));
			top += 60;
		}
		for (int j = 0; j < rows && j + offset < count; j++)
			for (size_t i = 0; i < ARRAY_SIZE(lines[0]); i++)
				cell(x + 24, y + top + 20 * j, i, lines[offset + j][i], INK, false);
		if (binary)
			text(DETAIL, x + 125, y + 382, BLUE, L"Hex");
		text(DETAIL, x + 180, y + 382, GRAY, tr(UI_LINE),
		     offset + 1, count, clipped ? tr(UI_TRUNCATED) : L"PgUp / PgDn");
	}
	text(DETAIL, x + 16, y + 382, INK, tr(UI_TO_FOLDER));
}

static void draw_dialog(struct rect area, bool russian)
{
	static const enum message titles[] = {
		[NEW_DIR] = UI_NEW_FOLDER, [NEW_FILE] = UI_NEW_FILE,
		[RENAME] = UI_RENAME, [UNLINK] = UI_DELETE_FILE,
		[COPY] = UI_CREATE_COPY, [MOVE] = UI_MOVE_ITEM,
		[REMOVE_DIR] = UI_DELETE_FOLDER, [NEW_APP] = UI_NEW_APP,
		[LOCATION] = UI_LOCATION
	};
	const wchar_t *label = view == RENAME ? tr(UI_SAVE) : tr(UI_CREATE);
	struct rect button = at(area, confirm);
	int x = area.x, y = area.y;

	if (view == COPY || view == MOVE)
		label = tr(UI_PASTE);
	else if (view == LOCATION)
		label = tr(UI_GO);
	box(at(area, RECT(56, 82, 544, 264)), 15, PAPER);
	text(BOLD, x + 82, y + 121, INK, L"%ls", tr(titles[view]));
	if (editing()) {
		text(DETAIL, x + 494, y + 121, GRAY, russian ? tr(UI_RU_KEYS) : L"EN  F8");
		border(at(area, RECT(82, 151, 492, 53)), 9, 2, BLUE, CARD);
		value(BODY, x + 95, y + 177, 460, replace ? BLUE : INK, tail(input()), true);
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
	else if (view == NEW_APP)
		text(DETAIL, x + 82, y + 229, GRAY, tr(UI_APP_SUFFIX));
	else if (view == LOCATION)
		text(DETAIL, x + 82, y + 229, GRAY, tr(UI_ABSOLUTE_PATH));
	else if (replace)
		text(DETAIL, x + 82, y + 229, GRAY, tr(UI_REPLACE_HINT));
	button_label(at(area, cancel), 9, NORMAL_BUTTON, SMALL, tr(UI_CANCEL));
	if (!editing())
		label = tr(pending ? UI_DELETING : UI_DELETE);
	button_label(button, 9, editing() ? NORMAL_BUTTON : DANGER_BUTTON, SMALL, label);
}

void files_draw(struct rect area, bool russian, bool partial)
{
	int x = area.x, y = area.y;
	int width = view == PREVIEW && (can_edit || pe == PE_CONSOLE) ? 448 : 575;

	last_area = area;
	if (partial && editor_refresh(area, russian, error))
		return;
	paint_bg(RECT(x + 1, y + 1, FILES_W - 2, FILES_H - 14), 0, CARD,
		 y - 52, FILES_H + 52);
	paint_bg(RECT(x + 14, y + FILES_H - 14, FILES_W - 28, 13), 0, CARD,
		 y - 52, FILES_H + 52);
	if (editor_active()) {
		button_box(at(area, up_p), 9, NORMAL_BUTTON);
		icon(BACK, x + 36, y + 31, BUTTON_TEXT);
		editor_draw(area, russian, error);
	} else if (view == LIST) {
		draw_list(area);
	} else {
		button_box(at(area, up_p), 9, NORMAL_BUTTON);
		icon(BACK, x + 36, y + 31, BUTTON_TEXT);
		box(at(area, RECT(66, 10, width, 42)), 9, PAPER);
		value(SMALL, x + 79, y + 31, width - 26, INK,
		      view == PREVIEW ? current()->name : tail(path), false);
		if (view == PREVIEW)
			draw_preview(area);
		else
			draw_dialog(area, russian);
	}
	if (partial)
		present(area);
}
