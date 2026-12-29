"""ARMv5TE (ARM946E-S) instruction decoder.

ARM and Thumb are both decoded into one small IR (`Insn`) with ARM semantics,
so the C emitter only has to know one instruction set. Thumb instructions map
onto their ARM equivalents (e.g. Thumb `lsl r0, r1, #2` -> `movs r0, r1, lsl #2`).

`Insn.pc` is the value the instruction observes when it reads r15
(addr+8 in ARM, addr+4 in Thumb, word-aligned for Thumb PC-relative loads).
"""
from __future__ import annotations

from dataclasses import dataclass

AL = 14
COND = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "", "nv"]
DP = ["and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn"]
DP_TEST = {"tst", "teq", "cmp", "cmn"}
DP_ARITH = {"sub", "rsb", "add", "adc", "sbc", "rsc", "cmp", "cmn"}
LSL, LSR, ASR, ROR, RRX = range(5)
SHIFT = ["lsl", "lsr", "asr", "ror", "rrx"]

# Flags as a bitmask, used by the flag-liveness pass.
FN, FZ, FC, FV = 1, 2, 4, 8
FALL = FN | FZ | FC | FV
COND_READS = [FZ, FZ, FC, FC, FN, FN, FV, FV, FC | FZ, FC | FZ, FN | FV, FN | FV, FN | FZ | FV, FN | FZ | FV, 0, 0]


def ror32(v: int, r: int) -> int:
    r &= 31
    return ((v >> r) | (v << (32 - r))) & 0xFFFFFFFF if r else v


def sext(v: int, bits: int) -> int:
    m = 1 << (bits - 1)
    return (v & (m - 1)) - (v & m)


@dataclass(slots=True)
class Op2:
    """Shifter operand. kind 'imm' (value, carry: None = C unchanged) or 'reg'."""
    kind: str
    value: int = 0
    carry: int | None = None
    rm: int = 0
    shift: int = LSL
    amount: int = 0          # immediate shift amount (LSR/ASR 32 allowed)
    rs: int = -1             # register-specified shift amount


@dataclass(slots=True)
class Insn:
    addr: int
    size: int
    thumb: bool
    cond: int
    kind: str
    raw: int = 0
    pc: int = 0
    op: str = ""
    s: bool = False
    rd: int = -1
    rn: int = -1
    rm: int = -1
    rs: int = -1
    ra: int = -1
    op2: Op2 | None = None
    imm: int = 0
    target: int = 0
    load: bool = False
    width: int = 4
    signed: bool = False
    pre: bool = True
    up: bool = True
    wb: bool = False
    regs: int = 0
    user: bool = False
    x: int = 0               # SMLA<x><y> halves / MSR field mask / CP fields
    y: int = 0

    @property
    def next(self) -> int:
        return self.addr + self.size

    def __str__(self) -> str:  # debugging aid, not a full disassembler
        c = COND[self.cond]
        return f"{self.addr:08x}: {'T' if self.thumb else 'A'} {self.kind}{('.' + self.op) if self.op else ''}{c}" \
               f"{'s' if self.s else ''} rd={self.rd} rn={self.rn} rm={self.rm} imm={self.imm:#x} tgt={self.target:#x}"


# --------------------------------------------------------------------------- ARM

def _arm_op2_imm(w: int) -> Op2:
    imm, rot = w & 0xFF, ((w >> 8) & 0xF) * 2
    val = ror32(imm, rot)
    return Op2("imm", value=val, carry=(val >> 31) if rot else None)


def _arm_op2_reg(w: int) -> Op2:
    rm, st = w & 0xF, (w >> 5) & 3
    if w & 0x10:
        return Op2("reg", rm=rm, shift=st, rs=(w >> 8) & 0xF)
    amt = (w >> 7) & 0x1F
    if amt == 0:
        if st == ROR:
            return Op2("reg", rm=rm, shift=RRX, amount=1)
        if st in (LSR, ASR):
            amt = 32
    return Op2("reg", rm=rm, shift=st, amount=amt)


def decode_arm(w: int, addr: int) -> Insn:
    cond = w >> 28
    pc = addr + 8
    i = Insn(addr, 4, False, cond, "undef", raw=w, pc=pc)

    if cond == 0xF:
        if (w & 0x0E000000) == 0x0A000000:  # BLX imm
            i.cond = AL
            i.kind = "blx_imm"
            i.target = (pc + (sext(w & 0xFFFFFF, 24) << 2) + ((w >> 23) & 2)) | 1
        elif (w & 0x0D70F000) == 0x0550F000:
            i.cond, i.kind = AL, "nop"  # PLD
        return i

    top = (w >> 25) & 7
    if top == 0:
        if (w & 0x0FFFFFD0) == 0x012FFF10:
            i.kind = "blx_reg" if w & 0x20 else "bx"
            i.rm = w & 0xF
        elif (w & 0x0FFF0FF0) == 0x016F0F10:
            i.kind, i.rd, i.rm = "clz", (w >> 12) & 0xF, w & 0xF
        elif (w & 0x0F900FF0) == 0x01000050:
            i.kind = "qarith"
            i.op = ["qadd", "qsub", "qdadd", "qdsub"][(w >> 21) & 3]
            i.rd, i.rn, i.rm = (w >> 12) & 0xF, (w >> 16) & 0xF, w & 0xF
        elif (w & 0x0F900090) == 0x01000080:
            op = (w >> 21) & 3
            i.kind = "smul16"
            i.x, i.y = (w >> 5) & 1, (w >> 6) & 1
            i.rd, i.ra, i.rs, i.rm = (w >> 16) & 0xF, (w >> 12) & 0xF, (w >> 8) & 0xF, w & 0xF
            if op == 0:
                i.op = "smla"
            elif op == 1:
                i.op = "smulw" if i.x else "smlaw"
            elif op == 2:
                i.op = "smlal"  # ra = RdLo, rd = RdHi
            else:
                i.op = "smul"
        elif (w & 0x0FBF0FFF) == 0x010F0000:
            i.kind, i.rd, i.y = "mrs", (w >> 12) & 0xF, (w >> 22) & 1  # y = 1: SPSR
        elif (w & 0x0FB0FFF0) == 0x0120F000:
            i.kind, i.rm, i.x, i.y = "msr", w & 0xF, (w >> 16) & 0xF, (w >> 22) & 1
        elif (w & 0x0FC000F0) == 0x00000090:
            i.kind = "mul"
            i.op = "mla" if w & 0x00200000 else "mul"
            i.s = bool(w & 0x00100000)
            i.rd, i.ra, i.rs, i.rm = (w >> 16) & 0xF, (w >> 12) & 0xF, (w >> 8) & 0xF, w & 0xF
        elif (w & 0x0F8000F0) == 0x00800090:
            i.kind = "mull"
            i.op = ("s" if w & 0x00400000 else "u") + ("mlal" if w & 0x00200000 else "mull")
            i.s = bool(w & 0x00100000)
            i.rd, i.ra, i.rs, i.rm = (w >> 16) & 0xF, (w >> 12) & 0xF, (w >> 8) & 0xF, w & 0xF  # rd=hi ra=lo
        elif (w & 0x0FB00FF0) == 0x01000090:
            i.kind, i.width = "swp", 1 if w & 0x00400000 else 4
            i.rn, i.rd, i.rm = (w >> 16) & 0xF, (w >> 12) & 0xF, w & 0xF
        elif (w & 0x0E000090) == 0x00000090 and (w & 0x60):
            _arm_halfword(i, w)
        elif (w & 0x01900000) == 0x01000000:
            pass  # misc space with S=0 that is not decoded above -> undef
        else:
            _arm_dp(i, w, _arm_op2_reg(w))
            if i.op2.rs >= 0:
                i.pc = addr + 12
    elif top == 1:
        if (w & 0x0FB0F000) == 0x0320F000:
            i.kind, i.x, i.y = "msr", (w >> 16) & 0xF, (w >> 22) & 1
            i.op2 = _arm_op2_imm(w)
        elif (w & 0x01900000) == 0x01000000:
            pass
        else:
            _arm_dp(i, w, _arm_op2_imm(w))
    elif top in (2, 3):
        if top == 3 and w & 0x10:
            return i
        i.kind = "mem"
        i.pre, i.up = bool(w & (1 << 24)), bool(w & (1 << 23))
        i.width = 1 if w & (1 << 22) else 4
        i.wb = bool(w & (1 << 21)) or not i.pre
        i.user = bool(w & (1 << 21)) and not i.pre  # LDRT/STRT
        i.load = bool(w & (1 << 20))
        i.rn, i.rd = (w >> 16) & 0xF, (w >> 12) & 0xF
        if top == 2:
            i.op2 = Op2("imm", value=w & 0xFFF)
        else:
            i.op2 = _arm_op2_reg(w)
            if i.op2.rs >= 0:
                i.kind = "undef"
    elif top == 4:
        i.kind = "block"
        i.pre, i.up = bool(w & (1 << 24)), bool(w & (1 << 23))
        i.user, i.wb, i.load = bool(w & (1 << 22)), bool(w & (1 << 21)), bool(w & (1 << 20))
        i.rn, i.regs = (w >> 16) & 0xF, w & 0xFFFF
        if i.regs == 0:
            i.kind = "undef"
    elif top == 5:
        i.kind = "bl" if w & (1 << 24) else "b"
        i.target = pc + (sext(w & 0xFFFFFF, 24) << 2)
    elif top == 7:
        if w & (1 << 24):
            i.kind, i.imm = "swi", (w >> 16) & 0xFF
        elif w & 0x10:
            i.kind = "mrc" if w & (1 << 20) else "mcr"
            i.imm = (w >> 8) & 0xF  # coprocessor number
            i.rd = (w >> 12) & 0xF
            i.x = (w >> 21) & 7      # opc1
            i.y = (w >> 5) & 7       # opc2
            i.rn, i.rm = (w >> 16) & 0xF, w & 0xF  # CRn, CRm
    return i


def _arm_dp(i: Insn, w: int, op2: Op2) -> None:
    i.kind = "dp"
    i.op = DP[(w >> 21) & 0xF]
    i.s = bool(w & (1 << 20))
    i.rn, i.rd = (w >> 16) & 0xF, (w >> 12) & 0xF
    i.op2 = op2
    if i.op in DP_TEST:
        i.rd = -1
        if not i.s:
            i.kind = "undef"
    if i.op in ("mov", "mvn"):
        i.rn = -1


def _arm_halfword(i: Insn, w: int) -> None:
    i.kind = "mem"
    i.pre, i.up = bool(w & (1 << 24)), bool(w & (1 << 23))
    i.wb = bool(w & (1 << 21)) or not i.pre
    l = bool(w & (1 << 20))
    sh = (w >> 5) & 3
    i.rn, i.rd = (w >> 16) & 0xF, (w >> 12) & 0xF
    if w & (1 << 22):
        i.op2 = Op2("imm", value=((w >> 4) & 0xF0) | (w & 0xF))
    else:
        i.op2 = Op2("reg", rm=w & 0xF, shift=LSL, amount=0)
    if l:
        i.load = True
        i.width, i.signed = {1: (2, False), 2: (1, True), 3: (2, True)}[sh]
    elif sh == 1:
        i.load, i.width = False, 2
    else:  # LDRD / STRD
        i.width, i.load = 8, sh == 2
        if i.rd & 1:
            i.kind = "undef"


# --------------------------------------------------------------------------- Thumb

def decode_thumb(h: int, addr: int, h2: int | None = None) -> Insn:
    """Decode one Thumb instruction. `h2` is the next halfword (for BL/BLX pairs)."""
    pc = addr + 4
    i = Insn(addr, 2, True, AL, "undef", raw=h, pc=pc)
    top = h >> 13

    def dp(op: str, s: bool, rd: int, rn: int, o2: Op2) -> Insn:
        i.kind, i.op, i.s, i.rd, i.rn, i.op2 = "dp", op, s, rd, rn, o2
        if op in DP_TEST:
            i.rd = -1
        if op in ("mov", "mvn"):
            i.rn = -1
        return i

    def mem(load: bool, width: int, rd: int, rn: int, o2: Op2, signed: bool = False) -> Insn:
        i.kind, i.load, i.width, i.rd, i.rn, i.op2, i.signed = "mem", load, width, rd, rn, o2, signed
        i.pre, i.up, i.wb = True, True, False
        return i

    if top == 0:
        op = (h >> 11) & 3
        rs, rd = (h >> 3) & 7, h & 7
        if op < 3:  # shift by immediate
            amt = (h >> 6) & 0x1F
            if amt == 0 and op in (1, 2):
                amt = 32
            return dp("mov", True, rd, -1, Op2("reg", rm=rs, shift=op, amount=amt))
        rn_imm = (h >> 6) & 7
        o2 = Op2("imm", value=rn_imm) if h & 0x400 else Op2("reg", rm=rn_imm)
        return dp("sub" if h & 0x200 else "add", True, rd, rs, o2)
    if top == 1:
        op, rd, imm = (h >> 11) & 3, (h >> 8) & 7, h & 0xFF
        return dp(["mov", "cmp", "add", "sub"][op], True, rd, rd, Op2("imm", value=imm))
    if (h >> 10) == 0b010000:
        op, rs, rd = (h >> 6) & 0xF, (h >> 3) & 7, h & 7
        r = lambda: Op2("reg", rm=rs)
        sh = lambda k: Op2("reg", rm=rd, shift=k, rs=rs)
        table = {
            0: ("and", rd, r()), 1: ("eor", rd, r()), 2: ("mov", -1, sh(LSL)), 3: ("mov", -1, sh(LSR)),
            4: ("mov", -1, sh(ASR)), 5: ("adc", rd, r()), 6: ("sbc", rd, r()), 7: ("mov", -1, sh(ROR)),
            8: ("tst", rd, r()), 10: ("cmp", rd, r()), 11: ("cmn", rd, r()), 12: ("orr", rd, r()),
            14: ("bic", rd, r()), 15: ("mvn", -1, r()),
        }
        if op == 9:  # NEG = RSBS rd, rs, #0
            return dp("rsb", True, rd, rs, Op2("imm", value=0))
        if op == 13:  # MULS rd, rs, rd
            i.kind, i.op, i.s, i.rd, i.rm, i.rs = "mul", "mul", True, rd, rs, rd
            return i
        o, rn, o2 = table[op]
        return dp(o, True, rd, rn, o2)
    if (h >> 10) == 0b010001:
        op = (h >> 8) & 3
        rs = (h >> 3) & 0xF
        rd = (h & 7) | ((h >> 4) & 8)
        if op == 0:
            return dp("add", False, rd, rd, Op2("reg", rm=rs))
        if op == 1:
            return dp("cmp", True, rd, rd, Op2("reg", rm=rs))
        if op == 2:
            return dp("mov", False, rd, -1, Op2("reg", rm=rs))
        i.kind, i.rm = ("blx_reg" if h & 0x80 else "bx"), rs
        return i
    if (h >> 11) == 0b01001:
        i.pc = pc & ~3
        return mem(True, 4, (h >> 8) & 7, 15, Op2("imm", value=(h & 0xFF) * 4))
    if (h >> 12) == 0b0101:
        ro, rb, rd = (h >> 6) & 7, (h >> 3) & 7, h & 7
        o2 = Op2("reg", rm=ro)
        if not h & 0x200:
            load, byte = bool(h & 0x800), bool(h & 0x400)
            return mem(load, 1 if byte else 4, rd, rb, o2)
        kind = (h >> 10) & 3
        return mem(*{0: (False, 2, rd, rb, o2), 1: (True, 1, rd, rb, o2, True),
                     2: (True, 2, rd, rb, o2), 3: (True, 2, rd, rb, o2, True)}[kind])
    if top == 3:
        byte, load = bool(h & 0x1000), bool(h & 0x800)
        off, rb, rd = (h >> 6) & 0x1F, (h >> 3) & 7, h & 7
        return mem(load, 1 if byte else 4, rd, rb, Op2("imm", value=off if byte else off * 4))
    if (h >> 12) == 0b1000:
        off, rb, rd = (h >> 6) & 0x1F, (h >> 3) & 7, h & 7
        return mem(bool(h & 0x800), 2, rd, rb, Op2("imm", value=off * 2))
    if (h >> 12) == 0b1001:
        return mem(bool(h & 0x800), 4, (h >> 8) & 7, 13, Op2("imm", value=(h & 0xFF) * 4))
    if (h >> 12) == 0b1010:
        rd, imm = (h >> 8) & 7, (h & 0xFF) * 4
        if h & 0x800:
            return dp("add", False, rd, 13, Op2("imm", value=imm))
        i.pc = pc & ~3
        return dp("add", False, rd, 15, Op2("imm", value=imm))
    if (h >> 8) == 0b10110000:
        imm = (h & 0x7F) * 4
        return dp("sub" if h & 0x80 else "add", False, 13, 13, Op2("imm", value=imm))
    if (h >> 12) == 0b1011 and ((h >> 9) & 3) == 2:  # PUSH / POP
        load = bool(h & 0x800)
        regs = h & 0xFF
        if h & 0x100:
            regs |= (1 << 15) if load else (1 << 14)
        i.kind, i.rn, i.regs, i.load, i.wb = "block", 13, regs, load, True
        i.pre, i.up = (False, True) if load else (True, False)  # LDMIA / STMDB
        if not regs:
            i.kind = "undef"
        return i
    if (h >> 8) == 0b10111110:
        i.kind, i.imm = "bkpt", h & 0xFF
        return i
    if (h >> 12) == 0b1100:
        rb, regs = (h >> 8) & 7, h & 0xFF
        i.kind, i.rn, i.regs, i.load = "block", rb, regs, bool(h & 0x800)
        i.pre, i.up = False, True
        i.wb = not (i.load and regs & (1 << rb))
        if not regs:
            i.kind = "undef"
        return i
    if (h >> 12) == 0b1101:
        cond = (h >> 8) & 0xF
        if cond == 0xF:
            i.kind, i.imm = "swi", h & 0xFF
        elif cond != 0xE:
            i.kind, i.cond = "b", cond
            i.target = pc + (sext(h & 0xFF, 8) << 1)
        return i
    if (h >> 11) == 0b11100:
        i.kind, i.target = "b", pc + (sext(h & 0x7FF, 11) << 1)
        return i
    if (h >> 11) == 0b11110 and h2 is not None and (h2 >> 11) in (0b11111, 0b11101):
        hi = sext(h & 0x7FF, 11) << 12
        lo = (h2 & 0x7FF) << 1
        i.size = 4
        base = pc + hi + lo
        if (h2 >> 11) == 0b11111:
            i.kind, i.target = "bl", base | 1
        else:
            i.kind, i.target = "blx_imm", base & ~3
        return i
    return i


def flags_written(i: Insn) -> int:
    """Flags (N Z C V bitmask) an instruction may write."""
    if i.kind == "dp" and i.s:
        if i.rd == 15:
            return FALL  # movs pc / subs pc: CPSR <- SPSR
        if i.op in DP_ARITH:
            return FALL
        return FN | FZ | (FC if _shifter_sets_carry(i.op2) else 0)
    if i.kind in ("mul", "mull") and i.s:
        return FN | FZ
    if i.kind == "msr" and i.x & 8:
        return FALL
    if i.kind == "block" and i.load and i.user and i.regs & 0x8000:
        return FALL
    return 0


def _shifter_sets_carry(o: Op2) -> bool:
    if o.kind == "imm":
        return o.carry is not None
    if o.rs >= 0:
        return True
    return not (o.shift == LSL and o.amount == 0)


def flags_read(i: Insn) -> int:
    """Flags an instruction reads (condition, carry-in, shifter carry, MRS)."""
    f = COND_READS[i.cond]
    if i.kind == "dp":
        if i.op in ("adc", "sbc", "rsc"):
            f |= FC
        o = i.op2
        if o and o.kind == "reg" and o.shift == RRX:
            f |= FC
        if i.s and i.op not in DP_ARITH and o and o.kind == "reg" and o.rs >= 0:
            f |= FC  # register shift by 0 keeps C
    elif i.kind == "mem" and i.op2 and i.op2.kind == "reg" and i.op2.shift == RRX:
        f |= FC
    elif i.kind == "mrs":
        f |= FALL
    return f
