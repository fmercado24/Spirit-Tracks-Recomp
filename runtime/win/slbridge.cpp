// NVIDIA Streamline, loaded at run time (Windows): DLSS Frame Generation, Reflex and PC
// Latency markers for the Vulkan presentation (vkpresent.cpp).
//
// The .exe is built with MinGW, so nothing of Streamline is linked: sl.interposer.dll is
// loaded with LoadLibrary after checking NVIDIA's signature, its C entry points are looked
// up by name, and the SDK's inline helpers (slDLSSGSetOptions, slReflexSleep...) reach the
// plugins through slGetFeatureFunction, defined below as a call into the DLL. The SDK's
// structures are plain data, laid out the same by clang and MSVC on x64.
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>

#include "vulkan/vulkan.h"

#include "sl.h"
#include "sl_dlss_g.h"
#include "sl_pcl.h"
#include "sl_reflex.h"

#include <cstdio>
#include <cstring>

#include "slbridge.h"

#include "i18n.h"

namespace rt {
bool sl_verify_signature(const wchar_t *path);   // slverify.cpp
}

namespace {

HMODULE g_mod;
bool g_loaded, g_device, g_fg_ok, g_reflex_ok, g_fg_on;
bool g_fg_loaded = true;   // Streamline loads every feature asked for in slInit
uint32_t g_fg_min_size;     // smallest swap chain width or height DLSS-G works at
std::string g_why;
std::wstring g_dir;
const wchar_t *g_paths[1];

PFun_slInit *p_slInit;
PFun_slShutdown *p_slShutdown;
PFun_slIsFeatureSupported *p_slIsFeatureSupported;
PFun_slSetTagForFrame *p_slSetTagForFrame;
PFun_slSetConstants *p_slSetConstants;
PFun_slGetFeatureVersion *p_slGetFeatureVersion;
PFun_slGetFeatureFunction *p_slGetFeatureFunction;
PFun_slGetNewFrameToken *p_slGetNewFrameToken;
PFun_slFreeResources *p_slFreeResources;
PFun_slSetFeatureLoaded *p_slSetFeatureLoaded;
void *p_vkGetInstanceProcAddr;

sl::FrameToken *g_token;
uint32_t g_frame_index;
bool g_token_used = true;   // the token was presented: the next present needs a new one
const sl::ViewportHandle kViewport(0u);

bool g_verbose;   // ST_SL_VERBOSE: all of Streamline's messages, not only warnings and errors

// Warnings to expect from 2.14.16 with Vulkan, all harmless here: "Hook sl.common:Vulkan:
// CmdBindPipeline / CmdBindDescriptorSets / BeginCommandBuffer is NOT supported" (sl.common
// asks for hooks its plugin manager does not have; they only serve the command-list state
// tracking turned off below), "VK_EXT_debug_utils extension not enabled" and the note that
// slDLSSGGetState must be synchronized with the present thread (it is: same thread).

void log_message(sl::LogType type, const char *msg) {
    if (type == sl::LogType::eInfo && !g_verbose) return;
    const char *kind = type == sl::LogType::eError ? "error: " : type == sl::LogType::eWarn ? "warning: " : "";
    size_t n = strlen(msg);
    while (n && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) n--;
    fprintf(stderr, "[sl] %s%.*s\n", kind, (int)n, msg);
}

std::string reason(sl::Result r) {
    switch (r) {
    case sl::Result::eErrorOSOutOfDate:
        return rt::tr("Hace falta Windows 10 versión 2004 o posterior.");
    case sl::Result::eErrorOSDisabledHWS:
        return rt::tr("Activa la «Programación de GPU acelerada por hardware» (Configuración de Windows > Sistema > "
                      "Pantalla > Gráficos) y reinicia el PC.");
    case sl::Result::eErrorDriverOutOfDate:
        return rt::tr("El controlador de NVIDIA es demasiado antiguo: actualízalo.");
    case sl::Result::eErrorNoSupportedAdapterFound:
    case sl::Result::eErrorAdapterNotSupported:
        return rt::tr("Esta tarjeta gráfica no la admite (necesita una NVIDIA GeForce RTX 40 o 50).");
    case sl::Result::eErrorFeatureMissing:
    case sl::Result::eErrorFeatureFailedToLoad:
    case sl::Result::eErrorFeatureMissingDependency:
        return rt::tr("No se pudieron cargar los archivos de NVIDIA (sl.dlss_g.dll, nvngx_dlssg.dll).");
    default: return rt::trf("No está disponible (Streamline, código %d).", (int)r);
    }
}

template <class T>
bool get(T *&fn, const char *name) {
    fn = reinterpret_cast<T *>(reinterpret_cast<void *>(GetProcAddress(g_mod, name)));
    if (!fn) fprintf(stderr, "[sl] %s not found in sl.interposer.dll\n", name);
    return fn != nullptr;
}

std::string version_string(const sl::Version &v) {
    char buf[48];
    snprintf(buf, sizeof buf, "%u.%u.%u", v.major, v.minor, v.build);
    return buf;
}

// A token for markers, constants and tags: the frame's (slb_frame_start), or a new one for
// frames drawn outside the game loop (menus, loading).
sl::FrameToken *token() {
    if (!g_token || g_token_used) {
        uint32_t idx = ++g_frame_index;
        if (p_slGetNewFrameToken(g_token, &idx) != sl::Result::eOk) g_token = nullptr;
        g_token_used = false;
    }
    return g_token;
}

}  // namespace

// What the SDK's inline helpers call: forwarded to the DLL.
extern "C" sl::Result slGetFeatureFunction(sl::Feature feature, const char *functionName, void *&function) {
    if (!p_slGetFeatureFunction) return sl::Result::eErrorNotInitialized;
    return p_slGetFeatureFunction(feature, functionName, function);
}

namespace rt {

bool slb_load() {
    if (g_loaded) return true;
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    g_dir.assign(buf, n);
    g_dir.erase(g_dir.find_last_of(L"\\/") + 1);
    std::wstring path = g_dir + L"sl.interposer.dll";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        g_why = rt::tr("Faltan los archivos de NVIDIA junto al juego (sl.interposer.dll y los demás de LEEME.txt).");
        fprintf(stderr, "[sl] no sl.interposer.dll next to the .exe: no DLSS Frame Generation\n");
        return false;
    }
    // NVIDIA's binaries are signed twice (Windows' certificate and NVIDIA's own); the
    // interposer checks the plugins it loads the same way.
    if (!sl_verify_signature(path.c_str())) {
        g_why = rt::tr("sl.interposer.dll no lleva una firma válida de NVIDIA: no se carga.");
        fprintf(stderr, "[sl] sl.interposer.dll is not signed by NVIDIA: not loaded\n");
        return false;
    }
    g_mod = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_mod) {
        g_why = rt::tr("No se pudo cargar sl.interposer.dll.");
        fprintf(stderr, "[sl] LoadLibrary(sl.interposer.dll) failed: %lu\n", GetLastError());
        return false;
    }
    bool ok = get(p_slInit, "slInit") && get(p_slShutdown, "slShutdown") &&
              get(p_slIsFeatureSupported, "slIsFeatureSupported") && get(p_slSetTagForFrame, "slSetTagForFrame") &&
              get(p_slSetConstants, "slSetConstants") && get(p_slGetFeatureVersion, "slGetFeatureVersion") &&
              get(p_slGetFeatureFunction, "slGetFeatureFunction") && get(p_slGetNewFrameToken, "slGetNewFrameToken") &&
              get(p_slFreeResources, "slFreeResources") && get(p_slSetFeatureLoaded, "slSetFeatureLoaded");
    p_vkGetInstanceProcAddr = reinterpret_cast<void *>(GetProcAddress(g_mod, "vkGetInstanceProcAddr"));
    if (!ok || !p_vkGetInstanceProcAddr) {
        g_why = rt::tr("sl.interposer.dll no es la versión esperada.");
        FreeLibrary(g_mod);
        g_mod = nullptr;
        return false;
    }

    static const sl::Feature features[] = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    g_paths[0] = g_dir.c_str();
    sl::Preferences pref;
    pref.showConsole = false;
    g_verbose = getenv("ST_SL_VERBOSE") != nullptr;
    pref.logLevel = g_verbose ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    pref.pathsToPlugins = g_paths;
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = nullptr;   // messages go to spirit-tracks.log through the callback
    pref.logMessageCallback = log_message;
    // no over-the-air downloads: the DLLs next to the .exe are the ones used
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = 3;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "1.0";
    pref.projectId = "5b8f2d64-3c1e-4a7b-9e0d-7f6a1c2b8e93";
    pref.renderAPI = sl::RenderAPI::eVulkan;
    sl::Result r = p_slInit(pref, sl::kSDKVersion);
    if (r != sl::Result::eOk) {
        g_why = reason(r);
        fprintf(stderr, "[sl] slInit failed: %d\n", (int)r);
        FreeLibrary(g_mod);
        g_mod = nullptr;
        return false;
    }
    g_loaded = true;
    fprintf(stderr, "[sl] Streamline %d.%d.%d loaded\n", SL_VERSION_MAJOR, SL_VERSION_MINOR, SL_VERSION_PATCH);
    return true;
}

bool slb_loaded() { return g_loaded; }
void *slb_vk_loader() { return g_loaded ? p_vkGetInstanceProcAddr : nullptr; }
const std::string &slb_why() { return g_why; }
bool slb_fg_available() { return g_loaded && g_device && g_fg_ok; }
bool slb_reflex_available() { return g_loaded && g_device && g_reflex_ok; }

bool slb_check_adapter(void *phys) {
    if (!g_loaded) return false;
    sl::AdapterInfo info;
    info.vkPhysicalDevice = phys;
    sl::Result r = p_slIsFeatureSupported(sl::kFeatureDLSS_G, info);
    g_fg_ok = r == sl::Result::eOk;
    if (!g_fg_ok) {
        g_why = reason(r);
        fprintf(stderr, "[sl] DLSS Frame Generation not supported: %d\n", (int)r);
    }
    g_reflex_ok = p_slIsFeatureSupported(sl::kFeatureReflex, info) == sl::Result::eOk;
    return g_fg_ok;
}

void slb_device_ready() {
    if (!g_loaded) return;
    g_device = true;
    // after the device the set of working features can only shrink
    if (g_fg_ok) {
        sl::DLSSGState st;
        sl::Result r = slDLSSGGetState(kViewport, st, nullptr);
        if (r != sl::Result::eOk) {
            g_fg_ok = false;
            g_why = reason(r);
            fprintf(stderr, "[sl] DLSS-G is not working on this device: %d\n", (int)r);
        } else {
            g_fg_min_size = st.minWidthOrHeight;
            fprintf(stderr, "[sl] DLSS-G ready: up to %u generated frame(s) per frame, min size %u, vsync %s\n",
                    st.numFramesToGenerateMax, st.minWidthOrHeight,
                    st.bIsVsyncSupportAvailable == sl::Boolean::eTrue ? "yes" : "no");
        }
    }
    sl::ReflexState rs;
    if (slReflexGetState(rs) == sl::Result::eOk) g_reflex_ok = rs.lowLatencyAvailable;
    fprintf(stderr, "[sl] %s\n", slb_versions().c_str());
}

std::string slb_versions() {
    if (!g_loaded) return "";
    char buf[160];
    sl::FeatureVersion fg, rx;
    std::string s = "Streamline " + std::to_string(SL_VERSION_MAJOR) + "." + std::to_string(SL_VERSION_MINOR) + "." +
                    std::to_string(SL_VERSION_PATCH);
    if (p_slGetFeatureVersion(sl::kFeatureDLSS_G, fg) == sl::Result::eOk && fg.versionNGX) {
        snprintf(buf, sizeof buf, ", DLSS Frame Generation %s", version_string(fg.versionNGX).c_str());
        s += buf;
    }
    if (p_slGetFeatureVersion(sl::kFeatureReflex, rx) == sl::Result::eOk && rx.versionSL) s += ", Reflex";
    return s;
}

void slb_shutdown() {
    if (!g_loaded) return;
    if (g_fg_on) slb_set_fg(false);
    p_slShutdown();
    g_loaded = false;
    g_device = false;
}

void slb_frame_start() {
    if (!g_loaded || !g_device) return;
    g_token_used = true;   // a new frame: new token
    sl::FrameToken *t = token();
    if (!t) return;
    slReflexSleep(*t);
    slPCLSetMarker(sl::PCLMarker::eSimulationStart, *t);
}

void slb_marker(SlbMarker m) {
    if (!g_loaded || !g_device) return;
    sl::FrameToken *t = token();
    if (!t) return;
    static const sl::PCLMarker kMarkers[] = {
        sl::PCLMarker::eSimulationStart,   sl::PCLMarker::eSimulationEnd, sl::PCLMarker::eRenderSubmitStart,
        sl::PCLMarker::eRenderSubmitEnd,   sl::PCLMarker::ePresentStart,  sl::PCLMarker::ePresentEnd,
    };
    slPCLSetMarker(kMarkers[m], *t);
    if (m == kSlbPresentEnd) g_token_used = true;
}

void slb_set_reflex(int mode, uint32_t frame_limit_us) {
    if (!g_loaded || !g_device) return;
    sl::ReflexOptions o;
    o.mode = mode == 2 ? sl::ReflexMode::eLowLatencyWithBoost : mode == 1 ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
    o.frameLimitUs = frame_limit_us;
    sl::Result r = slReflexSetOptions(o);
    if (r != sl::Result::eOk) fprintf(stderr, "[sl] slReflexSetOptions: %d\n", (int)r);
}

namespace {
sl::Resource resource(const SlbImage &im) {
    sl::Resource r(sl::ResourceType::eTex2d, im.image, im.memory, im.view, im.layout);
    r.width = im.width;
    r.height = im.height;
    r.nativeFormat = im.format;
    r.mipLevels = 1;
    r.arrayLayers = 1;
    r.flags = 0;
    r.usage = im.usage;
    return r;
}

sl::float4x4 identity() {
    sl::float4x4 m;
    m.setRow(0, sl::float4(1, 0, 0, 0));
    m.setRow(1, sl::float4(0, 1, 0, 0));
    m.setRow(2, sl::float4(0, 0, 1, 0));
    m.setRow(3, sl::float4(0, 0, 0, 1));
    return m;
}
}  // namespace

void slb_frame_inputs(void *cmd, const SlbImage &depth, const SlbImage &motion, uint32_t backbuffer_w,
                      uint32_t backbuffer_h, bool reset) {
    if (!g_loaded || !g_device) return;
    sl::FrameToken *t = token();
    if (!t) return;
    // The DS has no camera to describe here: the motion vectors hold all of it, in
    // window pixels, and the matrices are the identity.
    sl::Constants c;
    c.cameraViewToClip = c.clipToCameraView = c.clipToLensClip = c.clipToPrevClip = c.prevClipToClip = identity();
    c.jitterOffset = sl::float2(0, 0);
    c.mvecScale = sl::float2(1.0f / (float)motion.width, 1.0f / (float)motion.height);
    c.cameraPinholeOffset = sl::float2(0, 0);
    c.cameraPos = sl::float3(0, 0, 0);
    c.cameraUp = sl::float3(0, 1, 0);
    c.cameraRight = sl::float3(1, 0, 0);
    c.cameraFwd = sl::float3(0, 0, 1);
    c.cameraNear = 0.1f;
    c.cameraFar = 1000.0f;
    c.cameraFOV = 1.0f;
    c.cameraAspectRatio = (float)motion.width / (float)motion.height;
    c.depthInverted = sl::Boolean::eFalse;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.motionVectorsJittered = sl::Boolean::eFalse;
    sl::Result r = p_slSetConstants(c, *t, kViewport);
    if (r != sl::Result::eOk) fprintf(stderr, "[sl] slSetConstants: %d\n", (int)r);

    sl::Resource rd = resource(depth), rm = resource(motion);
    sl::Extent ext;
    ext.left = ext.top = 0;
    ext.width = motion.width;
    ext.height = motion.height;
    // generated frames cover the whole back buffer: said so, or Streamline warns that it guessed
    sl::Extent whole;
    whole.left = whole.top = 0;
    whole.width = backbuffer_w;
    whole.height = backbuffer_h;
    // only valid now: the next frame draws into the same images, so Streamline copies them
    sl::ResourceTag tags[3] = {
        sl::ResourceTag(&rd, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &ext),
        sl::ResourceTag(&rm, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &ext),
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle{}, &whole),
    };
    r = p_slSetTagForFrame(*t, kViewport, tags, 3, cmd);
    if (r != sl::Result::eOk) fprintf(stderr, "[sl] slSetTagForFrame: %d\n", (int)r);
}

void slb_backbuffer(void *cmd, uint32_t w, uint32_t h) {
    if (!g_loaded || !g_device) return;
    sl::FrameToken *t = token();
    if (!t) return;
    sl::Extent whole;
    whole.left = whole.top = 0;
    whole.width = w;
    whole.height = h;
    sl::ResourceTag tag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle{}, &whole);
    sl::Result r = p_slSetTagForFrame(*t, kViewport, &tag, 1, cmd);
    if (r != sl::Result::eOk) fprintf(stderr, "[sl] slSetTagForFrame (back buffer): %d\n", (int)r);
}

bool slb_fg_loaded() { return slb_fg_available() && g_fg_loaded; }
uint32_t slb_fg_min_size() { return g_fg_min_size; }

bool slb_set_fg_loaded(bool loaded) {
    if (!slb_fg_available() || loaded == g_fg_loaded) return true;
    if (!loaded && g_fg_on) slb_set_fg(false);
    sl::Result r = p_slSetFeatureLoaded(sl::kFeatureDLSS_G, loaded);
    if (r != sl::Result::eOk) {
        fprintf(stderr, "[sl] slSetFeatureLoaded(DLSS-G, %s): %d\n", loaded ? "true" : "false", (int)r);
        return false;
    }
    g_fg_loaded = loaded;
    if (!loaded) g_fg_on = false;
    fprintf(stderr, "[sl] DLSS-G %s\n", loaded ? "loaded" : "unloaded");
    return true;
}

void slb_set_fg(bool on) {
    if (!slb_fg_loaded() || on == g_fg_on) return;
    sl::DLSSGOptions o;
    o.mode = on ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
    o.numFramesToGenerate = 1;
    // menus and pauses switch it off and on: keep its memory meanwhile
    o.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    sl::Result r = slDLSSGSetOptions(kViewport, o);
    if (r != sl::Result::eOk) {
        fprintf(stderr, "[sl] slDLSSGSetOptions(%s): %d\n", on ? "on" : "off", (int)r);
        return;
    }
    g_fg_on = on;
}

bool slb_fg_on() { return g_fg_on; }

uint32_t slb_frames_presented(uint32_t *status) {
    if (!g_fg_on) return 0;
    sl::DLSSGState st;
    if (slDLSSGGetState(kViewport, st, nullptr) != sl::Result::eOk) return 0;
    if (status) *status = (uint32_t)st.status;
    return st.numFramesActuallyPresented;
}

}  // namespace rt
