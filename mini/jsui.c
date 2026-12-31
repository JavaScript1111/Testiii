// SPDX-License-Identifier: GPL-2.0-only
/* Standalone JavaScript CLI, not linked into the privileged panel.
 * Scripts get print() and sh() like any shell tool, plus mini.show()
 * for the app canvas: one static module, mirroring the retired one. */
#include "canvas.h"
#include "palette.h"
#include "quickjs.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

static JSContext *ctx;

static bool number(JSValue arr, int field, int fallback, int *out)
{
	JSValue v = JS_GetPropertyUint32(ctx, arr, (uint32_t)field);
	int32_t n32;
	int n;

	if (JS_IsUndefined(v)) {
		JS_FreeValue(ctx, v);
		*out = fallback;
		return true;
	}
	if (JS_ToInt32(ctx, &n32, v) < 0) {
		JS_FreeValue(ctx, v);
		return false;
	}
	JS_FreeValue(ctx, v);
	n = n32;
	if (n < 0 || n > 0xffffff) {
		JS_ThrowRangeError(ctx, "invalid value at field %d", field + 1);
		return false;
	}
	*out = n;
	return true;
}

static bool widget(JSValue arr, struct widget *w)
{
	JSValue tv = JS_GetPropertyUint32(ctx, arr, 0);
	size_t tlen = 0;
	const char *ts = JS_ToCStringLen(ctx, &tlen, tv);
	int field = 3;

	if (!ts || JS_HasException(ctx)) {
		JS_FreeValue(ctx, tv);
		return false;
	}
	if (!strcmp(ts, "text"))
		w->type = LABEL;
	else if (!strcmp(ts, "button"))
		w->type = BUTTON;
	else if (!strcmp(ts, "box"))
		w->type = BLOCK;
	else {
		JS_FreeCString(ctx, ts);
		JS_FreeValue(ctx, tv);
		JS_ThrowRangeError(ctx, "invalid widget type");
		return false;
	}
	JS_FreeCString(ctx, ts);
	JS_FreeValue(ctx, tv);
	if (!number(arr, 1, 0, &w->x) || !number(arr, 2, 0, &w->y))
		return false;
	if (w->type == LABEL) {
		w->w = CANVAS_W - w->x;
		w->h = 28;
	} else {
		if (!number(arr, field++, 100, &w->w) ||
		    !number(arr, field++, 42, &w->h))
			return false;
	}
	if (w->type != BLOCK) {
		JSValue lv = JS_GetPropertyUint32(ctx, arr, (uint32_t)field++);
		size_t len = 0;
		const char *s = JS_ToCStringLen(ctx, &len, lv);

		if (!s || JS_HasException(ctx)) {
			JS_FreeValue(ctx, lv);
			return false;
		}
		if (len >= sizeof(w->text) || memchr(s, 0, len)) {
			JS_FreeCString(ctx, s);
			JS_FreeValue(ctx, lv);
			JS_ThrowRangeError(ctx, "invalid label (127 bytes max)");
			return false;
		}
		memcpy(w->text, s, len);
		JS_FreeCString(ctx, s);
		JS_FreeValue(ctx, lv);
	}
	return number(arr, field, w->type == LABEL ? INK :
		      w->type == BUTTON ? BUTTON_BG : PRIMARY, (int *)&w->color);
}

static JSValue mini_show(JSContext *self, JSValue this_val, int argc, JSValue *argv)
{
	struct canvas frame = { 0 };
	struct canvas_event input;
	JSValue lenv, ret;
	ssize_t n;
	int32_t n32;
	int count, i;

	(void)self;
	(void)this_val;
	if (argc < 1)
		return JS_ThrowRangeError(ctx, "show needs a widget array");
	lenv = JS_GetPropertyStr(ctx, argv[0], "length");
	if (JS_ToInt32(ctx, &n32, lenv) < 0) {
		JS_FreeValue(ctx, lenv);
		return JS_EXCEPTION;
	}
	count = n32;
	JS_FreeValue(ctx, lenv);
	if (count < 0)
		count = 0;
	if (count > MAX_WIDGETS)
		return JS_ThrowRangeError(ctx, "too many widgets");
	frame.count = count;
	for (i = 0; i < count; i++) {
		JSValue el = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
		bool ok = !JS_HasException(ctx) && widget(el, &frame.items[i]);

		JS_FreeValue(ctx, el);
		if (!ok)
			return JS_EXCEPTION;
		if (!valid_widget(&frame.items[i]))
			return JS_ThrowRangeError(ctx, "widget %d outside canvas", i + 1);
	}
	if (send(CANVAS_FD, &frame, sizeof(frame), MSG_NOSIGNAL) != sizeof(frame))
		return JS_ThrowRangeError(ctx, "open this app in Files and click Run");
	do {
		n = recv(CANVAS_FD, &input, sizeof(input), 0);
	} while (n < 0 && errno == EINTR);
	if (n != sizeof(input))
		return JS_ThrowRangeError(ctx, "window closed");
	ret = JS_NewArray(ctx);
	JS_SetPropertyUint32(ctx, ret, 0, JS_NewInt32(ctx, input.hit));
	JS_SetPropertyUint32(ctx, ret, 1, JS_NewInt32(ctx, input.x));
	JS_SetPropertyUint32(ctx, ret, 2, JS_NewInt32(ctx, input.y));
	return ret;
}

static JSValue mini_print(JSContext *self, JSValue this_val, int argc, JSValue *argv)
{
	int i;

	(void)self;
	(void)this_val;
	for (i = 0; i < argc; i++) {
		const char *s = JS_ToCString(ctx, argv[i]);

		if (!s)
			return JS_EXCEPTION;
		fputs(s, stdout);
		JS_FreeCString(ctx, s);
		putchar(i + 1 < argc ? ' ' : '\n');
	}
	if (!argc)
		putchar('\n');
	fflush(stdout);
	return JS_UNDEFINED;
}

static JSValue mini_sh(JSContext *self, JSValue this_val, int argc, JSValue *argv)
{
	const char *s;
	int rc;

	(void)self;
	(void)this_val;
	if (argc < 1)
		return JS_ThrowRangeError(ctx, "sh needs a command");
	s = JS_ToCString(ctx, argv[0]);
	if (!s)
		return JS_EXCEPTION;
	rc = system(s);
	JS_FreeCString(ctx, s);
	return JS_NewInt32(ctx, rc);
}

static int eval(const char *src, size_t len, const char *name, bool report)
{
	JSValue v = JS_Eval(ctx, src, len, name, JS_EVAL_TYPE_GLOBAL);

	if (JS_IsException(v)) {
		JSValue e = JS_GetException(ctx);
		const char *s = JS_ToCString(ctx, e);

		fprintf(stderr, "%s\n", s ? s : "error");
		if (s)
			JS_FreeCString(ctx, s);
		JS_FreeValue(ctx, e);
		return 1;
	}
	if (report && !JS_IsUndefined(v)) {
		const char *s = JS_ToCString(ctx, v);

		if (s) {
			puts(s);
			JS_FreeCString(ctx, s);
		}
	}
	JS_FreeValue(ctx, v);
	return 0;
}

int main(int argc, char **argv)
{
	JSRuntime *rt = JS_NewRuntime();
	JSValue global, mini;
	int rc = 0;

	if (!rt)
		return 1;
	ctx = JS_NewContext(rt);
	if (!ctx) {
		JS_FreeRuntime(rt);
		return 1;
	}
	global = JS_GetGlobalObject(ctx);
	mini = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, mini, "show",
			  JS_NewCFunction(ctx, mini_show, "show", 1));
	JS_SetPropertyStr(ctx, global, "mini", mini);
	JS_SetPropertyStr(ctx, global, "print",
			  JS_NewCFunction(ctx, mini_print, "print", 0));
	JS_SetPropertyStr(ctx, global, "sh",
			  JS_NewCFunction(ctx, mini_sh, "sh", 1));
	JS_FreeValue(ctx, global);

	if (argc > 1 && !strcmp(argv[1], "-e") && argc > 2) {
		rc = eval(argv[2], strlen(argv[2]), "-e", false);
	} else if (argc > 1) {
		FILE *f = fopen(argv[1], "rb");
		char *buf = NULL;
		size_t len = 0, cap = 0;

		if (!f) {
			fprintf(stderr, "%s: %s\n", argv[1], strerror(errno));
			rc = 1;
		} else {
			for (;;) {
				size_t got;

				if (len == cap) {
					cap = cap ? cap * 2 : 8192;
					buf = realloc(buf, cap);
					if (!buf) {
						fclose(f);
						return 1;
					}
				}
				got = fread(buf + len, 1, cap - len, f);
				len += got;
				if (got == 0)
					break;
			}
			fclose(f);
			/* JS_Eval reads to the terminating NUL: always end the
			 * buffer there, also after the shebang shift below. */
			buf = realloc(buf, len + 1);
			buf[len] = 0;
			if (len > 2 && buf[0] == '#' && buf[1] == '!') {
				/* Skip the shebang line, like a shell would. */
				char *nl = memchr(buf, '\n', len);

				if (nl) {
					size_t at = (size_t)(nl - buf) + 1;

					memmove(buf, buf + at, len - at);
					len -= at;
					buf[len] = 0;
				}
			}
			rc = eval(buf, len, argv[1], false);
			free(buf);
		}
	} else {
		char line[2048];

		while (fgets(line, sizeof(line), stdin))
			rc = eval(line, strlen(line), "<stdin>", true);
	}
	JS_FreeContext(ctx);
	JS_FreeRuntime(rt);
	return rc;
}
