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

mode=${1:-}
if (( $# > 1 )) || [[ $# == 1 && $mode != --iso && $mode != --release ]]; then
	echo "Использование: $0 [--iso | --release]" >&2
	exit 2
fi

if [[ $(uname -sm) != 'Linux x86_64' ]]; then
	echo 'Для сборки нужен Linux x86-64.' >&2
	exit 1
fi
tools=(gcc g++ ar make bc flex bison lz4 curl iconv musl-gcc python3 patch timeout dpkg-query openssl
	cmake ninja clang ld.lld llvm-ar llvm-ranlib llvm-dlltool objdump readelf ldconfig)
if [[ -n $mode ]]; then
	tools+=(grub-mkrescue grub-script-check xorriso mformat mmd mcopy zip)
fi
# Signing is opt-in. Never let a partial configuration produce an unsigned
# release, and keep the key outside the checkout and out of child builds.
efi_key=${MINI_EFI_KEY:-}
efi_cert=${MINI_EFI_CERT:-}
if [[ -v MINI_EFI_KEY || -v MINI_EFI_CERT ]]; then
	if [[ -z $mode || ! -f $efi_key || ! -f $efi_cert ]]; then
		echo 'Нужны --iso/--release, MINI_EFI_KEY и MINI_EFI_CERT.' >&2
		exit 1
	fi
	efi_key=$(realpath "$efi_key")
	if [[ $efi_key == "$root/"* ]]; then
		echo 'Храните ключ вне репозитория.' >&2
		exit 1
	fi
	unset MINI_EFI_KEY MINI_EFI_CERT
	tools+=(sbsign sbverify)
fi
if [[ $mode == --release ]]; then
	tools+=(git)
fi
for tool in "${tools[@]}"; do
	command -v "$tool" >/dev/null || {
		echo "Не найден $tool. Зависимости перечислены в README." >&2
		exit 1
	}
done
# Only publish a committed snapshot built from freshly unpacked sources.
# Local incremental builds and edits for relinking remain possible with --iso.
if [[ $mode == --release ]]; then
	status=$(git status --porcelain)
	if [[ ! -e .git || -n $status || -e $work ]]; then
		echo '--release: нужен чистый Git без .cache/mini/.' >&2
		exit 1
	fi
fi
mkdir -p "$out" "$kernel"
# Share content-addressed objects between clean trees, never the build tree.
if [[ -n ${CCACHE_DIR:-} ]]; then export CCACHE_BASEDIR=$root; fi

# An unchanged generated input must not force a relink of the entire kernel.
update_input() {
	local dest=$1
	if cmp -s "$dest.new" "$dest"; then
		rm -f "$dest.new"
	else
		mv "$dest.new" "$dest"
	fi
}
pictures=()
if [[ -n $mode ]]; then
	rm -rf "$work/Pictures"
	pictures+=("$work/Pictures")
fi
python3 mini/assets.py "${pictures[@]}" > "$work/assets.h.new"
update_input "$work/assets.h"

# Cache the exact upstream archives and firmware.
inputs=()
accept_input() {
	local file=$1 hash=$2
	# The contents API serves this notice as UTF-8, but the raw mirror
	# and the original archive use Latin-1 for ®. Convert only that exact
	# input. The packaged bytes must still pass the same UTF-8 checksum.
	if [[ ${file##*/} == LICENCE.open-ath9k-htc-firmware ]] &&
		echo "83870e84c54aa76be973a78387b342c80ef0908b8cb82edde6d54c511b18c16c  $file.part" |
			sha256sum --status -c -; then
		iconv -f ISO-8859-1 -t UTF-8 "$file.part" > "$file.utf8" || return 1
		mv "$file.utf8" "$file.part" || return 1
	fi
	echo "$hash  $file.part" | sha256sum --quiet -c - && mv "$file.part" "$file"
}

download() {
	local file=$1 hash=$2 url
	shift 2
	inputs+=("$hash  ${file#"$work"/}")
	if [[ -f $file ]] && echo "$hash  $file" | sha256sum --status -c -; then
		return 0
	fi
	for url in "$@"; do
		echo "Загрузка ${file##*/} с $url"
		# Bound the entire attempt including any server-requested retry delay.
		if timeout -k 5s 100s curl -fsSL --connect-timeout 10 --max-time 90 --retry 2 \
			-H 'Accept: application/vnd.github.raw+json' "$url" -o "$file.part" &&
			accept_input "$file" "$hash"; then
			return 0
		fi
	done
	rm -f "$file.part"
	echo "Не удалось получить проверенный файл ${file##*/}" >&2
	return 1
}

fetch() {
	local name=$1 archive=$work/$1.tar.gz
	download "$archive" "$3" "$2"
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
fetch hostap-2.12.2 https://codeload.github.com/sailfishos-mirror/hostap/tar.gz/refs/tags/hostap_2_12_2 \
	3446594cb40a82efbe64aa34b30254fd140e68b4e48a51de08a062c4ec8f7064
fetch libnl-tiny https://codeload.github.com/openwrt/libnl-tiny/tar.gz/40493a655d8caa2ccf5206dde1e733abe2920432 \
	a3f0456006b72352f0ccc9a653eb2428a03bc3ff3c6987a858b0c060ac19b181
# Lua sources only for the Win32 Lua.exe test fixture in win32.sh;
# the guest itself runs JavaScript (/bin/js), not Lua.
fetch lua-5.4.8 https://codeload.github.com/lua/lua/tar.gz/refs/tags/v5.4.8 \
	d85b70a65f43c5d2254944d58d625e822c8e2e10d9c6a3bd9b5b657e46376a19
fetch tcc-mob https://codeload.github.com/TinyCC/tinycc/tar.gz/f830a1697e159056b75de40a60464bc43ee670a3 \
	7e7bffb841e3753d9f90bdb07bfcbaca88373dcfc85f4e49205ce9add942ebb2
fetch wibo-1.2.0 https://codeload.github.com/decompals/wibo/tar.gz/refs/tags/1.2.0 \
	2ad80a68f6dfff93b27fe1b417c0bb3c0f1dae280bbf3a374a050e59bee7bea0
fetch mini-mi https://codeload.github.com/microsoft/mimalloc/tar.gz/69c5c5c402bf0414ff4a366697ecbd5c7578dc02 \
	fd7e9e0dc1c067e1eb2eb9492f730be270ccf89a53d1ca0d63c573a3ab3d2cb9
fetch winedll https://codeload.github.com/encounter/winedll/tar.gz/refs/tags/2026-07-10 \
	c24a0a2a7a26c96e29fd2e0005fe3aa1f507c956a9b26c17075a1336c9b32874
fetch quickjs https://codeload.github.com/bellard/quickjs/tar.gz/6daaa0f12ac4614ffe81376f6f86cc962d4693e7 \
	6a06cf206edd4cd8c2913021d98f8b1e2e25ec41823643e9bb68149ba183ebea
fetch compiler-rt https://codeload.github.com/llvm-mirror/compiler-rt/tar.gz/69445f095c22aac2388f939bedebf224a6efcdaf \
	c09c6522bb3d998c3eab09eae8cbf1bc17c99f1b1fc4173ffd436a22b9c575f7
nl=$work/libnl-tiny
hostap=$work/hostap-2.12.2
wpa=$hostap/wpa_supplicant
bb=$work/busybox-1.38.0
glfw=$work/glfw-3.4
# musl-gcc needs the Linux UAPI headers, after its own libc headers.
uapi=(-idirafter /usr/include -idirafter /usr/include/"$(gcc -print-multiarch)")

echo '1/4  BusyBox'
if ! grep -Fq 'refusing HTTPS downgrade' "$bb/networking/wget.c"; then
	patch --forward --fuzz=0 -d "$bb" -p1 < mini/wget-tls.diff
fi
if [[ ! -x $bb/busybox || $script -nt $bb/busybox || $bb/networking/wget.c -nt $bb/busybox ]]; then
	make -s -C "$bb" allnoconfig >/dev/null
	scripts/config --file "$bb/.config" \
		-e STATIC -e BUSYBOX -e SHOW_USAGE -e FEATURE_VERBOSE_USAGE \
		-e INIT -e FEATURE_USE_INITTAB -e FEATURE_INIT_SCTTY -e FEATURE_INIT_QUIET \
		--set-str INIT_TERMINAL_TYPE vt100 -e POWEROFF -e REBOOT -e MOUNT -e FEATURE_MOUNT_FLAGS \
		-e SH_IS_ASH -e ASH_OPTIMIZE_FOR_SIZE -e ASH_JOB_CONTROL \
		-e ASH_ECHO -e ASH_PRINTF -e ASH_TEST -e FEATURE_SH_EXTRA_QUIET \
		-e FEATURE_EDITING -e FEATURE_EDITING_FANCY_PROMPT --set-val FEATURE_EDITING_MAX_LEN 512 \
		--set-val FEATURE_EDITING_HISTORY 16 -e FEATURE_TAB_COMPLETION \
		-e UNICODE_SUPPORT --set-val LAST_SUPPORTED_WCHAR 1105 \
		-e CAT -e LS -e FEATURE_LS_SORTFILES -e FEATURE_LS_WIDTH \
		-e FEATURE_LS_FILETYPES -e FEATURE_LS_USERNAME \
		-e RM -e MV -e CP -e LN -e TOUCH -e MKDIR -e RMDIR -e CHMOD -e READLINK \
		-e HEAD -e TAIL -e WC -e SEQ -e SORT -e ENV \
		-e TTY -e CLEAR -e WHOAMI -e FALSE -e DATE -e SHA256SUM -e FEATURE_MD5_SHA1_SUM_CHECK -e ASH_HELP \
		-e PS -e UNAME --set-str UNAME_OSNAME Corex -e DMESG -e FREE -e SLEEP \
		-e IP -e FEATURE_IP_ADDRESS -e FEATURE_IP_LINK -e FEATURE_IP_ROUTE \
		-e FEATURE_PIDFILE --set-str PID_FILE_PATH /run \
		-e UDHCPC --set-val UDHCP_DEBUG 1 -e FEATURE_UDHCPC_SANITIZEOPT \
		--set-str UDHCPC_DEFAULT_INTERFACE eth0 --set-str UDHCPC_DEFAULT_SCRIPT /etc/dhcp \
		-e ID -e SETUIDGID -e GREP \
		-e NSLOOKUP -e FEATURE_NSLOOKUP_BIG -e WGET -e FEATURE_WGET_TIMEOUT \
		-e FEATURE_WGET_OPENSSL -d FEATURE_WGET_HTTPS -d FEATURE_WGET_LONG_OPTIONS
	make -s -C "$bb" oldconfig </dev/null >/dev/null
	make -s -C "$bb" -j"$jobs" CC=musl-gcc EXTRA_CFLAGS="${uapi[*]}" busybox
fi

# Reject a stale configuration that would silently fall back to unverified TLS.
grep -Fxq 'CONFIG_FEATURE_WGET_OPENSSL=y' "$bb/.config"
grep -Fxq '# CONFIG_FEATURE_WGET_HTTPS is not set' "$bb/.config"
# The boot integrity check runs sha256sum -c against the manifest.
grep -Fxq 'CONFIG_FEATURE_MD5_SHA1_SUM_CHECK=y' "$bb/.config"

echo '2/4  Wi-Fi (wpa_supplicant)'
# LGPL 2.1 §6: show the library's copyright alongside the program's own.
if ! grep -Fq 'libnl-tiny: Copyright' "$wpa/wpa_supplicant.c"; then
	patch --forward --fuzz=0 -d "$wpa" -p1 < mini/wpa-notice.diff
fi
userspace=(make -s -j"$jobs" -f mini/userspace.mk WORK="$work" HOSTAP="$hostap"
	GLFW="$glfw" NL="$nl" UAPI="${uapi[*]}")
"${userspace[@]}" "$nl/libnl-tiny.a"
if [[ ! -f $wpa/.config || $script -nt $wpa/.config ]] || ! cmp -s mini/wpa.config "$wpa/.config"; then
	cp mini/wpa.config "$wpa/.config"
fi
# Upstream links with -lnl-tiny; make the local archive an explicit dependency
# so editing the LGPL library also relinks an existing client.
flags=(-Os -MMD -MP -ffunction-sections -fdata-sections "${uapi[@]}" -I"$nl/include")
CFLAGS="${flags[*]}" make -s -C "$wpa" -j"$jobs" CC=musl-gcc PKG_CONFIG=true \
	--eval="wpa_supplicant: $nl/libnl-tiny.a" \
	LDFLAGS="-static -s -Wl,--gc-sections -L$nl" QUIET=1 wpa_supplicant libwpa_client.a

echo '3/4  GLFW, DRM, JS and Win32'
./mini/win32.sh "$work" "$jobs"
# Export the same DRM ABI that the guest kernel implements, even if the
# build host has neither libdrm-dev nor a GPU. No install into /usr.
kmake=(make -s -j"$jobs" ARCH=x86_64 O="$kernel" LOCALVERSION=)
"${kmake[@]}" headers
"${userspace[@]}" "$work/panel" "$work/deskapp" "$work/fileops" "$work/winapp" "$work/js"
# The Win32 Lua.exe fixture still ships Lua code, so its MIT text still
# goes into LICENSES.txt (iso.sh), just not into the guest any more.
sed -n '/^\* Copyright (C) 1994-/,/^\*\+\/$/ { /^\*\+\/$/d; s/^\* \?//p; }' \
	"$work/lua-5.4.8/lua.h" > "$work/Lua-LICENSE.new"
grep -q 'THE SOFTWARE IS PROVIDED' "$work/Lua-LICENSE.new"
update_input "$work/Lua-LICENSE"
# Use only enabled Mozilla roots supplied by the distribution. Never import
# the builder's local trust anchors, OpenSSL config or private key directory.
dpkg-query -L ca-certificates | sed -n 's|^/usr/share/ca-certificates/\(mozilla/.*\.crt\)$|\1|p' |
	grep -Fx -f /etc/ca-certificates.conf | LC_ALL=C sort > "$work/mozilla.list"
while read -r cert; do
	cat "/usr/share/ca-certificates/$cert"
done < "$work/mozilla.list" > "$work/cert.pem.new"
openssl x509 -in "$work/cert.pem.new" -noout
update_input "$work/cert.pem"

# Kbuild generates the initramfs (including /dev/console) without root or cpio.
# Give the user copies separate inodes and dependencies from the templates.
install -C -m 0644 mini/Counter.js mini/Hello.sh "$work/"

# The only dynamically linked guest programs are OpenSSL and wibo. Ship
# their runtime under Corex paths and rewrite the loader name in place
# (same length, so no ELF offset moves). ld.so.cache makes the renamed
# library directory searchable without host /etc/ld.so.conf.d entries.
# glibc loads its NSS modules (files, dns) on demand with dlopen, so they
# are not in openssl's NEEDED list: without libnss_dns/libnss_files the
# helper cannot resolve hostnames and every HTTPS site fails to load.
ossl=$work/ossl
rm -rf "$ossl"
mkdir -p "$ossl/bin" "$ossl/lib64" "$ossl/lib/x86_64-corex-gnu" "$ossl/etc"
install -C -m 0755 /usr/bin/openssl "$ossl/bin/openssl"
install -C -m 0755 /lib64/ld-linux-x86-64.so.2 "$ossl/lib64/ld-corex-x86-64.so.2"
for lib in libc.so.6 libcrypto.so.3 libssl.so.3 libnss_dns.so.2 libnss_files.so.2; do
	install -C -m 0755 "/lib/x86_64-linux-gnu/$lib" "$ossl/lib/x86_64-corex-gnu/$lib"
done
printf '%s\n' '/lib/x86_64-corex-gnu' '/lib64' > "$ossl/etc/ld.so.conf"
# Every ELF name reference must agree: openssl and wibo INTERP, the
# loader SONAME, and libc's NEEDED on the loader. Same length, so no
# offset moves; ldconfig then indexes the renamed SONAME.
python3 - "$ossl/bin/openssl" "$ossl/lib64/ld-corex-x86-64.so.2" \
	"$ossl"/lib/x86_64-corex-gnu/{libc.so.6,libcrypto.so.3,libssl.so.3,libnss_dns.so.2,libnss_files.so.2} <<'PYEOF'
import sys
for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    data = data.replace(b'ld-linux-x86-64', b'ld-corex-x86-64')
    open(path, 'wb').write(data)
PYEOF
ldconfig -r "$ossl"

list=$kernel/rootfs.list.new
cat > "$list" <<EOF
dir /bin 0755 0 0
dir /etc 0755 0 0
dir /Import 0755 0 0
dir /home 0755 0 0
dir /home/guest 0700 1000 1000
dir /home/guest/Apps 0700 1000 1000
file /home/guest/Apps/Counter.js $work/Counter.js 0700 1000 1000
file /home/guest/Apps/Hello.sh $work/Hello.sh 0700 1000 1000
dir /home/guest/Documents 0700 1000 1000
dir /home/guest/Downloads 0700 1000 1000
dir /usr 0755 0 0
dir /usr/share 0755 0 0
dir /usr/share/mini 0755 0 0
file /usr/share/mini/Counter.js $root/mini/Counter.js 0644 0 0
file /usr/share/mini/Hello.sh $root/mini/Hello.sh 0644 0 0
dir /usr/share/icons 0755 0 0
dir /usr/share/icons/mini 0755 0 0
dir /usr/lib 0755 0 0
dir /usr/lib/ssl 0755 0 0
dir /lib64 0755 0 0
dir /lib 0755 0 0
dir /lib/x86_64-corex-gnu 0755 0 0
dir /lib/firmware 0755 0 0
dir /lib/firmware/ath9k_htc 0755 0 0
dir /lib/firmware/rtlwifi 0755 0 0
dir /dev 0755 0 0
dir /proc 0755 0 0
dir /sys 0755 0 0
dir /run 0755 0 0
dir /run/start 0700 0 0
file /run/start/en.txt $root/mini/Welcome.txt 0600 1000 1000
file /run/start/ru.txt $root/mini/Welcome.ru.txt 0600 1000 1000
dir /run/wpa 0700 0 0
dir /tmp 1777 0 0
dir /root 0700 0 0
dir /root/Apps 0700 0 0
dir /root/Documents 0700 0 0
dir /root/Downloads 0700 0 0
nod /dev/console 0600 0 0 c 5 1
file /bin/busybox $bb/busybox 0755 0 0
slink /init /bin/busybox 0777 0 0
file /etc/NOTICE.txt $root/mini/NOTICE.txt 0644 0 0
file /etc/GPL-2.0 $root/LICENSES/preferred/GPL-2.0 0644 0 0
file /etc/Linux-syscall-note $root/LICENSES/exceptions/Linux-syscall-note 0644 0 0
file /etc/LGPL-2.1 $root/LICENSES/preferred/LGPL-2.1 0644 0 0
file /etc/passwd $root/mini/passwd 0644 0 0
file /etc/group $root/mini/group 0644 0 0
file /etc/hosts $root/mini/hosts 0644 0 0
file /etc/nsswitch.conf $root/mini/nsswitch.conf 0644 0 0
file /etc/inittab $root/mini/inittab 0644 0 0
file /etc/boot $root/mini/boot 0755 0 0
file /etc/console $root/mini/console 0755 0 0
file /bin/su $root/mini/su 0755 0 0
file /bin/on $root/mini/on 0755 0 0
file /bin/off $root/mini/off 0755 0 0
file /usr/lib/ssl/cert.pem $work/cert.pem 0644 0 0
file /bin/openssl $work/ossl/bin/openssl 0755 0 0
file /lib64/ld-corex-x86-64.so.2 $work/ossl/lib64/ld-corex-x86-64.so.2 0755 0 0
file /etc/dhcp $root/mini/dhcp 0755 0 0
file /bin/panel $work/panel 0755 0 0
file /bin/deskapp $work/deskapp 0755 0 0
file /bin/fileops $work/fileops 0755 0 0
file /bin/winapp $work/winapp 0755 0 0
file /bin/js $work/js 0755 0 0
file /bin/wpa_supplicant $wpa/wpa_supplicant 0755 0 0
EOF
cat "$work/win32.list" >> "$list"
# Debian/Ubuntu OpenSSL 3 is a separate program, not linked into BusyBox.
# Whitelist its runtime instead of copying arbitrary ldd output. The NSS
# modules ride along: glibc dlopens them by name for hostname lookups.
for lib in libc.so.6 libcrypto.so.3 libssl.so.3 libnss_dns.so.2 libnss_files.so.2; do
	echo "file /lib/x86_64-corex-gnu/$lib $ossl/lib/x86_64-corex-gnu/$lib 0755 0 0" >> "$list"
done
echo "file /etc/ld.so.cache $ossl/etc/ld.so.cache 0644 0 0" >> "$list"
for icon in computer network appearance files terminal snake document studio importer browser; do
	echo "file /usr/share/icons/mini/$icon.png $root/mini/icons/$icon.png 0644 0 0" >> "$list"
done
"$bb/busybox" --list | sed 's|^.*$|slink /bin/& busybox 0777 0 0|' >> "$list"

# Include only the firmware used by the supported USB devices, plus its notices.
firmware() {
	local file=$work/firmware/${1##*/}
	# Hosted runners share an unauthenticated API quota. Use the larger
	# archive of the same 20190514 revision only if both small URLs fail.
	if ! download "$file" "$2" \
		"https://api.github.com/repos/wkennington/linux-firmware/contents/$1?ref=20190514" \
		"https://github.com/wkennington/linux-firmware/raw/20190514/$1"; then
		local rev=711d3297bac870af42088a467459a0634c1970ca
		local tarball=$work/linux-firmware-$rev.tar.gz
		local sha=c5f5e08c4aae5e42634af82715d0c583a9af2493e8b2a3eb3e6ce6c6e354d4a1

		echo "Inputs: firmware archive fallback ($1)"
		if [[ ! -f $tarball ]] || ! echo "$sha  $tarball" | sha256sum --status -c -; then
			timeout -k 5s 150s curl -fsSL --connect-timeout 10 --max-time 120 --retry 2 \
				"https://codeload.github.com/wkennington/linux-firmware/tar.gz/$rev" \
				-o "$tarball.part"
			echo "$sha  $tarball.part" | sha256sum --quiet -c -
			mv "$tarball.part" "$tarball"
		fi
		# Never unpack the rest of linux-firmware or include it in the kit.
		tar -xOzf "$tarball" --occurrence=1 "linux-firmware-$rev/$1" > "$file.part"
		accept_input "$file" "$2"
	fi
	echo "file /lib/firmware/$1 $file 0644 0 0" >> "$list"
}
echo 'Inputs: Wi-Fi firmware'
mkdir -p "$work/firmware"
firmware ath9k_htc/htc_9271-1.4.0.fw 78f7d592a95b419a02fde7440f30c606fc31a871cf0ce150ced40d4857173eb0
firmware LICENCE.open-ath9k-htc-firmware 0347b17d575c6e8b85672884faa028d4cd537463b455c020f61274d0526a724c
firmware rtlwifi/rtl8188eufw.bin 1241ddbfc87f0495e0bf09d8b94c94680b60a3d8eeab89462b3c4d8d3e8a1ee0
firmware LICENCE.rtlwifi_firmware.txt a61351665b4f264f6c631364f85b907d8f8f41f8b369533ef4021765f9f3b62e
firmware mt7601u.bin 4511b1d840e22aea2bf5fdca419c91c0d94cbfb291b9ac4f8be6d9100d1a7046
firmware LICENCE.ralink_a_mediatek_company_firmware 8568352b57f3574f9d5b2753cdb7c6e5eb2b79e82fbb9c9ba6566947467ef508

# A damaged or half-deleted system must fail into the red screen. Ship the
# checker, a manifest of every static file, and a raw fallback frame for
# the case where /bin/panel itself is gone.
cat > "$work/integrity" <<'INTEGRITY'
#!/bin/sh
# Compare the running system with the manifest baked in at build time.
rm -f /run/system-broken /run/system-broken.log
bad=0
while read -r path; do
	if [ ! -e "$path" ]; then
		echo "missing: $path" >> /run/system-broken.log
		bad=1
	fi
done < /etc/system.list
# Bulky payloads (TLS libraries, the certificate bundle) are checked by
# size only: hashing megabytes of library text is the slow part of boot,
# while a truncated or swapped copy still changes the byte count.
while read -r size path; do
	[ -e "$path" ] || continue
	if [ "$(wc -c < "$path")" != "$size" ]; then
		echo "damaged: $path" >> /run/system-broken.log
		bad=1
	fi
done < /etc/system.sizes
out=$(sha256sum -c /etc/system.sha256 2>&1)
rc=$?
if [ "$rc" != 0 ]; then
	printf '%s\n' "$out" | grep -v ': OK$' >> /run/system-broken.log
	bad=1
fi
if [ "$bad" = 1 ]; then
	touch /run/system-broken
	echo 'Corex: system integrity check failed' > /dev/console
	exit 1
fi
exit 0
INTEGRITY
echo "file /etc/integrity $work/integrity 0755 0 0" >> "$list"

python3 - "$work/broken.raw" <<'RAW'
import sys
from PIL import Image, ImageDraw, ImageFont

path = sys.argv[1]
width, height = 1024, 768
image = Image.new('RGB', (width, height), (0x94, 0x15, 0x2a))
draw = ImageDraw.Draw(image)
try:
    head = ImageFont.truetype('DejaVuSans-Bold.ttf', 44)
    body = ImageFont.truetype('DejaVuSans.ttf', 26)
except OSError:
    head = body = ImageFont.load_default()
lines = [('Системные файлы повреждены', head),
         ('Переустановите образ — перезагрузка не поможет.', body)]
y = height // 2 - 70
for label, face in lines:
    box = draw.textbbox((0, 0), label, font=face)
    draw.text(((width - (box[2] - box[0])) // 2, y), label, font=face,
              fill=(255, 255, 255))
    y += box[3] - box[1] + 26
# x86 frame buffers are little-endian XRGB: B, G, R, X per pixel.
rgb = image.tobytes()
out = bytearray(len(rgb) // 3 * 4)
out[0::4] = rgb[2::3]
out[1::4] = rgb[1::3]
out[2::4] = rgb[0::3]
with open(path, 'wb') as raw:
    raw.write(out)
RAW
echo "file /etc/broken.raw $work/broken.raw 0644 0 0" >> "$list"

# Manifest of every static system file. User areas and bulky data stay out:
# importing an exe or editing a document must never read as damage.
manifest=$work/system.sha256
paths=$work/system.list
sizes=$work/system.sizes
: > "$manifest"
: > "$paths"
: > "$sizes"
while read -r kind dest src rest; do
	case "$kind" in
	file|slink) ;;
	*) continue ;;
	esac
	case "$dest" in
	/run/*|/tmp/*|/home/*|/root/*|/Apps/*|/lib/firmware/*|/usr/share/icons/*) continue ;;
	/etc/system.sha256|/etc/system.list|/etc/system.sizes) continue ;;
	esac
	printf '%s\n' "$dest" >> "$paths"
	if [ "$kind" = file ]; then
		bytes=$(stat -c %s "$src")
		if [ "$bytes" -gt 524288 ]; then
			printf '%s %s\n' "$bytes" "$dest" >> "$sizes"
		else
			printf '%s  %s\n' "$(sha256sum "$src" | cut -d ' ' -f1)" "$dest" >> "$manifest"
		fi
	fi
done < "$list"
echo "file /etc/system.sha256 $manifest 0644 0 0" >> "$list"
echo "file /etc/system.list $paths 0644 0 0" >> "$list"
echo "file /etc/system.sizes $sizes 0644 0 0" >> "$list"

update_input "$kernel/rootfs.list"
echo '4/4  Linux x86-64'
"${kmake[@]}" KCONFIG_ALLCONFIG="$root/mini/kernel.config" allnoconfig
# Catch options silently rejected by Kconfig before building an unusable image.
if missing=$(grep '^CONFIG_' mini/kernel.config | grep -Fvx -f "$kernel/.config"); then
	printf 'Ядро не приняло настройки:\n%s\n' "$missing" >&2
	exit 1
fi
"${kmake[@]}" bzImage
install -C -m 0644 "$kernel/arch/x86/boot/bzImage" "$out/bzImage"
install -C -m 0755 mini/run "$out/run"

# A field oops arrived as bare addresses; name them against this build.
if [[ -n ${GITHUB_ACTIONS:-} && -f $kernel/vmlinux ]]; then
	for addr in 0xffffffff81175dd0 0xffffffff81096343 0xffffffff810963be \
		0xffffffff81095c80 0xffffffff8105aa2f 0xffffffff8105b444 \
		0xffffffff8105b2a0 0xffffffff81060e7e 0xffffffff81060dc0 \
		0xffffffff8102287d 0xffffffff81002861; do
		sym=$(addr2line -e "$kernel/vmlinux" -f -C "$addr" | tr '\n' ' ')
		echo "::warning file=build.sh,line=360::field $addr = $sym"
	done
	near=$(nm -n "$kernel/vmlinux" |
		awk -v a=ffffffff81175dd0 '$1 >= a {print prev; print; getline; print; exit} {prev=$0}' |
		tr '\n' ';' | tr -s ' ' || true)
	echo "::warning file=build.sh,line=368::nm near 81175dd0: ${near:-<none>}"
fi

du -h "$out/bzImage"
if [[ -n $mode ]]; then
	printf '%s\n' "${inputs[@]}" > "$work/inputs.sha256"
	MINI_EFI_KEY=$efi_key MINI_EFI_CERT=$efi_cert ./mini/iso.sh "$mode" "$bb" "$hostap" "$glfw"
fi
echo 'Запуск: ./build/run'
