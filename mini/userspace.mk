# SPDX-License-Identifier: GPL-2.0-only
# Called from build.sh. Compile each translation unit independently, including
# the GLFW Null backend. Dependency files track generated and included headers.
ifndef WORK
$(error Use ./build.sh to configure the build paths)
endif
.DELETE_ON_ERROR:

rules := $(lastword $(MAKEFILE_LIST)) build.sh
obj := $(WORK)/obj
ui := panel language desktop draw fb network wifi session auth restart terminal snake files
backend := context init input monitor platform vulkan window egl_context osmesa_context \
	null_init null_monitor null_window null_joystick posix_module posix_thread posix_time
panel_objs := $(ui:%=$(obj)/%.o) $(backend:%=$(obj)/glfw-%.o)
nl_objs := $(patsubst $(NL)/%.c,$(obj)/nl-%.o,$(wildcard $(NL)/*.c))

compile = musl-gcc -MD -MP -ffunction-sections -fdata-sections $(UAPI) -c $< -o $@
panel_flags := -O2 -DNDEBUG -pthread -I$(GLFW)/include -I$(GLFW)/src -I$(WORK) -I$(HOSTAP)/src

$(WORK)/panel: $(panel_objs) $(HOSTAP)/wpa_supplicant/libwpa_client.a
	musl-gcc -static -s -Wl,--gc-sections $^ -pthread -lm -ldl -o $@

$(WORK)/fileops: $(obj)/fileops.o
	musl-gcc -static -s -Wl,--gc-sections $^ -o $@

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

-include $(panel_objs:.o=.d) $(nl_objs:.o=.d) $(obj)/fileops.d
