#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Local, explicit release steps. The machine creating the draft needs only
# the independently trusted public key, not the publisher's private keys.
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
if [[ $# != 2 || ( $1 != sign && $1 != draft ) ]]; then
	echo "Использование: $0 sign PRIVATE.pem | draft TRUSTED-PUBLIC.pem" >&2
	exit 2
fi
mode=$1
key=$(realpath -e "$2")
revision=$(git rev-parse HEAD)
repo=${GITHUB_REPOSITORY:-JavaScript1111/Testiii}
tag=mini-$revision
if [[ ${GITHUB_ACTIONS:-} == true || $key == "$PWD/"* || ${MINI_REVIEWED:-} != "$revision" ]]; then
	echo 'Проверьте MINI_REVIEWED и путь ключа: mini/RELEASE.txt' >&2
	exit 1
fi
git diff --quiet HEAD --
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
./mini/verify.sh "$tmp/package"
grep -Fxq "Git base: https://github.com/$repo/tree/$revision" "$tmp/package/BUILD.txt"
grep -Fq 'UEFI: operator-signed EFI stub.' "$tmp/package/BUILD.txt"

cd build
sources=MiniLinux-Sources.tar.gz
zip=MiniLinux-WiFi-x86_64.zip
notes=MiniLinux-Release.txt
public=MiniLinux-Publisher.pem
sums=MiniLinux-SHA256SUMS

checksums() {
	sha256sum "$sources" "$zip" MiniLinux.iso "$notes" "$public"
}

if [[ $mode == sign ]]; then
	: "${MINI_PUBLISHER:?Specify a public publisher name}"
	: "${MINI_CONTACT:?Specify a public contact for requesting sources}"
	if [[ $MINI_PUBLISHER$MINI_CONTACT =~ [[:cntrl:]] ]]; then exit 2; fi
	openssl pkey -in "$key" -pubout -out "$public"
	openssl x509 -in "$tmp/package/SECURE-BOOT.pem" -pubkey -noout > "$tmp/efi.pub"
	if cmp -s "$public" "$tmp/efi.pub"; then
		echo 'Нужен другой ключ, не ключ UEFI.' >&2
		exit 1
	fi
	cat > "$notes" <<EOF
Mini Linux x86-64 — $tag

Издатель: $MINI_PUBLISHER
Контакт по исходникам: $MINI_CONTACT
Исходники этой версии без доплаты:
https://github.com/$repo/releases/download/$tag/$sources

При проблемах с доступом укажите версию $tag и имя файла.
См. NOTICE.txt, LICENSES.txt, README.txt и RELEASE.txt в ZIP.
Сверьте ключ издателя по независимому каналу,
затем подпись $sums.sig и суммы $sums.
EOF
	checksums > "$sums"
	openssl dgst -sha256 -sign "$key" -out "$sums.sig" "$sums"
	openssl dgst -sha256 -verify "$public" -signature "$sums.sig" "$sums"
	echo 'Подписано локально. Файлы не опубликованы.'
else
	openssl dgst -sha256 -verify "$key" -signature "$sums.sig" "$sums"
	checksums | cmp - "$sums"
	openssl pkey -pubin -in "$key" -pubout | cmp - "$public"
	# Never attach new binaries to an existing tag or overwrite prior sources.
	tags=$(gh api "repos/$repo/git/matching-refs/tags/$tag" --jq length)
	if [[ $tags != 0 ]]; then
		echo "Тег $tag уже существует." >&2
		exit 1
	fi
	gh release create "$tag" --repo "$repo" --draft --target "$revision" \
		--title "Mini Linux x86-64 ${revision:0:12}" --notes-file "$notes" \
		"$sources" "$zip" "$notes" "$public" "$sums" "$sums.sig"
fi
