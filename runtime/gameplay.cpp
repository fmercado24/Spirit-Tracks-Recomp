// Gameplay changes over the original game. The recompiler puts calls to these
// functions into the generated code at chosen instructions (tools/recomp/hooks.py,
// where each hook says what the game is doing there). At their default settings
// they change nothing, and the game plays as on a DS.
#include "cheats.h"
#include "config.h"

extern "C" {
#include "recomp.h"
}

// Link's speed for this frame when the player moves him (fx32, 0x2b8 = 0.17 units a
// frame at full run), scaled by the "Velocidad de Link" setting. The game sets the
// rate of the walk / run animation from this speed too (speed x 16 when running), so
// his legs keep up with him instead of sliding.
extern "C" uint32_t rt_link_speed(uint32_t speed) {
    const int pct = rt::g_cfg.link_speed;
    if (pct == 100) return speed;
    return (uint32_t)(int32_t)((int64_t)(int32_t)speed * pct / 100);
}

// The game's main loop (Game::Run), once a frame before it looks at the game card: the
// calls into the game's own code that the cheats queue (cheats.cpp).
extern "C" void rt_main_loop(CPU *cpu) { rt::cheats_run_queued(cpu); }
