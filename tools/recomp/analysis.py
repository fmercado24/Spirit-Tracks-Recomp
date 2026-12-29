"""Per-function control-flow discovery.

Starting at the function entry, follow every path that stays inside the
function's range. What is never reached is data (literal pools, padding).
The result says which instructions to translate, which addresses need a C
label, and where computed jumps (switch tables) can land.
"""
from __future__ import annotations

from dataclasses import dataclass, field

from .isa import AL, LSL, Insn, decode_arm, decode_thumb
from .program import Function, Module


@dataclass
class FuncCode:
    func: Function
    insns: dict[int, Insn] = field(default_factory=dict)   # addr -> insn, reachable only
    labels: set[int] = field(default_factory=set)          # static branch targets inside the function
    tables: dict[int, list[int]] = field(default_factory=dict)  # jump insn addr -> case targets
    dispatch: set[int] = field(default_factory=set)        # addresses a computed jump may land on
    falls_off: list[int] = field(default_factory=list)     # insns whose successor is past the end
    undefined: list[int] = field(default_factory=list)
    linear: list[int] = field(default_factory=list)        # computed jumps into straight-line code
    pools: set[int] = field(default_factory=set)           # literal-pool words read via PC
    notes: list[str] = field(default_factory=list)

    def ordered(self) -> list[Insn]:
        return [self.insns[a] for a in sorted(self.insns)]


def decode_at(m: Module, addr: int, thumb: bool, end: int) -> Insn:
    if thumb:
        h = m.u16(addr)
        h2 = m.u16(addr + 2) if addr + 2 < end and m.contains(addr + 2) else None
        return decode_thumb(h, addr, h2)
    return decode_arm(m.u32(addr), addr)


def writes_pc(i: Insn) -> bool:
    if i.kind == "dp" and i.rd == 15:
        return True
    if i.kind == "mem" and i.load and i.rd == 15:
        return True
    if i.kind == "block" and i.load and i.regs & 0x8000:
        return True
    return i.kind in ("bx",)


def analyze(f: Function, entry: int | None = None) -> FuncCode:
    """Discover the code of `f`. `entry` lets a mid-function label be its own entry."""
    m = f.module
    fc = FuncCode(f)
    start, end = f.addr, f.end
    work = [entry if entry is not None else start]
    swept: set[int] = set()
    while work:
        _trace(fc, m, work, start, end)
        # A computed jump we could not bound (Duff's device, unchecked tables) may land
        # on any slot after its base: decode slot by slot up to the first literal pool.
        for base in fc.linear:
            if base in swept:
                continue
            swept.add(base)
            step = 2 if f.thumb else 4
            a = base
            while a < end and a not in fc.pools:
                if a not in fc.insns:
                    work.append(a)
                a += step
    for base in fc.linear:
        fc.dispatch.update(a for a in fc.insns if a >= base and a not in fc.pools)
    return fc


def _trace(fc: FuncCode, m: Module, work: list[int], start: int, end: int) -> None:
    while work:
        a = work.pop()
        while True:
            if a in fc.insns or not (start <= a < end):
                break
            i = decode_at(m, a, fc.func.thumb, end)
            fc.insns[a] = i
            if i.kind == "mem" and i.load and i.rn == 15 and i.op2.kind == "imm":
                ea = (i.pc + i.op2.value if i.up else i.pc - i.op2.value) & ~3
                fc.pools.update((ea, ea + 4) if i.width == 8 else (ea,))
            succ, falls = _successors(fc, i, start, end)
            for t in succ:
                if start <= t < end:
                    fc.labels.add(t)
                    work.append(t)
            if not falls:
                break
            a = i.next
            if a >= end:
                fc.falls_off.append(i.addr)
                break


def _successors(fc: FuncCode, i: Insn, start: int, end: int) -> tuple[list[int], bool]:
    """(static targets, whether execution can continue at i.next)."""
    cond = i.cond != AL
    k = i.kind
    if k == "undef":
        fc.undefined.append(i.addr)
        return [], False
    if k == "b":
        if start <= i.target < end:
            return [i.target], cond
        return [], cond          # tail call
    if k in ("bl", "blx_imm", "blx_reg", "swi", "bkpt"):
        return [], True
    if writes_pc(i):
        table = _jump_table(fc, i, start, end)
        if table is not None:
            fc.tables[i.addr] = table
            fc.dispatch.update(table)
            return table, cond
        # A computed jump is a return or a tail call, unless LR was just pointed back
        # into this function (`mov lr, pc` + `bx rX` / `ldr pc, [..]`): then it is a call
        # that comes back to that address.
        back = _lr_continuation(fc, i)
        if back is not None and start <= back < end:
            fc.dispatch.add(back)
            return [back], cond
        return [], cond
    return [], True


def _lr_continuation(fc: FuncCode, i: Insn) -> int | None:
    step = 2 if i.thumb else 4
    for back in (1, 2):
        p = fc.insns.get(i.addr - back * step)
        if p is None or p.kind != "dp" or p.rd != 14:
            continue
        o = p.op2
        if p.op == "mov" and o.kind == "reg" and o.rm == 15 and o.rs < 0 and o.amount == 0:
            return p.pc & ~1
        if p.op == "add" and p.rn == 15 and o.kind == "imm":
            return (p.pc + o.value) & ~1
        return None
    return None


def _jump_table(fc: FuncCode, i: Insn, start: int, end: int) -> list[int] | None:
    """Recognise compiler switch tables. Returns the case targets in order."""
    m = fc.func.module
    o = i.op2
    # ARM: [cmp rX, #N] ; addls pc, pc, rX, lsl #2 ; b default ; b case0 ; ...
    if not i.thumb and i.kind == "dp" and i.op == "add" and i.rn == 15 and o.kind == "reg" \
            and o.shift == LSL and o.amount == 2 and o.rs < 0:
        n = _bound(fc, i, o.rm)
        base = i.pc
        if n is None:
            fc.linear.append(base)
            return [base]
        return [base + 4 * k for k in range(n + 1) if base + 4 * k < end]
    # Thumb: cmp rI, #N ; bhi default ; add rX, rI, rI ; add rX, pc ; ldrh rX, [rX, #off]
    #        lsl rX, rX, #16 ; asr rX, rX, #16 ; add pc, rX ; .hword case0 - base ...
    if i.thumb and i.kind == "dp" and i.op == "add" and i.rn == 15 and o.kind == "reg" and o.rs < 0 \
            and o.amount == 0 and o.rm != 15:
        x = o.rm
        seq = [fc.insns.get(i.addr - 2 * k) for k in range(1, 6)]
        if None in seq:
            return None
        asr, lsl, ldrh, addpc, dbl = seq
        ok = (asr.kind == "dp" and asr.op == "mov" and asr.op2.kind == "reg" and asr.op2.rm == x
              and asr.op2.shift == 2 and asr.op2.amount == 16
              and lsl.kind == "dp" and lsl.op == "mov" and lsl.op2.kind == "reg" and lsl.op2.amount == 16
              and ldrh.kind == "mem" and ldrh.load and ldrh.width == 2 and ldrh.rn == x and ldrh.op2.kind == "imm"
              and addpc.kind == "dp" and addpc.op == "add" and addpc.op2.kind == "reg" and addpc.op2.rm == 15
              and dbl.kind == "dp" and dbl.op == "add" and dbl.op2.kind == "reg" and dbl.rn == dbl.op2.rm)
        if not ok:
            return None
        # Walk back to the bounds check, following `subs rI, #k` / `adds rI, rJ, #0`
        # so that `switch (x) { case 21..24: }` style tables (index = x - 21) work too.
        idx, bias, n = dbl.rn, 0, None
        for k in range(6, 14):
            p = fc.insns.get(i.addr - 2 * k)
            if p is None:
                break
            if p.kind == "b":
                continue
            if p.kind == "dp" and p.op == "cmp" and p.rn == idx and p.op2.kind == "imm":
                n = p.op2.value - bias
                break
            if p.kind == "dp" and p.rd == idx:
                if p.op == "sub" and p.rn == idx and p.op2.kind == "imm":
                    bias += p.op2.value
                    continue
                if p.op == "add" and p.op2.kind == "imm" and p.op2.value == 0 and p.rn >= 0:
                    idx = p.rn
                    continue
                if p.op == "mov" and p.op2.kind == "reg" and p.op2.amount == 0 and p.op2.rs < 0:
                    idx = p.op2.rm
                    continue
                break
        if n is None or n < 0:
            return None
        table = addpc.pc + ldrh.op2.value
        targets = []
        for k in range(n + 1):
            off = m.u16(table + 2 * k)
            targets.append(i.pc + (off - 0x10000 if off & 0x8000 else off))
        return [t for t in targets if start <= t < end]
    if i.kind == "dp" and i.op == "add" and i.rn == 15 and o.kind == "reg" and o.rs < 0 and i.pc < end:
        if not (i.thumb and o.rm == 15):
            fc.linear.append(i.pc)
            return [i.pc]
    # ARM: ldrls pc, [pc, rX, lsl #2] ; b default ; .word case0 ...
    if not i.thumb and i.kind == "mem" and i.load and i.rn == 15 and o.kind == "reg" and o.shift == LSL \
            and o.amount == 2 and i.pre and not i.wb:
        n = _bound(fc, i, o.rm)
        if n is not None:
            targets = [m.u32(i.pc + 4 * k) for k in range(n + 1)]
            if all(start <= t < end for t in targets):
                return targets
    return None


# Condition codes that make `cmp reg, #N ; <cond> jump` an upper bound check, and the
# number of table entries they allow: LS/LE: 0..N, CC/LT: 0..N-1.
_UPPER = {9: 1, 13: 1, 3: 0, 11: 0}


def _bound(fc: FuncCode, i: Insn, reg: int) -> int | None:
    """Highest table index allowed by `cmp reg, #N` right before the conditional jump i."""
    if i.cond not in _UPPER:
        return None   # e.g. `cmp r0, #0 ; addge pc, ...`: the upper bound was checked earlier
    step = 2 if i.thumb else 4
    for back in range(1, 4):
        p = fc.insns.get(i.addr - back * step)
        if p is None:
            return None
        if p.kind == "dp" and p.op == "cmp" and p.rn == reg and p.op2.kind == "imm":
            return p.op2.value - 1 + _UPPER[i.cond]
        if p.kind == "dp" and p.rd == reg:
            return None
    return None
