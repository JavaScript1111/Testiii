// SPDX-License-Identifier: GPL-2.0-only
/* Built into the standalone Lua CLI, not linked into the privileged panel. */
#include "canvas.h"
#include "palette.h"
#include <errno.h>
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#include <string.h>
#include <sys/socket.h>

static int number(lua_State *state, int field, int fallback)
{
	lua_Integer n;

	lua_geti(state, -1, field);
	n = luaL_optinteger(state, -1, fallback);
	lua_pop(state, 1);
	if (n < 0 || n > 0xffffff)
		luaL_error(state, "invalid value at field %d", field);
	return n;
}

static void widget(lua_State *state, struct widget *w)
{
	static const char *const types[] = { "text", "button", "box", NULL };
	int field = 4;

	luaL_checktype(state, -1, LUA_TTABLE);
	lua_geti(state, -1, 1);
	w->type = luaL_checkoption(state, -1, NULL, types);
	lua_pop(state, 1);
	w->x = number(state, 2, 0);
	w->y = number(state, 3, 0);
	if (w->type == LABEL) {
		w->w = CANVAS_W - w->x;
		w->h = 28;
	} else {
		w->w = number(state, field++, 100);
		w->h = number(state, field++, 42);
	}
	if (w->type != BLOCK) {
		size_t len;
		const char *s;

		lua_geti(state, -1, field++);
		s = luaL_checklstring(state, -1, &len);
		if (len >= sizeof(w->text) || memchr(s, 0, len))
			luaL_error(state, "invalid label (127 bytes max)");
		memcpy(w->text, s, len);
		lua_pop(state, 1);
	}
	w->color = number(state, field, w->type == LABEL ? INK : w->type == BUTTON ? BUTTON_BG : PRIMARY);
}

static int show(lua_State *state)
{
	struct canvas frame = { 0 };
	struct canvas_event input;
	ssize_t n;

	luaL_checktype(state, 1, LUA_TTABLE);
	if (lua_rawlen(state, 1) > MAX_WIDGETS)
		return luaL_error(state, "too many widgets");
	frame.count = lua_rawlen(state, 1);
	for (int i = 0; i < frame.count; i++) {
		lua_geti(state, 1, i + 1);
		widget(state, &frame.items[i]);
		lua_pop(state, 1);
		if (!valid_widget(&frame.items[i]))
			return luaL_error(state, "widget %d outside canvas", i + 1);
	}
	if (send(CANVAS_FD, &frame, sizeof(frame), MSG_NOSIGNAL) != sizeof(frame))
		return luaL_error(state, "open this app in Files and click Run");
	do {
		n = recv(CANVAS_FD, &input, sizeof(input), 0);
	} while (n < 0 && errno == EINTR);
	if (n != sizeof(input))
		return luaL_error(state, "window closed");
	lua_pushinteger(state, input.hit);
	lua_pushinteger(state, input.x);
	lua_pushinteger(state, input.y);
	return 3;
}

/* Only lua.c's call to the standard library opener is redirected here. */
void mini_openlibs(lua_State *state)
{
	luaL_openlibs(state);
	luaL_getsubtable(state, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
	lua_newtable(state);
	lua_pushcfunction(state, show);
	lua_setfield(state, -2, "show");
	lua_setfield(state, -2, "mini");
	lua_pop(state, 1);
}
