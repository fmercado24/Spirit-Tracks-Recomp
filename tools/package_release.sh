#!/usr/bin/env bash
# The files of a release, for GitHub's Releases page (and RecompLauncher, which picks the
# file by its name and reads the recomplauncher.json at its top), in dist/release/:
#   Spirit-Tracks-Recomp-<version>-Windows-x64.zip     spirit-tracks.exe
#   Spirit-Tracks-Recomp-<version>-Linux-x64.tar.gz    spirit-tracks
# each in one folder with LEEME.txt, LICENCIA.txt and recomplauncher.json, and a .sha256
# for each.
#
#   tools/package_release.sh v0.2.0
#
# Builds from the commit that carries that tag, with nothing changed, so the downloads
# match the code on GitHub. Without NVIDIA's DLLs: they are NVIDIA's, under its own
# licence, and the game runs without them (LEEME.txt says where to get them).
# The version in runtime/version.h and runtime/win/spirit-tracks.rc has to be the tag's.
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
grep -q "^#define ST_VERSION \"$NUM\"$" "$ROOT/runtime/version.h" ||
    fail "runtime/version.h no dice la versión $NUM"
python3 -c 'import json, sys; json.load(open(sys.argv[1]))' "$ROOT/recomplauncher.json" ||
    fail "recomplauncher.json no es JSON válido"
# every version of the game the port knows, or the release would not run some ROMs
for v in $(cd "$ROOT" && python3 -c 'from tools.recomp.regions import VERSIONS; print(*(v.id for v in VERSIONS))'); do
    [ -f "$ROOT/gen/$v/dispatch.c" ] || fail "falta gen/$v: extrae esa ROM en build/extract/$v y ejecuta el recompilador (README.md)"
done

"$ROOT/tools/build_windows.sh"
"$ROOT/tools/build_linux.sh"

OUT="$ROOT/dist/release"
WIN="Spirit-Tracks-Recomp-$VERSION-Windows-x64.zip"
LIN="Spirit-Tracks-Recomp-$VERSION-Linux-x64.tar.gz"
mkdir -p "$OUT"
# Both with one folder on top, Spirit-Tracks-Recomp/, which the launcher unwraps. The
# tarball keeps the program executable, and says root owns the files, not this user.
python3 - "$OUT" "$WIN" "$LIN" "$ROOT" <<'PY'
import os, sys, tarfile, zipfile
out, win, lin, root = sys.argv[1:]
top = "Spirit-Tracks-Recomp/"
common = ["LEEME.txt", "LICENCIA.txt"]
def zip_files(dest, folder, names):
    with zipfile.ZipFile(dest + ".tmp", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for n in names:
            z.write(os.path.join(folder, n), top + n)
        z.write(os.path.join(root, "recomplauncher.json"), top + "recomplauncher.json")
    os.replace(dest + ".tmp", dest)
def tar_files(dest, folder, names):
    def owner(t):
        t.uid = t.gid = 0
        t.uname = t.gname = "root"
        return t
    with tarfile.open(dest + ".tmp", "w:gz", compresslevel=9) as t:
        for n in names:
            t.add(os.path.join(folder, n), top + n, filter=owner)
    os.replace(dest + ".tmp", dest)
zip_files(os.path.join(out, win), os.path.join(root, "dist/windows"), ["spirit-tracks.exe"] + common)
tar_files(os.path.join(out, lin), os.path.join(root, "dist/linux"),
          ["spirit-tracks", "recomplauncher.json"] + common)
PY
(cd "$OUT" && sha256sum "$WIN" > "$WIN.sha256" && sha256sum "$LIN" > "$LIN.sha256")
echo
echo "Release $VERSION, en $OUT:"
for f in "$WIN" "$LIN"; do echo "  $f ($(du -h "$OUT/$f" | cut -f1))"; done
cat "$OUT/$WIN.sha256" "$OUT/$LIN.sha256"
command -v wslpath >/dev/null && echo "En Windows: $(wslpath -w "$OUT")"
