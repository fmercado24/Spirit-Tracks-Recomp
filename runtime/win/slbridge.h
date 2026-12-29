// NVIDIA Streamline for vkpresent.cpp (Windows): DLSS Frame Generation, Reflex and the
// PC Latency markers. Streamline's headers stay in slbridge.cpp; this is plain C++.
#pragma once

#include <cstdint>
#include <string>

namespace rt {

// Loads sl.interposer.dll from the .exe's folder (after checking NVIDIA's signature) and
// calls slInit for Vulkan. Must run before any Vulkan call. false: not available (why()).
bool slb_load();
bool slb_loaded();
// Streamline's vkGetInstanceProcAddr: Vulkan through it lets Streamline add the queues
// and extensions frame generation needs, and hook the swap chain.
void *slb_vk_loader();
// With the instance made: can this physical device run DLSS Frame Generation?
bool slb_check_adapter(void *vk_physical_device);
// After the device was made through the loader above: feature functions, versions, Reflex.
void slb_device_ready();
const std::string &slb_why();        // why frame generation is not available (Spanish)
bool slb_fg_available();
bool slb_reflex_available();
std::string slb_versions();
void slb_shutdown();

// Per frame
enum SlbMarker { kSlbSimStart, kSlbSimEnd, kSlbRenderStart, kSlbRenderEnd, kSlbPresentStart, kSlbPresentEnd };
void slb_frame_start();              // new frame token, Reflex sleep, simulation start marker
void slb_marker(SlbMarker m);
void slb_set_reflex(int mode, uint32_t frame_limit_us);   // 0 off, 1 on, 2 boost

struct SlbImage {
    void *image, *memory, *view;   // VkImage, VkDeviceMemory, VkImageView
    uint32_t layout, format, usage, width, height;
};
// Common constants (no camera: the motion vectors carry all the motion) and the depth and
// motion tags of this frame, copied by Streamline in cmd (a VkCommandBuffer), plus the size
// of the back buffer they are presented into (frames are generated for all of it).
void slb_frame_inputs(void *cmd, const SlbImage &depth, const SlbImage &motion, uint32_t backbuffer_w,
                      uint32_t backbuffer_h, bool reset);
// Only the back buffer's size, for frames DLSS-G presents without generating (paused).
void slb_backbuffer(void *cmd, uint32_t w, uint32_t h);
// DLSS-G hooked into the next swap chain made, or not (slSetFeatureLoaded): unloaded it
// costs nothing, loaded it presents through its own queue even while off. Only with the
// device idle and no swap chain.
bool slb_set_fg_loaded(bool loaded);
bool slb_fg_loaded();
uint32_t slb_fg_min_size();          // the swap chain's smaller side must reach this
// Frame generation on or off for the next present (only calls Streamline on changes).
void slb_set_fg(bool on);
bool slb_fg_on();
// After a present: frames shown since the last call, 0 if unknown; status (DLSSGStatus bits)
uint32_t slb_frames_presented(uint32_t *status);

}  // namespace rt
