#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Test the real supplicant against hostapd on two virtual radios. Never replace
# build/bzImage or add test radios, AP tools or credentials to the normal image.
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
work=$PWD/.cache/mini
kernel=$work/linux
hostap=$work/hostap-2.12.2
lab=$work/wifi-test
if [[ ! -f $kernel/rootfs.list || ! -x build/run ]]; then
	echo 'Сначала выполните ./build.sh' >&2
	exit 1
fi
mkdir -p "$lab"

# Use the same pinned sources, static toolchain and nl80211 backend as the client.
flags="-Os -idirafter /usr/include -idirafter /usr/include/$(gcc -print-multiarch)"
for app in hostapd wpa_cli; do
	dir=hostapd
	if [[ $app == wpa_cli ]]; then dir=wpa_supplicant; fi
	CFLAGS="$flags -I$work/libnl-tiny/include" make -s -C "$hostap/$dir" \
		-j"${JOBS:-$(nproc)}" CC=musl-gcc PKG_CONFIG=true CONFIG_FILE="$PWD/mini/wpa.config" \
		LDFLAGS="-static -s -L$work/libnl-tiny" QUIET=1 "$app"
done

# The AP has a dedicated, unnumbered bridge port. Only the second run adds
# an independent Ethernet adapter for exercising explicit interface switches.
# Generate a new disposable test passphrase, unrelated to any real network.
cat > "$lab/ap.conf" <<EOF_AP
interface=wlan1
bridge=br0
ssid=Mini Тест
hw_mode=g
channel=1
wpa=2
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
wpa_passphrase=T!$(python3 -c 'import secrets; print(secrets.token_hex(5))')
EOF_AP
cat > "$lab/radios" <<'EOF_RADIOS'
#!/bin/sh
set -e
if [ -d /sys/class/net/eth1 ]; then
	ip link set eth1 name eth0
	ip link set eth0 up
fi
hostapd -B /etc/ap.conf
ip link set uplink master br0
ip link set uplink up
ip link set br0 up
EOF_RADIOS
cat > "$lab/inittab" <<'EOF_INIT'
::sysinit:/bin/ip link set eth0 name uplink
::sysinit:/etc/boot
::sysinit:/etc/radios
EOF_INIT
grep -v '^::sysinit:' mini/inittab >> "$lab/inittab"
# Only this disposable lab grants the guest group access to the test
# supplicant socket. Inherit its group via setgid on the directory.
sed -e '/^file \/etc\/inittab /d' -e 's|^dir /run/wpa .*|dir /run/wpa 2750 0 1000|' \
	"$kernel/rootfs.list" > "$lab/files"
cat >> "$lab/files" <<EOF_LIST
file /etc/inittab $lab/inittab 0644 0 0
file /etc/radios $lab/radios 0755 0 0
file /etc/ap.conf $lab/ap.conf 0600 0 0
file /bin/hostapd $hostap/hostapd/hostapd 0755 0 0
file /bin/wpa_cli $hostap/wpa_supplicant/wpa_cli 0755 0 0
EOF_LIST
# The lab ships its own inittab; refresh the boot integrity manifest so
# the swapped file is not read as damage on the first boot.
grep -v '  /etc/inittab$' "$work/system.sha256" > "$lab/system.sha256"
printf '%s  %s\n' "$(sha256sum "$lab/inittab" | cut -d ' ' -f1)" \
	/etc/inittab >> "$lab/system.sha256"
sed -i "s|^file /etc/system.sha256 .*|file /etc/system.sha256 $lab/system.sha256 0644 0 0|" \
	"$lab/files"
# Reuse this disposable kernel for the Win32 compatibility test: userspace
# must not rely on FSGSBASE even if the virtual CPU advertises it in CPUID.
sed -e "s|^CONFIG_INITRAMFS_SOURCE=.*|CONFIG_INITRAMFS_SOURCE=\"$lab/files\"|" \
	-e 's/^CONFIG_CMDLINE="/CONFIG_CMDLINE="nofsgsbase /' mini/kernel.config > "$lab/overlay"
printf 'CONFIG_MAC80211_HWSIM=y\nCONFIG_BRIDGE=y\n' >> "$lab/overlay"
kmake=(make -s -j"${JOBS:-$(nproc)}" ARCH=x86_64 O="$kernel" LOCALVERSION=)
"${kmake[@]}" KCONFIG_ALLCONFIG="$lab/overlay" allnoconfig
"${kmake[@]}" bzImage
cp "$kernel/arch/x86/boot/bzImage" "$lab/bzImage"
cp build/run "$lab/run"
python3 mini/smoke.py --wifi
python3 mini/smoke.py --wifi --dual
