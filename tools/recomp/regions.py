"""The versions of the game the port knows, and the function map of each one.

The recompiler needs, for each version, where every function starts and ends (ARM or
Thumb) and which module each call goes to: symbols.txt and relocs.txt, in the format
tools/fetch_decomp_config.sh downloads for the European version (build/st-config). The
other versions' maps are made here from the European one: every European function is
looked for in the same module of the other version, leaving out of the comparison what
depends on where things are (branch targets and pointers). The ones found give each
function's new address; the few that changed take the room left between their
neighbours. Then every call and every pointer of the map is checked against the other
version's code, and what does not match is left out (the recompiled code then finds
those calls' targets at run time).

    python3 -m tools.recomp.regions build/extract/usa      map -> build/config/usa

The map also translates any European address into the other version's (AddrMap), for
the hooks (hooks.py) and the addresses the runtime uses (RT_GAME_ADDRS, runtime/recomp.h).
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from bisect import bisect_right
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


@dataclass(frozen=True)
class Version:
    id: str          # eur, usa: the folders (build/extract/<id>, gen/<id>) and the C names
    gamecode: str
    name: str        # as the program shows it (Spanish)
    sha1: str        # of the whole .nds
    crc32: str
    header_crc: int  # the header's own CRC-16 (0x15E), how the program recognises the ROM
    languages: int   # its languages, as bits of the DS's language setting (1 English, 2
                     # French, 3 German, 4 Italian, 5 Spanish)


# The first one is the reference: its map comes from the decompilation.
VERSIONS = (
    Version("eur", "BKIP", "Europa", "9e99cc803a14ce038eb908db585431f8254f09ee", "84aa2400", 0xB6A3, 0b111110),
    Version("usa", "BKIE", "Estados Unidos", "1f0921b5e99db9d92d24710f1b004e4f3c997b73", "38392357", 0xE25B, 0b100110),
)
REFERENCE = VERSIONS[0]


def identify(extract: Path) -> Version:
    rom = json.loads((extract / "rom.json").read_text())["rom"]
    for v in VERSIONS:
        if v.sha1 == rom["sha1"]:
            return v
    raise SystemExit(f"{extract}: a version of the game this port does not know "
                     f"({rom['gamecode']} rev {rom['version']}, sha1 {rom['sha1']})")


def config_dir(v: Version) -> Path:
    return ROOT / "build/st-config" if v is REFERENCE else ROOT / "build/config" / v.id


# ---------------------------------------------------------------- the ROM's modules

@dataclass
class Mod:
    name: str
    base: int
    data: bytes
    bss: int

    @property
    def end(self) -> int:
        return self.base + len(self.data)

    def u32(self, a: int) -> int:
        return struct.unpack_from("<I", self.data, a - self.base)[0]

    def u16(self, a: int) -> int:
        return struct.unpack_from("<H", self.data, a - self.base)[0]

    def has(self, a: int, n: int = 4) -> bool:
        return self.base <= a and a + n <= self.end


def load_modules(extract: Path) -> dict[str, Mod]:
    meta = json.loads((extract / "rom.json").read_text())
    a9 = meta["arm9"]
    dec = (extract / "arm9_dec.bin").read_bytes()
    main_end = a9["autoload_start"] - a9["ram_address"]
    mods = {"main": Mod("main", a9["ram_address"], dec[:main_end], a9["bss_end"] - a9["bss_start"])}
    for al in a9["autoloads"]:
        blob = (extract / "autoload" / f"{al['kind']}_{al['ram_address']:08X}.bin").read_bytes()
        mods[al["kind"]] = Mod(al["kind"], al["ram_address"], blob, al["bss_size"])
    for ov in meta["overlays"]:
        name = f"ov{ov['id']:03d}"
        mods[name] = Mod(name, ov["ram_address"], (extract / "overlays" / f"{name}.bin").read_bytes(),
                         ov["bss_size"])
    return mods


def module_cfg(cfg: Path, name: str) -> Path:
    if name == "main":
        return cfg / "arm9"
    if name in ("itcm", "dtcm"):
        return cfg / "arm9" / name
    return cfg / "arm9" / "overlays" / name


# ---------------------------------------------------------------- comparing code

def addr_like(w: int) -> bool:
    return 0x01FF8000 <= w < 0x02400000 or 0x027E0000 <= w < 0x027E4000


def normalize(data: bytes, thumb: bool) -> bytes:
    """The code with its pointers (address-like words) and branch offsets zeroed."""
    b = bytearray(data)
    n = len(b) & ~3
    for i in range(0, n, 4):
        if addr_like(struct.unpack_from("<I", b, i)[0]):
            struct.pack_into("<I", b, i, 0)
    if not thumb:
        for i in range(0, n, 4):
            w = struct.unpack_from("<I", b, i)[0]
            if (w >> 25) & 7 == 5:   # B, BL, BLX <imm> (whose bit 24 is part of the offset)
                struct.pack_into("<I", b, i, w & (0xFE000000 if w >> 28 == 0xF else 0xFF000000))
    else:
        i = 0
        while i + 4 <= len(b):
            h1, h2 = struct.unpack_from("<HH", b, i)
            if h1 >> 11 == 0x1E and h2 >> 11 in (0x1F, 0x1D):   # BL / BLX pair
                struct.pack_into("<HH", b, i, 0xF000, h2 & 0xF800)
                i += 4
            else:
                i += 2
    return bytes(b)


def branch_target(m: Mod, a: int, kind: str) -> int | None:
    """Where the call / branch at a goes (bit 0 clear), or None if there is none there."""
    if not m.has(a):
        return None
    if kind.startswith("thumb"):
        h1, h2 = m.u16(a), m.u16(a + 2)
        if h1 >> 11 != 0x1E or h2 >> 11 not in (0x1F, 0x1D):
            return None
        off = ((h1 & 0x7FF) << 12) | ((h2 & 0x7FF) << 1)
        if off & 0x400000:
            off -= 0x800000
        t = a + 4 + off
        return t & ~3 if h2 >> 11 == 0x1D else t
    w = m.u32(a)
    if (w >> 25) & 7 != 5:
        return None
    off = (w & 0xFFFFFF) << 2
    if off & 0x2000000:
        off -= 0x4000000
    t = a + 8 + off
    if w >> 28 == 0xF:
        t += ((w >> 24) & 1) << 1
    return t


# ---------------------------------------------------------------- the reference's map

_SYM = re.compile(r"^(\S+) kind:(function|label)\(([^)]*(?:\([^)]*\))?[^)]*)\) addr:0x([0-9a-fA-F]+)")
_REL = re.compile(r"^from:0x([0-9a-f]+) kind:(\S+) to:0x([0-9a-f]+)(?: add:(-?0x[0-9a-f]+|-?\d+))? module:(\S+)")


@dataclass
class Func:
    name: str
    attrs: str
    addr: int
    size: int
    thumb: bool
    new: int = -1        # its address in the other version
    new_size: int = -1
    found: bool = False  # the same code (else placed between its neighbours)


def read_funcs(cfg: Path) -> tuple[list[Func], list[tuple[str, str, int]]]:
    funcs, labels, seen = [], [], set()
    for line in (cfg / "symbols.txt").read_text().splitlines():
        r = _SYM.match(line)
        if not r:
            continue
        name, kind, attrs, addr = r.group(1), r.group(2), r.group(3), int(r.group(4), 16)
        if kind == "label":
            labels.append((name, attrs, addr))
            continue
        if addr in seen:
            continue
        seen.add(addr)
        size = int(re.search(r"size=0x([0-9a-f]+)", attrs).group(1), 16)
        funcs.append(Func(name, attrs, addr, size, attrs.startswith("thumb")))
    funcs.sort(key=lambda f: f.addr)
    return funcs, labels


# ---------------------------------------------------------------- matching

SECURE_END = 0x02000800   # main's first 2 KiB: the secure area, laid out differently per version
WINDOW = 0x4000           # how far from where it is expected a function is looked for
MIN_SEARCH = 12           # smaller ones are only taken where expected


def match_module(ref: Mod, oth: Mod, funcs: list[Func]) -> None:
    onorm = {False: normalize(oth.data, False), True: normalize(oth.data, True)}

    def find(pat: bytes, thumb: bool, exp: int, lo: int, hi: int) -> int:
        """The place of pat in the other module nearest exp, between lo and hi (addresses)."""
        hay = onorm[thumb]
        best, start = -1, max(0, lo - oth.base)
        stop = min(len(hay), hi - oth.base)
        step = 2 if thumb else 4
        while True:
            j = hay.find(pat, start, stop)
            if j < 0:
                break
            if j % step == 0 and (best < 0 or abs(oth.base + j - exp) < abs(oth.base + best - exp)):
                best = j
            start = j + 1
        return -1 if best < 0 else oth.base + best

    delta = oth.base - ref.base
    for f in funcs:
        off = f.addr - ref.base
        code = ref.data[off:off + f.size]
        if len(code) < f.size or f.size < 2:
            continue
        pat = normalize(code, f.thumb)
        if ref.name == "main" and f.addr < SECURE_END:
            # each version has its own order here: anywhere in the area, only once
            hay = onorm[f.thumb][:SECURE_END - oth.base]
            j = hay.find(pat)
            if j >= 0 and hay.find(pat, j + 1) < 0 and j % (2 if f.thumb else 4) == 0:
                f.new, f.new_size, f.found = oth.base + j, f.size, True
            continue
        exp = f.addr + delta
        if onorm[f.thumb][exp - oth.base:exp - oth.base + f.size] == pat:
            f.new, f.new_size, f.found = exp, f.size, True
            continue
        if f.size < MIN_SEARCH:
            continue
        j = find(pat, f.thumb, exp, exp - WINDOW, exp + WINDOW)
        if j >= 0:
            f.new, f.new_size, f.found = j, f.size, True
            delta = j - f.addr


def place_the_rest(ref: Mod, oth: Mod, funcs: list[Func], log: list[str]) -> None:
    """Functions not found: between the found ones around them, the biggest taking the
    difference in room."""
    body = [f for f in funcs if not (ref.name == "main" and f.addr < SECURE_END)]
    for f in funcs:
        if ref.name == "main" and f.addr < SECURE_END and not f.found:
            log.append(f"{ref.name} {f.name} {f.addr:#010x}: not found in the secure area")
    i = 0
    while i < len(body):
        if body[i].found:
            i += 1
            continue
        j = i
        while j < len(body) and not body[j].found:
            j += 1
        run = body[i:j]
        prev = body[i - 1] if i > 0 else None
        nxt = body[j] if j < len(body) else None
        ref_lo = prev.addr + prev.size if prev else ref.base
        oth_lo = prev.new + prev.new_size if prev else oth.base
        if nxt:
            diff = (nxt.new - oth_lo) - (nxt.addr - ref_lo)
        else:
            diff = 0
        big = max(run, key=lambda f: f.size)
        shift = 0
        for f in run:
            f.new = oth_lo + (f.addr - ref_lo) + shift
            f.new_size = f.size + (diff if f is big else 0)
            if f is big:
                shift = diff
        if big.new_size <= 0:
            raise SystemExit(f"{ref.name}: no room for {big.name} ({big.addr:#010x})")
        if len(run) > 1 or diff:
            names = ", ".join(f"{f.name} {f.addr:#x}->{f.new:#x}" for f in run)
            log.append(f"{ref.name}: changed: {names}" + (f" ({diff:+#x} bytes)" if diff else ""))
        i = j


# ---------------------------------------------------------------- the address map

class AddrMap:
    """European address -> the other version's, module by module: inside a function, by
    that function; elsewhere (data, .bss), by the nearest pointer below it that the two
    versions' code agree on (else the nearest function below, else the module's end)."""

    def __init__(self, modules: dict):
        # name -> {"base", "end", "bss": [ref, other], "funcs": [[ref, size, other, size]...],
        #          "data": [[ref, other], ...]}
        self.m = modules
        self._starts = {n: [f[0] for f in d["funcs"]] for n, d in modules.items()}
        self._data = {n: [p[0] for p in d.get("data", [])] for n, d in modules.items()}

    @classmethod
    def identity(cls) -> "AddrMap":
        return cls({})

    @classmethod
    def load(cls, path: Path) -> "AddrMap":
        return cls(json.loads(path.read_text())["modules"])

    def in_function(self, module: str, a: int) -> int | None:
        d = self.m[module]
        fs = d["funcs"]
        k = bisect_right(self._starts[module], a) - 1
        if k >= 0 and a < fs[k][0] + fs[k][1]:
            fa, fsz, na, nsz = fs[k]
            return na + (a - fa) if a - fa < nsz else na + nsz - (fa + fsz - a)
        return None

    def xlate(self, module: str, a: int) -> int:
        if not self.m:
            return a
        t = self.in_function(module, a)
        if t is not None:
            return t
        d = self.m[module]
        data, keys = d.get("data", []), self._data[module]
        k = bisect_right(keys, a) - 1
        fs = d["funcs"]
        kf = bisect_right(self._starts[module], a) - 1
        if k >= 0 and (kf < 0 or data[k][0] >= fs[kf][0]):
            return a + data[k][1] - data[k][0]
        code_end = fs[-1][0] + fs[-1][1] if fs else d["base"][0]
        if kf >= 0 and a < code_end:
            fa, fsz, na, nsz = fs[kf]
            return a + (na + nsz) - (fa + fsz)
        if kf < 0:
            return a + d["base"][1] - d["base"][0]
        if data:
            return a + data[-1][1] - data[-1][0]
        return a + d["end"][1] - d["end"][0]

    def module_of(self, a: int, candidates: list[str]) -> str | None:
        for n in candidates:
            d = self.m.get(n)
            if d and d["base"][0] <= a < d["end"][0] + d["bss"][0]:
                return n
        return None


# ---------------------------------------------------------------- making a version's map

def _read_relocs(cfg: Path):
    """(line, src, kind, dst, add, module field); dst None for link-time constants"""
    for line in (cfg / "relocs.txt").read_text().splitlines():
        r = _REL.match(line)
        if r:
            yield (line, int(r.group(1), 16), r.group(2), int(r.group(3), 16),
                   int(r.group(4), 0) if r.group(4) else 0, r.group(5))
        elif (c := re.match(r"^from:0x([0-9a-f]+) (kind:link_time_const\S*.*)$", line)):
            yield (line, int(c.group(1), 16), c.group(2), None, 0, "")


def derive(extract: Path, out: Path, ref_extract: Path, ref_cfg: Path) -> dict:
    R, O = load_modules(ref_extract), load_modules(extract)
    if set(R) != set(O):
        raise SystemExit(f"{extract}: other modules than the European version "
                         f"({sorted(set(R) ^ set(O))})")
    log: list[str] = []
    maps: dict = {}
    per_mod: dict[str, tuple[list[Func], list]] = {}
    found_at: dict[str, list[tuple[int, int]]] = {}
    stats = {"functions": 0, "found": 0}
    for name in R:
        funcs, labels = read_funcs(module_cfg(ref_cfg, name))
        match_module(R[name], O[name], funcs)
        place_the_rest(R[name], O[name], funcs, log)
        per_mod[name] = (funcs, labels)
        found_at[name] = [(f.addr, f.addr + f.size) for f in funcs if f.found]
        stats["functions"] += len(funcs)
        stats["found"] += sum(f.found for f in funcs)
        maps[name] = {
            "base": [R[name].base, O[name].base],
            "end": [R[name].end, O[name].end],
            "bss": [R[name].bss, O[name].bss],
            "funcs": [[f.addr, f.size, f.new, f.new_size] for f in sorted(funcs, key=lambda f: f.addr)],
        }
    amap = AddrMap(maps)

    # where the data went: the pointers in the functions found, read in the other version
    votes: dict[str, dict[int, dict[int, int]]] = {n: {} for n in R}
    for name in R:
        starts = [a for a, _ in found_at[name]]
        for line, src, kind, dst, add, modfield in _read_relocs(module_cfg(ref_cfg, name)):
            if kind != "load" or dst is None:
                continue
            k = bisect_right(starts, src) - 1
            if k < 0 or src >= found_at[name][k][1]:
                continue
            tmods = _modules_of(modfield) or [amap.module_of(dst, list(R)) or name]
            if amap.in_function(tmods[0], dst) is not None:
                continue
            nsrc = amap.xlate(name, src)
            if not O[name].has(nsrc):
                continue
            ndst = (O[name].u32(nsrc) - add) & 0xFFFFFFFF
            for t in tmods:
                v = votes[t].setdefault(dst, {})
                v[ndst] = v.get(ndst, 0) + 1
    for name in R:
        pts = []
        for dst, v in votes[name].items():
            best = max(v.items(), key=lambda kv: kv[1])[0]
            pts.append([dst, best])
        pts.sort()
        maps[name]["data"] = pts
    amap = AddrMap(maps)

    # the calls and pointers of the map, checked one by one against the other version
    checked = {"call": [0, 0], "load": [0, 0], "const": [0, 0]}
    rel_out: dict[str, list[str]] = {}
    for name in R:
        lines = []
        for line, src, kind, dst, add, modfield in _read_relocs(module_cfg(ref_cfg, name)):
            nsrc = amap.xlate(name, src)
            if dst is None:   # a link-time constant (__DTCM_LO...): where it is read
                checked["const"][0] += 1
                lines.append(f"from:{nsrc:#010x} {kind}")
                continue
            tmods = _modules_of(modfield)
            tmod = tmods[0] if tmods else amap.module_of(dst, list(R)) or name
            ndst = amap.xlate(tmod, dst)
            cls = "call" if "call" in kind or "branch" in kind else "load"
            if cls == "call":
                t = branch_target(O[name], nsrc, kind)
                ok = t is not None and t == ndst & ~1
            else:
                ok = O[name].has(nsrc) and O[name].u32(nsrc) == (ndst + add) & 0xFFFFFFFF
            checked[cls][0 if ok else 1] += 1
            if not ok:
                if checked[cls][1] <= 8:
                    log.append(f"{name}: left out: {line}  (-> {nsrc:#010x} {ndst:#010x})")
                continue
            addtxt = f" add:{add:#x}" if add else ""
            lines.append(f"from:{nsrc:#010x} kind:{kind} to:{ndst:#010x}{addtxt} module:{modfield}")
        rel_out[name] = lines

    # write it
    v = identify(extract)
    for name in R:
        d = module_cfg(out, name)
        d.mkdir(parents=True, exist_ok=True)
        funcs, labels = per_mod[name]
        sym = [f"# {v.name} ({v.gamecode}): made by tools/recomp/regions.py from the European map"]
        for f in funcs:
            attrs = re.sub(r"size=0x[0-9a-f]+", f"size={f.new_size:#x}", f.attrs)
            sym.append(f"{f.name} kind:function({attrs}) addr:{f.new:#010x}")
        for lname, attrs, a in labels:
            sym.append(f"{lname} kind:label({attrs}) addr:{amap.xlate(name, a):#010x}")
        (d / "symbols.txt").write_text("\n".join(sym) + "\n")
        (d / "relocs.txt").write_text("\n".join(rel_out[name]) + "\n")
    (out / "addrmap.json").write_text(json.dumps({"version": v.id, "reference": REFERENCE.id,
                                                  "modules": maps}))
    return {"log": log, "stats": stats, "checked": checked}


def _modules_of(field: str) -> list[str]:
    if field.startswith("overlays("):
        return [f"ov{int(x):03d}" for x in field[9:-1].split(",")]
    if field.startswith("overlay("):
        return [f"ov{int(field[8:-1]):03d}"]
    if field in ("main", "itcm", "dtcm"):
        return [field]
    return []


def addr_map(v: Version) -> AddrMap:
    if v is REFERENCE:
        return AddrMap.identity()
    return AddrMap.load(config_dir(v) / "addrmap.json")


def main() -> int:
    ap = argparse.ArgumentParser(description="Make the function map of another version of the game.")
    ap.add_argument("extract", type=Path, help="that version, extracted (tools/ndsrom.py extract)")
    ap.add_argument("--ref", type=Path, default=ROOT / "build/extract" / REFERENCE.id)
    ap.add_argument("--config", type=Path, default=ROOT / "build/st-config")
    ap.add_argument("--out", type=Path, help="default: build/config/<version>")
    args = ap.parse_args()
    v = identify(args.extract)
    if v is REFERENCE:
        print(f"{v.name}: its map is the decompilation's ({args.config})")
        return 0
    out = args.out or config_dir(v)
    res = derive(args.extract, out, args.ref, args.config)
    st, ck = res["stats"], res["checked"]
    for line in res["log"]:
        print("  " + line)
    print(f"{v.name} ({v.gamecode}): {st['found']} of {st['functions']} functions the same, "
          f"{st['functions'] - st['found']} placed between their neighbours")
    for k, (good, bad) in ck.items():
        print(f"  {k:5s} references: {good} checked" + (f", {bad} left out" if bad else ""))
    print(f"-> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
