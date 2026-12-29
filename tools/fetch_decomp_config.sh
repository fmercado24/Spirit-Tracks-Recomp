#!/usr/bin/env bash
# Fetch the function / relocation map of Spirit Tracks (EUR) from the zeldaret/st
# decompilation project (CC0-1.0) into build/st-config/.
#
# Only the text config is downloaded (symbols.txt, relocs.txt, delinks.txt per
# module): function addresses, sizes, ARM/Thumb mode, names and cross-module
# references. No game code. Pinned to a commit so builds are reproducible;
# pass another commit as $1 to update.
set -euo pipefail

COMMIT="${1:-aba915a2bc5df0a38c293f67455c689fb2674cfb}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/build/st-config"
TMP="$ROOT/build/.st-fetch"

rm -rf "$TMP"
mkdir -p "$TMP"
git -C "$TMP" init -q
git -C "$TMP" remote add origin https://github.com/zeldaret/st
git -C "$TMP" sparse-checkout set config/eur
git -C "$TMP" fetch -q --depth 1 --filter=blob:none origin "$COMMIT"
git -C "$TMP" checkout -q FETCH_HEAD

rm -rf "$DEST"
mkdir -p "$DEST"
cp -r "$TMP/config/eur/." "$DEST/"
echo "$COMMIT" > "$DEST/COMMIT"
rm -rf "$TMP"
echo "decomp config @ ${COMMIT:0:12} -> $DEST ($(find "$DEST" -name symbols.txt | wc -l) modules)"
