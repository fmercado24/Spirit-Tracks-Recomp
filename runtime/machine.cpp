// ARM9 state, memory map, and the loop that keeps melonDS's hardware in step with
// the recompiled game code. The game is the main program: it runs until its time
// slice is used up (POLL) or it touches hardware, then Machine::Sync runs every
// other component (ARM7, timers, GPU, DMA, scheduled events) up to the same time.
#include "machine.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifndef _WIN32
#include <dlfcn.h>
#endif

#include "DMA.h"
#include "GPU.h"
#include "GPU3D.h"
#include "SPU.h"
#include "i18n.h"

using namespace melonDS;

extern "C" {
uint8_t *rt_page_r[1u << 20];
uint8_t *rt_page_w[1u << 20];
}

namespace rt {

Machine *M;
CPU g_cpu;

// ---------------------------------------------------------------------------- registers

namespace {
enum { B_USR, B_FIQ, B_IRQ, B_SVC, B_ABT, B_UND, B_COUNT };
uint32_t bank_r13[B_COUNT], bank_r14[B_COUNT], bank_spsr[B_COUNT];
uint32_t usr_r8_12[5], fiq_r8_12[5];

int bank_of(uint32_t mode) {
    switch (mode & 0x1F) {
    case 0x11: return B_FIQ;
    case 0x12: return B_IRQ;
    case 0x13: return B_SVC;
    case 0x17: return B_ABT;
    case 0x1B: return B_UND;
    default: return B_USR;   // user (0x10) and system (0x1F) share one bank
    }
}

uint32_t irq_sp_base;   // IRQ-mode sp before the BIOS frame of the outermost IRQ
}  // namespace

uint32_t cpsr_full(const CPU *cpu) {
    return (cpu->n << 31) | (cpu->z << 30) | (cpu->c << 29) | (cpu->v << 28) | (cpu->q << 27) |
           (cpu->cpsr & 0xFF);
}

void set_mode(CPU *cpu, uint32_t mode) {
    int ob = bank_of(cpu->cpsr), nb = bank_of(mode);
    if (ob != nb) {
        bank_r13[ob] = cpu->r[13];
        bank_r14[ob] = cpu->r[14];
        bank_spsr[ob] = cpu->spsr;
        if (ob == B_FIQ) {
            memcpy(fiq_r8_12, &cpu->r[8], sizeof fiq_r8_12);
            memcpy(&cpu->r[8], usr_r8_12, sizeof usr_r8_12);
        }
        if (nb == B_FIQ) {
            memcpy(usr_r8_12, &cpu->r[8], sizeof usr_r8_12);
            memcpy(&cpu->r[8], fiq_r8_12, sizeof fiq_r8_12);
        }
        cpu->r[13] = bank_r13[nb];
        cpu->r[14] = bank_r14[nb];
        cpu->spsr = bank_spsr[nb];
    }
    cpu->cpsr = (cpu->cpsr & ~0x1Fu) | (mode & 0x1F);
}

void set_cpsr_full(CPU *cpu, uint32_t v) {
    cpu->n = v >> 31;
    cpu->z = (v >> 30) & 1;
    cpu->c = (v >> 29) & 1;
    cpu->v = (v >> 28) & 1;
    cpu->q = (v >> 27) & 1;
    set_mode(cpu, v & 0x1F);
    cpu->cpsr = v & 0xFF;
}

uint32_t &banked_r13(uint32_t mode) {
    int b = bank_of(mode);
    return b == bank_of(g_cpu.cpsr) ? g_cpu.r[13] : bank_r13[b];
}
uint32_t &banked_r14(uint32_t mode) {
    int b = bank_of(mode);
    return b == bank_of(g_cpu.cpsr) ? g_cpu.r[14] : bank_r14[b];
}
uint32_t &banked_spsr(uint32_t mode) {
    int b = bank_of(mode);
    return b == bank_of(g_cpu.cpsr) ? g_cpu.spsr : bank_spsr[b];
}

uint32_t irq_stack_base() { return irq_sp_base; }

void import_arm9_state(CPU *cpu) {
    ARMv5 &a = M->ARM9;
    memset(cpu, 0, sizeof *cpu);
    memcpy(cpu->r, a.R, sizeof cpu->r);
    cpu->cpsr = a.CPSR & 0xFF;
    cpu->n = a.CPSR >> 31;
    cpu->z = (a.CPSR >> 30) & 1;
    cpu->c = (a.CPSR >> 29) & 1;
    cpu->v = (a.CPSR >> 28) & 1;
    bank_r13[B_SVC] = a.R_SVC[0]; bank_r14[B_SVC] = a.R_SVC[1]; bank_spsr[B_SVC] = a.R_SVC[2];
    bank_r13[B_IRQ] = a.R_IRQ[0]; bank_r14[B_IRQ] = a.R_IRQ[1]; bank_spsr[B_IRQ] = a.R_IRQ[2];
    bank_r13[B_ABT] = a.R_ABT[0]; bank_r14[B_ABT] = a.R_ABT[1]; bank_spsr[B_ABT] = a.R_ABT[2];
    bank_r13[B_UND] = a.R_UND[0]; bank_r14[B_UND] = a.R_UND[1]; bank_spsr[B_UND] = a.R_UND[2];
    memcpy(fiq_r8_12, a.R_FIQ, sizeof fiq_r8_12);
    bank_r13[B_FIQ] = a.R_FIQ[5]; bank_r14[B_FIQ] = a.R_FIQ[6]; bank_spsr[B_FIQ] = a.R_FIQ[7];
    int cur = bank_of(cpu->cpsr);
    cpu->spsr = bank_spsr[cur];
    cpu->cycles = (int64_t)M->ARM9Timestamp;
    cpu->cycle_limit = (int64_t)M->ARM9Target;
}

// ---------------------------------------------------------------------------- memory

// The NitroSDK's shared work area at the top of main RAM, where the ARM7 leaves things for
// the ARM9. Reads of this page go through rt_rd*, which first bring the ARM7 (and the rest
// of the system) up to the ARM9's time.
//
// Among those things is the VBlank count (0x027ffc3c), which the ARM7 increments in its
// own VBlank handler, 350-1100 of its cycles after the VBlank. Game::Run (0x02013394) wakes
// up from the same VBlank and compares that count with the frame it started at, to wait
// for its 2 VBlanks a frame in adventure mode. On the console the ARM9's way back from the
// interrupt (BIOS, the game's handler, a thread switch, from main RAM) is slower than the
// ARM7, so the count is up to date. The recompiled ARM9 got there in ~300 cycles, read the
// old count, waited one VBlank too many, and the game ran at 20 frames a second instead of
// 30: Link, enemies, everything at 2/3 of their speed. So a read of the count in VBlank,
// before the ARM7 has counted that VBlank, waits for it (16 scanlines at most).
constexpr uint32_t kSharedPage = 0x027ff;
constexpr uint32_t kVBlankCount = 0x027ffc3c;
constexpr uint64_t kCountWait = 16 * 2130 * 2;   // ARM9 cycles: 16 scanlines

namespace {
uint64_t g_vblank_at;             // ARM9 time of the last VBlank (start of line 192)
uint32_t g_count_before;          // the ARM7's VBlank count just before it
uint16_t g_last_vcount;

uint32_t vblank_count() {
    uint32_t v;
    memcpy(&v, M->MainRAM + (kVBlankCount & M->MainRAMMask), 4);
    return v;
}
}  // namespace

void map_memory() {
    memset(rt_page_r, 0, sizeof rt_page_r);
    memset(rt_page_w, 0, sizeof rt_page_w);

    for (uint32_t a = 0x02000000; a < 0x03000000; a += 0x1000) {
        uint8_t *p = M->MainRAM + (a & M->MainRAMMask);
        rt_page_r[a >> 12] = rt_page_w[a >> 12] = p;
    }

    ARMv5 &a9 = M->ARM9;
    if (a9.DTCMMask != 0) {
        uint64_t size = (uint64_t)(~a9.DTCMMask) + 1;
        for (uint64_t off = 0; off < size; off += 0x1000) {
            uint32_t a = a9.DTCMBase + (uint32_t)off;
            rt_page_r[a >> 12] = rt_page_w[a >> 12] = a9.DTCM + (off & (DTCMPhysicalSize - 1));
        }
    }
    // ITCM wins over DTCM, as in ARMv5::DataRead*
    for (uint64_t a = 0; a < a9.ITCMSize && a < 0x100000000ull; a += 0x1000)
        rt_page_r[a >> 12] = rt_page_w[a >> 12] = a9.ITCM + (a & (ITCMPhysicalSize - 1));

    rt_page_r[0xFFFF0] = const_cast<uint8_t *>(M->BIOS9());
    rt_page_r[kSharedPage] = nullptr;   // read through rt_rd*: see above
}

// ---------------------------------------------------------------------------- debug: write watch

// ST_WATCH="addr:bytes,..." (up to 4 ranges), from frame ST_WATCH_FROM for ST_WATCH_FRAMES
// frames (2): every write the game makes there is printed with the frame, scanline, ARM9
// time and the host code that made it, as an offset into the executable (map it to
// f_<module>_<addr> with nm). Meanwhile the writes to those 4 KiB pages go through rt_wr*,
// which write the page themselves (DTCM is not on the bus); I/O writes go on as usual.
namespace {
constexpr int kWatchMax = 4;
struct WatchRange {
    uint32_t lo = 0, hi = 0;
    uint8_t *backing = nullptr;
};
struct {
    WatchRange r[kWatchMax];
    int n = 0;
    bool armed = false;
    uint32_t from = 0, frames = 2;
} g_watch;

inline int watch_page(uint32_t a) {
    if (__builtin_expect(!g_watch.armed, 1)) return -1;
    for (int i = 0; i < g_watch.n; i++)
        if ((a >> 12) == (g_watch.r[i].lo >> 12)) return i;
    return -1;
}
}  // namespace

void watch_setup() {
    const char *v = getenv("ST_WATCH");
    if (!v) return;
    for (const char *p = v; *p && g_watch.n < kWatchMax;) {
        unsigned lo = 0, n = 4;
        int used = 0;
        if (sscanf(p, "%x%n", &lo, &used) < 1) break;
        p += used;
        if (*p == ':') {
            p++;
            if (sscanf(p, "%u%n", &n, &used) < 1) break;
            p += used;
        }
        g_watch.r[g_watch.n].lo = lo;
        g_watch.r[g_watch.n].hi = lo + std::max(n, 1u);
        fprintf(stderr, "[watch] %08x..%08x\n", lo, lo + std::max(n, 1u));
        g_watch.n++;
        if (*p == ',') p++;
    }
    if (const char *f = getenv("ST_WATCH_FROM")) g_watch.from = (uint32_t)atoi(f);
    if (const char *f = getenv("ST_WATCH_FRAMES")) g_watch.frames = (uint32_t)atoi(f);
    fprintf(stderr, "[watch] from frame %u for %u frames\n", g_watch.from, g_watch.frames);
}

namespace {
void watch_frame(uint32_t frame) {
    if (frame == g_watch.from && !g_watch.armed) {
        for (int i = 0; i < g_watch.n; i++) {
            WatchRange &w = g_watch.r[i];
            w.backing = rt_page_w[w.lo >> 12];   // none for I/O: the write goes on to the hardware
            rt_page_w[w.lo >> 12] = nullptr;
        }
        g_watch.armed = true;
    } else if (frame == g_watch.from + g_watch.frames && g_watch.armed) {
        for (int i = 0; i < g_watch.n; i++)
            if (g_watch.r[i].backing) rt_page_w[g_watch.r[i].lo >> 12] = g_watch.r[i].backing;
        g_watch.armed = false;
    }
    if (g_watch.armed) fprintf(stderr, "[watch] --- frame %u\n", frame);
}

// true: written (RAM, TCM); false: the caller goes on (I/O)
bool watch_write(CPU *cpu, int i, uint32_t a, uint32_t v, int size, void *host) {
    const WatchRange &w = g_watch.r[i];
    if (w.backing) memcpy(w.backing + (a & 0xFFF), &v, (size_t)size);
    for (int k = 0; k < g_watch.n; k++) {
        const WatchRange &x = g_watch.r[k];
        if (a + (uint32_t)size <= x.lo || a >= x.hi) continue;
        uintptr_t off = (uintptr_t)host;
#ifndef _WIN32
        Dl_info info;
        if (dladdr(host, &info) && info.dli_fbase) off -= (uintptr_t)info.dli_fbase;
#endif
        fprintf(stderr, "[watch] f%u v%u c%lld: %08x <- %0*x  host +%#lx  lr %08x  r0-r12 sp", M->NumFrames,
                M->GPU.VCount, (long long)cpu->cycles, a, size * 2,
                size == 4 ? v : size == 2 ? (v & 0xFFFF) : (v & 0xFF), (unsigned long)off, cpu->r[14]);
        for (int r = 0; r < 14; r++) fprintf(stderr, " %08x", cpu->r[r]);
        fputc('\n', stderr);
        break;
    }
    return w.backing != nullptr;
}
}  // namespace

bool watch_armed() { return g_watch.armed; }

void watch_event(const char *what, uint32_t x) {
    uint32_t count;
    memcpy(&count, M->MainRAM + (0x027ffc3c & M->MainRAMMask), 4);
    fprintf(stderr, "[watch] f%u v%u c%lld (ARM7 %lld) vblank count %u: %s %x\n", M->NumFrames, M->GPU.VCount,
            (long long)g_cpu.cycles, (long long)M->ARM7Timestamp, count, what, x);
}

// After an access to hardware: a DMA or a full GX FIFO stops the ARM9, a newly
// scheduled event may come before the current slice ends, and an IRQ may be pending.
static void after_io(CPU *cpu) {
    if (M->ARM9.Halted == 2) M->ARM9.Halted = 0;
    if (M->CPUStop & (CPUStop_DMA9 | CPUStop_GXStall)) {
        M->Sync(cpu);
    } else if ((int64_t)M->ARM9Target < cpu->cycle_limit) {
        cpu->cycle_limit = (int64_t)M->ARM9Target;
    }
    if (M->ARM9.IRQ) cpu->cycle_limit = cpu->cycles;   // taken at the next poll point
}

// A read of the shared work area: the ARM7 first runs up to the ARM9's time (and for the
// VBlank count, until it has counted this VBlank: see kVBlankCount).
static void catch_up(CPU *cpu, uint32_t a) {
    if ((a >> 12) != kSharedPage) return;
    M->Sync(cpu);
    if ((a & ~3u) != kVBlankCount) return;
    while (M->GPU.VCount >= 192 && vblank_count() == g_count_before &&
           (uint64_t)cpu->cycles < g_vblank_at + kCountWait) {
        cpu->cycles += 128;   // the ARM9 is still on its way back from the interrupt
        M->Sync(cpu);
    }
    if (watch_armed()) watch_event("VBlank count read", vblank_count());
}

extern "C" uint32_t rt_rd32(CPU *cpu, uint32_t a) {
    a &= ~3u;
    if (uint8_t *p = rt_page_r[a >> 12]) { uint32_t v; memcpy(&v, p + (a & 0xFFF), 4); return v; }
    catch_up(cpu, a);
    uint32_t v = M->ARM9Read32(a);
    after_io(cpu);
    return v;
}
extern "C" uint32_t rt_rd16(CPU *cpu, uint32_t a) {
    a &= ~1u;
    catch_up(cpu, a);
    uint32_t v = M->ARM9Read16(a);
    after_io(cpu);
    return v;
}
extern "C" uint32_t rt_rd8(CPU *cpu, uint32_t a) {
    catch_up(cpu, a);
    uint32_t v = M->ARM9Read8(a);
    after_io(cpu);
    return v;
}
extern "C" void rt_wr32(CPU *cpu, uint32_t a, uint32_t v) {
    a &= ~3u;
    if (int w = watch_page(a); __builtin_expect(w >= 0, 0) && watch_write(cpu, w, a, v, 4, __builtin_return_address(0)))
        return;
    if (uint8_t *p = rt_page_w[a >> 12]) { memcpy(p + (a & 0xFFF), &v, 4); return; }
    M->ARM9Write32(a, v);
    after_io(cpu);
}
extern "C" void rt_wr16(CPU *cpu, uint32_t a, uint32_t v) {
    if (int w = watch_page(a); __builtin_expect(w >= 0, 0) && watch_write(cpu, w, a & ~1u, v, 2, __builtin_return_address(0)))
        return;
    M->ARM9Write16(a & ~1u, (uint16_t)v);
    after_io(cpu);
}
extern "C" void rt_wr8(CPU *cpu, uint32_t a, uint32_t v) {
    if (int w = watch_page(a); __builtin_expect(w >= 0, 0) && watch_write(cpu, w, a, v, 1, __builtin_return_address(0)))
        return;
    M->ARM9Write8(a, (uint8_t)v);
    after_io(cpu);
}

// ---------------------------------------------------------------------------- time

void Machine::StartFrame() {
    if (g_watch.n) watch_frame(NumFrames);
    FrameStartTimestamp = SysTimestamp;
    GPU.TotalScanlines = 0;
    LagFrameFlag = true;
    if (!(CPUStop & CPUStop_Wakeup)) GPU.StartFrame();
    CPUStop &= ~CPUStop_Wakeup;
}

void Machine::FinishFrame() {
    SPU.EndFrame();
    NumFrames++;
    if (LagFrameFlag) NumLagFrames++;
    frontend_frame(*this);
}

void Machine::RunDMA9() {
    DMAs[0].Run();
    if (!(CPUStop & CPUStop_GXStall)) DMAs[1].Run();
    if (!(CPUStop & CPUStop_GXStall)) DMAs[2].Run();
    if (!(CPUStop & CPUStop_GXStall)) DMAs[3].Run();
}

// The inner loop of NDS::RunFrame, entered at the point where ARM9.Execute()
// has just returned: the ARM9 has run up to cpu->cycles.
void Machine::Sync(CPU *cpu) {
    if ((int64_t)ARM9Timestamp < cpu->cycles) ARM9Timestamp = (uint64_t)cpu->cycles;
    for (;;) {
        RunTimers(0);
        GPU.GPU3D.Run();

        uint64_t target = ARM9Timestamp >> ARM9ClockShift;
        CurCPU = 1;
        while (ARM7Timestamp < target) {
            ARM7Target = target;
            if (CPUStop & CPUStop_DMA7) {
                DMAs[4].Run();
                DMAs[5].Run();
                DMAs[6].Run();
                DMAs[7].Run();
            } else {
                ARM7.Execute<CPUExecuteMode::Interpreter>();
            }
            RunTimers(1);
            if (watch_armed()) {   // debug: when the ARM7 counts the VBlank
                static uint32_t last_count;
                uint32_t count;
                memcpy(&count, MainRAM + (0x027ffc3c & MainRAMMask), 4);
                if (count != last_count) watch_event("ARM7 counted the VBlank", count);
                last_count = count;
            }
        }
        RunSystem(target);
        if (GPU.VCount >= 192 && g_last_vcount < 192) {   // VBlank: the ARM7 has yet to count it
            g_vblank_at = target << ARM9ClockShift;
            g_count_before = vblank_count();
        }
        if (GPU.VCount != g_last_vcount && !(GPU.VCount & 3)) frontend_midframe(*this);
        g_last_vcount = GPU.VCount;

        if (GPU.TotalScanlines != 0) {
            FinishFrame();
            StartFrame();
        }

        target = NextTarget();
        ARM9Target = target << ARM9ClockShift;
        CurCPU = 0;
        if (ARM9.Halted == 2) ARM9.Halted = 0;

        if (CPUStop & CPUStop_GXStall) {
            int64_t cycles = GPU.GPU3D.CyclesToRunFor();
            ARM9Timestamp = std::min(ARM9Target, ARM9Timestamp + ((uint64_t)cycles << ARM9ClockShift));
            continue;
        }
        if (CPUStop & CPUStop_DMA9) {
            RunDMA9();
            continue;
        }
        if (ARM9Timestamp >= ARM9Target) continue;   // slice already used up
        break;
    }
    cpu->cycles = (int64_t)ARM9Timestamp;
    cpu->cycle_limit = (int64_t)ARM9Target;
    if (ARM9.IRQ && !(cpu->cpsr & 0x80)) cpu->cycle_limit = cpu->cycles;
}

void halt_until_irq(CPU *cpu) {
    while (!M->HaltInterrupted(0)) {
        if (cpu->cycles < (int64_t)M->ARM9Target) cpu->cycles = (int64_t)M->ARM9Target;
        M->ARM9Timestamp = (uint64_t)cpu->cycles;
        M->Sync(cpu);
    }
}

// ---------------------------------------------------------------------------- interrupts

// BIOS IRQ vector (0xFFFF0018) in C: push r0-r3, r12, lr on the IRQ stack, call the
// handler stored at the end of DTCM, pop, and return to the interrupted code.
static void rt_irq(CPU *cpu) {
    if (watch_armed()) watch_event("IRQ, IF", M->IF[0] & M->IE[0]);
    uint32_t back = cpu->r[15];                    // resume address, bit 0 = Thumb
    uint32_t old = (cpsr_full(cpu) & ~0x20u) | ((back & 1) << 5);
    set_mode(cpu, 0x12);
    cpu->spsr = old;
    cpu->cpsr = (cpu->cpsr & ~0xA0u) | 0x80;       // ARM state, IRQs off
    cpu->r[14] = (back & ~1u) + 4;
    if ((old & 0x1F) != 0x12) irq_sp_base = cpu->r[13];

    uint32_t sp = cpu->r[13] - 24;
    WR32(cpu, sp + 0, cpu->r[0]);
    WR32(cpu, sp + 4, cpu->r[1]);
    WR32(cpu, sp + 8, cpu->r[2]);
    WR32(cpu, sp + 12, cpu->r[3]);
    WR32(cpu, sp + 16, cpu->r[12]);
    WR32(cpu, sp + 20, cpu->r[14]);
    cpu->r[13] = sp;

    uint32_t dtcm_end = (M->ARM9.DTCMSetting & 0xFFFFF000u) + 0x4000;
    cpu->r[0] = dtcm_end;
    call_guest(cpu, RD32(cpu, dtcm_end - 4));

    if (irq_switched_take()) return;   // another thread ran; this one's state was reloaded

    sp = cpu->r[13];
    cpu->r[0] = RD32(cpu, sp + 0);
    cpu->r[1] = RD32(cpu, sp + 4);
    cpu->r[2] = RD32(cpu, sp + 8);
    cpu->r[3] = RD32(cpu, sp + 12);
    cpu->r[12] = RD32(cpu, sp + 16);
    cpu->r[14] = RD32(cpu, sp + 20);
    cpu->r[13] = sp + 24;
    uint32_t pc = cpu->r[14] - 4;
    set_cpsr_full(cpu, cpu->spsr);
    cpu->r[15] = pc | ((cpu->cpsr >> 5) & 1);
}

void check_irq(CPU *cpu) {
    for (int n = 0; n < 32 && M->ARM9.IRQ && !(cpu->cpsr & 0x80); n++) rt_irq(cpu);
}

extern "C" void rt_poll(CPU *cpu) {
    M->Sync(cpu);
    check_irq(cpu);
}

// MIi_CheckAnotherAutoDMA (NitroSDK; r0 = the DMA channel about to start, r1 = its start
// timing) stops the game for good (OS_Terminate) when one of the other channels 0-2 has an
// auto-start DMA of another timing on (VBlank with HBlank is allowed). The game reads files
// from the card in a background thread, with a DMA in card timing that the card interrupt
// turns off at the end, while it draws with DMAs to the geometry FIFO. On the DS the read
// is over by the time the drawing starts one; the recompiled code can get there sooner in
// emulated time, and then the screen stayed black for good (after the duet in the Forest
// Sanctuary). melonDS runs both DMAs fine, so then the check is left out and the conflict
// logged; otherwise the game's own code runs (its time, as before).
extern "C" void rt_dma_check(CPU *cpu, RFunc orig) {
    const uint32_t self = cpu->r[0], timing = cpu->r[1];
    static int logged;
    for (uint32_t i = 0; i < 3; i++) {
        if (i == self) continue;
        uint32_t cnt = RD32(cpu, 0x040000B8u + 12 * i);
        if (!(cnt & 0x80000000u)) continue;
        uint32_t other = cnt & 0x38000000u;
        if (other == 0 || other == timing) continue;
        if ((other == 0x08000000u && timing == 0x10000000u) || (other == 0x10000000u && timing == 0x08000000u))
            continue;
        if (logged++ < 20)
            fprintf(stderr, "[rt] DMA %u (timing %u) started while DMA %u (timing %u) is on: the game would stop here\n",
                    self, timing >> 27, i, other >> 27);
        return;
    }
    orig(cpu);
}

// ---------------------------------------------------------------------------- system instructions

extern "C" uint32_t rt_mrs(CPU *cpu, int spsr) {
    uint32_t mode = cpu->cpsr & 0x1F;
    if (spsr && mode != 0x10 && mode != 0x1F) return cpu->spsr;
    return cpsr_full(cpu) & ~0x20u;   // MRS only exists in ARM state
}

extern "C" void rt_msr(CPU *cpu, int spsr, uint32_t mask, uint32_t value) {
    uint32_t m = 0;
    if (mask & 1) m |= 0x000000FF;
    if (mask & 2) m |= 0x0000FF00;
    if (mask & 4) m |= 0x00FF0000;
    if (mask & 8) m |= 0xFF000000;
    uint32_t mode = cpu->cpsr & 0x1F;
    if (spsr) {
        if (mode != 0x10 && mode != 0x1F) cpu->spsr = (cpu->spsr & ~m) | (value & m);
        return;
    }
    if (mode == 0x10) m &= 0xFF000000;
    uint32_t cur = (cpsr_full(cpu) & ~0x20u) | ((cpu->r[15] & 1) << 5);
    uint32_t nv = (cur & ~m) | (value & m);
    nv = (nv & ~0x20u) | (cur & 0x20u);   // MSR cannot change the T bit
    set_cpsr_full(cpu, nv);
    if ((cur & 0x80) && !(nv & 0x80)) check_irq(cpu);
}

extern "C" void rt_mcr(CPU *cpu, uint32_t cp, uint32_t reg, uint32_t value) {
    if (cp != 15) {
        fprintf(stderr, "[rt] mcr to coprocessor %u ignored (pc %08x)\n", cp, cpu->r[15]);
        return;
    }
    uint32_t id = reg & 0xFFF;
    if (id == 0x704 || id == 0x782) {   // wait for interrupt
        halt_until_irq(cpu);
        check_irq(cpu);
        return;
    }
    M->ARM9.CP15Write(id, value);
    M->ARM9.Halted = 0;
    if (id == 0x100 || id == 0x910 || id == 0x911) map_memory();
}

extern "C" uint32_t rt_mrc(CPU *cpu, uint32_t cp, uint32_t reg) {
    (void)cpu;
    if (cp != 15) return 0;
    return M->ARM9.CP15Read(reg & 0xFFF);
}

extern "C" void rt_exception_return(CPU *cpu, uint32_t target) {
    fatal("exception return to %08x (spsr %08x) is not supported", target, cpu->spsr);
}

extern "C" void rt_undefined(CPU *cpu, uint32_t addr) {
    (void)cpu;
    fatal("undefined or unsupported instruction at %08x", addr);
}

extern "C" void rt_bad_jump(CPU *cpu, uint32_t target, uint32_t func) {
    (void)cpu;
    fatal("jump to %08x from function %08x leaves the recompiled code", target, func);
}

void call_guest(CPU *cpu, uint32_t addr) {
    cpu->r[14] = kHostReturn;
    rt_call(cpu, addr);
}

void fatal(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n[rt] FATAL: %s", msg);
    CPU *c = &g_cpu;
    fprintf(stderr, "\n[rt] cpsr=%08x spsr=%08x cycles=%lld frame=%u\n", cpsr_full(c), c->spsr,
            (long long)c->cycles, M ? M->NumFrames : 0);
    for (int i = 0; i < 16; i++)
        fprintf(stderr, "  r%-2d=%08x%s", i, c->r[i], (i % 4 == 3) ? "\n" : "");
    fflush(stderr);
    std::string text = std::string(tr("El juego se ha detenido por un error del port:")) + "\n" + msg;
    frontend_fatal(text.c_str());
    std::_Exit(1);
}

}  // namespace rt
