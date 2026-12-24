#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Called by build.sh after verifying all upstream archives. No network access
# from CMake, pip or the trampoline generator; use the host clang bindings.
set -euo pipefail
work=$1
jobs=$2
tcc=$work/tcc-mob
wine=$work/winedll
loader=$work/wibo-1.2.0
rt=$work/rt-i386
export AUTOVENV=0 LC_ALL=C
unset C_INCLUDE_PATH CPATH LIBRARY_PATH
python3 -c 'import clang.cindex'
libclang=${LIBCLANG_PATH:-$(llvm-config --libdir)/libclang.so}
if [[ ! -f $libclang ]]; then
	echo "Missing libclang: $libclang" >&2
	exit 1
fi

# Replace the upstream prebuilt compiler-rt archive with a fresh one from
# LLVM sources. Only the i386 arithmetic and stack helpers are needed.
mkdir -p "$rt"
for src in "$work"/compiler-rt/lib/builtins/i386/*.S; do
	obj=$rt/${src##*/}.o
	if [[ ! -f $obj || $src -nt $obj || ${src%/*}/../assembly.h -nt $obj || $0 -nt $obj ]]; then
		clang --target=i686-pc-windows-gnu -c "$src" -o "$obj"
	fi
done
rm -f "$rt/builtins.a"
llvm-ar rcsD "$rt/builtins.a" "$rt"/*.o
install -C -m 0644 "$rt/builtins.a" "$wine/vendor/libclang_rt.builtins-i386.a"
if ! grep -Fq '!jmp->Registration ||' "$wine/dlls/msvcrt/except_i386.c"; then
	patch --forward --fuzz=0 -d "$wine" -p1 < mini/winedll.diff
fi
cmake -G Ninja -S "$wine" -B "$work/dll-build" -DCMAKE_BUILD_TYPE=MinSizeRel \
	-DCMAKE_TOOLCHAIN_FILE="$wine/cmake/toolchains/i686-windows-clang.cmake"
cmake --build "$work/dll-build" -j "$jobs" --target msvcrt ucrtbase

if ! grep -Fq -- '-Ttext-segment=' "$loader/CMakeLists.txt"; then
	patch --forward --fuzz=0 -d "$loader" -p1 < mini/wibo.diff
fi
# A VM can advertise FSGSBASE in CPUID without enabling it for userspace.
if ! grep -Fq 'getauxval(AT_HWCAP2)' "$loader/src/setup_linux.cpp"; then
	patch --forward --fuzz=0 -d "$loader" -p1 < mini/wibo-fsgsbase.diff
fi
cmake -G Ninja -S "$loader" -B "$work/wibo-build" -DCMAKE_BUILD_TYPE=MinSizeRel \
	-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DWIBO_VERSION=1.2.0 \
	-DWIBO_ENABLE_LTO=OFF -DWIBO_ENABLE_FIXTURE_TESTS=OFF -DWIBO_ENABLE_WINE_DLLS=OFF \
	-DFETCHCONTENT_FULLY_DISCONNECTED=ON -DFETCHCONTENT_SOURCE_DIR_MIMALLOC="$work/mini-mi" \
	-DLIBCLANG_LIBRARY="$libclang" \
	-DCMAKE_CXX_FLAGS='-ffunction-sections -fdata-sections' \
	-DCMAKE_EXE_LINKER_FLAGS='-static-libgcc -static-libstdc++ -Wl,--gc-sections -s' \
	-DMSVCRT_DLL="$work/dll-build/dlls/msvcrt/msvcrt.dll" \
	-DUCRTBASE_DLL="$work/dll-build/dlls/ucrtbase/ucrtbase.dll"
cmake --build "$work/wibo-build" -j "$jobs" --target wibo
# The guest loader lives at a Corex path; the same-length rename keeps
# every ELF offset valid without relinking.
python3 - "$work/wibo-build/wibo" <<'PY'
import sys
path = sys.argv[1]
data = open(path, 'rb').read()
data = data.replace(b'ld-linux-x86-64', b'ld-corex-x86-64')
open(path, 'wb').write(data)
PY
# Only glibc and its ELF loader are present in the image, not host C++ libs.
deps=$(readelf -d "$work/wibo-build/wibo" | grep NEEDED)
if grep -Fv -e '[libc.so.6]' -e '[ld-corex-x86-64.so.2]' <<< "$deps"; then
	echo 'Unexpected dependency in wibo' >&2
	exit 1
fi

if [[ ! -f $tcc/config.mak || $0 -nt $tcc/config.mak ]]; then
	(cd "$tcc" && ./configure --prefix=/usr --cc='musl-gcc -static' \
		--extra-ldflags=-s --extra-cflags=-Os --config-bcheck=no --config-backtrace=no)
fi
make -s -C "$tcc" -j"$jobs" GITHASH=no i386-win32-libtcc1.a
# Compile actual i386 console images, including every desktop client. None
# of the client translation units are linked into the native window service.
win32() {
	local image=$work/$1.exe
	shift
	"$tcc/i386-win32-tcc" -B"$tcc/win32" -I"$tcc/include" -L"$tcc" -o "$work/new.exe" "$@"
	install -C -m 0644 "$work/new.exe" "$image"
	objdump -f "$image" | grep 'file format pei-i386'
	objdump -p "$image" | grep 'Windows CUI'
}
for example in Calc Counter Hello; do
	win32 "$example" "mini/$example.c"
done
win32 Lua "$work/lua-5.4.8/onelua.c"
clients=()
for src in mini/clients/[A-Z]*.c; do
	name=${src##*/}
	clients+=("${name%.c}.exe")
	win32 "${name%.c}" -I"$work/glfw-3.4/include" mini/clients/main.c "$src"
done
# Bind the native compatibility path to the exact eight PE images in this
# build. No wildcard over cached binaries, user programs or arbitrary names.
python3 - "$work" "${clients[@]}" > "$work/bundled.inc.new" <<'PY'
from pathlib import Path
import sys

for name in sys.argv[2:]:
    path = Path(sys.argv[1]) / name
    image = ''.join(f'\\x{byte:02x}' for byte in path.read_bytes())
    print(f'CLIENT({path.stem}, "{image}")')
PY
install -C -m 0644 "$work/bundled.inc.new" "$work/bundled.inc"
rm "$work/bundled.inc.new"
install -C -m 0644 mini/Calc.c "$work/Calc.c"

# The same notices travel with the installed binaries and in the ISO/ZIP.
{
	printf '=== TinyCC (LGPL 2.1, see also runtime linking exception) ===\n'
	sed -n '1,/^ \*\//p' "$tcc/tcc.c"
	sed -n '1,/^\*\//p' "$tcc/lib/libtcc1.c"
	cat "$tcc/COPYING"
	printf '\n=== wibo 1.2.0 and mimalloc ===\n'
	cat "$loader/LICENSE" "$work/mini-mi/LICENSE"
	sed -n '1,/^ \*\//p' "$loader/dll/advapi32/md5.c"
	sed -n '/^This software is available as a choice/,$p' "$loader/dll/advapi32/sha1.h"
	printf '\n=== Wine CRT DLLs (msvcrt, ucrtbase) and math library ===\n'
	cat "$wine/LICENSE" "$wine/COPYING.LIB" "$wine/libs/musl/COPYRIGHT"
	sed -n '1,/^ \*\//p' "$wine/dlls/msvcrt/math.c"
	printf '\n=== LLVM compiler-rt (i386 builtins) ===\n'
	cat "$work/compiler-rt/LICENSE.TXT"
	printf '\n=== Corex changes, 2026-12-12 ===\n'
	sed -n '/^Corex,/p' mini/wibo.diff mini/wibo-fsgsbase.diff mini/winedll.diff
} > "$work/Win32-LICENSE.new"
install -C -m 0644 "$work/Win32-LICENSE.new" "$work/Win32-LICENSE"
rm "$work/Win32-LICENSE.new"

# Keep upstream headers/definitions and their notices intact. No tests,
# native build tools, CMake cache or target toolchain for other platforms.
base=/usr/lib/tcc/win32
{
	echo "file /etc/Win32-LICENSE $work/Win32-LICENSE 0644 0 0"
	echo "file /bin/wibo $work/wibo-build/wibo 0755 0 0"
	echo "file /bin/tcc $tcc/i386-win32-tcc 0755 0 0"
	echo "file /usr/share/mini/Calc.c $PWD/mini/Calc.c 0644 0 0"
	echo 'dir /Apps 0755 0 0'
	for name in "${clients[@]}"; do
		echo "file /Apps/$name $work/$name 0644 0 0"
	done
	for name in Calc.c Calc.exe Counter.exe Hello.exe Lua.exe; do
		echo "file /home/guest/Apps/$name $work/$name 0600 1000 1000"
	done
	for dir in /usr/lib/tcc "$base" "$base/lib" "$base/include"; do
		echo "dir $dir 0755 0 0"
	done
	for lib in "$tcc"/win32/lib/*.def "$tcc/i386-win32-libtcc1.a"; do
		echo "file $base/lib/${lib##*/} $lib 0644 0 0"
	done
	cd "$tcc"
	find win32/include -mindepth 1 -type d | sort | while read -r dir; do
		echo "dir $base/${dir#win32/} 0755 0 0"
	done
	find include win32/include -type f -name '*.h' | sort | while read -r header; do
		echo "file $base/${header#win32/} $tcc/$header 0644 0 0"
	done
} > "$work/win32.list"
