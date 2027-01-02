"""Translate one analyzed function (analysis.FuncCode) into a C function."""
from __future__ import annotations

from .analysis import FuncCode
from .isa import (AL, ASR, DP_ARITH, FALL, FC, FN, FV, FZ, LSL, LSR, ROR, RRX, Insn, flags_read,
                  flags_written)
from .program import Function, Module, Program

COND_C = [
    "cpu->z", "!cpu->z", "cpu->c", "!cpu->c", "cpu->n", "!cpu->n", "cpu->v", "!cpu->v",
    "(cpu->c && !cpu->z)", "(!cpu->c || cpu->z)", "(cpu->n == cpu->v)", "(cpu->n != cpu->v)",
    "(!cpu->z && cpu->n == cpu->v)", "(cpu->z || cpu->n != cpu->v)", "1", "0",
]
DP_EXPR = {
    "and": "a & b", "eor": "a ^ b", "sub": "a - b", "rsb": "b - a", "add": "a + b",
    "adc": "a + b + cin", "sbc": "a - b - 1 + cin", "rsc": "b - a - 1 + cin", "tst": "a & b",
    "teq": "a ^ b", "cmp": "a - b", "cmn": "a + b", "orr": "a | b", "mov": "b", "bic": "a & ~b",
    "mvn": "~b",
}
CALLS = ("bl", "blx_imm", "blx_reg", "swi")


def hx(v: int) -> str:
    return f"0x{v & 0xFFFFFFFF:08x}u"


class Resolver:
    """Maps a branch target to the C function that implements it."""

    def __init__(self, prog: Program, hooks: dict | None = None):
        self.prog = prog
        self.hooks = hooks or {}   # module -> {addr: Hook}, in this version's addresses
        self.alt_entries: set[tuple[str, int]] = set()   # (module, addr) mid-function entries
        self.warnings: list[str] = []

    def candidates(self, mod: Module, src: int, addr: int) -> list[Module]:
        rel = mod.relocs.get(src)
        if rel and rel.modules:
            return [self.prog.modules[n] for n in rel.modules if n in self.prog.modules]
        if mod.func_at(addr):
            return [mod]
        return [m for m in (self.prog.modules["main"], self.prog.modules["itcm"]) if m.func_at(addr)]

    def resolve(self, f: Function, src: int, target: int) -> str | None:
        """C name for a call/branch to `target` (bit 0 = Thumb), or None for runtime dispatch."""
        addr, thumb = target & ~1, bool(target & 1)
        mods = self.candidates(f.module, src, addr)
        if len(mods) != 1:
            return None
        m = mods[0]
        g = m.func_at(addr)
        if g is None:
            self.warnings.append(f"{f.module.name}:{src:08x} -> {target:08x}: no function there")
            return None
        if g.thumb != thumb:
            self.warnings.append(f"{f.module.name}:{src:08x} -> {target:08x}: mode mismatch with {g.name}")
            return None
        if g.addr != addr:
            self.alt_entries.add((m.name, addr))
        return m.cname(addr)


class FuncEmitter:
    def __init__(self, fc: FuncCode, res: Resolver, cname: str, entry: int):
        self.fc, self.res = fc, res
        self.f = fc.func
        self.m = self.f.module
        self.cname = cname
        self.entry = entry
        self.thumb = self.f.thumb
        self.tb = 1 if self.thumb else 0
        self.out: list[str] = []
        self.uses_ret = False
        self.uses_dispatch = bool(fc.dispatch)

    # ------------------------------------------------------------------ helpers
    def R(self, n: int, i: Insn) -> str:
        return hx(i.pc) if n == 15 else f"R({n})"

    def op2(self, i: Insn, want_carry: bool) -> tuple[str, str | None]:
        o = i.op2
        if o.kind == "imm":
            return hx(o.value), (None if o.carry is None else f"{o.carry}u")
        rm = self.R(o.rm, i)
        if o.rs >= 0:
            fn = ["shl_r", "shr_r", "sar_r", "ror_r"][o.shift]
            rs = self.R(o.rs, i)
            return f"{fn}({rm}, {rs})", (f"{fn}c({rm}, {rs}, cpu->c)" if want_carry else None)
        s, n = o.shift, o.amount
        if s == LSL:
            if n == 0:
                return rm, None
            return f"({rm} << {n})", f"(({rm} >> {32 - n}) & 1)"
        if s == LSR:
            if n == 32:
                return "0u", f"({rm} >> 31)"
            return f"({rm} >> {n})", f"(({rm} >> {n - 1}) & 1)"
        if s == ASR:
            if n == 32:
                return f"(uint32_t)((int32_t){rm} >> 31)", f"({rm} >> 31)"
            return f"(uint32_t)((int32_t){rm} >> {n})", f"(({rm} >> {n - 1}) & 1)"
        if s == ROR:
            return f"ror32({rm}, {n})", f"(({rm} >> {n - 1}) & 1)"
        assert s == RRX
        return f"((cpu->c << 31) | ({rm} >> 1))", f"({rm} & 1)"

    def mode_target(self, t: int) -> int:
        return t | 1 if self.thumb else t & ~3

    def call_direct(self, i: Insn, target: int) -> str:
        name = self.res.resolve(self.f, i.addr, target)
        return f"{name}(cpu);" if name else f"rt_call(cpu, {hx(target)});"

    def dyn_jump(self, t_expr: str, i: Insn) -> list[str]:
        """Jump to a runtime address: return, local computed jump, call-and-come-back or tail call."""
        self.uses_ret = True
        start, size = self.f.addr, self.f.size
        lines = [f"uint32_t t = {t_expr};", "if (t == ret) return;"]
        if self.uses_dispatch:
            lines.append(f"if (((t & ~1u) - {hx(start)}) < {hx(size)}) {{ jt = t & ~1u; goto dispatch; }}")
        lines.append("uint32_t lr = R(14);")
        lines.append("rt_call(cpu, t);")
        lines.append("if (lr == ret) return;")
        if self.uses_dispatch:
            lines.append(f"if (((lr & ~1u) - {hx(start)}) < {hx(size)}) {{ jt = lr & ~1u; goto dispatch; }}")
        lines.append("rt_call(cpu, lr); return;")
        return lines

    # ------------------------------------------------------------------ flags liveness
    def flag_needs(self, insns: list[Insn]) -> dict[int, int]:
        need: dict[int, int] = {}
        live = FALL
        labels = self.fc.labels | self.fc.dispatch
        for k in range(len(insns) - 1, -1, -1):
            i = insns[k]
            nxt = insns[k + 1] if k + 1 < len(insns) else None
            if nxt is None or nxt.addr in labels or nxt.addr != i.next or self.ends_block(i):
                live = FALL
            w = flags_written(i)
            need[i.addr] = w & live
            if i.kind in CALLS or i.kind in ("msr", "mrs", "mcr", "mrc", "undef", "bkpt"):
                live = FALL
            elif i.cond == AL:
                live &= ~w
            live |= flags_read(i)
        return need

    @staticmethod
    def ends_block(i: Insn) -> bool:
        return i.kind in ("b", "bx", "bl", "blx_imm", "blx_reg", "swi") or \
            (i.kind == "dp" and i.rd == 15) or (i.kind == "mem" and i.load and i.rd == 15) or \
            (i.kind == "block" and i.load and i.regs & 0x8000)

    # ------------------------------------------------------------------ main
    def emit(self) -> str:
        fc = self.fc
        insns = fc.ordered()
        need = self.flag_needs(insns)
        labels = fc.labels | fc.dispatch
        body: list[str] = []

        # block sizes for cycle accounting: split at labels and after calls/branches
        starts = []
        for k, i in enumerate(insns):
            if k == 0 or i.addr in labels or insns[k - 1].kind in CALLS or insns[k - 1].next != i.addr:
                starts.append(k)
        cyc = {}
        for n, k in enumerate(starts):
            nxt = starts[n + 1] if n + 1 < len(starts) else len(insns)
            cyc[k] = nxt - k

        if self.entry != self.f.addr:
            body.append(f"    goto L_{self.entry:08x};")
            labels = labels | {self.entry}
        hooks = self.res.hooks.get(self.m.name, {})
        for k, i in enumerate(insns):
            if i.addr in labels:
                body.append(f"L_{i.addr:08x}:;")
            if k in cyc:
                body.append(f"    CYC({cyc[k]});")
            if (h := hooks.get(i.addr)) is not None:
                if i.kind != "bl" or i.cond != AL or i.target != h.bl_target:
                    raise SystemExit(f"hook {h.module}:{h.addr:08x} ({h.why}): expected bl {h.bl_target:08x} there")
                body.append(f"    {h.code}   /* hook: {h.why} */")
            lines = self.insn(i, need.get(i.addr, 0))
            if i.cond != AL and lines:
                body.append(f"    if ({COND_C[i.cond]}) {{")
                body.extend("        " + l for l in lines)
                body.append("    }")
            else:
                body.extend("    " + l for l in lines)
        body.append(f"    rt_bad_jump(cpu, {hx(insns[-1].next if insns else self.f.addr)}, {hx(self.f.addr)}); return;")

        head = [f"void {self.cname}(CPU *cpu) {{"]
        if self.uses_ret:
            head.append("    const uint32_t ret = R(14);")
        if self.uses_dispatch:
            head.append("    uint32_t jt;")
        tail = []
        if self.uses_dispatch:
            tail.append("dispatch:")
            tail.append("    switch (jt) {")
            for a in sorted(fc.dispatch):
                tail.append(f"    case {hx(a)}: goto L_{a:08x};")
            tail.append(f"    default: rt_bad_jump(cpu, jt, {hx(self.f.addr)}); return;")
            tail.append("    }")
        return "\n".join(head + body + tail + ["}", ""])

    # ------------------------------------------------------------------ instructions
    def insn(self, i: Insn, need: int) -> list[str]:
        k = i.kind
        if k == "dp":
            return self.dp(i, need)
        if k == "mem":
            return self.mem(i)
        if k == "block":
            return self.block(i)
        if k == "b":
            if self.f.addr <= i.target < self.f.end:
                back = i.target <= i.addr
                return ([f"POLL({hx(i.target | self.tb)});"] if back else []) + [f"goto L_{i.target:08x};"]
            return [self.call_direct(i, i.target | self.tb), "return;"]
        if k in ("bl", "blx_imm"):
            lr = i.next | self.tb
            return [f"R(14) = {hx(lr)};", self.call_direct(i, i.target)]
        if k == "bx":
            return ["{"] + ["    " + l for l in self.dyn_jump(self.R(i.rm, i), i)] + ["}"]
        if k == "blx_reg":
            return [f"{{ uint32_t t = {self.R(i.rm, i)}; R(14) = {hx(i.next | self.tb)}; rt_call(cpu, t); }}"]
        if k == "swi":
            return [f"R(15) = {hx(i.next | self.tb)}; rt_swi(cpu, {i.imm});"]
        if k == "mul":
            return self.mul(i, need)
        if k == "mull":
            return self.mull(i, need)
        if k == "smul16":
            return self.smul16(i)
        if k == "clz":
            return [f"R({i.rd}) = clz32({self.R(i.rm, i)});"]
        if k == "qarith":
            rm, rn = self.R(i.rm, i), self.R(i.rn, i)
            e = {"qadd": f"sat_add(cpu, {rm}, {rn})", "qsub": f"sat_sub(cpu, {rm}, {rn})",
                 "qdadd": f"sat_add(cpu, {rm}, sat_add(cpu, {rn}, {rn}))",
                 "qdsub": f"sat_sub(cpu, {rm}, sat_add(cpu, {rn}, {rn}))"}[i.op]
            return [f"R({i.rd}) = {e};"]
        if k == "mrs":
            return [f"R({i.rd}) = rt_mrs(cpu, {i.y});"]
        if k == "msr":
            v = hx(i.op2.value) if i.op2 else self.R(i.rm, i)
            return [f"R(15) = {hx(i.next | self.tb)}; rt_msr(cpu, {i.y}, {i.x}, {v});"]
        if k in ("mcr", "mrc"):
            reg = (i.x << 12) | (i.rn << 8) | (i.rm << 4) | i.y
            if k == "mcr":
                return [f"R(15) = {hx(i.next | self.tb)}; rt_mcr(cpu, {i.imm}, {hx(reg)}, {self.R(i.rd, i)});"]
            return [f"R({i.rd}) = rt_mrc(cpu, {i.imm}, {hx(reg)});"]
        if k == "swp":
            rd8 = "RD8" if i.width == 1 else "RD32"
            wr = "WR8" if i.width == 1 else "WR32"
            return [f"{{ uint32_t ad = {self.R(i.rn, i)}, v = {self.R(i.rm, i)}; uint32_t t = {rd8}(cpu, ad); "
                    f"{wr}(cpu, ad, v); R({i.rd}) = t; }}"]
        if k == "nop":
            return []
        return [f"rt_undefined(cpu, {hx(i.addr)}); return;"]

    def dp(self, i: Insn, need: int) -> list[str]:
        op = i.op
        arith = op in DP_ARITH
        want_sc = bool(need & FC) and not arith
        b, sc = self.op2(i, want_sc)
        decl = []
        if i.rn >= 0:
            decl.append(f"uint32_t a = {self.R(i.rn, i)};")
        decl.append(f"uint32_t b = {b};")
        if op in ("adc", "sbc", "rsc"):
            decl.append("uint32_t cin = cpu->c;")
        if want_sc and sc is not None:
            decl.append(f"uint32_t sc = {sc};")
        decl.append(f"uint32_t res = {DP_EXPR[op]};")
        fl = []
        if need & FN:
            fl.append("cpu->n = res >> 31;")
        if need & FZ:
            fl.append("cpu->z = res == 0;")
        if need & FC:
            if not arith:
                if sc is not None:
                    fl.append("cpu->c = sc;")
            else:
                fl.append("cpu->c = " + {
                    "add": "res < a", "cmn": "res < a",
                    "adc": "((uint64_t)a + b + cin) >> 32",
                    "sub": "a >= b", "cmp": "a >= b", "rsb": "b >= a",
                    "sbc": "(uint64_t)a >= (uint64_t)b + 1 - cin",
                    "rsc": "(uint64_t)b >= (uint64_t)a + 1 - cin"}[op] + ";")
        if need & FV and arith:
            fl.append("cpu->v = " + {
                "add": "((a ^ res) & (b ^ res)) >> 31", "cmn": "((a ^ res) & (b ^ res)) >> 31",
                "adc": "((a ^ res) & (b ^ res)) >> 31",
                "sub": "((a ^ b) & (a ^ res)) >> 31", "cmp": "((a ^ b) & (a ^ res)) >> 31",
                "sbc": "((a ^ b) & (a ^ res)) >> 31",
                "rsb": "((b ^ a) & (b ^ res)) >> 31", "rsc": "((b ^ a) & (b ^ res)) >> 31"}[op] + ";")

        if i.rd == 15:
            if i.s:
                return ["{"] + ["    " + l for l in decl] + \
                       ["    rt_exception_return(cpu, res); return;", "}"]
            if i.addr in self.fc.tables:
                return ["{"] + ["    " + l for l in decl] + ["    jt = res & ~1u; goto dispatch;", "}"]
            t = "(res & ~1u) | 1u" if self.thumb else "res & ~3u"
            return ["{"] + ["    " + l for l in decl] + ["    " + l for l in self.dyn_jump(t, i)] + ["}"]

        assign = [] if i.rd < 0 else [f"R({i.rd}) = res;"]
        # Simple, flag-less forms read better as one line.
        if not fl and i.rd >= 0 and op not in ("adc", "sbc", "rsc"):
            a = self.R(i.rn, i) if i.rn >= 0 else None
            expr = DP_EXPR[op].replace("a", "A_").replace("b", "B_")
            expr = expr.replace("A_", f"({a})" if a else "").replace("B_", f"({b})")
            if op == "mov":
                expr = b
            return [f"R({i.rd}) = {expr};"]
        if not fl and i.rd < 0:
            return []
        return ["{ " + " ".join(decl + fl + assign) + " }"]

    def addr_expr(self, i: Insn) -> tuple[str, str]:
        """(address used for the access, new base value)."""
        base = self.R(i.rn, i)
        if i.op2.kind == "imm":
            off = hx(i.op2.value)
        else:
            off, _ = self.op2(i, False)
        new = f"bs {'+' if i.up else '-'} {off}"
        return ("bs" if not i.pre else new), new

    def mem(self, i: Insn) -> list[str]:
        if i.load and i.rn == 15 and i.op2.kind == "imm" and i.pre and not i.wb:
            ea = i.pc + i.op2.value if i.up else i.pc - i.op2.value
            if self.f.addr <= ea < self.f.end and ea + i.width <= self.f.end and i.width in (1, 2, 4):
                raw = self.m.u32(ea & ~3) if i.width == 4 and not ea & 3 else None
                if i.width == 2:
                    raw = self.m.u16(ea)
                    raw = (raw ^ 0x8000) - 0x8000 if i.signed else raw
                elif i.width == 1:
                    raw = self.m.data[ea - self.m.base]
                    raw = (raw ^ 0x80) - 0x80 if i.signed else raw
                if raw is not None:
                    if i.rd == 15:
                        return ["{"] + ["    " + l for l in self.dyn_jump(hx(raw), i)] + ["}"]
                    return [f"R({i.rd}) = {hx(raw)};"]
        ad, new = self.addr_expr(i)
        lines = [f"uint32_t bs = {self.R(i.rn, i)};", f"uint32_t ad = {ad};"]
        if i.width == 8:
            if i.load:
                lines += ["uint32_t v0 = RD32(cpu, ad), v1 = RD32(cpu, ad + 4);"]
            else:
                lines += [f"WR32(cpu, ad, {self.R(i.rd, i)}); WR32(cpu, ad + 4, {self.R(i.rd + 1, i)});"]
        elif i.load:
            rd = {4: "rd32_rot(cpu, ad)", 2: "RD16(cpu, ad & ~1u)", 1: "RD8(cpu, ad)"}[i.width]
            if i.signed:
                rd = f"(uint32_t)(int32_t)(int{8 * i.width}_t){rd}"
            lines.append(f"uint32_t v = {rd};")
        else:
            val = hx(i.addr + 12) if i.rd == 15 else self.R(i.rd, i)
            wr = {4: "WR32(cpu, ad & ~3u", 2: "WR16(cpu, ad & ~1u", 1: "WR8(cpu, ad"}[i.width]
            lines.append(f"{wr}, {val});")
        if i.wb and i.rn != 15:
            lines.append(f"R({i.rn}) = {new};")
        if i.load:
            if i.width == 8:
                lines.append(f"R({i.rd}) = v0; R({i.rd + 1}) = v1;")
            elif i.rd == 15:
                return ["{"] + ["    " + l for l in lines] + ["    " + l for l in self.dyn_jump("v", i)] + ["}"]
            else:
                lines.append(f"R({i.rd}) = v;")
        return ["{ " + " ".join(lines) + " }"]

    def block(self, i: Insn) -> list[str]:
        regs = [r for r in range(16) if i.regs >> r & 1]
        n = len(regs)
        if i.user and not (i.load and 15 in regs):
            return [f"rt_undefined(cpu, {hx(i.addr)}); return; /* user-bank ldm/stm */"]
        base = self.R(i.rn, i)
        start = {(True, True): "bs + 4u", (False, True): "bs", (True, False): f"bs - {4 * n}u",
                 (False, False): f"bs - {4 * n - 4}u"}[(i.pre, i.up)]
        new = f"bs {'+' if i.up else '-'} {4 * n}u"
        lines = [f"uint32_t bs = {base};", f"uint32_t ad = {start};"]
        if i.load:
            for k, r in enumerate(regs):
                lines.append(f"uint32_t v{r} = RD32(cpu, ad + {4 * k}u);")
            if i.wb:
                lines.append(f"R({i.rn}) = {new};")
            for r in regs:
                if r != 15:
                    lines.append(f"R({r}) = v{r};")
            out = ["{"] + ["    " + l for l in lines]
            if 15 in regs:
                if i.user:
                    out.append("    rt_exception_return(cpu, v15); return;")
                else:
                    out += ["    " + l for l in self.dyn_jump("v15", i)]
            return out + ["}"]
        for k, r in enumerate(regs):
            val = hx(i.addr + 12) if r == 15 else ("bs" if r == i.rn else f"R({r})")
            lines.append(f"WR32(cpu, ad + {4 * k}u, {val});")
        if i.wb:
            lines.append(f"R({i.rn}) = {new};")
        return ["{ " + " ".join(lines) + " }"]

    def mul(self, i: Insn, need: int) -> list[str]:
        e = f"{self.R(i.rm, i)} * {self.R(i.rs, i)}"
        if i.op == "mla":
            e += f" + {self.R(i.ra, i)}"
        lines = [f"uint32_t res = {e};"]
        if need & FN:
            lines.append("cpu->n = res >> 31;")
        if need & FZ:
            lines.append("cpu->z = res == 0;")
        lines.append(f"R({i.rd}) = res;")
        return ["{ " + " ".join(lines) + " }"]

    def mull(self, i: Insn, need: int) -> list[str]:
        signed = i.op[0] == "s"
        rm, rs = self.R(i.rm, i), self.R(i.rs, i)
        if signed:
            e = f"(uint64_t)((int64_t)(int32_t){rm} * (int64_t)(int32_t){rs})"
        else:
            e = f"(uint64_t){rm} * (uint64_t){rs}"
        if i.op.endswith("mlal"):
            e += f" + (((uint64_t)R({i.rd}) << 32) | R({i.ra}))"
        lines = [f"uint64_t res = {e};"]
        if need & FN:
            lines.append("cpu->n = (uint32_t)(res >> 63);")
        if need & FZ:
            lines.append("cpu->z = res == 0;")
        lines.append(f"R({i.ra}) = (uint32_t)res; R({i.rd}) = (uint32_t)(res >> 32);")
        return ["{ " + " ".join(lines) + " }"]

    def smul16(self, i: Insn) -> list[str]:
        rm, rs = self.R(i.rm, i), self.R(i.rs, i)
        if i.op == "smul":
            return [f"R({i.rd}) = (uint32_t)(HALF({rm}, {i.x}) * HALF({rs}, {i.y}));"]
        if i.op == "smla":
            return [f"R({i.rd}) = add_q(cpu, (uint32_t)(HALF({rm}, {i.x}) * HALF({rs}, {i.y})), {self.R(i.ra, i)});"]
        if i.op == "smulw":
            return [f"R({i.rd}) = (uint32_t)(((int64_t)(int32_t){rm} * HALF({rs}, {i.y})) >> 16);"]
        if i.op == "smlaw":
            return [f"R({i.rd}) = add_q(cpu, (uint32_t)(((int64_t)(int32_t){rm} * HALF({rs}, {i.y})) >> 16), "
                    f"{self.R(i.ra, i)});"]
        # smlal<x><y>: RdHi:RdLo += product
        return [f"{{ uint64_t acc = ((uint64_t)R({i.rd}) << 32) | R({i.ra}); "
                f"acc += (uint64_t)(int64_t)(HALF({rm}, {i.x}) * HALF({rs}, {i.y})); "
                f"R({i.ra}) = (uint32_t)acc; R({i.rd}) = (uint32_t)(acc >> 32); }}"]
