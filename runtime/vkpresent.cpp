// Presentation through Vulkan, for NVIDIA DLSS Frame Generation (see vkpresent.h).
//
// Each frame: OpenGL draws the window's image into a texture whose memory Vulkan owns
// (and, with frame generation, depth and motion into two more), signals a semaphore
// shared with Vulkan, and Vulkan copies the image into the swap chain and presents it.
// The next frame OpenGL waits on a second semaphore before drawing into the images again.
// All of it on the GPU: the CPU never waits for the other API.
#include "vkpresent.h"

#ifndef _WIN32

namespace rt {
bool vkp_preinit() { return false; }
bool vkp_init(SDL_Window *, std::string &error) {
    error = "Vulkan presentation is only built for Windows";
    return false;
}
bool vkp_active() { return false; }
void vkp_shutdown() {}
unsigned vkp_framebuffer(int, int) { return 0; }
unsigned vkp_aux_framebuffer() { return 0; }
void vkp_enable_frame_gen(bool) {}
void vkp_present(bool, bool) {}
void vkp_frame_start() {}
void vkp_reset_history() {}
VkpStatus vkp_status() { return VkpStatus(); }
bool vkp_frame_gen_available() { return false; }
float vkp_frame_gen_multiplier() { return 0; }
void vkp_set_reflex(int) {}
}  // namespace rt

#else

#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>

#include "vulkan/vulkan.h"
#include "i18n.h"
#include "video.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "OpenGLSupport.h"
#include "win/slbridge.h"

// GL_EXT_memory_object(_win32) and GL_EXT_semaphore(_win32): not in melonDS's glad
#define GL_TEXTURE_TILING_EXT 0x9580
#define GL_DEDICATED_MEMORY_OBJECT_EXT 0x9581
#define GL_OPTIMAL_TILING_EXT 0x9584
#define GL_HANDLE_TYPE_OPAQUE_WIN32_EXT 0x9587
#define GL_HANDLE_TYPE_OPAQUE_WIN32_KMT_EXT 0x9588
#define GL_LAYOUT_SHADER_READ_ONLY_EXT 0x9591
#define GL_LAYOUT_TRANSFER_SRC_EXT 0x9592
#define GL_DEVICE_LUID_EXT 0x9599

namespace rt {
namespace {

typedef void(APIENTRYP PFN_GetUnsignedBytev)(GLenum pname, GLubyte *data);
typedef void(APIENTRYP PFN_CreateMemoryObjects)(GLsizei n, GLuint *objects);
typedef void(APIENTRYP PFN_DeleteMemoryObjects)(GLsizei n, const GLuint *objects);
typedef void(APIENTRYP PFN_MemoryObjectParameteriv)(GLuint object, GLenum pname, const GLint *params);
typedef void(APIENTRYP PFN_TexStorageMem2D)(GLenum target, GLsizei levels, GLenum format, GLsizei w, GLsizei h,
                                            GLuint memory, GLuint64 offset);
typedef void(APIENTRYP PFN_ImportMemoryWin32Handle)(GLuint memory, GLuint64 size, GLenum type, void *handle);
typedef void(APIENTRYP PFN_GenSemaphores)(GLsizei n, GLuint *semaphores);
typedef void(APIENTRYP PFN_DeleteSemaphores)(GLsizei n, const GLuint *semaphores);
typedef void(APIENTRYP PFN_SemaphoreOp)(GLuint semaphore, GLuint nbuf, const GLuint *buffers, GLuint ntex,
                                        const GLuint *textures, const GLenum *layouts);
typedef void(APIENTRYP PFN_ImportSemaphoreWin32Handle)(GLuint semaphore, GLenum type, void *handle);

struct {
    PFN_GetUnsignedBytev GetUnsignedBytev;
    PFN_CreateMemoryObjects CreateMemoryObjects;
    PFN_DeleteMemoryObjects DeleteMemoryObjects;
    PFN_MemoryObjectParameteriv MemoryObjectParameteriv;
    PFN_TexStorageMem2D TexStorageMem2D;
    PFN_ImportMemoryWin32Handle ImportMemoryWin32Handle;
    PFN_GenSemaphores GenSemaphores;
    PFN_DeleteSemaphores DeleteSemaphores;
    PFN_SemaphoreOp WaitSemaphore, SignalSemaphore;
    PFN_ImportSemaphoreWin32Handle ImportSemaphoreWin32Handle;
} gl;

// ---- Vulkan entry points, through the loader (Streamline's or vulkan-1.dll)
#define VK_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceVersion)
#define VK_INSTANCE(X)                                                                                   \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2)                 \
    X(vkGetPhysicalDeviceImageFormatProperties2)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) \
    X(vkGetDeviceProcAddr) X(vkCreateWin32SurfaceKHR) X(vkDestroySurfaceKHR)                             \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                 \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define VK_DEVICE(X)                                                                                     \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateSwapchainKHR)                   \
    X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)    \
    X(vkQueueSubmit) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers)          \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkCmdPipelineBarrier)        \
    X(vkCmdBlitImage) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences)             \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateImage) X(vkDestroyImage)                        \
    X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory)             \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkGetMemoryWin32HandleKHR)                              \
    X(vkGetSemaphoreWin32HandleKHR) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)  \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCmdCopyImageToBuffer)

#define VK_DECLARE(name) PFN_##name name;
struct {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
    VK_GLOBAL(VK_DECLARE)
    VK_INSTANCE(VK_DECLARE)
    VK_DEVICE(VK_DECLARE)
} vk;

// A texture both APIs see: Vulkan allocates it, OpenGL imports the memory.
struct Shared {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;   // the one it changes hands in
    GLenum gl_layout = 0;                               // the same, for OpenGL
    GLuint gl_memory = 0, gl_texture = 0;
};

constexpr int kFrames = 2;   // frames in flight on the Vulkan side
struct Frame {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
};

HMODULE g_vulkan_dll;
bool g_preinit, g_active;
std::string g_error;                // why Vulkan does not present (Spanish)
SDL_Window *g_win;
VkInstance g_instance;
VkPhysicalDevice g_phys;
VkDevice g_dev;
uint32_t g_family;
VkQueue g_queue;
VkSurfaceKHR g_surface;
VkCommandPool g_pool;
Frame g_frames[kFrames];
int g_frame_slot;

VkSwapchainKHR g_swap;
VkExtent2D g_swap_extent;
VkFormat g_swap_format;
VkPresentModeKHR g_swap_mode = VK_PRESENT_MODE_FIFO_KHR;
std::vector<VkImage> g_swap_images;
std::vector<VkSemaphore> g_rendered;   // per swap chain image: the copy into it is done
std::vector<VkPresentModeKHR> g_modes;
bool g_swap_dirty = true;

// Debug (ST_VK_SHOT=file.png, ST_VK_SHOT_AT=n, default 300): the swap chain image of the n-th
// present read back into a PNG, to see what reaches the screen.
struct {
    std::string path;
    uint32_t at = 300, presents = 0;
    bool readable = false;   // the swap chain was made for it
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
} g_shot;

Shared g_color, g_depth, g_motion;
int g_w, g_h;
GLuint g_fbo, g_aux_fbo;
bool g_aux;                         // depth and motion images exist
bool g_aux_wanted;                  // ...were wanted when the images were made (tried once)
VkSemaphore g_sem_gl_done, g_sem_vk_done;
GLuint g_gl_gl_done, g_gl_vk_done;
bool g_gl_must_wait;                // Vulkan will signal g_sem_vk_done and OpenGL has not waited yet

bool g_fg_want;                     // vkp_enable_frame_gen
bool g_prev_fg;                     // the last present generated frames
bool g_reset = true;                // no motion history for the next frame
bool g_sim_started;                 // vkp_frame_start ran since the last present

int g_reflex = 1;
uint64_t g_stat_t0;
uint32_t g_stat_presents, g_stat_shown;
float g_multiplier;
uint32_t g_fg_status;

const char *mode_name(VkPresentModeKHR m) {
    switch (m) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
    case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
    default: return "?";
    }
}

// Frame generation enabled and possible here: DLSS-G loaded, depth and motion images.
bool fg_target() { return g_fg_want && slb_fg_available(); }

bool has_gl_extension(const char *name) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strcmp(e, name) == 0) return true;
    }
    return false;
}

template <class T>
bool gl_get(T &fn, const char *name) {
    fn = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
    return fn != nullptr;
}

bool load_gl_interop(std::string &error) {
    for (const char *e : {"GL_EXT_memory_object", "GL_EXT_memory_object_win32", "GL_EXT_semaphore", "GL_EXT_semaphore_win32"})
        if (!has_gl_extension(e)) {
            error = trf("el controlador de OpenGL no tiene %s", e);
            return false;
        }
    bool ok = gl_get(gl.GetUnsignedBytev, "glGetUnsignedBytevEXT") &&
              gl_get(gl.CreateMemoryObjects, "glCreateMemoryObjectsEXT") &&
              gl_get(gl.DeleteMemoryObjects, "glDeleteMemoryObjectsEXT") &&
              gl_get(gl.MemoryObjectParameteriv, "glMemoryObjectParameterivEXT") &&
              gl_get(gl.TexStorageMem2D, "glTexStorageMem2DEXT") &&
              gl_get(gl.ImportMemoryWin32Handle, "glImportMemoryWin32HandleEXT") &&
              gl_get(gl.GenSemaphores, "glGenSemaphoresEXT") && gl_get(gl.DeleteSemaphores, "glDeleteSemaphoresEXT") &&
              gl_get(gl.WaitSemaphore, "glWaitSemaphoreEXT") && gl_get(gl.SignalSemaphore, "glSignalSemaphoreEXT") &&
              gl_get(gl.ImportSemaphoreWin32Handle, "glImportSemaphoreWin32HandleEXT");
    if (!ok) error = tr("faltan funciones de interoperabilidad OpenGL/Vulkan");
    return ok;
}

bool load_instance_functions() {
#define VK_LOAD_I(name)                                                                       \
    vk.name = reinterpret_cast<PFN_##name>(vk.vkGetInstanceProcAddr(g_instance, #name)); \
    if (!vk.name) {                                                                           \
        fprintf(stderr, "[vk] missing %s\n", #name);                                         \
        return false;                                                                         \
    }
    VK_INSTANCE(VK_LOAD_I)
#undef VK_LOAD_I
    return true;
}

bool load_device_functions() {
#define VK_LOAD_D(name)                                                                 \
    vk.name = reinterpret_cast<PFN_##name>(vk.vkGetDeviceProcAddr(g_dev, #name)); \
    if (!vk.name) {                                                                     \
        fprintf(stderr, "[vk] missing %s\n", #name);                                   \
        return false;                                                                   \
    }
    VK_DEVICE(VK_LOAD_D)
#undef VK_LOAD_D
    return true;
}

int memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vk.vkGetPhysicalDeviceMemoryProperties(g_phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

// What failed, for the log: a Vulkan call's result or the pending OpenGL error.
bool vk_check(VkResult r, const char *what) {
    if (r == VK_SUCCESS) return true;
    fprintf(stderr, "[vk] %s: %d\n", what, (int)r);
    return false;
}

bool gl_check(const char *what) {
    GLenum e = glGetError(), first = e;
    while (e != GL_NO_ERROR) e = glGetError();
    if (first == GL_NO_ERROR) return true;
    fprintf(stderr, "[vk] OpenGL error 0x%x after %s\n", first, what);
    return false;
}

void destroy_shared(Shared &s) {
    if (s.gl_texture) glDeleteTextures(1, &s.gl_texture);
    if (s.gl_memory) gl.DeleteMemoryObjects(1, &s.gl_memory);
    if (s.view) vk.vkDestroyImageView(g_dev, s.view, nullptr);
    if (s.image) vk.vkDestroyImage(g_dev, s.image, nullptr);
    if (s.memory) vk.vkFreeMemory(g_dev, s.memory, nullptr);
    s = Shared();
}

// How the memory goes from Vulkan to OpenGL. NVIDIA's OpenGL (621.47, RTX 4070 laptop)
// imports the legacy global (KMT) handles but fails NT ones with GL_OUT_OF_MEMORY, though
// both are offered; the other kind is tried when one fails.
VkExternalMemoryHandleTypeFlagBits g_mem_handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;

bool make_shared(Shared &s, VkFormat format, GLenum gl_format, VkImageLayout layout, GLenum gl_layout, int w, int h) {
    s.format = format;
    s.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
              VK_IMAGE_USAGE_SAMPLED_BIT;
    s.layout = layout;
    s.gl_layout = gl_layout;
    const VkExternalMemoryHandleTypeFlagBits htype = g_mem_handle;
    {   // can this kind of image be shared that way at all?
        VkPhysicalDeviceExternalImageFormatInfo xi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        xi.handleType = htype;
        VkPhysicalDeviceImageFormatInfo2 fi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        fi.pNext = &xi;
        fi.format = format;
        fi.type = VK_IMAGE_TYPE_2D;
        fi.tiling = VK_IMAGE_TILING_OPTIMAL;
        fi.usage = s.usage;
        VkExternalImageFormatProperties xp{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 fp{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        fp.pNext = &xp;
        if (vk.vkGetPhysicalDeviceImageFormatProperties2(g_phys, &fi, &fp) != VK_SUCCESS ||
            !(xp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) {
            fprintf(stderr, "[vk] format %d cannot be exported as %s handles\n", (int)format,
                    htype == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT ? "KMT" : "NT");
            return false;
        }
    }
    VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.handleTypes = htype;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.pNext = &ext;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {(uint32_t)w, (uint32_t)h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = s.usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!vk_check(vk.vkCreateImage(g_dev, &ci, nullptr, &s.image), "vkCreateImage")) return false;
    VkMemoryRequirements req;
    vk.vkGetImageMemoryRequirements(g_dev, s.image, &req);
    int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) {
        fprintf(stderr, "[vk] no device-local memory type for a shared image\n");
        return false;
    }
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.image = s.image;
    VkExportMemoryAllocateInfo exp{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    exp.pNext = &dedicated;
    exp.handleTypes = htype;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.pNext = &exp;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)type;
    if (!vk_check(vk.vkAllocateMemory(g_dev, &ai, nullptr, &s.memory), "vkAllocateMemory (exportable)")) return false;
    if (!vk_check(vk.vkBindImageMemory(g_dev, s.image, s.memory, 0), "vkBindImageMemory")) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = s.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (!vk_check(vk.vkCreateImageView(g_dev, &vi, nullptr, &s.view), "vkCreateImageView")) return false;

    VkMemoryGetWin32HandleInfoKHR hi{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    hi.memory = s.memory;
    hi.handleType = htype;
    HANDLE handle = nullptr;
    if (!vk_check(vk.vkGetMemoryWin32HandleKHR(g_dev, &hi, &handle), "vkGetMemoryWin32HandleKHR")) return false;
    const bool kmt = htype == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
    // An NT handle stays ours after the import (OpenGL takes its own reference): closed on every
    // way out. A KMT handle is no reference at all and is never closed.
    struct CloseHandleLater {
        HANDLE h;
        ~CloseHandleLater() { if (h) CloseHandle(h); }
    } owned{kmt ? nullptr : handle};
    gl_check("earlier OpenGL calls");   // not ours: only so the checks below see their own errors
    gl.CreateMemoryObjects(1, &s.gl_memory);
    if (!gl_check("glCreateMemoryObjectsEXT")) return false;
    GLint dedicated_gl = GL_TRUE;
    gl.MemoryObjectParameteriv(s.gl_memory, GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated_gl);
    if (!gl_check("glMemoryObjectParameterivEXT")) return false;
    gl.ImportMemoryWin32Handle(s.gl_memory, req.size, kmt ? GL_HANDLE_TYPE_OPAQUE_WIN32_KMT_EXT : GL_HANDLE_TYPE_OPAQUE_WIN32_EXT,
                               handle);
    if (!gl_check("glImportMemoryWin32HandleEXT")) return false;
    glGenTextures(1, &s.gl_texture);
    glBindTexture(GL_TEXTURE_2D, s.gl_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_TILING_EXT, GL_OPTIMAL_TILING_EXT);
    if (!gl_check("GL_TEXTURE_TILING_EXT")) return false;
    gl.TexStorageMem2D(GL_TEXTURE_2D, 1, gl_format, w, h, s.gl_memory, 0);
    if (!gl_check("glTexStorageMem2DEXT")) return false;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    return gl_check("the shared texture's parameters");
}

bool make_semaphore(VkSemaphore &vs, GLuint &gs) {
    VkExportSemaphoreCreateInfo es{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    es.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    ci.pNext = &es;
    if (vk.vkCreateSemaphore(g_dev, &ci, nullptr, &vs) != VK_SUCCESS) return false;
    VkSemaphoreGetWin32HandleInfoKHR hi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
    hi.semaphore = vs;
    hi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    HANDLE handle = nullptr;
    if (!vk_check(vk.vkGetSemaphoreWin32HandleKHR(g_dev, &hi, &handle), "vkGetSemaphoreWin32HandleKHR")) return false;
    gl_check("earlier OpenGL calls");
    gl.GenSemaphores(1, &gs);
    gl.ImportSemaphoreWin32Handle(gs, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT, handle);
    CloseHandle(handle);
    return gl_check("glImportSemaphoreWin32HandleEXT");
}

// The textures OpenGL hands over each frame, and the layouts they change hands in.
int shared_list(GLuint *tex, GLenum *layouts) {
    int n = 0;
    for (Shared *s : {&g_color, &g_depth, &g_motion}) {
        if (!s->gl_texture) continue;
        tex[n] = s->gl_texture;
        layouts[n++] = s->gl_layout;
    }
    return n;
}

void gl_wait_for_vulkan() {
    if (!g_gl_must_wait) return;
    GLuint tex[3];
    GLenum layouts[3];
    int n = shared_list(tex, layouts);
    gl.WaitSemaphore(g_gl_vk_done, 0, nullptr, (GLuint)n, tex, layouts);
    g_gl_must_wait = false;
}

bool make_framebuffers(int w, int h) {
    for (int attempt = 0;; attempt++) {
        if (make_shared(g_color, VK_FORMAT_R8G8B8A8_UNORM, GL_RGBA8, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        GL_LAYOUT_TRANSFER_SRC_EXT, w, h))
            break;
        destroy_shared(g_color);
        if (attempt == 1) return false;
        g_mem_handle = g_mem_handle == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT
                           ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT
                           : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
        fprintf(stderr, "[vk] trying %s handles to share the images\n",
                g_mem_handle == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT ? "KMT" : "NT");
    }
    g_aux_wanted = fg_target();
    if (g_aux_wanted) {
        g_aux = make_shared(g_depth, VK_FORMAT_R32_SFLOAT, GL_R32F, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            GL_LAYOUT_SHADER_READ_ONLY_EXT, w, h) &&
                make_shared(g_motion, VK_FORMAT_R16G16_SFLOAT, GL_RG16F, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            GL_LAYOUT_SHADER_READ_ONLY_EXT, w, h);
        if (!g_aux) {
            fprintf(stderr, "[vk] could not make the depth / motion images: no frame generation\n");
            destroy_shared(g_depth);
            destroy_shared(g_motion);
        }
    }
    glGenFramebuffers(1, &g_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_color.gl_texture, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    bool ok = status == GL_FRAMEBUFFER_COMPLETE;
    if (!ok) fprintf(stderr, "[vk] the shared colour framebuffer is incomplete: 0x%x\n", status);
    if (g_aux) {
        glGenFramebuffers(1, &g_aux_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, g_aux_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_depth.gl_texture, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, g_motion.gl_texture, 0);
        const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        glDrawBuffers(2, bufs);
        status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            fprintf(stderr, "[vk] the depth / motion framebuffer is incomplete: 0x%x\n", status);
            ok = false;
        }
        // nothing drawn yet: everything far away and still
        const GLfloat far_away[4] = {1, 0, 0, 0}, still[4] = {0, 0, 0, 0};
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearBufferfv(GL_COLOR, 0, far_away);
        glClearBufferfv(GL_COLOR, 1, still);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_w = w;
    g_h = h;
    return ok;
}

void destroy_framebuffers() {
    if (g_fbo) glDeleteFramebuffers(1, &g_fbo);
    if (g_aux_fbo) glDeleteFramebuffers(1, &g_aux_fbo);
    g_fbo = g_aux_fbo = 0;
    destroy_shared(g_color);
    destroy_shared(g_depth);
    destroy_shared(g_motion);
    g_aux = false;
    g_w = g_h = 0;
}

void destroy_swapchain() {
    if (g_swap) vk.vkDestroySwapchainKHR(g_dev, g_swap, nullptr);
    g_swap = VK_NULL_HANDLE;
    for (VkSemaphore s : g_rendered) vk.vkDestroySemaphore(g_dev, s, nullptr);
    g_rendered.clear();
    g_swap_images.clear();
}

// (Re)creates the swap chain for the window's size and the present mode wanted, with
// DLSS-G attached to it or not. Frame generation is off meanwhile, as Streamline asks.
bool create_swapchain(VkPresentModeKHR mode) {
    slb_set_fg(false);
    vk.vkDeviceWaitIdle(g_dev);
    g_swap_dirty = true;
    bool load = fg_target();
    if (slb_fg_available() && load != slb_fg_loaded()) {
        // DLSS-G attaches to swap chains when they are made: the old one goes first
        destroy_swapchain();
        if (!slb_set_fg_loaded(load)) g_fg_want = false;
    }
    VkSurfaceCapabilitiesKHR caps;
    if (vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys, g_surface, &caps) != VK_SUCCESS) return false;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) ext = {(uint32_t)g_w, (uint32_t)g_h};
    if (ext.width == 0 || ext.height == 0) return false;   // minimized: later
    uint32_t n = 0;
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surface, &n, formats.data());
    if (formats.empty()) return false;
    // the OpenGL image holds plain 8-bit sRGB-encoded colour, copied as it is
    VkSurfaceFormatKHR fmt = formats[0];
    for (const VkSurfaceFormatKHR &f : formats)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            fmt = f;
            break;
        }
    uint32_t count = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g_surface;
    ci.minImageCount = count;
    ci.imageFormat = fmt.format;
    ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!g_shot.path.empty() && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;   // debug: read back
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                          : caps.currentTransform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                            : (VkCompositeAlphaFlagBitsKHR)(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1));
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = g_swap;
    VkSwapchainKHR swap = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateSwapchainKHR(g_dev, &ci, nullptr, &swap);
    destroy_swapchain();
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[vk] vkCreateSwapchainKHR: %d\n", (int)r);
        return false;
    }
    g_swap = swap;
    g_swap_extent = ext;
    g_swap_format = fmt.format;
    g_shot.readable = (ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    g_swap_mode = mode;
    vk.vkGetSwapchainImagesKHR(g_dev, g_swap, &n, nullptr);
    g_swap_images.resize(n);
    vk.vkGetSwapchainImagesKHR(g_dev, g_swap, &n, g_swap_images.data());
    g_rendered.resize(n);
    for (VkSemaphore &s : g_rendered) {
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vk.vkCreateSemaphore(g_dev, &si, nullptr, &s);
    }
    g_swap_dirty = false;
    g_reset = true;
    fprintf(stderr, "[vk] swap chain %ux%u, %u images, format %d, %s%s\n", ext.width, ext.height, n, (int)fmt.format,
            mode_name(mode), slb_fg_loaded() ? ", DLSS-G attached" : "");
    return true;
}

bool mode_supported(VkPresentModeKHR m) {
    for (VkPresentModeKHR x : g_modes)
        if (x == m) return true;
    return false;
}

VkPresentModeKHR wanted_mode(bool vsync) {
    // Frame generation on Vulkan cannot wait for the display itself (that is Direct3D 12
    // only): with it, G-SYNC or the NVIDIA control panel's vsync keep the tearing away.
    if (vsync && !fg_target())
        return mode_supported(VK_PRESENT_MODE_FIFO_RELAXED_KHR) ? VK_PRESENT_MODE_FIFO_RELAXED_KHR : VK_PRESENT_MODE_FIFO_KHR;
    if (mode_supported(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (mode_supported(VK_PRESENT_MODE_MAILBOX_KHR)) return VK_PRESENT_MODE_MAILBOX_KHR;
    return VK_PRESENT_MODE_FIFO_KHR;
}

VkImageMemoryBarrier barrier(VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                             uint32_t src_family = VK_QUEUE_FAMILY_IGNORED, uint32_t dst_family = VK_QUEUE_FAMILY_IGNORED) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = src_family;
    b.dstQueueFamilyIndex = dst_family;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return b;
}

// The shared images change hands: from OpenGL (an external queue family) to Vulkan, or back.
void transfer_shared(VkCommandBuffer cmd, bool to_vulkan) {
    VkImageMemoryBarrier b[3];
    int n = 0;
    for (Shared *s : {&g_color, &g_depth, &g_motion}) {
        if (!s->image) continue;
        VkAccessFlags use = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        b[n++] = to_vulkan ? barrier(s->image, s->layout, s->layout, 0, use, VK_QUEUE_FAMILY_EXTERNAL, g_family)
                           : barrier(s->image, s->layout, s->layout, use, 0, g_family, VK_QUEUE_FAMILY_EXTERNAL);
    }
    if (!n) return;
    vk.vkCmdPipelineBarrier(cmd, to_vulkan ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                            to_vulkan ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                            nullptr, 0, nullptr, (uint32_t)n, b);
}

SlbImage slb_image(const Shared &s) {
    SlbImage im;
    im.image = (void *)s.image;
    im.memory = (void *)s.memory;
    im.view = (void *)s.view;
    im.layout = (uint32_t)s.layout;
    im.format = (uint32_t)s.format;
    im.usage = (uint32_t)s.usage;
    im.width = (uint32_t)g_w;
    im.height = (uint32_t)g_h;
    return im;
}

// vkp_init failed half way: what exists goes, Streamline first (its rule).
void abandon() {
    if (g_dev) vk.vkDeviceWaitIdle(g_dev);
    slb_shutdown();
    if (SDL_GL_GetCurrentContext()) {
        destroy_framebuffers();
        if (g_gl_gl_done) gl.DeleteSemaphores(1, &g_gl_gl_done);
        if (g_gl_vk_done) gl.DeleteSemaphores(1, &g_gl_vk_done);
    }
    g_gl_gl_done = g_gl_vk_done = 0;
    if (g_dev) {
        destroy_swapchain();
        if (g_sem_gl_done) vk.vkDestroySemaphore(g_dev, g_sem_gl_done, nullptr);
        if (g_sem_vk_done) vk.vkDestroySemaphore(g_dev, g_sem_vk_done, nullptr);
        for (Frame &f : g_frames) {
            if (f.fence) vk.vkDestroyFence(g_dev, f.fence, nullptr);
            if (f.acquired) vk.vkDestroySemaphore(g_dev, f.acquired, nullptr);
            f = Frame();
        }
        if (g_pool) vk.vkDestroyCommandPool(g_dev, g_pool, nullptr);
        vk.vkDestroyDevice(g_dev, nullptr);
    }
    g_sem_gl_done = g_sem_vk_done = VK_NULL_HANDLE;
    g_pool = VK_NULL_HANDLE;
    g_dev = VK_NULL_HANDLE;
    if (g_surface) vk.vkDestroySurfaceKHR(g_instance, g_surface, nullptr);
    if (g_instance) vk.vkDestroyInstance(g_instance, nullptr);
    g_surface = VK_NULL_HANDLE;
    g_instance = VK_NULL_HANDLE;
    g_phys = VK_NULL_HANDLE;
}

bool fail(std::string &error, const std::string &why) {
    g_error = why;
    error = why;
    fprintf(stderr, "[vk] no Vulkan presentation: %s\n", why.c_str());
    abandon();
    return false;
}

void shutdown_at_exit() { vkp_shutdown(); }

}  // namespace

bool vkp_preinit() {
    if (g_preinit) return vk.vkGetInstanceProcAddr != nullptr;
    g_preinit = true;
    if (const char *v = getenv("ST_VK_SHOT")) g_shot.path = v;
    if (const char *v = getenv("ST_VK_SHOT_AT")) g_shot.at = (uint32_t)atoi(v);
    if (!getenv("ST_NO_STREAMLINE") && slb_load()) {   // ST_NO_STREAMLINE: debug
        vk.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(slb_vk_loader());
    } else {
        g_vulkan_dll = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (g_vulkan_dll)
            vk.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                reinterpret_cast<void *>(GetProcAddress(g_vulkan_dll, "vkGetInstanceProcAddr")));
    }
    if (!vk.vkGetInstanceProcAddr) {
        g_error = tr("no hay Vulkan en este PC (falta vulkan-1.dll)");
        fprintf(stderr, "[vk] no Vulkan loader\n");
        return false;
    }
    return true;
}

bool vkp_init(SDL_Window *win, std::string &error) {
    if (!vkp_preinit()) {
        error = g_error;
        return false;
    }
    g_win = win;
    std::string why;
    if (!load_gl_interop(why)) return fail(error, why);

#define VK_LOAD_G(name) vk.name = reinterpret_cast<PFN_##name>(vk.vkGetInstanceProcAddr(nullptr, #name));
    VK_GLOBAL(VK_LOAD_G)
#undef VK_LOAD_G
    if (!vk.vkCreateInstance) return fail(error, tr("el cargador de Vulkan no responde"));
    uint32_t api = VK_API_VERSION_1_0;
    if (vk.vkEnumerateInstanceVersion) vk.vkEnumerateInstanceVersion(&api);
    if (api < VK_API_VERSION_1_2) return fail(error, tr("hace falta Vulkan 1.2 o superior"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Zelda: Spirit Tracks";
    app.applicationVersion = 1;
    app.pEngineName = "spirit-tracks-recomp";
    app.engineVersion = 1;
    app.apiVersion = api >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;
    const char *iexts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = iexts;
    VkResult r = vk.vkCreateInstance(&ici, nullptr, &g_instance);
    if (r != VK_SUCCESS) {
        g_instance = VK_NULL_HANDLE;
        return fail(error, trf("vkCreateInstance falló (%d)", (int)r));
    }
    if (!load_instance_functions()) return fail(error, tr("faltan funciones de Vulkan"));

    // the window's surface
    HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    VkWin32SurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = hwnd;
    if (!hwnd || vk.vkCreateWin32SurfaceKHR(g_instance, &sci, nullptr, &g_surface) != VK_SUCCESS) {
        g_surface = VK_NULL_HANDLE;
        return fail(error, tr("no se pudo crear la superficie de Vulkan"));
    }

    // the GPU OpenGL runs on: same LUID (shared memory only works within one device)
    GLubyte luid[8] = {};
    gl.GetUnsignedBytev(GL_DEVICE_LUID_EXT, luid);
    uint32_t n = 0;
    vk.vkEnumeratePhysicalDevices(g_instance, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vk.vkEnumeratePhysicalDevices(g_instance, &n, devs.data());
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &id;
        vk.vkGetPhysicalDeviceProperties2(d, &p2);
        bool match = id.deviceLUIDValid && memcmp(id.deviceLUID, luid, 8) == 0;
        fprintf(stderr, "[vk] %s, Vulkan %u.%u.%u%s\n", p2.properties.deviceName,
                VK_API_VERSION_MAJOR(p2.properties.apiVersion), VK_API_VERSION_MINOR(p2.properties.apiVersion),
                VK_API_VERSION_PATCH(p2.properties.apiVersion), match ? " (OpenGL's GPU)" : "");
        if (match && !g_phys) g_phys = d;
    }
    if (!g_phys) return fail(error, tr("OpenGL y Vulkan no están en la misma tarjeta gráfica"));

    // a queue that draws and presents
    vk.vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &n, nullptr);
    std::vector<VkQueueFamilyProperties> fams(n);
    vk.vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &n, fams.data());
    g_family = UINT32_MAX;
    for (uint32_t i = 0; i < n && g_family == UINT32_MAX; i++) {
        VkBool32 present = VK_FALSE;
        vk.vkGetPhysicalDeviceSurfaceSupportKHR(g_phys, i, g_surface, &present);
        if ((fams[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) g_family = i;
    }
    if (g_family == UINT32_MAX) return fail(error, tr("la tarjeta gráfica no puede presentar en esta ventana con Vulkan"));

    slb_check_adapter((void *)g_phys);

    const char *dexts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
                           VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 3;
    dci.ppEnabledExtensionNames = dexts;
    r = vk.vkCreateDevice(g_phys, &dci, nullptr, &g_dev);   // Streamline adds its queues and extensions
    if (r != VK_SUCCESS) {
        g_dev = VK_NULL_HANDLE;
        return fail(error, trf("vkCreateDevice falló (%d)", (int)r));
    }
    if (!load_device_functions()) {
        vk.vkDestroyDevice = nullptr;   // not loaded: leave the device to the process
        g_dev = VK_NULL_HANDLE;
        return fail(error, tr("faltan funciones del dispositivo Vulkan"));
    }
    vk.vkGetDeviceQueue(g_dev, g_family, 0, &g_queue);
    slb_device_ready();
    slb_set_reflex(g_reflex, 0);

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g_family;
    if (vk.vkCreateCommandPool(g_dev, &pci, nullptr, &g_pool) != VK_SUCCESS) {
        g_pool = VK_NULL_HANDLE;
        return fail(error, tr("vkCreateCommandPool falló"));
    }
    for (Frame &f : g_frames) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = g_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (vk.vkAllocateCommandBuffers(g_dev, &ai, &f.cmd) != VK_SUCCESS ||
            vk.vkCreateFence(g_dev, &fi, nullptr, &f.fence) != VK_SUCCESS ||
            vk.vkCreateSemaphore(g_dev, &si, nullptr, &f.acquired) != VK_SUCCESS)
            return fail(error, tr("no se pudieron crear los objetos de Vulkan"));
    }
    if (!make_semaphore(g_sem_gl_done, g_gl_gl_done) || !make_semaphore(g_sem_vk_done, g_gl_vk_done))
        return fail(error, tr("no se pudieron compartir semáforos entre OpenGL y Vulkan"));
    vk.vkGetPhysicalDeviceSurfacePresentModesKHR(g_phys, g_surface, &n, nullptr);
    g_modes.resize(n);
    vk.vkGetPhysicalDeviceSurfacePresentModesKHR(g_phys, g_surface, &n, g_modes.data());

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(win, &w, &h);
    if (!make_framebuffers(std::max(w, 1), std::max(h, 1)))
        return fail(error, tr("no se pudieron compartir imágenes entre OpenGL y Vulkan"));
    g_active = true;
    g_error.clear();
    atexit(shutdown_at_exit);
    fprintf(stderr, "[vk] presenting through Vulkan%s\n", slb_fg_available() ? ", DLSS Frame Generation available" : "");
    return true;
}

bool vkp_active() { return g_active; }

// At exit only. Streamline goes before the device, as it asks; the Vulkan objects go
// with the process (destroying the swap chain after slShutdown is not worth the risk).
void vkp_shutdown() {
    if (!g_active) return;
    g_active = false;
    slb_set_fg(false);
    vk.vkDeviceWaitIdle(g_dev);
    slb_shutdown();
}

unsigned vkp_framebuffer(int w, int h) {
    if (!g_active) return 0;
    w = std::max(w, 1);
    h = std::max(h, 1);
    if (w != g_w || h != g_h || fg_target() != g_aux_wanted) {
        // new size, or frame generation switched: both APIs idle, then new images
        gl_wait_for_vulkan();
        glFinish();
        slb_set_fg(false);
        vk.vkDeviceWaitIdle(g_dev);
        destroy_framebuffers();
        if (!make_framebuffers(w, h)) fprintf(stderr, "[vk] could not make the shared images at %dx%d\n", w, h);
        g_reset = true;
    }
    gl_wait_for_vulkan();
    return g_fbo;
}

unsigned vkp_aux_framebuffer() {
    if (!g_active || !g_aux) return 0;
    gl_wait_for_vulkan();
    return g_aux_fbo;
}

void vkp_enable_frame_gen(bool on) { g_fg_want = on; }

void vkp_reset_history() { g_reset = true; }

void vkp_frame_start() {
    if (!g_active) return;
    slb_frame_start();
    g_sim_started = true;
}

namespace {

// debug: a buffer the swap chain image is copied into
bool shot_buffer() {
    if (g_shot.buffer) return true;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = (VkDeviceSize)g_swap_extent.width * g_swap_extent.height * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!vk_check(vk.vkCreateBuffer(g_dev, &bi, nullptr, &g_shot.buffer), "vkCreateBuffer")) return false;
    VkMemoryRequirements req;
    vk.vkGetBufferMemoryRequirements(g_dev, g_shot.buffer, &req);
    int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)type;
    if (type < 0 || !vk_check(vk.vkAllocateMemory(g_dev, &ai, nullptr, &g_shot.memory), "vkAllocateMemory (shot)") ||
        !vk_check(vk.vkBindBufferMemory(g_dev, g_shot.buffer, g_shot.memory, 0), "vkBindBufferMemory")) {
        vk.vkDestroyBuffer(g_dev, g_shot.buffer, nullptr);
        g_shot.buffer = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

void save_shot() {
    void *p = nullptr;
    if (!vk_check(vk.vkMapMemory(g_dev, g_shot.memory, 0, VK_WHOLE_SIZE, 0, &p), "vkMapMemory")) return;
    const uint32_t w = g_swap_extent.width, h = g_swap_extent.height;
    std::vector<uint8_t> rgba((size_t)w * h * 4);
    memcpy(rgba.data(), p, rgba.size());
    vk.vkUnmapMemory(g_dev, g_shot.memory);
    const bool bgra = g_swap_format == VK_FORMAT_B8G8R8A8_UNORM || g_swap_format == VK_FORMAT_B8G8R8A8_SRGB;
    for (size_t i = 0; i < rgba.size(); i += 4) {
        if (bgra) std::swap(rgba[i], rgba[i + 2]);
        rgba[i + 3] = 255;
    }
    bool ok = image_write_png(g_shot.path, (int)w, (int)h, rgba.data());
    fprintf(stderr, "[vk] swap chain image of present %u %s %s\n", g_shot.at, ok ? "saved to" : "NOT saved to",
            g_shot.path.c_str());
}

}  // namespace

void vkp_present(bool vsync, bool frame_gen) {
    if (!g_active) return;
    if (g_sim_started) slb_marker(kSlbSimEnd);
    g_sim_started = false;
    slb_marker(kSlbRenderStart);

    // OpenGL hands the images over (after its wait, even if this frame drew nothing: the
    // two semaphores must alternate)
    gl_wait_for_vulkan();
    GLuint tex[3];
    GLenum layouts[3];
    int nt = shared_list(tex, layouts);
    gl.SignalSemaphore(g_gl_gl_done, 0, nullptr, (GLuint)nt, tex, layouts);
    glFlush();

    VkPresentModeKHR mode = wanted_mode(vsync);
    int ww = 0, wh = 0;
    SDL_GetWindowSizeInPixels(g_win, &ww, &wh);
    if (mode != g_swap_mode || fg_target() != slb_fg_loaded() ||
        (g_swap && ((int)g_swap_extent.width != ww || (int)g_swap_extent.height != wh)))
        g_swap_dirty = true;
    if (g_swap_dirty && ww > 0 && wh > 0) create_swapchain(mode);

    Frame &f = g_frames[g_frame_slot];
    g_frame_slot = (g_frame_slot + 1) % kFrames;
    vk.vkWaitForFences(g_dev, 1, &f.fence, VK_TRUE, UINT64_MAX);
    vk.vkResetFences(g_dev, 1, &f.fence);

    uint32_t idx = 0;
    bool have = false;
    if (g_swap && !g_swap_dirty) {
        VkResult ar = vk.vkAcquireNextImageKHR(g_dev, g_swap, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &idx);
        have = ar == VK_SUCCESS || ar == VK_SUBOPTIMAL_KHR;
        if (ar == VK_SUBOPTIMAL_KHR || ar == VK_ERROR_OUT_OF_DATE_KHR) g_swap_dirty = true;
        else if (!have) fprintf(stderr, "[vk] vkAcquireNextImageKHR: %d\n", (int)ar);
    }
    bool same_size = (int)g_swap_extent.width == g_w && (int)g_swap_extent.height == g_h;
    const bool shot = have && g_shot.readable && ++g_shot.presents == g_shot.at && shot_buffer();
    bool fg = frame_gen && have && same_size && g_aux && slb_fg_loaded() &&
              (uint32_t)std::min(g_w, g_h) >= slb_fg_min_size();

    VkCommandBuffer cmd = f.cmd;
    vk.vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk.vkBeginCommandBuffer(cmd, &bi);
    transfer_shared(cmd, true);
    if (have) {
        VkImage dst = g_swap_images[idx];
        VkImageMemoryBarrier b = barrier(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                         VK_ACCESS_TRANSFER_WRITE_BIT);
        vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                nullptr, 1, &b);
        if (g_color.image) {
            // OpenGL's rows go bottom-up: flipped on the way. Same size except in the middle
            // of a resize, where it is stretched for a frame.
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[0] = {0, g_h, 0};
            blit.srcOffsets[1] = {g_w, 0, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {(int32_t)g_swap_extent.width, (int32_t)g_swap_extent.height, 1};
            vk.vkCmdBlitImage(cmd, g_color.image, g_color.layout, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                              same_size ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        }
        VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if (shot) {   // debug: what is about to be shown, read back
            b = barrier(dst, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_ACCESS_TRANSFER_READ_BIT);
            vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                    nullptr, 1, &b);
            layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {g_swap_extent.width, g_swap_extent.height, 1};
            vk.vkCmdCopyImageToBuffer(cmd, dst, layout, g_shot.buffer, 1, &copy);
        }
        b = barrier(dst, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, shot ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                                nullptr, 1, &b);
    }
    // depth and motion for DLSS-G: copied by Streamline here, as the images are reused
    if (fg)
        slb_frame_inputs((void *)cmd, slb_image(g_depth), slb_image(g_motion), g_swap_extent.width,
                         g_swap_extent.height, g_reset || !g_prev_fg);
    else if (have && slb_fg_loaded())
        slb_backbuffer((void *)cmd, g_swap_extent.width, g_swap_extent.height);
    transfer_shared(cmd, false);
    vk.vkEndCommandBuffer(cmd);

    VkSemaphore waits[2] = {g_sem_gl_done, f.acquired};
    VkPipelineStageFlags stages[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT};
    VkSemaphore signals[2] = {g_sem_vk_done, have ? g_rendered[idx] : VK_NULL_HANDLE};
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = have ? 2 : 1;
    si.pWaitSemaphores = waits;
    si.pWaitDstStageMask = stages;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = have ? 2 : 1;
    si.pSignalSemaphores = signals;
    VkResult r = vk.vkQueueSubmit(g_queue, 1, &si, f.fence);
    if (r != VK_SUCCESS) fprintf(stderr, "[vk] vkQueueSubmit: %d\n", (int)r);
    g_gl_must_wait = true;
    slb_marker(kSlbRenderEnd);
    if (shot && r == VK_SUCCESS) {
        vk.vkWaitForFences(g_dev, 1, &f.fence, VK_TRUE, UINT64_MAX);
        save_shot();
    }

    slb_set_fg(fg);   // for this present
    if (have) {
        slb_marker(kSlbPresentStart);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &g_rendered[idx];
        pi.swapchainCount = 1;
        pi.pSwapchains = &g_swap;
        pi.pImageIndices = &idx;
        VkResult pr = vk.vkQueuePresentKHR(g_queue, &pi);
        slb_marker(kSlbPresentEnd);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) g_swap_dirty = true;
        else if (pr != VK_SUCCESS) fprintf(stderr, "[vk] vkQueuePresentKHR: %d\n", (int)pr);
        g_reset = false;
    }
    g_prev_fg = fg;

    // frames actually shown per frame drawn, over a second
    uint64_t now = SDL_GetTicksNS();
    if (!g_stat_t0) g_stat_t0 = now;
    g_stat_presents++;
    uint32_t status = 0;
    g_stat_shown += fg ? slb_frames_presented(&status) : (have ? 1 : 0);
    if (fg && status != g_fg_status) {
        g_fg_status = status;
        fprintf(stderr, "[sl] DLSS-G status 0x%x%s\n", status, status ? "" : " (ok)");
    }
    if (now - g_stat_t0 >= 1000000000ull) {
        g_multiplier = g_stat_presents ? (float)g_stat_shown / (float)g_stat_presents : 0.0f;
        g_stat_t0 = now;
        g_stat_presents = g_stat_shown = 0;
    }
}

VkpStatus vkp_status() {
    VkpStatus s;
    s.active = g_active;
    s.streamline = slb_loaded();
    s.fg_available = g_active && slb_fg_available();
    s.fg_running = s.fg_available && slb_fg_on();
    s.fg_multiplier = g_multiplier;
    s.reflex = g_active && slb_reflex_available();
    s.reason = g_active ? slb_why() : g_error;
    s.versions = slb_versions();
    s.present_mode = g_active ? mode_name(g_swap_mode) : "";
    return s;
}

bool vkp_frame_gen_available() { return g_active && slb_fg_available(); }

float vkp_frame_gen_multiplier() { return g_active && slb_fg_on() ? g_multiplier : 0.0f; }

void vkp_set_reflex(int mode) {
    g_reflex = mode;
    if (g_active) slb_set_reflex(mode, 0);
}

}  // namespace rt

#endif  // _WIN32
