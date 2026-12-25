// SPDX-License-Identifier: GPL-2.0-only
/* The desktop browser fetches one HTTP(S) document at a time. The window
 * service runs a short-lived wget with dropped privileges and a bounded
 * pipe. The markup becomes a small DOM tree; a CSS subset (style sheets,
 * inline style, inheritance and a cascade) drives a line layout that keeps
 * the site's colours, sizes and alignment. Scripts are captured for the
 * JS engine but not executed yet.
 */
#define _GNU_SOURCE
#include "web.h"
#include "desktop.h"
#include "draw.h"
#include "quickjs.h"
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

/* Accept the whole document: a truncated fetch means the browser
 * refused data the site already sent. */
#define RAW_CAP (4 * 1024 * 1024)
#define LINE_CAP 512
#define LINE_W 96
#define ADDR_CAP 160
#define HREF_CAP 120
#define PAD 10
#define ADDR_H 46
#define STATUS_H 26
#define BTN_H 32
/* Content width in layout units: view minus left pad, gap and scrollbar.
 * The area is not fixed: fullscreen grows the window to the whole screen. */
#define SCROLL_STEP 22
static int cur_w = WEB_W, cur_h = WEB_H;
static int laid_w = WEB_W;
static bool full;

static int text_w(void)
{
	return cur_w - 2 * PAD - 22;
}

static int view_h(void)
{
	return full ? cur_h - 2 * PAD : cur_h - ADDR_H - STATUS_H;
}

static int visible_lines(void)
{
	return view_h() / SCROLL_STEP;
}

#define NODE_CAP 40000
#define RULE_CAP 2048
#define DECL_CAP 16384
#define DECOR_CAP 768
#define WIDGET_CAP 256
#define DEPTH_CAP 96
#define BLOCK_CAP 32
#define ARENA_CHUNK (256 * 1024)
#define ARENA_LIMIT (48 * 1024 * 1024)

enum { WEB_IDLE, WEB_LOAD, WEB_OK, WEB_FAIL };
/* fail: 1 address, 2 load, 3 no text */
enum { WHY_ADDRESS, WHY_LOAD, WHY_EMPTY };
enum { W_TEXT, W_BUTTON };

static char raw[RAW_CAP];
static size_t have;
static int state, fail;
static bool loading, clipped;
static char address[ADDR_CAP + 1];
static char current[ADDR_CAP + 16];
static int fetch = -1;
static pid_t child;
static int child_status = -1;
static struct timespec started;
static int top;

static char refresh_url[HREF_CAP];
static int refresh_hops;
static bool retry_http;
static char bare[ADDR_CAP + 1];

static void start(const char *url);

/* --- forward declarations ----------------------------------------------- */

struct node;
struct style;

static wchar_t entity(const char *name, size_t len);
static void clamp_top(void);
static int max_top(void);
static struct rect view_of(struct rect a);
static struct rect go_of(struct rect a);
static struct rect up_of(struct rect a);
static struct rect down_of(struct rect a);
static struct rect full_of(struct rect a);
static void walk(struct node *n, const struct style *parent, int wrap);
static void collect_sheet(const char *body, size_t n);

/* --- arena -------------------------------------------------------------- */

static char *arena_head;
static size_t arena_used, arena_total;
static char **arena_blocks;
static size_t arena_nblocks, arena_blocks_cap;

static void arena_reset(void)
{
	for (size_t i = 0; i < arena_nblocks; i++)
		free(arena_blocks[i]);
	arena_nblocks = 0;
	arena_used = 0;
	arena_total = 0;
	arena_head = NULL;
}

static void *arena_alloc(size_t n)
{
	char *p;

	n = (n + 7) & ~(size_t)7;
	if (!n)
		n = 8;
	if (arena_head && arena_used + n <= ARENA_CHUNK) {
		p = arena_head + arena_used;
		arena_used += n;
		return p;
	}
	if (arena_total + n > ARENA_LIMIT)
		return NULL;
	if (arena_nblocks == arena_blocks_cap) {
		size_t cap = arena_blocks_cap ? arena_blocks_cap * 2 : 64;
		char **next = realloc(arena_blocks, cap * sizeof(*next));

		if (!next)
			return NULL;
		arena_blocks = next;
		arena_blocks_cap = cap;
	}
	p = malloc(ARENA_CHUNK < n ? n : ARENA_CHUNK);
	if (!p)
		return NULL;
	arena_blocks[arena_nblocks++] = p;
	arena_used = 0;
	arena_total += ARENA_CHUNK < n ? n : ARENA_CHUNK;
	arena_used = n;
	return p;
}

static char *arena_str(const char *s, size_t n)
{
	char *p = arena_alloc(n + 1);

	if (!p)
		return NULL;
	memcpy(p, s, n);
	p[n] = 0;
	return p;
}

/* --- styles and nodes --------------------------------------------------- */

/* Computed style. Length unit: 0 px, 1 em, 2 %, 3 unitless. */
struct style {
	uint32_t color, bg, border_c;
	short size, weight, align, display;
	short under, mono, has_bg, has_border;
	short margin[4], padding[4];
	short border_w, width, height, list, line_h;
	char unit_w, unit_h;
};

struct attr {
	const char *key;
	const char *val;
};

struct node {
	const char *tag;	/* NULL: text node */
	wchar_t *text;		/* decoded text for text nodes */
	char *raw;		/* raw body of style/script */
	struct attr *attrs;
	int nattr;
	struct node *first, *last, *next, *parent;
	struct style st;
	/* Inline style appended by page scripts; applied after the sheet. */
	char js_css[192];
};

static struct node *doc;
static int node_count, css_order;

/* --- html text decoding ------------------------------------------------- */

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
	static const struct {
		const char *name;
		wchar_t ch;
	} table[] = {
		{ "amp", L'&' },   { "apos", L'\'' }, { "bull", L'•' },
		{ "copy", L'©' },  { "deg", L'°' },   { "divide", L'÷' },
		{ "gt", L'>' },     { "hellip", L'…' }, { "laquo", L'«' },
		{ "ldquo", L'“' },  { "larr", L'←' },  { "lt", L'<' },
		{ "mdash", L'—' },  { "middot", L'·' }, { "nbsp", L' ' },
		{ "ndash", L'–' },  { "quot", L'"' },  { "raquo", L'»' },
		{ "rdquo", L'”' },  { "reg", L'®' },   { "rsquo", L'’' },
		{ "rarr", L'→' },   { "times", L'×' }, { "trade", L'™' },
	};

	for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		if (!strcmp(table[i].name, key))
			return table[i].ch;
	return 0;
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

static wchar_t *decode_text(const char *s, size_t n, size_t *out_len)
{
	wchar_t *buf = arena_alloc((n + 1) * sizeof(wchar_t));
	size_t o = 0, i = 0;

	if (!buf) {
		clipped = true;
		if (out_len)
			*out_len = 0;
		return NULL;
	}
	while (i < n) {
		if (s[i] == '&') {
			size_t start = ++i;

			while (i < n && s[i] != ';' && i - start < 12)
				i++;
			if (i < n && s[i] == ';' && i > start) {
				wchar_t ch = entity(s + start, i - start);

				i++;
				if (ch) {
					buf[o++] = ch;
					continue;
				}
			}
			buf[o++] = L'&';
			i = start;
			continue;
		}
		{
			wchar_t ch = utf8(s, &i, n);

			if (ch >= 0x20 && ch != 0x7f)
				buf[o++] = ch;
			else if (ch == L'\n' || ch == L'\t')
				buf[o++] = L' ';
		}
	}
	buf[o] = 0;
	if (out_len)
		*out_len = o;
	return buf;
}

/* --- DOM construction --------------------------------------------------- */

static const char *const void_tags[] = {
	"area", "base", "br", "col", "embed", "hr", "img", "input", "link",
	"meta", "param", "source", "track", "wbr",
};

static bool is_void(const char *t)
{
	for (size_t i = 0; i < sizeof(void_tags) / sizeof(void_tags[0]); i++)
		if (!strcmp(t, void_tags[i]))
			return true;
	return false;
}

static const char *const hide_tags[] = {
	"head", "title", "style", "script", "meta", "link", "svg", "template",
};

static bool is_hidden(const char *t)
{
	for (size_t i = 0; i < sizeof(hide_tags) / sizeof(hide_tags[0]); i++)
		if (!strcmp(t, hide_tags[i]))
			return true;
	return false;
}

static const char *attr_get(const struct node *n, const char *key)
{
	for (int i = 0; i < n->nattr; i++)
		if (!strcasecmp(n->attrs[i].key, key))
			return n->attrs[i].val;
	return NULL;
}

static struct node *new_node(const char *tag, bool text)
{
	struct node *n;

	if (node_count >= NODE_CAP) {
		clipped = true;
		return NULL;
	}
	n = arena_alloc(sizeof(*n));
	if (!n) {
		clipped = true;
		return NULL;
	}
	memset(n, 0, sizeof(*n));
	n->tag = text ? NULL : tag;
	node_count++;
	return n;
}

static void append_child(struct node *parent, struct node *child)
{
	child->parent = parent;
	if (parent->last)
		parent->last->next = child;
	else
		parent->first = child;
	parent->last = child;
}

static void parse_attrs(const char *tag, size_t len, struct node *n)
{
	size_t i = 0;
	int cap = 0;

	while (i < len) {
		size_t kstart, klen;
		char key[48];
		const char *val = "";

		while (i < len && (isspace((unsigned char)tag[i]) || tag[i] == '/'))
			i++;
		if (i >= len)
			break;
		kstart = i;
		while (i < len && (isalnum((unsigned char)tag[i]) ||
				    tag[i] == '-' || tag[i] == '_' ||
				    tag[i] == ':'))
			i++;
		klen = i - kstart;
		if (!klen || klen >= sizeof(key)) {
			while (i < len && tag[i] != ' ' && tag[i] != '\t' &&
			       tag[i] != '\n' && tag[i] != '\r')
				i++;
			continue;
		}
		memcpy(key, tag + kstart, klen);
		key[klen] = 0;
		while (i < len && isspace((unsigned char)tag[i]))
			i++;
		if (i < len && tag[i] == '=') {
			char buf[512];
			size_t o = 0;

			i++;
			while (i < len && isspace((unsigned char)tag[i]))
				i++;
			if (i < len && (tag[i] == '"' || tag[i] == '\'')) {
				char q = tag[i++];

				while (i < len && tag[i] != q && o < sizeof(buf) - 1)
					buf[o++] = tag[i++];
				if (i < len)
					i++;
			} else {
				while (i < len && !isspace((unsigned char)tag[i]) &&
				       tag[i] != '>' && o < sizeof(buf) - 1)
					buf[o++] = tag[i++];
			}
			buf[o] = 0;
			decode_attr(buf);
			val = arena_str(buf, strlen(buf));
			if (!val) {
				clipped = true;
				return;
			}
		}
		if (n->nattr >= 48)
			continue;
		if (n->nattr == cap) {
			int ncap = cap ? cap * 2 : 6;
			struct attr *next = arena_alloc((size_t)ncap * sizeof(*next));

			if (!next) {
				clipped = true;
				return;
			}
			if (n->attrs)
				memcpy(next, n->attrs, (size_t)n->nattr * sizeof(*next));
			n->attrs = next;
			cap = ncap;
		}
		{
			char *store = arena_str(key, klen);

			if (!store) {
				clipped = true;
				return;
			}
			n->attrs[n->nattr].key = store;
			n->attrs[n->nattr].val = val;
			n->nattr++;
		}
	}
}

/* --- CSS values --------------------------------------------------------- */

static bool parse_color(const char *s, size_t n, uint32_t *out)
{
	char key[48];

	if (!n || n >= sizeof(key))
		return false;
	memcpy(key, s, n);
	key[n] = 0;
	while (n && isspace((unsigned char)key[--n]))
		key[n] = 0;
	if (key[0] == '#') {
		char *end;
		unsigned long v;
		size_t d = strlen(key + 1);

		if (d != 3 && d != 6)
			return false;
		v = strtoul(key + 1, &end, 16);
		if (*end)
			return false;
		if (d == 3)
			v = ((v >> 8 & 0xf) * 0x11) << 16 |
			    ((v >> 4 & 0xf) * 0x11) << 8 | (v & 0xf) * 0x11;
		*out = (uint32_t)v;
		return true;
	}
	if (!strncasecmp(key, "rgb(", 4)) {
		int c[3] = { 0, 0, 0 }, k = 0;
		const char *p = key + 4;

		while (*p && k < 3) {
			char *end;
			long v = strtol(p, &end, 10);

			if (end == p)
				break;
			c[k++] = v < 0 ? 0 : v > 255 ? 255 : (int)v;
			p = end;
			while (*p && *p != ',' && *p != ')')
				p++;
			if (*p == ',')
				p++;
		}
		if (k != 3)
			return false;
		*out = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | (uint32_t)c[2];
		return true;
	}
	if (!strcasecmp(key, "transparent")) {
		*out = 0;
		return true;
	}
	static const struct {
		const char *name;
		uint32_t rgb;
	} named[] = {
		{ "black", 0x000000 }, { "white", 0xffffff }, { "red", 0xff0000 },
		{ "green", 0x008000 }, { "lime", 0x00ff00 }, { "blue", 0x0000ff },
		{ "yellow", 0xffff00 }, { "cyan", 0x00ffff }, { "aqua", 0x00ffff },
		{ "magenta", 0xff00ff }, { "fuchsia", 0xff00ff }, { "gray", 0x808080 },
		{ "grey", 0x808080 }, { "silver", 0xc0c0c0 }, { "maroon", 0x800000 },
		{ "olive", 0x808000 }, { "navy", 0x000080 }, { "purple", 0x800080 },
		{ "teal", 0x008080 }, { "orange", 0xffa500 }, { "pink", 0xffc0cb },
		{ "brown", 0xa52a2a }, { "gold", 0xffd700 }, { "indigo", 0x4b0080 },
		{ "violet", 0xee82ee }, { "khaki", 0xf0e68c }, { "salmon", 0xfa8072 },
		{ "tomato", 0xff6347 }, { "turquoise", 0x40e0d0 }, { "beige", 0xf5f5dc },
	};

	for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++)
		if (!strcasecmp(key, named[i].name)) {
			*out = named[i].rgb;
			return true;
		}
	return false;
}

enum {
	P_COLOR, P_BG, P_FSIZE, P_FWEIGHT, P_ALIGN, P_DECOR, P_DISPLAY,
	P_MTOP, P_MRIGHT, P_MBOT, P_MLEFT, P_PTOP, P_PRIGHT, P_PBOT, P_PLEFT,
	P_BWIDTH, P_BCOLOR, P_WIDTH, P_HEIGHT, P_LIST, P_LHEIGHT, P_MONO,
	P_COUNT
};
enum { U_PX, U_EM, U_PCT, U_NUM };

struct decl {
	unsigned char prop, unit, kw;
	short v;
	uint32_t col;
};

static struct decl decls[DECL_CAP];
static int ndecls;

/* Parse one length token into the declaration. */
static bool parse_len(const char *s, struct decl *d)
{
	char *end;
	long v;

	while (*s && isspace((unsigned char)*s))
		s++;
	if (!*s)
		return false;
	if (!strncasecmp(s, "calc(", 5))
		s += 5;
	v = strtol(s, &end, 10);
	if (end == s)
		return false;
	d->v = (short)(v < -4000 ? -4000 : v > 4000 ? 4000 : v);
	if (*end == 'e' || *end == 'E')
		d->unit = U_EM;
	else if (*end == '%')
		d->unit = U_PCT;
	else if (*end && !isspace((unsigned char)*end))
		d->unit = U_NUM;
	else
		d->unit = U_PX;
	return true;
}

/* Split a shorthand into up to four sides and parse each value. */
static void parse_sides(const char *val, int base_prop, const int *order)
{
	const char *p = val;
	int side = 0;
	struct decl parts[4];
	int np = 0;

	while (side < 4) {
		char tok[64];
		size_t q = 0;
		struct decl d;

		while (*p && isspace((unsigned char)*p))
			p++;
		if (!*p)
			break;
		while (*p && !isspace((unsigned char)*p) && q < sizeof(tok) - 1)
			tok[q++] = *p++;
		tok[q] = 0;
		memset(&d, 0, sizeof(d));
		if (parse_len(tok, &d))
			parts[np++] = d;
		side++;
	}
	for (int i = 0; i < np && ndecls < DECL_CAP; i++) {
		struct decl d = parts[i];

		d.prop = (unsigned char)(base_prop + order[i]);
		decls[ndecls++] = d;
	}
}

static int kw_display(const char *s)
{
	if (!strcasecmp(s, "none"))
		return 0;
	if (!strcasecmp(s, "block"))
		return 1;
	if (!strcasecmp(s, "inline"))
		return 2;
	if (!strcasecmp(s, "inline-block"))
		return 3;
	return -1;
}

static bool parse_declarations(const char *s, size_t n, int *d0, int *nd)
{
	size_t i = 0;
	int start = ndecls;
	static const int morder[] = { 0, 1, 2, 3 };	/* top right bottom left */

	while (i < n && ndecls < DECL_CAP) {
		char prop[40], val[256];
		size_t o = 0;
		struct decl d;

		while (i < n && (isspace((unsigned char)s[i]) || s[i] == ';'))
			i++;
		if (i >= n)
			break;
		while (i < n && s[i] != ':' && s[i] != ';' && o < sizeof(prop) - 1)
			prop[o++] = (char)tolower((unsigned char)s[i++]);
		prop[o] = 0;
		while (i < n && isspace((unsigned char)s[i]))
			i++;
		if (i >= n || s[i] != ':') {
			while (i < n && s[i] != ';')
				i++;
			continue;
		}
		i++;
		while (i < n && isspace((unsigned char)s[i]))
			i++;
		o = 0;
		while (i < n && s[i] != ';' && o < sizeof(val) - 1)
			val[o++] = s[i++];
		val[o] = 0;
		while (o && isspace((unsigned char)val[o - 1]))
			val[--o] = 0;
		{
			char *imp = strstr(val, "!important");

			if (imp && imp > val) {
				imp--;
				while (imp > val && isspace((unsigned char)*imp))
					imp--;
				*++imp = 0;
				o = strlen(val);
			}
		}
		memset(&d, 0, sizeof(d));
		d.unit = U_PX;
		if (!strcmp(prop, "color")) {
			if (parse_color(val, o, &d.col)) {
				d.prop = P_COLOR;
				goto store;
			}
		} else if (!strcmp(prop, "background-color")) {
			if (parse_color(val, o, &d.col)) {
				d.prop = P_BG;
				goto store;
			}
		} else if (!strcmp(prop, "background")) {
			char first[64];
			size_t q = 0;
			const char *p = val;

			while (*p && !isspace((unsigned char)*p) && q < sizeof(first) - 1)
				first[q++] = *p++;
			first[q] = 0;
			if (parse_color(first, q, &d.col)) {
				d.prop = P_BG;
				goto store;
			}
		} else if (!strcmp(prop, "font-size")) {
			d.prop = P_FSIZE;
			if (parse_len(val, &d)) {
				if (d.unit == U_NUM)
					d.unit = U_PX;
				goto store;
			}
		} else if (!strcmp(prop, "font-weight")) {
			d.prop = P_FWEIGHT;
			d.unit = U_NUM;
			if (strcasestr(val, "bold") || strcasestr(val, "bolder"))
				d.v = 700;
			else {
				char *end;
				long w = strtol(val, &end, 10);

				d.v = (*end || w <= 0) ? 400 : (short)w;
			}
			goto store;
		} else if (!strcmp(prop, "text-align")) {
			d.prop = P_ALIGN;
			if (!strcasecmp(val, "center"))
				d.kw = 1;
			else if (!strcasecmp(val, "right") || !strcasecmp(val, "end"))
				d.kw = 2;
			else
				d.kw = 0;
			goto store;
		} else if (!strcmp(prop, "text-decoration") ||
			   !strcmp(prop, "text-decoration-line")) {
			d.prop = P_DECOR;
			d.kw = strstr(val, "underline") ? 1 : 0;
			goto store;
		} else if (!strcmp(prop, "display")) {
			int v = kw_display(val);

			if (v >= 0) {
				d.prop = P_DISPLAY;
				d.kw = (char)v;
				goto store;
			}
		} else if (!strcmp(prop, "margin") ||
			   !strcmp(prop, "margin-top") || !strcmp(prop, "margin-right") ||
			   !strcmp(prop, "margin-bottom") || !strcmp(prop, "margin-left")) {
			if (!strncmp(prop, "margin-", 7)) {
				d.prop = (unsigned char)(P_MTOP +
					(!strcmp(prop, "margin-top") ? 0 :
					 !strcmp(prop, "margin-right") ? 1 :
					 !strcmp(prop, "margin-bottom") ? 2 : 3));
				if (parse_len(val, &d))
					goto store;
			} else {
				parse_sides(val, P_MTOP, morder);
			}
			continue;
		} else if (!strcmp(prop, "padding") ||
			   !strcmp(prop, "padding-top") || !strcmp(prop, "padding-right") ||
			   !strcmp(prop, "padding-bottom") || !strcmp(prop, "padding-left")) {
			if (!strncmp(prop, "padding-", 8)) {
				d.prop = (unsigned char)(P_PTOP +
					(!strcmp(prop, "padding-top") ? 0 :
					 !strcmp(prop, "padding-right") ? 1 :
					 !strcmp(prop, "padding-bottom") ? 2 : 3));
				if (parse_len(val, &d))
					goto store;
			} else {
				parse_sides(val, P_PTOP, morder);
			}
			continue;
		} else if (!strcmp(prop, "border") || !strcmp(prop, "border-width") ||
			   !strcmp(prop, "border-color") || !strcmp(prop, "border-top")) {
			if (!strcmp(prop, "border-color")) {
				if (parse_color(val, o, &d.col)) {
					d.prop = P_BCOLOR;
					goto store;
				}
			} else if (!strcmp(prop, "border-width")) {
				d.prop = P_BWIDTH;
				if (parse_len(val, &d))
					goto store;
			} else {
				/* shorthand: tokens of width, style and color */
				const char *p = val;
				struct decl bw = { .prop = P_BWIDTH, .unit = U_PX, .v = 1 };
				struct decl bc;
				bool have_c = false;

				memset(&bc, 0, sizeof(bc));
				bc.prop = P_BCOLOR;
				while (*p) {
					char tok[64];
					size_t q = 0;

					while (*p && isspace((unsigned char)*p))
						p++;
					while (*p && !isspace((unsigned char)*p) &&
					       q < sizeof(tok) - 1)
						tok[q++] = *p++;
					tok[q] = 0;
					if (!q)
						break;
					if (parse_color(tok, q, &bc.col)) {
						have_c = true;
						continue;
					}
					if (!strcasecmp(tok, "none")) {
						bw.v = 0;
						continue;
					}
					if (!strcasecmp(tok, "solid") ||
					    !strcasecmp(tok, "dashed") ||
					    !strcasecmp(tok, "dotted") ||
					    !strcasecmp(tok, "double") ||
					    !strcasecmp(tok, "groove") ||
					    !strcasecmp(tok, "ridge") ||
					    !strcasecmp(tok, "inset") ||
					    !strcasecmp(tok, "outset"))
						continue;
					if (parse_len(tok, &bw))
						continue;
				}
				if (have_c && ndecls < DECL_CAP)
					decls[ndecls++] = bc;
				d = bw;
				goto store;
			}
			continue;
		} else if (!strcmp(prop, "width") || !strcmp(prop, "height")) {
			d.prop = !strcmp(prop, "width") ? P_WIDTH : P_HEIGHT;
			if (!strcasecmp(val, "auto")) {
				d.v = -1;
				goto store;
			}
			if (parse_len(val, &d)) {
				if (d.unit == U_PCT && d.prop == P_HEIGHT)
					;	/* percent height: applied against content */
				goto store;
			}
		} else if (!strcmp(prop, "list-style-type")) {
			d.prop = P_LIST;
			if (!strcasecmp(val, "none"))
				d.kw = 0;
			else if (!strcasecmp(val, "circle"))
				d.kw = 2;
			else if (!strcasecmp(val, "square"))
				d.kw = 3;
			else if (!strcasecmp(val, "decimal") ||
				 !strcasecmp(val, "decimal-leading-zero"))
				d.kw = 4;
			else
				d.kw = 1;
			goto store;
		} else if (!strcmp(prop, "line-height")) {
			d.prop = P_LHEIGHT;
			if (!strcasecmp(val, "normal")) {
				d.v = 0;
				goto store;
			}
			if (parse_len(val, &d)) {
				if (d.unit == U_NUM) {
					/* unitless multiplier: 1.5 stores as 150 */
					if (d.v < 10) {
						char *dot = strchr(val, '.');

						d.v = (short)(d.v * 100 +
							(dot && dot[1] ?
							 (dot[1] - '0') * 10 : 0));
					} else {
						d.unit = U_PX;
					}
				}
				goto store;
			}
		} else if (!strcmp(prop, "font-family")) {
			d.prop = P_MONO;
			d.kw = strcasestr(val, "mono") ||
			       strcasestr(val, "courier") ? 1 : 0;
			goto store;
		}
		continue;
store:
		if (ndecls < DECL_CAP)
			decls[ndecls++] = d;
	}
	*d0 = start;
	*nd = ndecls - start;
	return ndecls > start;
}

/* --- CSS rules ---------------------------------------------------------- */

struct sel_compound {
	char tag[24], id[32];
	char cls[4][32];
	int ncls;
};

struct rule {
	struct sel_compound chain[4];
	int nchain;
	int spec, idx;
	int d0, nd;
};

static struct rule rules[RULE_CAP];
static int nrules;
static char sheet[128 * 1024];
static size_t sheet_len, sheet_parsed;

static int compound_spec(const struct sel_compound *c)
{
	int s = 0;

	if (c->id[0])
		s += 100;
	s += 10 * c->ncls;
	if (c->tag[0])
		s += 1;
	return s;
}

static bool parse_compound(const char *s, size_t n, struct sel_compound *out)
{
	size_t i = 0;

	memset(out, 0, sizeof(*out));
	while (i < n) {
		if (s[i] == '.') {
			size_t o = 0;

			i++;
			while (i < n && o < 31 &&
			       (isalnum((unsigned char)s[i]) || s[i] == '-' ||
				s[i] == '_'))
				out->cls[out->ncls][o++] =
					(char)tolower((unsigned char)s[i++]);
			out->cls[out->ncls][o] = 0;
			if (o && out->ncls < 3)
				out->ncls++;
		} else if (s[i] == '#') {
			size_t o = 0;

			i++;
			while (i < n && o < 31 &&
			       (isalnum((unsigned char)s[i]) || s[i] == '-' ||
				s[i] == '_'))
				out->id[o++] = (char)tolower((unsigned char)s[i++]);
			out->id[o] = 0;
		} else if (s[i] == '[' || s[i] == ':') {
			/* Skip unsupported pseudo and attribute pieces. */
			int depth = 0;

			while (i < n) {
				if (s[i] == '[' || s[i] == '(' || s[i] == ':')
					depth++;
				else if (s[i] == ']' || s[i] == ')')
					depth--;
				if (depth <= 0 && (isspace((unsigned char)s[i]) ||
						  s[i] == ',' || s[i] == '.' ||
						  s[i] == '#' || s[i] == '[' ||
						  s[i] == ':'))
					break;
				i++;
			}
		} else if (isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '*') {
			size_t o = 0;

			while (i < n && o < 23 &&
			       (isalnum((unsigned char)s[i]) || s[i] == '-' ||
				s[i] == '*'))
				out->tag[o++] = (char)tolower((unsigned char)s[i++]);
			out->tag[o] = 0;
			if (out->tag[0] == '*')
				out->tag[0] = 0;
		} else {
			i++;
		}
	}
	return out->tag[0] || out->id[0] || out->ncls;
}

static void parse_selector(const char *s, size_t n, struct rule *r)
{
	size_t i = 0;

	memset(r, 0, sizeof(*r));
	while (i < n && r->nchain < 4) {
		size_t start;

		while (i < n && isspace((unsigned char)s[i]))
			i++;
		start = i;
		while (i < n && !isspace((unsigned char)s[i]))
			i++;
		if (i > start && parse_compound(s + start, i - start,
					       &r->chain[r->nchain]))
			r->nchain++;
	}
	r->spec = 0;
	for (int k = 0; k < r->nchain; k++)
		r->spec += compound_spec(&r->chain[k]);
}

static void parse_stylesheet(const char *text)
{
	size_t i = 0, n = strlen(text);

	while (i < n && nrules < RULE_CAP) {
		size_t brace, end;
		char sel[512];
		size_t slen;
		int d0 = 0, nd = 0;

		if (i + 1 < n && text[i] == '/' && text[i + 1] == '*') {
			i += 2;
			while (i + 1 < n && !(text[i] == '*' && text[i + 1] == '/'))
				i++;
			i = i + 1 < n ? i + 2 : n;
			continue;
		}
		if (text[i] == '@') {
			/* At-rules (@media, @font-face, ...) are skipped whole;
			 * their nested rules would not survive the flat parse. */
			int depth = 0;

			while (i < n) {
				if (text[i] == '{')
					depth++;
				else if (text[i] == '}') {
					depth--;
					if (depth <= 0) {
						i++;
						break;
					}
				}
				i++;
			}
			continue;
		}
		brace = i;
		while (brace < n && text[brace] != '{' && text[brace] != '}')
			brace++;
		if (brace >= n || text[brace] == '}')
			break;
		slen = brace - i;
		while (slen && isspace((unsigned char)text[i + slen - 1]))
			slen--;
		if (slen >= sizeof(sel))
			slen = sizeof(sel) - 1;
		memcpy(sel, text + i, slen);
		sel[slen] = 0;
		end = brace + 1;
		while (end < n && text[end] != '}')
			end++;
		if (end >= n)
			break;
		if (slen && parse_declarations(text + brace + 1, end - brace - 1,
					      &d0, &nd)) {
			size_t s = 0;

			while (s <= slen && nrules < RULE_CAP) {
				size_t e = s;
				struct rule r;

				while (e <= slen && sel[e] != ',')
					e++;
				if (e > s) {
					parse_selector(sel + s, e - s, &r);
					if (r.nchain) {
						r.d0 = d0;
						r.nd = nd;
						r.idx = css_order++;
						rules[nrules++] = r;
					}
				}
				s = e + 1;
			}
		}
		i = end + 1;
	}
}

static int rule_cmp(const void *a, const void *b)
{
	const struct rule *x = a, *y = b;

	if (x->spec != y->spec)
		return x->spec - y->spec;
	return x->idx - y->idx;
}

/* --- style cascade ------------------------------------------------------ */

static bool tag_is(const struct node *n, const char *t)
{
	return n->tag && !strcmp(n->tag, t);
}

static bool class_is(const struct node *n, const char *c)
{
	const char *cls = attr_get(n, "class");
	size_t clen = strlen(c);

	if (!cls)
		return false;
	while (*cls) {
		size_t len = 0;

		while (cls[len] && !isspace((unsigned char)cls[len]))
			len++;
		if (len == clen && !strncasecmp(cls, c, len))
			return true;
		cls += len;
		while (*cls && isspace((unsigned char)*cls))
			cls++;
	}
	return false;
}

static bool compound_matches(const struct sel_compound *c, const struct node *n)
{
	if (c->tag[0] && (!n->tag || strcasecmp(c->tag, n->tag)))
		return false;
	if (c->id[0]) {
		const char *id = attr_get(n, "id");

		if (!id || strcasecmp(c->id, id))
			return false;
	}
	for (int i = 0; i < c->ncls; i++)
		if (!class_is(n, c->cls[i]))
			return false;
	return true;
}

static bool match_chain(const struct sel_compound *chain, int nchain,
			const struct node *n)
{
	int k = nchain - 1;
	const struct node *at = n;

	if (k < 0 || !compound_matches(&chain[k], at))
		return false;
	k--;
	while (k >= 0) {
		at = at->parent;
		while (at && !compound_matches(&chain[k], at))
			at = at->parent;
		if (!at)
			return false;
		k--;
	}
	return true;
}

static bool chain_matches(const struct rule *r, const struct node *n)
{
	return match_chain(r->chain, r->nchain, n);
}

static int resolve_len(const struct decl *d, int base, int own)
{
	switch (d->unit) {
	case U_EM:
		return d->v * own / 14;
	case U_PCT:
		return d->v * base / 100;
	default:
		return d->v;
	}
}

static void apply_decl(struct style *st, const struct decl *d, int parent_size,
		       int wrap)
{
	short *side;

	switch (d->prop) {
	case P_COLOR:
		st->color = d->col;
		break;
	case P_BG:
		st->bg = d->col;
		st->has_bg = 1;
		break;
	case P_FSIZE: {
		int v = d->unit == U_EM ? d->v * parent_size / 14 :
		       d->unit == U_PCT ? d->v * parent_size / 100 : d->v;

		st->size = v < 8 ? 8 : v > 64 ? 64 : (short)v;
		break;
	}
	case P_FWEIGHT:
		st->weight = d->v;
		break;
	case P_ALIGN:
		st->align = d->kw;
		break;
	case P_DECOR:
		st->under = d->kw;
		break;
	case P_DISPLAY:
		st->display = d->kw;
		break;
	case P_MTOP: case P_MRIGHT: case P_MBOT: case P_MLEFT:
		side = &st->margin[d->prop - P_MTOP];
		*side = (short)resolve_len(d, wrap, st->size);
		break;
	case P_PTOP: case P_PRIGHT: case P_PBOT: case P_PLEFT:
		side = &st->padding[d->prop - P_PTOP];
		*side = (short)resolve_len(d, wrap, st->size);
		break;
	case P_BWIDTH:
		st->border_w = d->v < 0 ? 0 : d->v > 8 ? 8 : d->v;
		if (st->border_w)
			st->has_border = 1;
		else
			st->has_border = 0;
		break;
	case P_BCOLOR:
		st->border_c = d->col;
		st->has_border = st->border_w > 0;
		break;
	case P_WIDTH:
		st->width = d->v < 0 ? (short)-1 : (short)resolve_len(d, wrap, st->size);
		st->unit_w = (char)d->unit;
		break;
	case P_HEIGHT:
		st->height = d->v < 0 ? (short)-1 : (short)resolve_len(d, wrap, st->size);
		st->unit_h = (char)d->unit;
		break;
	case P_LIST:
		st->list = d->kw;
		break;
	case P_LHEIGHT:
		if (d->v <= 0)
			st->line_h = 0;
		else if (d->unit == U_NUM)
			st->line_h = (short)(st->size * d->v / 100);
		else
			st->line_h = d->v > 200 ? 200 : d->v;
		break;
	case P_MONO:
		st->mono = d->kw;
		break;
	default:
		break;
	}
}

static const bool inheritable[P_COUNT] = {
	[P_COLOR] = true, [P_FSIZE] = true, [P_FWEIGHT] = true,
	[P_ALIGN] = true, [P_DECOR] = true, [P_LIST] = true,
	[P_LHEIGHT] = true, [P_MONO] = true,
};

static void compute_style(struct node *n, const struct style *parent, int wrap)
{
	static const short hsize[] = { 32, 24, 18, 16, 14, 12 };
	struct style st;
	int parent_size = parent ? parent->size : 14;

	memset(&st, 0, sizeof(st));
	st.color = 0xffffff;
	st.size = 14;
	st.weight = 400;
	st.border_c = 0x7d7d7d;
	st.width = st.height = -1;
	st.display = 2;	/* inline */
	if (parent) {
		if (inheritable[P_COLOR])
			st.color = parent->color;
		st.size = parent->size;
		st.weight = parent->weight;
		st.align = parent->align;
		st.under = parent->under;
		st.list = parent->list;
		st.line_h = parent->line_h;
		st.mono = parent->mono;
	}
	if (n->tag) {
		bool block = false;

		if (tag_is(n, "p") || tag_is(n, "div") || tag_is(n, "section") ||
		    tag_is(n, "article") || tag_is(n, "header") || tag_is(n, "footer") ||
		    tag_is(n, "main") || tag_is(n, "nav") || tag_is(n, "aside") ||
		    tag_is(n, "ul") || tag_is(n, "ol") || tag_is(n, "dl") ||
		    tag_is(n, "table") || tag_is(n, "tr") || tag_is(n, "form") ||
		    tag_is(n, "fieldset") || tag_is(n, "blockquote") ||
		    tag_is(n, "address") || tag_is(n, "figure") ||
		    tag_is(n, "figcaption") || tag_is(n, "pre") ||
		    tag_is(n, "h1") || tag_is(n, "h2") || tag_is(n, "h3") ||
		    tag_is(n, "h4") || tag_is(n, "h5") || tag_is(n, "h6") ||
		    tag_is(n, "hr") || tag_is(n, "html") || tag_is(n, "body") ||
		    tag_is(n, "li") || tag_is(n, "dd") || tag_is(n, "dt"))
			block = true;
		if (block)
			st.display = 1;
		if (tag_is(n, "b") || tag_is(n, "strong") || tag_is(n, "th"))
			st.weight = 700;
		if (tag_is(n, "i") || tag_is(n, "em") || tag_is(n, "var"))
			st.weight = st.weight;	/* no oblique bitmap */
		if (tag_is(n, "code") || tag_is(n, "pre") || tag_is(n, "kbd") ||
		    tag_is(n, "samp"))
			st.mono = 1;
		if (n->tag[0] == 'h' && n->tag[1] >= '1' && n->tag[1] <= '6' &&
		    !n->tag[2]) {
			int lvl = n->tag[1] - '1';

			st.size = hsize[lvl];
			st.weight = 700;
			st.display = 1;
			st.margin[0] = st.margin[2] = lvl < 3 ? 12 : 8;
		}
		if (tag_is(n, "a")) {
			st.color = 0x9ed2ff;
			st.under = 1;
		}
		if (tag_is(n, "p")) {
			st.margin[0] = st.margin[2] = 7;
			st.display = 1;
		}
		if (tag_is(n, "ul") || tag_is(n, "ol")) {
			st.padding[3] = 24;
			st.list = tag_is(n, "ol") ? 4 : 1;
			st.display = 1;
		}
		if (tag_is(n, "li"))
			st.display = 1;
		if (tag_is(n, "blockquote")) {
			st.padding[3] = 20;
			st.margin[1] = st.margin[3] = 8;
			st.display = 1;
		}
		if (tag_is(n, "hr")) {
			st.display = 1;
			st.margin[0] = st.margin[2] = 8;
		}
		if (is_hidden(n->tag))
			st.display = 0;
	}
	for (int i = 0; i < nrules; i++) {
		if (!chain_matches(&rules[i], n))
			continue;
		for (int k = 0; k < rules[i].nd; k++)
			apply_decl(&st, &decls[rules[i].d0 + k], parent_size, wrap);
	}
	{
		int keep = ndecls;
		const char *inline_s = attr_get(n, "style");

		if (inline_s && *inline_s) {
			int d0 = 0, nd = 0;
			size_t len = strlen(inline_s);
			char *copy = arena_alloc(len + 1);

			if (copy) {
				memcpy(copy, inline_s, len + 1);
				parse_declarations(copy, len, &d0, &nd);
				for (int k = 0; k < nd; k++)
					apply_decl(&st, &decls[d0 + k], parent_size, wrap);
			}
		}
		if (n->js_css[0]) {
			int d0 = 0, nd = 0;

			parse_declarations(n->js_css, strlen(n->js_css), &d0, &nd);
			for (int k = 0; k < nd; k++)
				apply_decl(&st, &decls[d0 + k], parent_size, wrap);
		}
		/* Layout runs more than once per page: drop the scratch decls,
		 * the stylesheet's declarations must stay below this mark. */
		ndecls = keep;
	}
	n->st = st;
}

/* --- layout ------------------------------------------------------------- */

static struct node *find_element(struct node *n, const char *t)
{
	if (!n)
		return NULL;
	if (n->tag && !strcmp(n->tag, t))
		return n;
	for (struct node *c = n->first; c; c = c->next) {
		struct node *hit = find_element(c, t);

		if (hit)
			return hit;
	}
	return NULL;
}

struct line {
	wchar_t t[LINE_W];
	uint32_t col[LINE_W];
	unsigned char fc[LINE_W];
	unsigned char fl[LINE_W];
	struct node *nd[LINE_W];
	short len, x0, y, h, wrap, align;
};

struct decor {
	int x, y, w, h;
	uint32_t fill, edge;
	short has_fill, has_edge, radius;
	wchar_t label[48];
};

struct widget {
	int kind, x, y, w, h;
	char name[64];
	wchar_t value[96];
	struct node *node;
	bool focused;
};

static struct line lines[LINE_CAP];
static int used, total_h;
static struct decor decors[DECOR_CAP];
static int ndecor;
static struct widget widgets[WIDGET_CAP];
static int nwidget;
static struct widget *focus;
static uint32_t body_bg = 0x353535;

/* line being built */
static wchar_t wt[LINE_W];
static uint32_t wc[LINE_W];
static unsigned char wfc[LINE_W], wfl[LINE_W];
static struct node *wnd[LINE_W];
static int wlen;
static int wx, wwrap;
static int walign;
static int ly;
static int pending_space;
static const struct style *cur_style;
static struct node *cur_anchor;
/* A word keeps the style and link of its first character: the builder
 * still points at the surrounding style when the word is flushed. */
static const struct style *word_st, *pending_st;
static struct node *word_anchor, *pending_anchor;
static wchar_t word_buf[LINE_W];
static int word_len;

static int face_of(const struct style *st)
{
	if (st->mono)
		return MONO;
	if (st->weight >= 600) {
		if (st->size >= 19)
			return TITLE;
		return BOLD;
	}
	if (st->size >= 19)
		return TITLE;
	if (st->size >= 15)
		return BODY;
	if (st->size >= 12)
		return SMALL;
	if (st->size >= 10)
		return CAPTION;
	return DETAIL;
}

static int measure_run(const wchar_t *s, int n, int face)
{
	wchar_t buf[LINE_W + 1];
	int m = n < LINE_W ? n : LINE_W;

	if (m < 0)
		m = 0;
	wmemcpy(buf, s, (size_t)m);
	buf[m] = 0;
	return text_width(face, buf);
}

static int line_text_width(const struct line *l)
{
	int w = 0, i = 0;

	while (i < l->len) {
		int j = i;
		int face = l->fc[i];

		while (j < l->len && l->fc[j] == face)
			j++;
		w += measure_run(l->t + i, j - i, face);
		i = j;
	}
	return w;
}

static int builder_width(void)
{
	int w = 0, i = 0;

	while (i < wlen) {
		int j = i;
		int face = wfc[i];

		while (j < wlen && wfc[j] == face)
			j++;
		w += measure_run(wt + i, j - i, face);
		i = j;
	}
	return w;
}

static void flush_line(void)
{
	struct line *l;
	int h = 0;

	if (!wlen) {
		pending_space = 0;
		return;
	}
	if (used >= LINE_CAP) {
		clipped = true;
		wlen = 0;
		pending_space = 0;
		return;
	}
	for (int i = 0; i < wlen; i++) {
		int hh = face_height(wfc[i]) + 4;

		if (hh > h)
			h = hh;
	}
	if (cur_style && cur_style->line_h > h)
		h = cur_style->line_h;
	l = &lines[used];
	memcpy(l->t, wt, (size_t)wlen * sizeof(wchar_t));
	memcpy(l->col, wc, (size_t)wlen * sizeof(uint32_t));
	memcpy(l->fc, wfc, (size_t)wlen);
	memcpy(l->fl, wfl, (size_t)wlen);
	memcpy(l->nd, wnd, (size_t)wlen * sizeof(struct node *));
	l->len = (short)wlen;
	l->align = (short)walign;
	l->wrap = (short)wwrap;
	l->x0 = (short)wx;
	l->y = (short)ly;
	l->h = (short)(h < 14 ? 14 : h);
	used++;
	ly += l->h;
	wlen = 0;
	pending_space = 0;
}

static void put_word(void);

static void join_word(void)
{
	if (!word_len)
		return;
	word_buf[word_len] = 0;
	put_word();
}

static void put_word(void)
{
	const struct style *st = word_st ? word_st : cur_style;
	int face = face_of(st);
	int n = word_len;

	if (!n)
		return;
	if (pending_space && wlen) {
		if (wlen < LINE_W - 1) {
			const struct style *ps = pending_st ? pending_st : st;

			wt[wlen] = L' ';
			wc[wlen] = ps->color;
			wfc[wlen] = (unsigned char)face_of(ps);
			wfl[wlen] = (unsigned char)ps->under;
			wnd[wlen] = pending_anchor;
			wlen++;
		}
		pending_space = 0;
	}
	if (!wlen)
		walign = st->align;
	{
		int w = builder_width() + text_width(face, word_buf);

		if (wlen && wx + w > wwrap)
			flush_line();
	}
	for (int i = 0; i < n && wlen < LINE_W; i++) {
		wt[wlen] = word_buf[i];
		wc[wlen] = st->color;
		wfc[wlen] = (unsigned char)face;
		wfl[wlen] = (unsigned char)st->under;
		wnd[wlen] = word_anchor;
		wlen++;
	}
	word_len = 0;
}

static void put_char(wchar_t ch)
{
	if (ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r') {
		join_word();
		pending_space = 1;
		pending_st = cur_style;
		pending_anchor = cur_anchor;
		return;
	}
	if (!word_len) {
		word_st = cur_style;
		word_anchor = cur_anchor;
	}
	if (word_len < LINE_W - 1)
		word_buf[word_len++] = ch;
}

static void append_text(const wchar_t *s, size_t n)
{
	for (size_t i = 0; i < n; i++)
		put_char(s[i]);
}

struct bctx {
	struct node *node;
	int y0, x0, wrap0;
	struct style st;
};

static struct bctx bstack[BLOCK_CAP];
static int bsp, bskip;

static void open_block(const struct style *st, struct node *n)
{
	join_word();
	flush_line();
	ly += st->margin[0];
	if (bsp >= BLOCK_CAP) {
		/* Too deep to track: keep margins but do not unbalance pop. */
		bskip++;
		return;
	}
	{
		struct bctx *b = &bstack[bsp++];

		b->node = n;
		b->y0 = ly;
		b->x0 = wx;
		b->wrap0 = wwrap;
		b->st = *st;
		wx += st->margin[3] + st->padding[3];
		wwrap -= st->margin[1] + st->padding[1];
		if (st->width > 0 && wx + st->width < wwrap)
			wwrap = wx + st->width;
		if (wwrap <= wx + 20)
			wwrap = wx + 20;
	}
}

static void close_block(void)
{
	struct bctx *b;
	const struct style *st;

	join_word();
	flush_line();
	if (bskip) {
		bskip--;
		return;
	}
	if (!bsp)
		return;
	b = &bstack[--bsp];
	st = &b->st;
	ly += st->margin[2];
	if (st->has_bg || st->has_border || st->width > 0) {
		if (ndecor < DECOR_CAP) {
			struct decor *d = &decors[ndecor++];
			int x = b->x0 + st->margin[3];
			int w;

			if (st->width > 0)
				w = st->width;
			else
				w = b->wrap0 - st->margin[1] - x;
			d->x = x;
			d->y = b->y0;
			d->w = w > 8 ? w : 8;
			d->h = ly - st->margin[2] - b->y0;
			if (st->height > 0 && st->height > d->h)
				d->h = st->height;
			d->fill = st->bg;
			d->has_fill = st->has_bg && st->bg;
			d->edge = st->border_c;
			d->has_edge = st->has_border && st->border_w > 0;
			d->radius = 6;
			d->label[0] = 0;
		}
	}
	wx = b->x0;
	wwrap = b->wrap0;
}

static void emit_hr(const struct style *st)
{
	join_word();
	flush_line();
	ly += st->margin[0];
	if (ndecor < DECOR_CAP) {
		struct decor *d = &decors[ndecor++];

		d->x = wx;
		d->y = ly;
		d->w = wwrap - wx;
		d->h = 2;
		d->fill = st->has_bg ? st->bg : 0x7d7d7d;
		d->has_fill = 1;
		d->edge = 0;
		d->has_edge = 0;
		d->radius = 0;
		d->label[0] = 0;
	}
	ly += 2 + st->margin[2];
}

static void emit_image(struct node *n, const struct style *st)
{
	int w = 160, h = 26;
	const char *aw = attr_get(n, "width"), *ah = attr_get(n, "height");
	const char *alt = attr_get(n, "alt");

	join_word();
	flush_line();
	if (aw)
		w = atoi(aw);
	if (ah)
		h = atoi(ah);
	if (st->width > 0)
		w = st->width;
	if (st->height > 0)
		h = st->height;
	if (w < 24)
		w = 24;
	if (h < 18)
		h = 18;
	if (w > wwrap - wx)
		w = wwrap - wx;
	ly += st->margin[0];
	if (ndecor < DECOR_CAP) {
		struct decor *d = &decors[ndecor++];

		d->x = wx + st->margin[3] + st->padding[3];
		d->y = ly;
		d->w = w;
		d->h = h;
		d->fill = 0x3b3b3b;
		d->has_fill = 1;
		d->edge = 0x5d5d5d;
		d->has_edge = 1;
		d->radius = 4;
		d->label[0] = 0;
		if (alt && *alt) {
			size_t len = 0;
			wchar_t *txt = decode_text(alt, strlen(alt), &len);

			if (txt) {
				len = len < 47 ? len : 47;
				wmemcpy(d->label, txt, len);
				d->label[len] = 0;
			}
		} else {
			wcscpy(d->label, L"IMG");
		}
	}
	ly += h + st->margin[2] + 4;
}

/* First text content of an element, for button labels. */
static void first_text(struct node *n, wchar_t *out, size_t cap)
{
	out[0] = 0;
	for (struct node *c = n->first; c; c = c->next) {
		if (c->text && c->text[0]) {
			size_t len = wcslen(c->text);

			len = len < cap - 1 ? len : cap - 1;
			wmemcpy(out, c->text, len);
			out[len] = 0;
			return;
		}
	}
}

static void emit_widget(struct node *n, const struct style *st)
{
	int kind = W_TEXT;
	const char *type = attr_get(n, "type");
	const char *value = attr_get(n, "value");

	if (tag_is(n, "button"))
		kind = W_BUTTON;
	else if (type && (!strcasecmp(type, "submit") ||
			  !strcasecmp(type, "button") ||
			  !strcasecmp(type, "reset") ||
			  !strcasecmp(type, "image")))
		kind = W_BUTTON;
	else if (type && (!strcasecmp(type, "checkbox") ||
			  !strcasecmp(type, "radio") ||
			  !strcasecmp(type, "hidden") ||
			  !strcasecmp(type, "file")))
		return;
	join_word();
	flush_line();
	ly += st->margin[0];
	if (nwidget < WIDGET_CAP) {
		struct widget *w = &widgets[nwidget++];
		int width = kind == W_BUTTON ? 96 : 240;
		const char *nm = attr_get(n, "name");

		if (st->width > 0)
			width = st->width;
		if (width > wwrap - wx - st->margin[3] - st->padding[3])
			width = wwrap - wx - st->margin[3] - st->padding[3];
		if (width < 40)
			width = 40;
		w->kind = kind;
		w->x = wx + st->margin[3] + st->padding[3];
		w->y = ly;
		w->w = width;
		w->h = 28;
		w->node = n;
		w->focused = false;
		w->name[0] = 0;
		if (nm)
			snprintf(w->name, sizeof(w->name), "%s", nm);
		w->value[0] = 0;
		if (value) {
			size_t len = 0;
			wchar_t *txt = decode_text(value, strlen(value), &len);

			if (txt) {
				len = len < 95 ? len : 95;
				wmemcpy(w->value, txt, len);
				w->value[len] = 0;
			}
		} else if (kind == W_BUTTON) {
			first_text(n, w->value, 96);
			if (!w->value[0])
				wcscpy(w->value, L"OK");
		}
	}
	ly += 28 + st->margin[2] + 6;
}

static void walk_children(struct node *n, const struct style *st, int wrap)
{
	for (struct node *c = n->first; c; c = c->next)
		walk(c, st, wrap);
}

static void walk(struct node *n, const struct style *parent, int wrap)
{
	if (!n)
		return;
	if (!n->tag) {
		if (n->text && cur_style)
			append_text(n->text, wcslen(n->text));
		return;
	}
	compute_style(n, parent, wrap);
	if (n->st.display == 0)
		return;
	{
		const struct style *st = &n->st;

		if (tag_is(n, "br")) {
			join_word();
			flush_line();
			return;
		}
		if (tag_is(n, "hr")) {
			emit_hr(st);
			return;
		}
		if (tag_is(n, "img")) {
			emit_image(n, st);
			return;
		}
		if (tag_is(n, "input") || tag_is(n, "button") ||
		    tag_is(n, "select") || tag_is(n, "textarea")) {
			if (tag_is(n, "select")) {
				/* v1: the chosen option as plain text */
				const struct style *save = cur_style;
				wchar_t label[64];
				struct node *pick = NULL;

				for (struct node *o = n->first; o; o = o->next)
					if (o->tag && tag_is(o, "option")) {
						if (attr_get(o, "selected") || !pick)
							pick = o;
					}
				label[0] = 0;
				if (pick) {
					const char *v = attr_get(pick, "value");

					if (v) {
						size_t len = 0;
						wchar_t *txt =
							decode_text(v, strlen(v), &len);

						if (txt) {
							len = len < 63 ? len : 63;
							wmemcpy(label, txt, len);
							label[len] = 0;
						}
					} else {
						first_text(pick, label, 64);
					}
				}
				cur_style = st;
				append_text(label, wcslen(label));
				join_word();
				cur_style = save;
				return;
			}
			if (tag_is(n, "textarea")) {
				const struct style *save = cur_style;

				cur_style = st;
				append_text(L"…", 1);
				join_word();
				cur_style = save;
				return;
			}
			{
				const struct style *save = cur_style;

				cur_style = st;
				emit_widget(n, st);
				cur_style = save;
			}
			return;
		}
		if (st->display == 1) {
			if (tag_is(n, "li")) {
				const struct style *save = cur_style;
				int indent = st->margin[3] + st->padding[3];
				wchar_t bullet[12];
				int bn = 0;

				join_word();
				flush_line();
				ly += st->margin[0];
				wx += indent;
				wwrap -= indent;
				if (wwrap <= wx + 20)
					wwrap = wx + 20;
				if (st->list != 0) {
					int depth = 0;

					for (struct node *p = n->parent; p; p = p->parent)
						if (tag_is(p, "ul") || tag_is(p, "ol"))
							depth++;
					if (st->list == 4 ||
					    (n->parent && tag_is(n->parent, "ol"))) {
						int cnt = 1;

						for (struct node *s = n->parent ?
						     n->parent->first : NULL;
						     s && s != n; s = s->next)
							if (tag_is(s, "li"))
								cnt++;
						bn = swprintf(bullet, 12, L"%d. ", cnt);
					} else {
						bullet[0] = depth > 1 ? L'◦' : L'•';
						bullet[1] = L' ';
						bn = 2;
					}
					cur_style = st;
					for (int i = 0; i < bn; i++)
						put_char(bullet[i]);
					join_word();
				}
				cur_style = save;
				walk_children(n, st, wwrap);
				join_word();
				flush_line();
				ly += st->margin[2];
				wx -= indent;
				wwrap += indent;
				return;
			}
			open_block(st, n);
			{
				const struct style *save = cur_style;

				cur_style = st;
				walk_children(n, st, wwrap);
				cur_style = save;
			}
			close_block();
			return;
		}
		/* inline */
		{
			const struct style *save = cur_style;
			struct node *save_anchor = cur_anchor;

			if (tag_is(n, "a")) {
				const char *href = attr_get(n, "href");

				cur_anchor = (href && *href) ? n : cur_anchor;
			}
			cur_style = st;
			walk_children(n, st, wwrap);
			cur_style = save;
			cur_anchor = save_anchor;
		}
	}
}

static void layout(void)
{
	struct style base;
	struct widget old[WIDGET_CAP];
	struct widget *old_focus = focus;
	struct node *focus_node = old_focus ? old_focus->node : NULL;
	int nold = nwidget;

	/* A re-layout (script mutation) must not lose typed input. */
	memcpy(old, widgets, sizeof(struct widget) * (size_t)nwidget);
	used = 0;
	ndecor = 0;
	nwidget = 0;
	focus = NULL;
	ly = 0;
	wx = 0;
	wwrap = text_w();
	walign = 0;
	wlen = 0;
	word_len = 0;
	pending_space = 0;
	bsp = 0;
	bskip = 0;
	cur_anchor = NULL;
	memset(&base, 0, sizeof(base));
	base.color = 0xffffff;
	base.size = 14;
	base.weight = 400;
	base.border_c = 0x7d7d7d;
	base.width = base.height = -1;
	body_bg = 0x353535;
	cur_style = &base;
	walk(doc, NULL, text_w());
	join_word();
	flush_line();
	total_h = ly;
	{
		struct node *b = find_element(doc, "body");

		if (b && b->st.has_bg && b->st.bg)
			body_bg = b->st.bg;
	}
	for (int i = 0; i < nwidget; i++)
		for (int j = 0; j < nold; j++)
			if (widgets[i].node == old[j].node) {
				memcpy(widgets[i].value, old[j].value,
				       sizeof(widgets[i].value));
				if (focus_node == old[j].node) {
					focus = &widgets[i];
					widgets[i].focused = true;
				}
				break;
			}
	(void)old_focus;
}

/* --- parse pipeline ----------------------------------------------------- */

static void parse_into(const char *src, size_t n, struct node *root)
{
	size_t i = 0;
	struct node *stack[DEPTH_CAP];
	int depth = 0;
	struct node *cur = root;

	stack[depth++] = root;
	while (i < n) {
		if (src[i] == '<') {
			char t[24];
			size_t tn = 0;
			bool closing;
			size_t tag_start;

			if (i + 3 < n && !memcmp(src + i, "<!--", 4)) {
				i += 4;
				while (i + 2 < n && memcmp(src + i, "-->", 3))
					i++;
				i = i + 2 < n ? i + 3 : n;
				continue;
			}
			i++;
			if (i >= n)
				break;
			closing = src[i] == '/';
			if (closing)
				i++;
			tag_start = i;
			while (i < n && tn < sizeof(t) - 1 &&
			       (isalnum((unsigned char)src[i]) || src[i] == '-'))
				t[tn++] = (char)tolower((unsigned char)src[i++]);
			t[tn] = 0;
			if (!tn) {
				while (i < n && src[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			(void)tag_start;
			if (closing) {
				for (int d = depth - 1; d > 0; d--) {
					if (stack[d]->tag && !strcmp(stack[d]->tag, t)) {
						depth = d;
						cur = stack[d - 1];
						break;
					}
				}
				while (i < n && src[i] != '>')
					i++;
				if (i < n)
					i++;
				continue;
			}
			{
				size_t attrs_from = i;

				while (i < n && src[i] != '>')
					i++;
			if (!strcmp(t, "script") || !strcmp(t, "style")) {
				size_t body = i + 1;
				size_t close = body;
				size_t body_end = n;
				bool found = false;
				char endtag[32];

				snprintf(endtag, sizeof(endtag), "</%s", t);
				while (close + strlen(endtag) <= n) {
						if (!strncasecmp(src + close, endtag,
								 strlen(endtag))) {
							size_t j = close + strlen(endtag);

							while (j < n && src[j] != '>')
								j++;
							body_end = close;
							close = j < n ? j + 1 : n;
							found = true;
							break;
						}
						close++;
					}
					{
						struct node *el =
							new_node(arena_str(t, tn), false);

						if (!el) {
							i = close;
							continue;
						}
						if (body_end > body) {
							el->raw =
								arena_str(src + body,
									  body_end - body);
							if (!el->raw)
								el->raw = "";
						} else {
							el->raw = "";
						}
						append_child(cur, el);
						if (!strcmp(t, "style") && el->raw[0])
							collect_sheet(el->raw,
								      strlen(el->raw));
						i = found ? close : n;
						continue;
					}
				}
				{
					struct node *el = new_node(arena_str(t, tn), false);

					if (!el) {
						i = attrs_from;
						continue;
					}
					parse_attrs(src + attrs_from,
						    i > attrs_from ? i - attrs_from : 0,
						    el);
					if (!strcmp(t, "meta")) {
						const char *equiv =
							attr_get(el, "http-equiv");
						const char *content =
							attr_get(el, "content");

						if (equiv && content &&
						    !strcasecmp(equiv, "refresh") &&
						    !refresh_url[0]) {
							const char *mark =
								strcasestr(content, "url=");

							if (mark) {
								const char *u = mark + 4;
								size_t m;

								while (*u == ' ' || *u == '"' ||
								       *u == '\'')
									u++;
								snprintf(refresh_url,
									 sizeof(refresh_url),
									 "%s", u);
								m = strlen(refresh_url);
								while (m &&
								       (refresh_url[m - 1] == '"' ||
									refresh_url[m - 1] == '\'' ||
									refresh_url[m - 1] == ' '))
									refresh_url[--m] = 0;
							}
						}
					}
					append_child(cur, el);
					if (i < n && src[i] == '>')
						i++;
					if (is_void(t))
						continue;
					if (depth < DEPTH_CAP) {
						stack[depth++] = el;
						cur = el;
					}
				}
			}
			continue;
		}
		{
			size_t start = i;
			struct node *tnode;

			while (i < n && src[i] != '<')
				i++;
			if (i == start) {
				i++;
				continue;
			}
			tnode = new_node(NULL, true);
			if (!tnode)
				break;
			tnode->text = decode_text(src + start, i - start, NULL);
			if (!tnode->text) {
				clipped = true;
				break;
			}
			append_child(cur, tnode);
		}
	}
}


static void build_tree(void)
{
	arena_reset();
	node_count = 0;
	nrules = 0;
	ndecls = 0;
	sheet_len = 0;
	sheet_parsed = 0;
	css_order = 0;
	clipped = false;
	used = 0;
	doc = new_node("html", false);
	if (!doc)
		return;
	parse_into(raw, strnlen(raw, have), doc);
}

static void collect_sheet(const char *body, size_t n)
{
	if (sheet_len + n + 1 > sizeof(sheet)) {
		clipped = true;
		return;
	}
	memcpy(sheet + sheet_len, body, n);
	sheet_len += n;
	sheet[sheet_len] = 0;
}


/* --- JavaScript (QuickJS) ---------------------------------------------- *
 * Inline <script> bodies run after the first layout. Page scripts see a
 * small DOM (querySelector, createElement, classList, style, value), form
 * events, and timers. Mutations flag the page dirty; the next draw runs
 * the layout again so text, colours and widget state follow the DOM.
 */

static JSRuntime *js_rt;
static JSContext *js_ctx;
static JSClassID js_node_class, js_style_class, js_classlist_class;
static JSValue js_registry;		/* wrappers and timers, rooted */
static bool js_dirty, js_class_ready;
static int64_t js_deadline;		/* ms: scripts must yield by then */
static int js_timer_seq;
static struct {
	int id;			/* 0: free slot */
	long long due, interval;	/* ms */
} js_timers[32];

static int64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int js_interrupt(JSRuntime *rt, void *opaque)
{
	(void)rt;
	(void)opaque;
	return now_ms() > js_deadline;
}

static void js_drop_exception(JSContext *ctx)
{
	JSValue e = JS_GetException(ctx);

	JS_FreeValue(ctx, e);
}

/* --- string bridging ---------------------------------------------------- */

static wchar_t *wcs_from_utf8(const char *s, size_t *out_len)
{
	size_t n = strlen(s), i = 0, o = 0;
	wchar_t *buf = arena_alloc((n + 1) * sizeof(wchar_t));

	if (!buf) {
		if (out_len)
			*out_len = 0;
		return NULL;
	}
	while (i < n) {
		wchar_t ch = utf8(s, &i, n);

		if (ch)
			buf[o++] = ch;
	}
	buf[o] = 0;
	if (out_len)
		*out_len = o;
	return buf;
}

static char *utf8_from_wcs(const wchar_t *s, size_t *out_len)
{
	size_t n = wcslen(s), o = 0;
	char *buf = malloc(n * 4 + 1);

	if (!buf) {
		if (out_len)
			*out_len = 0;
		return NULL;
	}
	for (size_t i = 0; i < n; i++) {
		wchar_t ch = s[i];

		if (ch < 0x80)
			buf[o++] = (char)ch;
		else if (ch < 0x800) {
			buf[o++] = (char)(0xc0 | (ch >> 6));
			buf[o++] = (char)(0x80 | (ch & 0x3f));
		} else if (ch < 0x10000) {
			buf[o++] = (char)(0xe0 | (ch >> 12));
			buf[o++] = (char)(0x80 | ((ch >> 6) & 0x3f));
			buf[o++] = (char)(0x80 | (ch & 0x3f));
		} else {
			buf[o++] = (char)(0xf0 | (ch >> 18));
			buf[o++] = (char)(0x80 | ((ch >> 12) & 0x3f));
			buf[o++] = (char)(0x80 | ((ch >> 6) & 0x3f));
			buf[o++] = (char)(0x80 | (ch & 0x3f));
		}
	}
	buf[o] = 0;
	if (out_len)
		*out_len = o;
	return buf;
}

/* --- node helpers shared by the bindings -------------------------------- */

static void attr_set(struct node *n, const char *key, const char *val)
{
	if (!n)
		return;
	for (int i = 0; i < n->nattr; i++)
		if (!strcasecmp(n->attrs[i].key, key)) {
			char *v = arena_str(val, strlen(val));

			if (v)
				n->attrs[i].val = v;
			return;
		}
	if (n->nattr >= 48)
		return;
	{
		struct attr *next = arena_alloc((size_t)(n->nattr + 1) * sizeof(*next));
		char *k, *v;

		if (!next)
			return;
		if (n->attrs)
			memcpy(next, n->attrs, (size_t)n->nattr * sizeof(*next));
		k = arena_str(key, strlen(key));
		v = arena_str(val, strlen(val));
		if (!k || !v)
			return;
		next[n->nattr].key = k;
		next[n->nattr].val = v;
		n->attrs = next;
		n->nattr++;
	}
}

static void js_detach(struct node *child)
{
	struct node *p = child->parent;

	if (!p)
		return;
	if (p->first == child)
		p->first = child->next;
	else
		for (struct node *c = p->first; c; c = c->next)
			if (c->next == child) {
				c->next = child->next;
				break;
			}
	p->last = NULL;
	for (struct node *c = p->first; c; c = c->next)
		p->last = c;
	child->parent = NULL;
	child->next = NULL;
}

static struct node *root_of(struct node *n)
{
	while (n && n->parent)
		n = n->parent;
	return n;
}

struct jstr {
	char *s;
	size_t len, cap;
};

static void jstr_add(struct jstr *b, const char *s, size_t n)
{
	if (!n)
		return;
	if (b->len + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 256;
		char *p;

		while (cap < b->len + n + 1)
			cap *= 2;
		p = realloc(b->s, cap);
		if (!p)
			return;
		b->s = p;
		b->cap = cap;
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = 0;
}

static void jstr_add_escaped(struct jstr *b, const char *s)
{
	for (; *s; s++) {
		const char *esc = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" :
				  *s == '>' ? "&gt;" : NULL;

		if (esc)
			jstr_add(b, esc, strlen(esc));
		else
			jstr_add(b, s, 1);
	}
}

static void jstr_add_wcs(struct jstr *b, const wchar_t *s)
{
	char tmp[8];
	size_t o;

	for (; *s; s++) {
		wchar_t ch = *s;

		if (ch < 0x80) {
			tmp[0] = (char)ch;
			o = 1;
		} else if (ch < 0x800) {
			tmp[0] = (char)(0xc0 | (ch >> 6));
			tmp[1] = (char)(0x80 | (ch & 0x3f));
			o = 2;
		} else if (ch < 0x10000) {
			tmp[0] = (char)(0xe0 | (ch >> 12));
			tmp[1] = (char)(0x80 | ((ch >> 6) & 0x3f));
			tmp[2] = (char)(0x80 | (ch & 0x3f));
			o = 3;
		} else {
			tmp[0] = (char)(0xf0 | (ch >> 18));
			tmp[1] = (char)(0x80 | ((ch >> 12) & 0x3f));
			tmp[2] = (char)(0x80 | ((ch >> 6) & 0x3f));
			tmp[3] = (char)(0x80 | (ch & 0x3f));
			o = 4;
		}
		jstr_add(b, tmp, o);
	}
}

static void text_content_of(struct node *n, struct jstr *b)
{
	if (!n)
		return;
	if (n->text) {
		jstr_add_wcs(b, n->text);
		return;
	}
	for (struct node *c = n->first; c; c = c->next)
		text_content_of(c, b);
}

static void serialize_node(struct node *n, struct jstr *b)
{
	if (!n)
		return;
	if (n->text) {
		char *u = utf8_from_wcs(n->text, NULL);

		if (u) {
			jstr_add_escaped(b, u);
			free(u);
		}
		return;
	}
	if (!n->tag)
		return;
	jstr_add(b, "<", 1);
	jstr_add(b, n->tag, strlen(n->tag));
	for (int i = 0; i < n->nattr; i++) {
		jstr_add(b, " ", 1);
		jstr_add(b, n->attrs[i].key, strlen(n->attrs[i].key));
		jstr_add(b, "=\"", 2);
		jstr_add_escaped(b, n->attrs[i].val);
		jstr_add(b, "\"", 1);
	}
	if (is_void(n->tag)) {
		jstr_add(b, ">", 1);
		return;
	}
	jstr_add(b, ">", 1);
	for (struct node *c = n->first; c; c = c->next)
		serialize_node(c, b);
	jstr_add(b, "</", 2);
	jstr_add(b, n->tag, strlen(n->tag));
	jstr_add(b, ">", 1);
}

/* --- wrappers and events ------------------------------------------------ */

static JSValue js_wrap(JSContext *ctx, struct node *n)
{
	char key[24];
	JSValue w;

	if (!n || !JS_IsObject(js_registry))
		return JS_NULL;
	snprintf(key, sizeof(key), "w%zx", (size_t)n);
	w = JS_GetPropertyStr(ctx, js_registry, key);
	if (JS_IsObject(w))
		return w;
	JS_FreeValue(ctx, w);
	w = JS_NewObjectClass(ctx, (int)js_node_class);
	if (JS_IsException(w)) {
		js_drop_exception(ctx);
		return JS_NULL;
	}
	JS_SetOpaque(w, n);
	JS_SetPropertyStr(ctx, js_registry, key, JS_DupValue(ctx, w));
	return w;
}

static struct node *js_node_of(JSContext *ctx, JSValueConst v)
{
	(void)ctx;
	return JS_GetOpaque(v, js_node_class);
}

static JSValue js_prevent_default(JSContext *ctx, JSValueConst this_val,
				  int argc, JSValueConst *argv)
{
	(void)ctx;
	(void)this_val;
	(void)argc;
	(void)argv;
	return JS_UNDEFINED;
}

static void js_call_listeners(JSContext *ctx, JSValue w, const char *type,
			      JSValue ev)
{
	JSValue ls = JS_GetPropertyStr(ctx, w, "__ls");
	JSValue arr;
	int32_t len = 0;

	if (!JS_IsObject(ls)) {
		JS_FreeValue(ctx, ls);
		return;
	}
	arr = JS_GetPropertyStr(ctx, ls, type);
	if (JS_IsArray(ctx, arr)) {
		JSValue lv = JS_GetPropertyStr(ctx, arr, "length");

		JS_ToInt32(ctx, &len, lv);
		JS_FreeValue(ctx, lv);
		for (int32_t i = 0; i < len; i++) {
			JSValue fn = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
			JSValue r;

			if (JS_IsFunction(ctx, fn)) {
				r = JS_Call(ctx, fn, w, 1, &ev);
				if (JS_IsException(r))
					js_drop_exception(ctx);
				JS_FreeValue(ctx, r);
			}
			JS_FreeValue(ctx, fn);
		}
	}
	JS_FreeValue(ctx, arr);
	JS_FreeValue(ctx, ls);
}

static void js_dispatch(struct node *target, const char *type, int key)
{
	static const struct {
		const char *type, *prop;
	} props[] = {
		{ "click", "onclick" }, { "submit", "onsubmit" },
		{ "input", "oninput" }, { "keydown", "onkeydown" },
		{ "change", "onchange" },
	};
	JSContext *ctx = js_ctx;
	JSValue ev;

	if (!ctx || !target)
		return;
	ev = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, ev, "type", JS_NewString(ctx, type));
	JS_SetPropertyStr(ctx, ev, "target", js_wrap(ctx, target));
	JS_SetPropertyStr(ctx, ev, "currentTarget", JS_NULL);
	JS_SetPropertyStr(ctx, ev, "key", JS_NewString(ctx, ""));
	JS_SetPropertyStr(ctx, ev, "keyCode", JS_NewInt32(ctx, key));
	JS_SetPropertyStr(ctx, ev, "preventDefault",
			  JS_NewCFunction(ctx, js_prevent_default,
					  "preventDefault", 0));
	JS_SetPropertyStr(ctx, ev, "stopPropagation",
			  JS_NewCFunction(ctx, js_prevent_default,
					  "stopPropagation", 0));
	for (struct node *at = target; at; at = at->parent) {
		JSValue w = js_wrap(ctx, at);

		if (JS_IsObject(w)) {
			js_call_listeners(ctx, w, type, ev);
			for (size_t i = 0; i < sizeof(props) / sizeof(props[0]); i++)
				if (!strcmp(type, props[i].type)) {
					JSValue fn =
						JS_GetPropertyStr(ctx, w, props[i].prop);

					if (JS_IsFunction(ctx, fn)) {
						JSValue r = JS_Call(ctx, fn, w, 1, &ev);

						if (JS_IsException(r))
							js_drop_exception(ctx);
						JS_FreeValue(ctx, r);
					}
					JS_FreeValue(ctx, fn);
				}
		}
		JS_FreeValue(ctx, w);
	}
	JS_FreeValue(ctx, ev);
}

/* --- property access ---------------------------------------------------- */

enum {
	JP_TAG, JP_ID, JP_CLASS, JP_TEXT, JP_HTML, JP_VALUE,
	JP_PARENT, JP_FIRST, JP_LAST, JP_NEXT, JP_PREV,
	JP_DOC, JP_BODY, JP_TITLE, JP_COOKIE, JP_STYLE, JP_CLASSLIST,
};

static const char *const js_style_names[] = {
	"color", "background", "background-color", "font-size", "font-weight",
	"text-align", "text-decoration", "display", "width", "height",
	"margin", "margin-top", "margin-right", "margin-bottom", "margin-left",
	"padding", "padding-top", "padding-right", "padding-bottom",
	"padding-left", "border", "border-color", "border-width",
	"line-height", "list-style-type", "font-family",
};

#define JS_STYLE_COUNT ((int)(sizeof(js_style_names) / sizeof(js_style_names[0])))

static JSValue js_node_get(JSContext *ctx, JSValueConst this_val, int magic)
{
	struct node *n = js_node_of(ctx, this_val);
	struct jstr b = { 0 };
	JSValue r;

	switch (magic) {
	case JP_TAG:
		return JS_NewString(ctx, n && n->tag ? n->tag : "#text");
	case JP_ID:
	case JP_CLASS: {
		const char *v = n ? attr_get(n, magic == JP_ID ? "id" : "class") : NULL;

		return JS_NewString(ctx, v ? v : "");
	}
	case JP_TEXT:
		text_content_of(n, &b);
		r = JS_NewStringLen(ctx, b.s ? b.s : "", b.len);
		free(b.s);
		return r;
	case JP_HTML:
		serialize_node(n, &b);
		r = JS_NewStringLen(ctx, b.s ? b.s : "", b.len);
		free(b.s);
		return r;
	case JP_VALUE: {
		char *u = NULL;

		for (int i = 0; i < nwidget; i++)
			if (widgets[i].node == n && widgets[i].kind == W_TEXT) {
				u = utf8_from_wcs(widgets[i].value, NULL);
				break;
			}
		if (!u) {
			const char *v = n ? attr_get(n, "value") : NULL;

			r = JS_NewString(ctx, v ? v : "");
		} else {
			r = JS_NewString(ctx, u);
			free(u);
		}
		return r;
	}
	case JP_PARENT:
		return js_wrap(ctx, n ? n->parent : NULL);
	case JP_FIRST:
		return js_wrap(ctx, n ? n->first : NULL);
	case JP_LAST:
		return js_wrap(ctx, n ? n->last : NULL);
	case JP_NEXT:
		return js_wrap(ctx, n ? n->next : NULL);
	case JP_PREV: {
		struct node *prev = NULL;

		if (n && n->parent)
			for (struct node *c = n->parent->first; c; c = c->next) {
				if (c->next == n)
					prev = c;
				if (c == n)
					break;
			}
		return js_wrap(ctx, prev);
	}
	case JP_DOC: {
		struct node *root = root_of(n);

		return js_wrap(ctx, root);
	}
	case JP_BODY:
		return js_wrap(ctx, n ? find_element(root_of(n), "body") : NULL);
	case JP_TITLE: {
		struct node *t = n ? find_element(root_of(n), "title") : NULL;
		struct jstr tb = { 0 };

		if (t)
			text_content_of(t, &tb);
		r = JS_NewStringLen(ctx, tb.s ? tb.s : "", tb.len);
		free(tb.s);
		return r;
	}
	case JP_COOKIE:
		return JS_NewString(ctx, "");
	case JP_STYLE: {
		JSValue o = JS_NewObjectClass(ctx, (int)js_style_class);

		if (JS_IsException(o)) {
			js_drop_exception(ctx);
			return JS_NULL;
		}
		JS_SetOpaque(o, n);
		return o;
	}
	case JP_CLASSLIST: {
		JSValue o = JS_NewObjectClass(ctx, (int)js_classlist_class);

		if (JS_IsException(o)) {
			js_drop_exception(ctx);
			return JS_NULL;
		}
		JS_SetOpaque(o, n);
		return o;
	}
	default:
		return JS_NULL;
	}
}

/* Drop any "name:...;" the property already owns, then append the value. */
static void js_css_replace(struct node *n, const char *name, const char *value)
{
	char out[sizeof(n->js_css)];
	size_t o = 0, nlen = strlen(name);
	const char *p = n->js_css;

	while (*p && o + 8 < sizeof(out)) {
		const char *semi = strchr(p, ';');
		size_t dlen = semi ? (size_t)(semi - p + 1) : strlen(p);
		bool match = strncmp(p, name, nlen) == 0 && p[nlen] == ':';

		if (!match) {
			if (o + dlen >= sizeof(out))
				break;
			memcpy(out + o, p, dlen);
			o += dlen;
		}
		p = semi ? semi + 1 : p + dlen;
	}
	if (o + strlen(name) + strlen(value) + 3 < sizeof(out)) {
		memcpy(out + o, name, nlen);
		o += nlen;
		out[o++] = ':';
		memcpy(out + o, value, strlen(value));
		o += strlen(value);
		out[o++] = ';';
	}
	out[o] = 0;
	memcpy(n->js_css, out, sizeof(n->js_css));
	js_dirty = true;
}

static JSValue js_node_set(JSContext *ctx, JSValueConst this_val,
			   JSValueConst val, int magic)
{
	struct node *n = js_node_of(ctx, this_val);
	const char *s;

	if (!n)
		return JS_UNDEFINED;
	switch (magic) {
	case JP_ID:
	case JP_CLASS:
		s = JS_ToCString(ctx, val);
		if (s) {
			attr_set(n, magic == JP_ID ? "id" : "class", s);
			JS_FreeCString(ctx, s);
			js_dirty = true;
		}
		break;
	case JP_TEXT:
		s = JS_ToCString(ctx, val);
		if (s) {
			wchar_t *w = wcs_from_utf8(s, NULL);

			n->first = n->last = NULL;
			if (w) {
				struct node *t = new_node(NULL, true);

				if (t) {
					t->text = w;
					append_child(n, t);
				}
			}
			JS_FreeCString(ctx, s);
			js_dirty = true;
		}
		break;
	case JP_HTML:
		s = JS_ToCString(ctx, val);
		if (s) {
			n->first = n->last = NULL;
			if (*s)
				parse_into(s, strlen(s), n);
			if (sheet_len > sheet_parsed) {
				parse_stylesheet(sheet + sheet_parsed);
				sheet_parsed = sheet_len;
				if (nrules > 1)
					qsort(rules, (size_t)nrules,
					      sizeof(rules[0]), rule_cmp);
			}
			JS_FreeCString(ctx, s);
			js_dirty = true;
		}
		break;
	case JP_VALUE:
		s = JS_ToCString(ctx, val);
		if (s) {
			wchar_t *w = wcs_from_utf8(s, NULL);

			for (int i = 0; i < nwidget; i++)
				if (widgets[i].node == n &&
				    widgets[i].kind == W_TEXT && w) {
					size_t len = wcslen(w);

					len = len < 95 ? len : 95;
					wmemcpy(widgets[i].value, w, len);
					widgets[i].value[len] = 0;
				}
			attr_set(n, "value", s);
			JS_FreeCString(ctx, s);
			js_dirty = true;
		}
		break;
	case JP_TITLE: {
		struct node *t = find_element(root_of(n), "title");

		s = JS_ToCString(ctx, val);
		if (t && s) {
			wchar_t *w = wcs_from_utf8(s, NULL);

			t->first = t->last = NULL;
			if (w) {
				struct node *tn = new_node(NULL, true);

				if (tn) {
					tn->text = w;
					append_child(t, tn);
				}
			}
		}
		if (s)
			JS_FreeCString(ctx, s);
		break;
	}
	default:
		break;
	}
	return JS_UNDEFINED;
}

/* --- element methods ---------------------------------------------------- */

static JSValue js_get_attribute(JSContext *ctx, JSValueConst this_val,
				int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	const char *key, *v;
	JSValue r;

	if (argc < 1)
		return JS_NULL;
	key = JS_ToCString(ctx, argv[0]);
	if (!key)
		return JS_NULL;
	v = n ? attr_get(n, key) : NULL;
	r = v ? JS_NewString(ctx, v) : JS_NULL;
	JS_FreeCString(ctx, key);
	return r;
}

static JSValue js_set_attribute(JSContext *ctx, JSValueConst this_val,
				int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	const char *key, *val;

	if (argc < 2 || !n)
		return JS_UNDEFINED;
	key = JS_ToCString(ctx, argv[0]);
	val = JS_ToCString(ctx, argv[1]);
	if (key && val) {
		attr_set(n, key, val);
		js_dirty = true;
	}
	if (key)
		JS_FreeCString(ctx, key);
	if (val)
		JS_FreeCString(ctx, val);
	return JS_UNDEFINED;
}

static JSValue js_remove_attribute(JSContext *ctx, JSValueConst this_val,
				   int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	const char *key;

	if (argc < 1 || !n)
		return JS_UNDEFINED;
	key = JS_ToCString(ctx, argv[0]);
	if (!key)
		return JS_UNDEFINED;
	for (int i = 0; i < n->nattr; i++)
		if (!strcasecmp(n->attrs[i].key, key)) {
			for (int j = i; j + 1 < n->nattr; j++)
				n->attrs[j] = n->attrs[j + 1];
			n->nattr--;
			js_dirty = true;
			break;
		}
	JS_FreeCString(ctx, key);
	return JS_UNDEFINED;
}

static JSValue js_append_child(JSContext *ctx, JSValueConst this_val,
			       int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	struct node *child;

	if (argc < 1 || !n)
		return JS_NULL;
	child = js_node_of(ctx, argv[0]);
	if (!child || child == n)
		return JS_DupValue(ctx, argv[0]);
	for (struct node *p = n; p; p = p->parent)
		if (p == child)
			return JS_DupValue(ctx, argv[0]);
	js_detach(child);
	child->parent = n;
	child->next = NULL;
	if (n->last)
		n->last->next = child;
	else
		n->first = child;
	n->last = child;
	js_dirty = true;
	return JS_DupValue(ctx, argv[0]);
}

static JSValue js_insert_before(JSContext *ctx, JSValueConst this_val,
				int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	struct node *child, *ref = NULL;

	if (argc < 1 || !n)
		return JS_NULL;
	child = js_node_of(ctx, argv[0]);
	if (!child || child == n)
		return JS_DupValue(ctx, argv[0]);
	if (argc > 1)
		ref = js_node_of(ctx, argv[1]);
	if (!ref || ref->parent != n)
		return js_append_child(ctx, this_val, argc, argv);
	js_detach(child);
	child->parent = n;
	if (n->first == ref) {
		child->next = ref;
		n->first = child;
	} else {
		for (struct node *c = n->first; c; c = c->next)
			if (c->next == ref) {
				c->next = child;
				break;
			}
		child->next = ref;
	}
	js_dirty = true;
	return JS_DupValue(ctx, argv[0]);
}

static JSValue js_remove_child(JSContext *ctx, JSValueConst this_val,
			       int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	struct node *child;

	if (argc < 1 || !n)
		return JS_NULL;
	child = js_node_of(ctx, argv[0]);
	if (!child || child->parent != n)
		return JS_NULL;
	js_detach(child);
	js_dirty = true;
	return JS_DupValue(ctx, argv[0]);
}

static JSValue js_remove_self(JSContext *ctx, JSValueConst this_val,
			      int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);

	(void)argc;
	(void)argv;
	if (n) {
		js_detach(n);
		js_dirty = true;
	}
	return JS_UNDEFINED;
}

static JSValue js_add_listener(JSContext *ctx, JSValueConst this_val,
			       int argc, JSValueConst *argv)
{
	const char *type;
	JSValue ls, arr;
	int32_t len = 0;

	if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
		return JS_UNDEFINED;
	type = JS_ToCString(ctx, argv[0]);
	if (!type)
		return JS_UNDEFINED;
	ls = JS_GetPropertyStr(ctx, this_val, "__ls");
	if (!JS_IsObject(ls)) {
		JS_FreeValue(ctx, ls);
		ls = JS_NewObject(ctx);
		JS_SetPropertyStr(ctx, this_val, "__ls", JS_DupValue(ctx, ls));
	}
	arr = JS_GetPropertyStr(ctx, ls, type);
	if (!JS_IsArray(ctx, arr)) {
		JS_FreeValue(ctx, arr);
		arr = JS_NewArray(ctx);
		JS_SetPropertyStr(ctx, ls, type, JS_DupValue(ctx, arr));
	} else {
		JSValue lv = JS_GetPropertyStr(ctx, arr, "length");

		JS_ToInt32(ctx, &len, lv);
		JS_FreeValue(ctx, lv);
	}
	JS_SetPropertyUint32(ctx, arr, (uint32_t)len, JS_DupValue(ctx, argv[1]));
	JS_FreeValue(ctx, arr);
	JS_FreeValue(ctx, ls);
	JS_FreeCString(ctx, type);
	return JS_UNDEFINED;
}

static JSValue js_remove_listener(JSContext *ctx, JSValueConst this_val,
				  int argc, JSValueConst *argv)
{
	(void)ctx;
	(void)this_val;
	(void)argc;
	(void)argv;
	/* v1: listener removal is a no-op; pages rebind instead. */
	return JS_UNDEFINED;
}

static struct node *search_tree(struct node *root, const struct rule *r,
				struct node **found, JSContext *ctx, JSValue arr,
				bool all, int *count)
{
	if (!root)
		return NULL;
	for (struct node *c = root->first; c; c = c->next) {
		struct node *hit;

		if (c->tag && match_chain(r->chain, r->nchain, c)) {
			if (!all)
				return c;
			JS_SetPropertyUint32(ctx, arr, (uint32_t)(*count)++,
					     js_wrap(ctx, c));
		}
		hit = search_tree(c, r, found, ctx, arr, all, count);
		if (hit && !all)
			return hit;
	}
	return NULL;
}

static void parse_query(JSContext *ctx, JSValueConst sel_val, struct rule *r,
			char *sel, size_t cap)
{
	const char *s = JS_ToCString(ctx, sel_val);
	size_t o = 0;

	sel[0] = 0;
	if (!s)
		return;
	/* v1: the first comma-separated selector only. */
	while (s[o] && s[o] != ',' && o + 1 < cap) {
		sel[o] = s[o];
		o++;
	}
	sel[o] = 0;
	JS_FreeCString(ctx, s);
	parse_selector(sel, strlen(sel), r);
}

static JSValue js_query_selector(JSContext *ctx, JSValueConst this_val,
				 int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	struct rule r;
	char sel[128];
	struct node *hit;
	int count = 0;

	if (argc < 1 || !n)
		return JS_NULL;
	parse_query(ctx, argv[0], &r, sel, sizeof(sel));
	if (!r.nchain)
		return JS_NULL;
	hit = search_tree(n, &r, NULL, ctx, JS_UNDEFINED, false, &count);
	return js_wrap(ctx, hit);
}

static JSValue js_query_selector_all(JSContext *ctx, JSValueConst this_val,
				     int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	struct rule r;
	char sel[128];
	JSValue arr;
	int count = 0;

	if (argc < 1 || !n)
		return JS_NewArray(ctx);
	parse_query(ctx, argv[0], &r, sel, sizeof(sel));
	arr = JS_NewArray(ctx);
	if (r.nchain)
		search_tree(n, &r, NULL, ctx, arr, true, &count);
	return arr;
}

static struct node *find_by_id(struct node *n, const char *id)
{
	if (!n)
		return NULL;
	if (n->tag) {
		const char *v = attr_get(n, "id");

		if (v && !strcmp(v, id))
			return n;
	}
	for (struct node *c = n->first; c; c = c->next) {
		struct node *hit = find_by_id(c, id);

		if (hit)
			return hit;
	}
	return NULL;
}

static JSValue js_get_element_by_id(JSContext *ctx, JSValueConst this_val,
				    int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);
	const char *id;
	struct node *hit;

	if (argc < 1 || !n)
		return JS_NULL;
	id = JS_ToCString(ctx, argv[0]);
	if (!id)
		return JS_NULL;
	hit = find_by_id(n, id);
	JS_FreeCString(ctx, id);
	return js_wrap(ctx, hit);
}

static JSValue js_create_element(JSContext *ctx, JSValueConst this_val,
				 int argc, JSValueConst *argv)
{
	char tag[32];
	const char *s;
	struct node *n;

	(void)this_val;
	if (argc < 1)
		return JS_NULL;
	s = JS_ToCString(ctx, argv[0]);
	if (!s)
		return JS_NULL;
	snprintf(tag, sizeof(tag), "%s", s);
	JS_FreeCString(ctx, s);
	for (size_t i = 0; tag[i]; i++)
		tag[i] = (char)tolower((unsigned char)tag[i]);
	n = new_node(arena_str(tag, strlen(tag)), false);
	js_dirty = true;
	return js_wrap(ctx, n);
}

static JSValue js_create_text(JSContext *ctx, JSValueConst this_val,
			      int argc, JSValueConst *argv)
{
	struct node *n;
	const char *s;

	(void)this_val;
	if (argc < 1)
		return JS_NULL;
	s = JS_ToCString(ctx, argv[0]);
	if (!s)
		return JS_NULL;
	n = new_node(NULL, true);
	if (n)
		n->text = wcs_from_utf8(s, NULL);
	JS_FreeCString(ctx, s);
	js_dirty = true;
	return js_wrap(ctx, n);
}

static JSValue js_click_method(JSContext *ctx, JSValueConst this_val,
			       int argc, JSValueConst *argv)
{
	struct node *n = js_node_of(ctx, this_val);

	(void)argc;
	(void)argv;
	js_dispatch(n, "click", 0);
	return JS_UNDEFINED;
}

/* --- style and classList objects ---------------------------------------- */

static JSValue js_style_get(JSContext *ctx, JSValueConst this_val, int magic)
{
	struct node *n = JS_GetOpaque(this_val, js_style_class);
	const char *name;
	const char *p;

	if (!n || magic < 0 || magic >= JS_STYLE_COUNT)
		return JS_NewString(ctx, "");
	name = js_style_names[magic];
	p = n->js_css;
	while (*p) {
		const char *semi = strchr(p, ';');
		size_t dlen = semi ? (size_t)(semi - p) : strlen(p);

		if (dlen > strlen(name) && strncmp(p, name, strlen(name)) == 0 &&
		    p[strlen(name)] == ':')
			return JS_NewStringLen(ctx, p + strlen(name) + 1,
					       dlen - strlen(name) - 1);
		p = semi ? semi + 1 : p + dlen;
	}
	return JS_NewString(ctx, "");
}

static JSValue js_style_set(JSContext *ctx, JSValueConst this_val,
			    JSValueConst val, int magic)
{
	struct node *n = JS_GetOpaque(this_val, js_style_class);
	const char *s;

	if (!n || magic < 0 || magic >= JS_STYLE_COUNT)
		return JS_UNDEFINED;
	s = JS_ToCString(ctx, val);
	if (s) {
		js_css_replace(n, js_style_names[magic], s);
		JS_FreeCString(ctx, s);
	}
	return JS_UNDEFINED;
}

static struct node *cls_node(JSContext *ctx, JSValueConst this_val)
{
	(void)ctx;
	return JS_GetOpaque(this_val, js_classlist_class);
}

/* Rebuild the class attribute from a space-separated list. */
static void cls_write(struct node *n, const char *buf)
{
	attr_set(n, "class", buf);
	js_dirty = true;
}

static JSValue js_cls_add(JSContext *ctx, JSValueConst this_val, int argc,
			  JSValueConst *argv)
{
	struct node *n = cls_node(ctx, this_val);
	char out[256];
	const char *cur;
	size_t o = 0;

	if (!n || argc < 1)
		return JS_UNDEFINED;
	{
		const char *add = JS_ToCString(ctx, argv[0]);

		if (!add)
			return JS_UNDEFINED;
		cur = attr_get(n, "class");
		snprintf(out, sizeof(out), "%s", cur ? cur : "");
		if (!*out || !strstr(out, add)) {
			if (o == 0)
				o = strlen(out);
			if (o && o + 1 < sizeof(out))
				out[o++] = ' ';
			snprintf(out + o, sizeof(out) - o, "%s", add);
			cls_write(n, out);
		}
		JS_FreeCString(ctx, add);
	}
	return JS_UNDEFINED;
}

static JSValue js_cls_remove(JSContext *ctx, JSValueConst this_val, int argc,
			     JSValueConst *argv)
{
	struct node *n = cls_node(ctx, this_val);
	const char *cur, *rm;
	char out[256];
	size_t o = 0;

	if (!n || argc < 1)
		return JS_UNDEFINED;
	cur = attr_get(n, "class");
	rm = JS_ToCString(ctx, argv[0]);
	if (!cur || !rm) {
		if (rm)
			JS_FreeCString(ctx, rm);
		return JS_UNDEFINED;
	}
	{
		const char *p = cur;
		size_t rlen = strlen(rm);

		while (*p) {
			size_t len = 0;

			while (p[len] && !isspace((unsigned char)p[len]))
				len++;
			if (!(len == rlen && !strncmp(p, rm, rlen)) &&
			    o + len + 2 < sizeof(out)) {
				if (o)
					out[o++] = ' ';
				memcpy(out + o, p, len);
				o += len;
			}
			p += len;
			while (*p && isspace((unsigned char)*p))
				p++;
		}
	}
	out[o] = 0;
	cls_write(n, out);
	JS_FreeCString(ctx, rm);
	return JS_UNDEFINED;
}

static JSValue js_cls_contains(JSContext *ctx, JSValueConst this_val, int argc,
			       JSValueConst *argv)
{
	struct node *n = cls_node(ctx, this_val);
	const char *c;
	bool has = false;

	if (!n || argc < 1)
		return JS_FALSE;
	c = JS_ToCString(ctx, argv[0]);
	if (c) {
		has = class_is(n, c);
		JS_FreeCString(ctx, c);
	}
	return JS_NewBool(ctx, has);
}

static JSValue js_cls_toggle(JSContext *ctx, JSValueConst this_val, int argc,
			     JSValueConst *argv)
{
	JSValue has = js_cls_contains(ctx, this_val, argc, argv);
	bool on = JS_ToBool(ctx, has);

	JS_FreeValue(ctx, has);
	if (argc >= 1) {
		if (on)
			js_cls_remove(ctx, this_val, argc, argv);
		else
			js_cls_add(ctx, this_val, argc, argv);
	}
	return JS_NewBool(ctx, !on);
}

/* --- timers and console ------------------------------------------------- */

static JSValue js_set_timer(JSContext *ctx, JSValueConst this_val, int argc,
			    JSValueConst *argv, int magic)
{
	int64_t ms = 0;
	int slot = -1;
	char key[16];

	(void)this_val;
	if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
		return JS_NewInt32(ctx, -1);
	if (argc > 1)
		JS_ToInt64(ctx, &ms, argv[1]);
	if (ms < 0)
		ms = 0;
	for (int i = 0; i < 32; i++)
		if (!js_timers[i].id) {
			slot = i;
			break;
		}
	if (slot < 0)
		return JS_NewInt32(ctx, -1);
	js_timer_seq++;
	js_timers[slot].id = js_timer_seq;
	js_timers[slot].due = now_ms() + ms;
	js_timers[slot].interval = magic ? (ms > 0 ? ms : 1) : 0;
	snprintf(key, sizeof(key), "t%d", js_timers[slot].id);
	JS_SetPropertyStr(ctx, js_registry, key, JS_DupValue(ctx, argv[0]));
	return JS_NewInt32(ctx, js_timers[slot].id);
}

static JSValue js_clear_timer(JSContext *ctx, JSValueConst this_val, int argc,
			      JSValueConst *argv)
{
	int id = 0;
	char key[16];

	(void)this_val;
	if (argc < 1)
		return JS_UNDEFINED;
	JS_ToInt32(ctx, &id, argv[0]);
	for (int i = 0; i < 32; i++)
		if (js_timers[i].id == id && id) {
			js_timers[i].id = 0;
			snprintf(key, sizeof(key), "t%d", id);
			JS_SetPropertyStr(ctx, js_registry, key, JS_UNDEFINED);
			break;
		}
	return JS_UNDEFINED;
}

static JSValue js_console_write(JSContext *ctx, JSValueConst this_val,
				int argc, JSValueConst *argv)
{
	(void)this_val;
	(void)argc;
	(void)argv;
	/* Diagnostics stay out of the status line; keep the call harmless. */
	return JS_UNDEFINED;
}

/* Fire every timer that is due. Returns true when a callback ran. */
static bool js_pump_timers(void)
{
	bool woke = false;

	if (!js_ctx)
		return false;
	for (int i = 0; i < 32; i++) {
		char key[16];
		JSValue fn, r;

		if (!js_timers[i].id || js_timers[i].due > now_ms())
			continue;
		snprintf(key, sizeof(key), "t%d", js_timers[i].id);
		fn = JS_GetPropertyStr(js_ctx, js_registry, key);
		if (js_timers[i].interval)
			js_timers[i].due = now_ms() + js_timers[i].interval;
		else {
			js_timers[i].id = 0;
			JS_SetPropertyStr(js_ctx, js_registry, key, JS_UNDEFINED);
		}
		if (JS_IsFunction(js_ctx, fn)) {
			js_deadline = now_ms() + 100;
			r = JS_Call(js_ctx, fn, JS_UNDEFINED, 0, NULL);
			if (JS_IsException(r))
				js_drop_exception(js_ctx);
			JS_FreeValue(js_ctx, r);
			woke = true;
		}
		JS_FreeValue(js_ctx, fn);
	}
	return woke;
}

/* --- context lifecycle and script execution ----------------------------- */

static const JSCFunctionListEntry js_node_entries[] = {
	JS_CGETSET_MAGIC_DEF("tagName", js_node_get, NULL, JP_TAG),
	JS_CGETSET_MAGIC_DEF("id", js_node_get, js_node_set, JP_ID),
	JS_CGETSET_MAGIC_DEF("className", js_node_get, js_node_set, JP_CLASS),
	JS_CGETSET_MAGIC_DEF("textContent", js_node_get, js_node_set, JP_TEXT),
	JS_CGETSET_MAGIC_DEF("innerHTML", js_node_get, js_node_set, JP_HTML),
	JS_CGETSET_MAGIC_DEF("value", js_node_get, js_node_set, JP_VALUE),
	JS_CGETSET_MAGIC_DEF("parentNode", js_node_get, NULL, JP_PARENT),
	JS_CGETSET_MAGIC_DEF("parentElement", js_node_get, NULL, JP_PARENT),
	JS_CGETSET_MAGIC_DEF("firstChild", js_node_get, NULL, JP_FIRST),
	JS_CGETSET_MAGIC_DEF("lastChild", js_node_get, NULL, JP_LAST),
	JS_CGETSET_MAGIC_DEF("nextSibling", js_node_get, NULL, JP_NEXT),
	JS_CGETSET_MAGIC_DEF("previousSibling", js_node_get, NULL, JP_PREV),
	JS_CGETSET_MAGIC_DEF("documentElement", js_node_get, NULL, JP_DOC),
	JS_CGETSET_MAGIC_DEF("body", js_node_get, NULL, JP_BODY),
	JS_CGETSET_MAGIC_DEF("title", js_node_get, js_node_set, JP_TITLE),
	JS_CGETSET_MAGIC_DEF("cookie", js_node_get, NULL, JP_COOKIE),
	JS_CGETSET_MAGIC_DEF("style", js_node_get, NULL, JP_STYLE),
	JS_CGETSET_MAGIC_DEF("classList", js_node_get, NULL, JP_CLASSLIST),
	JS_CFUNC_DEF("getAttribute", 1, js_get_attribute),
	JS_CFUNC_DEF("setAttribute", 2, js_set_attribute),
	JS_CFUNC_DEF("removeAttribute", 1, js_remove_attribute),
	JS_CFUNC_DEF("appendChild", 1, js_append_child),
	JS_CFUNC_DEF("insertBefore", 2, js_insert_before),
	JS_CFUNC_DEF("removeChild", 1, js_remove_child),
	JS_CFUNC_DEF("remove", 0, js_remove_self),
	JS_CFUNC_DEF("addEventListener", 2, js_add_listener),
	JS_CFUNC_DEF("removeEventListener", 2, js_remove_listener),
	JS_CFUNC_DEF("querySelector", 1, js_query_selector),
	JS_CFUNC_DEF("querySelectorAll", 1, js_query_selector_all),
	JS_CFUNC_DEF("getElementById", 1, js_get_element_by_id),
	JS_CFUNC_DEF("createElement", 1, js_create_element),
	JS_CFUNC_DEF("createTextNode", 1, js_create_text),
	JS_CFUNC_DEF("click", 0, js_click_method),
};

static const JSCFunctionListEntry js_style_entries[] = {
	JS_CGETSET_MAGIC_DEF("color", js_style_get, js_style_set, 0),
	JS_CGETSET_MAGIC_DEF("background", js_style_get, js_style_set, 1),
	JS_CGETSET_MAGIC_DEF("backgroundColor", js_style_get, js_style_set, 2),
	JS_CGETSET_MAGIC_DEF("fontSize", js_style_get, js_style_set, 3),
	JS_CGETSET_MAGIC_DEF("fontWeight", js_style_get, js_style_set, 4),
	JS_CGETSET_MAGIC_DEF("textAlign", js_style_get, js_style_set, 5),
	JS_CGETSET_MAGIC_DEF("textDecoration", js_style_get, js_style_set, 6),
	JS_CGETSET_MAGIC_DEF("display", js_style_get, js_style_set, 7),
	JS_CGETSET_MAGIC_DEF("width", js_style_get, js_style_set, 8),
	JS_CGETSET_MAGIC_DEF("height", js_style_get, js_style_set, 9),
	JS_CGETSET_MAGIC_DEF("margin", js_style_get, js_style_set, 10),
	JS_CGETSET_MAGIC_DEF("marginTop", js_style_get, js_style_set, 11),
	JS_CGETSET_MAGIC_DEF("marginRight", js_style_get, js_style_set, 12),
	JS_CGETSET_MAGIC_DEF("marginBottom", js_style_get, js_style_set, 13),
	JS_CGETSET_MAGIC_DEF("marginLeft", js_style_get, js_style_set, 14),
	JS_CGETSET_MAGIC_DEF("padding", js_style_get, js_style_set, 15),
	JS_CGETSET_MAGIC_DEF("paddingTop", js_style_get, js_style_set, 16),
	JS_CGETSET_MAGIC_DEF("paddingRight", js_style_get, js_style_set, 17),
	JS_CGETSET_MAGIC_DEF("paddingBottom", js_style_get, js_style_set, 18),
	JS_CGETSET_MAGIC_DEF("paddingLeft", js_style_get, js_style_set, 19),
	JS_CGETSET_MAGIC_DEF("border", js_style_get, js_style_set, 20),
	JS_CGETSET_MAGIC_DEF("borderColor", js_style_get, js_style_set, 21),
	JS_CGETSET_MAGIC_DEF("borderWidth", js_style_get, js_style_set, 22),
	JS_CGETSET_MAGIC_DEF("lineHeight", js_style_get, js_style_set, 23),
	JS_CGETSET_MAGIC_DEF("listStyleType", js_style_get, js_style_set, 24),
	JS_CGETSET_MAGIC_DEF("fontFamily", js_style_get, js_style_set, 25),
};

static const JSCFunctionListEntry js_classlist_entries[] = {
	JS_CFUNC_DEF("add", 1, js_cls_add),
	JS_CFUNC_DEF("remove", 1, js_cls_remove),
	JS_CFUNC_DEF("contains", 1, js_cls_contains),
	JS_CFUNC_DEF("toggle", 1, js_cls_toggle),
};

static void js_setup_context(JSContext *ctx)
{
	JSValue proto, g, console, loc, nav;

	proto = JS_NewObject(ctx);
	JS_SetPropertyFunctionList(ctx, proto, js_node_entries,
				   (int)(sizeof(js_node_entries) /
					 sizeof(js_node_entries[0])));
	JS_SetClassProto(ctx, js_node_class, proto);

	proto = JS_NewObject(ctx);
	JS_SetPropertyFunctionList(ctx, proto, js_style_entries,
				   (int)(sizeof(js_style_entries) /
					 sizeof(js_style_entries[0])));
	JS_SetClassProto(ctx, js_style_class, proto);

	proto = JS_NewObject(ctx);
	JS_SetPropertyFunctionList(ctx, proto, js_classlist_entries,
				   (int)(sizeof(js_classlist_entries) /
					 sizeof(js_classlist_entries[0])));
	JS_SetClassProto(ctx, js_classlist_class, proto);

	g = JS_GetGlobalObject(ctx);
	js_registry = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, g, "__mini", JS_DupValue(ctx, js_registry));
	JS_SetPropertyStr(ctx, g, "document", js_wrap(ctx, doc));
	JS_SetPropertyStr(ctx, g, "window", JS_DupValue(ctx, g));
	JS_SetPropertyStr(ctx, g, "self", JS_DupValue(ctx, g));
	JS_SetPropertyStr(ctx, g, "setTimeout",
			  JS_NewCFunctionMagic(ctx, js_set_timer, "setTimeout",
					       2, JS_CFUNC_generic_magic, 0));
	JS_SetPropertyStr(ctx, g, "setInterval",
			  JS_NewCFunctionMagic(ctx, js_set_timer, "setInterval",
					       2, JS_CFUNC_generic_magic, 1));
	JS_SetPropertyStr(ctx, g, "clearTimeout",
			  JS_NewCFunction(ctx, js_clear_timer, "clearTimeout", 1));
	JS_SetPropertyStr(ctx, g, "clearInterval",
			  JS_NewCFunction(ctx, js_clear_timer, "clearInterval", 1));
	console = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, console, "log",
			  JS_NewCFunction(ctx, js_console_write, "log", 1));
	JS_SetPropertyStr(ctx, console, "info",
			  JS_NewCFunction(ctx, js_console_write, "info", 1));
	JS_SetPropertyStr(ctx, console, "warn",
			  JS_NewCFunction(ctx, js_console_write, "warn", 1));
	JS_SetPropertyStr(ctx, console, "error",
			  JS_NewCFunction(ctx, js_console_write, "error", 1));
	JS_SetPropertyStr(ctx, g, "console", console);
	loc = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, loc, "href", JS_NewString(ctx, current));
	JS_SetPropertyStr(ctx, g, "location", loc);
	nav = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, nav, "userAgent",
			  JS_NewString(ctx, "Mozilla/5.0 Corex/1.0"));
	JS_SetPropertyStr(ctx, g, "navigator", nav);
	JS_FreeValue(ctx, g);
}

static JSContext *js_context(void)
{
	if (!js_rt) {
		js_rt = JS_NewRuntime();
		if (!js_rt)
			return NULL;
		JS_SetMemoryLimit(js_rt, 16 * 1024 * 1024);
		JS_SetMaxStackSize(js_rt, 1024 * 1024);
		JS_SetInterruptHandler(js_rt, js_interrupt, NULL);
	}
	if (!js_class_ready) {
		JSClassDef def = { .class_name = "Node" };

		JS_NewClassID(&js_node_class);
		JS_NewClassID(&js_style_class);
		JS_NewClassID(&js_classlist_class);
		JS_NewClass(js_rt, js_node_class, &def);
		def.class_name = "Style";
		JS_NewClass(js_rt, js_style_class, &def);
		def.class_name = "ClassList";
		JS_NewClass(js_rt, js_classlist_class, &def);
		js_class_ready = true;
	}
	if (!js_ctx) {
		js_ctx = JS_NewContext(js_rt);
		if (!js_ctx)
			return NULL;
		memset(js_timers, 0, sizeof(js_timers));
		js_timer_seq = 0;
		js_setup_context(js_ctx);
	}
	return js_ctx;
}

static void js_shutdown(void)
{
	if (js_ctx) {
		memset(js_timers, 0, sizeof(js_timers));
		JS_FreeValue(js_ctx, js_registry);
		js_registry = JS_UNDEFINED;
		JS_FreeContext(js_ctx);
		js_ctx = NULL;
	}
	js_dirty = false;
}

static void js_eval_text(const char *code, size_t len)
{
	JSContext *ctx = js_context();
	JSValue r;

	if (!ctx || !code || !len)
		return;
	js_deadline = now_ms() + 250;
	r = JS_Eval(ctx, code, len, current[0] ? current : "<page>",
		    JS_EVAL_TYPE_GLOBAL);
	if (JS_IsException(r))
		js_drop_exception(ctx);
	JS_FreeValue(ctx, r);
}

static bool js_script_type_ok(struct node *n)
{
	const char *type = attr_get(n, "type");

	if (!type || !*type)
		return true;
	return strcasestr(type, "javascript") != NULL;
}

static bool js_has_scripts(struct node *n)
{
	if (!n)
		return false;
	if (n->tag && !strcmp(n->tag, "script") && n->raw && n->raw[0] &&
	    !attr_get(n, "src") && js_script_type_ok(n))
		return true;
	for (struct node *c = n->first; c; c = c->next)
		if (js_has_scripts(c))
			return true;
	return false;
}

static void js_run_in_tree(struct node *n)
{
	if (!n)
		return;
	if (n->tag && !strcmp(n->tag, "script") && n->raw && n->raw[0] &&
	    !attr_get(n, "src") && js_script_type_ok(n))
		js_eval_text(n->raw, strlen(n->raw));
	for (struct node *c = n->first; c; c = c->next)
		js_run_in_tree(c);
}

static void js_run_scripts(void)
{
	if (!doc || !js_has_scripts(doc))
		return;
	js_run_in_tree(doc);
}

static void parse(void)
{
	/* Page scripts hold wrappers into the old tree: drop the context
	 * before the arena it points at. */
	js_shutdown();
	build_tree();
	parse_stylesheet(sheet + sheet_parsed);
	sheet_parsed = sheet_len;
	if (nrules > 1)
		qsort(rules, (size_t)nrules, sizeof(rules[0]), rule_cmp);
	layout();
	js_run_scripts();
	if (js_dirty) {
		layout();
		js_dirty = false;
	}
	top = 0;
}

/* --- resolve, normalize, entity helpers (unchanged) --------------------- */

static void normalize(char *url)
{
	char *s = url, *out = url;
	bool slashes = false;

	/* A user may type host/path, a: or //host; all are addresses. */
	if (!strncmp(s, "a:", 2))
		s += 2;
	if (s[0] == '/' && s[1] == '/') {
		s++;
		slashes = true;
	}
	for (; *s; s++) {
		if (*s == '\\') {
			if (slashes)
				continue;
		} else if (*s == '/') {
			slashes = true;
			*out++ = *s;
			while (*s == '/')
				;
			if (!*s)
				break;
		}
		*out++ = *s;
	}
	*out = 0;
}

/* Resolve a link, meta refresh, or relative stylesheet. */
static bool resolve(const char *base, const char *href, char *out, size_t cap)
{
	char scheme[8] = "";
	const char *p = href, *at;
	char rel[ADDR_CAP];
	size_t len = 0;

	while (*p && len + 1 < sizeof(rel)) {
		if (isspace((unsigned char)*p) || *p == '"' || *p == '\'')
			break;
		rel[len++] = *p++;
	}
	rel[len] = 0;
	if (!len || len >= cap)
		return false;
	for (size_t i = 0; rel[i] && i + 1 < sizeof(scheme); i++) {
		char c = (char)tolower((unsigned char)rel[i]);

		if (c == ':') {
			if (i < 2 || i >= sizeof(scheme) - 1)
				break;
			memcpy(scheme, rel, i);
			scheme[i] = 0;
			if (!strcmp(scheme, "http") || !strcmp(scheme, "https")) {
				normalize(rel);
				snprintf(out, cap, "%s", rel);
				return true;
			}
			if (!strcmp(scheme, "mailto") || !strcmp(scheme, "ftp") ||
			    !strcmp(scheme, "data"))
				return false;
			break;
		}
		if (!isalpha((unsigned char)c))
			break;
	}
	at = strstr(base, "://");
	if (!at)
		return false;
	if (!strncmp(rel, "//", 2)) {
		size_t n = 0;

		while (base[n] && base[n] != '/' && base[n] != ':' &&
		       n + 1 < cap)
			n++;
		memcpy(out, base, n);
		normalize(rel);
		snprintf(out + n, cap - n, "%s", rel);
		return true;
	}
	{
		const char *host = at + 3;
		const char *slash = strchr(host, '/');
		size_t root = slash ? (size_t)(slash - base) : strlen(base);

		if (rel[0] == '/') {
			snprintf(out, cap, "%.*s%s", (int)root, base, rel);
		} else {
			const char *q = strchr(base, '?');
			char clean[ADDR_CAP];
			char *last;
			size_t cut = q ? (size_t)(q - base) : strlen(base);

			if (cut >= sizeof(clean))
				return false;
			memcpy(clean, base, cut);
			clean[cut] = 0;
			/* The directory is the text between the last slash
			 * after the host and the end or query. */
			last = strrchr(clean, '/');
			if (!last || last < clean + root)
				last = clean + cut;
			else if (last != clean + root)
				last++;
			if (rel[0] == '#') {
				snprintf(out, cap, "%s", clean);
				return true;
			}
			{
				size_t prefix = (size_t)(last - clean);

				if (prefix + strlen(rel) + 1 >= cap)
					return false;
				memcpy(out, clean, prefix);
				snprintf(out + prefix, cap - prefix, "%s", rel);
			}
		}
	}
	{
		char *q = strchr(out, '#');

		if (q && q > out && q[-1] != '/')
			*q = 0;
	}
	normalize(out);
	return true;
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
		       "-U", "Mozilla/5.0 (X11; Corex x86_64) Corex/1.0",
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
	refresh_url[0] = 0;
	child_status = -1;
	clock_gettime(CLOCK_MONOTONIC, &started);
	loading = true;
	state = WEB_LOAD;
	focus = NULL;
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

/* --- form submit -------------------------------------------------------- */

static void url_encode(char *out, size_t cap, const char *s)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t o = 0;

	for (; *s && o + 4 < cap; s++) {
		unsigned char c = (unsigned char)*s;

		if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
			out[o++] = (char)c;
		else if (c == ' ')
			out[o++] = '+';
		else {
			out[o++] = '%';
			out[o++] = hex[c >> 4];
			out[o++] = hex[c & 15];
		}
	}
	out[o] = 0;
}

static void collect_fields(struct node *form, char *q, size_t cap)
{
	q[0] = 0;
	if (!form)
		return;
	for (struct node *n = form->first; n; n = n->next) {
		const char *name;
		char enc[256];
		char val[192];

		if (!n->tag)
			continue;
		if (!tag_is(n, "input") && !tag_is(n, "textarea") &&
		    !tag_is(n, "select"))
			continue;
		name = attr_get(n, "name");
		if (!name || !*name)
			continue;
		val[0] = 0;
		if (tag_is(n, "input")) {
			const char *type = attr_get(n, "type");
			const char *v = attr_get(n, "value");

			if (type && (!strcasecmp(type, "checkbox") ||
				     !strcasecmp(type, "radio") ||
				     !strcasecmp(type, "submit") ||
				     !strcasecmp(type, "button") ||
				     !strcasecmp(type, "reset") ||
				     !strcasecmp(type, "image") ||
				     !strcasecmp(type, "file")))
				continue;
			if (v)
				snprintf(val, sizeof(val), "%s", v);
			for (int i = 0; i < nwidget; i++)
				if (widgets[i].node == n && widgets[i].kind == W_TEXT) {
					char utf[256];
					size_t k = 0;

					for (size_t j = 0; widgets[i].value[j] &&
							     k + 5 < sizeof(utf); j++) {
						wchar_t ch = widgets[i].value[j];

						if (ch < 0x80)
							utf[k++] = (char)ch;
						else if (ch < 0x800) {
							utf[k++] = (char)(0xc0 | (ch >> 6));
							utf[k++] =
								(char)(0x80 | (ch & 0x3f));
						} else if (ch < 0x10000) {
							utf[k++] = (char)(0xe0 | (ch >> 12));
							utf[k++] = (char)(0x80 |
								((ch >> 6) & 0x3f));
							utf[k++] = (char)(0x80 | (ch & 0x3f));
						} else {
							utf[k++] = (char)(0xf0 | (ch >> 18));
							utf[k++] = (char)(0x80 |
								((ch >> 12) & 0x3f));
							utf[k++] = (char)(0x80 |
								((ch >> 6) & 0x3f));
							utf[k++] = (char)(0x80 | (ch & 0x3f));
						}
					}
					utf[k] = 0;
					snprintf(val, sizeof(val), "%s", utf);
				}
		} else if (tag_is(n, "textarea")) {
			const char *v = attr_get(n, "value");

			if (v)
				snprintf(val, sizeof(val), "%s", v);
		} else {
			for (struct node *o = n->first; o; o = o->next)
				if (o->tag && tag_is(o, "option") &&
				    attr_get(o, "selected")) {
					const char *v = attr_get(o, "value");

					if (v)
						snprintf(val, sizeof(val), "%s", v);
					break;
				}
		}
		url_encode(enc, sizeof(enc), name);
		if (strlen(q) + strlen(enc) + 3 < cap)
			strcat(q, enc);
		if (strlen(q) + 3 < cap)
			strcat(q, "=");
		url_encode(enc, sizeof(enc), val);
		if (strlen(q) + strlen(enc) + 3 < cap)
			strcat(q, enc);
		if (strlen(q) + 3 < cap)
			strcat(q, "&");
	}
	{
		size_t len = strlen(q);

		if (len && q[len - 1] == '&')
			q[len - 1] = 0;
	}
}

static void submit_widget(struct widget *w)
{
	struct node *form = NULL;
	char query[1024];
	char url[ADDR_CAP + 16];
	const char *action;

	js_dispatch(w->node, "submit", 0);
	for (struct node *n = w->node; n; n = n->parent)
		if (tag_is(n, "form")) {
			form = n;
			break;
		}
	collect_fields(form, query, sizeof(query));
	action = form ? attr_get(form, "action") : NULL;
	if (action && *action) {
		char abs[HREF_CAP];

		if (resolve(current, action, abs, sizeof(abs)))
			snprintf(url, sizeof(url), "%s", abs);
		else
			snprintf(url, sizeof(url), "%s", current);
	} else {
		snprintf(url, sizeof(url), "%s", current);
	}
	{
		char *q = strchr(url, '?');

		if (q)
			*q = 0;
	}
	if (query[0]) {
		size_t len = strlen(url);

		if (len + strlen(query) + 2 < sizeof(url)) {
			url[len] = '?';
			snprintf(url + len + 1, sizeof(url) - len - 1, "%s", query);
		}
	}
	focus = NULL;
	snprintf(address, sizeof(address), "%s", url);
	snprintf(current, sizeof(current), "%s", url);
	refresh_hops = 0;
	retry_http = false;
	start(url);
}

/* --- input -------------------------------------------------------------- */

static int max_top(void)
{
	int h = view_h();

	return total_h > h ? total_h - h : 0;
}

static void clamp_top(void)
{
	if (top > max_top())
		top = max_top();
	if (top < 0)
		top = 0;
}

void web_key(int key, int mods)
{
	(void)mods;
	if (focus && focus->kind == W_TEXT) {
		size_t n = wcslen(focus->value);

		js_dispatch(focus->node, "keydown", key);
		/* The field owns editing keys; scrolling and reload still
		 * work while it is focused. */
		switch (key) {
		case GLFW_KEY_ENTER:
			submit_widget(focus);
			return;
		case GLFW_KEY_BACKSPACE:
			if (n)
				focus->value[n - 1] = 0;
			return;
		case GLFW_KEY_TAB:
			focus->focused = false;
			focus = NULL;
			return;
		default:
			break;
		}
	}
	switch (key) {
	case GLFW_KEY_ENTER:
		if (!full)
			go();
		break;
	case GLFW_KEY_BACKSPACE:
		if (!full && address[0]) {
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
		web_scroll(visible_lines());
		break;
	case GLFW_KEY_PAGE_DOWN:
		web_scroll(-visible_lines());
		break;
	case GLFW_KEY_HOME:
		top = 0;
		break;
	case GLFW_KEY_END:
		top = total_h;
		clamp_top();
		break;
	default:
		break;
	}
}

void web_char(wchar_t ch)
{
	if (focus && focus->kind == W_TEXT) {
		size_t n = wcslen(focus->value);

		if (ch < 0x20 || ch == 0x7f)
			return;
		if (n + 1 < 96)
			focus->value[n] = ch;
		js_dispatch(focus->node, "input", 0);
		return;
	}
	{
		size_t n = strlen(address);
		int bytes;

		if (full) /* the address bar is hidden in fullscreen */
			return;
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
}

void web_scroll(int steps)
{
	top += steps * SCROLL_STEP;
	clamp_top();
}

static struct node *anchor_of(struct node *n)
{
	for (; n; n = n->parent)
		if (n->tag && !strcmp(n->tag, "a")) {
			const char *href = attr_get(n, "href");

			if (href && *href)
				return n;
		}
	return NULL;
}

/* Follow the link behind the clicked character, if any. */
static bool follow_node(struct node *n)
{
	struct node *a = anchor_of(n);
	char abs[HREF_CAP];
	const char *href;

	if (!a)
		return false;
	href = attr_get(a, "href");
	if (!href || !resolve(current, href, abs, sizeof(abs)))
		return false;
	snprintf(address, sizeof(address), "%s", abs);
	go();
	return true;
}

void web_click(int x, int y)
{
	struct rect a = RECT(0, 0, cur_w, cur_h);
	struct rect view = view_of(a);
	int doc_y;

	if (contains(full_of(a), x, y)) {
		desktop_browser_fullscreen();
		return;
	}
	if (!full) {
		if (contains(go_of(a), x, y)) {
			go();
			return;
		}
		if (contains(up_of(a), x, y)) {
			web_scroll(visible_lines());
			return;
		}
		if (contains(down_of(a), x, y)) {
			web_scroll(-visible_lines());
			return;
		}
	}
	if (!contains(view, x, y))
		return;
	if (x >= view.x + view.w - 14 && total_h > view.h) {
		int range = view.h - 8;

		if (range > 0) {
			top = (int)((long)(y - view.y - 4) * max_top() / range);
			clamp_top();
		}
		return;
	}
	doc_y = y - view.y + top;
	/* form widgets first */
	for (int i = 0; i < nwidget; i++) {
		struct widget *w = &widgets[i];
		int wx0 = view.x + PAD + w->x;

		if (doc_y >= w->y && doc_y < w->y + w->h &&
		    x >= wx0 && x < wx0 + w->w) {
			js_dispatch(w->node, "click", 0);
			if (w->kind == W_BUTTON) {
				submit_widget(w);
			} else {
				if (focus && focus != w)
					focus->focused = false;
				focus = w;
				w->focused = true;
			}
			return;
		}
	}
	if (focus) {
		focus->focused = false;
		focus = NULL;
	}
	/* text lines */
	{
		int i = 0;

		while (i < used && doc_y >= lines[i].y + lines[i].h)
			i++;
		if (i < used && doc_y >= lines[i].y) {
			int cx = x - view.x - PAD - lines[i].x0;
			int px = 0;
			struct line *l = &lines[i];
			int align = l->align;

			if (align == 1)
				px = (l->wrap - l->x0 - line_text_width(l)) / 2;
			else if (align == 2)
				px = l->wrap - l->x0 - line_text_width(l);
			if (cx >= px) {
				for (int k = 0; k < l->len; k++) {
					int w = measure_run(l->t + k, 1, l->fc[k]);

					if (cx < px + w) {
						js_dispatch(l->nd[k], "click", 0);
						if (follow_node(l->nd[k]))
							return;
						break;
					}
					px += w;
				}
			}
		}
	}
	if (y < view.y + view.h / 2)
		web_scroll(visible_lines());
	else
		web_scroll(-visible_lines());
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

/* Fullscreen hides the address bar and status line and lets the page
 * fill the screen. The desktop owns the window geometry. */
void web_fullscreen(bool on)
{
	full = on;
	clamp_top();
}

void web_close(void)
{
	stop_fetch();
	loading = false;
	retry_http = false;
	refresh_url[0] = 0;
	refresh_hops = 0;
	focus = NULL;
	js_shutdown();
	/* The next visit opens on the hint screen, not the old page. */
	state = WEB_IDLE;
	fail = 0;
}

/* A frame-driven watchdog: web_read only runs when the pipe signals, so a
 * child that hangs while keeping it open would never be reaped by read.
 * The limit is well above wget's own 15s connect/read timers. The same
 * call fires due page timers, so scripts progress between frames. */
bool web_tick(void)
{
	struct timespec now;
	bool wake = false;

	if (loading) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - started.tv_sec >= 18) {
			stop_fetch();
			finish(false);
			wake = true;
		}
	}
	if (js_pump_timers())
		wake = true;
	return wake;
}

/* --- drawing ------------------------------------------------------------ */

static struct rect view_of(struct rect a)
{
	if (full)
		return RECT(a.x + PAD, a.y + PAD, a.w - 2 * PAD, a.h - 2 * PAD);
	return RECT(a.x + PAD, a.y + ADDR_H, a.w - 2 * PAD, a.h - ADDR_H - STATUS_H);
}

/* The fullscreen button keeps the top-right corner in both modes; the
 * other controls slide left to make room for it. */
static struct rect full_of(struct rect a)
{
	return RECT(a.x + a.w - 54, a.y + 7, 42, BTN_H);
}

static struct rect go_of(struct rect a)
{
	return RECT(a.x + a.w - 202, a.y + 7, 136, BTN_H);
}

static struct rect up_of(struct rect a)
{
	return RECT(a.x + a.w - 310, a.y + 7, 42, BTN_H);
}

static struct rect down_of(struct rect a)
{
	return RECT(a.x + a.w - 256, a.y + 7, 42, BTN_H);
}

/* Four corner brackets. Outward spreads them toward the screen edges,
 * inward pulls them together to leave fullscreen. */
static void fullscreen_glyph(struct rect r, uint32_t color, bool inward)
{
	int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
	int o = inward ? 4 : 7;

	box(RECT(cx - o, cy - o, 6, 2), 0, color);
	box(RECT(cx - o, cy - o, 2, 6), 0, color);
	box(RECT(cx + o - 6, cy - o, 6, 2), 0, color);
	box(RECT(cx + o - 2, cy - o, 2, 6), 0, color);
	box(RECT(cx - o, cy + o - 2, 6, 2), 0, color);
	box(RECT(cx - o, cy + o - 6, 2, 6), 0, color);
	box(RECT(cx + o - 6, cy + o - 2, 6, 2), 0, color);
	box(RECT(cx + o - 2, cy + o - 6, 2, 6), 0, color);
}

void web_draw(struct rect area)
{
	struct rect go = go_of(area), up = up_of(area), down = down_of(area);
	struct rect full_btn = full_of(area);
	struct rect view = view_of(area);
	uint32_t fg;
	const wchar_t *status;
	uint32_t color = GRAY;

	if (area.w != cur_w || area.h != cur_h) {
		cur_w = area.w;
		cur_h = area.h;
	}
	/* A different area is a different layout width: re-wrap the
	 * document so the site fills the screen instead of the old window. */
	if (state == WEB_OK && laid_w != cur_w) {
		layout();
		laid_w = cur_w;
	}
	if (js_dirty && state == WEB_OK) {
		layout();
		js_dirty = false;
	}
	clamp_top();
	if (full) {
		/* The page covers the screen; only the exit button stays. */
		paint_bg(RECT(area.x, area.y, area.w, area.h), 0, CARD,
			 area.y - 52, area.h + 52);
		fg = button_box(full_btn, 9, NORMAL_BUTTON);
		fullscreen_glyph(full_btn, fg, true);
	} else {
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
		fg = button_box(full_btn, 9, NORMAL_BUTTON);
		fullscreen_glyph(full_btn, fg, false);
	}

	box(view, 8, body_bg);
	/* decorations: block backgrounds and borders, images, rules */
	for (int i = 0; i < ndecor; i++) {
		struct decor *d = &decors[i];
		int y = d->y - top;

		if (y + d->h < 0 || y > view.h)
			continue;
		if (d->has_fill)
			box(RECT(view.x + PAD + d->x, view.y + y, d->w, d->h),
			    d->radius, d->fill);
		if (d->has_edge)
			border(RECT(view.x + PAD + d->x, view.y + y, d->w, d->h),
			       d->radius, 1, d->edge,
			       d->has_fill ? d->fill : body_bg);
		if (d->label[0])
			center(SMALL, RECT(view.x + PAD + d->x, view.y + y, d->w,
					   d->h), 0xe8e8e8, d->label);
	}
	/* text lines with per-run colour and face */
	for (int i = 0; i < used; i++) {
		struct line *l = &lines[i];
		int vy = l->y - top;
		int x0 = 0;

		if (vy + l->h < 0 || vy > view.h)
			continue;
		if (l->align == 1)
			x0 = (l->wrap - l->x0 - line_text_width(l)) / 2;
		else if (l->align == 2)
			x0 = l->wrap - l->x0 - line_text_width(l);
		{
			int k = 0;
			int cx = view.x + PAD + l->x0 + x0;
			int cy = view.y + vy + l->h / 2;

			while (k < l->len) {
				int j = k;
				uint32_t col = l->col[k];
				int face = l->fc[k];
				bool under = l->fl[k];
				wchar_t buf[LINE_W + 1];
				int seg, w;

				while (j < l->len && l->col[j] == col &&
				       l->fc[j] == face && l->fl[j] == under)
					j++;
				seg = j - k;
				wmemcpy(buf, l->t + k, (size_t)seg);
				buf[seg] = 0;
				w = text_width(face, buf);
				text(face, cx, cy, col, L"%ls", buf);
				if (under && w > 0)
					box(RECT(cx, cy + face_height(face) / 2 + 2,
						w, 1), 0, col);
				cx += w;
				k = j;
			}
		}
	}
	/* form widgets */
	for (int i = 0; i < nwidget; i++) {
		struct widget *w = &widgets[i];
		int y = w->y - top;

		if (y + w->h < 0 || y > view.h)
			continue;
		if (w->kind == W_TEXT) {
			struct rect r = RECT(view.x + PAD + w->x, view.y + y,
					     w->w, w->h);
			wchar_t buf[96];
			int cw;

			box(r, 5, 0x262626);
			border(r, 5, 1, w->focused ? 0x9ed2ff : 0x5d5d5d, 0x262626);
			wmemcpy(buf, w->value, 95);
			buf[95] = 0;
			text(SMALL, r.x + 8, r.y + r.h / 2,
			     w->value[0] ? INK : 0x8a8a8a, L"%ls", buf);
			cw = text_width(SMALL, buf);
			if (w->focused)
				box(RECT(r.x + 8 + cw, r.y + 6, 1, r.h - 12),
				    0, 0xffffff);
		} else {
			struct rect r = RECT(view.x + PAD + w->x, view.y + y,
					     w->w, w->h);

			button_label(r, 8, NORMAL_BUTTON, BODY,
				     w->value[0] ? w->value : L"OK");
		}
	}
	if (total_h > view.h) {
		struct rect track = RECT(view.x + view.w - 10, view.y + 4, 6,
					 view.h - 8);
		long span = (long)track.h * view.h / total_h;
		int thumb = (int)span, y;

		if (thumb < 12)
			thumb = 12;
		y = track.y + (track.h - thumb) * top / (max_top() ? max_top() : 1);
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
	if (!full)
		text(SMALL, area.x + 12, area.y + area.h - 15, color, L"%ls", status);
	else if (!(state == WEB_OK && used))
		center(SMALL, view, color, status);
}
