#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Test the shipped bytes and an independent extraction of the source kit.
set -euo pipefail
unset MINI_EFI_KEY MINI_EFI_CERT
cd "$(dirname "$(realpath "$0")")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# The job log zip is not always fetchable afterwards; surface the exact
# failing command as a check annotation.
set -E
trap 'echo "::error::check-release: ${BASH_COMMAND} (line ${LINENO})"' ERR
package=$tmp/package
kit=$tmp/MiniLinux-Sources
if ! ./mini/verify.sh "$package" > "$tmp/verify.log" 2>&1; then
	cat "$tmp/verify.log"
	# One annotation: GitHub keeps only a handful per check-run.
	tail -n 40 "$tmp/verify.log" | python3 -c 'import sys
lines = [l.rstrip("\n").replace("%", "%25") for l in sys.stdin]
print("::error::verify.sh failed: " + "%0A".join(lines))'
	exit 1
fi
cat "$tmp/verify.log"
supplicant=(.cache/mini/hostap-*/wpa_supplicant/wpa_supplicant)
"${supplicant[0]}" -v | grep -F 'libnl-tiny: Copyright'

tar -xzf build/MiniLinux-Sources.tar.gz -C "$tmp"
# Take the configuration checks before the radio lab can change Kbuild's O=.
cmp "$kit/configs/linux.config" .cache/mini/linux/.config
cmp "$kit/configs/busybox.config" .cache/mini/busybox-*/.config
cmp "$kit/configs/wpa.config" mini/wpa.config
cmp "$kit/configs/mozilla.list" .cache/mini/mozilla.list
for source in lua-5.4.8 tcc-mob wibo-1.2.0 mini-mi winedll compiler-rt; do
	cmp "$kit/linux/.cache/mini/$source.tar.gz" ".cache/mini/$source.tar.gz"
done
grep -Fq 'Ash Wolf & Decompals' "$package/LICENSES.txt"
grep -Fq 'the Wine project authors' "$package/LICENSES.txt"
grep -Fq 'Copyright (C) 1994-2025 Lua.org, PUC-Rio.' "$package/LICENSES.txt"
for doc in BUILD.txt NOTICE.txt RELEASE.txt LICENSES.txt SECURE-BOOT.pem; do
	cmp "$kit/$doc" "$package/$doc"
done

rebuild() {
	cd "$kit/linux"
	(cd .cache/mini && sha256sum -c inputs.sha256)
	mkdir .cache/mini/libnl-tiny
	tar -xzf .cache/mini/libnl-tiny.tar.gz --strip-components=1 -C .cache/mini/libnl-tiny
	./build.sh --iso
}

optical() {
	python3 mini/smoke.py --package "$package"
	python3 mini/smoke.py --package "$package" --uefi
	python3 mini/smoke.py --package "$package" --secure-boot
	python3 mini/smoke.py
}

usb() {
	python3 mini/smoke.py --package "$package" --usb
	python3 mini/smoke.py --package "$package" --usb --uefi
	python3 mini/smoke.py --package "$package" --usb --secure-boot
	python3 mini/smoke.py --offline --virtio --import-exe
}

# Separate work trees for the two makes. Neither touches the ISO or the
# launcher's build/bzImage. A failed background check must fail the job.
export JOBS=${JOBS:-$(( ($(nproc) + 1) / 2 ))}
(time rebuild) > "$tmp/rebuild.log" 2>&1 &
rebuild_pid=$!
(time ./mini/smoke-wifi.sh) > "$tmp/wifi.log" 2>&1 &
wifi_pid=$!
(time optical) > "$tmp/optical.log" 2>&1 &
optical_pid=$!
(time usb) > "$tmp/usb.log" 2>&1 &
usb_pid=$!

status=0
report() {
	local check=$1 pid=$2
	echo "::group::$check"
	if ! wait "$pid"; then
		echo "::error::Failed check: $check"
		status=1
	fi
	cat "$tmp/$check.log"
	echo '::endgroup::'
}
report rebuild "$rebuild_pid"
report wifi "$wifi_pid"
report optical "$optical_pid"
report usb "$usb_pid"
exit "$status"
