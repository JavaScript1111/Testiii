#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Package the production kernel and notices from the same build.sh invocation.
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
if [[ $# != 4 || ! -s build/bzImage || ! -x build/run ]]; then
	echo 'Используйте ./build.sh --iso или ./build.sh --release.' >&2
	exit 1
fi
mode=$1
bb=$2
hostap=$3
glfw=$4
cache=$PWD/.cache/mini
grubdir=/usr/lib/grub/i386-pc
if [[ ! -f $grubdir/normal.mod ]]; then
	echo 'Нет модулей GRUB для BIOS. Установите grub-pc-bin.' >&2
	exit 1
fi

echo 'Package: notices and build information'
work=$(mktemp -d "$PWD/build/.iso.XXXXXX")
trap 'rm -rf "$work"' EXIT
cdroot=$work/cd
pkg=$work/zip
archive=MiniLinux-WiFi-x86_64.zip
docs=(README.txt NOTICE.txt LICENSES.txt BUILD.txt RELEASE.txt)
mkdir -p "$cdroot/boot/grub" "$pkg"
grub-script-check mini/grub.cfg
cp mini/grub.cfg "$cdroot/boot/grub/grub.cfg"
cp -p build/run "$pkg/"
cp mini/{NOTICE,RELEASE}.txt "$pkg/"
sed '/^Linux kernel$/,$d' README > "$pkg/README.txt"

# UEFI loads the PE kernel itself. There is no unsigned EFI GRUB, external
# kernel configuration or second copy of the kernel on the disc.
efi=$work/BOOTX64.EFI
if [[ -n ${MINI_EFI_KEY:-} ]]; then
	# Re-encode just the public certificate, even if the input PEM was a bundle.
	openssl x509 -in "$MINI_EFI_CERT" -out "$pkg/SECURE-BOOT.pem"
	sbsign --key "$MINI_EFI_KEY" --cert "$pkg/SECURE-BOOT.pem" --output "$efi" build/bzImage
	sbverify --cert "$pkg/SECURE-BOOT.pem" "$efi"
	docs+=(SECURE-BOOT.pem)
else
	cp build/bzImage "$efi"
fi
unset MINI_EFI_KEY MINI_EFI_CERT

grub=(grub-common grub-pc-bin)
ssl=$(dpkg-query -S /usr/lib/x86_64-linux-gnu/libssl.so.3 | cut -d: -f1)
tls=(openssl "$ssl" libc6 ca-certificates)
packages=("${grub[@]}" musl-dev fonts-dejavu-core "${tls[@]}")
libgcc=libgcc-$(gcc -dumpversion)-dev
libcpp=libstdc++-$(g++ -dumpversion)-dev
repo=${GITHUB_SERVER_URL:-https://github.com}/${GITHUB_REPOSITORY:-JavaScript1111/Testiii}
{
	if [[ -e .git ]] && revision=$(git rev-parse HEAD); then
		echo "Git base: $repo/tree/$revision"
		git show -s --format='Commit date: %cI' HEAD
	fi
	if [[ -n ${GITHUB_RUN_ID:-} ]]; then
		echo "Build: $repo/actions/runs/$GITHUB_RUN_ID"
	fi
	if [[ $mode == --release ]]; then
		echo 'Sources: MiniLinux-Sources.tar.gz alongside the ZIP (see SOURCES.sha256).'
	else
		echo 'Local build without source archive; retain the tree and dependencies.'
	fi
	if [[ -s $pkg/SECURE-BOOT.pem ]]; then
		if [[ ${GITHUB_ACTIONS:-} == true ]]; then
			echo 'UEFI: disposable CI test signature. Do NOT enroll on real machines.'
		else
			echo 'UEFI: operator-signed EFI stub. Requires trust in the firmware db.'
		fi
		openssl x509 -in "$pkg/SECURE-BOOT.pem" -noout -fingerprint -sha256
	else
		echo 'UEFI: unsigned. Not for Secure Boot.'
	fi
	(cd "$work" && sha256sum BOOTX64.EFI)
	printf 'Linux: %s\n' "$(<"$cache/linux/include/config/kernel.release")"
	grub-mkrescue --version
	printf '\nBinary package / version / source package / source version:\n'
	dpkg-query -W -f='${binary:Package}\t${Version}\t${source:Package}\t${source:Version}\n' \
		"${packages[@]}" "$libgcc" "$libcpp" linux-libc-dev
	printf '\nInputs, relative to .cache/mini/ (SHA-256):\n'
	cat "$cache/inputs.sha256"
	printf '\nOpenSSL runtime and Mozilla CA bundle (SHA-256):\n'
	sha256sum /usr/bin/openssl /lib64/ld-linux-x86-64.so.2 \
		/lib/x86_64-linux-gnu/{libc.so.6,libcrypto.so.3,libssl.so.3}
	(cd "$cache" && sha256sum cert.pem mozilla.list)
} > "$pkg/BUILD.txt"

{
	printf '=== Linux kernel: COPYING, syscall note and GPL version 2 ===\n'
	cat COPYING LICENSES/exceptions/Linux-syscall-note LICENSES/preferred/GPL-2.0
	printf '\n=== Linux DRM userspace headers ===\n'
	for header in drm drm_mode virtgpu_drm; do
		sed '/^#ifndef/,$d' "include/uapi/drm/$header.h"
	done
	sed '1,/^License-Text:/d' LICENSES/preferred/MIT
	printf '\n=== BusyBox ===\n'
	cat "$bb/AUTHORS" "$bb/LICENSE"
	printf '\n=== BusyBox setuidgid: runit/chpst.c and libpwdgrp/uidgid_get.c ===\n'
	sed -n '1,/^\*\//p' "$bb/runit/chpst.c"
	printf '\n=== GLFW ===\n'
	cat "$glfw/LICENSE.md"
	printf '\n=== Lua ===\n'
	cat "$cache/Lua-LICENSE" "$cache/Win32-LICENSE"
	printf '\n=== wpa_supplicant and libwpa_client ===\n'
	cat "$hostap/COPYING"
	sed '/^Features$/,$d' "$hostap/wpa_supplicant/README"
	printf '\nAdditional hostap source credits (not all files are linked):\n'
	grep -rh --include='*.[ch]' '^ \* Copyright (c)' "$hostap/src" "$hostap/wpa_supplicant" |
		LC_ALL=C sort -u
	printf '\n=== libnl-tiny (statically linked into wpa_supplicant) ===\n'
	grep -hi 'copyright (c)' "$cache"/libnl-tiny/*.c | LC_ALL=C sort -u
	cat LICENSES/preferred/LGPL-2.1
	for file in "$cache"/firmware/LICENCE.*; do
		printf '\n=== %s ===\n' "${file##*/}"
		cat "$file"
	done
	for package in musl fonts-dejavu-core "$libgcc" "$libcpp" "${grub[@]}" "${tls[@]}"; do
		printf '\n=== %s ===\n' "$package"
		file=/usr/share/doc/$package/copyright
		if [[ $package == grub-*-bin ]] &&
			cmp -s "$file" /usr/share/doc/grub-common/copyright; then
			echo 'See grub-common above (identical notice).'
		elif [[ $package == "$libcpp" ]] &&
			cmp -s "$file" "/usr/share/doc/$libgcc/copyright"; then
			echo 'See libgcc above (identical notice).'
		else
			cat "$file"
		fi
	done
	printf '\n=== Apache License, Version 2.0 ===\n'
	cat /usr/share/common-licenses/Apache-2.0
	printf '\n=== Mozilla Public License, Version 2.0 ===\n'
	cat /usr/share/common-licenses/MPL-2.0
	printf '\n=== GNU GPL version 3 ===\n'
	cat /usr/share/common-licenses/GPL-3
} > "$pkg/LICENSES.txt"

outputs=("$pkg/MiniLinux.iso" "$work/$archive" "$efi")
if [[ $mode == --release ]]; then
	./mini/sources.sh "$work" "$bb" "$hostap" "${packages[@]}"
	(cd "$work" && sha256sum MiniLinux-Sources.tar.gz) > "$pkg/SOURCES.sha256"
	docs+=(SOURCES.sha256)
	outputs+=("$work/MiniLinux-Sources.tar.gz")
fi
# Keep notices available even when only the ISO is written to a USB drive.
for doc in "${docs[@]}"; do
	cp "$pkg/$doc" "$cdroot/"
done

# The signed EFI image still boots from its built-in initramfs alone.
# Export a readable mirror of those bytes, never host credentials/config.
python3 mini/export.py "$cache/linux/usr/initramfs_data.cpio" "$cdroot"
cp -r "$cache/Pictures" "$cdroot/"
cp -al "$cdroot/System/usr/share/icons/mini" "$cdroot/Pictures/Apps"

# Make only the legacy El Torito entry and hybrid MBR with GRUB. The same
# FAT image serves as both UEFI optical boot image and USB system partition.
echo 'Package: BIOS GRUB, EFI stub and ZIP'
esp=$cdroot/efi.img
mformat -i "$esp" -C -T 32768 ::
mmd -i "$esp" ::/EFI ::/EFI/BOOT
mcopy -i "$esp" "$efi" ::/EFI/BOOT/BOOTX64.EFI
# BIOS GRUB loads the very same bytes as an ordinary ISO9660 file. Strict
# BIOS loaders serve plain sector reads (they read grub.cfg this way too)
# but can stall on the FAT loopback path, so never depend on it.
mkdir -p "$cdroot/boot"
cp "$efi" "$cdroot/boot/BOOTX64.EFI"
# --install-modules only copies loose ELF files. Put the entire BIOS path
# in the El Torito core instead, so GRUB never has to fetch .mod files from
# a virtual CD. mkrescue's early config also loads every partition map.
modules='normal linux boot all_video configfile echo test iso9660 fat search loopback cpuid serial memrw read'
parts=$(cat "$grubdir/partmap.lst")
grub-mkrescue -d "$grubdir" -o "$pkg/MiniLinux.iso" --fonts='' --themes='' --locales='' \
	--modules="$modules $parts" --install-modules='' -volid MINI_LINUX \
	-J --efi-boot efi.img -efi-boot-part --efi-boot-image "$cdroot"

# The source kit has its own checksum. The boot ZIP can be verified on its own.
(
	cd "$pkg"
	sha256sum MiniLinux.iso run "${docs[@]}" > SHA256SUMS
	zip -q -X "$work/$archive" MiniLinux.iso run "${docs[@]}" SHA256SUMS
)
mv "${outputs[@]}" build/
sha256sum build/MiniLinux.iso "build/$archive"
