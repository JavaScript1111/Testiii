#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Check a signed --release build before testing or signing the download set.
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
package=$(realpath -m "${1:?Specify a new extraction directory}")
mkdir "$package"
tmp=$(mktemp -d)
# grub-mkrescue uses -r. xorriso restores directories as 0555, so even a
# successful verification would fail to remove the extracted files as non-root.
trap 'find "$tmp" -type d -exec chmod u+w {} +; rm -rf "$tmp"' EXIT
echo "verify: unzip"
unzip -q build/MiniLinux-WiFi-x86_64.zip -d "$package"
(cd "$package" && sha256sum -c SHA256SUMS)
echo "verify: sources-cmp"
(cd build && sha256sum MiniLinux-Sources.tar.gz) | cmp - "$package/SOURCES.sha256"
echo "verify: iso-cmp"
cmp build/MiniLinux.iso "$package/MiniLinux.iso"
cmp mini/NOTICE.txt "$package/NOTICE.txt"
cmp mini/RELEASE.txt "$package/RELEASE.txt"

# Check the actual BIOS loader, both kernel copies and the FAT partition.
extract=(-extract /boot/grub "$tmp/grub" -extract /efi.img "$tmp/efi.img"
	-extract /boot/BOOTX64.EFI "$tmp/boot-bios.efi"
	-extract /System "$tmp/System" -extract /System.tsv "$tmp/System.tsv"
	-extract /Pictures "$tmp/Pictures")
docs=(README.txt NOTICE.txt RELEASE.txt LICENSES.txt BUILD.txt SOURCES.sha256 SECURE-BOOT.pem)
for doc in "${docs[@]}"; do extract+=(-extract "/$doc" "$tmp/$doc"); done
echo "verify: xorriso"
xorriso -osirrox on -indev "$package/MiniLinux.iso" "${extract[@]}"
echo "verify: grub-cmp"
cmp mini/grub.cfg "$tmp/grub/grub.cfg"
echo "verify: eltorito"
test -s "$tmp/grub/i386-pc/eltorito.img"
if [[ -n $(find "$tmp/grub" -name '*.mod' -print -quit) ]]; then
	echo 'Unexpected external GRUB modules on the ISO' >&2
	exit 1
fi
echo "verify: export"
python3 mini/export.py --check .cache/mini/linux/usr/initramfs_data.cpio "$tmp"
echo "verify: apps-diff"
diff -r "$tmp/Pictures/Apps" mini/icons
for width in 800 1024; do
	diff -r "$tmp/Pictures/$width" ".cache/mini/Pictures/$width"
done
for doc in "${docs[@]}"; do cmp "$package/$doc" "$tmp/$doc"; done
echo "verify: mcopy"
mcopy -i "$tmp/efi.img" ::/EFI/BOOT/BOOTX64.EFI "$tmp/boot.efi"
cmp build/BOOTX64.EFI "$tmp/boot.efi"
cmp build/BOOTX64.EFI "$tmp/boot-bios.efi"
echo "verify: sbverify"
sbverify --cert "$package/SECURE-BOOT.pem" "$tmp/boot.efi"

# Compare to the direct kernel too. In PE32+ signing updates only the
# checksum and certificate directory in the original bytes. Then check that
# a bit change in the payload invalidates the signature.
python3 - "$tmp/boot.efi" <<'PY'
from pathlib import Path
import sys

image = Path(sys.argv[1])
data = bytearray(image.read_bytes())
kernel = Path('build/bzImage').read_bytes()
header = int.from_bytes(kernel[60:64], 'little') + 24
original = data[:len(kernel)]
for start, size in ((header + 64, 4), (header + 144, 8)):
    original[start:start + size] = kernel[start:start + size]
if original != kernel:
    sys.exit('EFI payload differs from the built kernel')
data[len(data) // 2] ^= 1
image.write_bytes(data)
PY
if sbverify --cert "$package/SECURE-BOOT.pem" "$tmp/boot.efi"; then
	echo 'Signature check accepted a modified kernel' >&2
	exit 1
fi
