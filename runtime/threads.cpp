// Guest threads (NitroSDK OSThread) as host coroutines.
//
// The recompiled code keeps its return addresses on the host stack, so switching
// guest threads means switching host stacks. Each OSThread gets a coroutine, found
// by the address of its OSContext. The three places where the SDK switches threads
// are replaced (HLE):
//   OS_SaveContext / OS_LoadContext   voluntary switch inside OSi_RescheduleThread
//   OS_IrqHandler_ThreadSwitch        preemption when an IRQ made a thread ready
// The guest OSContext is still written and read exactly as the SDK does, so game
// code that inspects threads sees normal values; the coroutine only holds the host
// side (where in the C code the thread continues).
#include "machine.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>   // fibers
#else
#include <sys/mman.h>
#include <ucontext.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace rt {



namespace {

constexpr size_t kStackSize = 64u << 20;   // address space only; pages are committed on use

struct Coroutine {
#ifdef _WIN32
    void *fiber = nullptr;
#else
    ucontext_t uc;
    void *stack = nullptr;
#endif
    uint32_t ctx = 0;          // OSContext (= OSThread) address, 0 while unknown
    uint32_t expect_pc4 = 0;   // pc_plus4 its context holds while it waits here
    bool saved = false;        // OS_SaveContext ran since it last resumed
    bool dead = false;         // will never run again
};

std::vector<Coroutine *> g_coros;
Coroutine *g_cur;
#ifdef _WIN32
void *g_host;
#else
ucontext_t g_host;
#endif
bool g_irq_switched;

// OSContext layout
constexpr uint32_t kCtxCpsr = 0x00, kCtxR0 = 0x04, kCtxPc4 = 0x40, kCtxSpSvc = 0x44, kCtxCP = 0x48;

void reap() {
    for (auto it = g_coros.begin(); it != g_coros.end();) {
        Coroutine *c = *it;
        if (c->dead && c != g_cur) {
#ifdef _WIN32
            if (c->fiber) DeleteFiber(c->fiber);
#else
            if (c->stack) munmap(c->stack, kStackSize);
#endif
            delete c;
            it = g_coros.erase(it);
        } else {
            ++it;
        }
    }
}

// Load the whole CPU state of the thread whose context is at `ctx`, as
// OS_LoadContext / the IRQ thread switch do.
void restore_from_ctx(CPU *cpu, uint32_t ctx) {
    cpu->r[0] = ctx + kCtxCP;
    call_guest(cpu, game_addrs().cp_restore_context);   // divider and square-root unit state
    uint32_t cpsr = RD32(cpu, ctx + kCtxCpsr);
    set_cpsr_full(cpu, cpsr);
    banked_r13(0x13) = RD32(cpu, ctx + kCtxSpSvc);
    for (int i = 0; i < 15; i++) cpu->r[i] = RD32(cpu, ctx + kCtxR0 + 4 * i);
    cpu->r[15] = (RD32(cpu, ctx + kCtxPc4) - 4) | ((cpsr >> 5) & 1);
}

void thread_entry() {
    CPU *cpu = &g_cpu;
    reap();
    g_cur->saved = false;
    restore_from_ctx(cpu, g_cur->ctx);
    uint32_t pc = cpu->r[15], lr = cpu->r[14];
    rt_call(cpu, pc);
    rt_call(cpu, lr);   // OS_ExitThread
    fatal("thread %08x ran past OS_ExitThread", g_cur->ctx);
}

void game_entry() {
    CPU *cpu = &g_cpu;
    call_guest(cpu, cpu->r[15]);
    fatal("the game's entry point returned");
}

#ifdef _WIN32
void WINAPI fiber_main(void *entry) { reinterpret_cast<void (*)()>(entry)(); }
#endif

Coroutine *new_coroutine(uint32_t ctx, void (*entry)()) {
    auto *c = new Coroutine;
    c->ctx = ctx;
#ifdef _WIN32
    // reserve kStackSize of address space, commit as it grows
    c->fiber = CreateFiberEx(256 * 1024, kStackSize, FIBER_FLAG_FLOAT_SWITCH, fiber_main, (void *)entry);
    if (!c->fiber) fatal("cannot create a fiber for a game thread");
#else
    c->stack = mmap(nullptr, kStackSize, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (c->stack == MAP_FAILED) fatal("cannot allocate a thread stack");
    getcontext(&c->uc);
    c->uc.uc_stack.ss_sp = c->stack;
    c->uc.uc_stack.ss_size = kStackSize;
    c->uc.uc_link = nullptr;
    makecontext(&c->uc, entry, 0);
#endif
    g_coros.push_back(c);
    return c;
}

void switch_stack(Coroutine *from, Coroutine *to) {
#ifdef _WIN32
    (void)from;
    SwitchToFiber(to->fiber);
#else
    swapcontext(&from->uc, &to->uc);
#endif
}

// Suspend the running coroutine and run the thread whose context is at `ctx`.
// Returns when some thread switches back to this one, with its state reloaded.
void switch_to(CPU *cpu, uint32_t ctx) {
    uint32_t pc4 = RD32(cpu, ctx + kCtxPc4);
    Coroutine *t = nullptr;
    for (Coroutine *c : g_coros)
        if (!c->dead && c != g_cur && c->ctx == ctx) { t = c; break; }
    if (t && t->expect_pc4 != pc4) {
        fprintf(stderr, "[rt] thread %08x was restarted (pc+4 %08x, waited at %08x)\n", ctx, pc4,
                t->expect_pc4);
        t->dead = true;
        t = nullptr;
    }
    if (!t) t = new_coroutine(ctx, thread_entry);

    static const bool log = getenv("ST_DEBUG") != nullptr;
    static unsigned n_switches;
    if (log && ++n_switches <= 40)
        fprintf(stderr, "[rt] thread switch %u: %08x -> %08x (%s, %zu coroutines)\n", n_switches, g_cur->ctx,
                ctx, t->expect_pc4 ? "resume" : "new", g_coros.size());

    Coroutine *from = g_cur;
    g_cur = t;
    switch_stack(from, t);

    // resumed
    reap();
    g_cur->saved = false;
    restore_from_ctx(cpu, g_cur->ctx);
}

}  // namespace

bool irq_switched_take() {
    bool v = g_irq_switched;
    g_irq_switched = false;
    return v;
}

// Run the game from its entry point (cpu->r[15]) on a coroutine with a large stack.
void run_game() {
    Coroutine *c = new_coroutine(0, game_entry);
    g_cur = c;
#ifdef _WIN32
    g_host = ConvertThreadToFiber(nullptr);
    if (!g_host) fatal("cannot turn the main thread into a fiber");
    SwitchToFiber(c->fiber);
#else
    swapcontext(&g_host, &c->uc);
#endif
    fatal("returned to the host thread");
}

}  // namespace rt

using namespace rt;

extern "C" void hle_OS_SaveContext(CPU *cpu) {
    uint32_t ctx = cpu->r[0], lr = cpu->r[14];
    cpu->r[0] = ctx + kCtxCP;
    call_guest(cpu, game_addrs().cp_save_context);
    cpu->r[14] = lr;
    uint32_t cpsr = cpsr_full(cpu) & ~0x20u;
    WR32(cpu, ctx + kCtxCpsr, cpsr);
    WR32(cpu, ctx + kCtxSpSvc, banked_r13(0x13));
    cpu->r[1] = ctx + 4;
    cpu->r[2] = cpsr;
    WR32(cpu, ctx + kCtxR0, 1);   // seen as OS_SaveContext's result when resumed
    for (int i = 1; i < 15; i++) WR32(cpu, ctx + kCtxR0 + 4 * i, cpu->r[i]);
    WR32(cpu, ctx + kCtxPc4, game_addrs().os_save_context_pc4);
    g_cur->ctx = ctx;
    g_cur->expect_pc4 = game_addrs().os_save_context_pc4;
    g_cur->saved = true;
    cpu->r[0] = 0;
}

// Called from OSi_RescheduleThread right after OS_SaveContext returned 0 (or from the
// thread exit path, without a save: then this coroutine is never resumed). When the
// thread is resumed, this returns into OSi_RescheduleThread with r0 = 1, which is
// what OS_SaveContext returning a second time would have done: the code after both
// calls is the same function epilogue.
extern "C" void hle_OS_LoadContext(CPU *cpu) {
    uint32_t ctx = cpu->r[0];
    if (!g_cur->saved) g_cur->dead = true;
    switch_to(cpu, ctx);
}

// OS_IrqHandler returns through here. Same steps as the SDK code; the context of the
// interrupted thread comes from the BIOS IRQ frame and the banked registers.
extern "C" void hle_OS_IrqHandler_ThreadSwitch(CPU *cpu) {
    uint32_t queue = RD32(cpu, game_addrs().pool_irq_thread_queue);
    uint32_t info = RD32(cpu, game_addrs().pool_thread_info);

    // wake the threads waiting for an interrupt
    uint32_t t = RD32(cpu, queue);
    if (t) {
        while (t) {
            WR32(cpu, t + 0x64, 1);
            WR32(cpu, t + 0x78, 0);
            WR32(cpu, t + 0x7c, 0);
            uint32_t next = RD32(cpu, t + 0x80);
            WR32(cpu, t + 0x80, 0);
            t = next;
        }
        WR32(cpu, queue, 0);
        WR32(cpu, queue + 4, 0);
        WR16(cpu, info, 1);
    }

    if (RD16(cpu, info) == 0) {   // no rescheduling needed
        cpu->r[13] += 4;
        return;
    }
    WR16(cpu, info, 0);
    cpu->cpsr = (cpu->cpsr & ~0xC0u) | 0xC0;   // IRQ mode, IRQ and FIQ off

    uint32_t next = RD32(cpu, info + 8);
    while (next && RD16(cpu, next + 0x64) != 1) next = RD32(cpu, next + 0x68);
    uint32_t current = RD32(cpu, info + 4);
    if (!next || next == current) {
        cpu->cpsr = (cpu->cpsr & ~0xC0u) | 0x80;
        cpu->r[13] += 4;
        return;
    }

    uint32_t cb = RD32(cpu, info + 0xc);
    if (cb) {
        uint32_t sp = cpu->r[13] - 12;
        WR32(cpu, sp, current);
        WR32(cpu, sp + 4, next);
        WR32(cpu, sp + 8, info);
        cpu->r[13] = sp;
        cpu->r[0] = current;
        cpu->r[1] = next;
        call_guest(cpu, cb);
        cpu->r[13] = sp + 12;
    }
    WR32(cpu, info + 4, next);

    // save the interrupted thread; [sp] = return into the BIOS, then the BIOS frame
    uint32_t ctx = current;
    WR32(cpu, ctx + kCtxCpsr, cpu->spsr);
    cpu->r[0] = ctx + kCtxCP;
    call_guest(cpu, game_addrs().cp_save_context);
    uint32_t sp = cpu->r[13];
    WR32(cpu, ctx + kCtxR0 + 0x00, RD32(cpu, sp + 4));
    WR32(cpu, ctx + kCtxR0 + 0x04, RD32(cpu, sp + 8));
    WR32(cpu, ctx + kCtxR0 + 0x08, RD32(cpu, sp + 12));
    WR32(cpu, ctx + kCtxR0 + 0x0c, RD32(cpu, sp + 16));
    for (int i = 4; i <= 11; i++) WR32(cpu, ctx + kCtxR0 + 4 * i, cpu->r[i]);
    WR32(cpu, ctx + kCtxR0 + 0x30, RD32(cpu, sp + 20));
    WR32(cpu, ctx + kCtxR0 + 0x34, banked_r13(0x1F));
    WR32(cpu, ctx + kCtxR0 + 0x38, banked_r14(0x1F));
    uint32_t pc4 = RD32(cpu, sp + 24);
    WR32(cpu, ctx + kCtxPc4, pc4);
    WR32(cpu, ctx + kCtxSpSvc, banked_r13(0x13));

    g_cur->ctx = ctx;
    g_cur->expect_pc4 = pc4;
    cpu->r[13] = irq_stack_base();   // this IRQ's frame is abandoned, as on hardware
    switch_to(cpu, next);
    g_irq_switched = true;           // back in this thread: rt_irq must not pop a frame
}
