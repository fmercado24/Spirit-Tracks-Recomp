// Indirect calls: guest address -> recompiled function. Up to a few dozen overlays
// share each load address, so an address in overlay space is resolved by checking
// which overlay's code is in RAM right now (the first 16 bytes of the function, and
// if that is not enough, probes spread across the overlay). A few functions of
// different overlays start with the same 16 bytes at the same address; calls to those
// check the probes even when the address is in the cache.
#include "config.h"
#include "machine.h"

#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace rt {
namespace {

struct Cand {
    const RFuncEntry *e;
    const RModule *m;
    bool lookalike;      // another overlay has a function here with the same first bytes
};

struct Probe {           // a few functions of an overlay, to tell whether it is loaded
    const RModule *m;
    std::vector<const RFuncEntry *> funcs;
};

std::unordered_map<uint32_t, std::vector<Cand>> g_table;   // key: addr | thumb
std::unordered_map<const RModule *, Probe> g_probes;

struct Slot {
    uint32_t addr;
    Cand c;
};
constexpr uint32_t kCacheBits = 14;
Slot g_cache[1u << kCacheBits];

inline uint32_t slot_of(uint32_t addr) { return ((addr >> 1) ^ (addr >> 15)) & ((1u << kCacheBits) - 1); }

bool sig_ok(CPU *cpu, const RFuncEntry *e, const RModule *m) {
    uint32_t a = e->addr & ~1u;
    for (int k = 0; k < 4; k++) {
        uint32_t w = a + 4 * k;
        if (w + 4 > m->end) break;
        if (RD32(cpu, w) != e->sig[k]) return false;
    }
    return true;
}

// The words of the signature both functions check (sig_ok stops at the module end).
bool same_sig(const Cand &a, const Cand &b) {
    uint32_t w = a.e->addr & ~1u;
    for (int k = 0; k < 4; k++, w += 4) {
        if (w + 4 > a.m->end || w + 4 > b.m->end) break;
        if (a.e->sig[k] != b.e->sig[k]) return false;
    }
    return true;
}

bool overlay_loaded(CPU *cpu, const RModule *m) {
    auto it = g_probes.find(m);
    if (it == g_probes.end()) return true;
    for (const RFuncEntry *e : it->second.funcs)
        if (!sig_ok(cpu, e, m)) return false;
    return true;
}

[[noreturn]] void unknown_target(CPU *cpu, uint32_t addr) {
    if (addr == kHostReturn) fatal("unexpected return to the host (lr %08x)", cpu->r[14]);
    // Name the function that contains the address, if any, to help add an entry point.
    for (uint32_t i = 0; i < g_game->module_count; i++) {
        const RModule &m = g_game->modules[i];
        uint32_t a = addr & ~1u;
        if (a < m.start || a >= m.end || m.count == 0) continue;
        const RFuncEntry *best = nullptr;
        for (uint32_t k = 0; k < m.count; k++)
            if ((m.funcs[k].addr & ~1u) <= a) best = &m.funcs[k];
        if (best)
            fprintf(stderr, "[rt]   %s: nearest function below is %08x\n", m.name, best->addr);
    }
    fatal("call to %08x: no recompiled function there (lr %08x)", addr, cpu->r[14]);
}

Cand resolve(CPU *cpu, uint32_t addr) {
    auto it = g_table.find(addr);
    if (it == g_table.end()) {
        if (g_table.count(addr ^ 1))
            fatal("call to %08x in the wrong ARM/Thumb state (lr %08x)", addr, cpu->r[14]);
        unknown_target(cpu, addr);
    }
    const std::vector<Cand> &v = it->second;
    if (v.size() == 1 && v[0].m->ov_id < 0) return v[0];
    const Cand *pick = nullptr;
    int matches = 0;
    for (const Cand &c : v) {
        if (!sig_ok(cpu, c.e, c.m)) continue;
        if (v.size() > 1 && !overlay_loaded(cpu, c.m)) continue;
        if (!pick) pick = &c;
        matches++;
    }
    if (!pick) {
        fprintf(stderr, "[rt] call to %08x: candidates", addr);
        for (const Cand &c : v) fprintf(stderr, " %s", c.m->name);
        fprintf(stderr, "\n");
        fatal("call to %08x: none of the overlays at that address is loaded", addr);
    }
    if (matches > 1) {
        static int warned;
        if (warned++ < 20)
            fprintf(stderr, "[rt] call to %08x: %d overlays match, using %s\n", addr, matches, pick->m->name);
    }
    return *pick;
}

}  // namespace

const RProgram *g_game;

// before a ROM is chosen, the first version's (the European one: every language)
uint32_t game_languages() { return (g_game ? g_game : rt_programs[0])->languages; }
const char *game_version_id() { return g_game ? g_game->id : ""; }
bool game_is_reference() { return !g_game || strcmp(g_game->id, "eur") == 0; }

const RProgram *program_for_rom(const uint8_t *header) {
    uint16_t crc = (uint16_t)(header[0x15E] | header[0x15F] << 8);
    for (const RProgram *const *p = rt_programs; *p; p++)
        if (memcmp(header + 0x0C, (*p)->gamecode, 4) == 0 && crc == (*p)->header_crc) return *p;
    return nullptr;
}

void init_dispatch() {
    for (uint32_t i = 0; i < g_game->module_count; i++) {
        const RModule &m = g_game->modules[i];
        for (uint32_t k = 0; k < m.count; k++) g_table[m.funcs[k].addr].push_back({&m.funcs[k], &m, false});
        if (m.ov_id >= 0 && m.count > 0) {
            Probe p{&m, {}};
            for (int q = 1; q <= 4; q++) {
                const RFuncEntry *e = &m.funcs[(uint64_t)m.count * q / 5];
                if (p.funcs.empty() || p.funcs.back() != e) p.funcs.push_back(e);
            }
            g_probes[&m] = p;
        }
    }
    for (auto &kv : g_table) {
        std::vector<Cand> &v = kv.second;
        for (size_t i = 0; i < v.size(); i++)
            for (size_t j = i + 1; j < v.size(); j++)
                if (same_sig(v[i], v[j])) v[i].lookalike = v[j].lookalike = true;
    }
}

extern "C" void rt_call(CPU *cpu, uint32_t addr) {
    Slot &s = g_cache[slot_of(addr)];
    if (s.addr == addr && s.c.e &&
        (s.c.m->ov_id < 0 ||
         (sig_ok(cpu, s.c.e, s.c.m) && (!s.c.lookalike || overlay_loaded(cpu, s.c.m))))) {
        s.c.e->fn(cpu);
        return;
    }
    Cand c = resolve(cpu, addr);
    s.addr = addr;
    s.c = c;
    c.e->fn(cpu);
}

// DS Protect public API (see tools/recomp/main.py): `legit` is the result on a retail
// DS with a genuine card; the callback in r0 runs exactly when the result is 1.
extern "C" void rt_dsprot(CPU *cpu, int legit) {
    uint32_t cb = cpu->r[0];
    if (legit && cb) call_guest(cpu, cb);
    cpu->r[0] = (uint32_t)legit;
}

// The internal DS Protect functions are encrypted in RAM and only reached through the
// six public ones above, so this should never run.
extern "C" void rt_interpret(CPU *cpu, uint32_t addr) {
    static int n;
    if (n++ < 20) fprintf(stderr, "[rt] internal DS Protect function %08x called (lr %08x), skipped\n", addr, cpu->r[14]);
    cpu->r[0] = 0;
}

}  // namespace rt
