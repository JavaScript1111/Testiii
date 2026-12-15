#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Host-side test, after build.sh. No guest dependency on Mesa or libvirglrenderer.
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# The strict launcher should fail before it starts a VM on forced software GL.
status=0
LIBGL_ALWAYS_SOFTWARE=1 timeout 5s ./mini/run --gpu --offline -display none || status=$?
if [[ $status != 2 ]]; then
	echo 'Expected --gpu to refuse software OpenGL' >&2
	exit 1
fi

read -ra flags <<< "$(pkg-config --cflags --libs virglrenderer)"
cc -O2 -Wall -Wextra -I.cache/mini/glfw-3.4/include \
	mini/{test-virgl,virgl,models,raster}.c "${flags[@]}" -lm -o "$tmp/test-virgl"
EGL_PLATFORM=surfaceless "$tmp/test-virgl"
