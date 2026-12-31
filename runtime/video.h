// Video output: an OpenGL context shared by melonDS's hardware renderers, the
// presentation of both screens (layouts, filters, supersampling) and the menu.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>
#include <vector>

namespace rt {

class Machine;

struct ScreenRect {
    float x, y, w, h;   // window pixels
    bool visible;
};

// Context (made on gl_win: win itself, or a hidden window when Vulkan presents, see
// vkpresent.h), loader, shaders. win is the window shown.
bool video_init(SDL_Window *win, SDL_Window *gl_win, std::string &error);
void video_shutdown();                   // destroys the context (to start over without Vulkan)
SDL_GLContext video_context();
bool video_supports(int renderer);       // RendererKind
std::string video_gpu_name();
std::string video_gl_version();

// (Re)create the 3D renderer and apply g_cfg's graphics settings. Call between frames.
void video_apply(Machine &m);
bool video_needs_shader_compile(Machine &m);
void video_shader_compile_step(Machine &m, int &current, int &count);
void video_shader_compile_done();
int video_active_renderer();
int video_active_scale();                // internal resolution factor in use
int video_wanted_scale();                // what g_cfg asks for now (auto follows the window)
int video_window_scale();                // what the window alone would ask for in automatic mode

// Once per emulated frame: follows which screen shows the 3D (automatic main screen).
void video_frame_done(Machine &m);
void video_toggle_swap();                // the "swap screens" hotkey
bool video_both_screens();               // hybrid layout drawn vertical now (the game uses both screens)

void video_draw_game(Machine &m, float brightness);   // clear + both screens
void video_clear(float r, float g, float b);           // the whole window, before any game frame
// Shows what was drawn. frame_gen: a normal game frame, where DLSS Frame Generation may
// add one in between (Vulkan presentation only).
void video_swap(bool frame_gen = false);
bool video_vulkan();                     // Vulkan presents (vkpresent.h)
// How vsync goes with OpenGL (with Vulkan the swap chain's present mode follows `on` alone):
// Adaptive where available: a late frame shows at once, with a tear, and nothing waits.
// Strict: no tears; a late frame waits for the next refresh.
// Compositor: nothing waits for the display, for a window that the desktop's compositor
// puts on the screen (on Windows it always does, without tears).
enum class Vsync { Adaptive, Strict, Compositor };
void video_set_vsync(bool on, Vsync how = Vsync::Adaptive);
const ScreenRect *video_screens();       // [0] top, [1] bottom, as last drawn

// The graphics card's own time for the game's frames (OpenGL timer queries around the
// 3D render, its composition with the 2D layers and the drawing to the window), read a
// few frames late: the total so far and how many frames it covers. 0 frames: no timers
// (software renderer, or OpenGL older than 3.3).
struct GpuTime { uint64_t ns; uint64_t frames; };
GpuTime video_gpu_time();
void video_gpu_frame_end();              // after each frame shown (video_swap calls it)

bool video_save_window_png(const std::string &path);              // what is on screen
bool video_read_window(std::vector<uint8_t> &rgba, int &w, int &h);   // the same, top row first
bool video_save_screens_ppm(Machine &m, const std::string &path);  // both screens, internal resolution

// texenhance.cpp: texture upscaling / replacement for the compute renderer
void texenhance_configure(int scale, bool packs, bool dump);
int texenhance_reload_packs();           // rescans texturas/, returns the number of textures found
struct TexStats { uint64_t enhanced, replaced, dumped; double ms; int pack_files; };
TexStats texenhance_stats();
void texenhance_finish();                // at exit: lets the texture dumps still queued be written

// image.cpp
bool image_write_png(const std::string &path, int w, int h, const uint8_t *rgba);
uint8_t *image_load(const std::string &path, int &w, int &h);    // RGBA8, free with image_free
void image_free(uint8_t *p);

}  // namespace rt
