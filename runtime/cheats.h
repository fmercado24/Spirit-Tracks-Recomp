// Cheats: the adventure's own data (hearts, rupees, items, ammunition...) read and
// changed between frames, from the F1 menu (cheats.cpp).
#pragma once

#include <cstdint>

extern "C" {
#include "recomp.h"
}

namespace rt {

// Items, as the game numbers its inventory flags (Inventory::SetFlag).
enum CheatItem : int {
    kItemWhirlwind = 0, kItemBoomerang = 1, kItemWhip = 2, kItemBow = 3, kItemBombs = 4, kItemSandRod = 5,
    kItemShield = 16, kItemSword = 17, kItemLokomoSword = 18, kItemRecruitUniform = 19, kItemScrollBeam = 20,
    kItemScrollSpin = 21, kItemAncientShield = 22, kItemPanFlute = 23,
};

// The items the F1 menu offers, in its order, with their names in the game (Spanish).
struct CheatItemInfo {
    int id;
    const char *name;
};
extern const CheatItemInfo kCheatItems[];
extern const int kCheatItemCount;
const char *cheats_item_name(int item);    // nullptr for one not in that list

struct CheatState {
    int health = 0, health_max = 0;   // quarter hearts
    int rupees = 0;
    uint32_t flags[2] = {};           // items (CheatItem bits)
    int equipped = -1;                // CheatItem, -1 none
    int tears = 0, keys = 0;          // tears of light (Tower of Spirits), small keys (this dungeon)
    int quiver = 0, bomb_bag = 0;     // 0..2: small, medium, large
    int arrows = 0, bombs = 0;
    int potions[2] = {};              // 0 none, 1 red, 2 purple, 3 yellow
};

// False outside the adventure (title screen, file select...): nothing to change then.
bool cheats_read(CheatState &s);

int cheats_quiver_capacity(int level);     // arrows
int cheats_bomb_bag_capacity(int level);   // bombs

void cheats_set_rupees(int rupees);
void cheats_set_hearts(int hearts);        // heart containers (and refills them)
void cheats_refill_health();
void cheats_set_item(int item, bool have);
void cheats_set_quiver(int level);         // and fills it
void cheats_set_bomb_bag(int level);       // and fills it
void cheats_refill_ammo();
void cheats_set_potion(int slot, int kind);
void cheats_set_tears(int n);
void cheats_set_keys(int n);

// The story: the game's 1024 adventure flags, the marks its events and people check
// (what has happened, who has been met, which tracks are back...). False outside the
// adventure.
bool cheats_read_story(uint32_t flags[32]);
void cheats_add_story(const uint32_t flags[32]);     // sets these too
void cheats_clear_story(const uint32_t flags[32]);   // clears these

// The world: the marks the game keeps of each course (a dungeon, a village, a field...)
// and of each room in it: chests opened, doors unlocked, switches that stay pressed...
// saved with the adventure. False outside the adventure.
struct CheatWorld {
    static constexpr int kCourses = 96, kRooms = 256;
    uint32_t courses[kCourses] = {};   // a course's marks
    uint32_t rooms[kRooms][2] = {};    // a room's marks (two words)
};
bool cheats_read_world(CheatWorld &w);
void cheats_add_world(const CheatWorld &add);       // sets these too
void cheats_clear_world(const CheatWorld &clear);   // clears these

// The marks of the course Link is in that last only while he is there (switches held,
// rooms cleared, torches lit...). False when no course is loaded (the train, a menu,
// between scenes).
struct CheatCourseMarks {
    static constexpr int kRooms = 48, kWords = 11;
    int scene = -1;
    uint32_t stage = 0;                       // where the game keeps them (here: a scene
                                              // loaded again starts its marks over)
    uint32_t course = 0;                      // the course's
    int rooms = 0;
    uint8_t room[kRooms] = {};                // each room's number
    uint32_t marks[kRooms][kWords] = {};      // and its marks
};
bool cheats_read_course_marks(CheatCourseMarks &m);
void cheats_add_course_marks(const CheatCourseMarks &add);       // only in that scene: sets these
void cheats_clear_course_marks(const CheatCourseMarks &clear);   // only in that scene: clears these

// Once per frame: the cheats that stay on (infinite health, infinite ammunition).
void cheats_frame();

// The game's main loop, at the start of a frame (rt_main_loop): the calls into the
// game's code that the cheats above have queued.
void cheats_run_queued(CPU *cpu);

}  // namespace rt
