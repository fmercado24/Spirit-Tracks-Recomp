#!/usr/bin/env bash
# Linux release build: one program in dist/linux/ that runs on any 64-bit Linux with
# glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36, SteamOS 3.5 and later), with
# LEEME.txt, LICENCIA.txt and recomplauncher.json. It is compiled against Ubuntu 22.04's
# C library (tools/fetch_linux_sysroot.sh), with SDL3 and the C++ library linked in;
# what SDL needs from the system (X11 or Wayland, PipeWire / PulseAudio / ALSA) it loads
# when it starts. The game's code comes from gen/, made from your ROM (README.md).
#
#   tools/build_linux.sh            (JOBS=n: parallel jobs)
#
# Needs clang, cmake, ninja, wayland-scanner (libwayland-bin), objdump and strip (binutils),
# and what tools/fetch_linux_sysroot.sh needs: curl, xz and dpkg-deb. lld links faster.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build/linux"
DIST="$ROOT/dist/linux"
MAX_GLIBC=2.35

fail() { echo "error: $*" >&2; exit 1; }
for t in clang cmake ninja wayland-scanner objdump; do
    command -v $t >/dev/null || fail "falta $t"
done
ls "$ROOT"/gen/*/dispatch.c >/dev/null 2>&1 || fail "gen/ está vacío: ejecuta antes el recompilador (README.md)"
[ -f "$ROOT/third_party/melonDS/src/NDS.cpp" ] || fail "falta melonDS: tools/fetch_melonds.sh"
if [ ! -f "$ROOT/third_party/SDL/CMakeLists.txt" ] || [ ! -d "$ROOT/third_party/imgui" ]; then
    WITH_SDL=1 "$ROOT/tools/fetch_deps.sh"
fi
"$ROOT/tools/fetch_linux_sysroot.sh"

if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    cmake -S "$ROOT" -B "$BUILD" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchain-linux-portable.cmake" \
        -DCMAKE_BUILD_TYPE=Release -DST_PORTABLE=ON
fi
# the optimization profile made with tools/pgo.sh, if there is one
PROFILE="$ROOT/build/pgo/spirit-tracks.profdata"
if [ -f "$PROFILE" ]; then
    echo "Usando el perfil de optimización: $PROFILE"
    cmake "$BUILD" -DST_PGO_USE="$PROFILE" > /dev/null
else
    cmake "$BUILD" -DST_PGO_USE= > /dev/null
fi
# the generated C files are big: more than ~16 compilers at once can run out of memory
JOBS="${JOBS:-$(( $(nproc) < 16 ? $(nproc) : 16 ))}"
cmake --build "$BUILD" -j"$JOBS"

# it must not need anything newer than Ubuntu 22.04 has, nor the C++ library
EXE="$BUILD/spirit-tracks"
NEWEST=$(objdump -T "$EXE" | grep -o 'GLIBC_[0-9.]*' | sed 's/GLIBC_//' | sort -V | tail -1)
[ "$(printf '%s\n%s\n' "$NEWEST" "$MAX_GLIBC" | sort -V | tail -1)" = "$MAX_GLIBC" ] ||
    fail "el programa pide glibc $NEWEST (más nueva que $MAX_GLIBC)"
if objdump -T "$EXE" | grep -q 'GLIBCXX_\|CXXABI_'; then fail "el programa depende de libstdc++"; fi
NEEDED=$(objdump -p "$EXE" | awk '/NEEDED/ {print $2}' | sort | tr '\n' ' ')
for lib in $NEEDED; do
    case "$lib" in
        libc.so.6|libm.so.6|libdl.so.2|libpthread.so.0|librt.so.1|ld-linux-x86-64.so.2) ;;
        *) fail "el programa enlaza $lib: tiene que cargarse en tiempo de ejecución o ir dentro" ;;
    esac
done

rm -rf "$DIST"
mkdir -p "$DIST"
cp "$EXE" "$DIST/spirit-tracks"
strip "$DIST/spirit-tracks"
# LEEME.txt: the Linux one, with the parts the Windows one has for both (controls, the
# train, the flute, F1, local network, textures, RecompLauncher) where it says @COMUNES@
python3 - "$ROOT/docs/LEEME-linux.txt" "$ROOT/docs/LEEME-windows.txt" "$DIST/LEEME.txt" <<'PY'
import sys
linux, windows, out = (open(p, encoding="utf-8").read() if i < 2 else p for i, p in enumerate(sys.argv[1:]))
start, end = windows.index("CONTROLES (se cambian"), windows.index("NVIDIA DLSS FRAME GENERATION")
assert "@COMUNES@" in linux
open(out, "w", encoding="utf-8").write(linux.replace("@COMUNES@", windows[start:end].rstrip()))
PY
cp "$ROOT/LICENSE" "$DIST/LICENCIA.txt"
cp "$ROOT/recomplauncher.json" "$DIST/"
echo
echo "Listo: $DIST ($(du -h "$DIST/spirit-tracks" | cut -f1); glibc $NEWEST o más nueva; usa $NEEDED)"
