#!/usr/bin/env bash
# The Linux release build is compiled against Ubuntu 22.04's C library (glibc 2.35), so
# it runs on that and on every newer Linux (a build against the system's own glibc runs
# only on systems as new as the one that built it). This unpacks the packages it needs
# (the C and C++ libraries' headers and objects, and the headers of what SDL3 loads at
# run time: OpenGL, EGL, X11, Wayland, PipeWire, PulseAudio, ALSA, D-Bus, udev) into
# build/sysroot-jammy/. Nothing is installed on the system and nothing downloaded runs:
# the files are only compiled and linked against.
#
# Ubuntu 22.04's release pocket has not changed since its release (21 April 2022), so its
# package lists are pinned here by SHA-256 (taken from its InRelease, signed by Ubuntu's
# archive key); every package is checked against those lists.
#
# Needs curl, xz and dpkg-deb (Ubuntu, Debian or WSL).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/build/sysroot-jammy"
CACHE="$ROOT/build/.sysroot-debs"
MIRROR="${UBUNTU_MIRROR:-http://archive.ubuntu.com/ubuntu}"

if [ -f "$DEST/.complete" ]; then
    echo "sysroot ya está en $DEST"
    exit 0
fi
for t in curl xz dpkg-deb; do
    command -v "$t" >/dev/null || { echo "error: falta $t" >&2; exit 1; }
done
rm -rf "$DEST"
mkdir -p "$DEST" "$CACHE"

python3 -I - "$MIRROR" "$CACHE" "$DEST" <<'PY'
import hashlib, lzma, os, subprocess, sys, urllib.request

mirror, cache, dest = sys.argv[1:4]
LISTS = {   # dists/jammy/<component>/binary-amd64/Packages.xz: size, SHA-256
    "main": (1394768, "37cb57f1554cbfa71c5a29ee9ffee18a9a8c1782bb0568e0874b7ff4ce8f9c11"),
    "universe": (14090084, "d29cb24c93fec5f43255706bce7eb46d4779952039d8c68ac1bb14a6f3655ce2"),
}
PACKAGES = """
    libc6 libc6-dev linux-libc-dev libcrypt1 libcrypt-dev
    libgcc-s1 libgcc-12-dev libstdc++6 libstdc++-12-dev
    libx11-6 libx11-dev libx11-xcb1 libx11-xcb-dev x11proto-dev libxcb1 libxcb1-dev
    libxau6 libxau-dev libxdmcp6 libxdmcp-dev libxext6 libxext-dev libxrandr2 libxrandr-dev
    libxrender1 libxrender-dev libxcursor1 libxcursor-dev libxfixes3 libxfixes-dev
    libxi6 libxi-dev libxss1 libxss-dev libxtst6 libxtst-dev
    libwayland-client0 libwayland-cursor0 libwayland-egl1 libwayland-server0 libwayland-dev
    libxkbcommon0 libxkbcommon-dev libdecor-0-0 libdecor-0-dev
    libasound2 libasound2-dev libpulse0 libpulse-dev libpipewire-0.3-0 libpipewire-0.3-dev
    libspa-0.2-dev libudev1 libudev-dev libdbus-1-3 libdbus-1-dev libffi8 libffi-dev
    libglvnd0 libgl1 libgl-dev libglx0 libglx-dev libegl1 libegl-dev mesa-common-dev
""".split()


def get(url, path):
    if not os.path.exists(path):
        tmp = path + ".part"
        with urllib.request.urlopen(url) as r, open(tmp, "wb") as f:
            while chunk := r.read(1 << 20):
                f.write(chunk)
        os.replace(tmp, path)
    return path


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


index = {}
for comp, (size, digest) in LISTS.items():
    path = get(f"{mirror}/dists/jammy/{comp}/binary-amd64/Packages.xz", os.path.join(cache, f"Packages-{comp}.xz"))
    if os.path.getsize(path) != size or sha256(path) != digest:
        os.remove(path)
        sys.exit(f"error: la lista de paquetes {comp} no es la de Ubuntu 22.04")
    for block in lzma.open(path, "rt", encoding="utf-8").read().split("\n\n"):
        fields = dict(line.split(": ", 1) for line in block.splitlines() if ": " in line and not line.startswith(" "))
        if "Package" in fields:
            index.setdefault(fields["Package"], fields)

for name in PACKAGES:
    p = index.get(name)
    if not p:
        sys.exit(f"error: {name} no está en Ubuntu 22.04")
    deb = get(f"{mirror}/{p['Filename']}", os.path.join(cache, os.path.basename(p["Filename"])))
    if sha256(deb) != p["SHA256"]:
        os.remove(deb)
        sys.exit(f"error: {os.path.basename(deb)} no coincide con la lista de Ubuntu")
    subprocess.run(["dpkg-deb", "-x", deb, dest], check=True)
    print(f"  {name} {p['Version']}")

# Links that point to /lib/... would lead out of the sysroot, to the host's files: make
# them relative. The linker scripts (libc.so, libm.so) keep their absolute paths: the
# linker looks for those inside the sysroot.
for top, dirs, files in os.walk(dest):
    for n in dirs + files:
        link = os.path.join(top, n)
        if os.path.islink(link) and os.readlink(link).startswith("/"):
            target = os.path.join(dest, os.readlink(link).lstrip("/"))
            os.remove(link)
            os.symlink(os.path.relpath(target, top), link)
PY

touch "$DEST/.complete"
echo "sysroot de Ubuntu 22.04 (glibc 2.35) -> $DEST"
