#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Host-side test, after build.sh. No guest dependency on Mesa or libvirglrenderer.
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Both checks must fail before starting a VM, even on hosts without a GPU.
refuse() {
	local reason=$1 status=0
	shift
	LIBGL_ALWAYS_SOFTWARE=1 timeout 5s ./mini/run --gpu --offline -display none "$@" \
		>"$tmp/launcher.log" 2>&1 || status=$?
	if [[ $status != 2 ]] || ! grep -Fq "$reason" "$tmp/launcher.log"; then
		cat "$tmp/launcher.log" >&2
		echo "Expected --gpu to refuse: $reason" >&2
		exit 1
	fi
}
refuse 'программный OpenGL'
refuse 'ACPI' -machine pc,acpi=off

read -ra flags <<< "$(pkg-config --cflags --libs virglrenderer)"
cc -O2 -Wall -Wextra -I.cache/mini/glfw-3.4/include \
	mini/{test-virgl,virgl,models,raster}.c "${flags[@]}" -lm -o "$tmp/test-virgl"
EGL_PLATFORM=surfaceless "$tmp/test-virgl"
