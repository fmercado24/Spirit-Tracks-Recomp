"""Decode every function and report what the recompiler has to handle.

    python3 -m tools.recomp.stats [build/extract/eur] [build/st-config]
"""
from __future__ import annotations

import collections
import sys
from pathlib import Path

from .analysis import analyze, writes_pc
from .isa import AL
from .program import Program


def main() -> int:
    root = Path(__file__).resolve().parents[2]
    extract = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "build/extract/eur"
    config = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "build/st-config"
    prog = Program(extract, config)

    kinds = collections.Counter()
    pcw = collections.Counter()
    pcw_examples = {}
    undefined, falls, tables = [], [], 0
    ninsn = nfunc = 0
    for f in prog.all_functions():
        if f.dsprot:
            continue
        fc = analyze(f)
        nfunc += 1
        ninsn += len(fc.insns)
        tables += len(fc.tables)
        if fc.undefined:
            undefined.append((f, fc.undefined))
        if fc.falls_off:
            falls.append(f)
        for i in fc.insns.values():
            key = i.kind + ("." + i.op if i.op else "") + ("/T" if i.thumb else "")
            kinds[key] += 1
            if writes_pc(i) and i.addr not in fc.tables:
                if i.kind == "dp":
                    o = i.op2
                    desc = f"dp.{i.op}{'s' if i.s else ''} pc, " + \
                           (f"r{i.rn}, " if i.rn >= 0 else "") + \
                           (f"#imm" if o.kind == 'imm' else f"r{o.rm} sh{o.shift}#{o.amount}")
                elif i.kind == "mem":
                    desc = f"ldr pc, [r{i.rn}{', reg' if i.op2.kind == 'reg' else ''}]{'!' if i.wb else ''}"
                elif i.kind == "block":
                    desc = f"ldm r{i.rn}{'!' if i.wb else ''} {{..pc}}{'^' if i.user else ''}"
                else:
                    desc = f"bx r{i.rm}"
                desc += " (cond)" if i.cond != AL else ""
                desc += " /T" if i.thumb else ""
                pcw[desc] += 1
                pcw_examples.setdefault(desc, f"{f.name}@{i.addr:08x}")

    print(f"{nfunc} functions, {ninsn} instructions reached, {tables} switch tables")
    print("\ninstruction kinds:")
    for k, v in sorted(kinds.items(), key=lambda kv: -kv[1]):
        print(f"  {v:8d}  {k}")
    print("\nwrites to pc (not switch tables):")
    for k, v in pcw.most_common():
        print(f"  {v:8d}  {k:45s} e.g. {pcw_examples[k]}")
    print(f"\nfunctions with undefined instructions: {len(undefined)}")
    for f, addrs in undefined[:25]:
        print(f"  {f.module.name}:{f.name} {[hex(a) for a in addrs[:4]]}")
    print(f"\nfunctions that run past their end: {len(falls)}")
    for f in falls[:25]:
        print(f"  {f.module.name}:{f.name} @{f.addr:08x} size {f.size:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
