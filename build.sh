#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build a self-contained x86-64 Linux image, including its userspace.
set -euo pipefail
script=$(realpath "$0")
cd "$(dirname "$script")"
root=$PWD
out=$root/build
work=$root/.cache/mini
kernel=$work/linux
jobs=${JOBS:-$(nproc)}

if [[ $(uname -sm) != 'Linux x86_64' ]]; then
	echo 'Для сборки нужен Linux x86-64.' >&2
	exit 1
fi
for tool in gcc make bc flex bison xz curl musl-gcc python3; do
	command -v "$tool" >/dev/null || {
		echo "Не найден $tool. Зависимости перечислены в README." >&2
		exit 1
	}
done
mkdir -p "$out" "$kernel"
python3 mini/assets.py > "$work/assets.h"

# Cache the exact source releases, not host executables or shared libraries.
fetch() {
	local name=$1 url=$2 hash=$3 archive=$work/$1.tar.gz
	if [[ ! -f $archive ]] || ! echo "$hash  $archive" | sha256sum --status -c -; then
		echo "Загрузка $name"
		curl -fsSL --retry 2 "$url" -o "$archive.part"
		echo "$hash  $archive.part" | sha256sum --quiet -c -
		mv "$archive.part" "$archive"
	fi
	if [[ ! -d $work/$name ]]; then
		mkdir -p "$work/$name.tmp"
		tar -xzf "$archive" -C "$work/$name.tmp" --strip-components=1
		mv "$work/$name.tmp" "$work/$name"
	fi
}

fetch busybox-1.38.0 https://codeload.github.com/sailfishos-mirror/busybox/tar.gz/refs/tags/1_38_0 \
	050ed331c3b6678f7aa3b7a5d04f640cdad9822bc2ef416e087c8faa7eca2fff
fetch glfw-3.4 https://codeload.github.com/glfw/glfw/tar.gz/refs/tags/3.4 \
	c038d34200234d071fae9345bc455e4a8f2f544ab60150765d7704e08f3dac01
bb=$work/busybox-1.38.0
glfw=$work/glfw-3.4
# musl-gcc needs the Linux UAPI headers, after its own libc headers.
uapi=(-idirafter /usr/include -idirafter /usr/include/"$(gcc -print-multiarch)")

echo '1/3  BusyBox'
if [[ ! -x $bb/busybox || $script -nt $bb/busybox ]]; then
	make -s -C "$bb" allnoconfig >/dev/null
	scripts/config --file "$bb/.config" \
		-e STATIC -e BUSYBOX -e SHOW_USAGE -e FEATURE_VERBOSE_USAGE \
		-e INIT -e FEATURE_USE_INITTAB -e FEATURE_INIT_SCTTY -e FEATURE_INIT_QUIET \
		--set-str INIT_TERMINAL_TYPE vt100 -e POWEROFF -e REBOOT -e MOUNT \
		-e SH_IS_ASH -e ASH_OPTIMIZE_FOR_SIZE -e ASH_JOB_CONTROL \
		-e ASH_ECHO -e ASH_PRINTF -e ASH_TEST -e FEATURE_SH_EXTRA_QUIET \
		-e FEATURE_EDITING -e FEATURE_EDITING_FANCY_PROMPT --set-val FEATURE_EDITING_MAX_LEN 512 \
		--set-val FEATURE_EDITING_HISTORY 16 -e FEATURE_TAB_COMPLETION \
		-e CAT -e LS -e RM -e MV -e PS -e UNAME -e DMESG -e FREE -e SLEEP \
		-e IP -e FEATURE_IP_ADDRESS -e FEATURE_IP_LINK -e FEATURE_IP_ROUTE \
		-e FEATURE_PIDFILE --set-str PID_FILE_PATH /run \
		-e UDHCPC --set-val UDHCP_DEBUG 1 -e FEATURE_UDHCPC_SANITIZEOPT \
		--set-str UDHCPC_DEFAULT_INTERFACE eth0 --set-str UDHCPC_DEFAULT_SCRIPT /etc/dhcp \
		-e PING -e FEATURE_FANCY_PING \
		-e NSLOOKUP -e FEATURE_NSLOOKUP_BIG -e WGET -e FEATURE_WGET_TIMEOUT -e FEATURE_WGET_HTTPS
	make -s -C "$bb" oldconfig </dev/null >/dev/null
	make -s -C "$bb" -j"$jobs" CC=musl-gcc EXTRA_CFLAGS="${uapi[*]}" busybox
fi

echo '2/3  GLFW'
musl-gcc -Os -static -s -DNDEBUG -ffunction-sections -fdata-sections -Wl,--gc-sections \
	"${uapi[@]}" -I"$glfw/include" -I"$glfw/src" -I"$work" mini/panel.c mini/fb.c \
	"$glfw"/src/{context,init,input,monitor,platform,vulkan,window,egl_context,osmesa_context}.c \
	"$glfw"/src/{null_init,null_monitor,null_window,null_joystick,posix_module,posix_thread,posix_time}.c \
	-pthread -lm -ldl -o "$work/panel"

# Kbuild generates the initramfs (including /dev/console) without root or cpio.
cat > "$kernel/rootfs.list" <<EOF
dir /bin 0755 0 0
dir /etc 0755 0 0
dir /dev 0755 0 0
dir /proc 0755 0 0
dir /sys 0755 0 0
dir /run 0755 0 0
dir /tmp 1777 0 0
dir /root 0700 0 0
nod /dev/console 0600 0 0 c 5 1
file /bin/busybox $bb/busybox 0755 0 0
slink /init /bin/busybox 0777 0 0
file /etc/inittab $root/mini/inittab 0644 0 0
file /etc/boot $root/mini/boot 0755 0 0
file /etc/dhcp $root/mini/dhcp 0755 0 0
file /bin/panel $work/panel 0755 0 0
EOF
"$bb/busybox" --list | sed 's|^.*$|slink /bin/& busybox 0777 0 0|' >> "$kernel/rootfs.list"

echo '3/3  Linux x86-64'
kmake=(make -s -j"$jobs" ARCH=x86_64 O="$kernel" LOCALVERSION=)
"${kmake[@]}" KCONFIG_ALLCONFIG="$root/mini/kernel.config" allnoconfig
# Catch options silently rejected by Kconfig before building an unusable image.
if missing=$(grep '^CONFIG_' mini/kernel.config | grep -Fvx -f "$kernel/.config"); then
	printf 'Ядро не приняло настройки:\n%s\n' "$missing" >&2
	exit 1
fi
"${kmake[@]}" bzImage
install -m 0644 "$kernel/arch/x86/boot/bzImage" "$out/bzImage"
install -m 0755 mini/run "$out/run"

du -h "$out/bzImage"
echo 'Запуск: ./build/run'
