#!/usr/bin/env bash
# Windows build, cross-compiled on Linux / WSL: one self-contained .exe in dist/windows/,
# with LEEME.txt, an empty texturas/ folder for texture packs, and NVIDIA's Streamline
# DLLs for DLSS Frame Generation and Reflex (optional at run time: without them the game
# runs the same, without those two). And dist/spirit-tracks-windows.zip, to take the game
# to another PC: the .exe, LEEME.txt and the licence in a folder, all it needs besides the ROM.
#
#   tools/build_windows.sh                     build into dist/windows/ (JOBS=n: parallel jobs)
#   tools/build_windows.sh --copiar /mnt/c/Juegos/SpiritTracks
#                                              ...and copy it to a Windows folder
#                                              (keeps the .ini, saves and textures there)
#
# Needs clang, cmake, ninja and MinGW-w64 (sudo apt install mingw-w64); lld makes the
# link faster (sudo apt install lld-21). With the profile of tools/pgo.sh in build/pgo/,
# the emulation is optimized with it (profile-guided optimization).
# The ROM is never copied: pick it in the window that opens the first time.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build/windows"
DIST="$ROOT/dist/windows"
COPY_TO=""
while [ $# -gt 0 ]; do
    case "$1" in
        --copiar|--copy) COPY_TO="${2:?falta la carpeta de destino}"; shift 2 ;;
        *) echo "opción desconocida: $1" >&2; exit 2 ;;
    esac
done

fail() { echo "error: $*" >&2; exit 1; }
command -v clang >/dev/null || fail "falta clang"
command -v cmake >/dev/null || fail "falta cmake"
[ -f /usr/x86_64-w64-mingw32/include/windows.h ] ||
    fail "falta MinGW-w64 (cabeceras de Windows). Instálalo con: sudo apt install mingw-w64"
ls -d /usr/lib/gcc/x86_64-w64-mingw32/*/ >/dev/null 2>&1 ||
    fail "falta el GCC de MinGW-w64 (libstdc++). Instálalo con: sudo apt install mingw-w64"
ls "$ROOT"/gen/*/dispatch.c >/dev/null 2>&1 || fail "gen/ está vacío: ejecuta antes el recompilador (README.md)"
[ -f "$ROOT/third_party/melonDS/src/NDS.cpp" ] || fail "falta melonDS: tools/fetch_melonds.sh"
if [ ! -f "$ROOT/third_party/SDL/CMakeLists.txt" ] || [ ! -d "$ROOT/third_party/imgui" ]; then
    "$ROOT/tools/fetch_deps.sh" --windows
fi
[ -f "$ROOT/third_party/streamline/include/sl.h" ] || "$ROOT/tools/fetch_streamline.sh"

GENERATOR=()
command -v ninja >/dev/null && GENERATOR=(-G Ninja)
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    cmake -S "$ROOT" -B "$BUILD" "${GENERATOR[@]}" \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchain-mingw-clang.cmake" \
        -DCMAKE_BUILD_TYPE=Release
fi
# the optimization profile made on Linux (tools/pgo.sh), if there is one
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

# NVIDIA's files: the DLLs next to the .exe (where the game looks for them), their licences
SL="$ROOT/third_party/streamline"
NVIDIA_DLLS=(sl.interposer.dll sl.common.dll sl.dlss_g.dll sl.reflex.dll sl.pcl.dll nvngx_dlssg.dll NvLowLatencyVk.dll)
copy_nvidia() {   # destination folder
    for f in "${NVIDIA_DLLS[@]}"; do cp "$SL/bin/x64/$f" "$1/"; done
    mkdir -p "$1/licencias-nvidia"
    cp "$SL/license.txt" "$1/licencias-nvidia/streamline-license.txt"
    cp "$SL/bin/x64/nvngx_dlss.license.txt" "$SL/bin/x64/reflex.license.txt" "$1/licencias-nvidia/"
}

mkdir -p "$DIST/texturas"
cp "$BUILD/spirit-tracks.exe" "$DIST/"
cp "$ROOT/docs/LEEME-windows.txt" "$DIST/LEEME.txt"
cp "$ROOT/LICENSE" "$DIST/LICENCIA.txt"
copy_nvidia "$DIST"
ZIP="$ROOT/dist/spirit-tracks-windows.zip"
python3 - "$ZIP" "$DIST/spirit-tracks.exe" "$DIST/LEEME.txt" "$DIST/LICENCIA.txt" <<'PY'
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1] + ".tmp", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for f in sys.argv[2:]:
        z.write(f, "SpiritTracks/" + os.path.basename(f))
os.replace(sys.argv[1] + ".tmp", sys.argv[1])
PY
echo
echo "Listo: $DIST ($(du -h "$DIST/spirit-tracks.exe" | cut -f1))"
echo "Para otro PC: $ZIP ($(du -h "$ZIP" | cut -f1)): el .exe, LEEME.txt y LICENCIA.txt, sin nada más"

if [ -n "$COPY_TO" ]; then
    mkdir -p "$COPY_TO/texturas"
    cp "$DIST/spirit-tracks.exe" "$COPY_TO/"
    cp "$DIST/LEEME.txt" "$DIST/LICENCIA.txt" "$COPY_TO/"
    copy_nvidia "$COPY_TO"
    echo "Copiado a: $COPY_TO"
    command -v wslpath >/dev/null && echo "En Windows: $(wslpath -w "$COPY_TO")"
elif command -v wslpath >/dev/null; then
    echo "En Windows: $(wslpath -w "$DIST")"
fi
