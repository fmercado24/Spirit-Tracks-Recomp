/* Interface between the generated code (gen/ *.c files) and the runtime.
 *
 * Every function of the game becomes `void f_<module>_<addr>(CPU *cpu)`.
 * The ARM9 register file lives in CPU; memory goes through RD/WR, which take a
 * fast path through a page table for RAM and fall back to the runtime for I/O. */
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct CPU {
    uint32_t r[16];
    uint32_t n, z, c, v, q;    /* condition flags, each 0 or 1 */
    uint32_t cpsr;             /* mode, I, F, T bits; flag bits are kept in n..q */
    uint32_t spsr;             /* SPSR of the current mode */
    int64_t  cycles;           /* ARM9 time consumed (approximate cycles) */
    int64_t  cycle_limit;      /* generated code calls rt_poll() when cycles >= limit */
} CPU;

typedef void (*RFunc)(CPU *cpu);

#define R(n) (cpu->r[n])
#define CYC(n) (cpu->cycles += (n))
/* Back-edge check: out of time or IRQ pending. r15 tells the runtime where the
 * game is (the loop head), which is also what a thread switch saves as its PC. */
#define POLL(pc) do { if (__builtin_expect(cpu->cycles >= cpu->cycle_limit, 0)) { \
    cpu->r[15] = (pc); rt_poll(cpu); } } while (0)

/* ---- runtime entry points used by generated code ---------------------------------- */
void rt_poll(CPU *cpu);                                   /* time slice over or IRQ pending */
void rt_call(CPU *cpu, uint32_t addr);                    /* call by address (bit 0 = Thumb) */
void rt_bad_jump(CPU *cpu, uint32_t target, uint32_t func);
void rt_undefined(CPU *cpu, uint32_t addr);
void rt_swi(CPU *cpu, uint32_t num);
uint32_t rt_mrs(CPU *cpu, int spsr);
void rt_msr(CPU *cpu, int spsr, uint32_t mask, uint32_t value);
void rt_mcr(CPU *cpu, uint32_t cp, uint32_t reg, uint32_t value);
uint32_t rt_mrc(CPU *cpu, uint32_t cp, uint32_t reg);
void rt_exception_return(CPU *cpu, uint32_t target);
void rt_interpret(CPU *cpu, uint32_t addr);               /* run code from RAM (DS Protect) */
void rt_dsprot(CPU *cpu, int legit);                      /* DS Protect check: result on retail hw */

/* ---- gameplay hooks (tools/recomp/hooks.py puts the calls, runtime/gameplay.cpp) ----- */
uint32_t rt_link_speed(uint32_t speed);                   /* Link's speed under the player's control */
void rt_main_loop(CPU *cpu);                              /* the game's main loop, each frame (cheats) */
void rt_g3d_draw(CPU *cpu, RFunc orig);                   /* NNS_G3dDraw, wrapped (tools/recomp/hooks.py: WRAPS) */
void rt_dma_check(CPU *cpu, RFunc orig);                  /* MIi_CheckAnotherAutoDMA, wrapped (machine.cpp) */

uint32_t rt_rd32(CPU *cpu, uint32_t a);
uint32_t rt_rd16(CPU *cpu, uint32_t a);
uint32_t rt_rd8(CPU *cpu, uint32_t a);
void rt_wr32(CPU *cpu, uint32_t a, uint32_t v);
void rt_wr16(CPU *cpu, uint32_t a, uint32_t v);
void rt_wr8(CPU *cpu, uint32_t a, uint32_t v);

/* 4 KiB pages; NULL means "ask the runtime" (I/O, VRAM, unmapped). */
extern uint8_t *rt_page_r[1u << 20];
extern uint8_t *rt_page_w[1u << 20];

static inline uint32_t RD32(CPU *cpu, uint32_t a) {
    uint8_t *p = rt_page_r[a >> 12];
    if (__builtin_expect(p != 0 && (a & 3) == 0, 1)) { uint32_t v; memcpy(&v, p + (a & 0xFFF), 4); return v; }
    return rt_rd32(cpu, a);
}
static inline uint32_t RD16(CPU *cpu, uint32_t a) {
    uint8_t *p = rt_page_r[a >> 12];
    if (__builtin_expect(p != 0, 1)) { uint16_t v; memcpy(&v, p + (a & 0xFFE), 2); return v; }
    return rt_rd16(cpu, a);
}
static inline uint32_t RD8(CPU *cpu, uint32_t a) {
    uint8_t *p = rt_page_r[a >> 12];
    if (__builtin_expect(p != 0, 1)) return p[a & 0xFFF];
    return rt_rd8(cpu, a);
}
static inline void WR32(CPU *cpu, uint32_t a, uint32_t v) {
    uint8_t *p = rt_page_w[a >> 12];
    if (__builtin_expect(p != 0, 1)) { memcpy(p + (a & 0xFFC), &v, 4); return; }
    rt_wr32(cpu, a, v);
}
static inline void WR16(CPU *cpu, uint32_t a, uint32_t v) {
    uint8_t *p = rt_page_w[a >> 12];
    if (__builtin_expect(p != 0, 1)) { uint16_t h = (uint16_t)v; memcpy(p + (a & 0xFFE), &h, 2); return; }
    rt_wr16(cpu, a, v);
}
static inline void WR8(CPU *cpu, uint32_t a, uint32_t v) {
    uint8_t *p = rt_page_w[a >> 12];
    if (__builtin_expect(p != 0, 1)) { p[a & 0xFFF] = (uint8_t)v; return; }
    rt_wr8(cpu, a, v);
}

/* LDR from an unaligned address rotates the aligned word (ARMv5). */
static inline uint32_t rd32_rot(CPU *cpu, uint32_t a) {
    uint32_t v = RD32(cpu, a & ~3u);
    return (a & 3) ? (v >> ((a & 3) * 8)) | (v << (32 - (a & 3) * 8)) : v;
}

/* ---- function tables emitted into gen/dispatch.c ------------------------------------- */
/* addr bit 0 = Thumb; sig = first 16 bytes of the code, to tell overlays apart */
typedef struct { uint32_t addr; RFunc fn; uint32_t sig[4]; } RFuncEntry;
typedef struct {
    const char *name;
    int ov_id;                       /* -1 for main / itcm / dtcm */
    uint32_t start, end;             /* code + data as loaded (no .bss) */
    const RFuncEntry *funcs;         /* sorted by address */
    uint32_t count;
} RModule;

/* Places in the game the runtime uses: each one's name, the module it is in and its
 * address in the European version (BKIP). The recompiler writes every version's own
 * into its RProgram (tools/recomp/main.py, with tools/recomp/regions.py's map). What is
 * in the DTCM (0x027e....) is at the same address in every version: the runtime keeps
 * those itself. */
#define RT_GAME_ADDRS(X) \
    X(entry, main, 0x02000800)                 /* _start */ \
    X(os_save_context_pc4, main, 0x02027168)   /* the pc + 4 that OS_SaveContext stores */ \
    X(cp_save_context, main, 0x0202e530)       /* CP_SaveContext (divider / sqrt state) */ \
    X(cp_restore_context, main, 0x0202e570)    /* CPi_RestoreContext */ \
    X(pool_irq_thread_queue, itcm, 0x01ffbf14) /* literal: &OSi_IrqThreadQueue */ \
    X(pool_thread_info, itcm, 0x01ffbf18)      /* literal: &OSi_ThreadInfo */ \
    X(ge_flush, itcm, 0x01ff8d38)              /* NNS_G3dGeFlushBuffer (coop.cpp) */ \
    X(saved_courses, ov000, 0x020b62a8)        /* cheats.cpp */ \
    X(max_health_add, ov000, 0x0208a318) \
    X(health_add, ov000, 0x0208a2c4) \
    X(hud_item, ov024, 0x020cd458) \
    X(hud_manager, ov024, 0x020d8698) \
    X(adventure_vtable, ov024, 0x020d7c18)     /* padtouch.cpp */ \
    X(profile_derived1_part, ov000, 0x02097944) \
    X(course_kinds, ov000, 0x020b21c4) \
    X(train_gear, ov026, 0x0214194c)

typedef struct {
#define RT_FIELD(name, module, eur) uint32_t name;
    RT_GAME_ADDRS(RT_FIELD)
#undef RT_FIELD
} RGameAddrs;

/* One version of the game, recompiled (gen/<id>/dispatch.c). */
typedef struct RProgram {
    const char *id;                  /* eur, usa */
    const char *gamecode;            /* BKIP, BKIE */
    const char *name;                /* Europa, Estados Unidos */
    uint32_t header_crc;             /* the ROM header's CRC-16: how its ROM is recognised */
    uint32_t languages;              /* bit n: DS language n (1 English ... 5 Spanish) */
    uint32_t rom_crc;                /* CRC-32 of the whole ROM (the known dump) */
    uint32_t code_crc;               /* CRC-32 of its code (tools/ndsrom.py code_crc32) */
    const RModule *modules;
    uint32_t module_count;
    RGameAddrs addrs;
} RProgram;
/* the versions in this program (CMake writes the list), NULL at the end */
extern const RProgram *const rt_programs[];

/* ---- ALU helpers -------------------------------------------------------------------- */
static inline uint32_t ror32(uint32_t v, uint32_t s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }
static inline uint32_t clz32(uint32_t v) { return v ? (uint32_t)__builtin_clz(v) : 32; }

/* Shifts by a register (amount = low byte of Rs) and their carry-out. */
static inline uint32_t shl_r(uint32_t v, uint32_t s) { s &= 0xFF; return s >= 32 ? 0 : v << s; }
static inline uint32_t shr_r(uint32_t v, uint32_t s) { s &= 0xFF; return s >= 32 ? 0 : v >> s; }
static inline uint32_t sar_r(uint32_t v, uint32_t s) { s &= 0xFF; return (uint32_t)((int32_t)v >> (s >= 32 ? 31 : s)); }
static inline uint32_t ror_r(uint32_t v, uint32_t s) { return ror32(v, s & 0xFF); }
static inline uint32_t shl_rc(uint32_t v, uint32_t s, uint32_t c) {
    s &= 0xFF; return s == 0 ? c : s < 32 ? (v >> (32 - s)) & 1 : s == 32 ? (v & 1) : 0;
}
static inline uint32_t shr_rc(uint32_t v, uint32_t s, uint32_t c) {
    s &= 0xFF; return s == 0 ? c : s < 32 ? (v >> (s - 1)) & 1 : s == 32 ? (v >> 31) : 0;
}
static inline uint32_t sar_rc(uint32_t v, uint32_t s, uint32_t c) {
    s &= 0xFF; return s == 0 ? c : s < 32 ? (v >> (s - 1)) & 1 : (v >> 31);
}
static inline uint32_t ror_rc(uint32_t v, uint32_t s, uint32_t c) {
    s &= 0xFF; if (s == 0) return c; s &= 31; return s == 0 ? (v >> 31) : (v >> (s - 1)) & 1;
}

/* Saturating arithmetic (QADD family); sets the sticky Q flag. */
static inline uint32_t sat_add(CPU *cpu, uint32_t a, uint32_t b) {
    int64_t r = (int64_t)(int32_t)a + (int32_t)b;
    if (r > INT32_MAX) { cpu->q = 1; return INT32_MAX; }
    if (r < INT32_MIN) { cpu->q = 1; return (uint32_t)INT32_MIN; }
    return (uint32_t)r;
}
static inline uint32_t sat_sub(CPU *cpu, uint32_t a, uint32_t b) {
    int64_t r = (int64_t)(int32_t)a - (int32_t)b;
    if (r > INT32_MAX) { cpu->q = 1; return INT32_MAX; }
    if (r < INT32_MIN) { cpu->q = 1; return (uint32_t)INT32_MIN; }
    return (uint32_t)r;
}
/* Signed add for SMLA<x><y>/SMLAW<y>: wraps, but sets Q on overflow. */
static inline uint32_t add_q(CPU *cpu, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    if (((a ^ r) & (b ^ r)) >> 31) cpu->q = 1;
    return r;
}
#define HALF(v, top) ((int32_t)(int16_t)((top) ? ((v) >> 16) : (v)))
