# SPDX-License-Identifier: GPL-2.0-only
# Called from build.sh. Compile each translation unit independently, including
# the GLFW Null backend. Dependency files track generated and included headers.
ifndef WORK
$(error Use ./build.sh to configure the build paths)
endif
.DELETE_ON_ERROR:

rules := $(lastword $(MAKEFILE_LIST)) build.sh
obj := $(WORK)/obj
ui := panel client importer language desktop draw fb pngload gpu virgl network wifi session auth restart terminal vt snake studio models raster files editor program web
backend := context init input monitor platform vulkan window egl_context osmesa_context \
	null_init null_monitor null_window null_joystick posix_module posix_thread posix_time
panel_objs := $(ui:%=$(obj)/%.o) $(backend:%=$(obj)/glfw-%.o)
nl_objs := $(patsubst $(NL)/%.c,$(obj)/nl-%.o,$(wildcard $(NL)/*.c))

# musl-gcc compiles with -nostdinc, which also hides the compiler's own
# include directory; re-add it so intrinsics headers (emmintrin.h) resolve.
gccinc := $(shell gcc -print-file-name=include)
compile = musl-gcc -MD -MP -ffunction-sections -fdata-sections $(UAPI) -isystem $(gccinc) -c $< -o $@
panel_flags := -O3 -flto -DNDEBUG -pthread -I$(GLFW)/include -I$(GLFW)/src -I$(WORK) -I$(HOSTAP)/src

# QuickJS core for the browser's scripts: five translation units, no
# Intl/Temporal extensions and no quickjs-libc (the page owns its I/O).
qjs := $(WORK)/quickjs
qjs_src := quickjs dtoa libregexp libunicode cutils
qjs_objs := $(patsubst %,$(obj)/qjs-%.o,$(qjs_src))

$(obj)/qjs-%.o: $(qjs)/%.c $(rules) | $(obj)
	$(compile) -O2 -flto -DNDEBUG -D_GNU_SOURCE \
		-DCONFIG_VERSION=\"$(shell cat $(qjs)/VERSION 2>/dev/null || echo dev)\" \
		-I$(qjs) -c $< -o $@

$(obj)/web.o: panel_flags += -I$(qjs)

$(WORK)/panel: $(panel_objs) $(qjs_objs) $(HOSTAP)/wpa_supplicant/libwpa_client.a
	musl-gcc -static -s -flto -Wl,--gc-sections $^ -pthread -lm -ldl -o $@

$(obj)/gpu.o: panel_flags += -I$(WORK)/linux/usr/include

# Upstream CLI with one statically registered module for the app canvas.
lua := $(WORK)/lua-5.4.8
lua_objs := $(obj)/onelua.o $(obj)/lua.o $(obj)/luaui.o
$(obj)/luaui.o: panel_flags += -I$(lua)

$(obj)/onelua.o: $(lua)/onelua.c $(rules) | $(obj)
	$(compile) -Os -DLUA_USE_POSIX -DMAKE_LIB

$(obj)/lua.o: $(lua)/lua.c $(rules) | $(obj)
	$(compile) -Os -DLUA_USE_POSIX -DluaL_openlibs=mini_openlibs

$(WORK)/lua: $(lua_objs)
	musl-gcc -static -s -Wl,--gc-sections $^ -lm -o $@

# Same controllers as the PE build, in a separate static x86-64 process.
# Give each translation unit its own entry point, never link it into panel.
controllers := $(patsubst mini/clients/%.c,$(obj)/controller-%.o,$(wildcard mini/clients/[A-Z]*.c))
$(obj)/controller-%.o: mini/clients/%.c $(rules) | $(obj)
	$(compile) -Os -I$(GLFW)/include -DMINI_NATIVE_CLIENT -Dupdate=update_$*

$(obj)/deskapp.o: mini/clients/native.c $(WORK)/bundled.inc $(rules) | $(obj)
	$(compile) -Os -I$(WORK)

$(WORK)/deskapp: $(obj)/deskapp.o $(controllers)
	musl-gcc -static -s -Wl,--gc-sections $^ -o $@

$(WORK)/fileops $(WORK)/winapp: $(WORK)/%: $(obj)/%.o
	musl-gcc -static -s -flto -Wl,--gc-sections $^ -o $@

$(NL)/libnl-tiny.a: $(nl_objs)
	rm -f $@
	ar rcs $@ $^

$(obj):
	mkdir -p $@

$(obj)/nl-%.o: $(NL)/%.c $(rules) | $(obj)
	$(compile) -Os -I$(NL)/include

$(obj)/glfw-%.o: $(GLFW)/src/%.c $(rules) | $(obj)
	$(compile) $(panel_flags)

$(obj)/%.o: mini/%.c $(rules) | $(obj)
	$(compile) $(panel_flags)

-include $(panel_objs:.o=.d) $(nl_objs:.o=.d) $(obj)/fileops.d $(obj)/winapp.d $(lua_objs:.o=.d)
-include $(obj)/deskapp.d $(controllers:.o=.d)
