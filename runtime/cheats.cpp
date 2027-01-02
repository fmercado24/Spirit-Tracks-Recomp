// Cheats: the adventure's own data, changed between frames (the game is stopped then,
// waiting for the next VBlank, so nothing is half-written under it). What changes is
// what the game would have changed itself, within its own limits, so saving in the game
// keeps it as if it had been earned.
//
// Where it lives (Spirit Tracks EUR, the same in the others but where game_addrs() says;
// names and offsets from the zeldaret/st
// decompilation, include/Item/ItemManager.hpp and include/Unknown/UnkStruct_027e0ce0.hpp,
// checked against the game's code and a save in Hyrule Castle):
//   0x027e0ce0 (DTCM)  the player's data ("UnkStruct_027e0ce0"): +0 health, +1 maximum
//                      health (quarter hearts; the game stops at 0x40, 16 hearts),
//                      +0x2c the ItemManager, +0x34 only set in the adventure
//   ItemManager (its Inventory first):
//     +0x00 equipped item (ItemFlag, -1 none)     +0x08 u32 flags[2]: items (ItemFlag bits)
//     +0x10 u16 rupees (max 9999)                  +0x16 tears of light (max 3)
//     +0x17 small keys (max 8)                     +0x18 quiver, +0x19 bomb bag (0..2)
//     +0x1a arrows, +0x1b bombs                    +0x1c potions[2] (0 none, 1 red, 2 purple, 3 yellow)
//   capacities by level: arrows 20/30/50 (0x020afc40), bombs 10/20/30 (0x020afc43)
//   0x027e09b8 (DTCM)  -> the adventure's state; +0x14: its 1024 adventure flags, 32 words
//                      (Cutscene_IsAdventureFlagSet: flag n is bit n & 31 of word n >> 5)
//
// The world's marks (CourseManager, ov000; checked against the game's code and RAM):
//   0x020b62a8  -> what is saved of the courses (dungeons, villages, fields...): +0x30 one
//               entry of 8 bytes per course, 96 (u32 marks, u16, u8 small keys), +0x330
//               one per room, 256 (u32 marks, u32 marks)
//   0x027e09a0  -> -> the course list, one pointer per scene, to: +0x14 u8 rooms, +0x17
//               u8 course (0x60 or more: none), +0x24 4 bytes per room (u8 number, u8,
//               u16 saved room, 0xffff none)
//   0x027e0cd8  -> CourseManager: +0x04 -> the loaded course ("stage"): +0x00 u8 rooms,
//               +0xa4 -> its rooms' records, +0xac u32 passing marks, +0xb0 u32 the
//               course's marks. A room's record: +0x00 u8 number, +0x04 u16 saved room,
//               +0x1c and +0x4c u32 its saved marks, +0x20 u32, +0x24 u32[8] and +0x44
//               u32[2] passing marks.
//   A course's saved marks are copied into the stage when it is loaded and back when it
//   is left (func_ov000_02081150, func_ov000_02081ca0); the passing ones start at zero.
//   CourseManager::func_ov000_02081d7c(flag, type, set) sets them: type 0 the room's +0x20,
//   1 the stage's +0xac, 2 its +0xb0, 3 the adventure flags.
//
// The HUD keeps its own copy of the hearts and of the item in Link's hand, so those go
// through the game's own functions, as a heart container or a new item would (see
// GuestCall below); the rupee counter follows the number by itself.
#include "cheats.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <vector>

#include "config.h"
#include "i18n.h"
#include "machine.h"

extern "C" {
#include "recomp.h"
}

namespace rt {
namespace {

constexpr uint32_t kPlayerData = 0x027e0ce0;
constexpr uint32_t kAdventure = 0x027e09b8;
constexpr uint32_t kCourseList = 0x027e09a0;
constexpr uint32_t kArea = 0x027e09a4;
constexpr uint32_t kCourseManager = 0x027e0cd8;
constexpr int kMaxHealth = 0x40;
constexpr int kMaxRupees = 9999;
constexpr int kQuiver[3] = {20, 30, 50};
constexpr int kBombBag[3] = {10, 20, 30};

bool mapped(uint32_t a) { return rt_page_r[a >> 12] && rt_page_w[a >> 12]; }
bool in_ram(uint32_t a) { return a >= 0x02000000 && a < 0x02400000 && !(a & 3); }

uint32_t rd32(uint32_t a) {
    uint32_t v;
    memcpy(&v, rt_page_r[a >> 12] + (a & 0xFFC), 4);
    return v;
}
uint16_t rd16(uint32_t a) {
    uint16_t v;
    memcpy(&v, rt_page_r[a >> 12] + (a & 0xFFE), 2);
    return v;
}
uint8_t rd8(uint32_t a) { return rt_page_r[a >> 12][a & 0xFFF]; }
void wr32(uint32_t a, uint32_t v) { memcpy(rt_page_w[a >> 12] + (a & 0xFFC), &v, 4); }
void wr16(uint32_t a, uint16_t v) { memcpy(rt_page_w[a >> 12] + (a & 0xFFE), &v, 2); }
void wr8(uint32_t a, uint8_t v) { rt_page_w[a >> 12][a & 0xFFF] = v; }

// A call into the game's code, queued here between frames and made by the game's main
// loop at the start of its next frame (rt_main_loop, a hook in Game::Run before it
// checks the game card), where nothing is half-updated and the stack is the main
// thread's. Made only if that code is loaded (its overlay): the first 16 bytes of the
// function as in the ROM; otherwise the fallback, if any, changes the data alone.
struct GuestCall {
    uint32_t fn, sig[4], r[4];
    std::function<void()> fallback;
};
std::vector<GuestCall> g_calls;

// (Their addresses are the European version's; game_addrs() has the one being played's.
// Their first bytes are the same in every version.)
//   UnkStruct_027e0ce0::func_0208a318(int delta, bool hud, bool heal): what a heart
//   container does (maximum health +delta, clamped to 0..0x40; tells the HUD; heals)
constexpr uint32_t kMaxHealthAddSig[4] = {0xe92d4038, 0xe1a05000, 0xe1a04003, 0xe3510000};
//   UnkStruct_027e0ce0::func_0208a2c4(int delta, bool hud): health +delta (0..maximum)
constexpr uint32_t kHealthAddSig[4] = {0xe92d4008, 0xe3510000, 0x08bd8008, 0xe5d0c000};
//   UICounterManager::func_020cd458(ItemFlag, bool): the item button shows that item
constexpr uint32_t kHudItemSig[4] = {0xe92d40f8, 0xe59f403c, 0xe1a07000, 0xe5940000};

bool code_is(uint32_t fn, const uint32_t sig[4]) {
    for (int i = 0; i < 4; i++)
        if (!mapped(fn + 4 * i) || rd32(fn + 4 * i) != sig[i]) return false;
    return true;
}

void queue(uint32_t fn, const uint32_t sig[4], uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
           std::function<void()> fallback = {}) {
    GuestCall c{fn, {sig[0], sig[1], sig[2], sig[3]}, {r0, r1, r2, r3}, std::move(fallback)};
    g_calls.push_back(std::move(c));
}

bool heal_queued() {
    for (const GuestCall &c : g_calls)
        if (c.fn == game_addrs().health_add) return true;
    return false;
}

// The player's data and the inventory, in the adventure only.
bool find(uint32_t &player, uint32_t &inv) {
    if (!mapped(kPlayerData)) return false;
    player = rd32(kPlayerData);
    if (!in_ram(player) || !mapped(player)) return false;
    inv = rd32(player + 0x2c);
    uint32_t adventure = rd32(player + 0x34);
    return in_ram(inv) && mapped(inv) && mapped(inv + 0x1f) && in_ram(adventure);
}

// The adventure flags (see the top), in the adventure only.
bool story(uint32_t &flags) {
    uint32_t p, inv;
    if (!find(p, inv) || !mapped(kAdventure)) return false;
    uint32_t a = rd32(kAdventure);
    flags = a + 0x14;
    return in_ram(a) && mapped(flags) && mapped(flags + 0x7f);
}

// What is saved of the courses (see the top).
uint32_t saved_courses() {
    if (!mapped(game_addrs().saved_courses)) return 0;
    uint32_t g = rd32(game_addrs().saved_courses);
    return in_ram(g) && mapped(g) && mapped(g + 0xb2f) ? g : 0;
}

// The loaded course, if it is the scene's: not one being left, nor one still being built.
struct Loaded {
    uint32_t stage = 0;
    int scene = -1, course = -1;   // course -1: nothing of it is saved
    int rooms = 0;
    uint32_t record[CheatCourseMarks::kRooms] = {};
};
bool loaded(Loaded &l) {
    uint32_t p, inv;
    if (!find(p, inv) || !mapped(kArea) || !mapped(kCourseList) || !mapped(kCourseManager)) return false;
    uint32_t area = rd32(kArea), list = rd32(kCourseList), cm = rd32(kCourseManager);
    if (!in_ram(area) || !in_ram(list) || !in_ram(cm) || !mapped(area) || !mapped(list) || !mapped(cm)) return false;
    int scene = (int32_t)rd32(area);
    uint32_t table = rd32(list), stage = rd32(cm + 4);
    if (scene < 0 || scene >= 256 || !in_ram(table) || !in_ram(stage) || !mapped(stage) || !mapped(stage + 0xb3))
        return false;
    uint32_t entry = rd32(table + 4 * scene);
    if (!in_ram(entry) || !mapped(entry)) return false;
    int n = rd8(stage);
    if (n < 1 || n > CheatCourseMarks::kRooms || n != rd8(entry + 0x14)) return false;
    uint32_t records = rd32(stage + 0xa4);
    if (!in_ram(records) || !mapped(records)) return false;
    for (int k = 0; k < n; k++) {
        uint32_t rec = rd32(records + 4 * k), e = entry + 0x24 + 4 * k;
        if (!in_ram(rec) || !mapped(rec) || !mapped(rec + 0x4f) || rd8(rec) != rd8(e) || rd16(rec + 4) != rd16(e + 2))
            return false;
        l.record[k] = rec;
    }
    int course = rd8(entry + 0x17);
    l.stage = stage;
    l.scene = scene;
    l.course = course < CheatWorld::kCourses ? course : -1;
    l.rooms = n;
    return true;
}

}  // namespace

const CheatItemInfo kCheatItems[] = {
    {kItemSword, N_("Espada de aprendiz")},      {kItemShield, N_("Escudo")},
    {kItemWhirlwind, N_("Vórtice del viento")},  {kItemBoomerang, N_("Bumerán")},
    {kItemWhip, N_("Látigo")},                   {kItemBow, N_("Arco")},
    {kItemBombs, N_("Bombas")},                  {kItemSandRod, N_("Báculo de las Arenas")},
    {kItemPanFlute, N_("Flauta terrenal")},      {kItemRecruitUniform, N_("Uniforme de aprendiz")},
    {kItemScrollSpin, N_("Esgrimidorium: gran ataque circular")},
    {kItemScrollBeam, N_("Esgrimidorium: ondas con la espada")},
    {kItemLokomoSword, N_("Espada Trenebunda")}, {kItemAncientShield, N_("Escudo arcano")},
};
const int kCheatItemCount = (int)(sizeof kCheatItems / sizeof kCheatItems[0]);

const char *cheats_item_name(int item) {
    for (const CheatItemInfo &it : kCheatItems)
        if (it.id == item) return tr(it.name);
    return nullptr;
}

bool cheats_read_story(uint32_t flags[32]) {
    uint32_t a;
    if (!story(a)) return false;
    for (int i = 0; i < 32; i++) flags[i] = rd32(a + 4 * i);
    return true;
}

// Sets (or clears) those bits of a word, written only if that changes it.
static void change(uint32_t a, uint32_t bits, bool set) {
    uint32_t v = rd32(a), to = set ? v | bits : v & ~bits;
    if (to != v) wr32(a, to);
}

static void change_story(const uint32_t flags[32], bool set) {
    uint32_t a;
    if (!story(a)) return;
    for (int i = 0; i < 32; i++) change(a + 4 * i, flags[i], set);
}

void cheats_add_story(const uint32_t flags[32]) { change_story(flags, true); }
void cheats_clear_story(const uint32_t flags[32]) { change_story(flags, false); }

bool cheats_read_world(CheatWorld &w) {
    uint32_t g = saved_courses(), p, inv;
    if (!g || !find(p, inv)) return false;
    for (int i = 0; i < CheatWorld::kCourses; i++) w.courses[i] = rd32(g + 0x30 + 8 * i);
    for (int i = 0; i < CheatWorld::kRooms; i++)
        for (int j = 0; j < 2; j++) w.rooms[i][j] = rd32(g + 0x330 + 8 * i + 4 * j);
    Loaded l;   // the loaded course's, as they are now
    if (loaded(l)) {
        if (l.course >= 0) w.courses[l.course] = rd32(l.stage + 0xb0);
        for (int k = 0; k < l.rooms; k++) {
            uint32_t rec = l.record[k];
            int room = rd16(rec + 4);
            if (room >= CheatWorld::kRooms) continue;
            w.rooms[room][0] = rd32(rec + 0x4c);
            w.rooms[room][1] = rd32(rec + 0x1c);
        }
    }
    return true;
}

static void change_world(const CheatWorld &w, bool set) {
    uint32_t g = saved_courses(), p, inv;
    if (!g || !find(p, inv)) return;
    for (int i = 0; i < CheatWorld::kCourses; i++) change(g + 0x30 + 8 * i, w.courses[i], set);
    for (int i = 0; i < CheatWorld::kRooms; i++)
        for (int j = 0; j < 2; j++) change(g + 0x330 + 8 * i + 4 * j, w.rooms[i][j], set);
    Loaded l;   // and the loaded course's, which go back over those when it is left
    if (!loaded(l)) return;
    if (l.course >= 0) change(l.stage + 0xb0, w.courses[l.course], set);
    for (int k = 0; k < l.rooms; k++) {
        uint32_t rec = l.record[k];
        int room = rd16(rec + 4);
        if (room >= CheatWorld::kRooms) continue;
        change(rec + 0x4c, w.rooms[room][0], set);
        change(rec + 0x1c, w.rooms[room][1], set);
    }
}

void cheats_add_world(const CheatWorld &add) { change_world(add, true); }
void cheats_clear_world(const CheatWorld &clear) { change_world(clear, false); }

bool cheats_read_course_marks(CheatCourseMarks &m) {
    m = CheatCourseMarks();
    Loaded l;
    if (!loaded(l)) return false;
    m.scene = l.scene;
    m.stage = l.stage;
    m.course = rd32(l.stage + 0xac);
    m.rooms = l.rooms;
    for (int k = 0; k < l.rooms; k++) {
        uint32_t rec = l.record[k];
        m.room[k] = rd8(rec);
        m.marks[k][0] = rd32(rec + 0x20);
        for (int j = 0; j < 10; j++) m.marks[k][1 + j] = rd32(rec + 0x24 + 4 * j);
    }
    return true;
}

static void change_course_marks(const CheatCourseMarks &m, bool set) {
    Loaded l;
    if (!loaded(l) || l.scene != m.scene) return;
    change(l.stage + 0xac, m.course, set);
    for (int i = 0; i < m.rooms && i < CheatCourseMarks::kRooms; i++)
        for (int k = 0; k < l.rooms; k++) {
            uint32_t rec = l.record[k];
            if (rd8(rec) != m.room[i]) continue;
            change(rec + 0x20, m.marks[i][0], set);
            for (int j = 0; j < 10; j++) change(rec + 0x24 + 4 * j, m.marks[i][1 + j], set);
        }
}

void cheats_add_course_marks(const CheatCourseMarks &add) { change_course_marks(add, true); }
void cheats_clear_course_marks(const CheatCourseMarks &clear) { change_course_marks(clear, false); }

bool cheats_read(CheatState &s) {
    uint32_t p, inv;
    if (!find(p, inv)) return false;
    s.health = rd8(p);
    s.health_max = rd8(p + 1);
    s.equipped = (int32_t)rd32(inv);
    s.flags[0] = rd32(inv + 8);
    s.flags[1] = rd32(inv + 12);
    s.rupees = rd16(inv + 0x10);
    s.tears = rd8(inv + 0x16);
    s.keys = rd8(inv + 0x17);
    s.quiver = std::min<int>(rd8(inv + 0x18), 2);
    s.bomb_bag = std::min<int>(rd8(inv + 0x19), 2);
    s.arrows = rd8(inv + 0x1a);
    s.bombs = rd8(inv + 0x1b);
    s.potions[0] = rd8(inv + 0x1c);
    s.potions[1] = rd8(inv + 0x1d);
    return true;
}

int cheats_quiver_capacity(int level) { return kQuiver[std::clamp(level, 0, 2)]; }
int cheats_bomb_bag_capacity(int level) { return kBombBag[std::clamp(level, 0, 2)]; }

void cheats_set_rupees(int rupees) {
    uint32_t p, inv;
    if (find(p, inv)) wr16(inv + 0x10, (uint16_t)std::clamp(rupees, 0, kMaxRupees));
}

void cheats_set_hearts(int hearts) {
    uint32_t p, inv;
    if (!find(p, inv)) return;
    int max = std::clamp(hearts * 4, 4, kMaxHealth);
    // the latest one only: while the menu is open the game does not run the queued calls,
    // and each one adds up to the maximum it read (a slider sends one per step)
    g_calls.erase(std::remove_if(g_calls.begin(), g_calls.end(),
                                 [](const GuestCall &c) { return c.fn == game_addrs().max_health_add; }),
                  g_calls.end());
    queue(game_addrs().max_health_add, kMaxHealthAddSig, p, (uint32_t)(max - rd8(p + 1)), 1, 1, [p, max] {
        wr8(p + 1, (uint8_t)max);
        wr8(p, (uint8_t)max);
    });
}

void cheats_refill_health() {
    uint32_t p, inv;
    if (!find(p, inv) || heal_queued()) return;
    queue(game_addrs().health_add, kHealthAddSig, p, 0x40, 1, 0, [p] { wr8(p, rd8(p + 1)); });   // clamped to the maximum
}

void cheats_set_item(int item, bool have) {
    uint32_t p, inv;
    if (!find(p, inv) || item < 0 || item > 63) return;
    uint32_t a = inv + 8 + (item >> 5) * 4, bit = 1u << (item & 31);
    uint32_t flags = rd32(a);
    if (have == ((flags & bit) != 0)) return;
    wr32(a, have ? flags | bit : flags & ~bit);
    // as the game does when it gives them: the bow comes with a small quiver full of
    // arrows, the bombs with a small bag full; one taken away is no longer in Link's hand
    if (have && item == kItemBow) {
        wr8(inv + 0x18, 0);
        wr8(inv + 0x1a, (uint8_t)kQuiver[0]);
    }
    if (have && item == kItemBombs) {
        wr8(inv + 0x19, 0);
        wr8(inv + 0x1b, (uint8_t)kBombBag[0]);
    }
    // in Link's hand: a new item when he has none (as the game does), none when it goes
    bool equip = have && item <= kItemSandRod && (int32_t)rd32(inv) == -1;
    bool unequip = !have && (int32_t)rd32(inv) == item;
    if (!equip && !unequip) return;
    uint32_t hand = equip ? (uint32_t)item : 0xFFFFFFFFu;
    wr32(inv, hand);
    uint32_t hud = mapped(game_addrs().hud_manager) ? rd32(game_addrs().hud_manager) : 0;
    if (in_ram(hud)) queue(game_addrs().hud_item, kHudItemSig, hud, hand, 0, 0);
}

void cheats_set_quiver(int level) {
    uint32_t p, inv;
    if (!find(p, inv)) return;
    level = std::clamp(level, 0, 2);
    wr8(inv + 0x18, (uint8_t)level);
    wr8(inv + 0x1a, (uint8_t)kQuiver[level]);
}

void cheats_set_bomb_bag(int level) {
    uint32_t p, inv;
    if (!find(p, inv)) return;
    level = std::clamp(level, 0, 2);
    wr8(inv + 0x19, (uint8_t)level);
    wr8(inv + 0x1b, (uint8_t)kBombBag[level]);
}

void cheats_refill_ammo() {
    uint32_t p, inv;
    if (!find(p, inv)) return;
    uint32_t flags = rd32(inv + 8);
    if (flags & (1u << kItemBow)) wr8(inv + 0x1a, (uint8_t)kQuiver[std::min<int>(rd8(inv + 0x18), 2)]);
    if (flags & (1u << kItemBombs)) wr8(inv + 0x1b, (uint8_t)kBombBag[std::min<int>(rd8(inv + 0x19), 2)]);
}

void cheats_set_potion(int slot, int kind) {
    uint32_t p, inv;
    if (find(p, inv) && slot >= 0 && slot < 2) wr8(inv + 0x1c + slot, (uint8_t)std::clamp(kind, 0, 3));
}

void cheats_set_tears(int n) {
    uint32_t p, inv;
    if (find(p, inv)) wr8(inv + 0x16, (uint8_t)std::clamp(n, 0, 3));
}

void cheats_set_keys(int n) {
    uint32_t p, inv;
    if (find(p, inv)) wr8(inv + 0x17, (uint8_t)std::clamp(n, 0, 8));
}

void cheats_frame() {
    if (!g_cfg.cheat_health && !g_cfg.cheat_ammo) return;
    uint32_t p, inv;
    if (!find(p, inv)) return;
    // not while dying (health 0): the game would be left with Link down and alive
    if (g_cfg.cheat_health && rd8(p) != 0 && rd8(p) < rd8(p + 1)) cheats_refill_health();
    if (g_cfg.cheat_ammo) cheats_refill_ammo();
}

void cheats_run_queued(CPU *cpu) {
    if (g_calls.empty()) return;
    std::vector<GuestCall> calls;
    calls.swap(g_calls);
    uint32_t keep[5] = {cpu->r[0], cpu->r[1], cpu->r[2], cpu->r[3], cpu->r[12]};
    for (GuestCall &c : calls) {
        if (!code_is(c.fn, c.sig)) {
            if (c.fallback) c.fallback();
            continue;
        }
        for (int i = 0; i < 4; i++) cpu->r[i] = c.r[i];
        call_guest(cpu, c.fn);
    }
    for (int i = 0; i < 4; i++) cpu->r[i] = keep[i];
    cpu->r[12] = keep[4];
}

}  // namespace rt
