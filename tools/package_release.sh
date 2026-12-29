#!/usr/bin/env bash
# The zip of a release, for GitHub's Releases page (and RecompLauncher, which picks the
# file by its name): dist/release/Spirit-Tracks-Recomp-<version>-Windows-x64.zip, with
# spirit-tracks.exe, LEEME.txt and LICENCIA.txt in one folder, and its SHA-256.
#
#   tools/package_release.sh v0.1.0
#
# Builds from the commit that carries that tag, with nothing changed, so the download
# matches the code on GitHub. Without NVIDIA's DLLs: they are NVIDIA's, under its own
# licence, and the game runs without them (LEEME.txt says where to get them).
# The version in runtime/win/spirit-tracks.rc has to be the tag's.
set -euo pipefail

VERSION="${1:?uso: tools/package_release.sh vX.Y.Z}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
fail() { echo "error: $*" >&2; exit 1; }

[[ "$VERSION" =~ ^v([0-9]+)\.([0-9]+)\.([0-9]+)$ ]] || fail "la versión tiene que ser vX.Y.Z"
NUM="${VERSION#v}"
[ -z "$(git -C "$ROOT" status --porcelain)" ] || fail "hay cambios sin commit: la release no saldría del código etiquetado"
[ "$(git -C "$ROOT" rev-parse HEAD)" = "$(git -C "$ROOT" rev-parse -q --verify "$VERSION^{commit}" || true)" ] ||
    fail "el commit actual no tiene la etiqueta $VERSION (git tag -a $VERSION -m ...)"
grep -q "\"FileVersion\", \"$NUM\"" "$ROOT/runtime/win/spirit-tracks.rc" ||
    fail "runtime/win/spirit-tracks.rc no dice la versión $NUM"

"$ROOT/tools/build_windows.sh"

OUT="$ROOT/dist/release"
NAME="Spirit-Tracks-Recomp-$VERSION-Windows-x64.zip"
mkdir -p "$OUT"
python3 - "$OUT/$NAME" "$ROOT/dist/windows/spirit-tracks.exe" "$ROOT/dist/windows/LEEME.txt" "$ROOT/dist/windows/LICENCIA.txt" <<'PY'
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1] + ".tmp", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for f in sys.argv[2:]:
        z.write(f, "Spirit-Tracks-Recomp/" + os.path.basename(f))
os.replace(sys.argv[1] + ".tmp", sys.argv[1])
PY
(cd "$OUT" && sha256sum "$NAME" > "$NAME.sha256")
echo
echo "Release $VERSION: $OUT/$NAME ($(du -h "$OUT/$NAME" | cut -f1))"
cat "$OUT/$NAME.sha256"
command -v wslpath >/dev/null && echo "En Windows: $(wslpath -w "$OUT")"
