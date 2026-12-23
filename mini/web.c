// SPDX-License-Identifier: GPL-2.0-only
/* The desktop browser fetches one HTTP(S) document at a time. The window
 * service runs a short-lived wget with dropped privileges and a bounded
 * pipe; only decoded plain text reaches the display. Tags, scripts and
 * styles are discarded and links keep their address for the address bar.
 */
#define _GNU_SOURCE
#include "web.h"
#include "draw.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <wctype.h>
#include <time.h>
#include <unistd.h>

#define RAW_CAP (256 * 1024)
#define LINE_CAP 512
#define LINE_W 96
#define ADDR_CAP 160
#define HREF_CAP 120
#define LINE_H 22
#define PAD 10
#define ADDR_H 46
#define STATUS_H 26
#define BTN_H 32
/* Content width in layout units: view minus left pad, gap and scrollbar. */
#define TEXT_W (WEB_W - 2 * PAD - 22)
#define VISIBLE ((WEB_H - ADDR_H - STATUS_H) / LINE_H)

enum { WEB_IDLE, WEB_LOAD, WEB_OK, WEB_FAIL };
/* fail: 1 address, 2 load, 3 no text */
enum { WHY_ADDRESS, WHY_LOAD, WHY_EMPTY };

static char raw[RAW_CAP];
static size_t have;
static wchar_t page[LINE_CAP][LINE_W];
static int used, top, state, fail;
static bool loading, clipped;
static char address[ADDR_CAP + 1];
static char current[ADDR_CAP + 16];
static int fetch = -1;
static pid_t child;
static int child_status = -1;
static struct timespec started;

/* Parse cursor: one pending word and the current line. */
static wchar_t word[LINE_W], cur[LINE_W], trial[2 * LINE_W];
static int word_len, cur_len;
static bool title_used, skip;
/* Per-line style: -1 plain text, otherwise the offset where a link
 * (anchor text or its bracketed target) begins. */
static int line_from[LINE_CAP];
static int cur_from = -1, link_depth;

/* Structure while parsing: heading level of the current line, list
 * nesting with ordered counters, table cells, one pending meta refresh
 * and a single http retry for addresses typed without a scheme. */
static int cur_kind;
static int list_depth, list_kind[4], ol_count[4];
static int cells;
static char refresh_url[HREF_CAP];
static int refresh_hops;
static bool retry_http;
static char bare[ADDR_CAP + 1];

static void start(const char *url);

static struct rect view_of(struct rect a)
{
	return RECT(a.x + PAD, a.y + ADDR_H, a.w - 2 * PAD, a.h - ADDR_H - STATUS_H);
}

static struct rect go_of(struct rect a)
{
	return RECT(a.x + a.w - 148, a.y + 7, 136, BTN_H);
}

static struct rect up_of(struct rect a)
{
	return RECT(a.x + a.w - 240, a.y + 7, 42, BTN_H);
}

static struct rect down_of(struct rect a)
{
	return RECT(a.x + a.w - 194, a.y + 7, 42, BTN_H);
}

static int max_top(void)
{
	return used > VISIBLE ? used - VISIBLE : 0;
}

static void clamp(void)
{
	if (top > max_top())
		top = max_top();
	if (top < 0)
		top = 0;
}

/* --- plain text assembly ------------------------------------------------ */

static void emit_line(void)
{
	if (!cur_len)
		return;
	if (used < LINE_CAP) {
		memcpy(page[used], cur, (size_t)cur_len * sizeof(wchar_t));
		page[used][cur_len] = 0;
		line_from[used] = cur_from >= 0 && cur_from < cur_len ? cur_from : -1;
		used++;
	} else {
		clipped = true;
	}
	cur_len = 0;
	cur_from = -1;
}

/* One empty line between blocks keeps paragraphs apart on the fixed grid. */
static void blank(void)
{
	if (!used || !page[used - 1][0] || used >= LINE_CAP)
		return;
	page[used][0] = 0;
	line_from[used] = -1;
	used++;
}

/* Append the pending word to the line, wrapping on the layout width.
 * A word wider than the column is broken across lines rather than drawn
 * over the scrollbar.
 */
static void join_word(void)
{
	int n;

	if (!word_len)
		return;
	if (cur_len) {
		n = cur_len;
		memcpy(trial, cur, (size_t)cur_len * sizeof(wchar_t));
		trial[n] = L' ';
		memcpy(trial + n + 1, word, (size_t)word_len * sizeof(wchar_t));
		n += 1 + word_len;
		if (n < LINE_W && text_width(SMALL, trial) <= TEXT_W) {
			if (link_depth > 0 && cur_from < 0)
				cur_from = cur_len;
			memcpy(cur, trial, (size_t)n * sizeof(wchar_t));
			cur_len = n;
			cur[cur_len] = 0;
			word_len = 0;
			return;
		}
		emit_line();
	}
	n = 0;
	while (n < word_len) {
		wchar_t save = word[n];
		bool over;

		word[n] = 0;
		over = text_width(SMALL, word) > TEXT_W;
		word[n] = save;
		if (over) {
			n--; /* the last prefix that still fits */
			break;
		}
		n++;
	}
	if (!n)
		n = 1;
	if (link_depth > 0 && cur_from < 0)
		cur_from = 0;
	memcpy(cur, word, (size_t)n * sizeof(wchar_t));
	cur_len = n;
	cur[cur_len] = 0;
	memmove(word, word + n, (size_t)(word_len - n) * sizeof(wchar_t));
	word_len -= n;
	if (word_len)
		emit_line();
}

static void put(wchar_t ch)
{
	if (cur_kind)
		ch = towupper(ch);
	if (ch == L' ' || ch == L'\t' || ch == L'\r') {
		join_word();
		return;
	}
	if (ch == L'\n') {
		join_word();
		emit_line();
		return;
	}
	if (word_len < LINE_W - 1)
		word[word_len++] = ch;
}

/* --- HTML --------------------------------------------------------------- */

static const struct {
	const char *name;
	wchar_t ch;
} entities[] = {
	{ "amp", L'&' },   { "apos", L'\'' }, { "bull", L'•' },
	{ "copy", L'©' },  { "deg", L'°' },   { "divide", L'÷' },
	{ "gt", L'>' },     { "hellip", L'…' }, { "laquo", L'«' },
	{ "ldquo", L'“' },  { "larr", L'←' },  { "lt", L'<' },
	{ "mdash", L'—' },  { "middot", L'·' }, { "nbsp", L' ' },
	{ "ndash", L'–' },  { "quot", L'"' },  { "raquo", L'»' },
	{ "rdquo", L'”' },  { "reg", L'®' },   { "rsquo", L'’' },
	{ "rarr", L'→' },   { "times", L'×' },  { "trade", L'™' },
};

static wchar_t entity(const char *name, size_t len)
{
	char key[16];

	if (len >= sizeof(key))
		return 0;
	memcpy(key, name, len);
	key[len] = 0;
	if (*key == '#') {
		long value = 0;
		char *end;

		if (key[1] == 'x' || key[1] == 'X')
			value = strtol(key + 2, &end, 16);
		else
			value = strtol(key + 1, &end, 10);
		if (*end || value <= 0 || value > 0x10ffff ||
		    (value >= 0xd800 && value <= 0xdfff))
			return 0;
		return (wchar_t)value;
	}
	for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); i++)
		if (!strcmp(entities[i].name, key))
			return entities[i].ch;
	return 0;
}

static void entity_text(const char *s, size_t *i, size_t n)
{
	size_t start = ++*i;

	while (*i < n && s[*i] != ';' && *i - start < 12)
		(*i)++;
	if (*i < n && s[*i] == ';' && *i > start) {
		wchar_t ch = entity(s + start, *i - start);

		(*i)++;
		if (ch)
			put(ch);
		return;
	}
	put(L'&');
	*i = start;
}

/* Decode one UTF-8 sequence; invalid bytes become '?'. */
static wchar_t utf8(const char *s, size_t *i, size_t n)
{
	unsigned char c = s[*i];
	int extra;
	wchar_t ch;

	if (c < 0x80) {
		(*i)++;
		return c;
	}
	if ((c & 0xe0) == 0xc0) {
		extra = 1;
		ch = c & 0x1f;
	} else if ((c & 0xf0) == 0xe0) {
		extra = 2;
		ch = c & 0x0f;
	} else if ((c & 0xf8) == 0xf0) {
		extra = 3;
		ch = c & 0x07;
	} else {
		(*i)++;
		return L'?';
	}
	if (*i + (size_t)extra >= n) {
		(*i)++;
		return L'?';
	}
	for (int k = 1; k <= extra; k++) {
		unsigned char cc = s[*i + k];

		if ((cc & 0xc0) != 0x80) {
			(*i)++;
			return L'?';
		}
		ch = (ch << 6) | (cc & 0x3f);
	}
	*i += extra + 1;
	if ((extra == 1 && ch < 0x80) || (extra == 2 && ch < 0x800) ||
	    (extra == 3 && ch < 0x10000) || (ch >= 0xd800 && ch <= 0xdfff))
		return L'?';
	return ch;
}

static void flush_block(void)
{
	join_word();
	emit_line();
}

static void bullet(void)
{
	int indent = list_depth > 1 ? (list_depth < 4 ? list_depth - 1 : 3) * 2 : 0;

	flush_block();
	cur_len = 0;
	while (indent-- > 0 && cur_len < LINE_W - 4)
		cur[cur_len++] = L' ';
	if (list_kind[list_depth] == 2) {
		wchar_t num[8];
		int m = swprintf(num, 8, L"%d.", ++ol_count[list_depth]);

		for (int i = 0; i < m && cur_len < LINE_W - 1; i++)
			cur[cur_len++] = num[i];
	} else if (cur_len < LINE_W - 2) {
		cur[cur_len++] = L'•';
	}
	cur[cur_len] = 0;
}

/* Show the link target so the address bar can follow it. The bracketed
 * address is capped so one line can always hold it.
 */
static void link_target(const char *href)
{
	wchar_t target[HREF_CAP + 3];
	int n = 0;

	join_word();
	if (!href[0])
		return;
	target[n++] = L' ';
	target[n++] = L'[';
	for (size_t i = 0; href[i] && n < 70; i++)
		target[n++] = href[i] >= 0x20 && href[i] < 0x7f ? href[i] : L'?';
	target[n++] = L']';
	target[n] = 0;
	if (cur_len && (text_width(SMALL, cur) + text_width(SMALL, target) > TEXT_W ||
	                cur_len + n > LINE_W - 1))
		emit_line();
	if (cur_from < 0)
		cur_from = cur_len;
	if (!cur_len && n > 1) {
		memcpy(cur, target + 1, (size_t)(n - 1) * sizeof(wchar_t));
		cur_len = n - 1;
	} else {
		memcpy(cur + cur_len, target, (size_t)n * sizeof(wchar_t));
		cur_len += n;
	}
	cur[cur_len] = 0;
}

static bool block_tag(const char *t)
{
	static const char *const tags[] = {
		"address", "article", "blockquote", "dd", "div", "dl", "dt",
		"figcaption", "figure", "footer", "form", "h1", "h2", "h3",
		"h4", "h5", "h6", "header", "hr", "li", "main", "nav", "ol",
		"p", "pre", "section", "table", "td", "tr", "ul",
	};

	for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
		if (!strcmp(t, tags[i]))
			return true;
	return false;
}

/* HTML requires &amp; style references inside attribute values to be
 * decoded; the raw form must never reach the address bar or a request.
 */
static void decode_attr(char *s)
{
	size_t o = 0;

	for (size_t i = 0; s[i]; ) {
		size_t start;
		wchar_t ch;

		if (s[i] != '&') {
			s[o++] = s[i++];
			continue;
		}
		start = ++i;
		while (s[i] && s[i] != ';' && i - start < 12)
			i++;
		ch = s[i] == ';' && i > start ? entity(s + start, i - start) : 0;
		if (!ch) {
			s[o++] = '&';
			i = start;
			continue;
		}
		if (ch < 0x80)
			s[o++] = (char)ch;
		else if (ch < 0x800) {
			s[o++] = (char)(0xc0 | (ch >> 6));
			s[o++] = (char)(0x80 | (ch & 0x3f));
		} else if (ch < 0x10000) {
			s[o++] = (char)(0xe0 | (ch >> 12));
			s[o++] = (char)(0x80 | ((ch >> 6) & 0x3f));
			s[o++] = (char)(0x80 | (ch & 0x3f));
		} else {
			s[o++] = (char)(0xf0 | (ch >> 18));
			s[o++] = (char)(0x80 | ((ch >> 12) & 0x3f));
			s[o++] = (char)(0x80 | ((ch >> 6) & 0x3f));
			s[o++] = (char)(0x80 | (ch & 0x3f));
		}
		if (s[i] == ';')
			i++;
	}
	s[o] = 0;
}

/* Read one attribute from a single tag, never past its closing '>'. */
static void attr_value(const char *tag, size_t len, const char *key,
		       char *out, size_t cap)
{
	size_t key_len = strlen(key);

	out[0] = 0;
	for (size_t i = 0; i + key_len <= len; i++) {
		size_t j;
		char quote;

		if ((i && (isalnum((unsigned char)tag[i - 1]) || tag[i - 1] == '-')) ||
		    strncasecmp(tag + i, key, key_len))
			continue;
		j = i + key_len;
		while (j < len && (tag[j] == ' ' || tag[j] == '\t' ||
				   tag[j] == '\n' || tag[j] == '\r'))
			j++;
		if (j >= len || tag[j] != '=')
			continue;
		j++;
		while (j < len && (tag[j] == ' ' || tag[j] == '\t' ||
				   tag[j] == '\n' || tag[j] == '\r'))
			j++;
		if (j >= len)
			return;
		if (tag[j] == '"' || tag[j] == '\'') {
			quote = tag[j++];
			while (j < len && tag[j] != quote && strlen(out) < cap - 1) {
				char buf[2] = { tag[j++], 0 };

				strcat(out, buf);
			}
		} else {
			while (j < len && tag[j] != ' ' && tag[j] != '\t' &&
			       strlen(out) < cap - 1) {
				char buf[2] = { tag[j++], 0 };

				strcat(out, buf);
			}
		}
		decode_attr(out);
		return;
	}
}

static void attr_href(const char *tag, size_t len, char *href, size_t cap)
{
	attr_value(tag, len, "href", href, cap);
}

/* A table cell continues the row with a visible column rule. */
static void cell_sep(void)
{
	static const wchar_t sep[] = L" \u2502";

	join_word();
	if (cur_len + 2 < LINE_W) {
		memcpy(cur + cur_len, sep, 2 * sizeof(wchar_t));
		cur_len += 2;
		cur[cur_len] = 0;
	}
}

/* alt= text stands in for an image the text browser cannot draw. */
static void img_text(const char *alt, size_t len)
{
	static const wchar_t head[] = L"[img: ";
	size_t i = 0;

	flush_block();
	cur_len = 0;
	while (head[cur_len] && cur_len < LINE_W - 2)
		cur[cur_len++] = head[cur_len];
	while (i < len && cur_len < LINE_W - 2) {
		wchar_t ch = utf8(alt, &i, len);

		if (ch >= 0x20 && ch != 0x7f)
			cur[cur_len++] = ch;
	}
	if (cur_len < LINE_W - 1)
		cur[cur_len++] = L']';
	cur[cur_len] = 0;
	emit_line();
}

/* Collapse /./, /../ and // in the path of an absolute URL. */
static void normalize(char *u)
{
	char *slash = strstr(u, "://");

	if (!slash)
		return;
	for (int k = 0; k < 8; k++) {
		char *p;

		if ((p = strstr(u, "/./"))) {
			memmove(p, p + 2, strlen(p + 2) + 1);
			continue;
		}
		if ((p = strstr(u, "/../"))) {
			char *q = p - 1;

			while (q > slash + 2 && *q != '/')
				q--;
			if (q > slash + 2)
				memmove(q + 1, p + 4, strlen(p + 4) + 1);
			else
				memmove(p + 1, p + 4, strlen(p + 4) + 1);
			continue;
		}
		if ((p = strstr(u + 8, "//"))) {
			memmove(p, p + 1, strlen(p + 1) + 1);
			continue;
		}
		break;
	}
}

/* Absolute http(s) target for a link or refresh relative to the page. */
static bool resolve(const char *base, const char *ref, char *out, size_t cap)
{
	const char *scheme, *auth, *slash, *last;
	size_t auth_len;

	if (!ref[0] || ref[0] == '#')
		return false;
	if (!strncasecmp(ref, "http://", 7) || !strncasecmp(ref, "https://", 8)) {
		if (strlen(ref) >= cap)
			return false;
		snprintf(out, cap, "%s", ref);
		normalize(out);
		return true;
	}
	scheme = strstr(base, "://");
	if (!scheme)
		return false;
	if (!strncmp(ref, "//", 2)) {
		size_t n = (size_t)(scheme - base) + 3;

		if (n >= cap || strlen(ref + 2) + n >= cap)
			return false;
		memcpy(out, base, n);
		snprintf(out + n, cap - n, "%s", ref + 2);
		normalize(out);
		return true;
	}
	auth = scheme + 3;
	slash = strchr(auth, '/');
	auth_len = slash ? (size_t)(slash - base) : strlen(base);
	if (ref[0] == '/') {
		if (auth_len + strlen(ref) >= cap)
			return false;
		memcpy(out, base, auth_len);
		snprintf(out + auth_len, cap - auth_len, "%s", ref);
	} else {
		last = slash ? strrchr(slash, '/') : NULL;
		if (last) {
			size_t dir = (size_t)(last - base) + 1;

			if (dir + strlen(ref) >= cap)
				return false;
			memcpy(out, base, dir);
			snprintf(out + dir, cap - dir, "%s", ref);
		} else {
			if (auth_len + 1 + strlen(ref) >= cap)
				return false;
			memcpy(out, base, auth_len);
			snprintf(out + auth_len, cap - auth_len, "/%s", ref);
		}
	}
	normalize(out);
	return true;
}

static void parse(void)
{
	char href[HREF_CAP] = { 0 };
	size_t i = 0, n;

	/* A NUL in the stream means the rest is not text. */
	n = strnlen(raw, have);
	used = 0;
	top = 0;
	clipped = false;
	title_used = false;
	skip = false;
	word_len = cur_len = 0;
	cur_kind = 0;
	cur_from = -1;
	link_depth = 0;
	list_depth = 0;
	cells = 0;
	while (i < n && used < LINE_CAP) {
		if (raw[i] == '<') {
			char t[24];
			size_t tn = 0;
			bool closing;

			if (i + 3 < n && !memcmp(raw + i, "<!--", 4)) {
				i += 4;
				while (i + 2 < n && memcmp(raw + i, "-->", 3))
					i++;
				i = i + 2 < n ? i + 3 : n;
				continue;
			}
			i++;
			if (i >= n)
				break;
			closing = raw[i] == '/';
			if (closing)
				i++;
			while (i < n && tn < sizeof(t) - 1 &&
			       (isalnum((unsigned char)raw[i]) || raw[i] == '-'))
				t[tn++] = (char)tolower((unsigned char)raw[i++]);
			t[tn] = 0;
			if (!tn) { /* <!doctype and friends */
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (skip) {
				if (closing && (!strcmp(t, "script") || !strcmp(t, "style") ||
						!strcmp(t, "svg") ||
						!strcmp(t, "template")))
					skip = false;
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (!closing && (!strcmp(t, "script") || !strcmp(t, "style") ||
					 !strcmp(t, "svg") ||
					 !strcmp(t, "template"))) {
				skip = true;
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (!closing && !strcmp(t, "img")) {
				size_t tag_start = i;
				char alt[80] = { 0 };

				while (i < n && raw[i] != '>')
					i++;
				attr_value(raw + tag_start, i - tag_start, "alt",
					   alt, sizeof(alt));
				if (i < n)
					i++;
				if (alt[0])
					img_text(alt, strlen(alt));
				continue;
			}
			if (!closing && !strcmp(t, "meta")) {
				size_t tag_start = i;
				char equiv[16] = { 0 }, content[HREF_CAP] = { 0 };

				while (i < n && raw[i] != '>')
					i++;
				attr_value(raw + tag_start, i - tag_start, "http-equiv",
					   equiv, sizeof(equiv));
				if (!strcasecmp(equiv, "refresh") && !refresh_url[0]) {
					char *mark;

					attr_value(raw + tag_start, i - tag_start, "content",
						   content, sizeof(content));
					mark = strcasestr(content, "url=");
					if (mark) {
						char *u = mark + 4;
						size_t m;

						while (*u == ' ' || *u == '"' || *u == '\'')
							u++;
						snprintf(refresh_url, sizeof(refresh_url),
							 "%s", u);
						m = strlen(refresh_url);
						while (m && (refresh_url[m - 1] == '"' ||
							     refresh_url[m - 1] == '\'' ||
							     refresh_url[m - 1] == ' '))
							refresh_url[--m] = 0;
					}
				}
				if (i < n)
					i++;
				continue;
			}
			if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) {
				int level = t[1] - '0';

				if (!closing) {
					flush_block();
					blank();
					cur_kind = level;
					if (level <= 2 && cur_len < LINE_W - 2) {
						cur[0] = L'\u00bb';
						cur_len = 1;
						cur[1] = 0;
					}
				} else {
					if (cur_len == 1 && cur[0] == L'\u00bb' && !word_len)
						cur_len = 0;
					flush_block();
					blank();
					cur_kind = 0;
				}
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (!strcmp(t, "a") && !closing) {
				size_t tag_start = i;

				link_depth++;
				while (i < n && raw[i] != '>')
					i++;
				attr_href(raw + tag_start, i - tag_start, href,
					  sizeof(href));
				if (i < n)
					i++;
				continue;
			}
			if (!strcmp(t, "a") && closing) {
				char abs[HREF_CAP];

				if (href[0] && resolve(current, href, abs, sizeof(abs)))
					snprintf(href, sizeof(href), "%s", abs);
				link_target(href);
				if (link_depth)
					link_depth--;
				href[0] = 0;
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (!strcmp(t, "title")) {
				if (closing) {
					flush_block();
					if (!title_used && used && page[used - 1][0]) {
						title_used = true;
						if (used < LINE_CAP) {
							page[used][0] = 0;
							line_from[used] = -1;
							used++;
						}
					}
					cur_len = 0;
				}
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (closing && (!strcmp(t, "body") || !strcmp(t, "html"))) {
				flush_block();
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (!strcmp(t, "br")) {
				flush_block();
				while (i < n && raw[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			if (block_tag(t)) {
				if (!strcmp(t, "ul") || !strcmp(t, "ol")) {
					if (!closing && list_depth < 4) {
						list_depth++;
						list_kind[list_depth] = t[0] == 'o' ? 2 : 1;
						ol_count[list_depth] = 0;
					} else if (closing && list_depth)
						list_depth--;
					flush_block();
				} else if (!strcmp(t, "li") && !closing)
					bullet();
				else if (!strcmp(t, "td") || !strcmp(t, "th")) {
					if (!closing && cells++)
						cell_sep();
				} else {
					if (!strcmp(t, "tr"))
						cells = 0;
					flush_block();
					blank();
				}
			}
			while (i < n && raw[i] != '>')
				i++;
			if (i < n)
				i++;
			continue;
		}
		if (skip) { /* script and style bodies are not text */
			i++;
			continue;
		}
		if (raw[i] == '&') {
			entity_text(raw, &i, n);
			continue;
		}
		{
			wchar_t ch = utf8(raw, &i, n);

			if (ch >= 0x20 && ch != 0x7f)
				put(ch);
		}
	}
	join_word();
	emit_line();
	clipped |= used >= LINE_CAP;
}

/* --- fetch -------------------------------------------------------------- */

static void reap_child(void)
{
	if (child > 0 && waitpid(child, &child_status, WNOHANG) == child)
		child = 0;
}

static void stop_fetch(void)
{
	if (fetch >= 0) {
		close(fetch);
		fetch = -1;
	}
	if (child > 0) {
		if (waitpid(child, &child_status, WNOHANG) == 0) {
			kill(child, SIGKILL);
			waitpid(child, &child_status, 0);
		}
		child = 0;
	}
}

static void finish(bool capped)
{
	bool failed;

	if (capped)
		clipped = true;
	reap_child();
	/* A fetch that never produced text must say so only when wget itself
	 * ended cleanly; a refused connection or a killed child is a load
	 * failure, not an empty page. */
	failed = child == 0 && child_status >= 0 &&
		 !(WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);
	parse();
	loading = false;
	if (!used) {
		state = WEB_FAIL;
		fail = failed ? WHY_LOAD : WHY_EMPTY;
	} else {
		state = WEB_OK;
	}
	/* Follow one meta refresh per hop, then retry a scheme-less
	 * address over plain http when https failed. */
	if (refresh_url[0] && refresh_hops < 3) {
		char target[HREF_CAP];

		if (resolve(current, refresh_url, target, sizeof(target))) {
			refresh_hops++;
			refresh_url[0] = 0;
			if (strcmp(target, current)) {
				size_t len = strlen(target);

				snprintf(current, sizeof(current), "%s", target);
				if (len <= ADDR_CAP)
					snprintf(address, sizeof(address), "%s", target);
				start(target);
				return;
			}
		} else {
			refresh_url[0] = 0;
		}
	}
	if (state == WEB_FAIL && fail == WHY_LOAD && retry_http) {
		char url[ADDR_CAP + 16];

		retry_http = false;
		snprintf(url, sizeof(url), "http://%s", bare);
		snprintf(current, sizeof(current), "%s", url);
		start(url);
		return;
	}
}

static void start(const char *url)
{
	int pipefd[2];

	stop_fetch();
	if (pipe2(pipefd, O_CLOEXEC)) {
		state = WEB_FAIL;
		fail = WHY_LOAD;
		loading = false;
		return;
	}
	child = fork();
	if (!child) {
		gid_t id = 1001;
		char *const env[] = { "PATH=/bin", "HOME=/", NULL };

		close(pipefd[0]);
		dup2(pipefd[1], 1);
		close(pipefd[1]);
		/* Not the interactive guest and never root: the page fetch
		 * gets no more rights than a desktop client. */
		if (setgroups(1, &id) || setgid(id) || setuid(id))
			_exit(126);
		execle("/bin/wget", "wget", "-q", "-T", "15",
		       "-U", "Mozilla/5.0 (X11; Linux x86_64) MiniLinux/1.0",
		       "-O", "-", url, (char *)NULL, env);
		_exit(127);
	}
	close(pipefd[1]);
	if (child < 0) {
		close(pipefd[0]);
		state = WEB_FAIL;
		fail = WHY_LOAD;
		loading = false;
		return;
	}
	fetch = pipefd[0];
	fcntl(fetch, F_SETFL, fcntl(fetch, F_GETFL) | O_NONBLOCK);
	have = 0;
	used = 0;
	top = 0;
	clipped = false;
	refresh_url[0] = 0;
	child_status = -1;
	clock_gettime(CLOCK_MONOTONIC, &started);
	loading = true;
	state = WEB_LOAD;
}

static void go(void)
{
	char url[ADDR_CAP + 16];

	if (!address[0])
		return;
	refresh_hops = 0;
	if (strchr(address, ' ') || strchr(address, '\t') || strchr(address, '"')) {
		state = WEB_FAIL;
		fail = WHY_ADDRESS;
		loading = false;
		return;
	}
	if (strncasecmp(address, "http://", 7) &&
	    strncasecmp(address, "https://", 8)) {
		if (strstr(address, "://")) {
			state = WEB_FAIL;
			fail = WHY_ADDRESS;
			loading = false;
			return;
		}
		snprintf(url, sizeof(url), "https://%s", address);
		snprintf(bare, sizeof(bare), "%s", address);
		retry_http = true;
	} else {
		snprintf(url, sizeof(url), "%s", address);
		retry_http = false;
	}
	snprintf(current, sizeof(current), "%s", url);
	start(url);
}

/* --- input -------------------------------------------------------------- */

void web_key(int key, int mods)
{
	(void)mods;
	switch (key) {
	case GLFW_KEY_ENTER:
		go();
		break;
	case GLFW_KEY_BACKSPACE:
		if (address[0]) {
			size_t n = strlen(address);

			while (n && ((unsigned char)address[n - 1] & 0xc0) == 0x80)
				n--;
			if (n)
				n--;
			address[n] = 0;
		}
		break;
	case GLFW_KEY_F5:
		if (current[0])
			start(current);
		else
			go();
		break;
	case GLFW_KEY_UP:
		web_scroll(3);
		break;
	case GLFW_KEY_DOWN:
		web_scroll(-3);
		break;
	case GLFW_KEY_PAGE_UP:
		web_scroll(VISIBLE);
		break;
	case GLFW_KEY_PAGE_DOWN:
		web_scroll(-VISIBLE);
		break;
	case GLFW_KEY_HOME:
		top = 0;
		break;
	case GLFW_KEY_END:
		top = max_top();
		break;
	default:
		break;
	}
}

void web_char(wchar_t ch)
{
	size_t n = strlen(address);
	int bytes;

	if (ch < 0x20 || ch == 0x7f)
		return;
	if (ch < 0x80)
		bytes = 1;
	else if (ch < 0x800)
		bytes = 2;
	else if (ch < 0x10000)
		bytes = 3;
	else
		bytes = 4;
	if (n + bytes > ADDR_CAP)
		return;
	if (bytes == 1) {
		address[n] = (char)ch;
		address[n + 1] = 0;
	} else {
		static const unsigned char mask[] = { 0, 0xc0, 0xe0, 0xf0 };
		int at = bytes;

		while (at > 1) {
			address[n + at - 1] = (char)(0x80 | (ch & 0x3f));
			ch >>= 6;
			at--;
		}
		address[n] = (char)(mask[bytes] | ch);
		address[n + bytes] = 0;
	}
}

void web_scroll(int steps)
{
	top -= steps;
	clamp();
}

/* Follow the bracketed address on the clicked line, if any. */
static bool follow_link(const wchar_t *line)
{
	char url[ADDR_CAP + 1];
	int open = -1, close = -1, n = 0;

	for (int i = 0; line[i]; i++) {
		if (line[i] == L'[')
			open = i;
		else if (line[i] == L']' && open >= 0)
			close = i;
	}
	if (open < 0 || close <= open)
		return false;
	for (int i = open + 1; i < close && n < ADDR_CAP; i++)
		url[n++] = line[i] < 0x80 ? (char)line[i] : '?';
	url[n] = 0;
	if (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8))
		return false;
	snprintf(address, sizeof(address), "%s", url);
	go();
	return true;
}

void web_click(int x, int y)
{
	struct rect a = RECT(0, 0, WEB_W, WEB_H);
	struct rect view = view_of(a);

	if (contains(go_of(a), x, y))
		go();
	else if (contains(up_of(a), x, y))
		web_scroll(VISIBLE);
	else if (contains(down_of(a), x, y))
		web_scroll(-VISIBLE);
	else if (contains(view, x, y)) {
		if (x >= view.x + view.w - 14 && used > VISIBLE) {
			int range = view.h - 8;

			if (range > 0) {
				top = (int)((long)(y - view.y - 4) * max_top() / range);
				clamp();
			}
		} else {
			int i = top + (y - view.y - 14 + LINE_H / 2) / LINE_H;

			if (y >= view.y && i >= 0 && i < used && follow_link(page[i]))
				return;
			if (y < view.y + view.h / 2)
				web_scroll(VISIBLE);
			else
				web_scroll(-VISIBLE);
		}
	}
}

/* --- pipe and display --------------------------------------------------- */

int web_fd(void)
{
	return fetch;
}

bool web_read(void)
{
	if (fetch < 0) {
		reap_child();
		return false;
	}
	for (;;) {
		ssize_t n;

		if (have == RAW_CAP) {
			close(fetch);
			fetch = -1;
			if (child > 0) {
				kill(child, SIGKILL);
				waitpid(child, NULL, 0);
				child = 0;
			}
			finish(true);
			return true;
		}
		n = read(fetch, raw + have, RAW_CAP - have);

		if (n > 0) {
			have += (size_t)n;
			continue;
		}
		if (n == 0) {
			close(fetch);
			fetch = -1;
			finish(false);
			return true;
		}
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return false;
		close(fetch);
		fetch = -1;
		finish(false);
		return true;
	}
}

void web_close(void)
{
	stop_fetch();
	loading = false;
	retry_http = false;
	refresh_url[0] = 0;
	refresh_hops = 0;
	/* The next visit opens on the hint screen, not the old page. */
	state = WEB_IDLE;
	fail = 0;
}

/* A frame-driven watchdog: web_read only runs when the pipe signals, so a
 * child that hangs while keeping it open would never be reaped by read.
 * The limit is well above wget's own 15s connect/read timers. */
bool web_tick(void)
{
	struct timespec now;

	if (!loading)
		return false;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (now.tv_sec - started.tv_sec < 18)
		return false;
	stop_fetch();
	finish(false);
	return true;
}

void web_draw(struct rect area)
{
	struct rect go = go_of(area), up = up_of(area), down = down_of(area);
	struct rect view = view_of(area);
	uint32_t fg;
	const wchar_t *status;
	uint32_t color = GRAY;
	int first, last;

	clamp();
	/* A partial redraw keeps the old frame; repaint the chrome so the
	 * previous status and address never show through the new ones. */
	paint_bg(RECT(area.x + 1, area.y + 1, area.w - 2, area.h - STATUS_H - 1),
		 0, CARD, area.y - 52, area.h + 52);
	paint_bg(RECT(area.x + 12, area.y + area.h - STATUS_H, area.w - 24,
		      STATUS_H - 3), 0, CARD, area.y - 52, area.h + 52);
	fg = button_box(up, 9, NORMAL_BUTTON);
	icon(UP, up.x + up.w / 2, up.y + up.h / 2, fg);
	fg = button_box(down, 9, NORMAL_BUTTON);
	icon(DOWN, down.x + down.w / 2, down.y + down.h / 2, fg);
	button_label(go, 9, NORMAL_BUTTON, BODY, tr(UI_PAGE_GO));
	value(SMALL, area.x + 12, area.y + 23, up.x - area.x - 20, INK,
	      address, true);

	box(view, 8, PAPER);
	first = top;
	last = top + VISIBLE < used ? top + VISIBLE : used;
	for (int i = first; i < last; i++) {
		int vy = view.y + 14 + LINE_H * (i - top);

		if (line_from[i] > 0) {
			wchar_t head[LINE_W];
			int cut = line_from[i];

			wcsncpy(head, page[i], (size_t)cut);
			head[cut] = 0;
			text(SMALL, view.x + 8, vy, INK, L"%ls", head);
			text(SMALL, view.x + 8 + text_width(SMALL, head), vy, BLUE,
			     L"%ls", page[i] + cut);
		} else if (line_from[i] == 0) {
			text(SMALL, view.x + 8, vy, BLUE, L"%ls", page[i]);
		} else {
			text(SMALL, view.x + 8, vy, INK, L"%ls", page[i]);
		}
	}
	if (used > VISIBLE) {
		struct rect track = RECT(view.x + view.w - 10, view.y + 4, 6,
					 view.h - 8);
		int thumb = track.h * VISIBLE / used, y;

		if (thumb < 12)
			thumb = 12;
		y = track.y + (track.h - thumb) * top / max_top();
		box(track, 3, MIST);
		box(RECT(track.x, y, track.w, thumb), 3, BLUE);
	}

	if (loading) {
		status = tr(UI_PAGE_LOADING);
		color = BLUE;
	} else if (state == WEB_FAIL && fail == WHY_ADDRESS) {
		status = tr(UI_PAGE_ADDRESS);
		color = RED;
	} else if (state == WEB_FAIL && fail == WHY_EMPTY) {
		status = tr(UI_PAGE_EMPTY);
		color = RED;
	} else if (state == WEB_FAIL) {
		status = tr(UI_PAGE_FAILED);
		color = RED;
	} else if (clipped) {
		status = tr(UI_PAGE_LONG);
	} else if (state == WEB_OK && used) {
		/* Loaded: leave the status bar quiet instead of a standing
		 * hint under the page. */
		status = L"";
	} else {
		status = tr(UI_PAGE_HINT);
	}
	text(SMALL, area.x + 12, area.y + area.h - 15, color, L"%ls", status);
}
