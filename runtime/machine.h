// The console: melonDS provides every piece of DS hardware except the ARM9,
// whose program is the recompiled game code in gen/.
#pragma once

#include <cstdint>
#include <string>

#include "NDS.h"

extern "C" {
#include "recomp.h"
}

namespace rt {

// The version of the game being played, picked from its ROM (main.cpp), and where the
// things the runtime uses are in it (RT_GAME_ADDRS, recomp.h).
extern const RProgram *g_game;
inline const RGameAddrs &game_addrs() { return g_game->addrs; }
// The version in this program a ROM is (its 0x200-byte header), or nullptr.
const RProgram *program_for_rom(const uint8_t *header);

// Return address the runtime puts in LR when it calls into game code: the
// callee's final `bx lr` / `pop {pc}` sees it and returns to C.
constexpr uint32_t kHostReturn = 0xFFFF0F00;

class Machine : public melonDS::NDS {
public:
    using melonDS::NDS::NDS;

    // Run every component other than the ARM9 until the ARM9 may continue:
    // timers, 3D, ARM7, scheduled events, DMA/GX stalls, halts and frame ends.
    void Sync(CPU *cpu);
    void StartFrame();
    void FinishFrame();
    void RunDMA9();

    const uint8_t *BIOS9() const { return ARM9BIOS.data(); }
    uint64_t SysTime() const { return SysTimestamp; }

    bool halted = false;   // ARM9 waiting for an interrupt
};

extern Machine *M;
extern CPU g_cpu;

// cpu state helpers (machine.cpp)
uint32_t cpsr_full(const CPU *cpu);
void set_cpsr_full(CPU *cpu, uint32_t value);
void set_mode(CPU *cpu, uint32_t mode);
uint32_t &banked_r13(uint32_t mode);
uint32_t &banked_r14(uint32_t mode);
uint32_t &banked_spsr(uint32_t mode);
void map_memory();
void watch_setup();   // debug: ST_WATCH (machine.cpp)
bool watch_armed();
void watch_event(const char *what, uint32_t x);
void import_arm9_state(CPU *cpu);   // after melonDS direct boot
void check_irq(CPU *cpu);           // deliver a pending IRQ if enabled
void halt_until_irq(CPU *cpu);      // ARM9 halt: run the system until IE & IF
void call_guest(CPU *cpu, uint32_t addr);  // call game code with LR = kHostReturn
uint32_t irq_stack_base();          // IRQ-mode sp outside of any IRQ
[[noreturn]] void fatal(const char *fmt, ...);

// dispatch.cpp
void init_dispatch();

// threads.cpp
bool irq_switched_take();           // true once after a thread resumed from an IRQ switch
[[noreturn]] void run_game();       // run from cpu->r[15] on the main game coroutine

// main.cpp
extern std::string g_save_path;

// frontend.cpp
bool frontend_init(const std::string &title, std::string &error);   // window, OpenGL, menu, audio
void frontend_attach(Machine &m);   // 3D renderer + shaders for the configured settings
void frontend_frame(Machine &m);    // present, audio, input, menu, pacing
void frontend_midframe(Machine &m); // while a frame runs, every few scanlines: shows a frame due
bool frontend_blowing();            // "blow into the microphone" key held
int frontend_mic_read(int16_t *data, int count);   // PC microphone samples, 0 if not used
void frontend_fatal(const char *message);          // error dialog

}  // namespace rt
