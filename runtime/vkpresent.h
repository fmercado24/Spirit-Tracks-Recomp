// Presentation through Vulkan, for NVIDIA DLSS Frame Generation (Windows).
//
// The game and the menu keep drawing with OpenGL, into images shared with Vulkan
// (GL_EXT_memory_object_win32 / GL_EXT_semaphore_win32); Vulkan copies the frame to its
// swap chain and presents it. DLSS Frame Generation only works on Vulkan and Direct3D 12
// swap chains, not OpenGL ones. It comes through NVIDIA Streamline (sl.*.dll and
// nvngx_dlssg.dll next to the .exe, loaded only when NVIDIA's signature checks out),
// together with Reflex. Without those files Vulkan still presents, and if Vulkan cannot
// start, OpenGL presents as before. Elsewhere than Windows these functions do nothing.
#pragma once

#include <SDL3/SDL.h>

#include <string>

namespace rt {

// 1. Before any window: loads Streamline (slInit must come before any Vulkan call) and
//    finds a Vulkan loader. false: no Vulkan presentation on this PC.
bool vkp_preinit();
// 2. With the OpenGL context current (made on a hidden window): a Vulkan device on the
//    same GPU and a swap chain on win. false (with error): present with OpenGL instead.
bool vkp_init(SDL_Window *win, std::string &error);
bool vkp_active();
void vkp_shutdown();

// The OpenGL framebuffer to draw the window's image into, (w, h) pixels. The first call
// of a frame makes OpenGL wait (on the GPU) until Vulkan is done with the last image.
unsigned vkp_framebuffer(int w, int h);
// For frame generation, the same size: attachment 0 depth (R32F, 1 = far), attachment 1
// motion (RG16F, in pixels, from this frame to the previous one). Vulkan reads rows top
// down, the window's image is flipped on its way to the screen but these are not: draw
// them upside down (row 0 = the window's top). 0 when frame generation is not enabled.
// Cleared once (depth 1, no motion); whoever draws into them keeps them current.
unsigned vkp_aux_framebuffer();

// DLSS Frame Generation wanted (the user's option, and a screen fast enough for it).
// Changes recreate the swap chain at the next present: unloaded, DLSS-G costs nothing.
void vkp_enable_frame_gen(bool on);

// Show what was drawn. frame_gen: a normal frame of the game, where frame generation may
// run (the frontend leaves it off in menus, pauses, fast forward and on 60 Hz screens).
void vkp_present(bool vsync, bool frame_gen);
// Once per game frame, when its simulation starts: Reflex (latency, pacing) and markers.
void vkp_frame_start();
// The motion in the aux framebuffer does not continue the last frame's (scene change).
void vkp_reset_history();

struct VkpStatus {
    bool active = false;          // Vulkan presents
    bool streamline = false;      // NVIDIA Streamline loaded
    bool fg_available = false;    // DLSS Frame Generation can run here
    bool fg_running = false;      // and is generating frames now
    float fg_multiplier = 0;      // frames shown per game frame, last second
    bool reflex = false;          // Reflex low latency available
    std::string reason;           // why frame generation is not available (Spanish)
    std::string versions;         // "Streamline 2.14.16, DLSS-FG 310.9.16"
    std::string present_mode;     // the swap chain's: "FIFO", "IMMEDIATE"...
};
VkpStatus vkp_status();
// DLSS Frame Generation can run here (cheap, for every frame)
bool vkp_frame_gen_available();
// Frames shown per game frame over the last second while frame generation runs, else 0
float vkp_frame_gen_multiplier();
// Reflex: 0 off, 1 on, 2 on + boost
void vkp_set_reflex(int mode);

}  // namespace rt
