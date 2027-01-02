// Gamepad-style controls for a touch-screen game. On foot and on the train everything is
// done with the stylus; here the sticks and the buttons become those same touches and
// gestures, so the game's own controls do the rest.
//
// On foot, aimed from where Link stands on the touch screen (walking or running by
// distance, talking, the sword, rolls...):
//   move    hold the stylus in the stick's direction, nearer (walk) or farther (run)
//   talk    a tap on the nearest person Link faces (he walks up and talks), else just
//           in front of him: examine, pick up, throw
//   sword   a tap on the nearest enemy within reach, the stick's way first (the game's
//           "ataque a un objetivo fijado": Link leaps at it); with none, a quick slide
//           across in front of him (side slash, alternating sides); held, then let go:
//           a large circle around him (spin attack), or held longer with the
//           Esgrimidorium of the great spin, three circles in a row (great spin attack)
//   roll    a quick double tap towards where he goes
//
// With an item (the item button: the DS R held while it is, so the item is out and Link
// stands), aimed from Link with the left stick, used when the button is let go (or with the
// sword button while it is held, to keep it out):
//   Bow, Bombs   a tap where it aims (an arrow shot there, a bomb thrown there)
//   Whip         a line drawn from Link to there
//   Boomerang,   a line drawn from Link along the way the aim went (the Boomerang flies
//   Sand Rod     it, the sand rises along it)
//   Whirlwind    the stylus held there while the button is (Link faces it), then a puff
//                into the microphone
// Until the stick moves, it aims at the nearest enemy ahead, or just ahead of Link.
//
// A question: its answers are speech bubbles on the touch screen, which only a touch picks;
// up / down choose one (the pointer shows which) and the talk button touches it.
//
// On the train, the cab on the touch screen (Screen/Layout/TrainM.bin; the touch zones of
// its Handle and Whistle parts are in their .bnbl files):
//   gear lever   (stick up / down: a notch a push, held: another every 0.4 s) at the right
//                edge. The knob is at the current gear (x 221; y 89 full speed, 102 slow,
//                119 stop, 134 reverse) and follows the stylus's height when dragged slowly
//                (2 px a frame; faster drags are lost): let go at y 70 / 100 / 118 / 140.
//                A tap does nothing.
//   fork lever   (stick left / right) shown at the bottom centre before a fork: its handle
//                (over the sign of the way it points) grabbed and slid over the other sign
//                (its touch zones: x 87-127 and 130-168, y 138-194)
//   whistle      (roll button, held) the cord at the top right pulled down, (232,22) to
//                (232,72), and kept there
//   cannon       (sword button) a tap on the nearest enemy in sight, else straight ahead
//   look around  (right stick) the stylus held at the edge of the screen that way: the
//                camera turns while it is there, and stays when it is lifted
// The buttons the DS has do the same there as on foot (Y the menu bar, B the map) and
// A passes the messages. Left-handed games (the game's own option; TrainM_L) have the
// lever, the whistle and the menu button on the left: told by where the lever's sprites are.
//
// What is read from the game's memory (Spirit Tracks EUR; found by comparing memory dumps
// while Link walks and while the train runs, ST_DUMP):
//   0x027e0994  current game mode manager; its vtable is 0x020d7c18 in adventure mode
//   0x027e0210  NNS G3D projection matrix (MtxFx44)   0x027e0254  camera matrix (MtxFx43)
//   0x027e05cc  Link's position (VecFx32, feet)       0x027e05fc  where he faces (s16)
//   0x027e0478  the player on land (UnkStruct_027e0ce0_40; on the train its memory holds
//               the train's instead): +0x104 (0x027e057c) its flags (u16): bit 2 the game
//               has taken Link this frame (talking, walking up to someone, doors, cutscenes),
//               10 he may not move this frame (just after that, or while Zelda is steered,
//               bit 5), 8 and 9 an item is out (R held, or readied from its icon: the stylus
//               uses it, Link stands; set 3 frames after R is pressed, cleared while the
//               item is away, a Boomerang in flight). The other bits do not stop him: 0, 1
//               and 3 follow touches, 4 Zelda is with him (the Tower of Spirits), 6 and 7
//               her too
//   0x027e0ce4  actor manager: {Actor **begin, ?, Actor **end}; an actor has its
//               position (VecFx32) at +4, 0x1f at +0x44 if it is a person, its flags at
//               +0x58 (bit 0 alive, 1 visible) and its profile (type) at +0x90
//   enemies     a profile that is an ActorProfile_Derived1 (its vtable's second entry is
//               0x02097944, which returns the part at +0x3c) with +0x3c+0x15 set: the
//               profiles of Keese, Spinuts, ChuChus, Like Likes, ghosts, spiders... set
//               it, soldiers and Zelda don't (an old man does, but he is a person)
//   0x027e0ce0  the player's data; +0x2c the inventory: the item in Link's hand at +0
//               (ItemFlag: 0 Whirlwind, 1 Boomerang, 2 Whip, 3 Bow, 4 Bombs, 5 Sand Rod;
//               -1 none), its item flags at +8 (bit 21: the Esgrimidorium of the great
//               spin attack); +0x40 0x027e0478 while
//               the player is on land (null on the train and in cutscene scenes)
//   0x027e09a0  the course table ({entry **}); 0x027e09a4 the current course ({id}):
//               entries[id]+0x10 is its type and 0x020b21c4[type] its kind, 0x1e for the
//               train's courses (0x1d on land)
//   0x0214194c  the train's gear (overlay 26, the train's): 3 full speed, 2 slow, 1 stop,
//               0 reverse
//   OAM         the touch screen's sprites (engine A's, or B's with the 3D above): a
//               question's answers are rows of opaque 32x32 sprites of palette 14 (the
//               message window behind them is semi-transparent), each with its text in
//               palette 15 inside
// (Layouts from the zeldaret/st decompilation: Actor.hpp, ItemManager.hpp.)
// The game measures touches from 0.5 units above Link's feet; so does this. Touching a
// person, even from afar, makes Link walk up to them and talk.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

#include "machine.h"
#include "padtouch.h"

namespace rt {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kGameModeMgr = 0x027e0994;
constexpr uint32_t kAdventureVtable = 0x020d7c18;
constexpr uint32_t kProjMtx = 0x027e0210;
constexpr uint32_t kCameraMtx = 0x027e0254;
constexpr uint32_t kLinkPos = 0x027e05cc;
constexpr uint32_t kLinkAngle = 0x027e05fc;
constexpr uint32_t kLandPlayer = 0x027e0478;
constexpr uint32_t kLandFlags = kLandPlayer + 0x104;
constexpr uint16_t kItemOut = 1 << 8 | 1 << 9;
constexpr uint16_t kLinkTaken = 1 << 2 | 1 << 5 | kItemOut | 1 << 10;
constexpr uint32_t kActorMgr = 0x027e0ce4;
constexpr uint32_t kKindPerson = 0x1f;
constexpr uint32_t kProfileDerived1Part = 0x02097944;
constexpr uint32_t kPlayerData = 0x027e0ce0;
constexpr uint32_t kItemGreatSpin = 21;
constexpr uint32_t kCourseList = 0x027e09a0;
constexpr uint32_t kCourseNow = 0x027e09a4;
constexpr uint32_t kCourseKinds = 0x020b21c4;
constexpr uint32_t kKindTrain = 0x1e;
constexpr uint32_t kTrainGear = 0x0214194c;

// guest memory (RAM and TCM pages only; 0 elsewhere)
uint32_t rd32(uint32_t a) {
    const uint8_t *p = rt_page_r[a >> 12];
    if (!p) return 0;
    uint32_t v;
    memcpy(&v, p + (a & 0xFFC), 4);
    return v;
}

uint16_t rd16(uint32_t a) {
    const uint8_t *p = rt_page_r[a >> 12];
    if (!p) return 0;
    uint16_t v;
    memcpy(&v, p + (a & 0xFFE), 2);
    return v;
}

uint8_t rd8(uint32_t a) {
    const uint8_t *p = rt_page_r[a >> 12];
    return p ? p[a & 0xFFF] : 0;
}

struct Vec2 {
    float x, y;
};

bool in_ram(uint32_t a) { return a >= 0x02000000 && a < 0x02400000 && !(a & 3); }

struct View {
    int32_t P[16], C[12];   // projection and camera
    double pos[3];          // Link, 0.5 units above his feet (fx32)
    Vec2 link;              // there on the touch screen (DS pixels)
    Vec2 face;              // unit vector: where he faces, on screen
    bool item_out;          // an item in his hand (the stylus uses it)
};

// world (fx32) -> touch screen pixels; false if behind the camera
bool project(const int32_t P[16], const int32_t C[12], const double w[3], Vec2 &out) {
    double cam[3], clip[4];
    for (int c = 0; c < 3; c++) cam[c] = (w[0] * C[c] + w[1] * C[3 + c] + w[2] * C[6 + c]) / 4096.0 + C[9 + c];
    for (int c = 0; c < 4; c++) clip[c] = (cam[0] * P[c] + cam[1] * P[4 + c] + cam[2] * P[8 + c]) / 4096.0 + P[12 + c];
    if (clip[3] <= 1.0) return false;
    out.x = (float)((clip[0] / clip[3] + 1.0) * 128.0);
    out.y = (float)((1.0 - clip[1] / clip[3]) * 96.0);
    return true;
}

// The projection and camera matrices of the 3D world. Some frames leave others there: with
// the Whirlwind out, every other frame an orthographic projection and no camera (its aiming
// line, drawn flat); then the last perspective ones.
void read_camera(int32_t P[16], int32_t C[12]) {
    static int32_t lastP[16], lastC[12];
    static bool have;
    for (int i = 0; i < 16; i++) P[i] = (int32_t)rd32(kProjMtx + 4 * i);
    for (int i = 0; i < 12; i++) C[i] = (int32_t)rd32(kCameraMtx + 4 * i);
    if (P[11] != 0) {   // perspective: w from the depth
        memcpy(lastP, P, sizeof lastP);
        memcpy(lastC, C, sizeof lastC);
        have = true;
    } else if (have) {
        memcpy(P, lastP, sizeof lastP);
        memcpy(C, lastC, sizeof lastC);
    }
}

// Link on foot, under the player's control, with the 3D world on the touch screen:
// then the gestures apply. item_ok: also with an item out.
bool read_view(Machine &m, View &v, bool item_ok = false) {
    uint32_t mgr = rd32(kGameModeMgr);
    if ((mgr >> 24) != 0x02 || rd32(mgr) != kAdventureVtable) return false;
    if (m.PowerControl9 & (1 << 15)) return false;   // the 3D is on the top screen (e.g. the map below)
    uint32_t player = rd32(kPlayerData);
    if (!in_ram(player) || rd32(player + 0x40) != kLandPlayer) return false;   // the train...
    uint16_t flags = rd16(kLandFlags);
    if (flags & (item_ok ? kLinkTaken & ~kItemOut : kLinkTaken)) return false;   // talking, a cutscene...
    v.item_out = (flags & kItemOut) != 0;
    read_camera(v.P, v.C);
    v.pos[0] = (int32_t)rd32(kLinkPos);
    v.pos[1] = (int32_t)rd32(kLinkPos + 4) + 2048.0;
    v.pos[2] = (int32_t)rd32(kLinkPos + 8);
    if (!project(v.P, v.C, v.pos, v.link)) return false;
    if (v.link.x < -8 || v.link.x > 264 || v.link.y < -8 || v.link.y > 200) return false;
    // facing: 0 = +z (towards the camera), 0x4000 = +x
    double a = (int16_t)rd16(kLinkAngle) * (kPi / 32768.0);
    double ahead[3] = {v.pos[0] + std::sin(a) * 4096.0, v.pos[1], v.pos[2] + std::cos(a) * 4096.0};
    Vec2 f;
    v.face = {0, 1};
    if (project(v.P, v.C, ahead, f)) {
        float dx = f.x - v.link.x, dy = f.y - v.link.y, len = std::sqrt(dx * dx + dy * dy);
        if (len > 0.5f) v.face = {dx / len, dy / len};
    }
    return true;
}

// The person to talk to: the nearest one on screen within 4 units, ahead of Link
// (dir, on screen) counting more than to a side; behind him only when right next to him.
bool find_person(const View &v, Vec2 dir, Vec2 &at) {
    uint32_t mgr = rd32(kActorMgr);
    if (!in_ram(mgr)) return false;
    uint32_t begin = rd32(mgr), end = rd32(mgr + 8);
    if (!in_ram(begin) || end < begin || end - begin > 4 * 1024) return false;
    double best = 1e9;
    for (uint32_t p = begin; p < end; p += 4) {
        uint32_t a = rd32(p);
        if (!in_ram(a) || (rd32(a + 0x44) & 0xFF) != kKindPerson) continue;
        double body[3] = {(double)(int32_t)rd32(a + 4), (double)(int32_t)rd32(a + 8) + 2048.0,
                          (double)(int32_t)rd32(a + 12)};
        double dx = (body[0] - v.pos[0]) / 4096.0, dz = (body[2] - v.pos[2]) / 4096.0;
        double dist = std::sqrt(dx * dx + dz * dz);
        if (dist < 0.25 || dist > 4.0) continue;
        Vec2 s;
        if (!project(v.P, v.C, body, s) || s.x < 6 || s.x > 250 || s.y < 6 || s.y > 186) continue;
        float sx = s.x - v.link.x, sy = s.y - v.link.y, sl = std::sqrt(sx * sx + sy * sy);
        float ahead = sl > 1.0f ? (sx * dir.x + sy * dir.y) / sl : 1.0f;
        if (ahead < -0.2f && dist > 1.5) continue;
        double score = dist * (2.0 - ahead);
        if (score < best) {
            best = score;
            at = s;
        }
    }
    return best < 1e9;
}

bool is_enemy(uint32_t a) {
    if ((rd32(a + 0x58) & 3) != 3 || (rd32(a + 0x44) & 0xFF) == kKindPerson) return false;
    uint32_t prof = rd32(a + 0x90);
    if (!in_ram(prof)) return false;
    uint32_t vt = rd32(prof);
    return in_ram(vt) && rd32(vt + 4) == kProfileDerived1Part && rd8(prof + 0x3c + 0x15) != 0;
}

// The enemy to attack: the nearest one on screen within reach (units), ahead of Link (dir)
// counting more than to a side, behind him only when right next to him.
bool find_enemy(const View &v, Vec2 dir, Vec2 &at, double reach = 4.0) {
    uint32_t mgr = rd32(kActorMgr);
    if (!in_ram(mgr)) return false;
    uint32_t begin = rd32(mgr), end = rd32(mgr + 8);
    if (!in_ram(begin) || end < begin || end - begin > 4 * 1024) return false;
    double best = 1e9;
    for (uint32_t p = begin; p < end; p += 4) {
        uint32_t a = rd32(p);
        if (!in_ram(a) || !is_enemy(a)) continue;
        double body[3] = {(double)(int32_t)rd32(a + 4), (double)(int32_t)rd32(a + 8) + 2048.0,
                          (double)(int32_t)rd32(a + 12)};
        double dx = (body[0] - v.pos[0]) / 4096.0, dz = (body[2] - v.pos[2]) / 4096.0;
        double dist = std::sqrt(dx * dx + dz * dz);
        if (dist > reach || std::fabs(body[1] - v.pos[1]) > 3.0 * 4096) continue;
        Vec2 s;
        if (!project(v.P, v.C, body, s) || s.x < 4 || s.x > 252 || s.y < 4 || s.y > 188) continue;
        float sx = s.x - v.link.x, sy = s.y - v.link.y, sl = std::sqrt(sx * sx + sy * sy);
        float ahead = sl > 1.0f ? (sx * dir.x + sy * dir.y) / sl : 1.0f;
        if (ahead < -0.2f && dist > 1.5) continue;
        double score = dist * (2.0 - ahead);
        if (score < best) {
            best = score;
            at = s;
        }
    }
    return best < 1e9;
}

bool has_great_spin() {
    uint32_t player = rd32(kPlayerData);
    if (!in_ram(player)) return false;
    uint32_t inv = rd32(player + 0x2c);
    return in_ram(inv) && (rd32(inv + 8) >> kItemGreatSpin) & 1;
}

struct Pt {
    int16_t x, y;   // x < 0: no touch this frame
};
constexpr Pt kUp = {-1, -1};

std::deque<Pt> g_gesture;   // one point per frame, played before anything else
bool g_touched;             // the stylus was down last frame
bool g_prev_talk, g_prev_sword, g_prev_roll;
int g_sword_held;           // frames the sword button has been held
bool g_spin_armed, g_great_armed;
int g_slash_side = 1;
Vec2 g_last_dir = {0, 1};   // stick direction, for actions right after moving

Pt clamp_pt(float x, float y) {
    return {(int16_t)std::clamp((int)std::lround(x), 1, 254), (int16_t)std::clamp((int)std::lround(y), 1, 190)};
}

// The game only sees a touch, or the stylus lifted, that lasts 3 frames or more (2 do
// nothing at all), so every gesture lifts the stylus that long before and after.
constexpr int kSettle = 3;

void lift() {
    for (int i = 0; i < kSettle; i++) g_gesture.push_back(kUp);
}

void begin_gesture() {
    g_gesture.clear();
    if (g_touched) lift();
}

void add(float x, float y, int frames = 1) {
    for (int i = 0; i < frames; i++) g_gesture.push_back(clamp_pt(x, y));
}

void tap(Vec2 at) {
    begin_gesture();
    add(at.x, at.y, kSettle);
    lift();
}

void double_tap(Vec2 at) {
    begin_gesture();
    add(at.x, at.y, kSettle);
    lift();
    add(at.x, at.y, kSettle);
    lift();
}

// a quick slide across in front of Link, perpendicular to d
void slash(Vec2 l, Vec2 d, int side) {
    Vec2 p = {-d.y * side, d.x * side};
    Vec2 c = {l.x + d.x * 22, l.y + d.y * 22};
    begin_gesture();
    const int n = 8;
    for (int i = 0; i < n; i++) {
        float t = -1.0f + 2.0f * i / (n - 1);
        add(c.x + p.x * 20 * t, c.y + p.y * 20 * t);
    }
    lift();
}

// a large circle around Link, starting in front of him. The great spin attack is three
// circles in a row ("traza rápidamente tres círculos seguidos"): a circle finished while
// Link spins queues one more spin (only one), and with the Esgrimidorium the third spin
// is the great one. So each circle takes about as long as a spin: 25 frames (tried: at 16
// the third circle falls in the first spin and is lost; 24 and 29 work).
void spin(Vec2 l, Vec2 d, bool great = false) {
    float a0 = std::atan2(d.y, d.x);
    begin_gesture();
    const int n = great ? 79 : 22;
    const double turns = great ? 3.15 : 1.15;
    for (int i = 0; i <= n; i++) {
        float a = a0 + (float)(2.0 * kPi * turns) * i / n;
        add(l.x + std::cos(a) * 40, l.y + std::sin(a) * 34);
    }
    lift();
}

// Where to hold the stylus to move: the stick's direction (its dead zone already
// taken out), 18 px (slow walk) to 84 px (full run; the game runs from 80 px) away,
// kept on the screen and off the corners where the touch buttons are.
bool move_point(Vec2 l, float mx, float my, Pt &out) {
    float mag = std::sqrt(mx * mx + my * my);
    if (mag < 0.01f) return false;
    float dx = mx / mag, dy = my / mag;
    float k = std::min(1.0f, mag);
    float dist = 18.0f + 66.0f * std::sqrt(k);
    for (; dist >= 12.0f; dist -= 4.0f) {
        float x = l.x + dx * dist, y = l.y + dy * dist;
        bool on_screen = x >= 1 && x <= 254 && y >= 1 && y <= 190;
        bool on_button = (y > 164 && (x < 52 || x > 204)) || (y < 30 && x > 212);
        if (on_screen && !on_button) {
            out = clamp_pt(x, y);
            return true;
        }
    }
    return false;
}

// ---- the train ----

// Driving the train: adventure mode, the 3D (the cab) on the touch screen, on a course of
// the train's kind.
bool train_view(Machine &m) {
    uint32_t mgr = rd32(kGameModeMgr);
    if ((mgr >> 24) != 0x02 || rd32(mgr) != kAdventureVtable) return false;
    if (m.PowerControl9 & (1 << 15)) return false;   // the map on the touch screen
    uint32_t list = rd32(kCourseList), now = rd32(kCourseNow);
    if (!in_ram(list) || !in_ram(now)) return false;
    uint32_t entries = rd32(list), id = rd32(now);
    if (!in_ram(entries) || id >= 256) return false;
    uint32_t e = rd32(entries + 4 * id);
    if (!in_ram(e)) return false;
    uint32_t type = rd32(e + 0x10);
    return type < 64 && rd32(kCourseKinds + 4 * type) == kKindTrain;
}

// What the touch screen shows of the cab (its sprites: the train's screen has no 2D
// backgrounds): the gear lever's (palettes 7 and 8) at the right edge between the whistle
// and the menu button (y 56-150), or at the left one in a left-handed game; the fork
// lever's handle (palette 10, 32 px wide) over the sign of the way it points, left (x 89)
// or right, at the bottom (y 138 on); and a message window, whose frame and text use the
// last two palettes (14 and 15), which nothing else in the cab does.
struct Cab {
    bool lever = false;   // the gear lever is shown (not behind the menu bar...)
    bool left = false;    // ...at the left edge: a left-handed game
    bool message = false;
    float fork = -1;      // the fork lever's handle: its centre (x), -1 not shown
};

Cab read_cab(Machine &m) {
    static bool left;
    static int votes;
    const uint8_t *oam = &m.GPU.OAM[0];   // engine A: the touch screen while driving
    int l = 0, r = 0, text = 0;
    float fork = -1;
    for (int i = 0; i < 128; i++) {
        const uint8_t *o = oam + i * 8;
        int a0 = o[0] | o[1] << 8, a1 = o[2] | o[3] << 8, a2 = o[4] | o[5] << 8;
        if ((a0 & 0x300) == 0x200) continue;   // hidden
        int y = a0 & 0xFF, x = a1 & 0x1FF;
        if (x >= 256) x -= 512;
        if (y >= 192) y -= 256;
        int pal = a2 >> 12;
        if (pal >= 14) text++;
        if (pal == 10 && y >= 130 && x >= 60 && x <= 180 && fork < 0) fork = x + 16.0f;
        if ((pal != 7 && pal != 8) || y < 56 || y > 150 || x < -64) continue;
        if (x >= 200) r++;
        else if (x < 40) l++;
    }
    // the side: kept while unclear, changed after a second of the other
    bool want = (r && !l) ? false : (l && !r) ? true : left;
    votes = want != left ? votes + 1 : 0;
    if (votes >= 60) {
        left = want;
        votes = 0;
    }
    return {r > 0 || l > 0, left, text >= 3, fork};
}

// The lever's knob at each gear (0 reverse, 1 stop, 2 slow, 3 full speed) and where to let
// it go for each (right-handed; the left-handed lever is at 258 - x).
constexpr float kKnobX = 221;
constexpr float kGearAt[4] = {134, 119, 102, 89};
constexpr float kGearTo[4] = {140, 118, 100, 70};

struct Train {
    int target = -1;           // the gear asked for (-1: none)
    int tries = 0;             // drags made for it
    int settle = 0;            // frames left to wait after a drag, for the gear to change
    int ydir = 0, yheld = 0;   // the stick pushed up (1) or down (-1), and for how long
    int xdir = 0;              // pushed left (-1) or right (1)
    int fork = 0;              // the way asked of the fork lever (-1 left, 1 right; 0 none)
    int fork_tries = 0;
    bool whistle = false;      // the cord held down
    bool looking = false;      // the stylus at an edge (right stick)
    Vec2 look;                 // there
};
Train g_train;
int g_up;          // frames the stylus has been up
bool g_camera;     // the right stick looks around (the train, no message)

void lever_drag(float x, float from, float to) {
    begin_gesture();
    add(x, from, 6);
    int n = std::max(1, (int)std::ceil(std::fabs(to - from) / 2.0f));
    for (int i = 1; i <= n; i++) add(x, from + (to - from) * i / n);
    add(x, to, 6);
    lift();
}

// the fork lever's handle, grabbed where it is and slid over the other sign (the centres
// of its touch zones: x 107 and 149)
void fork_slide(float from, int side) {
    float to = side < 0 ? 107 : 149;
    if ((to - from) * side <= 4) return;   // already that way
    begin_gesture();
    add(from, 152, 4);
    for (int i = 1; i <= 10; i++) add(from + (to - from) * i / 10, 152);
    add(to, 152, 4);
    lift();
}

void whistle_pull(float x) {
    begin_gesture();
    add(x, 22, 6);
    for (int i = 1; i <= 10; i++) add(x, 22 + 5.0f * i);   // then held at (x, 72)
}

// Not on the cab's controls: the whistle and the gear lever at the right edge, the menu
// button at the bottom right (mirrored when left-handed), the fork lever at the bottom.
bool cab_free(float x, float y, bool left) {
    float rx = left ? 255 - x : x;
    if (rx >= 205 && y <= 152) return false;
    if (rx >= 196 && y >= 164) return false;
    if (x >= 84 && x <= 172 && y >= 136) return false;
    return true;
}

// The cannon's target: the enemy in sight nearest to Link (on the train), within 40 units.
bool find_target(bool left, Vec2 &at) {
    int32_t P[16], C[12];
    read_camera(P, C);
    double me[3] = {(double)(int32_t)rd32(kLinkPos), (double)(int32_t)rd32(kLinkPos + 4),
                    (double)(int32_t)rd32(kLinkPos + 8)};
    uint32_t mgr = rd32(kActorMgr);
    if (!in_ram(mgr)) return false;
    uint32_t begin = rd32(mgr), end = rd32(mgr + 8);
    if (!in_ram(begin) || end < begin || end - begin > 4 * 1024) return false;
    double best = 40.0;
    bool found = false;
    for (uint32_t p = begin; p < end; p += 4) {
        uint32_t a = rd32(p);
        if (!in_ram(a) || !is_enemy(a)) continue;
        double body[3] = {(double)(int32_t)rd32(a + 4), (double)(int32_t)rd32(a + 8) + 2048.0,
                          (double)(int32_t)rd32(a + 12)};
        double dx = (body[0] - me[0]) / 4096.0, dy = (body[1] - me[1]) / 4096.0, dz = (body[2] - me[2]) / 4096.0;
        double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        Vec2 s;
        if (dist >= best || !project(P, C, body, s) || s.x < 4 || s.x > 252 || s.y < 4 || s.y > 188 ||
            !cab_free(s.x, s.y, left))
            continue;
        best = dist;
        at = s;
        found = true;
    }
    return found;
}

// The right stick: the stylus held at the edge of the screen in its direction. Where that
// is on a control, the stylus goes down on the nearest free part of the edge and slides
// there (a touch that starts at the edge looks around wherever it goes).
void look_around(const PadInput &in, bool left, Pt &p) {
    Train &t = g_train;
    float mag = std::sqrt(in.look_x * in.look_x + in.look_y * in.look_y);
    if (mag < (t.looking ? 0.25f : 0.35f)) {
        t.looking = false;
        return;
    }
    float dx = in.look_x / mag, dy = in.look_y / mag;
    float s = std::min(std::fabs(dx) > 1e-3f ? 125.5f / std::fabs(dx) : 1e9f,
                       std::fabs(dy) > 1e-3f ? 93.5f / std::fabs(dy) : 1e9f);
    Vec2 to = {128 + dx * s, 96 + dy * s};   // on the edge: x 2-253, y 2-189
    if (!t.looking) {
        if (g_up < kSettle) return;   // lifted long enough after the last touch
        Vec2 best = to;
        float bd = 1e9f;
        for (int i = 0; i < 2 * (252 + 188); i += 4) {   // around the edge
            Vec2 b = i < 252 ? Vec2{2.0f + i, 2} : i < 440 ? Vec2{253, 2.0f + (i - 252)}
                   : i < 692 ? Vec2{253.0f - (i - 440), 189} : Vec2{2, 189.0f - (i - 692)};
            float d = std::hypot(b.x - to.x, b.y - to.y);
            if (d < bd && cab_free(b.x, b.y, left)) {
                bd = d;
                best = b;
            }
        }
        t.look = best;
        t.looking = true;
    } else {
        float ex = to.x - t.look.x, ey = to.y - t.look.y, d = std::hypot(ex, ey);
        if (d > 8) t.look = {t.look.x + ex / d * 8, t.look.y + ey / d * 8};
        else t.look = to;
    }
    p = clamp_pt(t.look.x, t.look.y);
}

Pt train_frame(const Cab &cab, const PadInput &in, bool roll, bool sword) {
    Train &t = g_train;
    bool left = cab.left;
    float knob_x = left ? 258 - kKnobX : kKnobX, cord_x = left ? 20 : 232;
    int gear = (int)rd32(kTrainGear);
    bool gear_ok = gear >= 0 && gear <= 3;

    // the left stick: up / down the gear lever, left / right the fork lever (its main way)
    float my = std::fabs(in.move_y) >= std::fabs(in.move_x) ? in.move_y : 0.0f;
    float mx = std::fabs(in.move_x) > std::fabs(in.move_y) ? in.move_x : 0.0f;
    int ydir = my < -0.5f ? 1 : my > 0.5f ? -1 : std::fabs(my) < 0.3f ? 0 : t.ydir;
    bool push = false;
    if (ydir != t.ydir) {
        t.ydir = ydir;
        t.yheld = 0;
        push = ydir != 0;
    } else if (ydir != 0 && ++t.yheld % 24 == 0) {
        push = true;   // held: another notch every 0.4 s
    }
    if (push && gear_ok) {
        t.target = std::clamp((t.target >= 0 ? t.target : gear) + ydir, 0, 3);
        t.tries = 0;
    }
    int xdir = mx < -0.5f ? -1 : mx > 0.5f ? 1 : std::fabs(mx) < 0.3f ? 0 : t.xdir;
    if (xdir != t.xdir) {
        t.xdir = xdir;
        if (xdir) {
            t.fork = xdir;
            t.fork_tries = 0;
        }
    }

    if (roll) {
        whistle_pull(cord_x);
        t.whistle = true;
    }
    if (!in.roll) t.whistle = false;
    if (sword) {
        Vec2 at;
        if (!find_target(left, at)) at = {128, 60};   // straight ahead
        tap(at);
    }

    // what was asked for and is not so yet, once nothing else is going on: the gear lever
    // dragged there, the fork lever slid (again if the game missed it, e.g. while a message
    // closes; it is only there before a fork)
    if (g_gesture.empty() && !t.whistle) {
        bool gear_due = gear_ok && t.target >= 0 && t.target != gear;
        bool fork_due = t.fork != 0 && cab.fork >= 0 && (cab.fork < 128 ? -1 : 1) != t.fork;
        if (!gear_due) t.target = -1;
        if (!fork_due) t.fork = 0;
        if (t.settle > 0) {
            t.settle--;
        } else if (gear_due) {
            if (t.tries++ < 2) {
                lever_drag(knob_x, kGearAt[gear], kGearTo[t.target]);
                t.settle = 10;
            } else {
                t.target = -1;   // it does not move now (a message, a scene)
            }
        } else if (fork_due) {
            if (t.fork_tries++ < 3) {
                fork_slide(cab.fork, t.fork);
                t.settle = 10;
            } else {
                t.fork = 0;
            }
        }
    }

    Pt p = kUp;
    if (!g_gesture.empty()) {
        p = g_gesture.front();
        g_gesture.pop_front();
        t.looking = false;
    } else if (t.whistle) {
        p = clamp_pt(cord_x, 72);
    } else if (!cab.message) {   // with a message the right stick is the cursor (questions)
        look_around(in, left, p);
    } else {
        t.looking = false;
    }
    return p;
}

Pt foot_frame(const View &v, const PadInput &in, bool talk, bool sword, bool sword_up, bool roll) {
    float mag = std::sqrt(in.move_x * in.move_x + in.move_y * in.move_y);
    if (mag > 0.12f) g_last_dir = {in.move_x / mag, in.move_y / mag};
    Vec2 dir = mag > 0.12f ? g_last_dir : v.face;   // actions go where the stick points, else ahead

    if (talk) {   // a person: Link goes and talks; else just ahead (signs, pots, where to throw)
        Vec2 at;
        if (!find_person(v, dir, at)) at = {v.link.x + dir.x * 26, v.link.y + dir.y * 26};
        tap(at);
    }
    if (roll) double_tap({v.link.x + dir.x * 36, v.link.y + dir.y * 36});
    if (sword) {
        Vec2 at;
        if (in.sword_target && find_enemy(v, dir, at)) {
            tap(at);   // Link leaps at it
        } else {
            slash(v.link, dir, g_slash_side);
            g_slash_side = -g_slash_side;
        }
    }
    if (g_sword_held == 20) g_spin_armed = true;   // a third of a second: a charged attack
    if (g_sword_held == 50 && has_great_spin()) g_great_armed = true;   // most of a second
    if (sword_up && g_spin_armed) spin(v.link, dir, g_great_armed);
    if (sword_up) g_spin_armed = g_great_armed = false;

    Pt p = kUp;
    if (!g_gesture.empty()) {
        p = g_gesture.front();
        g_gesture.pop_front();
    } else if (!in.sword || g_sword_held < 20) {   // charging: stand still, like the stylus held up
        move_point(v.link, in.move_x, in.move_y, p);
    }
    return p;
}

// ---- items ----

enum Item { kWhirlwind, kBoomerang, kWhip, kBow, kBombs, kSandRod };

// The item in Link's hand (-1: none).
int equipped_item() {
    uint32_t player = rd32(kPlayerData);
    if (!in_ram(player)) return -1;
    uint32_t inv = rd32(player + 0x2c);
    if (!in_ram(inv)) return -1;
    int32_t it = (int32_t)rd32(inv);
    return it >= kWhirlwind && it <= kSandRod ? it : -1;
}

constexpr float kAimReach = 104;   // px from Link with the stick pushed all the way
constexpr int kTrailMax = 40;

struct ItemUse {
    bool on = false;         // an item is being aimed (its button pressed, or it was readied
    bool external = false;   // ...some other way: its icon touched; then the sword uses it)
    bool armed = false;      // the button is held: let go, the item is used
    bool aimed = false;      // the stick has moved the aim since the press
    int item = -1;
    int frames = 0;          // since the press
    int out = 0;             // frames the item has been out (the game's flags)
    bool fire = false;       // to be used as soon as it is out
    int fire_wait = 0;
    int blow = 0;            // frames left to blow (the Whirlwind)
    int tail = 0;            // frames the DS R stays held after the last gesture
    Vec2 off = {0, 48};      // the aim, from Link
    Vec2 link = {128, 96};   // Link on the screen, last seen
    std::vector<Vec2> trail;   // the aim's way since the press (the Boomerang, the Sand Rod)
};
ItemUse g_item;

Vec2 on_screen(Vec2 p) { return {std::clamp(p.x, 2.0f, 253.0f), std::clamp(p.y, 2.0f, 189.0f)}; }

// the stylus put on Link and drawn through pts, about 8 px a frame, then lifted (the
// Boomerang's way, the Whip's line, the Sand Rod's trail)
void stroke(Vec2 from, const std::vector<Vec2> &pts) {
    begin_gesture();
    add(from.x, from.y, 4);
    Vec2 p = from;
    for (Vec2 q : pts) {
        float d = std::hypot(q.x - p.x, q.y - p.y);
        int n = std::max(1, (int)std::ceil(d / 8.0f));
        for (int i = 1; i <= n; i++) add(p.x + (q.x - p.x) * i / n, p.y + (q.y - p.y) * i / n);
        p = q;
    }
    add(p.x, p.y, 2);
    lift();
}

// The way the item takes from Link: the aim's trail for the Boomerang and the Sand Rod,
// else straight to the aim. The aim itself is kept off the top corners, where the item's
// button is (a tap there puts the item away).
std::vector<Vec2> item_path(const ItemUse &u) {
    std::vector<Vec2> pts;
    if (u.item == kBoomerang || u.item == kSandRod)
        for (Vec2 t : u.trail) pts.push_back(on_screen({u.link.x + t.x, u.link.y + t.y}));
    Vec2 off = u.off;
    for (int i = 0; i < 20; i++) {
        Vec2 at = on_screen({u.link.x + off.x, u.link.y + off.y});
        if (at.y > 58 || (at.x > 52 && at.x < 203)) break;
        off = {off.x * 0.9f, off.y * 0.9f};
    }
    pts.push_back(on_screen({u.link.x + off.x, u.link.y + off.y}));
    return pts;
}

// Start aiming: the DS R is pressed (held by the button) and the item comes out in 3 frames.
void item_start(const View &v, bool external) {
    g_item = ItemUse();
    ItemUse &u = g_item;
    u.on = true;
    u.external = external;
    u.armed = !external;
    u.item = equipped_item();
    u.link = v.link;
    u.off = {v.face.x * 48, v.face.y * 48};
}

Pt item_frame(const View &v, bool land, const PadInput &in, bool item_up, bool sword, bool roll, PadOutput &out) {
    ItemUse &u = g_item;
    u.frames++;
    if (land) u.link = v.link;
    u.out = land && v.item_out ? u.out + 1 : 0;
    if (u.item < 0) u.item = equipped_item();

    // the aim: where the stick points (all the way: kAimReach px), kept when it is let go;
    // until it moves, the nearest enemy ahead, else just ahead of Link
    float mag = std::sqrt(in.move_x * in.move_x + in.move_y * in.move_y);
    if (mag > 0.15f) {
        float r = std::max(20.0f, kAimReach * std::min(1.0f, mag));
        u.off = {in.move_x / mag * r, in.move_y / mag * r};
        u.aimed = true;
    } else if (!u.aimed && land) {
        Vec2 at;
        if (find_enemy(v, v.face, at, 9.0)) u.off = {at.x - v.link.x, at.y - v.link.y};
        else u.off = {v.face.x * 48, v.face.y * 48};
    }
    if ((u.item == kBoomerang || u.item == kSandRod) && (u.armed || u.external) && u.aimed && !u.fire) {
        Vec2 last = u.trail.empty() ? Vec2{0, 0} : u.trail.back();
        if (std::hypot(u.off.x - last.x, u.off.y - last.y) > 6 && (int)u.trail.size() < kTrailMax) u.trail.push_back(u.off);
    }

    if (roll && (u.armed || u.external) && !u.fire) {   // the roll button: put it away unused
        u.armed = false;
        u.external = false;
        u.trail.clear();
    }
    if (u.armed && item_up) {   // let go: use it
        u.armed = false;
        u.fire = true;
    } else if ((u.armed || u.external) && sword && !u.fire) {   // the sword button: use it, keep aiming
        u.fire = true;
    }

    // use it once it is out and nothing else is going on
    if (u.fire && g_gesture.empty() && u.blow == 0) {
        if (u.out >= 1) {
            u.fire = false;
            u.fire_wait = 0;
            std::vector<Vec2> pts = item_path(u);
            Vec2 at = pts.back();
            switch (u.item) {
            case kWhirlwind: u.blow = 45; break;
            case kWhip:
            case kBoomerang:
            case kSandRod: stroke(u.link, pts); break;
            default: tap(at); break;   // the Bow, Bombs
            }
            u.trail.clear();
        } else if (++u.fire_wait > 20) {   // it did not come out (none here, in water...)
            u.fire = false;
        }
    }

    // the pointer at the aim, with the way from Link
    if (u.armed || u.external || u.fire) {
        std::vector<Vec2> pts = item_path(u);
        out.marker = true;
        out.mx = pts.back().x;
        out.my = pts.back().y;
        out.path[0] = u.link.x;
        out.path[1] = u.link.y;
        out.path_n = 1;
        for (Vec2 q : pts)
            if (out.path_n < 48) {
                out.path[2 * out.path_n] = q.x;
                out.path[2 * out.path_n + 1] = q.y;
                out.path_n++;
            }
    }

    bool busy = !g_gesture.empty() || u.blow > 0 || u.fire;
    u.tail = busy ? 8 : std::max(u.tail - 1, 0);
    out.hold_r = !u.external && (u.armed || busy || u.tail > 0);
    if (!u.external && !u.armed && !busy && u.tail == 0) u.on = false;   // done: R let go
    if (u.external && !v.item_out && !busy) u.on = false;

    Pt p = kUp;
    if (!g_gesture.empty()) {
        p = g_gesture.front();
        g_gesture.pop_front();
    } else if (u.item == kWhirlwind && (u.armed || u.blow > 0) && u.out >= 2 && (g_touched || g_up >= kSettle)) {
        // the Whirlwind: the stylus held at the aim (Link faces it), then a puff of air
        Vec2 at = on_screen({u.link.x + u.off.x, u.link.y + u.off.y});
        p = clamp_pt(at.x, at.y);
        if (u.blow > 0) {
            out.blow = true;
            u.blow--;
        }
    }
    return p;
}

// ---- answers ----

struct Answer {
    float x0, x1, y;   // the bubble's left and right ends, its text's middle
};

// The answers to a question on the touch screen, top to bottom.
int find_answers(Machine &m, Answer *ans, int max) {
    const uint8_t *oam = &m.GPU.OAM[(m.PowerControl9 & (1 << 15)) ? 0x400 : 0];
    struct Row {
        int y, x0, x1, n, text;
    } rows[12];
    int nr = 0;
    struct Text {
        int x, y;
    } text[64];
    int nt = 0;
    for (int i = 0; i < 128; i++) {
        const uint8_t *o = oam + i * 8;
        int a0 = o[0] | o[1] << 8, a1 = o[2] | o[3] << 8, a2 = o[4] | o[5] << 8;
        if ((a0 & 0x300) != 0) continue;   // hidden, or rotated / scaled
        int y = a0 & 0xFF, x = a1 & 0x1FF, pal = a2 >> 12;
        if (x >= 256) x -= 512;
        if (y >= 192) continue;
        if (pal == 15 && nt < 64) text[nt++] = {x, y};
        if (pal != 14 || ((a0 >> 10) & 3) != 0 || (a0 >> 14) != 0 || (a1 >> 14) != 2) continue;   // opaque 32x32
        int r = 0;
        while (r < nr && rows[r].y != y) r++;
        if (r == nr) {
            if (nr == 12) continue;
            rows[nr++] = {y, x, x, 0, 0};
        }
        rows[r].x0 = std::min(rows[r].x0, x);
        rows[r].x1 = std::max(rows[r].x1, x + 32);
        rows[r].n++;
    }
    int n = 0;
    for (int r = 0; r < nr; r++) {
        Row &w = rows[r];
        if (w.n < 2 || w.x1 - w.x0 < 56) continue;
        for (int t = 0; t < nt; t++)
            if (text[t].y >= w.y && text[t].y <= w.y + 12 && text[t].x >= w.x0 && text[t].x < w.x1) w.text++;
        if (w.text == 0) continue;
        if (n < max) ans[n++] = {(float)w.x0, (float)w.x1, (float)w.y + 11};
    }
    std::sort(ans, ans + n, [](const Answer &a, const Answer &b) { return a.y < b.y; });
    for (int i = 1; i < n; i++)   // rows that overlap (a window of two rows): not answers
        if (ans[i].y - ans[i - 1].y < 20) return 0;
    return n;
}

struct Choice {
    int sel = 0;
    int ydir = 0;   // the stick up (-1) / down (1)
    bool prev_up = false, prev_down = false;
};
Choice g_choice;

Pt answer_frame(const Answer *ans, int n, const PadInput &in, bool talk, PadOutput &out) {
    Choice &c = g_choice;
    int ydir = in.move_y < -0.5f ? -1 : in.move_y > 0.5f ? 1 : std::fabs(in.move_y) < 0.3f ? 0 : c.ydir;
    int step = 0;
    if (ydir != c.ydir) {
        c.ydir = ydir;
        step += ydir;
    }
    if (in.up && !c.prev_up) step--;
    if (in.down && !c.prev_down) step++;
    c.prev_up = in.up;
    c.prev_down = in.down;
    if (g_gesture.empty()) c.sel = ((c.sel + step) % n + n) % n;
    c.sel = std::min(c.sel, n - 1);
    const Answer &a = ans[c.sel];
    if (talk && g_gesture.empty()) {
        tap({(a.x0 + a.x1) / 2, a.y});
        out.talk_used = true;
    }
    out.marker = true;
    out.mx = a.x0 + 4;
    out.my = a.y;
    Pt p = kUp;
    if (!g_gesture.empty()) {
        p = g_gesture.front();
        g_gesture.pop_front();
    }
    return p;
}

}  // namespace

bool padtouch_camera() { return g_camera; }

bool padtouch_on_foot(Machine &m) {
    View v;
    return read_view(m, v, true);
}

void padtouch_frame(Machine &m, const PadInput &in, bool stylus_busy, PadOutput &out) {
    static PadMode last = kPadOff;
    static bool prev_item;
    static int own_ago = 100;   // frames since the item button last had an item out
    static Answer ans[6];       // the last answers seen (a tap on one ends after they go)
    static int shown;
    out = PadOutput();
    View v;
    Cab cab;
    Answer now[6];
    int na = find_answers(m, now, 6);
    if (na >= 2) {
        std::copy(now, now + na, ans);
        shown = na;
    }
    bool land = read_view(m, v, true);
    bool talk = in.talk && !g_prev_talk, sword = in.sword && !g_prev_sword, roll = in.roll && !g_prev_roll;
    bool sword_up = !in.sword && g_prev_sword;
    bool item_dn = in.item && !prev_item, item_up = !in.item && prev_item;
    g_prev_talk = in.talk;
    g_prev_sword = in.sword;
    g_prev_roll = in.roll;
    prev_item = in.item;
    g_sword_held = in.sword ? g_sword_held + 1 : 0;

    // the item button on foot: aim the item in Link's hand (none: the DS R as it is)
    if (item_dn && land && !v.item_out && !g_item.on && na < 2 && !stylus_busy && equipped_item() >= 0)
        item_start(v, false);
    own_ago = g_item.on && !g_item.external ? 0 : own_ago + 1;
    if (land && v.item_out && !g_item.on && !stylus_busy && own_ago > 15) item_start(v, true);   // readied from its icon
    PadMode mode = na >= 2 ? kPadAnswer
                 : land && g_item.on ? kPadItem
                 : land && !v.item_out ? kPadFoot
                 : train_view(m) ? kPadTrain : kPadOff;
    if (mode == kPadTrain) {
        cab = read_cab(m);
        if (!cab.lever) mode = kPadOff;   // the menu bar, a question over the lever...
    }
    // a tap on an answer, an item being used: finished in the mode they started in
    if ((last == kPadAnswer || last == kPadItem) && !stylus_busy &&
        (!g_gesture.empty() || (last == kPadItem && g_item.on && (g_item.blow > 0 || g_item.fire))))
        mode = last;
    g_camera = mode == kPadTrain && !cab.message;

    if (mode != last || mode == kPadOff || stylus_busy) {   // nothing to do, or the mouse / cursor has the stylus
        g_gesture.clear();
        g_spin_armed = g_great_armed = false;
        g_train = Train();
        if (mode != kPadItem || stylus_busy) g_item = ItemUse();
        if (mode != kPadAnswer) g_choice = Choice();
        last = mode;
    }
    out.mode = mode;
    if (mode == kPadOff || stylus_busy) {
        g_touched = stylus_busy;
        g_up = stylus_busy ? 0 : g_up + 1;
        out.hold_r = in.item;
        return;
    }

    Pt p = kUp;
    switch (mode) {
    case kPadFoot: p = foot_frame(v, in, talk, sword, sword_up, roll); break;
    case kPadTrain: p = train_frame(cab, in, roll, sword); break;
    case kPadItem: p = item_frame(v, land, in, item_up, sword, roll, out); break;
    case kPadAnswer: p = answer_frame(ans, std::max(shown, 1), in, talk, out); break;
    default: break;
    }
    if (mode != kPadItem) out.hold_r = in.item && mode != kPadFoot && mode != kPadAnswer;
    g_touched = p.x >= 0;
    g_up = g_touched ? 0 : g_up + 1;
    if (!g_touched) return;
    out.touch = true;
    out.x = p.x;
    out.y = p.y;
}

}  // namespace rt
