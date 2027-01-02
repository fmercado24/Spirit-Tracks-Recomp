"""Disassemble functions by name or address (debugging aid).

    python3 -m tools.recomp.dis OS_LoadContext 0x02026a20 ...
"""
from __future__ import annotations

import sys
from pathlib import Path

from .analysis import analyze
from .isa import COND, DP_TEST, SHIFT, RRX, Insn
from .program import Program

REG = ["r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc"]


def op2s(i: Insn) -> str:
    o = i.op2
    if o.kind == "imm":
        return f"#0x{o.value:x}"
    s = REG[o.rm]
    if o.shift == RRX:
        return s + ", rrx"
    if o.rs >= 0:
        return f"{s}, {SHIFT[o.shift]} {REG[o.rs]}"
    if o.amount:
        return f"{s}, {SHIFT[o.shift]} #{o.amount}"
    return s


def text(i: Insn, prog: Program) -> str:
    c = COND[i.cond]
    k = i.kind
    if k == "dp":
        s = "s" if i.s and i.op not in DP_TEST else ""
        args = []
        if i.rd >= 0:
            args.append(REG[i.rd])
        if i.rn >= 0:
            args.append(REG[i.rn])
        args.append(op2s(i))
        return f"{i.op}{c}{s} " + ", ".join(args)
    if k == "mem":
        w = {1: "b", 2: "h", 4: "", 8: "d"}[i.width]
        sg = "s" if i.signed else ""
        name = ("ldr" if i.load else "str") + sg + w
        off = op2s(i)
        sign = "" if i.up else "-"
        if i.op2.kind == "imm":
            off = f"#{sign}0x{i.op2.value:x}"
        else:
            off = sign + off
        if i.rn == 15 and i.op2.kind == "imm" and i.load:
            ea = i.pc + i.op2.value if i.up else i.pc - i.op2.value
            return f"{name}{c} {REG[i.rd]}, [pc, {off}]  ; ={ea:#010x}"
        if i.pre:
            return f"{name}{c} {REG[i.rd]}, [{REG[i.rn]}, {off}]{'!' if i.wb else ''}"
        return f"{name}{c} {REG[i.rd]}, [{REG[i.rn]}], {off}"
    if k == "block":
        mode = ("i" if i.up else "d") + ("b" if i.pre else "a")
        regs = ", ".join(REG[r] for r in range(16) if i.regs >> r & 1)
        return f"{'ldm' if i.load else 'stm'}{mode}{c} {REG[i.rn]}{'!' if i.wb else ''}, {{{regs}}}{'^' if i.user else ''}"
    if k in ("b", "bl", "blx_imm"):
        name = ""
        for m in prog.modules.values():
            f = m.func_at(i.target & ~1)
            if f and f.addr == i.target & ~1:
                name = f"  ; {m.name}:{f.name}"
                break
        return f"{k.replace('_imm', '')}{c} {i.target:#010x}{name}"
    if k in ("bx", "blx_reg"):
        return f"{k.replace('_reg', '')}{c} {REG[i.rm]}"
    if k in ("mcr", "mrc"):
        return f"{k}{c} p{i.imm}, {i.x}, {REG[i.rd]}, c{i.rn}, c{i.rm}, {i.y}"
    if k == "mrs":
        return f"mrs{c} {REG[i.rd]}, {'spsr' if i.y else 'cpsr'}"
    if k == "msr":
        v = op2s(i) if i.op2 else REG[i.rm]
        return f"msr{c} {'spsr' if i.y else 'cpsr'}_{''.join(f for f, b in zip('cxsf', (1, 2, 4, 8)) if i.x & b)}, {v}"
    if k == "swi":
        return f"swi{c} #{i.imm:#x}"
    if k in ("mul", "mull", "smul16"):
        return f"{i.op}{c}{'s' if i.s else ''} rd={REG[i.rd]} rm={REG[i.rm]} rs={REG[i.rs]} ra={REG[i.ra] if i.ra >= 0 else '-'}"
    return f"{k}{c} {i.op}"


def main() -> int:
    root = Path(__file__).resolve().parents[2]
    prog = Program(root / "build/extract/eur", root / "build/st-config")
    for arg in sys.argv[1:]:
        found = []
        for f in prog.all_functions():
            if f.name == arg or (arg.startswith("0x") and f.addr <= int(arg, 16) < f.end):
                found.append(f)
        for f in found:
            fc = analyze(f)
            print(f"; {f.module.name}:{f.name}  {f.addr:#010x} size {f.size:#x} {'thumb' if f.thumb else 'arm'}")
            for i in fc.ordered():
                lab = ">" if i.addr in fc.labels else " "
                print(f"{lab}{i.addr:08x}  {text(i, prog)}")
            print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
