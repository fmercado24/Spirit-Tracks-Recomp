#!/usr/bin/env bash
# NVIDIA Streamline SDK (MIT licence, https://github.com/NVIDIA-RTX/Streamline) for the
# Windows build: the headers it is compiled against, and NVIDIA's signed production DLLs
# for DLSS Frame Generation and Reflex, which go next to the .exe (tools/build_windows.sh).
# Downloaded from NVIDIA's GitHub release and checked against a known SHA-256; only what
# the build uses is extracted, into third_party/streamline/.
#
# The DLLs are NVIDIA's own binaries, loaded by the game only after checking NVIDIA's
# signature on them (runtime/win/slbridge.cpp).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VER=2.14.16
URL="https://github.com/NVIDIA-RTX/Streamline/releases/download/v$VER/streamline-sdk-v$VER.zip"
SHA256=32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b
DL="$ROOT/third_party/streamline-dl"
ZIP="$DL/streamline-sdk-v$VER.zip"
OUT="$ROOT/third_party/streamline"

if [ -f "$OUT/include/sl.h" ] && [ -f "$OUT/bin/x64/sl.interposer.dll" ]; then
    echo "Streamline $VER ya está en $OUT"
    exit 0
fi
mkdir -p "$DL"
if [ ! -f "$ZIP" ]; then
    echo "Descargando Streamline $VER (unos 270 MB)..."
    curl -fL --retry 3 -o "$ZIP.part" "$URL"
    mv "$ZIP.part" "$ZIP"
fi
echo "$SHA256  $ZIP" | sha256sum -c - >/dev/null || {
    echo "error: $ZIP no es el archivo esperado (SHA-256 distinto): bórralo y vuelve a intentarlo" >&2
    exit 1
}

# unzip may not be installed: Python's zipfile, run isolated (-I)
python3 -I - "$ZIP" "$OUT" <<'PY'
import os, sys, zipfile
zip_path, out = sys.argv[1], sys.argv[2]
dlls = {"sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll",
        "nvngx_dlssg.dll", "NvLowLatencyVk.dll", "nvngx_dlss.license.txt", "reflex.license.txt"}
top = {"license.txt", "README.md", "changelog.txt", "3rd-party-licenses.md"}
n = 0
with zipfile.ZipFile(zip_path) as z:
    for name in z.namelist():
        if name.endswith("/") or ".." in name.split("/"):
            continue
        parts = name.split("/")
        keep = (parts[0] == "include" and len(parts) == 2) or \
               (parts[0] == "docs" and len(parts) == 2 and name.endswith(".md")) or \
               (len(parts) == 1 and name in top) or \
               (name.startswith("bin/x64/") and len(parts) == 3 and parts[2] in dlls)
        if not keep:
            continue
        dest = os.path.join(out, *parts)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with z.open(name) as src, open(dest, "wb") as dst:
            dst.write(src.read())
        n += 1
print(f"{n} archivos en {out}")
PY
