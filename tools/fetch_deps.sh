#!/usr/bin/env bash
# Fetch the third-party source code used by the PC frontend (all of it is built
# from source; nothing prebuilt is downloaded):
#   imgui   (MIT)        the F1 menu
#   stb     (MIT/PD)     PNG reading/writing: texture packs, screenshots
#   xbrz    (GPL-3.0)    texture upscaling (copy kept in PPSSPP's ext/xbrz)
#   SDL3    (zlib)       only for the Windows cross build (tools/build_windows.sh);
#                        the Linux build uses the system SDL3
# Then applies patches/melonDS-*.patch to third_party/melonDS (tools/fetch_melonds.sh).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TP="$ROOT/third_party"
mkdir -p "$TP"

IMGUI_TAG="v1.93.1"
SDL_TAG="release-3.4.22"
PPSSPP_TAG="v2.0.1"
STB_COMMIT="21866938dc8288aec83f31bb02e655a0d3847cd7"

clone() {   # clone <dir> <url> <tag>
    local dir="$TP/$1"
    if [ -d "$dir" ]; then echo "$1: already present"; return; fi
    git -c advice.detachedHead=false clone -q --depth 1 --branch "$3" "$2" "$dir"
    echo "$1 $3 -> $dir"
}

clone imgui https://github.com/ocornut/imgui "$IMGUI_TAG"
if [ "${1:-}" = "--windows" ] || [ "${WITH_SDL:-0}" = 1 ]; then
    clone SDL https://github.com/libsdl-org/SDL "$SDL_TAG"
fi

if [ ! -d "$TP/stb" ]; then
    mkdir -p "$TP/stb"
    for f in stb_image.h stb_image_write.h; do
        curl -fsSL -o "$TP/stb/$f" "https://raw.githubusercontent.com/nothings/stb/$STB_COMMIT/$f"
    done
    echo "stb -> $TP/stb"
fi

if [ ! -d "$TP/xbrz" ]; then
    mkdir -p "$TP/xbrz"
    for f in xbrz.cpp xbrz.h config.h; do
        curl -fsSL -o "$TP/xbrz/$f" "https://raw.githubusercontent.com/hrydgard/ppsspp/$PPSSPP_TAG/ext/xbrz/$f"
    done
    # xbrz.h includes PPSSPP's platform header; this stand-in is all it needs.
    cat > "$TP/xbrz/ppsspp_config.h" <<'EOF'
#pragma once
#define PPSSPP_PLATFORM(x) 0
EOF
    echo "xbrz (PPSSPP $PPSSPP_TAG) -> $TP/xbrz"
fi

# melonDS patches: texture scaling hooks, texture filtering, a WSL (Mesa D3D12) hang fix
if [ -d "$TP/melonDS/.git" ]; then
    for p in "$ROOT"/patches/melonDS-*.patch; do
        [ -e "$p" ] || continue
        if git -C "$TP/melonDS" apply --check "$p" 2>/dev/null; then
            git -C "$TP/melonDS" apply "$p"
            echo "applied $(basename "$p")"
        else
            echo "$(basename "$p"): already applied (or does not apply)"
        fi
    done
fi
