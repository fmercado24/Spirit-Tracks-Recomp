// The F1 menu and on-screen overlays (Dear ImGui), shared between frontend.cpp and menu.cpp.
#pragma once

#include <SDL3/SDL.h>

#include <string>

struct RProgram;   // recomp.h

namespace rt {

class Machine;

bool ui_init(SDL_Window *win, SDL_GLContext gl);
void ui_process_event(const SDL_Event &e);
void ui_begin_frame();
void ui_end_frame();       // renders the ImGui draw data to the window

// F1 menu
bool menu_is_open();
void menu_set_open(bool open);
// Called while the menu is open; true when a key/button is being bound (the event
// was used for that and must not reach the game or the menu).
bool menu_capture_event(const SDL_Event &e);
void menu_draw(Machine &m);
bool menu_quit_requested();
void menu_debug_select_tab(int tab);   // automated tests: show another page
int menu_page_count();
void menu_debug_scroll_to_end();       // ...or the end of this one (seen from the next frame)

// overlays drawn on top of the game
void osd_message(const char *fmt, ...);
// What the gamepad-style controls point at (padtouch.h), in touch screen pixels: an item's
// aim and the way it takes from Link (kind 1), the answer chosen (kind 2).
struct UiMarker {
    int kind = 0;
    float x = 0, y = 0;
    int path_n = 0;
    const float *path = nullptr;   // x, y pairs
};
// frame_gen: frames shown per game frame with DLSS Frame Generation (0 = off)
void ui_draw_overlays(float fps, bool show_fps, const float *cursor /* DS x, y or null */, float frame_gen = 0,
                      const UiMarker *marker = nullptr);
bool ui_overlays_active();
void ui_draw_progress(const char *title, int current, int count);
void ui_language_combo();   // the menu's language (i18n.h), for F1 > Sistema and the first screen

// setup.cpp: the game's files. Nothing is searched for: the user picks the ROM.
enum { kPickRom = 0, kPickSave = 1 };
// "" when it is a ROM this port runs (its version in *prog; header and code checked), else
// what it is, in the menu's language, and the versions that work
std::string rom_problem(const std::string &path, const RProgram **prog = nullptr);
std::string rom_problem_data(const uint8_t *rom, size_t size, const RProgram **prog = nullptr);
std::string versions_list();    // "This port runs the original ... of Europe (BKIP, CRC32 84aa2400) and ..."
std::string versions_short();   // "Europa (BKIP) y Estados Unidos (BKIE)"
std::string default_save_path(const std::string &rom);  // next to the ROM, with .sav (saves/ in a given data folder)
// The first-start screen: asks where the ROM is (and shows where the save goes).
// rom / save hold the current choice (save "" = next to the ROM); false = quit.
bool setup_choose_game(std::string &rom, std::string &save, const std::string &notice);
void pick_file(int kind, const std::string &start);     // the system's file dialog, asynchronous
bool pick_take(int &kind, std::string &path);           // true once, when a file was picked
bool pick_busy();

// frontend.cpp services used by the menu
SDL_Window *frontend_window();
void frontend_restart();                 // start the program again (e.g. another ROM) and quit
void frontend_keep_args(int argc, char **argv);   // the command line, for frontend_restart
SDL_Gamepad *frontend_gamepad();
float frontend_fps();
bool frontend_gpu_ms(float &ms, int &scale);   // graphics card time per frame while playing, at that scale
void frontend_set_fullscreen(bool on);
void frontend_apply_audio();
void frontend_apply_touchpad();         // the gamepad's touchpad setting changed
void frontend_reset_auto_limit();        // forget the automatic resolution's speed limit
double frontend_display_hz();            // refresh rate of the window's display
// DLSS Frame Generation: why it is not running now, "" when it can ("60 Hz screen"...)
std::string frontend_frame_gen_blocker();

}  // namespace rt
