"""Loads the extracted ROM (tools/ndsrom.py) plus the decomp's symbol/relocation
map (tools/fetch_decomp_config.sh) into modules and functions."""
from __future__ import annotations

import json
import re
import struct
from bisect import bisect_right
from dataclasses import dataclass, field
from pathlib import Path

_SYM = re.compile(r"^(\S+) kind:(function|label)\(([^)]*(?:\([^)]*\))?[^)]*)\) addr:0x([0-9a-fA-F]+)")
_REL = re.compile(r"from:0x([0-9a-f]+) kind:(\S+) to:0x([0-9a-f]+)(?: add:(-?0x[0-9a-f]+|-?\d+))? module:(\S+)")


@dataclass(slots=True)
class Reloc:
    src: int
    kind: str          # arm_call, thumb_call, arm_call_thumb, thumb_call_arm, arm_branch, load
    dst: int
    modules: tuple     # () = unknown, ('main',), ('ov000',), or several overlay names


@dataclass(slots=True)
class Function:
    name: str
    addr: int
    size: int
    thumb: bool
    module: "Module"
    dsprot: bool = False

    @property
    def end(self) -> int:
        return self.addr + self.size

    @property
    def cname(self) -> str:
        return self.module.cname(self.addr)


@dataclass
class Module:
    name: str                 # main / itcm / dtcm / ov000 ...
    kind: str                 # main / itcm / dtcm / overlay
    ov_id: int | None
    base: int
    data: bytes
    funcs: list[Function] = field(default_factory=list)
    labels: dict[int, str] = field(default_factory=dict)
    relocs: dict[int, Reloc] = field(default_factory=dict)
    _starts: list[int] = field(default_factory=list)
    prefix: str = "f_"        # f_<version>_: each version's code has its own names

    def cname(self, addr: int) -> str:
        return f"{self.prefix}{self.name}_{addr:08x}"

    @property
    def end(self) -> int:
        return self.base + len(self.data)

    def contains(self, addr: int) -> bool:
        return self.base <= addr < self.end

    def u16(self, addr: int) -> int:
        return struct.unpack_from("<H", self.data, addr - self.base)[0]

    def u32(self, addr: int) -> int:
        return struct.unpack_from("<I", self.data, addr - self.base)[0]

    def func_at(self, addr: int) -> Function | None:
        """Function whose range contains addr."""
        k = bisect_right(self._starts, addr) - 1
        if k >= 0 and self.funcs[k].addr <= addr < self.funcs[k].end:
            return self.funcs[k]
        return None

    def func_starting(self, addr: int) -> Function | None:
        f = self.func_at(addr)
        return f if f and f.addr == addr else None


def _parse_modules_field(s: str) -> tuple:
    if s.startswith("overlays("):
        return tuple(f"ov{int(x):03d}" for x in s[9:-1].split(","))
    if s.startswith("overlay("):
        return (f"ov{int(s[8:-1]):03d}",)
    if s in ("main", "itcm", "dtcm"):
        return (s,)
    return ()


class Program:
    def __init__(self, extract: Path, config: Path, prefix: str = "f_"):
        self.prefix = prefix
        meta = json.loads((extract / "rom.json").read_text())
        self.meta = meta
        self.modules: dict[str, Module] = {}
        cfg = config / "arm9"

        main = Module("main", "main", None, 0x02000000, (extract / "arm9_dec.bin").read_bytes())
        self._load(main, cfg)
        for al in meta["arm9"]["autoloads"]:
            kind = al["kind"]
            path = extract / "autoload" / f"{kind}_{al['ram_address']:08X}.bin"
            m = Module(kind, kind, None, al["ram_address"], path.read_bytes())
            self._load(m, cfg / kind)
        for ov in meta["overlays"]:
            name = f"ov{ov['id']:03d}"
            m = Module(name, "overlay", ov["id"], ov["ram_address"],
                       (extract / "overlays" / f"{name}.bin").read_bytes())
            self._load(m, cfg / "overlays" / name)

    def _load(self, m: Module, cfg: Path) -> None:
        self.modules[m.name] = m
        m.prefix = self.prefix
        seen = set()
        for line in (cfg / "symbols.txt").read_text().splitlines():
            r = _SYM.match(line)
            if not r:
                continue
            name, kind, attrs, addr = r.group(1), r.group(2), r.group(3), int(r.group(4), 16)
            if kind == "label":
                m.labels[addr] = name
                continue
            if addr in seen:
                continue
            seen.add(addr)
            size = int(re.search(r"size=0x([0-9a-f]+)", attrs).group(1), 16)
            m.funcs.append(Function(name, addr, size, attrs.startswith("thumb"), m, "dsprot" in attrs))
        m.funcs.sort(key=lambda f: f.addr)
        m._starts = [f.addr for f in m.funcs]
        for line in (cfg / "relocs.txt").read_text().splitlines():
            r = _REL.match(line)
            if r:
                src = int(r.group(1), 16)
                m.relocs[src] = Reloc(src, r.group(2), int(r.group(3), 16), _parse_modules_field(r.group(5)))

    def all_functions(self):
        for m in self.modules.values():
            yield from m.funcs
