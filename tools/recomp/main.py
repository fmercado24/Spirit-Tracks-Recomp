"""Generate C for every function of the game, for each version of it there is.

    python3 -m tools.recomp.main [--version eur ...] [--out gen]

Each version extracted in build/extract/<version> (tools/ndsrom.py extract; eur, usa:
tools/recomp/regions.py) becomes gen/<version>/: funcs.h (prototypes), <module>_<n>.c
(function bodies) and dispatch.c (address -> function tables for indirect calls, and the
version's RProgram: what the runtime needs to know of it). The functions are named
f_<version>_<module>_<addr>, so every version goes into the same program. The map of
the European version comes from the decompilation (build/st-config,
tools/fetch_decomp_config.sh); the others' is made from it first (build/config/<version>).
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import time
from dataclasses import replace
from pathlib import Path

from .analysis import analyze
from .cgen import FuncEmitter, Resolver
from .hooks import HOOKS, WRAPS
from .program import Function, Program
from .regions import REFERENCE, VERSIONS, AddrMap, Version, config_dir, derive, identify

# Functions whose original code cannot run as plain recompiled code: thread context
# switches and the IRQ-exit thread switch rewrite the CPU state wholesale.
HLE = {
    "OS_SaveContext": "hle_OS_SaveContext",
    "OS_LoadContext": "hle_OS_LoadContext",
    "OS_IrqHandler_ThreadSwitch": "hle_OS_IrqHandler_ThreadSwitch",
}
# DS Protect (anti-piracy, overlay 1): encrypted, self-modifying code. The six public
# entry points are replaced by what they do on a retail DS with a genuine card
# (documented in taxicat1/dsprot, dsprot.h): Detect<X>(cb) returns 0 and never calls
# cb; DetectNot<X>(cb) calls cb (may be NULL) and returns 1. The other DS Protect
# functions are only called by these six.
DSPROT_HLE = {
    "DSProt_DetectFlashcart": 0, "DSProt_DetectEmulator": 0, "DSProt_DetectDummy": 0,
    "DSProt_DetectNotFlashcart": 1, "DSProt_DetectNotEmulator": 1, "DSProt_DetectNotDummy": 1,
}
CHUNK = 150  # functions per generated .c file


ROOT = Path(__file__).resolve().parents[2]


def runtime_addrs() -> list[tuple[str, str, int]]:
    """RT_GAME_ADDRS (runtime/recomp.h): (field, module, European address)"""
    text = (ROOT / "runtime/recomp.h").read_text()
    block = text[text.index("#define RT_GAME_ADDRS(X)"):]
    block = block[:block.index("\n\n")]
    return [(n, m, int(a, 16)) for n, m, a in re.findall(r"X\((\w+),\s*(\w+),\s*0x([0-9a-fA-F]+)\)", block)]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", action="append", choices=[v.id for v in VERSIONS],
                    help="only this one (default: every one in build/extract)")
    ap.add_argument("--out", type=Path, default=ROOT / "gen")
    args = ap.parse_args()
    todo = [v for v in VERSIONS if (ROOT / "build/extract" / v.id / "rom.json").exists()
            and (not args.version or v.id in args.version)]
    if not todo:
        raise SystemExit("no version to do: extract your ROM first (tools/ndsrom.py extract ROM build/extract/eur)")
    ref_extract = ROOT / "build/extract" / REFERENCE.id
    for v in todo:
        extract = ROOT / "build/extract" / v.id
        if identify(extract) is not v:
            raise SystemExit(f"{extract} is not {v.name}")
        if v is REFERENCE:
            amap = AddrMap.identity()
        else:
            if not (ref_extract / "rom.json").exists():
                raise SystemExit(f"{v.name} is made from the European version: extract it too ({ref_extract})")
            res = derive(extract, config_dir(v), ref_extract, ROOT / "build/st-config")
            st, ck = res["stats"], res["checked"]
            print(f"{v.name}: map from the European one: {st['found']} of {st['functions']} functions the same, "
                  f"{ck['call'][0]} calls and {ck['load'][0]} pointers checked")
            amap = AddrMap.load(config_dir(v) / "addrmap.json")
        generate(v, extract, config_dir(v), args.out / v.id, amap)
    return 0


def generate(v: Version, extract: Path, config: Path, out: Path, amap: AddrMap) -> None:
    t0 = time.time()
    prog = Program(extract, config, f"f_{v.id}_")
    # the hooks and wrapped functions, at this version's addresses (the instruction each
    # hook names is checked where it is placed)
    hooks: dict[str, dict] = {}
    for hk in HOOKS:
        a, t = amap.xlate(hk.module, hk.addr), amap.xlate(hk.module, hk.bl_target)
        hooks.setdefault(hk.module, {})[a] = replace(hk, addr=a, bl_target=t)
    wraps = {(m, amap.xlate(m, a)): w for (m, a), w in WRAPS.items()}
    res = Resolver(prog, hooks)
    out.mkdir(parents=True, exist_ok=True)
    stale = set(out.glob("*.c"))

    def write(path: Path, text: str) -> None:
        """Write only when the content changed, so the build recompiles only what changed."""
        stale.discard(path)
        if not path.exists() or path.read_text() != text:
            path.write_text(text)

    bodies: dict[str, list[tuple[int, str]]] = {m: [] for m in prog.modules}
    entries: dict[str, set[tuple[int, bool]]] = {m: set() for m in prog.modules}
    protos: list[str] = []
    hle_used: set[str] = set()
    n_insn = 0

    def emit(f: Function, entry: int) -> None:
        nonlocal n_insn
        cname = f.module.cname(entry)
        entries[f.module.name].add((entry, f.thumb))
        protos.append(cname)
        if f.name in HLE and entry == f.addr:
            hle_used.add(HLE[f.name])
            bodies[f.module.name].append((entry, f"void {cname}(CPU *cpu) {{ {HLE[f.name]}(cpu); }}\n"))
            return
        if f.name in DSPROT_HLE and entry == f.addr:
            bodies[f.module.name].append(
                (entry, f"void {cname}(CPU *cpu) {{ rt_dsprot(cpu, {DSPROT_HLE[f.name]}); }}\n"))
            return
        if f.dsprot:
            bodies[f.module.name].append(
                (entry, f"void {cname}(CPU *cpu) {{ rt_interpret(cpu, 0x{entry | f.thumb:08x}u); }}\n"))
            return
        fc = analyze(f, entry)
        n_insn += len(fc.insns)
        if (wrap := wraps.get((f.module.name, entry))) is not None:
            protos.append(cname + "_orig")
            body = FuncEmitter(fc, res, cname + "_orig", entry).emit()
            body += f"void {cname}(CPU *cpu) {{ {wrap}(cpu, {cname}_orig); }}\n"
            bodies[f.module.name].append((entry, body))
            return
        bodies[f.module.name].append((entry, FuncEmitter(fc, res, cname, entry).emit()))

    for f in prog.all_functions():
        emit(f, f.addr)
    done: set[tuple[str, int]] = set()
    while res.alt_entries - done:
        for mod, addr in sorted(res.alt_entries - done):
            done.add((mod, addr))
            emit(prog.modules[mod].func_at(addr), addr)
    for (mod, addr), wrap in wraps.items():
        if not any(f"{wrap}(cpu, " in body for _, body in bodies[mod]):
            raise SystemExit(f"wrap not placed: {mod}:{addr:08x} ({wrap})")
    missing = [h for hs in hooks.values() for h in hs.values()
               if not any(f"/* hook: {h.why} */" in body for _, body in bodies[h.module])]
    if missing:
        raise SystemExit(f"hooks not placed: {', '.join(f'{h.module}:{h.addr:08x}' for h in missing)}")

    # funcs.h
    h = ["/* Generated by tools/recomp. Do not edit. */", "#pragma once", '#include "recomp.h"', ""]
    h += [f"void {p}(CPU *cpu);" for p in sorted(set(protos))]
    h += [f"void {p}(CPU *cpu);" for p in sorted(hle_used)]
    write(out / "funcs.h", "\n".join(h) + "\n")

    # function bodies, chunked
    nfiles = 0
    for mod, items in bodies.items():
        items.sort()
        for k in range(0, len(items), CHUNK):
            chunk = items[k:k + CHUNK]
            text = ['/* Generated by tools/recomp. Do not edit. */', '#include "funcs.h"', ""]
            text += [body for _, body in chunk]
            write(out / f"{mod}_{k // CHUNK:03d}.c", "\n".join(text))
            nfiles += 1

    # dispatch tables
    d = ['/* Generated by tools/recomp. Do not edit. */', '#include "funcs.h"', ""]
    mods = []
    for name, m in prog.modules.items():
        ents = sorted(entries[name])
        if ents:
            d.append(f"static const RFuncEntry funcs_{name}[] = {{")
            for a, t in ents:
                sig = [m.u32(a + 4 * k) if m.contains(a + 4 * k + 3) else 0 for k in range(4)]
                sigs = ", ".join(f"0x{w:08x}u" for w in sig)
                d.append(f"    {{0x{a | t:08x}u, {m.cname(a)}, {{{sigs}}}}},")
            d.append("};")
        arr = f"funcs_{name}" if ents else "0"
        ov = m.ov_id if m.ov_id is not None else -1
        mods.append(f'    {{"{name}", {ov}, 0x{m.base:08x}u, 0x{m.end:08x}u, {arr}, {len(ents)}}},')
    d.append("static const RModule modules[] = {")
    d += mods
    d.append("};")
    # the runtime's addresses (RT_GAME_ADDRS), at this version's
    addrs = [f"        0x{amap.xlate(mod, a):08x}u,   /* {name} */" for name, mod, a in runtime_addrs()]
    # what the runtime checks a ROM against: its header, the whole file and the code alone
    rom = json.loads((extract / "rom.json").read_text())["rom"]
    if "code_crc32" not in rom:
        raise SystemExit(f"{extract}/rom.json: extracted by an older tools/ndsrom.py, extract the ROM again")
    d.append(f"const RProgram rt_program_{v.id} = {{")
    d.append(f'    "{v.id}", "{v.gamecode}", "{v.name}", 0x{v.header_crc:04x}u, 0x{v.languages:02x}u,')
    d.append(f"    0x{v.crc32}u, 0x{rom['code_crc32']}u,")
    d.append(f"    modules, {len(mods)},")
    d.append("    {")
    d += addrs
    d.append("    },")
    d.append("};")
    write(out / "dispatch.c", "\n".join(d) + "\n")
    for old in stale:
        old.unlink()

    nfunc = sum(len(v) for v in entries.values())
    print(f"{v.name}: {nfunc} functions ({len(res.alt_entries)} extra entry points), {n_insn} instructions "
          f"-> {nfiles} files in {out} ({time.time() - t0:.1f}s)")
    if res.warnings:
        print(f"{len(res.warnings)} warnings, first ones:")
        for w in res.warnings[:20]:
            print("  " + w)
    return 0


if __name__ == "__main__":
    sys.exit(main())
