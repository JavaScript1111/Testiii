// SPDX-License-Identifier: GPL-2.0-only
/* Import.exe's window. Only the guest file worker opens files. A successful
 * import can be revealed in Files, never executed on receipt or on copy.
 */
#include "apps.h"
#include "desktop.h"
#include "fileops.h"
#include "session.h"
#include <errno.h>
#include <stdio.h>
#include <sys/socket.h>

static const struct rect host_tab = { 16, 14, 164, 42 }, downloads = { 187, 14, 145, 42 };
static const struct rect refresh = { 574, 14, 44, 42 }, install = { 421, 335, 197, 46 };
static struct session worker = SESSION_INIT;
static struct file_request request;
static struct file_reply list;
static int selected, first, target;
static bool host, initial, pending, installed;
static wchar_t detail[96];
static const wchar_t *error;

static struct entry *current(void)
{
	return list.count ? &list.entries[selected] : NULL;
}

static void select_row(int i)
{
	selected = i < 0 || i >= list.count ? 0 : i;
	if (selected < first)
		first = selected;
	if (selected >= first + IMPORT_ROWS)
		first = selected - IMPORT_ROWS + 1;
	installed = false;
	error = NULL;
}

static void failure(int err)
{
	int status = session_stop(&worker);

	describe_failure(detail, ARRAY_SIZE(detail), err, status);
	error = detail;
	pending = false;
}

static void submit(enum file_action action, const char *pivot, bool end)
{
	ssize_t n;

	if (desktop_root() || pending)
		return;
	if (worker.fd < 0 && !session_start(&worker, NULL, false, NULL)) {
		failure(errno);
		return;
	}
	request = (struct file_request){ .action = action, .end = end };
	snprintf(request.path, sizeof(request.path), "%s", host ? HOST_DIR : DOWNLOAD_DIR);
	if (pivot)
		snprintf(request.name, sizeof(request.name), "%s", pivot);
	if (action == IMPORT_EXE) {
		struct entry *e = current();

		if (!e || e->pe != PE_CONSOLE || installed)
			return;
		request.original.version = e->version;
		snprintf(request.source, sizeof(request.source), "%s", e->name);
	}
	error = NULL;
	n = send(worker.fd, &request, sizeof(request), MSG_NOSIGNAL);
	pending = n == sizeof(request);
	if (!pending)
		failure(n < 0 ? errno : 0);
}

static void reload(void)
{
	list = (struct file_reply){ 0 };
	target = first = 0;
	select_row(0);
	submit(INBOX, NULL, false);
}

void importer_open(void)
{
	const struct app_reply *r = client_send(IMPORTER, (struct app_event){ .kind = OPEN_WINDOW });

	if (!r || r->action != INBOX_REFRESH) {
		client_close(IMPORTER);
		return;
	}
	host = initial = true;
	reload();
}

void importer_close(void)
{
	session_stop(&worker);
	explicit_bzero(&list, sizeof(list));
	explicit_bzero(&request, sizeof(request));
	pending = installed = false;
	error = NULL;
}

static void receive(void)
{
	struct file_reply reply;
	ssize_t n = recv(worker.fd, &reply, sizeof(reply), MSG_TRUNC);

	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return;
	if (!pending || n != sizeof(reply) || reply.count < 0 || reply.count > PAGE_ENTRIES ||
	    reply.offset < 0 || reply.total < reply.count || reply.offset > reply.total - reply.count ||
	    (unsigned int)reply.pe > PE_CONSOLE) {
		failure(n < 0 ? errno : EIO);
		return;
	}
	pending = false;
	if (reply.error) {
		describe_failure(detail, ARRAY_SIZE(detail), reply.error, 0);
		error = detail;
		if (reply.error == EEXIST)
			error = tr(UI_IMPORT_EXISTS);
		else if (reply.error == ENOEXEC && reply.pe != NOT_EXE)
			error = exe_hint(reply.pe);
	} else if (request.action == IMPORT_EXE) {
		installed = true;
	} else if (initial && !reply.mounted) {
		/* Without a host drive, start in Downloads instead. */
		host = false;
		reload();
	} else {
		for (int i = 0; i < reply.count; i++) {
			struct entry *e = &reply.entries[i];

			if (!memchr(e->name, 0, sizeof(e->name)) || (unsigned int)e->pe > PE_CONSOLE ||
			    e->pe == NOT_EXE || !exe_name(e->name) || strchr(e->name, '/')) {
				failure(EIO);
				return;
			}
		}
		list = reply;
		first = 0;
		select_row(target - list.offset);
	}
	initial = false;
}

bool importer_update(void)
{
	bool changed = worker.fd >= 0 && fb_ready(WATCH_IMPORT);

	if (changed)
		receive();
	fb_watch(WATCH_IMPORT, worker.fd);
	return changed;
}

static void input(int kind, int key)
{
	struct entry *e = current();
	const struct app_reply *r;

	if (desktop_root() || pending)
		return;
	r = client_send(IMPORTER, (struct app_event){
		.kind = kind, .key = key,
		.inbox = { selected + list.offset, list.total, installed, e && e->pe == PE_CONSOLE }
	});
	if (!r)
		return;
	switch (r->action) {
	case INBOX_TAB:
		host = !host;
		reload();
		break;
	case INBOX_REFRESH:
		reload();
		break;
	case INBOX_SELECT:
		if (!e || r->value < 0 || r->value >= list.total)
			break;
		target = r->value;
		if (target >= list.offset && target < list.offset + list.count)
			select_row(target - list.offset);
		else if (!target || target == list.total - 1)
			submit(INBOX, NULL, target != 0);
		else
			submit(INBOX, e->name, false);
		break;
	case INSTALL:
		if (key == GLFW_KEY_ENTER)
			submit(IMPORT_EXE, NULL, false);
		break;
	case SHOW_APP:
		if (installed && e && !files_reveal(e->name))
			error = tr(UI_IMPORT_BUSY);
		break;
	}
}

void importer_key(int key)
{
	input(KEY, key);
}

static struct rect row(int i)
{
	return RECT(16, 74 + 48 * i, 316, 46);
}

void importer_click(int x, int y)
{
	if (contains(host ? downloads : host_tab, x, y))
		importer_key(GLFW_KEY_TAB);
	else if (contains(refresh, x, y))
		importer_key(GLFW_KEY_F5);
	else if (contains(install, x, y))
		importer_key(GLFW_KEY_ENTER);
	else
		for (int i = 0; i < IMPORT_ROWS && i + first < list.count; i++)
			if (contains(row(i), x, y))
				input(SELECT, list.offset + first + i);
}

static struct rect at(struct rect area, struct rect r)
{
	r.x += area.x;
	r.y += area.y;
	return r;
}

static void tab(struct rect r, enum message name, bool active)
{
	box(r, 9, active ? PRIMARY : PAPER);
	center(CAPTION, r, active ? WHITE : INK, tr(name));
}

void importer_draw(struct rect area)
{
	struct entry *e = current();
	int x = area.x, y = area.y;
	bool ready = e && e->pe == PE_CONSOLE && !pending;
	const wchar_t *status = error;
	struct rect panel = RECT(x + 348, y + 74, 270, 238);

	box(RECT(x + 9, y + 6, area.w - 18, area.h - 14), 0, CARD);
	if (desktop_root()) {
		icon(LOCK, x + 317, y + 144, RED);
		center(BOLD, RECT(x, y + 175, area.w, 42), INK, tr(UI_GUEST_EXE));
		center(DETAIL, RECT(x, y + 215, area.w, 40), GRAY, tr(UI_IMPORT_GUEST));
		return;
	}
	tab(at(area, host_tab), UI_FROM_PC, host);
	tab(at(area, downloads), UI_DOWNLOADS, !host);
	box(at(area, refresh), 9, PAPER);
	icon(REFRESH, x + 596, y + 35, BLUE);
	text(DETAIL, x + 356, y + 35, GRAY, L"Tab   ·   F5");
	if (e) {
		text(DETAIL, x + 476, y + 35, GRAY, L"%d / %d", list.offset + selected + 1, list.total);
		for (int i = 0; i < IMPORT_ROWS && i + first < list.count; i++) {
			struct entry *entry = &list.entries[first + i];
			struct rect r = at(area, row(i));

			if (entry == e)
				box(r, 9, HIGHLIGHT);
			artwork(ART_DOCUMENT, r.x + 23, r.y + 23, SMALL_ICON);
			value(SMALL, r.x + 46, r.y + 23, 252, INK, entry->name, false);
		}
		box(panel, 12, PAPER);
		artwork(ART_IMPORTER, x + 483, y + 122, LARGE_ICON);
		center(CAPTION, RECT(x + 350, y + 160, 266, 30), e->pe == PE_CONSOLE ? BLUE : RED,
		       e->pe == PE_CONSOLE ? L"PE32 · Win32 · x86" : tr(UI_INCOMPATIBLE));
		text(DETAIL, x + 368, y + 209, GRAY, L"%lld %ls", (long long)e->bytes, tr(UI_BYTE));
		box(RECT(x + 368, y + 231, 230, 1), 0, EDGE);
		text(DETAIL, x + 368, y + 253, GRAY, tr(UI_DESTINATION));
		text(CAPTION, x + 368, y + 283, INK, L"" GUEST_APPS);
		if (!status && !ready && !pending)
			status = exe_hint(e->pe);
	} else if (!pending) {
		artwork(ART_IMPORTER, x + 317, y + 128, LARGE_ICON);
		center(BOLD, RECT(x, y + 172, area.w, 40), INK, tr(UI_NO_EXE));
		center(SMALL, RECT(x, y + 215, area.w, 35), GRAY,
		       tr(host ? UI_IMPORT_PC : UI_IMPORT_DOWNLOAD));
		center(MONO, RECT(x, y + 252, area.w, 34), BLUE,
		       host ? L"./run --import App.exe" : L"" DOWNLOAD_DIR);
	}
	if (status)
		text(DETAIL, x + 18, y + 358, RED, L"%ls", status);
	else if (installed)
		text(CAPTION, x + 18, y + 358, SUCCESS, tr(UI_IMPORTED));
	else
		text(DETAIL, x + 18, y + 358, GRAY, tr(pending ? UI_IMPORT_WAIT : UI_IMPORT_LIMIT));
	box(at(area, install), 10, ready ? PRIMARY : PAPER);
	center(CAPTION, at(area, install), ready ? WHITE : GRAY,
	       tr(installed ? UI_SHOW_APP : UI_IMPORT));
}
