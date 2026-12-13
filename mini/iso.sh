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
for platform in i386-pc x86_64-efi; do
	if [[ ! -f /usr/lib/grub/$platform/normal.mod ]]; then
		echo "Нет модулей GRUB для $platform. Установите grub-pc-bin и grub-efi-amd64-bin." >&2
		exit 1
	fi
done

echo 'Package: notices and build information'
work=$(mktemp -d "$PWD/build/.iso.XXXXXX")
trap 'rm -rf "$work"' EXIT
cdroot=$work/cd
pkg=$work/zip
archive=MiniLinux-WiFi-x86_64.zip
docs=(README.txt NOTICE.txt LICENSES.txt BUILD.txt)
mkdir -p "$cdroot/boot/grub" "$pkg"
cp build/bzImage "$cdroot/boot/linux"
grub-script-check mini/grub.cfg
cp mini/grub.cfg "$cdroot/boot/grub/grub.cfg"
cp -p build/run "$pkg/"
cp mini/NOTICE.txt "$pkg/"
sed '/^Linux kernel$/,$d' README > "$pkg/README.txt"

grub=(grub-common grub-pc-bin grub-efi-amd64-bin)
packages=("${grub[@]}" musl-dev fonts-dejavu-core)
libgcc=libgcc-$(gcc -dumpversion)-dev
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
	printf 'Linux: %s\n' "$(<"$cache/linux/include/config/kernel.release")"
	grub-mkrescue --version
	printf '\nBinary package / version / source package / source version:\n'
	dpkg-query -W -f='${binary:Package}\t${Version}\t${source:Package}\t${source:Version}\n' \
		"${packages[@]}" "$libgcc" linux-libc-dev
	printf '\nInputs, relative to .cache/mini/ (SHA-256):\n'
	cat "$cache/inputs.sha256"
} > "$pkg/BUILD.txt"

{
	printf '=== Linux kernel: COPYING, syscall note and GPL version 2 ===\n'
	cat COPYING LICENSES/exceptions/Linux-syscall-note LICENSES/preferred/GPL-2.0
	printf '\n=== BusyBox ===\n'
	cat "$bb/AUTHORS" "$bb/LICENSE"
	printf '\n=== GLFW ===\n'
	cat "$glfw/LICENSE.md"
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
	for package in musl fonts-dejavu-core "$libgcc" "${grub[@]}"; do
		printf '\n=== %s ===\n' "$package"
		file=/usr/share/doc/$package/copyright
		if [[ $package == grub-*-bin ]] &&
			cmp -s "$file" /usr/share/doc/grub-common/copyright; then
			echo 'See grub-common above (identical notice).'
		else
			cat "$file"
		fi
	done
	printf '\n=== GNU GPL version 3 ===\n'
	cat /usr/share/common-licenses/GPL-3
} > "$pkg/LICENSES.txt"

outputs=("$pkg/MiniLinux.iso" "$work/$archive")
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

# GRUB's rescue image includes El Torito entries, a hybrid MBR and an EFI
# partition. Its startup config loads the partition maps from partmap.lst.
echo 'Package: GRUB and ZIP'
modules='normal linux boot all_video configfile echo test iso9660 fat search'
parts=$(cat /usr/lib/grub/i386-pc/partmap.lst)
grub-mkrescue -o "$pkg/MiniLinux.iso" --fonts='' --themes='' --locales='' \
	--install-modules="$modules $parts" -volid MINI_LINUX "$cdroot"

# The source kit has its own checksum. The boot ZIP can be verified on its own.
(
	cd "$pkg"
	sha256sum MiniLinux.iso run "${docs[@]}" > SHA256SUMS
	zip -q -X "$work/$archive" MiniLinux.iso run "${docs[@]}" SHA256SUMS
)
mv "${outputs[@]}" build/
sha256sum build/MiniLinux.iso "build/$archive"
