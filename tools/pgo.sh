#!/usr/bin/env bash
# Profile-guided optimization (PGO): builds the Linux version instrumented, plays the
# same scripted stretch of the game once with each renderer (software, OpenGL, high
# quality with upscaled textures) and leaves the profile in build/pgo/. The Linux
# build (build/cmake) is then rebuilt with it, and tools/build_windows.sh uses it too.
#
#   tools/pgo.sh [ROM] [SAVE]
#
# ROM: your copy of the game (default: Zelda-Spirit-Tracks.nds in the project folder).
# SAVE: a save at the very start of the game (default: build/run_link.sav); the
# scripted input (title, file select, the first scenes in Niko's house) expects it.
# The save is copied first: the one you give is never written.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ROM="$(realpath "${1:-$ROOT/Zelda-Spirit-Tracks.nds}")"
SAVE="$(realpath "${2:-$ROOT/build/run_link.sav}")"
BUILD="$ROOT/build/cmake"
PROFILE="$ROOT/build/pgo/spirit-tracks.profdata"

fail() { echo "error: $*" >&2; exit 1; }
[ -f "$ROM" ] || fail "no encuentro la ROM: $ROM"
[ -f "$SAVE" ] || fail "no encuentro la partida de prueba: $SAVE"
PROFDATA="$(command -v llvm-profdata || command -v llvm-profdata-21 || true)"
[ -n "$PROFDATA" ] || fail "falta llvm-profdata (sudo apt install llvm-21)"

echo "== 1/4 compilando la versión instrumentada"
cmake -S "$ROOT" -B "$BUILD" -DST_PGO_GENERATE=ON -DST_PGO_USE= > /dev/null
cmake --build "$BUILD"

echo "== 2/4 jugando con cada renderizador (unos 3 minutos)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
INPUT="3200:touch=128x96,3210:,4000:touch=128x96,4010:,4400:touch=128x58,4410:,4700:touch=128x91,4710:"
for f in $(seq 12000 150 15900); do INPUT="$INPUT,$f:a,$((f+6)):"; done
for f in $(seq 16200 60 22200); do INPUT="$INPUT,$f:touch=205x108,$((f+6)):"; done
INPUT="$INPUT,22400:stick=100x0,22460:,22500:stick=0x-40,22560:,22600:stick=-100x0,22640:"
INPUT="$INPUT,22700:stick=0x100+roll,22706:stick=0x100,22860:,22900:stick=100x0,23000:"
for r in 0 1 2; do
    d="$WORK/r$r"
    mkdir -p "$d"
    cp "$BUILD/spirit-tracks" "$d/"   # its own folder: its own spirit-tracks.ini
    cp "$SAVE" "$d/run.sav"
    printf 'renderer=%s\nscale=%s\nvsync=0\ntexture_scale=%s\n' \
        $r $([ $r = 0 ] && echo 1 || echo 2) $([ $r = 2 ] && echo 4 || echo 1) > "$d/spirit-tracks.ini"
    (cd "$d" && LLVM_PROFILE_FILE="$WORK/r$r-%p.profraw" ST_SAVE="$d/run.sav" ST_FAST=1 \
        ST_SHOT_DIR="$d" ST_SHOT_EVERY=1000000 ST_MAX_FRAMES=23100 ST_INPUT="$INPUT" \
        timeout -s KILL 1500 ./spirit-tracks "$ROM" > "$d/log.txt" 2>&1) &
done
wait
ls "$WORK"/*.profraw > /dev/null 2>&1 || fail "no se ha generado ningún perfil"

echo "== 3/4 juntando los perfiles"
mkdir -p "$(dirname "$PROFILE")"
"$PROFDATA" merge -o "$PROFILE" "$WORK"/*.profraw

echo "== 4/4 recompilando con el perfil"
cmake -S "$ROOT" -B "$BUILD" -DST_PGO_GENERATE=OFF -DST_PGO_USE="$PROFILE" > /dev/null
cmake --build "$BUILD"
echo
echo "Listo: $PROFILE (tools/build_windows.sh también lo usa)"
