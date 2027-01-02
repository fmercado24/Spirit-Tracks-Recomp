// Co-op mode: the other player's Link, in this copy's world.
//
// Each copy runs its own world. What this adds is the other Link, drawn where he is
// whenever both are in the same place (scene and room), moving as he moves. What either
// does to the world reaches the other through the shared progress (netsync.cpp).
//
// How he is drawn. The game draws each model with NNS_G3dDraw (NitroSDK G3D), which the
// recompiler wraps (rt_g3d_draw; tools/recomp/hooks.py, WRAPS). Around Link's own models
// the wrapper writes two markers into the geometry FIFO, in order with the game's
// commands; melonDS records what the commands between them draw as they run
// (GPU3D::GhostRec: primitives in view space, the colours after lighting, the texture
// coordinates the polygons get). At the next buffer swap that is one image of Link. It
// goes to the others in world space (the camera, NNS_G3dGlb's, undone) as one UDP
// datagram. A copy holding one from the other Link, in the same place, sends it to its own
// geometry engine right after drawing its own Link, through its own camera: his pose,
// his animation, his sword, lit as he saw himself, with this world's fog and outlines.
//
// Where things are (Spirit Tracks EUR, and the same in the others: the DTCM, 0x027e....,
// does not move, and the one function is where game_addrs() says; names from the
// zeldaret/st decompilation):
//   0x027e0ce0  -> UnkStruct_027e0ce0, the players: +0x40 -> the land's player data,
//               whose +0x32c -> Link's PlayerActorBase (UnkStruct_027e0ce0::func_01fff148)
//   PlayerActorBase  +0x00 mPos (VecFx32), +0x70 -> PlayerActorBase_70, whose +0x14 and
//               +0x18 -> Link's two ModelRenders; their render object is at +0x08
//   0x027e09a4  -> UnkStruct_027e09a4, the area: +0x00 scene index
//   0x027e0cd8  -> CourseManager: +0x04 -> the stage, whose room grid gives the room
//               (CourseManager::func_ov000_02081d5c: [0x40 + [0x10] * 10 + [0x11]])
//   0x027e0254  NNS_G3dGlb's camera matrix (MtxFx43; NNS_G3dGlb at 0x027e0208)
//   0x01ff8d38  NNS_G3dGeFlushBuffer: what NNS has buffered, out to the FIFO
#include "coop.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "config.h"
#include "machine.h"
#include "netsync.h"

extern "C" {
#include "recomp.h"
}

namespace rt {
namespace {

constexpr uint32_t kPlayers = 0x027e0ce0;
constexpr uint32_t kArea = 0x027e09a4;
constexpr uint32_t kCourse = 0x027e0cd8;
constexpr uint32_t kCamera = 0x027e0254;

constexpr uint16_t kVersion = 1;
constexpr int kHeader = 44, kPrimBytes = 16, kVertBytes = 12;
constexpr int kMaxPacket = 60000;

using GPU3D = melonDS::GPU3D;

// main RAM or DTCM (the land's player data is there), and something there to read
bool ram(uint32_t a) {
    return ((a >= 0x02000000 && a < 0x02400000) || (a >= 0x027e0000 && a < 0x027e4000)) && !(a & 3) &&
           rt_page_r[a >> 12] && rt_page_r[(a + 0x400) >> 12];
}
bool readable(uint32_t a) { return rt_page_r[a >> 12] != nullptr; }
uint32_t rd32(uint32_t a) {
    uint32_t v;
    memcpy(&v, rt_page_r[a >> 12] + (a & 0xFFC), 4);
    return v;
}
uint8_t rd8(uint32_t a) { return rt_page_r[a >> 12][a & 0xFFF]; }

void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v), put16(p + 2, (uint16_t)(v >> 16)); }
uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

// Link's PlayerActorBase in the land (0 elsewhere: the train, title, file select...).
uint32_t link_actor() {
    if (!readable(kPlayers)) return 0;
    uint32_t players = rd32(kPlayers);
    if (!ram(players)) return 0;
    uint32_t land = rd32(players + 0x40);
    if (!ram(land)) return 0;
    uint32_t link = rd32(land + 0x32c);
    return ram(link) ? link : 0;
}

bool is_link_model(uint32_t render_obj) {
    uint32_t link = link_actor();
    if (!link) return false;
    uint32_t models = rd32(link + 0x70);
    if (!ram(models)) return false;
    for (uint32_t off : {0x14u, 0x18u}) {
        uint32_t mr = rd32(models + off);
        if (ram(mr) && mr + 8 == render_obj) return true;
    }
    return false;
}

// Scene and room of this copy's Link.
bool place(int &scene, int &room) {
    if (!link_actor() || !readable(kArea) || !readable(kCourse)) return false;
    uint32_t area = rd32(kArea), course = rd32(kCourse);
    if (!ram(area) || !ram(course)) return false;
    uint32_t stage = rd32(course + 4);
    if (!ram(stage)) return false;
    scene = (int32_t)rd32(area);
    room = rd8(stage + 0x40 + rd8(stage + 0x10) * 10 + rd8(stage + 0x11));
    return scene >= 0;
}

struct Camera {
    int32_t m[12];   // MtxFx43: rows x, y, z (rotation), then the translation
};
Camera camera_now() {
    Camera c;
    for (int i = 0; i < 12; i++) c.m[i] = (int32_t)rd32(kCamera + 4 * i);
    return c;
}

// --- this copy's Link: recorded, sent -------------------------------------------------

GPU3D::GhostRecording g_rec;
Camera g_cams[16];         // the camera at each begin marker, by its tag
uint32_t g_tag;
uint32_t g_recorded_draws; // Link's models drawn (statistics)
bool g_env_read, g_force, g_trace;
FILE *g_rec_file;          // debug: ST_COOP_REC

struct Played {
    uint32_t frame;
    std::vector<uint8_t> data;
};
std::vector<Played> g_play;   // debug: ST_COOP_PLAY
size_t g_play_at;
int64_t g_play_offset;

void read_env() {
    if (g_env_read) return;
    g_env_read = true;
    g_trace = getenv("ST_COOP_TRACE") != nullptr;
    g_force = getenv("ST_COOP") != nullptr;
    if (const char *v = getenv("ST_COOP_REC")) {
        g_rec_file = fopen(v, "wb");
        g_force = true;
    }
    if (const char *v = getenv("ST_COOP_PLAY")) {
        std::string spec = v;
        size_t colon = spec.rfind(':');
        if (colon != std::string::npos && colon > 1) {
            g_play_offset = atoll(spec.c_str() + colon + 1);
            spec.resize(colon);
        }
        if (FILE *f = fopen(spec.c_str(), "rb")) {
            uint8_t h[8];
            while (fread(h, 1, 8, f) == 8) {
                Played p;
                p.frame = get32(h);
                p.data.resize(get32(h + 4));
                if (fread(p.data.data(), 1, p.data.size(), f) != p.data.size()) break;
                g_play.push_back(std::move(p));
            }
            fclose(f);
        }
        fprintf(stderr, "[coop] %zu images of the other Link to play (frames %+lld)\n", g_play.size(),
                (long long)g_play_offset);
        g_force = true;
    }
}

bool coop_on() {
    read_env();
    return g_force || (g_cfg.coop && g_cfg.lan_sync);
}

// Everything the game queued for the geometry engine, in the FIFO: what NNS buffers, and a
// display list on its way by DMA.
void settle_gx(CPU *cpu) {
    call_guest(cpu, game_addrs().ge_flush);   // NNS_G3dGeFlushBuffer
    for (int i = 0; i < 200000 && M->DMAsInMode(0, 0x07); i++) {
        cpu->cycles += 64;
        M->Sync(cpu);
    }
}

void marker(CPU *cpu, uint8_t which, uint32_t tag) {
    M->GPU.GPU3D.WriteGhostMarker(which, tag);
    if (M->CPUStop & melonDS::CPUStop_GXStall) M->Sync(cpu);
}

// One image of Link as a datagram: world space, around the middle of its bounds.
bool encode(const GPU3D::GhostRecording &r, const Camera &cam, int scene, int room, std::vector<uint8_t> &out) {
    size_t np = r.Prims.size(), nv = r.Verts.size();
    if (!np || !nv || np > 0xFFFF || nv > 0xFFFF) return false;
    if (kHeader + np * kPrimBytes + nv * kVertBytes > (size_t)kMaxPacket) return false;
    // view = world x R + t (row vectors, fx32): world = (view - t) x R^-1
    double R[3][3], inv[3][3], t[3];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) R[i][j] = cam.m[i * 3 + j] / 4096.0;
        t[i] = cam.m[9 + i] / 4096.0;
    }
    double det = R[0][0] * (R[1][1] * R[2][2] - R[1][2] * R[2][1]) - R[0][1] * (R[1][0] * R[2][2] - R[1][2] * R[2][0]) +
                 R[0][2] * (R[1][0] * R[2][1] - R[1][1] * R[2][0]);
    if (std::fabs(det) < 1e-9) return false;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            int i1 = (j + 1) % 3, i2 = (j + 2) % 3, j1 = (i + 1) % 3, j2 = (i + 2) % 3;
            inv[i][j] = (R[i1][j1] * R[i2][j2] - R[i1][j2] * R[i2][j1]) / det;
        }
    std::vector<double> world(nv * 3);
    double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
    for (size_t v = 0; v < nv; v++) {
        double d[3];
        for (int i = 0; i < 3; i++) d[i] = r.Verts[v].Pos[i] / 4096.0 - t[i];
        for (int j = 0; j < 3; j++) {
            double w = d[0] * inv[0][j] + d[1] * inv[1][j] + d[2] * inv[2][j];
            world[v * 3 + j] = w;
            lo[j] = std::min(lo[j], w);
            hi[j] = std::max(hi[j], w);
        }
    }
    double anchor[3], reach = 0;
    for (int j = 0; j < 3; j++) {
        anchor[j] = std::round((lo[j] + hi[j]) / 2 * 4096) / 4096;
        reach = std::max(reach, std::max(hi[j] - anchor[j], anchor[j] - lo[j]));
    }
    int shift = 0;   // vertices as s16 fx (1/4096) >> shift
    while (shift < 12 && reach * 4096 / (1 << shift) > 32000) shift++;
    if (reach * 4096 / (1 << shift) > 32000) return false;

    out.assign(kHeader + np * kPrimBytes + nv * kVertBytes, 0);
    uint8_t *b = out.data();
    put32(b, kCoopMagic);
    put16(b + 4, kVersion);
    // 8 group, 12 sender: netsync fills them
    put32(b + 16, g_tag);
    put32(b + 20, (uint32_t)scene);
    put16(b + 24, (uint16_t)room);
    b[26] = (uint8_t)shift;
    for (int j = 0; j < 3; j++) put32(b + 28 + 4 * j, (uint32_t)(int32_t)std::lround(anchor[j] * 4096));
    put16(b + 40, (uint16_t)np);
    put16(b + 42, (uint16_t)nv);
    uint8_t *p = b + kHeader;
    for (const auto &pr : r.Prims) {
        put32(p, pr.Attr);
        put32(p + 4, pr.TexParam);
        put32(p + 8, pr.TexPalette);
        put16(p + 12, (uint16_t)pr.Count);
        p[14] = pr.Mode;
        p += kPrimBytes;
    }
    for (size_t v = 0; v < nv; v++) {
        const auto &gv = r.Verts[v];
        for (int j = 0; j < 3; j++) {
            long q = std::lround((world[v * 3 + j] - anchor[j]) * 4096 / (1 << shift));
            put16(p + 2 * j, (uint16_t)(int16_t)std::clamp(q, -32768L, 32767L));
        }
        put16(p + 6, (uint16_t)gv.Tex[0]);
        put16(p + 8, (uint16_t)gv.Tex[1]);
        put16(p + 10, (uint16_t)(gv.Color[0] | gv.Color[1] << 5 | gv.Color[2] << 10));
        p += kVertBytes;
    }
    return true;
}

// --- the other Link: received, drawn --------------------------------------------------

struct Ghost {
    std::string from;
    uint64_t ns = 0;   // when it came
    int scene = -1, room = -1, shift = 0;
    int32_t anchor[3] = {};
    struct Prim {
        uint32_t attr, texparam, texpal;
        uint16_t count;
        uint8_t mode;
    };
    std::vector<Prim> prims;
    std::vector<uint8_t> verts;   // as sent: kVertBytes each
    uint32_t drawn = 0;           // images drawn (statistics)
};
Ghost g_other;
uint32_t g_drawn_frame = ~0u;

bool ghost_here(int scene, int room) {
    return g_other.ns && SDL_GetTicksNS() - g_other.ns < 1000000000ull && g_other.scene == scene && g_other.room == room;
}

void gx(CPU *cpu, uint32_t cmd, uint32_t param) { rt_wr32(cpu, 0x04000400 + cmd * 4, param); }

// Right after this copy's Link: the other one, through this copy's camera.
void draw_ghost(CPU *cpu) {
    const Ghost &g = g_other;
    Camera cam = camera_now();
    // vertex (fx >> shift, about the anchor) -> view: scale, move to the anchor, camera
    int32_t m[12];
    for (int i = 0; i < 9; i++) m[i] = (int32_t)((int64_t)cam.m[i] << g.shift);
    for (int j = 0; j < 3; j++) {
        int64_t v = (int64_t)cam.m[9 + j] * 4096;
        for (int i = 0; i < 3; i++) v += (int64_t)g.anchor[i] * cam.m[i * 3 + j];
        m[9 + j] = (int32_t)(v >> 12);
    }
    gx(cpu, 0x10, 2);   // position & vector
    gx(cpu, 0x11, 0);   // push
    for (int i = 0; i < 12; i++) gx(cpu, 0x17, (uint32_t)m[i]);
    const uint8_t *v = g.verts.data();
    // his look (coop_look): as he is, darker, or half see-through. His own polygon IDs
    // (the top bit flipped), so that outlines and see-through parts are drawn against this
    // Link too: the DS leaves them out between polygons of one ID. Shadow volumes keep
    // theirs (the mask is ID 0).
    // Darker: Link is toon-shaded (the vertex colour's red picks a colour from the toon
    // table), so his polygons go to modulation with that colour, darkened.
    int look = g_cfg.coop_look;
    const GPU3D &g3 = M->GPU.GPU3D;
    bool toon = !(g3.DispCnt & 2);   // not highlight shading
    for (const auto &p : g.prims) {
        uint32_t attr = p.attr;
        uint32_t mode = (attr >> 4) & 3;
        if (mode != 3) attr ^= 0x20u << 24;
        uint32_t alpha = (attr >> 16) & 31;   // 0 is wireframe: left alone
        if (look == 2 && alpha > 16) attr = (attr & ~(31u << 16)) | (16u << 16);
        bool darken = look == 1 && (mode == 0 || (mode == 2 && toon));
        if (darken) attr &= ~(3u << 4);
        gx(cpu, 0x29, attr);
        gx(cpu, 0x2a, p.texparam & 0x3fffffffu);   // texture coordinates as they came
        gx(cpu, 0x2b, p.texpal);
        gx(cpu, 0x40, p.mode);
        for (int k = 0; k < p.count; k++, v += kVertBytes) {
            uint32_t rgb = get16(v + 10);
            if (darken) {   // darker, a little blue
                if (mode == 2) rgb = g3.ToonTable[rgb & 0x1f];
                rgb = (rgb & 0x1f) * 2 / 5 | ((rgb >> 5 & 0x1f) * 2 / 5) << 5 | ((rgb >> 10 & 0x1f) * 3 / 5) << 10;
            }
            gx(cpu, 0x20, rgb);
            gx(cpu, 0x22, get16(v + 6) | (uint32_t)get16(v + 8) << 16);
            gx(cpu, 0x23, get16(v) | (uint32_t)get16(v + 2) << 16);
            gx(cpu, 0x23, get16(v + 4));
        }
        gx(cpu, 0x41, 0);
    }
    gx(cpu, 0x12, 1);   // pop
    g_other.drawn++;
}

}  // namespace

void coop_receive(const uint8_t *b, int size, const std::string &from) {
    if (size < kHeader || get32(b) != kCoopMagic || get16(b + 4) != kVersion) return;
    size_t np = get16(b + 40), nv = get16(b + 42);
    if ((size_t)size < kHeader + np * kPrimBytes + nv * kVertBytes) return;
    Ghost &g = g_other;
    g.from = from;
    g.ns = SDL_GetTicksNS();
    g.scene = (int32_t)get32(b + 20);
    g.room = get16(b + 24);
    g.shift = std::min<int>(b[26], 12);
    for (int j = 0; j < 3; j++) g.anchor[j] = (int32_t)get32(b + 28 + 4 * j);
    g.prims.resize(np);
    const uint8_t *p = b + kHeader;
    size_t total = 0;
    for (auto &pr : g.prims) {
        pr.attr = get32(p);
        pr.texparam = get32(p + 4);
        pr.texpal = get32(p + 8);
        pr.count = get16(p + 12);
        pr.mode = p[14] & 3;
        total += pr.count;
        p += kPrimBytes;
    }
    if (total != nv) {   // not what this version sends
        g.ns = 0;
        return;
    }
    g.verts.assign(p, p + nv * kVertBytes);
}

void coop_frame(Machine &m) {
    GPU3D &g3 = m.GPU.GPU3D;
    if (!coop_on()) {
        g3.GhostRec = nullptr;
        g3.GhostOn = false;
        return;
    }
    g3.GhostRec = &g_rec;
    // debug: the other Link from a file, as if he were here
    while (g_play_at < g_play.size() && (int64_t)g_play[g_play_at].frame + g_play_offset <= (int64_t)m.NumFrames) {
        const Played &p = g_play[g_play_at++];
        coop_receive(p.data.data(), (int)p.data.size(), "(grabación)");
    }
    if (!g3.GhostDoneNew) return;
    g3.GhostDoneNew = false;
    int scene, room;
    std::vector<uint8_t> packet;
    if (!place(scene, room) || !encode(g3.GhostDone, g_cams[g3.GhostDone.Tag & 15], scene, room, packet)) return;
    if (g_rec_file) {
        uint8_t h[8];
        put32(h, m.NumFrames);
        put32(h + 4, (uint32_t)packet.size());
        fwrite(h, 1, 8, g_rec_file);
        fwrite(packet.data(), 1, packet.size(), g_rec_file);
        fflush(g_rec_file);
    }
    netsync_send_ghost(packet);
    if (g_trace)
        fprintf(stderr, "[coop] frame %u: Link %zu primitives, %zu vertices, %zu bytes, scene %d room %d\n",
                m.NumFrames, g3.GhostDone.Prims.size(), g3.GhostDone.Verts.size(), packet.size(), scene, room);
}

void coop_status(CoopStatus &s) {
    s = CoopStatus();
    s.on = coop_on();
    s.in_place = place(s.scene, s.room);
    if (g_other.ns) {
        s.other.name = g_other.from;
        s.other.scene = g_other.scene;
        s.other.room = g_other.room;
        s.other.seconds = (SDL_GetTicksNS() - g_other.ns) / 1e9f;
        s.other.here = s.in_place && ghost_here(s.scene, s.room);
    } else {
        s.other.seconds = -1;
    }
}

}  // namespace rt

// NNS_G3dDraw(render object), wrapped. Link's models: marked off in the FIFO (recorded);
// after the first of them in a frame, the other Link, if he is here.
extern "C" void rt_g3d_draw(CPU *cpu, RFunc orig) {
    using namespace rt;
    if (!M->GPU.GPU3D.GhostRec || !is_link_model(cpu->r[0])) {
        orig(cpu);
        return;
    }
    uint32_t args[4] = {cpu->r[0], cpu->r[1], cpu->r[2], cpu->r[3]}, lr = cpu->r[14];
    settle_gx(cpu);
    g_cams[++g_tag & 15] = camera_now();
    marker(cpu, GPU3D::GhostBegin, g_tag);
    for (int i = 0; i < 4; i++) cpu->r[i] = args[i];
    cpu->r[14] = lr;
    orig(cpu);
    settle_gx(cpu);
    marker(cpu, GPU3D::GhostEnd, g_tag);
    g_recorded_draws++;
    int scene, room;
    if (g_drawn_frame != M->NumFrames && place(scene, room) && ghost_here(scene, room)) {
        g_drawn_frame = M->NumFrames;
        draw_ghost(cpu);
    }
    if (g_trace && (g_recorded_draws % 60) == 1)
        fprintf(stderr, "[coop] Link's model %08x drawn from %08x (frame %u)\n", args[0], lr, M->NumFrames);
}
