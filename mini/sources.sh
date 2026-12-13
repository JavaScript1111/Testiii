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
mkdir -p "$kit"/{linux,configs,deb-src}
git diff --quiet HEAD --
git archive --format=tar HEAD | tar -xf - -C "$kit/linux"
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
dpkg-query -W -f='${source:Package}=${source:Version}\n' "$@" |
	LC_ALL=C sort -u > "$kit/deb-src/packages.txt"
(
	cd "$kit/deb-src"
	while read -r source; do
		# A local APT mirror must yield real files, not links to the build host.
		apt-get -q -o Acquire::Retries=3 -o Acquire::Source-Symlinks=false \
			--only-source --download-only source "$source" </dev/null
		grep -Fxq "Version: ${source#*=}" "${source%=*}"_*.dsc
	done < packages.txt
)
tar --sort=name --owner=0 --group=0 -C "$work" -cf - MiniLinux-Sources |
	gzip -n -4 > "$work/MiniLinux-Sources.tar.gz"
