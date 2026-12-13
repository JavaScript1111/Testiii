#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Called by iso.sh for a clean --release build, before the Wi-Fi lab changes
# the kernel configuration. Never archive the working directory wholesale.
set -euo pipefail
work=$1
bb=$2
hostap=$3
shift 3
kit=$work/MiniLinux-Sources
cache=$kit/linux/.cache/mini
mkdir -p "$kit"/{configs,deb-src}
git diff --quiet HEAD --
cp mini/SOURCES.txt "$kit/README.txt"
cp "$work/zip"/{BUILD,LICENSES,NOTICE}.txt "$kit/"
cp .cache/mini/linux/.config "$kit/configs/linux.config"
cp .cache/mini/linux/rootfs.list "$kit/configs/"
cp "$bb/.config" "$kit/configs/busybox.config"
cp "$hostap/wpa_supplicant/.config" "$kit/configs/wpa.config"

# Copy only the pinned, original inputs. The build scripts and notice patch
# in the Git tree reapply the changes. No object files or local cache edits.
mkdir -p "$cache"
(
	cd .cache/mini
	cp inputs.sha256 "$cache/"
	while read -r _ file; do
		cp --parents -- "$file" "$cache/"
	done < inputs.sha256
	cd "$cache"
	sha256sum -c inputs.sha256
)

# GRUB's BIOS and EFI modules may come from different source packages.
# Require the *installed* source versions, including distribution patches;
# a link to a newer upstream release is not a substitute.
echo 'Sources: distribution packages'
dpkg-query -W -f='${source:Package}=${source:Version}\n' "$@" |
	LC_ALL=C sort -u > "$kit/deb-src/packages.txt"
(
	cd "$kit/deb-src"
	mapfile -t packages < packages.txt
	# Even a file: mirror must yield files, not symlinks to the build host.
	timeout -k 10s 3m apt-get -q -o Acquire::Retries=2 -o Acquire::Source-Symlinks=false \
		--only-source --download-only source "${packages[@]}" </dev/null
	for source in "${packages[@]}"; do
		grep -Fxq "Version: ${source#*=}" "${source%=*}"_*.dsc
	done
)

# Stream the commit directly into the archive instead of writing a second
# kernel tree to disk. Each --add-file uses the preceding --prefix.
echo 'Sources: Git archive'
shopt -s globstar dotglob
extra=()
for file in "$kit"/**/*; do
	[[ -f $file ]] || continue
	relative=${file#"$work"/}
	extra+=("--prefix=${relative%/*}/" "--add-file=$file")
done
git archive --format=tar "${extra[@]}" --prefix=MiniLinux-Sources/linux/ HEAD |
	gzip -n -4 > "$work/MiniLinux-Sources.tar.gz"
