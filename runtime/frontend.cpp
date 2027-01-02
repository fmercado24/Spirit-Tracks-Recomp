// SDL3 frontend: window, OpenGL video (video.cpp; on Windows optionally presented through
// Vulkan for NVIDIA DLSS Frame Generation, vkpresent.cpp), the F1 menu (menu.cpp), input
// (configurable keyboard / gamepad, the mouse as the stylus, a gamepad cursor),
// sound and microphone, and frame pacing at the DS rate (59.83 Hz).
//
// Debug environment variables:
//   ST_SHOT_DIR=dir ST_SHOT_EVERY=n   save both screens (internal resolution) as dir/frame_NNNNN.ppm
//   ST_SHOT_FROM=n                    ...starting at frame n
//   ST_MAX_FRAMES=n                   quit after n frames
//   ST_FAST=1                         no frame pacing
//   ST_INPUT="frame:keys,..."         scripted input, e.g. "300:start,310:,400:touch=128x96";
//                                     also stick=XxY (percent), talk, sword, roll, item, blow; joined with +
//   ST_VPAD=1                         a virtual DualSense (SDL's), whose touchpad ST_INPUT drives:
//                                     tpad=XxY a finger there (touch screen pixels), tclick the pad pressed
//   ST_INTERP_SHOTS=n                 with ST_SHOT_DIR: also the frames in between (interp.cpp) at
//                                     1/n, 2/n... of the way to the next, as frame_NNNNN_i.ppm (and
//                                     _0: at 0 drawn as the others, to compare with the frame's own)
//   ST_PRESENT_SHOTS=F:N              with ST_SHOT_DIR: the window as shown, every time it is (frames in
//                                     between too), N times from emulated frame F, as present_NNNN.ppm
//                                     plus presents.txt (when, which frame, scanline, how far between)
//   ST_MENU_AT=n                      open the menu at frame n, save each page (top and end) to ST_SHOT_DIR, close it
//   ST_SCALE_AT="frame:scale,..."     change the internal resolution at those frames
//   ST_CHEAT="frame:what=n,..."       use a cheat (F1 > Trucos) at that frame: rupees, hearts, refill,
//                                     item (+id gives, -id takes), quiver, bombbag, potion1, potion2, tears, keys
//   ST_FG_TOGGLE_AT="frame,..."       switch DLSS Frame Generation on / off at those frames (as the menu does)
//   ST_WATCHDOG=n                     (Linux) print the main thread's stack if a frame takes n seconds
//   ST_DUMP="frame,..."               save main RAM, DTCM and OAM to ST_SHOT_DIR/ram_NNNNN.bin, dtcm_, oam_
//   ST_PROFILE=file                   (Linux) sample where the game thread spends its time (tools/profile.py)
//   ST_WATCH="addr:bytes,..."         print the game's writes there (up to 4 ranges; also IRQs, waits and
//   ST_WATCH_FROM=n ST_WATCH_FRAMES=n reads of the VBlank count) from frame n, for n frames (machine.cpp)
//   ST_NO_VULKAN=1                    (Windows) present with OpenGL even if the settings ask for Vulkan
//   ST_FG_FORCE=1                     (Windows) DLSS Frame Generation on screens under 100 Hz too (testing)
//   ST_NO_STREAMLINE=1                (Windows) Vulkan presenting without NVIDIA Streamline (no DLSS, no Reflex)
//   ST_SL_VERBOSE=1                   (Windows) all of Streamline's messages in the log, not only its warnings
//   ST_VK_SHOT=file.png ST_VK_SHOT_AT=n  (Windows) the Vulkan swap chain image of the n-th present (300), read back
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <vector>

#ifndef _WIN32
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <thread>
#endif

#include "GPU.h"
#include "OpenGLSupport.h"
#include "SPU.h"
#include "cheats.h"
#include "interp.h"
#include "config.h"
#include "coop.h"
#include "i18n.h"
#include "langpack.h"
#include "machine.h"
#include "netsync.h"
#include "padtouch.h"
#include "ui.h"
#include "video.h"
#include "vkpresent.h"

namespace rt {
namespace {

SDL_Window *g_win;
SDL_Window *g_gl_win;      // with Vulkan presenting: the hidden window of the OpenGL context
SDL_AudioStream *g_audio, *g_mic;
SDL_Gamepad *g_pad;
bool g_blow, g_focused = true;
bool g_fast;               // ST_FAST: no frame pacing
uint32_t g_fast_until;     // ST_FAST_UNTIL: no frame pacing until this frame
bool g_fg_force;           // ST_FG_FORCE: frame generation on any screen
uint64_t g_next_ns;
uint64_t g_swap_begin_ns, g_swap_end_ns;   // the last swap
double g_display_hz = 60.0;
uint64_t g_resize_ns;      // last window resize, for the automatic internal resolution
bool g_shot_pending;

// gamepad stylus cursor, in bottom-screen pixels
float g_cursor[2] = {128, 96};
uint64_t g_cursor_seen;
uint64_t g_touchpad_seen;   // a finger on the gamepad's touchpad (the cursor shows where)

// statistics
uint32_t g_frame;
uint64_t g_fps_t0;
uint32_t g_fps_frames;
// for the 5 s log: frames shown, emulated frames that started late (and the latest), times
// the pace gave up catching up, frames in between put off for the graphics card
uint32_t g_stat_shown, g_stat_late, g_stat_resync, g_stat_gpu_skips;
uint64_t g_stat_late_max;
float g_fps;
uint64_t g_stat_ns;
// Where the time of a frame goes, for the log: the emulation (the game and the DS
// hardware, the 3D frame and its composition with the 2D layers on the graphics card,
// and the 3D image read back while the game uses the DS display capture), drawing and
// presenting it, and the wait that keeps the game at its speed.
struct FrameTimes {
    uint64_t emu, video, swap, pace;
} g_ft;
uint64_t g_frame_exit;

// The game thread's time spent waiting rather than working, since the start: buffer
// swaps (with vsync, the display's refresh) and frame pacing here, plus the graphics
// card's work melonDS waits for (waited_ns). With vsync the wait for the display lands
// in whichever of those comes first after a swap, and NVIDIA's driver spins meanwhile,
// so the thread's CPU time says nothing about how busy it is.
uint64_t g_waited_ns;

bool action_down(int a);

// DLSS Frame Generation only makes sense where the screen shows the frames it adds: at
// 60 fps plus one generated frame each, a screen of 100 Hz or more.
bool frame_gen_wanted() {
    return video_vulkan() && g_cfg.dlss_fg && vkp_frame_gen_available() && (g_display_hz >= 99.0 || g_fg_force);
}

// Shows the frame drawn. game: a normal frame of the game, where frame generation may run
// (not menus, pauses, loading screens or fast forward).
void show(bool game) {
    bool fg = frame_gen_wanted();
    vkp_enable_frame_gen(fg);
    // frame generation goes with Reflex (NVIDIA's rule): at least "on" while enabled
    static int reflex = -1;
    int want = fg ? std::max(g_cfg.reflex, 1) : g_cfg.reflex;
    if (want != reflex) vkp_set_reflex(reflex = want);
    video_swap(fg && game && !g_fast && !action_down(kActFast));
}

void swap_frame(bool game) {
    uint64_t t0 = SDL_GetTicksNS(), dt;
    show(game);
    g_swap_end_ns = SDL_GetTicksNS();
    g_swap_begin_ns = t0;
    dt = g_swap_end_ns - t0;
    g_ft.swap += dt;
    g_waited_ns += dt;
}

uint64_t waited_ns() {
    // the texture upscaling happens inside the 3D frame, but it is work
    uint64_t tex = (uint64_t)(texenhance_stats().ms * 1e6);
    uint64_t gpu = melonDS::ReadbackWaitNs + melonDS::Blit3DNs + melonDS::Render3DNs;
    return g_waited_ns + (gpu > tex ? gpu - tex : 0);
}

uint32_t g_stat_frames;
uint64_t g_audio_samples;
int g_audio_peak;

// debug options
std::string g_shot_dir;
uint32_t g_shot_every, g_shot_from, g_max_frames, g_menu_at, g_interp_shots;
struct PresentShot {
    uint32_t frame, vcount, w, h;
    uint64_t ns;
    double x;
    std::vector<uint8_t> rgba;
};
std::vector<PresentShot> g_pshots;   // debug: ST_PRESENT_SHOTS
uint32_t g_pshot_from, g_pshot_count;
double g_pshot_x = -9;
bool g_debug;
struct ScriptStep {
    uint32_t frame, keys;
    int tx, ty;
    float sx, sy, rx, ry;
    bool talk, sword, roll, item, blow;
    int px = -1, py = -1;   // the virtual gamepad's touchpad
    bool tclick = false;
};
SDL_Joystick *g_vpad;       // debug: ST_VPAD
bool g_script_blow;   // the script holds "blow" this frame
uint32_t g_script_keys;     // the DS buttons it holds
PadInput g_script_pad;      // the scripted stick / gamepad-style buttons this frame
PadMode g_pad_mode = kPadOff;   // this frame: what the gamepad-style controls do (on foot, the train...)
PadOutput g_pad_out;        // and what they ask for (padtouch.h)
std::vector<ScriptStep> g_script;
std::vector<std::pair<uint32_t, int>> g_scale_at;
struct CheatAt {
    uint32_t frame;
    std::string what;
    int n;
};
std::vector<CheatAt> g_cheat_at;   // debug: ST_CHEAT
std::vector<uint32_t> g_fg_toggle_at;
std::vector<uint32_t> g_dump_at;

constexpr uint64_t kFrameNs = 16715000;   // 560190 cycles at 33.513982 MHz

#ifndef _WIN32
// Debugging hangs: a thread that, when no frame has finished for n seconds, makes the
// main thread print its own stack (glibc backtrace; resolve with addr2line).
std::atomic<uint32_t> g_heartbeat;

void watchdog_start(int seconds) {
    static pthread_t main_thread = pthread_self();
    struct sigaction sa {};
    sa.sa_handler = [](int) {
        static const char msg[] = "[watchdog] main thread stack:\n";
        write(2, msg, sizeof msg - 1);
        void *frames[64];
        backtrace_symbols_fd(frames, backtrace(frames, 64), 2);
    };
    sigaction(SIGUSR1, &sa, nullptr);
    std::thread([seconds] {
        uint32_t last = 0;
        int stuck = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            uint32_t hb = g_heartbeat.load();
            if (hb != last) {
                last = hb;
                stuck = 0;
            } else if (++stuck == seconds) {
                pthread_kill(main_thread, SIGUSR1);
            }
        }
    }).detach();
}

// Profiling without perf: sample the game thread's program counter every millisecond of
// its CPU time (all coroutines run on it); at exit the addresses go to a file whose first
// line is the executable's load address (resolve with addr2line, see tools/profile.py).
uint64_t *g_prof_pc;   // never freed: the timer may still fire while the program exits
size_t g_prof_cap;
std::atomic<size_t> g_prof_n;
std::string g_prof_path;
timer_t g_prof_timer;

void profiler_start(const char *path) {
    g_prof_path = path;
    g_prof_cap = 8u << 20;
    g_prof_pc = new uint64_t[g_prof_cap];
    struct sigaction sa {};
    sa.sa_sigaction = [](int, siginfo_t *, void *uc) {
        size_t i = g_prof_n.fetch_add(1, std::memory_order_relaxed);
        if (i < g_prof_cap) g_prof_pc[i] = (uint64_t)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
    };
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    struct sigevent sev {};
    sev.sigev_notify = SIGEV_THREAD_ID;
    sev._sigev_un._tid = (pid_t)syscall(SYS_gettid);
    sev.sigev_signo = SIGPROF;
    if (timer_create(CLOCK_THREAD_CPUTIME_ID, &sev, &g_prof_timer) != 0) return;
    itimerspec its {};
    its.it_interval.tv_nsec = its.it_value.tv_nsec = 1000000;
    timer_settime(g_prof_timer, 0, &its, nullptr);
}

void profiler_write() {
    if (g_prof_path.empty()) return;
    timer_delete(g_prof_timer);
    signal(SIGPROF, SIG_IGN);
    FILE *f = fopen(g_prof_path.c_str(), "w");
    if (!f) return;
    Dl_info di {};
    dladdr((void *)&profiler_write, &di);
    fprintf(f, "%llx\n", (unsigned long long)(uintptr_t)di.dli_fbase);
    size_t n = std::min(g_prof_n.load(), g_prof_cap);
    for (size_t i = 0; i < n; i++) fprintf(f, "%llx\n", (unsigned long long)g_prof_pc[i]);
    fclose(f);
}
#endif
constexpr int kAudioRate = 48000;

uint32_t key_bit(const std::string &name) {
    static const char *names[] = {"a", "b", "select", "start", "right", "left", "up", "down", "r", "l", "x", "y"};
    for (int i = 0; i < 12; i++)
        if (name == names[i]) return 1u << i;
    return 0;
}

// "300:start+a,310:,400:touch=128x96,500:stick=100x0+sword" -> held from that frame on
// (stick / rstick: the left / right stick in percent, x right / y down; talk, sword,
// roll, item: the gamepad-style actions)
void parse_script(const char *text) {
    std::string s(text);
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find(',', pos);
        if (end == std::string::npos) end = s.size();
        std::string item = s.substr(pos, end - pos);
        pos = end + 1;
        size_t colon = item.find(':');
        if (colon == std::string::npos) continue;
        ScriptStep st{(uint32_t)strtoul(item.c_str(), nullptr, 10), 0, -1, -1, 0, 0, 0, 0, false, false, false, false, false};
        std::string keys = item.substr(colon + 1);
        size_t kp = 0;
        while (kp < keys.size()) {
            size_t ke = keys.find('+', kp);
            if (ke == std::string::npos) ke = keys.size();
            std::string k = keys.substr(kp, ke - kp);
            kp = ke + 1;
            int sx = 0, sy = 0;
            if (k.rfind("touch=", 0) == 0) sscanf(k.c_str() + 6, "%dx%d", &st.tx, &st.ty);
            else if (k.rfind("stick=", 0) == 0 && sscanf(k.c_str() + 6, "%dx%d", &sx, &sy) == 2) {
                st.sx = sx / 100.0f;
                st.sy = sy / 100.0f;
            } else if (k.rfind("rstick=", 0) == 0 && sscanf(k.c_str() + 7, "%dx%d", &sx, &sy) == 2) {
                st.rx = sx / 100.0f;
                st.ry = sy / 100.0f;
            } else if (k == "talk") st.talk = true;
            else if (k == "sword") st.sword = true;
            else if (k == "roll") st.roll = true;
            else if (k == "item") st.item = true;
            else if (k.rfind("tpad=", 0) == 0) sscanf(k.c_str() + 5, "%dx%d", &st.px, &st.py);
            else if (k == "tclick") st.tclick = true;
            else if (k == "blow") st.blow = true;
            else st.keys |= key_bit(k);
        }
        g_script.push_back(st);
    }
}

[[noreturn]] void quit() {
#ifndef _WIN32
    profiler_write();
#endif
    if (!g_debug) config_save();
    if (g_audio) SDL_DestroyAudioStream(g_audio);
    if (g_mic) SDL_DestroyAudioStream(g_mic);
    texenhance_finish();
    vkp_shutdown();   // Streamline before the windows go
    SDL_Quit();
    std::exit(0);
}

void update_display_hz() {
    const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g_win));
    if (dm && dm->refresh_rate > 1.0f) g_display_hz = dm->refresh_rate;
    static double logged;
    if (g_display_hz != logged) {
        logged = g_display_hz;
        fprintf(stderr, "[video] display %dx%d, %.3f Hz (%d/%d)\n", dm ? dm->w : 0, dm ? dm->h : 0, g_display_hz,
                dm ? dm->refresh_rate_numerator : 0, dm ? dm->refresh_rate_denominator : 0);
    }
}

bool pad_down(int binding) {
    if (!g_pad || binding == kPadNone) return false;
    if (binding == kPadLeftTrigger) return SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000;
    if (binding == kPadRightTrigger) return SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000;
    return SDL_GetGamepadButton(g_pad, (SDL_GamepadButton)binding);
}

bool action_down(int a) {
    const bool *k = SDL_GetKeyboardState(nullptr);
    return (g_cfg.key[a] > 0 && k[g_cfg.key[a]]) || pad_down(g_cfg.pad[a]);
}

std::string timestamp() {
    time_t t = time(nullptr);
    struct tm lt;
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char buf[32];
    strftime(buf, sizeof buf, "%Y%m%d_%H%M%S", &lt);
    return buf;
}

void hotkey(int action) {
    switch (action) {
    case kActSwap:
        video_toggle_swap();
        break;
    case kActShot:
        g_shot_pending = true;
        break;
    case kActFullscreen:
        frontend_set_fullscreen(!g_cfg.fullscreen);
        break;
    default:
        break;
    }
}

// A gamepad opened: a PlayStation one's light bar green, like Link (DualSense, DualShock 4).
void gamepad_opened() {
    SDL_GamepadType t = SDL_GetGamepadType(g_pad);
    if (t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5) SDL_SetGamepadLED(g_pad, 24, 170, 64);
    fprintf(stderr, "[input] gamepad: %s, type %d, %d touchpad(s)\n", SDL_GetGamepadName(g_pad), (int)t,
            SDL_GetNumGamepadTouchpads(g_pad));
}

// The gamepad's touchpad (config touchpad): where the finger is, as a point of the touch
// screen (the pad's edges are hard to reach: its middle 92 % is the whole screen), and
// whether it touches there.
bool touchpad_point(float &x, float &y, bool &touch) {
    if (!g_pad || g_cfg.touchpad == kTouchpadOff || SDL_GetNumGamepadTouchpads(g_pad) < 1) return false;
    bool down = false;
    float fx, fy, pressure;
    if (!SDL_GetGamepadTouchpadFinger(g_pad, 0, 0, &down, &fx, &fy, &pressure) || !down) return false;
    x = SDL_clamp((fx - 0.04f) / 0.92f * 256.0f, 0.0f, 255.0f);
    y = SDL_clamp((fy - 0.04f) / 0.92f * 192.0f, 0.0f, 191.0f);
    touch = g_cfg.touchpad == kTouchpadDirect || SDL_GetGamepadButton(g_pad, SDL_GAMEPAD_BUTTON_TOUCHPAD);
    return true;
}

void handle_events() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (menu_is_open() && menu_capture_event(e)) continue;
        ui_process_event(e);
        switch (e.type) {
        case SDL_EVENT_QUIT:
            quit();
        case SDL_EVENT_KEY_DOWN:
            if (e.key.repeat) break;
            if (e.key.scancode == SDL_SCANCODE_F1 || e.key.scancode == SDL_SCANCODE_ESCAPE) {
                menu_set_open(!menu_is_open());
                break;
            }
            if (!menu_is_open()) {
                for (int a : {kActSwap, kActShot, kActFullscreen})
                    if (g_cfg.key[a] && g_cfg.key[a] == (int)e.key.scancode) hotkey(a);
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
                menu_set_open(!menu_is_open());
                break;
            }
            if (!menu_is_open()) {
                for (int a : {kActSwap, kActShot, kActFullscreen})
                    if (g_cfg.pad[a] == e.gbutton.button) hotkey(a);
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            if (!g_pad) {
                g_pad = SDL_OpenGamepad(e.gdevice.which);
                if (g_pad) {
                    gamepad_opened();
                    osd_message(tr("Mando conectado: %s. Cómo se juega con mando (experimental): F1 > Cómo jugar"),
                                SDL_GetGamepadName(g_pad));
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (g_pad && SDL_GetGamepadID(g_pad) == e.gdevice.which) {
                SDL_CloseGamepad(g_pad);
                g_pad = nullptr;
                osd_message("%s", tr("Mando desconectado"));
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            g_focused = true;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            g_focused = false;
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            g_resize_ns = SDL_GetTicksNS();
            if (!g_cfg.fullscreen) SDL_GetWindowSize(g_win, &g_cfg.win_w, &g_cfg.win_h);
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
            update_display_hz();
            break;
        default:
            break;
        }
    }
}

float axis(SDL_GamepadAxis a) { return g_pad ? SDL_GetGamepadAxis(g_pad, a) / 32767.0f : 0.0f; }

// A stick (0 left, 1 right) with its dead zone and sensitivity applied: the tilt past
// the dead zone counts from 0 to 1, times the sensitivity (then capped at 1).
void stick(int which, float &x, float &y) {
    x = y = 0;
    if (!g_pad) return;
    float rx = axis(which ? SDL_GAMEPAD_AXIS_RIGHTX : SDL_GAMEPAD_AXIS_LEFTX);
    float ry = axis(which ? SDL_GAMEPAD_AXIS_RIGHTY : SDL_GAMEPAD_AXIS_LEFTY);
    float mag = std::sqrt(rx * rx + ry * ry), dz = g_cfg.stick_deadzone[which] / 100.0f;
    if (mag <= dz || mag < 1e-4f) return;
    float t = std::min(1.0f, (std::min(mag, 1.0f) - dz) / (1.0f - dz) * (g_cfg.stick_sensitivity[which] / 100.0f));
    x = rx / mag * t;
    y = ry / mag * t;
}

// The stick and the move keys as one direction (-1..1, y down; dead zone already out).
void move_input(float &mx, float &my) {
    mx = my = 0;
    if (g_cfg.left_stick == kStickMove) stick(0, mx, my);
    float kx = (action_down(kActMoveRight) ? 1.0f : 0.0f) - (action_down(kActMoveLeft) ? 1.0f : 0.0f);
    float ky = (action_down(kActMoveDown) ? 1.0f : 0.0f) - (action_down(kActMoveUp) ? 1.0f : 0.0f);
    if (kx != 0 || ky != 0) {
        float len = std::sqrt(kx * kx + ky * ky), k = action_down(kActWalk) ? 0.33f : 1.0f;
        mx = kx / len * k;
        my = ky / len * k;
    }
    if (g_script_pad.move_x != 0 || g_script_pad.move_y != 0) {
        mx = g_script_pad.move_x;
        my = g_script_pad.move_y;
    }
}

uint32_t read_buttons() {
    uint32_t b = 0;
    for (int a = 0; a < kDsButtons; a++)
        if (action_down(a)) b |= 1u << a;
    g_blow = action_down(kActBlow) || g_script_blow || g_pad_out.blow;
    bool pad_style = g_cfg.control_style == kControlPad;
    float mx, my;
    move_input(mx, my);
    if (g_cfg.left_stick == kStickDpad) stick(0, mx, my);
    // Away from Link on foot and the train's cab (talking, menus, the map, the title...), the
    // gamepad-style buttons are the DS buttons in the same place (A passes the messages,
    // the item button is R) and the stick / move keys the +Control Pad; on the train talk
    // is still A (its messages), the rest are the train's; with an item out and for a
    // question they are padtouch.cpp's too. A button still held from a gesture waits to be
    // let go.
    static bool held_talk, held_roll, held_sword;
    bool talk = action_down(kActTalk) || g_script_pad.talk;
    bool roll = action_down(kActRoll) || g_script_pad.roll;
    bool sword = action_down(kActSword) || g_script_pad.sword;
    if (pad_style && (g_pad_mode == kPadFoot || g_pad_mode == kPadItem || g_pad_mode == kPadAnswer)) held_talk = talk;
    if (pad_style && g_pad_mode != kPadOff) {
        held_roll = roll;
        held_sword = sword;
    }
    held_talk &= talk;
    held_roll &= roll;
    held_sword &= sword;
    if (pad_style) {
        if (talk && !held_talk) b |= 1u << kActA;
        if (roll && !held_roll) b |= 1u << kActB;
        if (sword && !held_sword) b |= 1u << kActY;
        if (g_pad_out.hold_r) b |= 1u << kActR;
        if (g_pad_mode == kPadAnswer)   // up / down choose the answer: not the game's
            b &= ~(1u << kActUp | 1u << kActDown | 1u << kActLeft | 1u << kActRight | 1u << kActA);
    }
    if (!pad_style || g_pad_mode == kPadOff) {
        if (mx < -0.4f) b |= 1u << kActLeft;   // about half way, past the dead zone
        if (mx > 0.4f) b |= 1u << kActRight;
        if (my < -0.4f) b |= 1u << kActUp;
        if (my > 0.4f) b |= 1u << kActDown;
    }
    return b;
}

// Stylus: the mouse over the bottom screen, else the gamepad cursor (touch button),
// else, gamepad style, the gestures for Link and the train (padtouch.cpp). On the train
// the right stick looks around instead of moving the cursor.
void update_touch(Machine &m, bool scripted_touch) {
    const ScreenRect &r = video_screens()[1];
    uint64_t now = SDL_GetTicksNS();
    int tx = -1, ty = -1;
    float wx, wy;
    SDL_MouseButtonFlags mb = SDL_GetMouseState(&wx, &wy);
    float d = SDL_GetWindowPixelDensity(g_win);
    float px = wx * d, py = wy * d;
    if ((mb & SDL_BUTTON_LMASK) && r.visible && px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h) {
        tx = SDL_clamp((int)((px - r.x) / r.w * 256), 0, 255);
        ty = SDL_clamp((int)((py - r.y) / r.h * 192), 0, 191);
    }
    bool pad_style = g_cfg.control_style == kControlPad;
    float rx = 0, ry = 0;
    stick(1, rx, ry);
    if (g_pad && g_cfg.right_stick_cursor && !(pad_style && padtouch_camera())) {
        float mag = std::sqrt(rx * rx + ry * ry);
        if (mag > 0) {
            float speed = 7.0f * mag;   // px per frame at full tilt; finer near the centre (mag^2)
            g_cursor[0] = SDL_clamp(g_cursor[0] + rx * speed, 0.0f, 255.0f);
            g_cursor[1] = SDL_clamp(g_cursor[1] + ry * speed, 0.0f, 191.0f);
            g_cursor_seen = now;
        }
    }
    float fx, fy;
    bool finger_touch;
    if (touchpad_point(fx, fy, finger_touch)) {   // the touchpad: the finger moves the cursor, and touches
        g_cursor[0] = fx;
        g_cursor[1] = fy;
        g_touchpad_seen = now;
        if (tx < 0 && finger_touch) {
            tx = (int)fx;
            ty = (int)fy;
        }
    }
    if (tx < 0 && (pad_down(g_cfg.pad[kActTouch]) || (g_cfg.key[kActTouch] && action_down(kActTouch)))) {
        g_cursor_seen = now;
        tx = (int)g_cursor[0];
        ty = (int)g_cursor[1];
    }
    bool busy = tx >= 0 || scripted_touch;
    if (pad_style) {
        PadInput in;
        move_input(in.move_x, in.move_y);
        in.look_x = g_script_pad.look_x != 0 || g_script_pad.look_y != 0 ? g_script_pad.look_x : rx;
        in.look_y = g_script_pad.look_x != 0 || g_script_pad.look_y != 0 ? g_script_pad.look_y : ry;
        in.talk = action_down(kActTalk) || g_script_pad.talk;
        in.sword = action_down(kActSword) || g_script_pad.sword;
        in.sword_target = g_cfg.sword_target;
        in.roll = action_down(kActRoll) || g_script_pad.roll;
        in.item = action_down(kActItem) || g_script_pad.item;
        float sx = 0, sy = 0;
        if (g_cfg.left_stick == kStickDpad) stick(0, sx, sy);
        in.up = action_down(kActUp) || (g_script_keys & 1u << kActUp) || sy < -0.5f;
        in.down = action_down(kActDown) || (g_script_keys & 1u << kActDown) || sy > 0.5f;
        padtouch_frame(m, in, busy, g_pad_out);
        g_pad_mode = g_pad_out.mode;
        if (g_pad_out.touch && !busy) {
            tx = g_pad_out.x;
            ty = g_pad_out.y;
        }
    } else {
        g_pad_out = PadOutput();
        g_pad_mode = kPadOff;
    }
    if (scripted_touch) return;
    if (tx >= 0) m.TouchScreen((uint16_t)tx, (uint16_t)ty);
    else m.ReleaseScreen();
}

void push_audio(Machine &m) {
    static std::vector<int16_t> buf;
    int n = m.SPU.GetOutputSize();
    if (n <= 0) return;
    buf.resize((size_t)n * 2);
    n = m.SPU.ReadOutput(buf.data(), n);
    if (!g_audio || n <= 0) return;
    const int bytes_per_ms = kAudioRate * 4 / 1000;
    int queued = SDL_GetAudioStreamQueued(g_audio);
    if (queued > 200 * bytes_per_ms) return;   // far behind (e.g. after a pause): drop
    SDL_PutAudioStreamData(g_audio, buf.data(), n * 4);
    // keep ~60 ms queued by playing up to 0.5% faster or slower (inaudible)
    float err = (queued - 60.0f * bytes_per_ms) / (60.0f * bytes_per_ms);
    SDL_SetAudioStreamFrequencyRatio(g_audio, 1.0f + SDL_clamp(err, -1.0f, 1.0f) * 0.005f);
    for (int i = 0; i < n * 2; i++) {
        int v = buf[i] < 0 ? -buf[i] : buf[i];
        if (v > g_audio_peak) g_audio_peak = v;
    }
    g_audio_samples += (uint64_t)n;
}

void compile_shaders(Machine &m) {
    int cur = 0, count = 0;
    uint64_t last = 0, t0 = SDL_GetTicksNS();
    while (video_needs_shader_compile(m)) {
        video_shader_compile_step(m, cur, count);
        uint64_t now = SDL_GetTicksNS();
        if (now - last > 30000000ull) {
            last = now;
            SDL_PumpEvents();
            if (SDL_HasEvent(SDL_EVENT_QUIT)) quit();
            video_draw_game(m, 0.25f);
            ui_begin_frame();
            ui_draw_progress(tr("Preparando los gráficos..."), cur + 1, count);
            ui_end_frame();
            show(false);
        }
    }
    video_shader_compile_done();
    fprintf(stderr, "[video] %d shaders ready in %.1f s\n", count, (SDL_GetTicksNS() - t0) / 1e9);
}

void apply_video(Machine &m) {
    video_apply(m);
    if (video_needs_shader_compile(m)) compile_shaders(m);
}

// The graphics card's progress on the last frame in between: done once this is signalled.
GLsync g_between_fence;
bool g_gpu_behind;   // the last frame in between due was put off for it

// Whether the graphics card has finished the last frame in between. While it has not, it is
// behind, and another would queue up more work ahead of the game's next 3D frame, which the
// emulation then waits for: the game slows down. Frames in between wait for it instead (or,
// aimed at the display's refreshes, skip one), so that there are as many as the card can draw.
bool gpu_caught_up() {
    if (!g_between_fence) return true;
    if (glClientWaitSync(g_between_fence, GL_SYNC_FLUSH_COMMANDS_BIT, 0) == GL_TIMEOUT_EXPIRED) return false;
    glDeleteSync(g_between_fence);
    g_between_fence = nullptr;
    return true;
}

// fence: a frame in between, followed on the graphics card (before the swap, which may wait
// for the display)
void present(Machine &m, float brightness, bool game, bool fence = false) {
    video_draw_game(m, brightness);
    if (game && g_pshot_count && g_frame >= g_pshot_from) {   // debug: kept in memory, saved at the end
        PresentShot ps;
        int w, h;
        video_read_window(ps.rgba, w, h);
        if (w >= 1280) {   // big windows at half size (2x2 averaged), or a few hundred do not fit
            int hw = w / 2, hh = h / 2;
            std::vector<uint8_t> half((size_t)hw * hh * 4);
            for (int y = 0; y < hh; y++)
                for (int x = 0; x < hw; x++)
                    for (int c = 0; c < 4; c++) {
                        const uint8_t *q = &ps.rgba[((size_t)(2 * y) * w + 2 * x) * 4 + c];
                        half[((size_t)y * hw + x) * 4 + c] = (uint8_t)((q[0] + q[4] + q[w * 4] + q[w * 4 + 4] + 2) / 4);
                    }
            ps.rgba.swap(half);
            w = hw, h = hh;
        }
        ps.w = (uint32_t)w, ps.h = (uint32_t)h;
        ps.frame = m.NumFrames, ps.vcount = m.GPU.VCount, ps.ns = SDL_GetTicksNS(), ps.x = g_pshot_x;
        g_pshots.push_back(std::move(ps));
        g_pshot_x = -9;
        if (g_pshots.size() >= g_pshot_count) {
            FILE *f = fopen((g_shot_dir + "/presents.txt").c_str(), "w");
            for (size_t i = 0; i < g_pshots.size(); i++) {
                const PresentShot &p = g_pshots[i];
                char name[64];
                snprintf(name, sizeof name, "/present_%04zu.ppm", i);
                if (FILE *img = fopen((g_shot_dir + name).c_str(), "wb")) {
                    fprintf(img, "P6\n%u %u\n255\n", p.w, p.h);
                    for (size_t k = 0; k < p.rgba.size(); k += 4) fwrite(&p.rgba[k], 1, 3, img);
                    fclose(img);
                }
                if (f) fprintf(f, "%zu %.3f ms frame %u line %u x %.3f\n", i, (p.ns - g_pshots[0].ns) / 1e6, p.frame,
                               p.vcount, p.x);
            }
            if (f) fclose(f);
            g_pshots.clear();
            g_pshot_count = 0;
        }
    }
    if (g_shot_pending) {
        g_shot_pending = false;
        std::string dir = data_dir() + "capturas";
        SDL_CreateDirectory(dir.c_str());
        std::string name = "spirit_tracks_" + timestamp() + ".png";
        if (video_save_window_png(dir + "/" + name)) osd_message(tr("Captura guardada: capturas/%s"), name.c_str());
        else osd_message("%s", tr("No se pudo guardar la captura"));
    }
    bool cursor = g_pad && ((g_cfg.right_stick_cursor && SDL_GetTicksNS() - g_cursor_seen < 3000000000ull) ||
                            SDL_GetTicksNS() - g_touchpad_seen < 1000000000ull);
    UiMarker marker;   // the item's aim, the answer chosen
    if (g_pad_out.marker && game) {
        marker.kind = g_pad_mode == kPadAnswer ? 2 : 1;
        marker.x = g_pad_out.mx;
        marker.y = g_pad_out.my;
        marker.path_n = g_pad_out.path_n;
        marker.path = g_pad_out.path;
    }
    if (g_cfg.show_fps || ui_overlays_active() || cursor || marker.kind) {
        ui_begin_frame();
        ui_draw_overlays(g_fps, g_cfg.show_fps, cursor ? g_cursor : nullptr, vkp_frame_gen_multiplier(), &marker);
        ui_end_frame();
    }
    if (g_shot_every && g_frame + 1 >= g_shot_from && (g_frame + 1) % g_shot_every == 0) {   // debug: the window too,
        // with its overlays
        char name[64];
        snprintf(name, sizeof name, "/win_%05u.png", g_frame + 1);
        video_save_window_png(g_shot_dir + name);
    }
    if (fence) {
        if (g_between_fence) glDeleteSync(g_between_fence);
        g_between_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    swap_frame(game);
    if (game) g_fps_frames++, g_stat_shown++;
}

void run_menu(Machine &m) {
    if (g_audio) SDL_PauseAudioStreamDevice(g_audio);
    video_set_vsync(true);
    int debug_frames = 0;
    while (menu_is_open() && !menu_quit_requested()) {
        handle_events();
        netsync_frame(false);   // the other copies keep hearing from this one (and F1 > Red local shows them)
        if (video_needs_shader_compile(m)) compile_shaders(m);
        video_draw_game(m, 0.4f);
        ui_begin_frame();
        menu_draw(m);
        ui_end_frame();
        if (g_menu_at && !g_shot_dir.empty()) {   // debug: save each page, top and end, then close
            int page = debug_frames / 20, step = debug_frames % 20;
            if (step == 9 || step == 19) {
                char path[64];
                snprintf(path, sizeof path, step == 9 ? "/menu_%d.png" : "/menu_%d_end.png", page);
                video_save_window_png(g_shot_dir + path);
                if (step == 9) menu_debug_scroll_to_end();
                else menu_debug_select_tab(page + 1);
            }
            if (++debug_frames >= 20 * menu_page_count()) menu_set_open(false);
        }
        show(false);
        if (video_vulkan()) {
            // with frame generation enabled the swap chain does not wait for the display:
            // keep the menu at the display's rate
            static uint64_t next;
            uint64_t now = SDL_GetTicksNS(), period = (uint64_t)(1e9 / std::max(g_display_hz, 30.0));
            if (next > now && next - now <= period) SDL_DelayPrecise(next - now);
            next = std::max(next + period, now);
        } else {
            SDL_Delay(4);
        }
    }
    if (menu_quit_requested()) quit();
    if (!g_debug) config_save();
    video_set_vsync(g_cfg.vsync);
    vkp_reset_history();
    if (g_audio) {
        SDL_ClearAudioStream(g_audio);
        SDL_ResumeAudioStreamDevice(g_audio);
    }
    g_next_ns = SDL_GetTicksNS() + kFrameNs;
}

void wait_for_focus(Machine &m) {
    if (g_focused || !g_cfg.pause_unfocused || g_debug) return;
    if (g_audio) SDL_PauseAudioStreamDevice(g_audio);
    while (!g_focused && !menu_is_open()) {
        handle_events();
        netsync_frame(false);
        present(m, 0.6f, false);
        SDL_Delay(50);
    }
    vkp_reset_history();
    if (g_audio) {
        SDL_ClearAudioStream(g_audio);
        SDL_ResumeAudioStreamDevice(g_audio);
    }
    g_next_ns = SDL_GetTicksNS() + kFrameNs;
}

// Automatic resolution, performance side: when the game runs below full speed at the
// automatic internal resolution because the graphics card does not keep up, lower it a
// step. Every change recompiles the 3D shaders, so this is a ceiling that sticks (saved
// per graphics card) rather than a resolution that floats. The GPU is taken to be the
// limit when the game thread spends a good part of the time waiting for it; with the
// thread busy all the time, a lower resolution would not help. When the card's own time
// per frame is known (video_gpu_time) and well over what a 60 Hz frame allows, it goes
// straight to the resolution that fits instead of a step at a time.
struct PerfGuard {
    uint64_t t0 = 0, last = 0, wait0 = 0;
    uint32_t frames = 0;
    GpuTime gpu0;
} g_perf;

float g_gpu_ms = -1;   // graphics card time per game frame, last measured while playing
int g_gpu_ms_scale;

void perf_guard(Machine &m) {
    uint64_t now = SDL_GetTicksNS();
    bool hitch = now - g_perf.last > 250000000ull;   // a pause: menu, loading, shaders, focus...
    g_perf.last = now;
    bool on = g_cfg.scale == 0 && video_active_renderer() != kRendererSoftware && video_active_scale() > 2 &&
              !g_fast && !action_down(kActFast) && !(g_cfg.vsync && g_display_hz < 58.5);   // < 60 Hz display: it sets the pace
    if (!on || hitch || !g_perf.t0) {
        g_perf.t0 = on ? now : 0;
        g_perf.wait0 = waited_ns();
        g_perf.frames = 0;
        g_perf.gpu0 = video_gpu_time();
        return;
    }
    g_perf.frames++;
    if (now - g_perf.t0 < 5000000000ull) return;
    uint64_t waited = waited_ns();
    double wall = (now - g_perf.t0) / 1e9;
    float fps = (float)(g_perf.frames / wall), busy = (float)std::max(0.0, 1.0 - (waited - g_perf.wait0) / 1e9 / wall);
    GpuTime gt = video_gpu_time();
    float gpu_ms = gt.frames > g_perf.gpu0.frames
                       ? (float)((gt.ns - g_perf.gpu0.ns) / 1e6 / (double)(gt.frames - g_perf.gpu0.frames)) : -1.0f;
    g_perf.t0 = now;
    g_perf.wait0 = waited;
    g_perf.frames = 0;
    g_perf.gpu0 = gt;
    if (fps >= 55.0f) return;
    int cur = video_active_scale();
    if (busy > 0.9f) {
        fprintf(stderr, "[video] %.1f fps at %dx, CPU busy %.0f%%: the CPU is the limit\n", fps, cur, busy * 100);
        return;
    }
    // the 3D and the composition cost about the number of pixels drawn (the square of the
    // scale): the largest scale that leaves a margin within the 16.7 ms of a frame
    int to = cur - 1;
    if (gpu_ms > 0) to = std::clamp((int)std::floor(cur * std::sqrt(12.0f / gpu_ms)), 2, cur - 1);
    fprintf(stderr, "[video] %.1f fps at %dx, CPU busy %.0f%%, graphics card %.1f ms per frame: automatic "
            "resolution lowered to %dx\n", fps, cur, busy * 100, gpu_ms, to);
    g_cfg.auto_limit = to;
    apply_video(m);
    osd_message(tr("Resolución automática bajada a %dx para mantener los 60 FPS"), to);
}

// Frames shown (fps_limit). At about the DS's 60, every emulated frame, as ever. Under it,
// those that fall due on a grid at fps_limit's intervals. Over it (with interpolation),
// only frames on that grid, whenever they fall: while the emulation waits for its time,
// and while it runs (frontend_midframe, every few scanlines). Each shows the game as it was
// a little while before (g_behind_ns), part of the way from the last emulated frame to the
// next: the 3D drawn in between two scenes (interp.cpp), the 2D the emulated frame's. That
// delay, longer than emulating a frame usually takes, is what keeps the steps even: the
// emulated frame each one needs is ready by then. With vsync, at most the screen's refresh.
//
// With vsync in full screen, each frame in between is drawn for one of the display's
// refreshes and sent a little before it (lead_ns), so that it shows at that refresh,
// nothing waits for the display, and the steps on screen are even. Where the refreshes
// fall is learnt from a swap that had to wait: it ended at one. Without that, frames go
// out on the clock, at whatever point of the display's refresh they fall; when that point
// drifts to the refresh itself, two frames come within one refresh, every swap then waits
// for the display (and the emulation with it: frames late), and one that misses its
// refresh shows late or torn. A swap that waits again (the clock drifted from the
// display's, a frame came too late, the driver keeps more than one frame queued) puts the
// next frame one refresh further on, which empties the queue; if the frame that missed
// was sent in time, frames are sent earlier from then on (g_slack_ns).
// In a window on Windows the desktop's compositor puts the frames on the screen, never
// torn: frames go out on the clock, without waiting for the display at all.
uint64_t g_grid_ns;                  // when the next frame is to be shown
uint64_t g_start_ns;                 // when the emulated frame running now was due to start
uint64_t g_done_start_ns;            // the same for the last one done (frames in between count from it)
uint64_t g_behind_ns = 8000000;      // how far behind the clock the frames in between show the game
uint64_t g_extra_cost_ns = 3000000;  // what showing a frame in between takes (moving average)
uint64_t g_draw_cost_ns = 2000000;   // the same without the swap
uint64_t g_refresh_ns;               // a refresh of the display (0: not known)
uint64_t g_target_ns;                // the refresh the next frame is for (with g_refresh_ns)
uint64_t g_slack_ns = 1000000;       // the least time from a swap to the refresh it is for
int64_t g_last_margin = -1;          // the last swap's time before its refresh (-1: not aimed)
bool g_in_between;                   // frames in between are shown now
bool g_lockable;                     // ...in full screen with vsync: aimed at the refreshes
uint32_t g_emu_ns[60], g_emu_at;     // recent emulated frames: from their due start to done

bool fast_forward() { return g_fast || action_down(kActFast); }

uint64_t present_period() {
    // "unlimited": up to 1000 a second (more would show the same image again)
    uint64_t p = g_cfg.fps_limit > 0 ? (uint64_t)(1e9 / g_cfg.fps_limit) : 1000000;
    if (g_cfg.vsync && g_display_hz > 1.0) p = std::max(p, (uint64_t)(1e9 / g_display_hz));
    return p;
}

enum ShowMode { kEveryFrame, kFewer, kInBetween };

ShowMode show_mode(Machine &m) {
    if (fast_forward()) return kEveryFrame;
    uint64_t p = present_period();
    if (p > kFrameNs * 105 / 100) return kFewer;
    if (p >= kFrameNs * 95 / 100 || frame_gen_wanted() || !interp_active(m)) return kEveryFrame;
    return kInBetween;
}

// Whether the emulated frame just done is shown (moving the grid on), when not in between.
bool show_emulated_frame(ShowMode mode, uint64_t now) {
    uint64_t p = present_period();
    if (mode == kEveryFrame) {
        g_grid_ns = now + p;
        return true;
    }
    // due, or nearly (half a frame early: the next chance may be later still)
    if (now + std::min(p, kFrameNs) / 2 < g_grid_ns) return false;
    g_grid_ns += p;
    if (g_grid_ns <= now) g_grid_ns = now + p;   // fell behind: from now on
    return true;
}

// The delay of the frames in between: most emulated frames (all but 1 in 20 of the last
// 60) done within it, with the pairing of their 3D scene, plus a margin. It moves slowly:
// every change shifts what is shown.
void update_behind(uint64_t emu_ns) {
    g_emu_ns[g_emu_at++ % 60] = (uint32_t)std::min<uint64_t>(emu_ns, 1000000000u);
    uint32_t sorted[60];
    int n = (int)std::min<uint32_t>(g_emu_at, 60);
    std::copy(g_emu_ns, g_emu_ns + n, sorted);
    std::nth_element(sorted, sorted + n * 19 / 20, sorted + n);
    int64_t want = std::clamp<int64_t>((int64_t)sorted[n * 19 / 20] + 1000000, 2000000, 16000000);
    int64_t d = std::clamp<int64_t>(want - (int64_t)g_behind_ns, -50000, 200000);
    g_behind_ns = (uint64_t)((int64_t)g_behind_ns + d);
}

uint64_t refresh_period() { return (uint64_t)(1e9 / std::max(g_display_hz, 30.0)); }

// Drawing and sending a frame, and a margin: for the graphics card to finish it before the
// refresh, and for a frame due while the emulation runs (frontend_midframe comes every few
// scanlines, but the 3D, a long stretch of game code... can hold it up a few ms).
// On a fast display, less: well within one refresh, or the frame for the next one would
// queue behind it.
uint64_t draw_ns() { return std::min<uint64_t>(g_draw_cost_ns, 6000000); }
uint64_t lead_ns() {
    int64_t margin = std::clamp<int64_t>((int64_t)(refresh_period() * 6 / 10) - (int64_t)draw_ns(), 1000000, 4000000);
    return draw_ns() + std::max<uint64_t>((uint64_t)margin, g_slack_ns + 2000000);
}

// The next frame is for the first refresh at least `after` and drawable from now on.
void aim(uint64_t after, uint64_t now) {
    uint64_t d = refresh_period();
    after = std::max(after, now + lead_ns());
    if (after > g_refresh_ns) g_refresh_ns += (after - g_refresh_ns + d - 1) / d * d;
    g_target_ns = g_refresh_ns;
    g_grid_ns = g_target_ns - lead_ns();
}

// Shows the frame in between for now (or for its refresh).
void present_in_between(Machine &m) {
    uint64_t t0 = SDL_GetTicksNS();
    bool locked = g_lockable && g_refresh_ns;
    // too late for its refresh (the emulation came first): for the one it can make
    if (locked && t0 + draw_ns() > g_target_ns) aim(t0, t0);
    if (!gpu_caught_up()) {
        // the graphics card is still on the last one: this one is put off, when aimed at the
        // refreshes to the next one, otherwise for a moment
        uint64_t p = present_period();
        if (locked) aim(g_target_ns + p - refresh_period() / 2, t0);
        else g_grid_ns = t0 + std::min<uint64_t>(p / 2, 1000000);
        if (!g_gpu_behind || locked) g_stat_gpu_skips++;
        g_gpu_behind = true;
        return;
    }
    g_gpu_behind = false;
    uint64_t target = g_target_ns;
    // the game as it was g_behind_ns before it is drawn: when locked, before it is due to
    // be drawn for its refresh, so that every step is one refresh
    double at = locked ? (double)g_grid_ns : (double)t0;
    double x = (at - (double)g_done_start_ns - (double)g_behind_ns) / (double)kFrameNs;
    interp_prepare(m, std::clamp(x, -0.999, 0.999));
    g_pshot_x = x;
    present(m, 1.0f, true, true);
    uint64_t p = present_period(), now = SDL_GetTicksNS();
    uint64_t swap = g_swap_end_ns - g_swap_begin_ns;
    if (g_lockable && swap > 2000000) {
        // The swap waited for a refresh: the frame before missed its own. This one shows at
        // the next refresh, so the next frame is for the one after (one refresh shows this
        // one twice). If the frame before was sent with the time asked for, that is too little.
        if (g_last_margin >= (int64_t)g_slack_ns)
            g_slack_ns = std::min<uint64_t>((uint64_t)g_last_margin + 500000, refresh_period() * 4 / 10);
        g_refresh_ns = g_swap_end_ns;
        aim(g_refresh_ns + refresh_period() + p - refresh_period() / 2, now);
    } else if (locked) {
        if (g_slack_ns > 1000000) g_slack_ns -= 1000;   // back down slowly (a ms in about a thousand frames)
        aim(g_target_ns + p - refresh_period() / 2, now);
    } else {
        g_grid_ns += p;
        if (g_grid_ns + p / 2 <= now) g_grid_ns = now + p / 2;   // fell behind: from now on
    }
    g_last_margin = locked ? (int64_t)target - (int64_t)g_swap_begin_ns : -1;
    g_extra_cost_ns = (g_extra_cost_ns * 7 + (now - t0)) / 8;
    g_draw_cost_ns = (g_draw_cost_ns * 7 + (now - t0 - swap)) / 8;
}

// Waits until the next emulated frame is due, showing frames in between meanwhile.
// Returns the time spent waiting (not drawing).
uint64_t pace(Machine &m) {
    uint64_t now = SDL_GetTicksNS();
    if (fast_forward()) {
        video_set_vsync(false);
        g_next_ns = now + kFrameNs;
        return 0;
    }
    // frames in between: in full screen aimed at the refreshes, in a window on Windows left
    // to the compositor (see g_grid_ns)
    bool full = SDL_GetWindowFlags(g_win) & SDL_WINDOW_FULLSCREEN;
    static bool was_full, was_vsync;
    if (full != was_full || g_cfg.vsync != was_vsync) g_refresh_ns = 0, g_slack_ns = 1000000;   // another display timing
    was_full = full, was_vsync = g_cfg.vsync;
    g_lockable = g_cfg.vsync && g_in_between && full;
#ifdef _WIN32
    Vsync how = !g_in_between ? Vsync::Adaptive : full ? Vsync::Strict : Vsync::Compositor;
#else
    Vsync how = g_lockable ? Vsync::Strict : Vsync::Adaptive;
#endif
    video_set_vsync(g_cfg.vsync, how);
    // On a ~60 Hz display with vsync, follow the display (0.3% faster than a DS) so no
    // frame is ever shown twice; the audio rate control absorbs the difference.
    uint64_t period = kFrameNs, waited = 0;
    if (g_cfg.vsync && std::fabs(g_display_hz - 60.0) < 0.6) period = (uint64_t)(1e9 / g_display_hz);
    if (g_in_between) {
        for (;;) {
            // one due just before the emulation's time comes waits for frontend_midframe
            uint64_t at = std::max(g_grid_ns, now);
            if (at + g_extra_cost_ns + 500000 > g_next_ns) break;
            if (now < at) {
                SDL_DelayPrecise(at - now);
                waited += at - now;
            }
            present_in_between(m);
            now = SDL_GetTicksNS();
        }
    }
    if (now < g_next_ns) {
        SDL_DelayPrecise(g_next_ns - now);
        waited += g_next_ns - now;
    }
    if (now > g_next_ns + 1000000) {
        g_stat_late++;
        g_stat_late_max = std::max(g_stat_late_max, now - g_next_ns);
    }
    g_start_ns = g_next_ns;
    g_next_ns += period;
    if (now > g_next_ns + 4 * period) {   // fell behind: don't rush
        g_next_ns = now + period;
        g_start_ns = now;
        g_stat_resync++;
    }
    return waited;
}

}  // namespace

// ------------------------------------------------------------------------ services

void frontend_midframe(Machine &m) {
    if (!g_in_between) return;
    uint64_t now = SDL_GetTicksNS();
    if (now < g_grid_ns) return;
    // not when this frame already runs past the next one's time: the emulation comes first
    if (now + g_extra_cost_ns > g_next_ns) return;
    present_in_between(m);
}

SDL_Gamepad *frontend_gamepad() { return g_pad; }

// Over Bluetooth, a DualSense or DualShock 4 only sends its touchpad in its enhanced
// reports, which SDL turns on when asked (they stay on until it is reconnected).
void frontend_apply_touchpad() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, g_cfg.touchpad != kTouchpadOff ? "1" : "auto");
}
float frontend_fps() { return g_fps; }
bool frontend_gpu_ms(float &ms, int &scale) {
    ms = g_gpu_ms;
    scale = g_gpu_ms_scale;
    return g_gpu_ms >= 0;
}
double frontend_display_hz() { return g_display_hz; }

std::string frontend_frame_gen_blocker() {
    if (!video_vulkan()) return tr("Necesita la presentación con Vulkan.");
    if (!g_cfg.dlss_fg) return tr("Desactivada.");
    if (g_display_hz < 99.0 && !g_fg_force)
        return trf("Esta pantalla va a %.0f Hz: hace falta una de 100 Hz o más para ver los fotogramas generados "
                   "(se activa sola si mueves la ventana a una así).",
                   g_display_hz);
    if (g_fast || action_down(kActFast)) return tr("En pausa durante el avance rápido.");
    return "";
}
bool frontend_blowing() { return g_blow; }
bool frontend_mic_active() { return g_mic != nullptr; }

void frontend_reset_auto_limit() {
    g_cfg.auto_limit = 8;
    g_perf.t0 = 0;
}

void frontend_set_fullscreen(bool on) {
    g_cfg.fullscreen = on;
    g_fullscreen_once = false;   // the player's own choice from now on
    SDL_SetWindowFullscreen(g_win, on);
}

void frontend_apply_audio() {
    if (g_audio) SDL_SetAudioStreamGain(g_audio, g_cfg.volume / 100.0f);
    if (g_cfg.real_mic && !g_mic) {
        SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 47605};
        g_mic = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, nullptr, nullptr);
        if (g_mic) SDL_ResumeAudioStreamDevice(g_mic);
        else osd_message(tr("No se pudo abrir el micrófono: %s"), SDL_GetError());
    } else if (!g_cfg.real_mic && g_mic) {
        SDL_DestroyAudioStream(g_mic);
        g_mic = nullptr;
    }
}

// Samples from the PC's microphone for the DS one (0 when it is not in use).
int frontend_mic_read(int16_t *data, int count) {
    if (!g_mic) return 0;
    int avail = SDL_GetAudioStreamAvailable(g_mic) / 2;
    if (avail > count + 4096) {   // don't build up latency
        static std::vector<int16_t> sink;
        sink.resize((size_t)(avail - count));
        SDL_GetAudioStreamData(g_mic, sink.data(), (int)sink.size() * 2);
    }
    int got = SDL_GetAudioStreamData(g_mic, data, count * 2);
    return got > 0 ? got / 2 : 0;
}

void frontend_fatal(const char *message) {
    if (g_win) SDL_SetWindowFullscreen(g_win, false);
    std::string text = std::string(message) + "\n\n" + tr("Los detalles están en spirit-tracks.log.");
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Zelda: Spirit Tracks - error", text.c_str(), g_win);
}

bool frontend_init(const std::string &title, std::string &error) {
    SDL_SetHint(SDL_HINT_APP_NAME, "Zelda: Spirit Tracks");
    frontend_apply_touchpad();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        error = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    if (getenv("ST_VPAD")) {   // debug: a DualSense that is not there, with a touchpad
        static const SDL_VirtualJoystickTouchpadDesc pad = {2, {0, 0, 0}};
        SDL_VirtualJoystickDesc d;
        SDL_INIT_INTERFACE(&d);
        d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        d.vendor_id = 0x054c;   // Sony
        d.product_id = 0x0ce6;  // DualSense
        d.naxes = SDL_GAMEPAD_AXIS_COUNT;
        d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        d.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
        d.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
        d.ntouchpads = 1;
        d.touchpads = &pad;
        d.name = "Virtual DualSense";
        SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
        g_vpad = id ? SDL_OpenJoystick(id) : nullptr;
        fprintf(stderr, "[input] virtual gamepad %u: %s\n", (unsigned)id, g_vpad ? "ready" : SDL_GetError());
    }
    fprintf(stderr, "[video] SDL %d.%d.%d, video %s, audio %s\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION,
            SDL_MICRO_VERSION, SDL_GetCurrentVideoDriver(), SDL_GetCurrentAudioDriver());
    if (const char *v = getenv("ST_SHOT_DIR")) g_shot_dir = v;
    if (const char *v = getenv("ST_SHOT_EVERY")) g_shot_every = (uint32_t)atoi(v);
    if (const char *v = getenv("ST_SHOT_FROM")) g_shot_from = (uint32_t)atoi(v);
    if (const char *v = getenv("ST_INTERP_SHOTS")) g_interp_shots = (uint32_t)atoi(v);
    if (const char *v = getenv("ST_PRESENT_SHOTS")) sscanf(v, "%u:%u", &g_pshot_from, &g_pshot_count);
    if (const char *v = getenv("ST_MAX_FRAMES")) g_max_frames = (uint32_t)atoi(v);
    if (const char *v = getenv("ST_FAST")) g_fast = atoi(v) != 0;
    if (const char *v = getenv("ST_FAST_UNTIL")) g_fast_until = (uint32_t)atoi(v), g_fast = g_fast || g_fast_until;
    if (const char *v = getenv("ST_FG_FORCE")) g_fg_force = atoi(v) != 0;
    if (const char *v = getenv("ST_INPUT")) parse_script(v);
    if (const char *v = getenv("ST_MENU_AT")) g_menu_at = (uint32_t)atoi(v);
    if (const char *v = getenv("ST_SCALE_AT")) {
        for (const char *p = v; *p;) {
            unsigned f = 0;
            int sc = 0, n = 0;
            if (sscanf(p, "%u:%d%n", &f, &sc, &n) != 2) break;
            g_scale_at.push_back({f, sc});
            p += n;
            if (*p == ',') p++;
        }
    }
    if (const char *v = getenv("ST_CHEAT")) {
        for (const char *p = v; *p;) {
            unsigned f = 0;
            char what[16] = {};
            int n = 0, used = 0;
            if (sscanf(p, "%u:%15[a-z0-9]=%d%n", &f, what, &n, &used) != 3) break;
            g_cheat_at.push_back({f, what, n});
            p += used;
            if (*p == ',') p++;
        }
    }
    auto frame_list = [](const char *v, std::vector<uint32_t> &out) {
        for (const char *p = v; *p;) {
            char *end;
            unsigned long f = strtoul(p, &end, 10);
            if (end == p) break;
            out.push_back((uint32_t)f);
            p = *end == ',' ? end + 1 : end;
        }
    };
    if (const char *v = getenv("ST_DUMP")) frame_list(v, g_dump_at);
    if (const char *v = getenv("ST_FG_TOGGLE_AT")) frame_list(v, g_fg_toggle_at);
    if (!g_shot_dir.empty() && !g_shot_every) g_shot_every = 60;
    g_debug = g_max_frames || !g_script.empty() || g_menu_at || !g_scale_at.empty() || !g_dump_at.empty() ||
              !g_fg_toggle_at.empty() || !g_cheat_at.empty();
#ifndef _WIN32
    if (const char *v = getenv("ST_WATCHDOG")) watchdog_start(atoi(v) > 0 ? atoi(v) : 10);
    if (const char *v = getenv("ST_PROFILE")) profiler_start(v);
#endif

    // window size: the last one used, or what fits the screen for the layout
    SDL_Rect usable{0, 0, 1280, 720};
    SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable);
    int w = g_cfg.win_w, h = g_cfg.win_h;
    if (w < 200 || h < 150 || w > usable.w || h > usable.h) {
        float lw = 256, lh = 384;
        if (g_cfg.layout == kLayoutHorizontal) { lw = 512; lh = 192; }
        if (g_cfg.layout == kLayoutHybrid) { lw = 768.0f * (100 + g_cfg.hybrid_small) / 100; lh = 576; }
        if (g_cfg.layout == kLayoutSingle) { lw = 256; lh = 192; }
        float k = std::fmin(usable.w * 0.85f / lw, usable.h * 0.85f / lh);
        w = (int)(lw * k);
        h = (int)(lh * k);
    }
    // Presentation through Vulkan (Windows, for DLSS Frame Generation; vkpresent.h): the
    // window shown has no OpenGL of its own, the context lives on a hidden one. If Vulkan
    // cannot start, everything starts over with OpenGL presenting as before.
    bool vulkan = false;
#ifdef _WIN32
    if (g_cfg.present_vulkan && !getenv("ST_NO_VULKAN")) vulkan = vkp_preinit();
#endif
    std::string vk_error;
    for (;;) {
        SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        if (!vulkan) flags |= SDL_WINDOW_OPENGL;
        if (g_cfg.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
        g_win = SDL_CreateWindow(title.c_str(), w, h, flags);
        if (!g_win) {
            error = std::string("SDL_CreateWindow: ") + SDL_GetError();
            return false;
        }
        g_gl_win = vulkan ? SDL_CreateWindow("OpenGL", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN) : g_win;
        bool ok = g_gl_win && video_init(g_win, g_gl_win, error);
        if (!vulkan) {
            if (!ok) return false;
            break;
        }
        if (ok && vkp_init(g_win, vk_error)) break;
        if (!ok) vk_error = error.empty() ? SDL_GetError() : error;
        fprintf(stderr, "[video] Vulkan presentation unavailable (%s): OpenGL presents\n", vk_error.c_str());
        video_shutdown();
        if (g_gl_win) SDL_DestroyWindow(g_gl_win);
        SDL_DestroyWindow(g_win);
        g_gl_win = nullptr;
        error.clear();
        vulkan = false;
    }
    if (!ui_init(g_win, video_context())) {
        error = tr("No se pudo iniciar la interfaz (ImGui).");
        return false;
    }
    if (!vk_error.empty()) osd_message("%s", tr("No se pudo presentar con Vulkan: se usa OpenGL (detalles en F1 > Gráficos)"));
    video_set_vsync(g_cfg.vsync);
    update_display_hz();

    SDL_AudioSpec spec{SDL_AUDIO_S16, 2, kAudioRate};
    g_audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (g_audio) SDL_ResumeAudioStreamDevice(g_audio);
    else fprintf(stderr, "no audio: %s\n", SDL_GetError());
    frontend_apply_audio();

    // black frame while the ROM loads
    video_clear(0, 0, 0);
    show(false);
    return true;
}

SDL_Window *frontend_window() { return g_win; }

#ifdef _WIN32
#include <windows.h>   // GetModuleFileNameW (already pulled in by the OpenGL headers)
#endif

namespace {
std::vector<std::string> g_args;   // the command line, without the program
}

void frontend_keep_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) g_args.push_back(argv[i]);
}

void frontend_restart() {
    std::string exe;
#ifdef _WIN32
    wchar_t buf[4096];
    unsigned long n = GetModuleFileNameW(nullptr, buf, 4096);
    if (n > 0 && n < 4096) {
        if (char *u = SDL_iconv_wchar_utf8(buf)) {
            exe = u;
            SDL_free(u);
        }
    }
#else
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) exe.assign(buf, (size_t)n);
#endif
    if (!exe.empty()) {
        // the same options (--data, --game...): a new ROM picked in the menu is in the ini,
        // and --game names the one the menu replaced, so it is left out
        std::vector<const char *> args = {exe.c_str()};
        for (size_t i = 0; i < g_args.size(); i++) {
            const std::string &a = g_args[i];
            if (a == "--game") { i++; continue; }
            if (a.rfind("--game=", 0) == 0 || (!a.empty() && a[0] != '-')) continue;
            args.push_back(a.c_str());
            if (a == "--data" && i + 1 < g_args.size()) args.push_back(g_args[++i].c_str());
        }
        args.push_back(nullptr);
        if (SDL_Process *p = SDL_CreateProcess(args.data(), false)) SDL_DestroyProcess(p);   // it keeps running
    }
    quit();
}

// After the machine is created: the 3D renderer and its shaders, sound settings.
void frontend_attach(Machine &m) {
    m.SPU.SetInterpolation((melonDS::AudioInterpolation)g_cfg.interpolation);
    apply_video(m);
    if (g_cfg.renderer != video_active_renderer())
        osd_message("%s", tr("El renderizador elegido no está disponible en esta tarjeta gráfica"));
    g_next_ns = SDL_GetTicksNS() + kFrameNs;
    g_stat_ns = g_fps_t0 = SDL_GetTicksNS();
}

void frontend_frame(Machine &m) {
#ifndef _WIN32
    g_heartbeat++;
#endif
    uint64_t t_in = SDL_GetTicksNS();
    if (g_frame_exit) g_ft.emu += t_in - g_frame_exit;
    video_frame_done(m);
    if (action_down(kActFast)) interp_reset();   // (ST_FAST, for tests, keeps it)
    else interp_frame(m);
    ShowMode mode = show_mode(m);
    if (g_start_ns && t_in > g_start_ns) update_behind(t_in - g_start_ns + (interp_active(m) ? interp_pair_ns() : 0));
    g_done_start_ns = g_start_ns ? g_start_ns : t_in;
    if (mode == kInBetween) {
        if (!g_in_between) {   // from now on
            g_grid_ns = t_in;
            if (g_lockable && g_refresh_ns) aim(t_in, t_in);
        }
        g_in_between = true;
        if (t_in >= g_grid_ns) present_in_between(m);
    } else {
        g_in_between = false;
        if (show_emulated_frame(mode, t_in)) {
            interp_prepare(m, 0.0);
            present(m, 1.0f, true);
        }
    }
    g_ft.video += SDL_GetTicksNS() - t_in;
    push_audio(m);
    handle_events();
    if (g_menu_at && g_frame + 1 == g_menu_at) menu_set_open(true);
    if (g_frame == 120 && !langpack_notice().empty()) osd_message("%s", langpack_notice().c_str());
    if (menu_is_open()) run_menu(m);
    wait_for_focus(m);

    // automatic internal resolution: follow the window once it stops changing size
    if (g_resize_ns && SDL_GetTicksNS() - g_resize_ns > 400000000ull) {
        g_resize_ns = 0;
        if (g_cfg.scale == 0 && video_active_renderer() != kRendererSoftware &&
            video_wanted_scale() != video_active_scale())
            apply_video(m);
    }

    uint32_t script_keys = 0;
    bool scripted_touch = false;
    g_script_pad = PadInput();
    g_script_blow = false;
    for (const ScriptStep &st : g_script) {
        if (st.frame > g_frame) break;
        if (&st == &g_script.back() || (&st)[1].frame > g_frame) {
            script_keys = st.keys;
            g_script_pad.move_x = st.sx;
            g_script_pad.move_y = st.sy;
            g_script_pad.look_x = st.rx;
            g_script_pad.look_y = st.ry;
            g_script_pad.talk = st.talk;
            g_script_pad.sword = st.sword;
            g_script_pad.roll = st.roll;
            g_script_pad.item = st.item;
            g_script_blow = st.blow;
            if (g_vpad) {   // the touchpad's own mapping, backwards
                bool down = st.px >= 0;
                SDL_SetJoystickVirtualTouchpad(g_vpad, 0, 0, down, down ? 0.04f + st.px / 256.0f * 0.92f : 0,
                                               down ? 0.04f + st.py / 192.0f * 0.92f : 0, down ? 1.0f : 0);
                SDL_SetJoystickVirtualButton(g_vpad, SDL_GAMEPAD_BUTTON_TOUCHPAD, st.tclick);
            }
            if (st.tx >= 0) {
                m.TouchScreen((uint16_t)st.tx, (uint16_t)st.ty);
                scripted_touch = true;
            }
        }
    }
    g_script_keys = script_keys;
    update_touch(m, scripted_touch);   // first: the gamepad-style controls say what the buttons do
    uint32_t buttons = read_buttons() | script_keys;
    m.SetKeyMask(~buttons & 0xFFF);
    cheats_frame();
    netsync_frame();
    coop_frame(m);

    g_frame++;
    if (g_fast_until && g_frame >= g_fast_until) g_fast = false, g_fast_until = 0;   // debug: ST_FAST_UNTIL
    if (g_shot_every && g_frame >= g_shot_from && g_frame % g_shot_every == 0) {
        char name[64];
        snprintf(name, sizeof name, "/frame_%05u.ppm", g_frame);
        video_save_screens_ppm(m, g_shot_dir + name);
        for (uint32_t i = 0; i < g_interp_shots; i++) {   // debug: the frames in between (0: drawn so)
            snprintf(name, sizeof name, "/frame_%05u_%u.ppm", g_frame, i);
            interp_prepare(m, (double)i / g_interp_shots, i == 0, true);
            video_save_screens_ppm(m, g_shot_dir + name);
        }
    }
    for (uint32_t f : g_dump_at)
        if (f == g_frame && !g_shot_dir.empty()) {   // debug: memory for offline analysis
            char name[64];
            snprintf(name, sizeof name, "/ram_%05u.bin", g_frame);
            if (FILE *out = fopen((g_shot_dir + name).c_str(), "wb")) {
                fwrite(m.MainRAM, 1, m.MainRAMMask + 1, out);
                fclose(out);
            }
            snprintf(name, sizeof name, "/dtcm_%05u.bin", g_frame);
            if (FILE *out = fopen((g_shot_dir + name).c_str(), "wb")) {
                fwrite(m.ARM9.DTCM, 1, melonDS::DTCMPhysicalSize, out);
                fclose(out);
            }
            snprintf(name, sizeof name, "/oam_%05u.bin", g_frame);   // engine A's then B's
            if (FILE *out = fopen((g_shot_dir + name).c_str(), "wb")) {
                fwrite(&m.GPU.OAM[0], 1, 0x800, out);
                fclose(out);
            }
        }
    if (g_max_frames && g_frame >= g_max_frames) quit();

    for (auto &sa : g_scale_at)
        if (sa.first == g_frame) {
            fprintf(stderr, "[video] frame %u: scale %d\n", g_frame, sa.second);
            g_cfg.scale = sa.second;
            apply_video(m);
        }
    for (const CheatAt &ch : g_cheat_at)
        if (ch.frame == g_frame) {
            fprintf(stderr, "[cheat] frame %u: %s=%d\n", g_frame, ch.what.c_str(), ch.n);
            if (ch.what == "rupees") cheats_set_rupees(ch.n);
            else if (ch.what == "hearts") cheats_set_hearts(ch.n);
            else if (ch.what == "refill") cheats_refill_health();
            else if (ch.what == "item") cheats_set_item(std::abs(ch.n), ch.n >= 0);
            else if (ch.what == "quiver") cheats_set_quiver(ch.n);
            else if (ch.what == "bombbag") cheats_set_bomb_bag(ch.n);
            else if (ch.what == "potion1") cheats_set_potion(0, ch.n);
            else if (ch.what == "potion2") cheats_set_potion(1, ch.n);
            else if (ch.what == "tears") cheats_set_tears(ch.n);
            else if (ch.what == "keys") cheats_set_keys(ch.n);
        }
    for (uint32_t f : g_fg_toggle_at)
        if (f == g_frame) {
            g_cfg.dlss_fg = !g_cfg.dlss_fg;
            fprintf(stderr, "[video] frame %u: DLSS Frame Generation %s\n", g_frame, g_cfg.dlss_fg ? "on" : "off");
        }
    perf_guard(m);
    uint64_t now = SDL_GetTicksNS();
    if (now - g_fps_t0 >= 500000000ull) {
        g_fps = (float)(g_fps_frames * 1e9 / (double)(now - g_fps_t0));
        g_fps_frames = 0;
        g_fps_t0 = now;
    }
    {   // texture upscaling spikes: the frames where it cost the most
        static double last_ms;
        TexStats ts = texenhance_stats();
        double spent = ts.ms - last_ms;
        last_ms = ts.ms;
        if (spent > 4.0) fprintf(stderr, "[tex] frame %u: %.1f ms upscaling textures\n", g_frame, spent);
    }
    g_stat_frames++;
    if (now - g_stat_ns >= 5000000000ull) {
        fprintf(stderr, "[rt] frame %u, %.1f fps, audio %llu samples (peak %d)\n", g_frame,
                g_stat_frames * 1e9 / (double)(now - g_stat_ns), (unsigned long long)g_audio_samples, g_audio_peak);
        static uint64_t rb_ns, tex_n, r3d_ns, blit_ns;
        static uint32_t rb_n;
        static double tex_ms;
        double n = g_stat_frames * 1e6;
        TexStats ts = texenhance_stats();
        fprintf(stderr, "[perf] ms per frame: emulation %.2f (3D render %.2f, composite %.2f, read back %.2f in %u frames; "
                "textures %.2f, %llu new), video %.2f (present %.2f), waiting %.2f\n",
                g_ft.emu / n, (melonDS::Render3DNs - r3d_ns) / n, (melonDS::Blit3DNs - blit_ns) / n,
                (melonDS::ReadbackWaitNs - rb_ns) / n, melonDS::ReadbackCount - rb_n,
                (ts.ms - tex_ms) / g_stat_frames, (unsigned long long)(ts.enhanced + ts.replaced - tex_n), g_ft.video / n,
                g_ft.swap / n, g_ft.pace / n);
        {
            static GpuTime last;
            GpuTime gt = video_gpu_time();
            // only while playing: with the menu open the game stops and only the window is drawn
            if (gt.frames > last.frames && g_stat_frames * 10 >= (gt.frames - last.frames) * 9) {
                g_gpu_ms = (float)((gt.ns - last.ns) / 1e6 / (double)(gt.frames - last.frames));
                g_gpu_ms_scale = video_active_scale();
                fprintf(stderr, "[perf] graphics card: %.2f ms per frame at %dx (3D, composition, window)\n",
                        g_gpu_ms, g_gpu_ms_scale);
            }
            last = gt;
        }
        if (interp_available(m)) {
            InterpStats is = interp_stats();
            fprintf(stderr, "[interp] %u new 3D scenes (%u with frames in between), polygons: %.0f%% paired, "
                    "%.0f%% moved with their neighbours, %.0f%% by their matrices, %.0f%% more not sent again; "
                    "%u frames drawn in between (%u more as the frame came, the scene still being paired), %.1f shown "
                    "per second; CPU %.2f ms per scene, %.2f ms per frame drawn\n",
                    is.scenes, is.usable, is.polygons ? is.paired * 100.0 / is.polygons : 0.0,
                    is.polygons ? is.moved * 100.0 / is.polygons : 0.0, is.polygons ? is.exact * 100.0 / is.polygons : 0.0,
                    is.polygons ? is.gone * 100.0 / is.polygons : 0.0, is.drawn, is.unpaired, g_stat_shown / ((now - g_stat_ns) / 1e9),
                    is.scenes ? is.pair_ms / is.scenes : 0.0, is.drawn ? is.draw_ms / is.drawn : 0.0);
        }
        fprintf(stderr, "[pace] %u frames started late (latest %.1f ms), %u times too far behind to catch up",
                g_stat_late, g_stat_late_max / 1e6, g_stat_resync);
        if (g_stat_gpu_skips) fprintf(stderr, ", %u frames in between put off (graphics card behind)", g_stat_gpu_skips);
        fprintf(stderr, "\n");
        g_stat_shown = g_stat_late = g_stat_resync = g_stat_gpu_skips = 0;
        g_stat_late_max = 0;
        if (video_vulkan()) {
            VkpStatus vs = vkp_status();
            fprintf(stderr, "[vk] present %s, frame generation %s (x%.2f shown per game frame), Reflex %s\n",
                    vs.present_mode.c_str(), vs.fg_running ? "on" : frame_gen_wanted() ? "paused" : "off",
                    vkp_frame_gen_multiplier(), vs.reflex ? "available" : "-");
        }
        rb_ns = melonDS::ReadbackWaitNs;
        r3d_ns = melonDS::Render3DNs;
        blit_ns = melonDS::Blit3DNs;
        rb_n = melonDS::ReadbackCount;
        tex_ms = ts.ms;
        tex_n = ts.enhanced + ts.replaced;
        g_ft = FrameTimes();
        g_audio_samples = 0;
        g_audio_peak = 0;
        g_stat_ns = now;
        g_stat_frames = 0;
    }
    uint64_t t_pace = SDL_GetTicksNS();
    uint64_t waited = pace(m);
    vkp_frame_start();   // Reflex: the next frame's simulation starts
    g_frame_exit = SDL_GetTicksNS();
    g_ft.pace += g_frame_exit - t_pace;
    g_waited_ns += waited;
}

}  // namespace rt
