#!/usr/bin/env bash
# Fetch the melonDS source (GPL-3.0) used for the DS hardware: 2D/3D graphics,
# sound, ARM7, DMA, timers, cartridge. Pinned to a release tag; pass another as $1.
set -euo pipefail

TAG="${1:-1.1}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/third_party/melonDS"

rm -rf "$DEST"
mkdir -p "$ROOT/third_party"
git -c advice.detachedHead=false clone -q --depth 1 --branch "$TAG" https://github.com/melonDS-emu/melonDS "$DEST"
echo "melonDS $TAG ($(git -C "$DEST" rev-parse --short HEAD)) -> $DEST"
