// User settings (graphics, screens, controls, sound), kept in spirit-tracks.ini in the
// data folder (next to the executable, unless one is given) and edited from the F1 menu.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rt {

enum RendererKind : int { kRendererSoftware = 0, kRendererOpenGL = 1, kRendererCompute = 2 };
enum LayoutKind : int { kLayoutVertical = 0, kLayoutHorizontal = 1, kLayoutHybrid = 2, kLayoutSingle = 3 };
enum FilterKind : int { kFilterNearest = 0, kFilterSmooth = 1, kFilterSharp = 2 };

// What a key or gamepad button can be bound to. The first twelve are the DS buttons,
// in the bit order of the key mask.
enum Action : int {
    kActA, kActB, kActSelect, kActStart, kActRight, kActLeft, kActUp, kActDown,
    kActR, kActL, kActX, kActY,
    kActBlow,         // blow into the microphone (hold)
    kActTouch,        // touch the screen at the gamepad cursor (hold)
    kActFast,         // fast forward (hold)
    kActSwap,         // swap screens / main screen
    kActShot,         // screenshot
    kActFullscreen,
    // gamepad-style controls (control_style == kControlPad, padtouch.cpp): what the
    // stylus does on foot, aimed from where Link stands, and on the train
    kActTalk,         // talk / examine / pick up / throw: a tap in front of Link (the train: A)
    kActSword,        // sword: a cut at the nearest enemy (or a side slash); held, then let
                      // go: spin attack (held longer, with the Great Spin scroll: great spin);
                      // the train: the cannon
    kActRoll,         // roll: a quick double tap; the train: the whistle (held)
    kActMoveUp, kActMoveDown, kActMoveLeft, kActMoveRight,   // move Link (keys / buttons);
                                                             // the train: the gear and fork levers
    kActWalk,         // hold: walk instead of run (keys)
    kActItem,         // the item in Link's hand: held, the DS R (the item out) and the stick
                      // aims it; let go, it is used there (elsewhere: the DS R)
    kActCount
};
constexpr int kDsButtons = 12;

// How the game is played: kControlPad turns buttons into stylus gestures on foot;
// kControlTouch is the DS as it is (mouse or gamepad cursor as the stylus).
enum ControlStyle : int { kControlTouch = 0, kControlPad = 1 };

// Gamepad bindings: SDL_GamepadButton values, or these for the analog triggers.
constexpr int kPadNone = -1;
constexpr int kPadLeftTrigger = 100;
constexpr int kPadRightTrigger = 101;

// kStickMove: moves Link on foot (gamepad style) and is the +Control Pad elsewhere
enum LeftStickKind : int { kStickMove = 0, kStickDpad = 1, kStickOff = 2 };

// The game's languages, by their code in the DS's settings (firmware); each version has
// some of them (game_languages).
enum Language : int { kLangAuto = 0, kLangEnglish = 1, kLangFrench = 2, kLangGerman = 3, kLangItalian = 4, kLangSpanish = 5 };

// 2: gamepad-style controls (bindings reset once); 3: the item button takes the DS R's
constexpr int kConfigVersion = 3;

// A DualSense's or DualShock 4's touchpad: off, the finger touches the DS's touch screen
// where it is on the pad, or the finger moves the pointer and pressing the pad touches.
enum TouchpadKind : int { kTouchpadOff = 0, kTouchpadDirect = 1, kTouchpadClick = 2 };

struct Config {
    // graphics
    int renderer = kRendererCompute;
    int scale = 0;                 // internal resolution: 0 = automatic, 1-8 = x times 256x192
    int auto_limit = 8;            // highest automatic resolution that kept full speed on...
    std::string auto_limit_gpu;    // ...this graphics card (lowered at run time, see frontend.cpp)
    bool hires_coords = true;      // compute renderer: sub-pixel precise vertices
    bool better_polygons = true;   // classic OpenGL renderer
    int tex_scale = 4;             // xBRZ texture upscaling: 1 = off, 2-6
    bool tex_filter = true;        // bilinear filtering of textures
    bool tex_packs = true;         // load replacement textures from texturas/
    bool tex_dump = false;         // save every new texture to texturas/volcado/
    bool smooth_2d = true;         // 2D layers (text, menus, HUD) drawn smooth: xBRZ's rules on the GPU
    int filter = kFilterSmooth;    // how the image is scaled to the window
    bool vsync = true;
    bool show_fps = false;
    // frames shown per second: 0 = as many as the screen shows with vsync (up to 1000
    // without), 30, 60 (the DS), or more, with the frames in between drawn by interpolation
    int fps_limit = 0;
    bool smooth_3d = false;        // frame interpolation (interp.cpp): the game's 30 fps 3D at the frames shown
                                   // (one frame later); experimental (a few glitches left), so off unless asked for
    bool soft_threaded = true;     // software renderer on its own thread
    // NVIDIA (Windows): presentation through Vulkan, which DLSS Frame Generation needs
    bool present_vulkan = false;   // read at start: changing it takes a restart
    bool dlss_fg = true;           // DLSS Frame Generation x2 (with present_vulkan, RTX 40/50, >= 100 Hz screen)
    int reflex = 1;                // NVIDIA Reflex: 0 off, 1 on, 2 on + boost
    // screens
    int layout = kLayoutVertical;
    int main_screen = 0;           // hybrid / single layouts: 0 = automatic (the 3D one), 1 = top, 2 = bottom
    bool swap = false;             // vertical / horizontal layouts: bottom screen first
    int gap = 0;                   // DS pixels between the screens
    // hybrid layout: the small screen ("minimap") beside the main one, its width in percent
    // of the main one's (33: both together fill a 16:9 screen), and the switch to the
    // vertical layout while the game shows something on both screens (video.cpp)
    int hybrid_small = 33;
    bool hybrid_auto_vertical = true;
    bool integer_scale = false;
    bool fullscreen = false;
    int win_w = 0, win_h = 0;      // last window size (0 = default)
    bool pause_unfocused = true;   // pause while the window is in the background
    // sound
    int volume = 100;              // percent
    int interpolation = 3;         // melonDS AudioInterpolation: 0 none .. 4 SNES gaussian
    bool real_mic = false;         // use the PC's microphone for the DS microphone
    // gameplay changes over the original game (runtime/gameplay.cpp); at these values it plays as on a DS
    int link_speed = 100;          // Link's running speed, percent of the original (100-200)
    bool cheat_health = false;     // cheats that stay on (F1 > Trucos, cheats.cpp): hearts kept full,
    bool cheat_ammo = false;       // arrows and bombs kept full
    // local network (netsync.cpp): copies of the game with the same group share their progress
    bool lan_sync = false;
    bool lan_story = true;         // the story's marks too, not only items and hearts
    bool lan_world = true;         // and the world's: chests, doors, switches (cheats.cpp, CheatWorld)
    std::string lan_group = "zelda";
    std::string lan_name;          // shown to the others; empty = the computer's name
    std::string lan_peer;          // the other computer's IPv4 address, for networks without broadcast
    bool coop = true;              // with lan_sync: the other player's Link drawn in this world (coop.cpp)
    int coop_look = 0;             // how he looks: 0 as himself, 1 darker, 2 half see-through
    int lan_port = 47820;          // UDP
    // controls
    int control_style = kControlPad;
    int key[kActCount];            // SDL_Scancode, 0 = none
    int pad[kActCount];            // SDL_GamepadButton / kPadLeftTrigger / kPadRightTrigger / kPadNone
    int left_stick = kStickMove;
    bool right_stick_cursor = true;   // right stick moves a stylus cursor on the bottom screen
    bool sword_target = true;      // gamepad style: the sword button cuts at the nearest enemy
    int touchpad = kTouchpadDirect;   // DualSense / DualShock 4 touchpad as the touch screen
    // per stick, 0 = left, 1 = right: sensitivity (percent: how much a tilt counts; the
    // left one runs sooner, the right one moves the cursor faster) and dead zone (percent of
    // the stick's travel that does nothing)
    int stick_sensitivity[2] = {100, 100};
    int stick_deadzone[2] = {20, 20};
    int version = kConfigVersion;     // of the ini file that was read
    // the game's language, which the game takes from the DS's settings when it starts:
    // kLangAuto = the computer's, if the game has it (else English), or one of these
    int language = kLangAuto;
    // a language pack (folder idiomas/<name>, langpack.cpp) whose texts replace those of
    // one of the game's languages; empty = none
    std::string language_pack;
    int menu_language = 0;         // the port's own texts (i18n.h): kUiAuto, kUiSpanish...
    // files: chosen by the user (first-start screen or F1 > Sistema), never searched for
    std::string rom;               // the game's ROM
    std::string save;              // save file; empty = default_save_path (ui.h)

    Config();
};

extern Config g_cfg;
// fullscreen was turned on for this session only (RecompLauncher's Big Picture mode):
// the ini keeps the player's own choice
extern bool g_fullscreen_once;

const std::string &base_dir();     // folder of the executable, ending in a separator
// Where the program writes: settings, log, screenshots, texture packs and, when it was
// given, the save. The executable's folder, unless one is given with --data or by a
// launcher (RECOMPLAUNCHER_DATA): then everything goes there, saves in saves/.
void set_data_dir(const std::string &dir);
const std::string &data_dir();     // ending in a separator
bool data_dir_given();
std::string config_path();
void config_load();
void config_save();
void config_default_controls(Config &c);   // for c.control_style
const char *action_label(int action);   // Spanish name shown in the menu
uint32_t game_languages();          // the version being played's: bit n for language n (dispatch.cpp)
const char *game_version_id();      // "eur", "usa"
bool game_is_reference();           // the European version, the one the others are made from
// the computer's languages, best first, as lower-case codes ("es", "pt")
const std::vector<std::string> &preferred_languages();
int system_language();             // the computer's, if the game has it, else English
int game_language();               // the language to start the game in, never kLangAuto
const char *language_name(int lang);   // in that language: "English", "Español"...

}  // namespace rt
