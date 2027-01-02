#include "video.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "GPU.h"
#include "GPU3D_Compute.h"
#include "GPU3D_OpenGL.h"
#include "GPU3D_Soft.h"
#include "GPU3D_TexcacheOpenGL.h"
#include "GPU_OpenGL.h"
#include "OpenGLSupport.h"
#include "config.h"
#include "i18n.h"
#include "interp.h"
#include "machine.h"
#include "padtouch.h"
#include "vkpresent.h"

namespace rt {
namespace {

SDL_Window *g_win;           // the window shown
SDL_Window *g_gl_win;        // the one the OpenGL context belongs to (hidden when Vulkan presents)
SDL_GLContext g_gl;
bool g_vsync = true;
int g_gl_version;            // major * 10 + minor
std::string g_gpu, g_glver;

GLuint g_prog, g_vao, g_vbo, g_soft_tex, g_sampler;
GLint u_tex, u_texsize, u_clamp, u_mode, u_bright, u_swap;

int g_active = -1;           // RendererKind in use
int g_scale = 1;             // its internal resolution factor
bool g_set_hires, g_set_betterpoly, g_set_texfilter;

ScreenRect g_rects[2];        // where the screens go (compute_rects)
ScreenRect g_drawn[2];        // where they were drawn: g_rects, or on the way there
ScreenRect g_anim_from[2];    // the hybrid layout moves its screens to their new place
int g_layout_anim = 1 << 20;  // frames since it started
constexpr int kLayoutAnimFrames = 12;
int g_main = 1;              // screen shown big (hybrid) / alone (single): 0 top, 1 bottom
int g_main_votes;
bool g_both;                 // hybrid: the game shows something on both screens, drawn vertical
int g_both_votes;

// The hybrid layout changes (minimap <-> vertical, or the other screen becomes the big
// one): the screens slide to their new places instead of jumping there.
void start_layout_anim() {
    if (g_cfg.layout != kLayoutHybrid || !g_drawn[0].visible || !g_drawn[1].visible) return;
    g_anim_from[0] = g_drawn[0];
    g_anim_from[1] = g_drawn[1];
    g_layout_anim = 0;
}

// Both screens are stored stacked in one texture, as melonDS's compositor outputs
// them: screen 0 (top) in rows [0, 192*s), a 2*s gap, screen 1 in [194*s, 386*s).
const char *kVS = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTex;
out vec2 vTex;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vTex = aTex;
}
)";

// Scaling to the window. Texture coordinates are in texels. When a window pixel
// covers several texels (internal resolution above the window size) its whole
// footprint is averaged: that is supersampling anti-aliasing.
const char *kFS = R"(#version 330 core
uniform sampler2D uTex;
uniform vec2 uTexSize;
uniform vec4 uClamp;      // texel rectangle of this screen
uniform int uMode;        // 0 nearest, 1 smooth, 2 sharp
uniform float uBright;
uniform bool uSwapRB;     // melonDS's GPU output holds the DS colours as BGR
in vec2 vTex;
out vec4 oColor;

vec3 tap(vec2 t) {
    t = clamp(t, uClamp.xy + 0.5, uClamp.zw - 0.5);
    return texture(uTex, t / uTexSize).rgb;
}

void main() {
    vec2 dx = dFdx(vTex), dy = dFdy(vTex);
    vec2 fp = vec2(max(abs(dx.x), abs(dy.x)), max(abs(dx.y), abs(dy.y)));
    vec3 c;
    if (fp.x > 1.01 || fp.y > 1.01) {
        ivec2 n = ivec2(clamp(ceil(fp), 1.0, 8.0));
        c = vec3(0.0);
        for (int j = 0; j < n.y; j++)
            for (int i = 0; i < n.x; i++)
                c += tap(vTex + ((vec2(i, j) + 0.5) / vec2(n) - 0.5) * fp);
        c /= float(n.x * n.y);
    } else if (uMode == 0) {
        c = tap(floor(vTex) + 0.5);
    } else if (uMode == 2) {
        vec2 scale = 1.0 / max(fp, vec2(1e-4));
        vec2 f = fract(vTex) - 0.5;
        vec2 range = 0.5 - 0.5 / scale;
        c = tap(floor(vTex) + 0.5 + (f - clamp(f, -range, range)) * scale);
    } else {
        c = tap(vTex);
    }
    if (uSwapRB) c = c.bgr;
    oColor = vec4(c * uBright, 1.0);
}
)";

GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        fprintf(stderr, "[video] shader: %s\n", log);
    }
    return s;
}

bool make_program() {
    GLuint vs = compile(GL_VERTEX_SHADER, kVS), fs = compile(GL_FRAGMENT_SHADER, kFS);
    g_prog = glCreateProgram();
    glAttachShader(g_prog, vs);
    glAttachShader(g_prog, fs);
    glLinkProgram(g_prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    u_tex = glGetUniformLocation(g_prog, "uTex");
    u_texsize = glGetUniformLocation(g_prog, "uTexSize");
    u_clamp = glGetUniformLocation(g_prog, "uClamp");
    u_mode = glGetUniformLocation(g_prog, "uMode");
    u_bright = glGetUniformLocation(g_prog, "uBright");
    u_swap = glGetUniformLocation(g_prog, "uSwapRB");

    glGenVertexArrays(1, &g_vao);
    glGenBuffers(1, &g_vbo);
    glBindVertexArray(g_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(float) * 4 * 12, nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)(2 * sizeof(float)));
    glBindVertexArray(0);

    glGenTextures(1, &g_soft_tex);
    glBindTexture(GL_TEXTURE_2D, g_soft_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 386, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    std::vector<uint32_t> zero(256 * 386, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 386, GL_BGRA, GL_UNSIGNED_BYTE, zero.data());
    glBindTexture(GL_TEXTURE_2D, 0);

    // a sampler object, so the textures' own parameters (used by melonDS) stay untouched
    glGenSamplers(1, &g_sampler);
    glSamplerParameteri(g_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glSamplerParameteri(g_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glSamplerParameteri(g_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(g_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return true;
}

// Layout in DS pixels, then fitted to the window. as_set: the layout chosen in the
// settings, without the hybrid one's switch to vertical (for the automatic resolution,
// which must not change, and recompile the 3D shaders, each time it switches).
void compute_rects(int W, int H, bool as_set = false) {
    const Config &c = g_cfg;
    struct R { float x, y, w, h; bool v; } s[2] = {};
    float g = (float)c.gap, tw, th;
    int first = c.swap ? 1 : 0;
    int layout = c.layout == kLayoutHybrid && g_both && !as_set ? kLayoutVertical : c.layout;
    switch (layout) {
    case kLayoutHorizontal:
        s[first] = {0, 0, 256, 192, true};
        s[first ^ 1] = {256 + g, 0, 256, 192, true};
        tw = 512 + g;
        th = 192;
        break;
    case kLayoutHybrid: {
        // the main screen at 3x, the other beside it like a minimap: the top screen at the
        // top, the bottom one at the bottom. At a third of the width they fill a 16:9 screen.
        int m = g_main, o = g_main ^ 1;
        float sw = 768.0f * c.hybrid_small / 100.0f, sh = sw * 0.75f;
        g *= 1.5f;   // the gap in pixels of the main screen, as before (at 2x)
        s[m] = {0, 0, 768, 576, true};
        s[o] = {768 + g, o == 0 ? 0.0f : 576 - sh, sw, sh, true};
        tw = 768 + g + sw;
        th = 576;
        break;
    }
    case kLayoutSingle:
        s[g_main] = {0, 0, 256, 192, true};
        s[g_main ^ 1].v = false;
        tw = 256;
        th = 192;
        break;
    default:
        s[first] = {0, 0, 256, 192, true};
        s[first ^ 1] = {0, 192 + g, 256, 192, true};
        tw = 256;
        th = 384 + g;
        break;
    }
    float k = std::min(W / tw, H / th);
    if (c.integer_scale && k >= 1.0f) k = std::floor(k);
    float ox = std::floor((W - tw * k) / 2), oy = std::floor((H - th * k) / 2);
    for (int i = 0; i < 2; i++) {
        g_rects[i].visible = s[i].v;
        g_rects[i].x = std::round(ox + s[i].x * k);
        g_rects[i].y = std::round(oy + s[i].y * k);
        g_rects[i].w = std::round(s[i].w * k);
        g_rects[i].h = std::round(s[i].h * k);
    }
}

// What the window asks for: about 2x supersampling for the screen shown largest,
// up to 8x (2048x1536).
int window_scale() {
    int W = 0, H = 0;
    SDL_GetWindowSizeInPixels(g_win, &W, &H);
    compute_rects(W, H, true);
    float h = std::max(g_rects[0].visible ? g_rects[0].h : 0.0f, g_rects[1].visible ? g_rects[1].h : 0.0f);
    compute_rects(W, H);
    int s = (int)std::ceil(h / 192.0f * 2.0f);
    return std::clamp(s, 2, 8);
}

// ...within what this graphics card keeps at full speed (frontend.cpp lowers the limit)
int auto_scale() { return std::min(window_scale(), g_cfg.auto_limit); }

// Where the window's image is drawn: the window itself, or with Vulkan presenting
// (vkpresent.cpp), a framebuffer shared with Vulkan.
GLuint window_framebuffer(int W, int H) { return vkp_active() ? vkp_framebuffer(W, H) : 0; }

// GPU time: GL_TIME_ELAPSED queries around each piece of the frame's GPU work (melonDS
// calls GpuWorkBegin / GpuWorkEnd around its 3D render and compositor; this file around
// the drawing to the window), collected without waiting once the results are in.
struct GpuTimers {
    bool on = false;
    std::vector<GLuint> spare;
    std::vector<std::pair<GLuint, uint64_t>> pending;   // query, frame it belongs to
    GLuint active = 0;
    uint64_t frame = 0, done_frames = 0, ns = 0;
} g_gpu_t;

void gpu_begin() {
    GpuTimers &t = g_gpu_t;
    if (!t.on || t.active) return;
    if (t.spare.empty()) {
        GLuint q[8];
        glGenQueries(8, q);
        t.spare.assign(q, q + 8);
    }
    t.active = t.spare.back();
    t.spare.pop_back();
    glBeginQuery(GL_TIME_ELAPSED, t.active);
}

void gpu_end() {
    GpuTimers &t = g_gpu_t;
    if (!t.active) return;
    glEndQuery(GL_TIME_ELAPSED);
    t.pending.push_back({t.active, t.frame});
    t.active = 0;
}

// melonDS leaves pixel buffer objects bound; our own uploads and readbacks use client memory.
struct NoPixelBuffers {
    GLint pack = 0, unpack = 0;
    NoPixelBuffers() {
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    ~NoPixelBuffers() {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpack);
    }
};

}  // namespace

bool video_init(SDL_Window *win, SDL_Window *gl_win, std::string &error) {
    g_win = win;
    g_gl_win = gl_win;
    static const int versions[][2] = {{4, 6}, {4, 3}, {3, 3}, {3, 2}};
    for (auto &v : versions) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, v[0]);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, v[1]);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        if (getenv("ST_GLDEBUG")) SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
        g_gl = SDL_GL_CreateContext(gl_win);
        if (g_gl) break;
    }
    if (!g_gl) {
        error = trf("No se pudo crear un contexto OpenGL 3.2: %s", SDL_GetError());
        return false;
    }
    SDL_GL_MakeCurrent(gl_win, g_gl);
    if (!gladLoadGLLoader((GLADloadproc)SDL_GL_GetProcAddress)) {
        error = tr("No se pudieron cargar las funciones de OpenGL.");
        return false;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    g_gl_version = major * 10 + minor;
    const char *ren = (const char *)glGetString(GL_RENDERER);
    const char *ver = (const char *)glGetString(GL_VERSION);
    g_gpu = ren ? ren : "?";
    g_glver = ver ? ver : "?";
    fprintf(stderr, "[video] %s | OpenGL %s\n", g_gpu.c_str(), g_glver.c_str());
    // Mesa's D3D12 driver (WSL) sometimes deadlocks uploading textures from client memory
    melonDS::TexcacheUploadViaBuffer = g_gpu.rfind("D3D12", 0) == 0;
    if (melonDS::TexcacheUploadViaBuffer) fprintf(stderr, "[video] D3D12 (WSL): textures uploaded through a buffer\n");
    if (g_cfg.auto_limit_gpu != g_gpu) {   // the speed limit found belongs to another card
        g_cfg.auto_limit = 8;
        g_cfg.auto_limit_gpu = g_gpu;
    }
    if (g_gl_version < 32) {
        error = trf("Se necesita OpenGL 3.2 o superior (la tarjeta gráfica tiene %s).", g_glver.c_str());
        return false;
    }
    if (!make_program()) {
        error = tr("No se pudo compilar el shader de presentación.");
        return false;
    }
    g_gpu_t.on = g_gl_version >= 33 && glad_glGetQueryObjectui64v;
    if (g_gpu_t.on) {
        melonDS::GpuWorkBegin = gpu_begin;
        melonDS::GpuWorkEnd = gpu_end;
    }
    if (getenv("ST_GLDEBUG") && g_gl_version >= 43) {
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(
            [](GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar *msg, const void *) {
                if (severity != GL_DEBUG_SEVERITY_NOTIFICATION) fprintf(stderr, "[gl] %04x %s\n", type, msg);
            },
            nullptr);
    }
    return true;
}

void video_shutdown() {
    if (!g_gl) return;
    melonDS::GpuWorkBegin = nullptr;
    melonDS::GpuWorkEnd = nullptr;
    g_gpu_t = GpuTimers();
    SDL_GL_MakeCurrent(g_gl_win, nullptr);
    SDL_GL_DestroyContext(g_gl);
    g_gl = nullptr;
}

SDL_GLContext video_context() { return g_gl; }
std::string video_gpu_name() { return g_gpu; }
std::string video_gl_version() { return g_glver; }

bool video_supports(int r) {
    if (r == kRendererCompute) return g_gl_version >= 43;
    return true;
}

int video_active_renderer() { return g_active; }
int video_active_scale() { return g_active == kRendererSoftware ? 1 : g_scale; }
int video_wanted_scale() { return g_cfg.scale > 0 ? g_cfg.scale : auto_scale(); }
int video_window_scale() { return window_scale(); }

void video_apply(Machine &m) {
    const Config &c = g_cfg;
    interp_reset();   // its image goes with the renderer's textures
    int want = c.renderer;
    if (!video_supports(want)) want = kRendererOpenGL;
    int scale = video_wanted_scale();

    if (want != g_active) {
        std::unique_ptr<melonDS::Renderer3D> r;
        if (want == kRendererCompute) r = melonDS::ComputeRenderer::New();
        else if (want == kRendererOpenGL) r = melonDS::GLRenderer::New();
        if (!r && want != kRendererSoftware) {
            fprintf(stderr, "[video] the OpenGL renderer could not start; using the software one\n");
            want = kRendererSoftware;
        }
        if (!r) r = std::make_unique<melonDS::SoftRenderer>();
        m.GPU.SetRenderer3D(std::move(r));
        g_active = want;
        g_scale = -1;
    }

    switch (g_active) {
    case kRendererSoftware:
        static_cast<melonDS::SoftRenderer &>(m.GPU.GetRenderer3D()).SetThreaded(c.soft_threaded, m.GPU);
        g_scale = 1;
        break;
    case kRendererOpenGL:
        if (scale != g_scale || c.better_polygons != g_set_betterpoly) {
            static_cast<melonDS::GLRenderer &>(m.GPU.GetRenderer3D()).SetRenderSettings(c.better_polygons, scale);
            g_scale = scale;
            g_set_betterpoly = c.better_polygons;
        }
        break;
    case kRendererCompute:
        if (scale != g_scale || c.hires_coords != g_set_hires || c.tex_filter != g_set_texfilter) {
            static_cast<melonDS::ComputeRenderer &>(m.GPU.GetRenderer3D())
                .SetRenderSettings(scale, c.hires_coords, c.tex_filter);
            g_scale = scale;
            g_set_hires = c.hires_coords;
            g_set_texfilter = c.tex_filter;
        }
        break;
    }
    melonDS::CompositorSmooth2D = c.smooth_2d;   // both OpenGL renderers compose through GLCompositor
    bool compute = g_active == kRendererCompute;
    texenhance_configure(compute ? c.tex_scale : 1, compute && c.tex_packs, compute && c.tex_dump);
}

bool video_needs_shader_compile(Machine &m) { return m.GPU.GetRenderer3D().NeedsShaderCompile(); }

void video_shader_compile_step(Machine &m, int &current, int &count) {
    m.GPU.GetRenderer3D().ShaderCompileStep(current, count);
}

// melonDS 1.1 keeps no shader cache of its own (that code is commented out); the
// driver's (NVIDIA's GLCache, Mesa's disk cache) makes the second start take ~0.3 s.
void video_shader_compile_done() {}

namespace {

// Sprites a 2D engine shows: not hidden, and not parked below the screen.
int visible_objs(const uint8_t *oam) {
    int n = 0;
    for (int i = 0; i < 128; i++) {
        uint16_t a0 = (uint16_t)(oam[i * 8] | oam[i * 8 + 1] << 8);
        if ((a0 & 0x300) == 0x200) continue;
        int y = a0 & 0xFF;
        if (y >= 192 && y < 224) continue;
        n++;
    }
    return n;
}

// What a screen shows, from its 2D engine's registers: nothing (off, blanked, faded out,
// or no layer with anything on it), the map of the adventure (engine B in mode 5 with
// backgrounds 2 and 3, and 1 in buildings: Spirit Tracks's top screen on foot, in
// dialogs), the 3D, or anything else.
enum Content { kBlank, kMap, k3D, kOther };

Content screen_content(Machine &m, bool engine_a) {
    const melonDS::GPU2D::Unit &e = engine_a ? m.GPU.GPU2D_A : m.GPU.GPU2D_B;
    uint32_t d = e.DispCnt;
    if (((d >> 16) & 3) == 0 || (d & 0x80)) return kBlank;
    uint16_t br = e.MasterBrightness;
    if (((br >> 14) == 1 || (br >> 14) == 2) && (br & 0x1F) >= 16) return kBlank;
    int bgs = (d >> 8) & 0xF;
    if (engine_a && (d & 8) && (bgs & 1) && (m.PowerControl9 & 4)) return k3D;
    bool objs = (d & 0x1000) && visible_objs(&m.GPU.OAM[engine_a ? 0 : 0x400]) > 0;
    if (!bgs && !objs) return kBlank;
    if (!engine_a && (d & 7) == 5 && (bgs & 0xC) == 0xC) return kMap;
    return kOther;
}

// Hybrid layout: does the game use both screens (draw them vertical, as on the DS)? Yes
// for the 3D on both screens (the title: the screens swap every frame), text or pictures
// above the 3D (the story), and 2D on both (menus); clearly not with the map above the 3D
// (on foot, on the train); and probably not with one screen black (scenes with the top
// screen off, but also the moment between two pages of the story).
enum Usage { kOneWeak, kOne, kBoth };

Usage screen_usage(Machine &m, int &main_screen) {
    static uint16_t last_pow;
    static int swaps;   // recent frames where the screens swapped
    uint16_t pow = m.PowerControl9;
    swaps = ((pow ^ last_pow) & 0x8000) ? 8 : std::max(swaps - 1, 0);
    last_pow = pow;
    bool a_top = pow & 0x8000;
    Content a = screen_content(m, true), b = screen_content(m, false);
    Content top = a_top ? a : b, bottom = a_top ? b : a;
    main_screen = -1;
    if (swaps > 0) return kBoth;
    if (padtouch_on_foot(m)) return kOne;   // playing on foot, whatever the top screen shows
    if (bottom == k3D) return top == kOther ? kBoth : top == kMap ? kOne : kOneWeak;
    if (top == k3D) {   // the map moved to the touch screen to draw on it: that one big
        main_screen = bottom == kMap ? 1 : 0;
        return bottom == kMap ? kOne : bottom == kBlank ? kOneWeak : kBoth;
    }
    if (top == kBlank || bottom == kBlank) {   // 2D on one screen: that one is the main screen
        if (top != kBlank) main_screen = 0;
        if (bottom != kBlank) main_screen = 1;
        return kOneWeak;
    }
    return top == kMap ? kOne : kBoth;
}

}  // namespace

void video_frame_done(Machine &m) {
    // the hybrid and single-screen layouts choose the screen shown largest (or alone)
    int want = g_main, content_main = -1;
    bool hybrid = g_cfg.layout == kLayoutHybrid;
    Usage usage = kOne;
    if (hybrid || g_cfg.layout == kLayoutSingle) usage = screen_usage(m, content_main);
    if (g_cfg.main_screen == 1) want = 0;
    else if (g_cfg.main_screen == 2) want = 1;
    else if (content_main >= 0)                  // the map to draw on, or the screen with something on it
        want = content_main;
    else if (m.GPU.GPU2D_A.DispCnt & (1 << 3))   // engine A shows the 3D on BG0
        want = (m.PowerControl9 & (1 << 15)) ? 0 : 1;
    if (want == g_main) {
        g_main_votes = 0;
    } else if (g_cfg.main_screen != 0 || ++g_main_votes >= 20) {
        // a third of a second, so games alternating the 3D between screens don't flicker
        if (!g_both) start_layout_anim();
        g_main = want;
        g_main_votes = 0;
    }
    // the hybrid layout goes vertical while the game uses both screens: after a fifth of a
    // second; back after half a second with the map above the 3D, or two seconds with one
    // screen black (fades, the story turning a page)
    bool both = hybrid && g_cfg.hybrid_auto_vertical && usage == kBoth;
    if (both == g_both) {
        g_both_votes = 0;
    } else if (++g_both_votes >= (both ? 12 : usage == kOne ? 30 : 120)) {
        start_layout_anim();
        g_both = both;
        g_both_votes = 0;
    }

    static int log_every = getenv("ST_SCREEN_LOG") ? atoi(getenv("ST_SCREEN_LOG")) : 0;   // debug
    if (log_every > 0 && m.NumFrames % log_every == 0) {
        auto &A = m.GPU.GPU2D_A, &B = m.GPU.GPU2D_B;
        fprintf(stderr, "[screens] f%u pow %04x | A disp %08x bg %04x %04x %04x %04x blend %04x bright %04x cap %08x obj %d | "
                "B disp %08x bg %04x %04x %04x %04x blend %04x bright %04x obj %d | usage %d both %d main %d\n",
                m.NumFrames, m.PowerControl9, A.DispCnt, A.BGCnt[0], A.BGCnt[1], A.BGCnt[2], A.BGCnt[3], A.BlendCnt,
                A.MasterBrightness, A.CaptureCnt, visible_objs(&m.GPU.OAM[0]), B.DispCnt, B.BGCnt[0], B.BGCnt[1],
                B.BGCnt[2], B.BGCnt[3], B.BlendCnt, B.MasterBrightness, visible_objs(&m.GPU.OAM[0x400]),
                (int)usage, (int)g_both, g_main);
    }
}

bool video_both_screens() { return g_cfg.layout == kLayoutHybrid && g_both; }

void video_toggle_swap() {
    Config &c = g_cfg;
    if (c.layout == kLayoutVertical || c.layout == kLayoutHorizontal) {
        c.swap = !c.swap;
    } else {
        c.main_screen = (g_main == 0) ? 2 : 1;
        g_main ^= 1;
    }
}

void video_clear(float r, float g, float b) {
    int W = 0, H = 0;
    SDL_GetWindowSizeInPixels(g_win, &W, &H);
    glBindFramebuffer(GL_FRAMEBUFFER, window_framebuffer(W, H));
    glViewport(0, 0, W, H);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

void video_draw_game(Machine &m, float brightness) {
    int W = 0, H = 0;
    SDL_GetWindowSizeInPixels(g_win, &W, &H);
    compute_rects(W, H);
    bool anim = g_layout_anim < kLayoutAnimFrames && g_cfg.layout == kLayoutHybrid && g_rects[0].visible &&
                g_rects[1].visible;
    float t = anim ? (g_layout_anim + 1.0f) / kLayoutAnimFrames : 1.0f;
    t = t * t * (3 - 2 * t);
    for (int i = 0; i < 2; i++) {
        g_drawn[i] = g_rects[i];
        if (!anim) continue;
        const ScreenRect &a = g_anim_from[i], &b = g_rects[i];
        g_drawn[i].x = std::round(a.x + (b.x - a.x) * t);
        g_drawn[i].y = std::round(a.y + (b.y - a.y) * t);
        g_drawn[i].w = std::round(a.w + (b.w - a.w) * t);
        g_drawn[i].h = std::round(a.h + (b.h - a.h) * t);
    }
    if (g_layout_anim < kLayoutAnimFrames) g_layout_anim++;

    glBindFramebuffer(GL_FRAMEBUFFER, window_framebuffer(W, H));
    glViewport(0, 0, W, H);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    NoPixelBuffers no_pbo;
    int fb = m.GPU.FrontBuffer;
    float tw, th, s;
    glActiveTexture(GL_TEXTURE0);
    if (m.GPU.GetRenderer3D().Accelerated) {
        m.GPU.GetRenderer3D().BindOutputTexture(interp_extra_output() ? 2 : fb);   // 2: a frame in between
        s = (float)g_scale;
    } else {
        glBindTexture(GL_TEXTURE_2D, g_soft_tex);
        if (m.GPU.Framebuffer[fb][0] && m.GPU.Framebuffer[fb][1]) {
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_BGRA, GL_UNSIGNED_BYTE, m.GPU.Framebuffer[fb][0].get());
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 194, 256, 192, GL_BGRA, GL_UNSIGNED_BYTE, m.GPU.Framebuffer[fb][1].get());
        }
        s = 1.0f;
    }
    tw = 256 * s;
    th = 386 * s;
    glBindSampler(0, g_sampler);
    glUseProgram(g_prog);
    glUniform1i(u_tex, 0);
    glUniform2f(u_texsize, tw, th);
    glUniform1i(u_mode, g_cfg.filter);
    glUniform1f(u_bright, brightness);
    glUniform1i(u_swap, m.GPU.GetRenderer3D().Accelerated ? 1 : 0);
    glBindVertexArray(g_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    gpu_begin();
    for (int i = 0; i < 2; i++) {
        const ScreenRect &r = g_drawn[i];
        if (!r.visible || r.w <= 0 || r.h <= 0) continue;
        float x0 = r.x / W * 2 - 1, x1 = (r.x + r.w) / W * 2 - 1;
        float y0 = 1 - r.y / H * 2, y1 = 1 - (r.y + r.h) / H * 2;
        float ty0 = (i == 0 ? 0.0f : 194.0f) * s, ty1 = ty0 + 192 * s, tx1 = 256 * s;
        float v[6][4] = {
            {x0, y0, 0, ty0}, {x1, y0, tx1, ty0}, {x1, y1, tx1, ty1},
            {x0, y0, 0, ty0}, {x1, y1, tx1, ty1}, {x0, y1, 0, ty1},
        };
        glUniform4f(u_clamp, 0, ty0, tx1, ty1);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    gpu_end();
    glBindVertexArray(0);
    glBindSampler(0, 0);
    glUseProgram(0);
}

void video_swap(bool frame_gen) {
    if (vkp_active()) vkp_present(g_vsync, frame_gen);
    else SDL_GL_SwapWindow(g_win);
    video_gpu_frame_end();
}

bool video_vulkan() { return vkp_active(); }

void video_set_vsync(bool on, Vsync how) {
    g_vsync = on;
    if (vkp_active()) return;   // the swap chain's present mode follows it (vkpresent.cpp)
    static int current = -2;
    int want = !on ? 0 : how == Vsync::Adaptive ? 1 : how == Vsync::Strict ? 2 : 3;
    if (want == current) return;
    current = want;
    if (want == 1) {
        static bool logged;
        bool adaptive = SDL_GL_SetSwapInterval(-1);
        if (!adaptive) SDL_GL_SetSwapInterval(1);
        if (!logged) fprintf(stderr, "[video] vsync: %s\n", adaptive ? "adaptive" : "on");
        logged = true;
    } else {
        SDL_GL_SetSwapInterval(want == 2 ? 1 : 0);
    }
}

const ScreenRect *video_screens() { return g_drawn; }

void video_gpu_frame_end() {
    GpuTimers &t = g_gpu_t;
    if (!t.on) return;
    // results in submission order: take the ready ones; a frame counts once all of its are in
    size_t k = 0;
    for (; k < t.pending.size(); k++) {
        GLint ready = 0;
        glGetQueryObjectiv(t.pending[k].first, GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) break;
        GLuint64 v = 0;
        glGetQueryObjectui64v(t.pending[k].first, GL_QUERY_RESULT, &v);
        t.ns += v;
        t.spare.push_back(t.pending[k].first);
    }
    uint64_t first_pending = k < t.pending.size() ? t.pending[k].second : t.frame + 1;
    t.pending.erase(t.pending.begin(), t.pending.begin() + (ptrdiff_t)k);
    t.done_frames = first_pending;   // frames before the oldest still pending are complete
    t.frame++;
}

GpuTime video_gpu_time() { return {g_gpu_t.ns, g_gpu_t.on ? g_gpu_t.done_frames : 0}; }

bool video_read_window(std::vector<uint8_t> &rgba, int &W, int &H) {
    W = H = 0;
    SDL_GetWindowSizeInPixels(g_win, &W, &H);
    if (W <= 0 || H <= 0) return false;
    std::vector<uint8_t> px((size_t)W * H * 4);
    rgba.resize((size_t)W * H * 4);
    NoPixelBuffers no_pbo;
    GLuint fb = window_framebuffer(W, H);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
    glReadBuffer(fb ? GL_COLOR_ATTACHMENT0 : GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int y = 0; y < H; y++) memcpy(&rgba[(size_t)y * W * 4], &px[(size_t)(H - 1 - y) * W * 4], (size_t)W * 4);
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    return true;
}

bool video_save_window_png(const std::string &path) {
    std::vector<uint8_t> rgba;
    int W, H;
    return video_read_window(rgba, W, H) && image_write_png(path, W, H, rgba.data());
}

bool video_save_screens_ppm(Machine &m, const std::string &path) {
    int fb = m.GPU.FrontBuffer;
    int s = 1;
    std::vector<uint8_t> rgb;
    NoPixelBuffers no_pbo;
    if (m.GPU.GetRenderer3D().Accelerated) {
        s = g_scale;
        std::vector<uint8_t> all((size_t)256 * s * 386 * s * 3);
        glActiveTexture(GL_TEXTURE0);
        m.GPU.GetRenderer3D().BindOutputTexture(interp_extra_output() ? 2 : fb);   // what was shown
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_BGR, GL_UNSIGNED_BYTE, all.data());   // stored as BGR
        size_t row = (size_t)256 * s * 3;
        rgb.resize(row * 384 * s);
        memcpy(rgb.data(), all.data(), row * 192 * s);
        memcpy(rgb.data() + row * 192 * s, all.data() + row * 194 * s, row * 192 * s);
    } else {
        if (!m.GPU.Framebuffer[fb][0] || !m.GPU.Framebuffer[fb][1]) return false;
        rgb.resize((size_t)256 * 384 * 3);
        for (int scr = 0; scr < 2; scr++) {
            const uint32_t *px = m.GPU.Framebuffer[fb][scr].get();
            for (int i = 0; i < 256 * 192; i++) {
                uint8_t *o = &rgb[((size_t)scr * 256 * 192 + i) * 3];
                o[0] = (uint8_t)(px[i] >> 16);
                o[1] = (uint8_t)(px[i] >> 8);
                o[2] = (uint8_t)px[i];
            }
        }
    }
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", 256 * s, 384 * s);
    fwrite(rgb.data(), 1, rgb.size(), f);
    fclose(f);
    return true;
}

}  // namespace rt
