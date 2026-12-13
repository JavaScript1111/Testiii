#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Make a hybrid live ISO from the production kernel (including its initramfs).
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
if [[ ! -s build/bzImage || ! -x build/run ]]; then
	echo 'Сначала выполните ./build.sh' >&2
	exit 1
fi
for platform in i386-pc x86_64-efi; do
	if [[ ! -f /usr/lib/grub/$platform/normal.mod ]]; then
		echo "Нет модулей GRUB для $platform. Установите grub-pc-bin и grub-efi-amd64-bin." >&2
		exit 1
	fi
done

work=$(mktemp -d "$PWD/build/.iso.XXXXXX")
trap 'rm -rf "$work"' EXIT
cdroot=$work/cd
pkg=$work/zip
archive=MiniLinux-WiFi-x86_64.zip
mkdir -p "$cdroot/boot/grub" "$pkg"
cp build/bzImage "$cdroot/boot/linux"
grub-script-check mini/grub.cfg
cp mini/grub.cfg "$cdroot/boot/grub/grub.cfg"

# GRUB's rescue image includes El Torito entries, a hybrid MBR and an EFI
# partition. Its startup config loads the partition maps from partmap.lst.
parts=$(cat /usr/lib/grub/i386-pc/partmap.lst)
grub-mkrescue -o "$pkg/MiniLinux.iso" --fonts='' --themes='' --locales='' \
	--install-modules="normal linux boot all_video configfile echo test iso9660 fat search $parts" \
	-volid MINI_LINUX "$cdroot"

cp -p build/run "$pkg/"
sed '/^Linux kernel$/,$d' README > "$pkg/README.txt"
repo=${GITHUB_SERVER_URL:-https://github.com}/${GITHUB_REPOSITORY:-JavaScript1111/Testiii}
revision=${GITHUB_SHA:-$(git rev-parse HEAD 2>/dev/null || echo master)}
{
	echo "Source: $repo/tree/$revision"
	if [[ -n ${GITHUB_RUN_ID:-} ]]; then
		echo "Build: $repo/actions/runs/$GITHUB_RUN_ID"
	fi
	grub-mkrescue --version
} > "$pkg/BUILD.txt"
{
	cat COPYING LICENSES/exceptions/Linux-syscall-note
	cat .cache/mini/busybox-*/LICENSE .cache/mini/glfw-*/LICENSE.md
	sed '/^Features$/,$d' .cache/mini/hostap-*/wpa_supplicant/README
	grep -hi 'copyright (c)' .cache/mini/libnl-tiny/*.c | sort -u
	cat /usr/share/common-licenses/LGPL-2.1 /usr/share/doc/{musl,fonts-dejavu-core}/copyright
	cat .cache/mini/firmware/LICENCE.*
	cat /usr/share/doc/grub-common/copyright /usr/share/common-licenses/GPL-3
} > "$pkg/LICENSES.txt"

# Use a fresh ZIP and an explicit file list. Do not ship the test kernel,
# a second copy of the kernel, or another disk image with identical contents.
(
	cd "$pkg"
	sha256sum MiniLinux.iso run > SHA256SUMS
	zip -q -X "$work/$archive" MiniLinux.iso run README.txt BUILD.txt LICENSES.txt SHA256SUMS
)
mv "$pkg/MiniLinux.iso" "$work/$archive" build/
sha256sum build/MiniLinux.iso "build/$archive"
