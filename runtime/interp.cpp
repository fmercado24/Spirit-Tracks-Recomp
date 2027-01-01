// Frame interpolation.
//
// Spirit Tracks sends a new 3D scene every other DS frame (30 per second; the 2D, at 60).
// Each new scene is kept here (its polygons and vertices, as melonDS hands them to the
// renderer), and the frames between it and the previous one are drawn with the 3D part
// of the way: at 60 fps with the DS's own pace, more with fps_limit over 60 (frontend.cpp
// shows frames between the emulated ones). The cost is up to one emulated frame (16.7 ms)
// of delay on the 3D, which reaches each new scene once the next arrives.
//
// melonDS keeps, for this, every clip matrix the game sent vertices with, and each
// polygon's vertices as they were sent: model position and matrix, before clipping
// (GPU3D::LogMatrices, patches/melonDS-port.patch). The same model sent again has its
// vertices at the same model positions, with another matrix if the camera or the model
// moved. So each matrix of the new scene is matched with the one it was in the previous
// scene (match_matrices), and where each vertex was follows exactly (reproject): the
// scenery as the camera moves, a model that moves or turns, a character's limbs. On the
// way, each polygon is worked out anew from its vertices as sent, part of the way in clip
// coordinates: culled as it faces then, clipped by the screen's edges and put on the
// screen as melonDS does (rebuild). What comes into view at the screen's edges, or turns
// towards the camera, shows just as it would; and the previous scene's polygons the game
// does not send again (faces that turned away, what left the screen) still show on the
// way, until they turn away or leave.
//
// What has no matrix matched (something new, a model the game moves otherwise) goes the
// older way: its polygons are paired with the previous scene's (the same attributes,
// texture and number of vertices, close in the order the game sent them, and close on
// screen) and every paired vertex goes from where it was to where it is on the screen
// (position, depth and W). A polygon clipped differently (another number of vertices)
// moves with the nearest paired vertices around it (the rest of its model, the ground
// around), and its depth changes as theirs did; one with nothing paired near (something
// new) moves and changes its depth as its region of the screen did. A pair whose
// corners' places in the texture disagree is two polygons (alike leaves of a palm), not
// one. A small model that turns fast (a character turning round: many faces without a
// pair, those with one going each its own way) keeps its new shape and only moves on the
// way, as one. A scene with little in common with the previous one (a cut, a camera jump,
// games that alternate the 3D between the screens) is shown as the game drew it, and so
// is everything the game did not draw at 30 fps (menus, the 2D).
//
// Against tears while the camera moves, on that older way: how the picture moved is
// measured region by region (4x4), each region taking the movement most of its polygons
// bear out, near the one it had before (runs of alike polygons paired one off, a wall's
// blocks or a cliff's rows, and polygons coming into view at the screen's edge mislead
// the first measure); each polygon goes by the regions' movements blended at where it is
// (a zoom moves every place differently); and corners that polygons share (one place,
// one depth) are given one movement and one change of depth, so neighbours paired in
// different ways do not open cracks between them or come out in front of each other.
// Corners clipping made on the screen's edges slide along them without leaving them, and
// take the depth (and, for a polygon nearly gone off the screen, the texture place) of
// the surface's point under them (DepthPlane): a path lies just over the ground, and the
// ground cut by the screen's edges must come nearer as the path does, or the path sinks
// under it on the way.
//
// Only the compute renderer draws these frames: melonDS's ComputeRenderer::RenderExtraFrame
// (patches/melonDS-port.patch) draws a polygon list into textures of its own, so the
// frame's own 3D (and the display capture's) stay as they are, and the compositor puts it
// together with the 2D on show into a third output, which video.cpp then shows.

#include "interp.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

#include "GPU.h"
#include "GPU3D.h"
#include "GPU3D_Compute.h"
#include "OpenGLSupport.h"
#include "config.h"
#include "machine.h"

namespace rt {
namespace {

using melonDS::Polygon;
using melonDS::Vertex;

constexpr long kMaxEdits = 600;       // polygons added and dropped beyond which it is another scene
constexpr int kAlong = 10 * 16;       // the most a vertex of a pair moves otherwise than its region...
constexpr int kLoose = 3 * 16;        // ...and on average, for pairs out of the game's order
constexpr int kMaxMove = 48 * 16;     // the most a paired vertex (or a matrix's, on average) moves between scenes (1/16 pixels)
constexpr int kTight = 4 * 16;        // how near a region's movement must take a polygon to an alike one
constexpr size_t kMaxCand = 12;       // movements a region weighs
constexpr int kNearVertex = 24 * 16;  // how near a paired vertex must be to lend its movement
constexpr int kDonors = 5;            // paired vertices whose movement an unpaired one takes
constexpr long kNearPolys = 32;       // looked for among this many polygons before and after
constexpr int kMesh = 96 * 16;        // the widest and tallest a model that keeps its shape on the way is
constexpr uint32_t kMaxGap = 4;       // emulated frames between scenes beyond which nothing is in between

struct Poly {
    Polygon p;          // Vertices point into v
    Vertex v[10];
    uint64_t sig;       // what a pair must have in common
    uint64_t kind;      // the same but the number of vertices (clipping changes it)
    bool clipped;       // some vertex made by clipping: the first vertex may differ between scenes
    // where each vertex was in the previous scene (paired) or is taken to have been (moved
    // with its neighbours)
    bool has_prev, has_depth;
    uint8_t how;        // kUnplaced... below: how its previous place was found
    int32_t prev_hx[10], prev_hy[10];   // HiresPosition
    int32_t prev_fx[10], prev_fy[10];   // FinalPosition
    int32_t prev_z[10], prev_w[10];     // Position[2], Position[3] (with has_depth)
    int16_t prev_tc[10][2];             // TexCoords, FinalColor (with has_depth): where clipping
    int32_t prev_col[10][3];            // cuts an edge, these change along with the position
    long pair;          // the polygon of the previous scene it was paired with (-1: none)
    // Its vertices as the game sent them (p.Sent: before clipping), each with the clip
    // matrix it was sent with (Scene::mtx; ~0u: not known). With sent_way, where each was
    // in the previous scene (clip coordinates: Position), its colour (Color) and texture
    // place then: the polygon is worked out anew (clipped, put on the screen) on the way.
    uint32_t sent_mtx[4];
    bool sent_way;
    int32_t sent_pos[4][4], sent_col[4][3];
    int16_t sent_tc[4][2];
    uint8_t sent_alpha;   // its polygon's alpha then (Attr bits 16-20)
};

enum : uint8_t { kUnplaced, kPairedInOrder, kPairedLoose, kMovedClipped, kMovedNear, kKeptShape };   // Poly::how

struct Scene {
    std::vector<Poly> polys;   // in the order the game sent them
    std::vector<int> order;    // indices into polys, in the order melonDS draws them
    uint32_t frame = 0;        // the emulated frame it arrived on
    bool usable = false;       // paired well enough with the previous scene
    bool valid = false;
    bool has_motion = false;   // how the picture moved since the previous scene, region by region
    int32_t mdx[16], mdy[16];
    int32_t gdx, gdy;          // and as a whole
    std::vector<std::array<int32_t, 16>> mtx;   // the clip matrices its vertices were sent with (alike ones once)
    std::vector<int32_t> mtx_prev;              // for each, the previous scene's it was (-1: not found)
    // the previous scene's polygons not sent again, on their way (reproject): each drawn
    // after the polygon at that place in order (-1: before all)
    std::vector<std::pair<long, Poly>> gone;
};

Scene g_scenes[2];
Scene *g_prev = &g_scenes[0], *g_cur = &g_scenes[1];
uint64_t g_hash;
bool g_extra;                   // the last prepared image is the extra output
uint32_t g_drawn_frame = ~0u;   // what the extra output holds now
float g_drawn_t = -1;

std::vector<Polygon> g_out;
std::vector<Vertex> g_out_verts;
std::vector<Polygon *> g_list;

InterpStats g_stats;        // the main thread's
InterpStats g_pair_stats;   // the pairing's (its thread), added to g_stats once it is over
std::atomic<uint64_t> g_pair_ns;   // how long the last pairing took, from its scene taken in

uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; }

// Everything about the scene the renderer draws: any change makes it a new scene.
uint64_t scene_hash(const melonDS::GPU3D &g3) {
    uint64_t h = mix(1469598103934665603ull, g3.RenderNumPolygons);
    for (uint32_t i = 0; i < g3.RenderNumPolygons; i++) {
        const Polygon *p = g3.RenderPolygonRAM[i];
        h = mix(h, p->NumVertices | (uint64_t)p->Attr << 8);
        h = mix(h, p->TexParam ^ (uint64_t)p->TexPalette << 32);
        for (uint32_t v = 0; v < p->NumVertices; v++) {
            const Vertex *x = p->Vertices[v];
            h = mix(h, (uint32_t)x->HiresPosition[0] | (uint64_t)(uint32_t)x->HiresPosition[1] << 16 |
                           (uint64_t)(uint32_t)p->FinalZ[v] << 32);
            h = mix(h, (uint32_t)x->FinalColor[0] | (uint64_t)x->FinalColor[1] << 10 | (uint64_t)x->FinalColor[2] << 20 |
                           (uint64_t)(uint16_t)x->TexCoords[0] << 32 | (uint64_t)(uint16_t)x->TexCoords[1] << 48);
        }
    }
    return h;
}

void take(Scene &s, const melonDS::GPU3D &g3, uint32_t frame) {
    uint32_t n = g3.RenderNumPolygons;
    // the matrices, alike ones once (the game loads the camera's again for each part of the
    // scenery): ids, for each logged, its place in s.mtx
    std::vector<uint32_t> ids(g3.RenderMtxLog.size());
    {
        s.mtx.clear();
        std::unordered_map<uint64_t, std::vector<uint32_t>> seen;
        for (size_t i = 0; i < ids.size(); i++) {
            const std::array<int32_t, 16> &m = g3.RenderMtxLog[i];
            uint64_t h = 1469598103934665603ull;
            for (int32_t x : m) h = mix(h, (uint32_t)x);
            std::vector<uint32_t> &same = seen[h];
            uint32_t at = ~0u;
            for (uint32_t k : same)
                if (s.mtx[k] == m) at = k;
            if (at == ~0u) at = (uint32_t)s.mtx.size(), s.mtx.push_back(m), same.push_back(at);
            ids[i] = at;
        }
        s.mtx_prev.assign(s.mtx.size(), -1);
    }
    // the order the game sent them in is their place in melonDS's polygon RAM
    std::vector<std::pair<const Polygon *, int>> sent(n);
    for (uint32_t i = 0; i < n; i++) sent[i] = {g3.RenderPolygonRAM[i], (int)i};
    std::sort(sent.begin(), sent.end());
    s.polys.resize(n);
    s.order.resize(n);
    for (uint32_t k = 0; k < n; k++) {
        const Polygon *src = sent[k].first;
        Poly &d = s.polys[k];
        d.p = *src;
        d.clipped = false;
        for (uint32_t v = 0; v < src->NumVertices && v < 10; v++) {
            d.v[v] = *src->Vertices[v];
            d.p.Vertices[v] = &d.v[v];
            d.clipped |= d.v[v].Clipped;
        }
        // not the alpha (fades) nor the polygon ID (the game hands them out anew every scene)
        d.kind = mix(mix(mix(1469598103934665603ull, d.p.Attr & ~0x3F1F0000u), d.p.TexParam),
                     d.p.TexPalette | (uint64_t)d.p.IsShadowMask << 40 | (uint64_t)d.p.FacingView << 41);
        d.sig = mix(d.kind, d.p.NumVertices);
        d.has_prev = d.has_depth = false;
        d.how = kUnplaced;
        d.pair = -1;
        d.sent_way = false;
        if (d.p.NumSent > 4) d.p.NumSent = 0;
        for (uint32_t v = 0; v < d.p.NumSent; v++) {
            uint32_t id = d.p.Sent[v].MtxId;
            d.sent_mtx[v] = id < ids.size() ? ids[id] : ~0u;
        }
        s.order[sent[k].second] = (int)k;
    }
    s.frame = frame;
    s.valid = true;
    s.usable = false;
    s.has_motion = false;
    s.gone.clear();
}

// The longest common subsequence of two lists (Myers' O((N+M)D) diff), items i of the
// first and j of the second being alike when eq(i, j): for each item of the second, the
// one of the first it lines up with, or -1. False when more than max_d items differ.
// align's steps, kept between calls (up to kMaxEdits, a few megabytes, written every
// scene); only the pairing's thread uses it, and it is gone at exit after that is joined
std::vector<long> g_align_trace;

template <class Eq>
bool align(long n, long m, Eq eq, long max_d, std::vector<long> &with) {
    with.assign((size_t)m, -1);
    std::vector<long> v(2 * (size_t)max_d + 3, 0);
    long o = max_d + 1;                        // v[o + k]: the furthest x on diagonal k
    // v[k - d - 1 .. k + d + 1] before step d, one after the other from d * (d + 2) on
    std::vector<long> &trace = g_align_trace;
    for (long d = 0; d <= max_d; d++) {
        size_t base = (size_t)(d * (d + 2));
        if (trace.size() < base + 2 * (size_t)d + 3) trace.resize(base + 2 * (size_t)d + 3 + 4096);
        std::copy(v.begin() + (o - d - 1), v.begin() + (o + d + 2), trace.begin() + (long)base);
        for (long k = -d; k <= d; k += 2) {
            long x = (k == -d || (k != d && v[o + k - 1] < v[o + k + 1])) ? v[o + k + 1] : v[o + k - 1] + 1;
            long y = x - k;
            while (x < n && y < m && eq(x, y)) x++, y++;
            v[o + k] = x;
            if (x < n || y < m) continue;
            // back from the end, step by step
            long px = n, py = m;
            for (long e = d; e >= 0; e--) {
                const long *t = trace.data() + e * (e + 2);
                auto at = [&](long kk) { return t[kk + e + 1]; };
                long kk = px - py;
                long prev_k = (kk == -e || (kk != e && at(kk - 1) < at(kk + 1))) ? kk + 1 : kk - 1;
                long prev_x = e ? at(prev_k) : 0, prev_y = e ? prev_x - prev_k : 0;
                while (px > prev_x && py > prev_y) with[(size_t)--py] = --px;
                px = prev_x, py = prev_y;
            }
            return true;
        }
    }
    return false;
}

// How the picture moved between two scenes, region by region (4 x 4 over the screen):
// the median movement of the polygons there, or of all where a region has few.
struct Motion {
    int32_t dx[16], dy[16];
    static int region(const Poly &c) {
        int x = 0, y = 0, n = (int)c.p.NumVertices;
        for (int v = 0; v < n; v++) x += c.v[v].FinalPosition[0], y += c.v[v].FinalPosition[1];
        return std::clamp(x / n / 64, 0, 3) + 4 * std::clamp(y / n / 48, 0, 3);
    }
    // at c's middle: bilinear between the regions' middles (32 + 64 i, 24 + 48 j)
    void at(const Poly &c, int32_t &mx, int32_t &my) const {
        int x = 0, y = 0, n = (int)c.p.NumVertices;
        for (int v = 0; v < n; v++) x += c.v[v].FinalPosition[0], y += c.v[v].FinalPosition[1];
        float fx = std::clamp((x / (float)n - 32) / 64, 0.0f, 3.0f), fy = std::clamp((y / (float)n - 24) / 48, 0.0f, 3.0f);
        int i = std::min((int)fx, 2), j = std::min((int)fy, 2);
        float u = fx - i, w = fy - j;
        auto blend = [&](const int32_t *d) {
            float top = d[i + 4 * j] * (1 - u) + d[i + 1 + 4 * j] * u;
            float bottom = d[i + 4 * (j + 1)] * (1 - u) + d[i + 1 + 4 * (j + 1)] * u;
            return (int32_t)std::lround(top * (1 - w) + bottom * w);
        };
        mx = blend(dx), my = blend(dy);
    }
};

int32_t median(std::vector<int32_t> &v) {
    std::nth_element(v.begin(), v.begin() + (ptrdiff_t)(v.size() / 2), v.end());
    return v[v.size() / 2];
}

// A polygon's area on screen in square pixels (at least 1): what it weighs in a region
int64_t weight(const Poly &c) {
    int64_t area = 0;
    for (uint32_t v = 0, n = c.p.NumVertices; v < n; v++) {
        const Vertex &a = c.v[v], &b = c.v[(v + 1) % n];
        area += (int64_t)a.FinalPosition[0] * b.FinalPosition[1] - (int64_t)b.FinalPosition[0] * a.FinalPosition[1];
    }
    return std::max<int64_t>(1, std::abs(area) / 2);
}

// value, weight
int32_t weighted_median(std::vector<std::pair<int32_t, int64_t>> &v) {
    std::sort(v.begin(), v.end());
    int64_t total = 0, run = 0;
    for (auto &e : v) total += e.second;
    for (auto &e : v)
        if ((run += e.second) * 2 >= total) return e.first;
    return v.back().first;
}

// Which of the screen's edges a vertex lies on (left, right, top, bottom).
int edges(const Vertex &v) {
    return (v.HiresPosition[0] == 0) | (v.HiresPosition[0] == 256 * 16) << 1 | (v.HiresPosition[1] == 0) << 2 |
           (v.HiresPosition[1] == 192 * 16) << 3;
}

// A quarter of the texture of c along S (k 0) or T (k 1), in texture coordinates (1/16 texel)
int32_t quarter(const Poly &c, int k) { return (8 << ((c.p.TexParam >> (20 + 3 * k)) & 7)) * 16 / 4; }

// The most any vertex of c moved otherwise than (mx, my) since p, p's list of vertices
// turned by the best of rot (clipped polygons may start elsewhere); also the average. The
// best turn lines up the most vertices of their own (not made by clipping) in both: one
// that lined up every vertex with one clipping made would cost nothing, and leave the
// polygon's own corners without their place and depth before.
// Vertices made by clipping lie on the screen's edges and slide along them as the picture
// moves: they only have to be near (kMaxMove), and on the same edge if both are on one. A
// polygon that starts to go off the screen has its corner inside before and on the edge
// now (or the other way round): that corner must have crossed the edge.
// A model's own corners keep their places in its texture, or all go the same way (a
// texture that scrolls): corners whose places moved over a quarter of the texture, one
// otherwise than another, or the only one, are another polygon's. Alike polygons close
// together, whose number of corners clipping changed (a palm's leaves at the screen's
// edge), are lined up one with the other, and one comes out in front of the other on
// the way. Not for textures placed by the normals or the position (shiny things): those
// places change as the model turns.
int residual(const Poly &c, const Poly &p, int32_t mx, int32_t my, uint32_t &rot, int &average) {
    uint32_t n = c.p.NumVertices, rots = (c.clipped || p.clipped) ? n : 1;
    bool placed = ((c.p.TexParam >> 26) & 7) && (c.p.TexParam >> 30) < 2;
    int32_t qs = quarter(c, 0), qt = quarter(c, 1);
    int best = 1 << 30, best_total = 1 << 30, best_own = -1;
    for (uint32_t r = 0; r < rots; r++) {
        int largest = 0, total = 0, own = 0;
        int32_t ts = 0, tt = 0;   // how the first own corner's place in the texture moved
        bool torn = false;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &a = c.v[v], &b = p.v[(v + r) % n];
            int32_t ex = a.HiresPosition[0] - b.HiresPosition[0], ey = a.HiresPosition[1] - b.HiresPosition[1];
            if (a.Clipped || b.Clipped) {
                int d = std::abs(ex) + std::abs(ey), ea = edges(a), eb = edges(b);
                bool bad = d > kMaxMove || (ea && eb && !(ea & eb));
                if (!bad && !ea != !eb) {
                    // one on an edge and the other not: that one crossed the edge as the
                    // polygon moved (brought into the other scene, it is beyond the edge
                    // or about on it)
                    int32_t qx = ea ? b.HiresPosition[0] + mx : a.HiresPosition[0] - mx;
                    int32_t qy = ea ? b.HiresPosition[1] + my : a.HiresPosition[1] - my;
                    int e = ea | eb, inside = 1 << 30;
                    if (e & 1) inside = std::min(inside, qx);
                    if (e & 2) inside = std::min(inside, 256 * 16 - qx);
                    if (e & 4) inside = std::min(inside, qy);
                    if (e & 8) inside = std::min(inside, 192 * 16 - qy);
                    bad = inside > kTight;
                }
                if (bad) largest = 1 << 29;
                total += d / 4;
                continue;
            }
            int d = std::abs(ex - mx) + std::abs(ey - my);
            largest = std::max(largest, d);
            total += d;
            int32_t ds = a.TexCoords[0] - b.TexCoords[0], dt = a.TexCoords[1] - b.TexCoords[1];
            if (!own) ts = ds, tt = dt;
            else if (std::abs(ds - ts) > qs || std::abs(dt - tt) > qt) torn = true;
            own++;
        }
        if (placed && (torn || (own == 1 && (std::abs(ts) > qs || std::abs(tt) > qt)))) largest = 1 << 29;
        bool fits = largest <= kAlong, best_fits = best <= kAlong;
        if (fits != best_fits ? fits
                              : own != best_own ? own > best_own : largest < best || (largest == best && total < best_total))
            best = largest, best_total = total, best_own = own, rot = r;
    }
    average = best_total / (int)n;
    return best;
}

// What the pairing looks at most, packed: a Poly is over a kilobyte, and the lining up
// (align) and the search for alike polygons read polygons all over both scenes.
struct Brief {
    uint64_t sig;
    int32_t x, y;   // its first vertex's HiresPosition
    bool whole;     // some vertex, and none made by clipping
};

std::vector<Brief> briefs(const Scene &s) {
    std::vector<Brief> out(s.polys.size());
    for (size_t i = 0; i < out.size(); i++) {
        const Poly &p = s.polys[i];
        out[i] = {p.sig, p.v[0].HiresPosition[0], p.v[0].HiresPosition[1], !p.clipped && p.p.NumVertices > 0};
    }
    return out;
}

// A quick "more than bound" for residual(c, p, mx, my): where neither has a vertex made by
// clipping, they are lined up as they are, and the first vertex alone moving otherwise by
// more than bound is enough. False says nothing.
bool far_apart(const Brief &c, const Brief &p, int32_t mx, int32_t my, int bound) {
    return c.whole && p.whole && std::abs(c.x - p.x - mx) + std::abs(c.y - p.y - my) > bound;
}

// How deep a polygon's surface lies all over the screen in the current scene, and which
// place of its texture is where: z/w, 1/w and the texture coordinates over w go linearly
// across the picture of a flat polygon (fitted to its corners).
// A corner that slides along the screen's edge (made by clipping) is another point of the
// surface in each scene: while the polygon moved (mx, my), it moved only along the edge,
// so the point under it at the start is the one now as far from it as the edge held it
// back, and that point was as deep as it is now less the polygon's change of depth. Taken
// as deep as the corner is now, a big floor polygon cut by the edge does not come nearer
// as the floor around it does, and a path drawn just over it sinks under it on the way.
struct DepthPlane {
    bool ok = false, flat = false;                 // flat: the texture lies on the plane (a quad's may bend)
    double ox = 0, oy = 0, f[3] = {}, g[3] = {};   // z/w and 1/w = [0] x + [1] y + [2], in pixels from (ox, oy)
    double h[2][3] = {};                           // and s/w, t/w

    explicit DepthPlane(const Poly &c) {
        uint32_t n = c.p.NumVertices;
        if (n < 3 || n > 10) return;
        ox = c.v[0].HiresPosition[0] / 16.0, oy = c.v[0].HiresPosition[1] / 16.0;
        double m[3][3] = {}, bf[3] = {}, bg[3] = {}, bh[2][3] = {};
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &a = c.v[v];
            if (a.Position[3] <= 0) return;
            double r[3] = {a.HiresPosition[0] / 16.0 - ox, a.HiresPosition[1] / 16.0 - oy, 1.0};
            double fv = (double)a.Position[2] / a.Position[3], gv = 1.0 / a.Position[3];
            for (int i = 0; i < 3; i++) {
                for (int k = 0; k < 3; k++) m[i][k] += r[i] * r[k];
                bf[i] += r[i] * fv, bg[i] += r[i] * gv;
                for (int k = 0; k < 2; k++) bh[k][i] += r[i] * a.TexCoords[k] * gv;
            }
        }
        auto det3 = [](const double (&a)[3][3]) {
            return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                   a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        };
        double d = det3(m);
        if (d < 1.0) return;   // seen edge-on (under about a square pixel)
        for (int i = 0; i < 3; i++) {
            double mf[3][3], mg[3][3], mh[2][3][3];
            for (int r = 0; r < 3; r++)
                for (int k = 0; k < 3; k++) {
                    mf[r][k] = k == i ? bf[r] : m[r][k], mg[r][k] = k == i ? bg[r] : m[r][k];
                    for (int q = 0; q < 2; q++) mh[q][r][k] = k == i ? bh[q][r] : m[r][k];
                }
            f[i] = det3(mf) / d, g[i] = det3(mg) / d;
            for (int q = 0; q < 2; q++) h[q][i] = det3(mh[q]) / d;
        }
        ok = flat = true;
        for (uint32_t v = 0; v < n; v++) {   // every corner's texture place within a texel of the plane's
            const Vertex &a = c.v[v];
            double x = a.HiresPosition[0] / 16.0 - ox, y = a.HiresPosition[1] / 16.0 - oy, gv = g[0] * x + g[1] * y + g[2];
            for (int q = 0; q < 2 && gv > 0; q++)
                if (std::abs((h[q][0] * x + h[q][1] * y + h[q][2]) / gv - a.TexCoords[q]) > 16) flat = false;
            if (gv <= 0) flat = false;
        }
    }

    // (Position[2], Position[3]) of the surface at a's place moved by (mx, my) (1/16
    // pixels), and its TexCoords (tc); a's own where that is not sound. From a's own, by
    // how they go across the polygon: one not quite flat (a cloth, a quad bent a little)
    // lies off the fitted plane at its corners.
    void at(const Vertex &a, int32_t mx, int32_t my, int32_t &z, int32_t &w, int32_t *tc) const {
        z = a.Position[2], w = a.Position[3], tc[0] = a.TexCoords[0], tc[1] = a.TexCoords[1];
        if (!ok || (!mx && !my) || w <= 0) return;
        double px = mx / 16.0, py = my / 16.0;
        double gv = 1.0 / w + g[0] * px + g[1] * py;
        if (gv <= 0) return;
        double wv = 1.0 / gv, zv = ((double)z / w + f[0] * px + f[1] * py) * wv;
        // a few pixels away on a surface not seen edge-on: not far from a's own
        if (std::abs(wv - w) > std::abs((double)w) / 4 + 16 || std::abs(zv - z) > std::abs((double)w) / 4 + 16) return;
        z = (int32_t)std::lround(zv), w = (int32_t)std::lround(wv);
        for (int k = 0; k < 2 && flat; k++) {
            double sv = ((double)a.TexCoords[k] / a.Position[3] + h[k][0] * px + h[k][1] * py) * wv;
            if (std::abs(sv) < 32767) tc[k] = (int32_t)std::lround(sv);
        }
    }
};

// The texture place of a corner of c on the screen's edge at the start: the surface's
// point under it (tc, from DepthPlane) where the polygon went further away from that edge
// than any of its own corners lies from it now (hx, hy: how far the edge held the corner
// back; across the edge only, as sliding along it is no holding back: a palm's trunk cut
// by the side edge, its texture a narrow strip, takes texels beyond the strip from the
// plane). Its place now would squeeze what showed of the texture before into the sliver
// left on the screen (the band of a tapestry the top edge cuts). Else its place now: the
// fitted plane goes by the polygon's corners, and a movement or a bend a little off shows
// as a texel too many or too few along the edge. Kept within the texture its corners span
// (and its pair's, p): a polygon not yet on the edge at the start (the whole of a trunk's
// face in view) has no surface there, and the plane goes on into texels beyond it.
void edge_texture(const Poly &c, const Poly *p, const Vertex &a, int32_t hx, int32_t hy, int32_t *tc) {
    int e = edges(a);
    int32_t rx = 0, ry = 0;   // how far its own corners reach into the screen from the edge
    for (uint32_t v = 0; v < c.p.NumVertices; v++) {
        const Vertex &b = c.v[v];
        if (b.Clipped) continue;
        if (e & 1) rx = std::max(rx, b.HiresPosition[0]);
        if (e & 2) rx = std::max(rx, 256 * 16 - b.HiresPosition[0]);
        if (e & 4) ry = std::max(ry, b.HiresPosition[1]);
        if (e & 8) ry = std::max(ry, 192 * 16 - b.HiresPosition[1]);
    }
    bool gone_x = (e & 3) && std::abs(hx) > rx, gone_y = (e & 12) && std::abs(hy) > ry;
    if (!gone_x && !gone_y) {
        tc[0] = a.TexCoords[0], tc[1] = a.TexCoords[1];
        return;
    }
    for (int k = 0; k < 2; k++) {
        int32_t lo = INT32_MAX, hi = INT32_MIN;
        for (const Poly *q : {&c, p})
            for (uint32_t v = 0; q && v < q->p.NumVertices; v++)
                lo = std::min(lo, (int32_t)q->v[v].TexCoords[k]), hi = std::max(hi, (int32_t)q->v[v].TexCoords[k]);
        tc[k] = std::clamp(tc[k], lo, hi);
    }
}

// A polygon without a pair, moved by (dx, dy) since the previous scene: where it was taken
// to be. Vertices on the screen's edges (most of them put there by clipping) stay there
// (else the screen's edge shows a gap while it moves), sliding along. With dz, dw, its
// depth changed so too (as the paired polygons around it did): a polygon that took its
// place from its neighbours but kept the new scene's depth comes out in front of, or
// behind, what lies close over it on the way (a light over the floor, a shadow).
void set_moved(Poly &c, const int32_t *dx, const int32_t *dy, const int32_t *dz = nullptr, const int32_t *dw = nullptr) {
    DepthPlane plane(c);
    for (uint32_t v = 0; v < c.p.NumVertices; v++) {
        const Vertex &a = c.v[v];
        int e = edges(a);
        int32_t mx = (e & 3) ? 0 : dx[v], my = (e & 12) ? 0 : dy[v];
        c.prev_hx[v] = a.HiresPosition[0] - mx;
        c.prev_hy[v] = a.HiresPosition[1] - my;
        c.prev_fx[v] = a.FinalPosition[0] - (mx >> 4);
        c.prev_fy[v] = a.FinalPosition[1] - (my >> 4);
        if (!dz) continue;
        int32_t z, w, tc[2];   // the surface's point under it at the start (DepthPlane)
        plane.at(a, dx[v] - mx, dy[v] - my, z, w, tc);
        edge_texture(c, nullptr, a, dx[v] - mx, dy[v] - my, tc);
        c.prev_z[v] = z - dz[v];
        c.prev_w[v] = w - dw[v];
        c.prev_tc[v][0] = tc[0];
        c.prev_tc[v][1] = tc[1];
        for (int k = 0; k < 3; k++) c.prev_col[v][k] = a.FinalColor[k];
    }
    c.has_prev = true;
    c.has_depth = dz != nullptr;
}

// Where a polygon's corner is (on screen, and its depth): the same for polygons that share it
uint64_t corner(const Poly &c, uint32_t v) {
    const Vertex &x = c.v[v];
    return (uint64_t)(uint32_t)(x.HiresPosition[0] & 0x1FFF) | (uint64_t)(uint32_t)(x.HiresPosition[1] & 0xFFF) << 13 |
           (uint64_t)((c.p.FinalZ[v] >> 12) & 0xFFF) << 25;
}

// The meshes of a scene, polygons joined by corners they share (not those clipping made,
// on the screen's edges): for each polygon, the first polygon of its mesh
std::vector<long> meshes(const Scene &s) {
    long n = (long)s.polys.size();
    std::vector<long> up((size_t)n);
    for (long j = 0; j < n; j++) up[j] = j;
    auto root = [&](long j) {
        while (up[j] != j) j = up[j] = up[up[j]];
        return j;
    };
    // the corners by place (sorted, not in a map: thousands of them every scene); those
    // alike join their polygons. Each mesh ends up under its first polygon, whatever the order.
    std::vector<std::pair<uint64_t, long>> corners;
    corners.reserve((size_t)n * 4);
    for (long j = 0; j < n; j++) {
        const Poly &c = s.polys[j];
        if (c.p.NumVertices < 3 || c.p.NumVertices > 10) continue;
        for (uint32_t v = 0; v < c.p.NumVertices; v++)
            if (!c.v[v].Clipped) corners.push_back({corner(c, v), j});
    }
    std::sort(corners.begin(), corners.end());
    for (size_t i = 1; i < corners.size(); i++) {
        if (corners[i].first != corners[i - 1].first) continue;
        long a = root(corners[i].second), b = root(corners[i - 1].second);
        up[std::max(a, b)] = std::min(a, b);
    }
    for (long j = 0; j < n; j++) up[j] = root(j);
    return up;
}

// Corners that two or more polygons share (the same place on screen and the same depth:
// the vertex of an edge they have in common) move as one, the way the most trusted of
// them moved: a pair's own vertex before one clipping made, and either before one moved
// with its neighbours; the median of those. Else the shared edge opens on the way (a
// black crack across the picture) and a polygon stretches between its rightly and
// wrongly placed corners. Their depth changes as one too, or a polygon whose corner kept
// the new scene's depth comes out in front of the one over it along their edge.
void weld(Scene &s) {
    struct Corner {
        uint64_t key;
        int poly, vert, trust;
        int32_t dx, dy, dz, dw;
    };
    // by place: sorted (keeping the order they come in), not in a map of thousands of lists
    std::vector<Corner> at;
    at.reserve(s.polys.size() * 4);
    for (int j = 0; j < (int)s.polys.size(); j++) {
        const Poly &c = s.polys[j];
        if (!c.has_prev) continue;
        for (uint32_t v = 0; v < c.p.NumVertices && v < 10; v++) {
            const Vertex &x = c.v[v];
            int trust = c.how > kPairedLoose ? 0 : x.Clipped ? 1 : 2;
            at.push_back({corner(c, v), j, (int)v, trust, x.HiresPosition[0] - c.prev_hx[v], x.HiresPosition[1] - c.prev_hy[v],
                          c.has_depth ? x.Position[2] - c.prev_z[v] : 0, c.has_depth ? x.Position[3] - c.prev_w[v] : 0});
        }
    }
    std::stable_sort(at.begin(), at.end(), [](const Corner &a, const Corner &b) { return a.key < b.key; });
    std::vector<int32_t> xs, ys, zs, ws;
    for (size_t g0 = 0, g1; g0 < at.size(); g0 = g1) {
        for (g1 = g0 + 1; g1 < at.size() && at[g1].key == at[g0].key;) g1++;
        if (g1 - g0 < 2) continue;
        const Corner *g = at.data() + g0, *g_end = at.data() + g1;
        int best = 0;
        for (const Corner *k = g; k < g_end; k++) best = std::max(best, k->trust);
        xs.clear(), ys.clear(), zs.clear(), ws.clear();
        for (const Corner *k = g; k < g_end; k++)
            if (k->trust == best) {
                xs.push_back(k->dx), ys.push_back(k->dy);
                if (s.polys[k->poly].has_depth) zs.push_back(k->dz), ws.push_back(k->dw);
            }
        int32_t dx = median(xs), dy = median(ys);
        // and as deep: one corner's depth before is the other's. Not on the screen's edge:
        // there each slides over its own surface (DepthPlane), and beyond the edge the
        // surfaces part (a wall and a curtain before it, the sides of a pillar).
        bool deep = !zs.empty() && !edges(s.polys[g[0].poly].v[g[0].vert]);
        int32_t dz = deep ? median(zs) : 0, dw = deep ? median(ws) : 0;
        for (size_t q = g0; q < g1; q++) {
            const Corner &k = at[q];
            Poly &c = s.polys[k.poly];
            const Vertex &x = c.v[k.vert];
            if (deep && c.has_depth) {
                c.prev_z[k.vert] = x.Position[2] - dz;
                c.prev_w[k.vert] = x.Position[3] - dw;
            }
            // A corner clipping made stays on the screen's edge, and only slides along it with
            // the others: where a polygon's own corner lies just on the edge (a wall's top
            // edge on the screen's) and moves off it, the surface beyond it (the top of the
            // wall, cut by the edge) spans the way between them. Taken off the edge too, it
            // shrinks to a line, and what it covered shows black.
            int e = x.Clipped ? edges(x) : 0;
            int32_t mx = (e & 3) ? k.dx : dx, my = (e & 12) ? k.dy : dy;
            if (k.dx == mx && k.dy == my) continue;
            c.prev_hx[k.vert] = x.HiresPosition[0] - mx;
            c.prev_hy[k.vert] = x.HiresPosition[1] - my;
            c.prev_fx[k.vert] = x.FinalPosition[0] - (mx >> 4);
            c.prev_fy[k.vert] = x.FinalPosition[1] - (my >> 4);
        }
    }
}

// Pairs each polygon of cur with the one of prev it was. The game sends its models in the
// same order scene after scene, so the two lists are lined up (align); but culling adds
// and drops polygons, among runs of alike ones (floor tiles) any lining up fits, models
// drawn back to front change places, and small triangles lie closer together than the
// picture moves. So: a first lining up by signature alone gives how the picture moved,
// region by region (Motion); the second lines up only polygons that moved about that
// much (kAlong; a character walks against the camera's pan, a limb swings), and what
// is left pairs with the alike polygon that moved most like its region (kLoose).
void pair_scenes(const Scene &prev, Scene &cur) {
    long np = (long)prev.polys.size(), nc = (long)cur.polys.size();
    unsigned paired = 0, moved = 0;
    const std::vector<Brief> pb = briefs(prev), cb = briefs(cur);
    auto alike = [&](long i, long j) { return pb[(size_t)i].sig == cb[(size_t)j].sig; };
    std::vector<long> with;
    cur.usable = false;
    if (!align(np, nc, alike, kMaxEdits, with)) return;
    Motion mo;
    {
        // by area: the scenery's big polygons, not the many small ones of a character
        std::vector<std::pair<int32_t, int64_t>> xs[17], ys[17];
        for (long j = 0; j < nc; j++) {
            const Poly &c = cur.polys[j];
            if (with[j] < 0) continue;
            const Poly &p = prev.polys[with[j]];
            uint32_t rot = 0, n = c.p.NumVertices;
            int avg;
            if (c.clipped || p.clipped) residual(c, p, 0, 0, rot, avg);
            int32_t sx = 0, sy = 0, k = 0;
            for (uint32_t v = 0; v < n; v++) {
                const Vertex &a = c.v[v], &b = p.v[(v + rot) % n];
                if (a.Clipped || b.Clipped) continue;   // those slide along the screen's edges
                sx += a.HiresPosition[0] - b.HiresPosition[0];
                sy += a.HiresPosition[1] - b.HiresPosition[1];
                k++;
            }
            if (!k || std::abs(sx / k) + std::abs(sy / k) > kMaxMove) continue;
            int64_t w = weight(c);
            int r = Motion::region(c);
            xs[r].push_back({sx / k, w}), ys[r].push_back({sy / k, w});
            xs[16].push_back({sx / k, w}), ys[16].push_back({sy / k, w});
        }
        if (xs[16].empty()) return;
        int32_t gx = weighted_median(xs[16]), gy = weighted_median(ys[16]);
        int32_t rx[16], ry[16];
        for (int r = 0; r < 16; r++) {
            rx[r] = xs[r].empty() ? gx : weighted_median(xs[r]);
            ry[r] = ys[r].empty() ? gy : weighted_median(ys[r]);
        }
        // That first lining up goes by signature alone, and among a run of alike polygons
        // (the blocks of a wall, rows of floor tiles) it can line each up with the one a row
        // off. So each region takes, of a few movements (its own from the lining up, the
        // whole picture's, its neighbours', its own in the scenes before), the one its
        // polygons bear out: under which most of its area has an alike polygon in prev just
        // where that movement says it was (every corner within kTight). A run lined up one
        // off bears its movement out only where the run goes on; the right movement, for
        // every polygon that was there before. Then the movement of the polygons that bear
        // it out (a zoom moves a region's polygons a little otherwise than its neighbours').
        auto middle = [](const Poly &c, int32_t &x, int32_t &y) {
            int32_t sx = 0, sy = 0, n = (int32_t)c.p.NumVertices;
            for (int32_t v = 0; v < n; v++) sx += c.v[v].HiresPosition[0], sy += c.v[v].HiresPosition[1];
            x = sx / n, y = sy / n;
        };
        auto cell = [](uint64_t sig, int32_t cx, int32_t cy) { return mix(sig, (uint64_t)(uint32_t)cx << 32 | (uint32_t)cy); };
        std::vector<int32_t> pcx((size_t)np), pcy((size_t)np);
        std::unordered_map<uint64_t, std::vector<long>> grid;   // prev's whole polygons by signature and 4-pixel cell
        // and a bit for each cell held, by its key: most cells looked in hold nothing alike,
        // and a bit says so sooner than the map
        constexpr uint64_t kCellBits = 1 << 18;
        std::vector<uint64_t> held(kCellBits / 64, 0);
        auto bit = [](uint64_t key) { return (key ^ key >> 32) & (kCellBits - 1); };
        for (long i = 0; i < np; i++) {
            const Poly &p = prev.polys[i];
            if (p.clipped || p.p.NumVertices < 3 || p.p.NumVertices > 10) continue;
            middle(p, pcx[i], pcy[i]);
            uint64_t key = cell(p.sig, pcx[i] >> 6, pcy[i] >> 6), b = bit(key);
            grid[key].push_back(i);
            held[b >> 6] |= 1ull << (b & 63);
        }
        struct Mine {
            long j;
            int32_t x, y;
            int64_t w;
        };
        std::vector<Mine> mine[16];
        for (long j = 0; j < nc; j++) {
            const Poly &c = cur.polys[j];
            uint32_t n = c.p.NumVertices;
            if (c.clipped || n < 3 || n > 10) continue;
            Mine k{j, 0, 0, weight(c)};
            middle(c, k.x, k.y);
            mine[Motion::region(c)].push_back(k);
        }
        // whether (mx, my) takes k to an alike polygon of prev, and how far k's middle moved then
        auto bears = [&](const Mine &k, int32_t mx, int32_t my, int32_t &dx, int32_t &dy) {
            const Poly &c = cur.polys[k.j];
            int32_t ex = (k.x - mx) >> 6, ey = (k.y - my) >> 6;
            int best = kTight + 1;
            for (int32_t cy = ey - 1; cy <= ey + 1; cy++)
                for (int32_t cx = ex - 1; cx <= ex + 1; cx++) {
                    uint64_t key = cell(cb[(size_t)k.j].sig, cx, cy), b = bit(key);
                    if (!(held[b >> 6] >> (b & 63) & 1)) continue;
                    auto found = grid.find(key);
                    if (found == grid.end()) continue;
                    for (long i : found->second) {
                        if (far_apart(cb[(size_t)k.j], pb[(size_t)i], mx, my, best - 1)) continue;   // no better than best
                        uint32_t rot;
                        int avg;
                        int res = residual(c, prev.polys[i], mx, my, rot, avg);
                        if (res < best) best = res, dx = k.x - pcx[i], dy = k.y - pcy[i];
                    }
                }
            return best <= kTight;
        };
        bool before = prev.has_motion && prev.usable && cur.frame - prev.frame <= kMaxGap;
        bool borne[16];
        std::vector<std::pair<int32_t, int32_t>> cand;
        std::vector<std::pair<int32_t, int64_t>> bx[kMaxCand], by[kMaxCand];   // what each candidate's polygons moved
        for (int r = 0; r < 16; r++) {
            cand.clear();
            auto add = [&](int32_t x, int32_t y) {
                for (auto &e : cand)
                    if (std::abs(e.first - x) + std::abs(e.second - y) <= 8) return;
                if (cand.size() < kMaxCand) cand.push_back({x, y});
            };
            // where to look: the region's movement before, changed as the whole picture's
            // did (the camera speeds up or slows down); the whole picture's after a cut
            int32_t px = before ? prev.mdx[r] + gx - prev.gdx : gx, py = before ? prev.mdy[r] + gy - prev.gdy : gy;
            add(px, py);
            add(rx[r], ry[r]);
            add(gx, gy);
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int x = r % 4 + dx, y = r / 4 + dy;
                    if ((dx || dy) && x >= 0 && x < 4 && y >= 0 && y < 4 && !xs[x + 4 * y].empty()) add(rx[x + 4 * y], ry[x + 4 * y]);
                }
            std::vector<int64_t> support(cand.size(), 0);
            for (size_t e = 0; e < cand.size(); e++) {
                bx[e].clear(), by[e].clear();
                for (const Mine &k : mine[r]) {
                    int32_t dx, dy;
                    if (!bears(k, cand[e].first, cand[e].second, dx, dy)) continue;
                    support[e] += k.w;
                    bx[e].push_back({dx, k.w}), by[e].push_back({dy, k.w});
                }
            }
            // The camera turns and pans smoothly: of the movements near that, the one best
            // borne out, and of about as well borne out, the nearest. A far one only on
            // strong grounds: several polygons, three quarters of the region's area and
            // twice what any near one bears out. A run of alike polygons (the blocks of a
            // wall, the rows of a cliff) bears out a movement a block off wherever it goes
            // on, and polygons that come into view, cut by the screen's edge before, find
            // nothing under the right one but often an alike one under a wrong one.
            int64_t total = 0;
            for (const Mine &k : mine[r]) total += k.w;
            auto distant = [&](size_t e) { return std::abs(cand[e].first - px) + std::abs(cand[e].second - py) > kAlong; };
            int64_t near_best = 0, far_best = 0;
            for (size_t e = 0; e < cand.size(); e++) {
                int64_t &b = distant(e) ? far_best : near_best;
                b = std::max(b, support[e]);
            }
            bool go_far = mine[r].size() >= 4 && far_best * 4 >= total * 3 && far_best >= 2 * near_best;
            borne[r] = (go_far ? far_best : near_best) > 0;
            if (!borne[r]) {
                if (before) mo.dx[r] = px, mo.dy[r] = py, borne[r] = true;
                continue;
            }
            int64_t top = go_far ? far_best : near_best;
            size_t pick = 0;
            int pick_d = 1 << 30;
            for (size_t e = 0; e < cand.size(); e++) {
                int d = std::abs(cand[e].first - px) + std::abs(cand[e].second - py);
                if (distant(e) == go_far && support[e] * 8 >= top * 7 && d < pick_d) pick = e, pick_d = d;
            }
            mo.dx[r] = weighted_median(bx[pick]);
            mo.dy[r] = weighted_median(by[pick]);
        }
        // A region with nothing to bear anything out (only polygons the screen's edges cut,
        // or none): its own movement if it has enough polygons and goes with the borne out
        // regions around it (else theirs), the whole picture's if it has few.
        for (int r = 0; r < 16; r++) {
            if (borne[r]) continue;
            std::vector<int32_t> nx, ny;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int x = r % 4 + dx, y = r / 4 + dy;
                    if ((dx || dy) && x >= 0 && x < 4 && y >= 0 && y < 4 && borne[x + 4 * y])
                        nx.push_back(mo.dx[x + 4 * y]), ny.push_back(mo.dy[x + 4 * y]);
                }
            int32_t mx = nx.empty() ? gx : median(nx), my = ny.empty() ? gy : median(ny);
            bool own = xs[r].size() >= 4 && std::abs(rx[r] - mx) + std::abs(ry[r] - my) <= kAlong;
            mo.dx[r] = own ? rx[r] : mx;
            mo.dy[r] = own ? ry[r] : my;
        }
        cur.has_motion = true;
        std::copy(mo.dx, mo.dx + 16, cur.mdx);
        std::copy(mo.dy, mo.dy + 16, cur.mdy);
        cur.gdx = gx, cur.gdy = gy;
    }
    // each polygon's: the regions' movements taken at their middles and blended across
    // the screen by where it is (a zoom or a turn moves every place differently)
    std::vector<int32_t> mvx((size_t)nc), mvy((size_t)nc);
    for (long j = 0; j < nc; j++) mo.at(cur.polys[j], mvx[j], mvy[j]);
    auto along = [&](long i, long j) {
        if (pb[(size_t)i].sig != cb[(size_t)j].sig || far_apart(cb[(size_t)j], pb[(size_t)i], mvx[j], mvy[j], kAlong)) return false;
        uint32_t rot;
        int avg;
        return residual(cur.polys[j], prev.polys[i], mvx[j], mvy[j], rot, avg) <= kAlong;
    };
    if (!align(np, nc, along, kMaxEdits, with)) return;
    std::vector<char> used((size_t)np, 0);
    std::vector<std::pair<int32_t, int64_t>> dzs[17], dws[17];   // how the paired polygons' depth changed, by area
    std::vector<long> no_own;   // pairs without a corner of their own in both scenes
    // A vertex clipping made (on the screen's edge) is another place of the surface in each
    // scene: what it was is where its surface was, moved as the polygon's own vertices
    // moved (sliding along the edge), with the colour it has now, and the depth of the
    // surface there (DepthPlane), and its texture place there where the polygon has nearly
    // gone off the screen (edge_texture; else the one it has now). Taken from the pair's
    // vertex, the texture between the two places shifts across the polygon on the way (a
    // big floor polygon with one vertex of its own waves).
    auto take_pair = [&](long j, long i, uint32_t rot, int how) {
        Poly &c = cur.polys[j];
        c.how = (uint8_t)how;
        c.pair = i;
        const Poly &p = prev.polys[i];
        used[i] = 1;
        uint32_t n = c.p.NumVertices;
        int32_t sx = 0, sy = 0, k = 0;
        int64_t sz = 0, sw = 0;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &a = c.v[v], &q = p.v[(v + rot) % n];
            if (a.Clipped || q.Clipped) continue;
            sx += a.HiresPosition[0] - q.HiresPosition[0], sy += a.HiresPosition[1] - q.HiresPosition[1], k++;
            sz += a.Position[2] - q.Position[2], sw += a.Position[3] - q.Position[3];
        }
        int32_t odx = k ? sx / k : mvx[j], ody = k ? sy / k : mvy[j];
        int32_t odz = k ? (int32_t)(sz / k) : 0, odw = k ? (int32_t)(sw / k) : 0;
        if (k) {
            // by area, as the picture's movement: a character walking with the camera keeps
            // its depth while the ground around it comes nearer
            int r = Motion::region(c);
            int64_t wt = weight(c);
            dzs[r].push_back({odz, wt}), dws[r].push_back({odw, wt}), dzs[16].push_back({odz, wt}), dws[16].push_back({odw, wt});
        } else {
            no_own.push_back(j);   // its change of depth: its region's, once all are paired
        }
        std::optional<DepthPlane> plane;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &q = p.v[(v + rot) % n];
            if (c.v[v].Clipped || q.Clipped) {
                const Vertex &a = c.v[v];
                int e = edges(a);   // on the screen's edge (made by clipping or not): it slides along
                int32_t mx = (e & 3) ? 0 : odx, my = (e & 12) ? 0 : ody;
                c.prev_hx[v] = a.HiresPosition[0] - mx;
                c.prev_hy[v] = a.HiresPosition[1] - my;
                c.prev_fx[v] = a.FinalPosition[0] - (mx >> 4);
                c.prev_fy[v] = a.FinalPosition[1] - (my >> 4);
                // as deep as the polygon's own corners went: off the edge (its own corner,
                // paired with one clipping made) from where it is, on it from the surface's
                // point under it at the start (DepthPlane)
                int32_t z = a.Position[2], w = a.Position[3], tc[2] = {a.TexCoords[0], a.TexCoords[1]};
                if (e) {
                    if (!plane) plane.emplace(c);
                    plane->at(a, odx - mx, ody - my, z, w, tc);
                    edge_texture(c, &p, a, odx - mx, ody - my, tc);
                }
                c.prev_z[v] = z - odz;
                c.prev_w[v] = w - odw;
                c.prev_tc[v][0] = tc[0];
                c.prev_tc[v][1] = tc[1];
                for (int q3 = 0; q3 < 3; q3++) c.prev_col[v][q3] = a.FinalColor[q3];
                continue;
            }
            c.prev_hx[v] = q.HiresPosition[0];
            c.prev_hy[v] = q.HiresPosition[1];
            c.prev_fx[v] = q.FinalPosition[0];
            c.prev_fy[v] = q.FinalPosition[1];
            c.prev_z[v] = q.Position[2];
            c.prev_w[v] = q.Position[3];
            c.prev_tc[v][0] = q.TexCoords[0];
            c.prev_tc[v][1] = q.TexCoords[1];
            for (int k = 0; k < 3; k++) c.prev_col[v][k] = q.FinalColor[k];
        }
        c.has_prev = c.has_depth = true;
        paired++;
    };
    for (long j = 0; j < nc; j++) {
        if (with[j] < 0) continue;
        uint32_t rot = 0;
        int avg;
        residual(cur.polys[j], prev.polys[with[j]], mvx[j], mvy[j], rot, avg);
        take_pair(j, with[j], rot, kPairedInOrder);
    }
    // the rest, out of order: the alike one that moved most like its region
    std::unordered_map<uint64_t, std::vector<long>> by_sig;
    for (long i = 0; i < np; i++)
        if (!used[i]) by_sig[prev.polys[i].sig].push_back(i);
    for (long j = 0; j < nc; j++) {
        Poly &c = cur.polys[j];
        if (c.has_prev || c.p.NumVertices < 1 || c.p.NumVertices > 10) continue;
        auto found = by_sig.find(c.sig);
        if (found == by_sig.end()) continue;
        long best = -1;
        int best_avg = kLoose + 1;
        uint32_t best_rot = 0;
        for (long i : found->second) {
            if (used[i] || far_apart(cb[(size_t)j], pb[(size_t)i], mvx[j], mvy[j], kAlong)) continue;
            uint32_t rot;
            int avg;
            if (residual(c, prev.polys[i], mvx[j], mvy[j], rot, avg) > kAlong) continue;
            if (avg < best_avg) best = i, best_avg = avg, best_rot = rot;
        }
        if (best >= 0) take_pair(j, best, best_rot, kPairedLoose);
    }
    // A pair whose corners clipping made in one scene or the other (a big floor polygon
    // across the screen, cut by its edges) shows nothing of how its depth changed: as the
    // paired polygons around it did. Else the floor comes nearer and it does not, and what
    // lies just over it (a path) sinks under it on the way.
    int32_t rz[17] = {}, rw[17] = {};
    for (int r = 0; r < 17; r++)
        if (!dzs[r].empty()) rz[r] = weighted_median(dzs[r]), rw[r] = weighted_median(dws[r]);
    auto region_depth = [&](const Poly &c, int32_t &dz, int32_t &dw) {
        int r = Motion::region(c);
        if (dzs[r].empty()) r = 16;
        dz = rz[r], dw = rw[r];
        return !dzs[r].empty();
    };
    for (long j : no_own) {
        Poly &c = cur.polys[j];
        int32_t dz, dw;
        if (!region_depth(c, dz, dw)) break;
        for (uint32_t v = 0; v < c.p.NumVertices; v++) c.prev_z[v] -= dz, c.prev_w[v] -= dw;
    }
    // Clipped polygons that gained or lost vertices (a big floor polygon at the screen's
    // edge): moved as much as the vertices they share with an alike clipped polygon of
    // prev, the ones clipping did not make. Their depth changes as their region's: the
    // vertex nearest where one went can be an alike polygon's (the next block of a wall),
    // as far on the screen but not as deep.
    std::unordered_map<uint64_t, std::vector<long>> by_kind;
    for (long i = 0; i < np; i++)
        if (!used[i] && prev.polys[i].clipped) by_kind[prev.polys[i].kind].push_back(i);
    for (long j = 0; j < nc; j++) {
        Poly &c = cur.polys[j];
        uint32_t n = c.p.NumVertices;
        if (c.has_prev || !c.clipped || n < 1 || n > 10) continue;
        auto found = by_kind.find(c.kind);
        if (found == by_kind.end()) continue;
        int32_t mx = mvx[j], my = mvy[j];
        long best = -1;
        int best_n = 0, best_res = 0;
        int32_t best_dx = 0, best_dy = 0;
        for (long i : found->second) {
            if (used[i]) continue;
            const Poly &p = prev.polys[i];
            int shared = 0, res = 0;
            int32_t sx = 0, sy = 0;
            for (uint32_t v = 0; v < n; v++) {
                const Vertex &a = c.v[v];
                if (a.Clipped) continue;
                int bd = kAlong + 1;
                int32_t dx = 0, dy = 0;
                for (uint32_t u = 0; u < p.p.NumVertices; u++) {
                    const Vertex &b = p.v[u];
                    if (b.Clipped) continue;
                    int32_t ex = a.HiresPosition[0] - b.HiresPosition[0], ey = a.HiresPosition[1] - b.HiresPosition[1];
                    int d = std::abs(ex - mx) + std::abs(ey - my);
                    if (d < bd) bd = d, dx = ex, dy = ey;
                }
                if (bd > kAlong) continue;
                shared++, res += bd, sx += dx, sy += dy;
            }
            if (!shared) continue;
            if (shared > best_n || (shared == best_n && res / shared < best_res))
                best = i, best_n = shared, best_res = res / shared, best_dx = sx / shared, best_dy = sy / shared;
        }
        if (best < 0) continue;
        used[best] = 1;
        int32_t dx[10], dy[10], dz[10], dw[10], rdz, rdw;
        bool deep = region_depth(c, rdz, rdw);
        for (uint32_t v = 0; v < n; v++) dx[v] = best_dx, dy[v] = best_dy, dz[v] = rdz, dw[v] = rdw;
        set_moved(c, dx, dy, deep ? dz : nullptr, deep ? dw : nullptr);
        c.how = kMovedClipped;
        moved++;
    }
    // the paired polygons' own vertices, boxed: most polygons around lie far from a vertex (below)
    struct Box {
        int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
    };
    std::vector<Box> boxes((size_t)nc);
    for (long i = 0; i < nc; i++) {
        const Poly &q = cur.polys[i];
        if (q.how != kPairedInOrder && q.how != kPairedLoose) continue;
        Box &b = boxes[(size_t)i];
        for (uint32_t u = 0; u < q.p.NumVertices; u++) {
            if (q.v[u].Clipped) continue;
            b.x0 = std::min(b.x0, q.v[u].HiresPosition[0]), b.x1 = std::max(b.x1, q.v[u].HiresPosition[0]);
            b.y0 = std::min(b.y0, q.v[u].HiresPosition[1]), b.y1 = std::max(b.y1, q.v[u].HiresPosition[1]);
        }
    }
    // The rest move like the paired vertices nearest to theirs among the polygons around
    // them in the game's order (of the same model, mostly): the median of the nearest few,
    // so that one wrong pair does not carry them off, or like their region when even that
    // strays or nothing paired is near (something new comes into view).
    for (long j = 0; j < nc; j++) {
        Poly &c = cur.polys[j];
        uint32_t n = c.p.NumVertices;
        if (c.has_prev || n < 1 || n > 10) continue;
        int32_t mx = mvx[j], my = mvy[j];
        long lo = std::max(0L, j - kNearPolys), hi = std::min(nc, j + kNearPolys + 1);
        constexpr int32_t kNoDepth = INT32_MIN;
        int32_t dx[10], dy[10], dz[10], dw[10];
        int deep = 0;
        std::fill(dz, dz + 10, kNoDepth);
        for (uint32_t v = 0; v < n; v++) {
            struct Near {
                int d;
                int32_t x, y, z, w;
            } donor[kDonors];
            int k = 0;
            int32_t vx = c.v[v].HiresPosition[0], vy = c.v[v].HiresPosition[1];
            for (long i = lo; i < hi; i++) {
                const Box &b = boxes[(size_t)i];   // empty but for paired ones
                if (b.x0 > b.x1 || std::max({0, b.x0 - vx, vx - b.x1}) + std::max({0, b.y0 - vy, vy - b.y1}) > kNearVertex) continue;
                const Poly &q = cur.polys[i];
                if (q.how != kPairedInOrder && q.how != kPairedLoose) continue;   // paired ones only...
                for (uint32_t u = 0; u < q.p.NumVertices; u++) {
                    if (q.v[u].Clipped) continue;   // ...and their own vertices: those of clipping slide
                    int d = std::abs(q.v[u].HiresPosition[0] - c.v[v].HiresPosition[0]) +
                            std::abs(q.v[u].HiresPosition[1] - c.v[v].HiresPosition[1]);
                    if (d > kNearVertex || (k == kDonors && d >= donor[k - 1].d)) continue;
                    int at = k < kDonors ? k++ : k - 1;
                    while (at > 0 && donor[at - 1].d > d) donor[at] = donor[at - 1], at--;
                    donor[at] = {d, q.v[u].HiresPosition[0] - q.prev_hx[u], q.v[u].HiresPosition[1] - q.prev_hy[u],
                                 q.v[u].Position[2] - q.prev_z[u], q.v[u].Position[3] - q.prev_w[u]};
                }
            }
            dx[v] = mx, dy[v] = my;
            if (!k) continue;
            std::vector<int32_t> xs, ys, zs, ws;
            for (int i = 0; i < k; i++) xs.push_back(donor[i].x), ys.push_back(donor[i].y), zs.push_back(donor[i].z), ws.push_back(donor[i].w);
            int32_t ax = median(xs), ay = median(ys);
            if (std::abs(ax - mx) + std::abs(ay - my) <= kAlong) dx[v] = ax, dy[v] = ay;
            dz[v] = median(zs), dw[v] = median(ws), deep++;
        }
        // the depth's change where no paired vertex was near: the others' (none near any:
        // its region's, as a pair without corners of its own)
        if (deep < (int)n) {
            int32_t z, w;
            if (deep) {
                std::vector<int32_t> zs, ws;
                for (uint32_t v = 0; v < n; v++)
                    if (dz[v] != kNoDepth) zs.push_back(dz[v]), ws.push_back(dw[v]);
                z = median(zs), w = median(ws);
            } else if (region_depth(c, z, w)) {
                deep = (int)n;
            }
            for (uint32_t v = 0; v < n && deep; v++)
                if (dz[v] == kNoDepth) dz[v] = z, dw[v] = w;
        }
        // It keeps its shape where its corners' movements part by over half as much as the
        // corners lie apart: all go as their median. Around a model that turns fast (a
        // character turning round) the paired corners nearest to each of a small triangle's
        // move each their own way, and the triangle stretched between them shows as a spike
        // or a wedge of another colour. The ground's big polygons, whose far and near
        // corners move otherwise as the camera goes, part far less than they lie apart.
        bool strained = false;
        for (uint32_t u = 0; u < n && !strained; u++)
            for (uint32_t v = u + 1; v < n && !strained; v++) {
                int apart = std::abs(c.v[u].HiresPosition[0] - c.v[v].HiresPosition[0]) +
                            std::abs(c.v[u].HiresPosition[1] - c.v[v].HiresPosition[1]);
                strained = 2 * (std::abs(dx[u] - dx[v]) + std::abs(dy[u] - dy[v])) > apart + 16;
            }
        if (strained) {
            std::vector<int32_t> xs(dx, dx + n), ys(dy, dy + n), zs(dz, dz + n), ws(dw, dw + n);
            int32_t ax = median(xs), ay = median(ys), az = deep ? median(zs) : 0, aw = deep ? median(ws) : 0;
            for (uint32_t v = 0; v < n; v++) dx[v] = ax, dy[v] = ay, dz[v] = az, dw[v] = aw;
        }
        set_moved(c, dx, dy, deep ? dz : nullptr, deep ? dw : nullptr);
        c.how = kMovedNear;
        moved++;
    }
    // A model that turns fast (a character turning round) shows many faces in one scene
    // that it had turned away in the other, which have no pair, and the faces it shows in
    // both go each its own way: on the way its faces stretch into spikes, and what lies
    // inside (the inside of a cap) shows through where faces of the other scene are
    // missing. A small mesh (polygons joined by corners they share) with a quarter of its
    // area or more without a pair (moved with the paired corners near them; one clipping
    // cut, placed as the one it was, is no turned face) keeps its new shape on the way,
    // and so does the rest of
    // its model: the small meshes sent close to it that overlap it on the screen (a face
    // under a helmet). The model only moves and changes its depth, as one, as its paired
    // corners did on the whole (else as its region); its parts going each their own way,
    // the face would come out from under the helmet.
    {
        const std::vector<long> mesh = meshes(cur);
        struct Mesh {
            int64_t area = 0, loose = 0;
            long count = 0, lo = LONG_MAX, hi = -1;   // and its polygons' places in the game's order
            int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
            std::vector<std::pair<int32_t, int64_t>> mx, my, mz, mw;   // its paired own corners' movement, by area
            bool little() const { return x1 - x0 <= kMesh && y1 - y0 <= kMesh; }
        };
        std::unordered_map<long, Mesh> parts;   // by mesh
        for (long j = 0; j < nc; j++) {
            const Poly &c = cur.polys[j];
            if (!c.has_prev || c.p.NumVertices < 3) continue;
            Mesh &m = parts[mesh[j]];
            int64_t w = weight(c);
            m.area += w, m.count++, m.lo = std::min(m.lo, j), m.hi = j;
            if (c.how == kMovedNear) m.loose += w;
            for (uint32_t v = 0; v < c.p.NumVertices; v++) {
                const Vertex &a = c.v[v];
                m.x0 = std::min(m.x0, a.HiresPosition[0]), m.x1 = std::max(m.x1, a.HiresPosition[0]);
                m.y0 = std::min(m.y0, a.HiresPosition[1]), m.y1 = std::max(m.y1, a.HiresPosition[1]);
                if (c.how >= kMovedClipped || a.Clipped) continue;
                m.mx.push_back({a.HiresPosition[0] - c.prev_hx[v], w}), m.my.push_back({a.HiresPosition[1] - c.prev_hy[v], w});
                m.mz.push_back({a.Position[2] - c.prev_z[v], w}), m.mw.push_back({a.Position[3] - c.prev_w[v], w});
            }
        }
        std::unordered_map<long, long> model;   // the meshes that keep their shape: by mesh, one of its model
        for (auto &e : parts)
            if (e.second.count >= 4 && e.second.loose * 4 >= e.second.area && e.second.little()) model[e.first] = e.first;
        std::vector<long> turning;
        for (auto &e : model) turning.push_back(e.first);
        auto top = [&](long k) {
            while (model[k] != k) k = model[k] = model[model[k]];
            return k;
        };
        for (long a : turning) {
            const Mesh &ka = parts[a];
            for (auto &e : parts) {
                const Mesh &m = e.second;
                if (e.first == a || !m.little()) continue;
                if (m.hi < ka.lo - kNearPolys || m.lo > ka.hi + kNearPolys) continue;
                if (m.x1 < ka.x0 || m.x0 > ka.x1 || m.y1 < ka.y0 || m.y0 > ka.y1) continue;
                if (!model.count(e.first)) {
                    model[e.first] = top(a);
                } else {
                    long x = top(e.first), y = top(a);
                    if (x != y) model[std::max(x, y)] = std::min(x, y);
                }
            }
        }
        struct Model {
            std::vector<std::pair<int32_t, int64_t>> mx, my, mz, mw;
            bool deep = false;
            int32_t dx = 0, dy = 0, dz = 0, dw = 0;
        };
        std::unordered_map<long, Model> models;
        for (auto &e : model) {
            Model &g = models[top(e.first)];
            const Mesh &m = parts[e.first];
            g.mx.insert(g.mx.end(), m.mx.begin(), m.mx.end()), g.my.insert(g.my.end(), m.my.begin(), m.my.end());
            g.mz.insert(g.mz.end(), m.mz.begin(), m.mz.end()), g.mw.insert(g.mw.end(), m.mw.begin(), m.mw.end());
        }
        for (auto &e : models) {
            Model &g = e.second;
            if (!g.mx.empty()) {
                g.dx = weighted_median(g.mx), g.dy = weighted_median(g.my);
                g.dz = weighted_median(g.mz), g.dw = weighted_median(g.mw), g.deep = true;
            } else {
                g.dx = mvx[e.first], g.dy = mvy[e.first];
                g.deep = region_depth(cur.polys[e.first], g.dz, g.dw);
            }
        }
        for (long j = 0; j < nc; j++) {
            Poly &c = cur.polys[j];
            if (!c.has_prev || c.p.NumVertices < 3 || !model.count(mesh[j])) continue;
            const Model &g = models[top(mesh[j])];
            int32_t dx[10], dy[10], dz[10], dw[10];
            for (uint32_t v = 0; v < c.p.NumVertices; v++) dx[v] = g.dx, dy[v] = g.dy, dz[v] = g.dz, dw[v] = g.dw;
            set_moved(c, dx, dy, g.deep ? dz : nullptr, g.deep ? dw : nullptr);
            c.how = kKeptShape;
        }
    }
    weld(cur);
    // a cut, a new camera, the 3D on the other screen: nothing in between
    cur.usable = nc > 0 && paired * 10 >= nc * 6 && cur.frame - prev.frame <= kMaxGap;
    g_pair_stats.polygons += (unsigned)nc;
    g_pair_stats.paired += paired;
    g_pair_stats.moved += moved;
}


// The clip coordinates of a vertex sent at q (model coordinates) with the clip matrix m, as
// melonDS's SubmitVertex works them out
void transform(const std::array<int32_t, 16> &m, const int16_t *q, int32_t *out) {
    int64_t v[4] = {q[0], q[1], q[2], 0x1000};
    for (int i = 0; i < 4; i++) out[i] = (int32_t)((v[0] * m[i] + v[1] * m[4 + i] + v[2] * m[8 + i] + v[3] * m[12 + i]) >> 12);
}

// Where clip coordinates pos come on the screen (1/16 pixels) by the viewport vp
// (Polygon::SentViewport), off it too; false behind the eye
bool project(const int32_t *pos, const uint16_t *vp, int64_t &x, int64_t &y) {
    int64_t w = pos[3];
    if (w <= 0) return false;
    x = (((int64_t)pos[0] + w) * vp[2] << 4) / (w << 1) + ((int64_t)vp[0] << 4);
    y = ((-(int64_t)pos[1] + w) * vp[3] << 4) / (w << 1) + ((int64_t)vp[1] << 4);
    return true;
}

// A vertex as sent, by its model position and its polygon's kind: alike in two scenes, it
// is the same vertex of the same model (or of another sent alike: the trees of a wood)
uint64_t sent_key(const Poly &c, uint32_t v) {
    const Vertex &x = c.p.Sent[v];
    return mix(c.kind, (uint64_t)(uint16_t)x.ModelPos[0] | (uint64_t)(uint16_t)x.ModelPos[1] << 16 |
                           (uint64_t)(uint16_t)x.ModelPos[2] << 32);
}

// Which matrix of prev each of cur's is: the same model sent again, with the camera or the
// model moved (or a character's bone turned), has its vertices at the same model positions
// with another matrix. So each matrix of cur is the one of prev most of its vertices were
// sent with. Of alike models (several sent with vertices at the same positions: the
// bushes of a field), the one the polygons paired in the game's order were sent with (the
// game sends its models in the same order scene after scene: with the camera moving fast,
// a bush can come nearer to where its neighbour was than to where it was), else the one
// that moved them least. None that moved them over kMaxMove (a cut: the same scenery seen
// from elsewhere).
void match_matrices(const Scene &prev, Scene &cur) {
    size_t nm = cur.mtx.size();
    cur.mtx_prev.assign(nm, -1);
    if (!nm || prev.mtx.empty()) return;
    std::unordered_map<uint64_t, std::vector<uint32_t>> where;   // prev's vertices: the matrices sent with
    where.reserve(prev.polys.size() * 4);
    for (const Poly &p : prev.polys)
        for (uint32_t v = 0; v < p.p.NumSent; v++) {
            uint32_t b = p.sent_mtx[v];
            if (b == ~0u) continue;
            std::vector<uint32_t> &w = where[sent_key(p, v)];
            if (w.size() < 64 && std::find(w.begin(), w.end(), b) == w.end()) w.push_back(b);
        }
    struct Sample {
        int16_t q[3];
        uint16_t vp[4];
    };
    std::vector<std::vector<Sample>> samples(nm);
    std::vector<int> count(nm, 0);
    std::unordered_map<uint64_t, int> votes;   // cur's matrix << 32 | prev's
    for (const Poly &c : cur.polys)
        for (uint32_t v = 0; v < c.p.NumSent; v++) {
            uint32_t a = c.sent_mtx[v];
            if (a == ~0u) continue;
            count[a]++;
            if (samples[a].size() < 16) {
                Sample k;
                std::copy(c.p.Sent[v].ModelPos, c.p.Sent[v].ModelPos + 3, k.q);
                std::copy(c.p.SentViewport, c.p.SentViewport + 4, k.vp);
                samples[a].push_back(k);
            }
            auto found = where.find(sent_key(c, v));
            if (found == where.end()) continue;
            for (uint32_t b : found->second) votes[(uint64_t)a << 32 | b]++;
        }
    std::unordered_map<uint64_t, int> in_order;   // the same, by the pairs in the game's order
    for (const Poly &c : cur.polys) {
        if (c.how != kPairedInOrder) continue;
        const Poly &p = prev.polys[c.pair];
        for (uint32_t v = 0; v < c.p.NumSent && v < p.p.NumSent; v++)
            if (c.sent_mtx[v] != ~0u && p.sent_mtx[v] != ~0u) in_order[(uint64_t)c.sent_mtx[v] << 32 | p.sent_mtx[v]]++;
    }
    std::vector<std::vector<std::pair<uint32_t, int>>> cand(nm);
    for (auto &e : votes) cand[e.first >> 32].push_back({(uint32_t)e.first, e.second});
    // a model the game shapes anew each time (the bed of the track under the train, its
    // height going with the ground) has few vertices where they were: its polygons paired
    // in the game's order tell its matrix then
    for (auto &e : in_order)
        if (!votes.count(e.first)) cand[e.first >> 32].push_back({(uint32_t)e.first, 0});
    // those borne out by the pairs first, then the rest, each with one no other took (a
    // bush come into view since, with nothing in the game's order to go by, is no other's)
    std::vector<int> top((size_t)nm, 0), top_order((size_t)nm, 0);
    std::vector<char> ok((size_t)nm, 0), taken(prev.mtx.size(), 0);
    for (size_t a = 0; a < nm; a++) {
        int need = std::min(3, count[a]), order = 0;
        for (auto &e : cand[a]) {
            top[a] = std::max(top[a], e.second);
            auto f = in_order.find((uint64_t)a << 32 | e.first);
            if (f != in_order.end()) order = std::max(order, f->second);
        }
        ok[a] = need > 0 && (top[a] >= need || order >= need);
        if (!ok[a]) continue;
        for (auto &e : cand[a]) {
            auto f = in_order.find((uint64_t)a << 32 | e.first);
            if (e.second * 2 >= top[a] && f != in_order.end()) top_order[a] = std::max(top_order[a], f->second);
        }
    }
    for (int pass = 0; pass < 2; pass++)
        for (size_t a = 0; a < nm; a++) {
            if (!ok[a] || (pass == 0) != (top_order[a] > 0)) continue;
            int64_t best = kMaxMove + 1;
            for (auto &e : cand[a]) {
                if (e.second * 2 < top[a] || (pass == 1 && taken[e.first])) continue;
                if (top_order[a]) {
                    auto f = in_order.find((uint64_t)a << 32 | e.first);
                    if (f == in_order.end() || f->second * 2 < top_order[a]) continue;
                }
                int64_t sum = 0, k = 0;
                for (const Sample &x : samples[a]) {
                    int32_t pa[4], pb[4];
                    int64_t ax, ay, bx, by;
                    transform(cur.mtx[a], x.q, pa), transform(prev.mtx[e.first], x.q, pb);
                    if (!project(pa, x.vp, ax, ay) || !project(pb, x.vp, bx, by)) continue;
                    sum += std::min<int64_t>(std::abs(ax - bx) + std::abs(ay - by), 1 << 20), k++;
                }
                if (k && sum / k < best) best = sum / k, cur.mtx_prev[a] = (int32_t)e.first;
            }
            if (cur.mtx_prev[a] >= 0) taken[(size_t)cur.mtx_prev[a]] = 1;
        }
}

// Where the vertices of cur's polygons were, as sent, when their matrices are known in
// both scenes. A vertex sent before (at the same model position, with the matrix its
// own became) was at that position with the previous matrix: exact, for the scenery as
// the camera moves, a model that moves or turns, a character's limbs. One the game moved
// itself (a shadow's volume it shapes to the ground, sparks, smoke) was where the vertex
// of the polygon paired with its own was (in the game's order before loose pairs); one
// with neither is new, moved as its matrix did. Every polygon that shares a vertex (the
// same model position and matrix) takes the same: a shadow's volume whose faces took
// each its own would open, and show the ground through the shadow.
// The colours and texture places of the same polygon then (by its kind, its vertices'
// model positions and matrices; not by vertex: polygons that share one can give it each
// its own colour, or its own texture place along a seam), else its pair's, else its own.
void reproject(const Scene &prev, Scene &cur) {
    long np = (long)prev.polys.size(), nc = (long)cur.polys.size();
    auto poly_key = [](const Poly &c, const uint32_t *m) {   // m: its matrices, as prev numbers them
        uint64_t h = c.kind;
        for (uint32_t v = 0; v < c.p.NumSent; v++) h = mix(mix(h, sent_key(c, v)), m[v]);
        return h;
    };
    auto place_key = [](const Poly &c, const uint32_t *m) {   // the same, but for its texture and attributes
        uint64_t h = c.p.NumSent;
        for (uint32_t v = 0; v < c.p.NumSent; v++) {
            const Vertex &x = c.p.Sent[v];
            h = mix(mix(h, (uint64_t)(uint16_t)x.ModelPos[0] | (uint64_t)(uint16_t)x.ModelPos[1] << 16 |
                                (uint64_t)(uint16_t)x.ModelPos[2] << 32), m[v]);
        }
        return h;
    };
    // prev's polygons; alike ones (a surface drawn twice, with other alphas: the wet sand
    // of a beach) each in turn, as the game sends them
    std::unordered_map<uint64_t, std::vector<long>> before;
    std::unordered_map<uint64_t, char> sent_before;    // prev's vertices, by key and matrix
    before.reserve((size_t)np), sent_before.reserve((size_t)np * 4);   // (only looked up: sized once)
    std::vector<char> logged((size_t)np, 0);
    for (long i = 0; i < np; i++) {
        const Poly &p = prev.polys[i];
        bool ok = p.p.NumSent >= 3;
        for (uint32_t v = 0; v < p.p.NumSent; v++) {
            if (p.sent_mtx[v] == ~0u) ok = false;
            else sent_before.emplace(mix(sent_key(p, v), p.sent_mtx[v]), 1);
        }
        if (ok) before[poly_key(p, p.sent_mtx)].push_back(i), logged[(size_t)i] = 1;
    }
    std::unordered_map<uint64_t, char> placed_now;   // cur's polygons by place_key
    std::unordered_map<uint64_t, size_t> alike;      // cur's so far, by poly_key
    placed_now.reserve((size_t)nc), alike.reserve((size_t)nc);
    std::vector<std::array<uint32_t, 4>> m((size_t)nc);
    std::vector<long> same((size_t)nc, -1), again((size_t)np, -1);   // the same polygon in the other scene
    std::vector<char> known((size_t)nc, 0), shown((size_t)np, 0);   // shown: a polygon of cur stands for it
    for (long j = 0; j < nc; j++) {
        const Poly &c = cur.polys[j];
        uint32_t n = c.p.NumSent;
        bool ok = n >= 3;
        for (uint32_t v = 0; v < n && ok; v++) {
            ok = c.sent_mtx[v] != ~0u && cur.mtx_prev[c.sent_mtx[v]] >= 0;
            if (ok) m[j][v] = (uint32_t)cur.mtx_prev[c.sent_mtx[v]];
        }
        if (!ok) continue;
        known[j] = 1;
        placed_now.emplace(place_key(c, m[j].data()), 1);
        uint64_t key = poly_key(c, m[j].data());
        auto f = before.find(key);
        size_t k = alike[key]++;
        if (f != before.end() && k < f->second.size()) same[j] = f->second[k], again[(size_t)same[j]] = j;
    }
    // the pair of c, when it is the same polygon as sent (as many vertices, with the matrices
    // c's became)
    auto sent_pair = [&](long j) -> const Poly * {
        const Poly &c = cur.polys[j];
        if (c.pair < 0 || !logged[(size_t)c.pair]) return nullptr;
        const Poly &p = prev.polys[c.pair];
        if (p.p.NumSent != c.p.NumSent) return nullptr;
        for (uint32_t v = 0; v < c.p.NumSent; v++)
            if (p.sent_mtx[v] != m[j][v]) return nullptr;
        return &p;
    };
    struct Was {
        int trust;   // 3 sent before, 2 its polygon's pair in order, 1 a loose pair, 0 new
        int32_t pos[4];
    };
    std::unordered_map<uint64_t, Was> was_at;   // by model position and cur's matrix
    was_at.reserve((size_t)nc * 4);
    for (long j = 0; j < nc; j++) {
        const Poly &c = cur.polys[j];
        if (!known[j]) continue;
        const Poly *p = sent_pair(j);
        for (uint32_t v = 0; v < c.p.NumSent; v++) {
            const Vertex &x = c.p.Sent[v];
            Was w;
            if (sent_before.count(mix(sent_key(c, v), m[j][v]))) w.trust = 3;
            else if (p) w.trust = c.how == kPairedInOrder ? 2 : 1;
            else w.trust = 0;
            auto f = was_at.find(mix(sent_key(c, v), c.sent_mtx[v]));
            if (f != was_at.end() && f->second.trust >= w.trust) continue;
            if (w.trust == 1 || w.trust == 2) std::copy(p->p.Sent[v].Position, p->p.Sent[v].Position + 4, w.pos);
            else transform(prev.mtx[m[j][v]], x.ModelPos, w.pos);
            was_at[mix(sent_key(c, v), c.sent_mtx[v])] = w;
        }
    }
    for (long j = 0; j < nc; j++) {
        Poly &c = cur.polys[j];
        if (!known[j]) {
            if (c.pair >= 0) shown[(size_t)c.pair] = 1;   // on the older way, from its pair
            continue;
        }
        uint32_t n = c.p.NumSent;
        const Poly *was = same[j] >= 0 ? &prev.polys[same[j]] : sent_pair(j);
        if (was) shown[(size_t)(was - prev.polys.data())] = 1;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &x = c.p.Sent[v], *q = was ? &was->p.Sent[v] : &x;
            const Was &w = was_at[mix(sent_key(c, v), c.sent_mtx[v])];
            std::copy(w.pos, w.pos + 4, c.sent_pos[v]);
            std::copy(q->Color, q->Color + 3, c.sent_col[v]);
            std::copy(q->TexCoords, q->TexCoords + 2, c.sent_tc[v]);
        }
        c.sent_alpha = (uint8_t)((was ? was->p.Attr : c.p.Attr) >> 16 & 31);
        c.sent_way = true;
        g_pair_stats.exact++;
    }
    // Polygons of prev the game does not send again (faces that turned away, those gone off
    // the screen, a model it no longer draws as out of view) still show on the way, going
    // where they were going (their vertices with the matrices now), until turned away or
    // out of view: else a character turning round shows holes, and a strip along the screen's
    // edge where the picture leaves it shows nothing. Each is drawn after the polygon sent
    // before it that is sent again (of its model, mostly). Not one a polygon of cur stands
    // for (taking its vertices as the game moved them, or paired with it on the older way),
    // nor any after what looks like another scene. A loose pair the older way made, with a
    // polygon that is another one sent again, stands for nothing: the body of an octorok
    // gone off the screen's edge would not show on the way, and what lies inside would.
    std::vector<int32_t> inv(prev.mtx.size(), -1);   // prev's matrices: cur's they became (-2: several)
    for (size_t a = 0; a < cur.mtx.size(); a++) {
        int32_t b = cur.mtx_prev[a];
        if (b >= 0) inv[b] = inv[b] == -1 ? (int32_t)a : -2;
    }
    std::vector<long> at((size_t)nc, -1);   // cur's polygons' places in the order drawn
    for (size_t r = 0; r < cur.order.size(); r++) at[(size_t)cur.order[r]] = (long)r;
    long last = -1;
    for (long i = 0; i < np; i++) {
        const Poly &p = prev.polys[i];
        if (!logged[(size_t)i]) continue;
        if (again[(size_t)i] >= 0) {
            last = at[(size_t)again[(size_t)i]];
            continue;
        }
        uint32_t n = p.p.NumSent;
        // not one whose place a polygon of cur took with another texture (eyes that blink)
        bool ok = !shown[(size_t)i] && !placed_now.count(place_key(p, p.sent_mtx));
        for (uint32_t v = 0; v < n && ok; v++) ok = inv[p.sent_mtx[v]] >= 0;
        if (!ok) continue;
        cur.gone.push_back({last, p});
        Poly &g = cur.gone.back().second;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &x = p.p.Sent[v];
            std::copy(x.Position, x.Position + 4, g.sent_pos[v]);
            std::copy(x.Color, x.Color + 3, g.sent_col[v]);
            std::copy(x.TexCoords, x.TexCoords + 2, g.sent_tc[v]);
            transform(cur.mtx[(size_t)inv[p.sent_mtx[v]]], x.ModelPos, g.p.Sent[v].Position);
        }
        g.sent_alpha = (uint8_t)(p.p.Attr >> 16 & 31);
        g.sent_way = true;
    }
    if ((long)cur.gone.size() * 2 > nc) cur.gone.clear();
    std::stable_sort(cur.gone.begin(), cur.gone.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    g_pair_stats.gone += (unsigned)cur.gone.size();
    // a cut, a new camera, the 3D on the other screen: nothing in between
    long placed = 0;
    for (const Poly &c : cur.polys) placed += c.sent_way || c.how == kPairedInOrder || c.how == kPairedLoose;
    cur.usable = nc > 0 && placed * 10 >= nc * 6 && cur.frame - prev.frame <= kMaxGap;
}

int32_t lerp(int32_t a, int32_t b, float t) { return a + (int32_t)std::lround((b - a) * t); }
int32_t lerp64(int32_t a, int32_t b, float t) { return (int32_t)(a + std::llround(((int64_t)b - a) * (double)t)); }

// melonDS's clipping (GPU3D.cpp: ClipSegment, ClipAgainstPlane, ClipPolygon), for a
// polygon worked out anew on the way
template <int comp, int plane>
void clip_segment(Vertex *out, const Vertex *vin, const Vertex *vout) {
    int64_t num = vin->Position[3] - (int64_t)plane * vin->Position[comp];
    int32_t den = (int32_t)(num - (vout->Position[3] - (int64_t)plane * vout->Position[comp]));
    auto at = [&](int64_t a, int64_t b) { return a + ((b - a) * num) / den; };
    for (int i = 0; i < 4; i++)
        if (i != comp) out->Position[i] = (int32_t)at(vin->Position[i], vout->Position[i]);
    out->Position[comp] = plane * out->Position[3];
    for (int i = 0; i < 3; i++) out->Color[i] = (int32_t)at(vin->Color[i], vout->Color[i]);
    for (int i = 0; i < 2; i++) out->TexCoords[i] = (int16_t)at(vin->TexCoords[i], vout->TexCoords[i]);
    out->Clipped = true;
}

constexpr int kClipBuf = 24;   // a quad bent on the way may cross a plane more than twice

template <int comp>
int clip_plane(Vertex *vertices, int n, uint32_t attr) {
    Vertex temp[kClipBuf];
    int c = 0;
    for (int i = 0; i < n && c < kClipBuf - 2; i++) {
        const Vertex &x = vertices[i], *vp = &vertices[i ? i - 1 : n - 1], *vn = &vertices[i + 1 < n ? i + 1 : 0];
        if (x.Position[comp] > x.Position[3]) {
            if (comp == 2 && !(attr & (1 << 12))) return 0;
            if (vp->Position[comp] <= vp->Position[3]) clip_segment<comp, 1>(&temp[c++], &x, vp);
            if (vn->Position[comp] <= vn->Position[3]) clip_segment<comp, 1>(&temp[c++], &x, vn);
        } else {
            temp[c++] = x;
        }
    }
    n = c, c = 0;
    for (int i = 0; i < n && c < kClipBuf - 2; i++) {
        const Vertex &x = temp[i], *vp = &temp[i ? i - 1 : n - 1], *vn = &temp[i + 1 < n ? i + 1 : 0];
        if (x.Position[comp] < -x.Position[3]) {
            if (vp->Position[comp] >= -vp->Position[3]) clip_segment<comp, -1>(&vertices[c++], &x, vp);
            if (vn->Position[comp] >= -vn->Position[3]) clip_segment<comp, -1>(&vertices[c++], &x, vn);
        } else {
            vertices[c++] = x;
        }
    }
    for (int i = 0; i < c; i++)
        for (int k = 0; k < 3; k++) vertices[i].Color[k] = (vertices[i].Color[k] & ~0xFFF) + 0xFFF;
    return c;
}

// and its viewport transform and colour (SubmitPolygon)
void to_screen(Vertex &x, const uint16_t *vp) {
    x.Position[3] &= 0x00FFFFFF;
    uint32_t w = (uint32_t)x.Position[3], px = 0, py = 0;
    if (w) {
        px = (uint32_t)x.Position[0] + w, py = (uint32_t)-x.Position[1] + w;
        uint32_t den = w;
        if (w > 0xFFFF) px >>= 1, py >>= 1, den >>= 1;
        den <<= 1;
        px = px * vp[2] / den + vp[0], py = py * vp[3] / den + vp[1];
    }
    x.FinalPosition[0] = px & 0x1FF;
    x.FinalPosition[1] = py & 0xFF;
    if (w) {
        int64_t hx = (((int64_t)((uint32_t)x.Position[0] + w) * vp[2]) << 4) / ((int64_t)w << 1) + ((int64_t)vp[0] << 4);
        int64_t hy = (((int64_t)((uint32_t)-x.Position[1] + w) * vp[3]) << 4) / ((int64_t)w << 1) + ((int64_t)vp[1] << 4);
        x.HiresPosition[0] = (int32_t)((uint32_t)hx & 0x1FFF);
        x.HiresPosition[1] = (int32_t)((uint32_t)hy & 0xFFF);
    }
    for (int k = 0; k < 3; k++) {
        int32_t c = x.Color[k] >> 12;
        x.FinalColor[k] = c ? (c << 4) + 0xF : 0;
    }
}

// twice the signed area, and whether it is convex with that orientation
int64_t shape(const Vertex *const *v, uint32_t n, bool &convex) {
    int64_t area = 0;
    for (uint32_t i = 0; i < n; i++) {
        const Vertex *a = v[i], *b = v[(i + 1) % n];
        area += (int64_t)a->HiresPosition[0] * b->HiresPosition[1] - (int64_t)b->HiresPosition[0] * a->HiresPosition[1];
    }
    // a corner bent in by under a pixel is not a bend: clipping puts corners on the edge of
    // the screen, which the way there (and the clamp onto the screen) can bend a little
    convex = true;
    for (uint32_t i = 0; i < n && convex; i++) {
        const Vertex *a = v[i], *b = v[(i + 1) % n], *c = v[(i + 2) % n];
        int64_t cross = (int64_t)(b->HiresPosition[0] - a->HiresPosition[0]) * (c->HiresPosition[1] - b->HiresPosition[1]) -
                        (int64_t)(b->HiresPosition[1] - a->HiresPosition[1]) * (c->HiresPosition[0] - b->HiresPosition[0]);
        if (!((cross > 0 && area < 0) || (cross < 0 && area > 0))) continue;
        double ac = std::hypot((double)(c->HiresPosition[0] - a->HiresPosition[0]), (double)(c->HiresPosition[1] - a->HiresPosition[1]));
        if ((double)std::llabs(cross) > 16.0 * ac) convex = false;   // b that far from the line a-c
    }
    return area;
}

// The longest edge of c on the way (v) is longer than its longest in either scene, by
// over a quarter and 2 pixels. A polygon that moves, turns or comes nearer as one has its
// edges on the way between their lengths in the two scenes, or shorter.
bool stretched(const Poly &c, const Vertex *const *v, uint32_t n) {
    int64_t then = 0, now = 0, way = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (i + 1) % n;
        auto sq = [](int64_t x, int64_t y) { return x * x + y * y; };
        then = std::max(then, sq(c.prev_hx[k] - c.prev_hx[i], c.prev_hy[k] - c.prev_hy[i]));
        now = std::max(now, sq(c.v[k].HiresPosition[0] - c.v[i].HiresPosition[0], c.v[k].HiresPosition[1] - c.v[i].HiresPosition[1]));
        way = std::max(way, sq(v[k]->HiresPosition[0] - v[i]->HiresPosition[0], v[k]->HiresPosition[1] - v[i]->HiresPosition[1]));
    }
    double longest = std::sqrt((double)std::max(then, now));
    return std::sqrt((double)way) > longest * 1.25 + 32;
}

// What melonDS's SubmitPolygon works out from the vertices (GPU3D.cpp).
void finish(Polygon &o, bool depth) {
    uint32_t n = o.NumVertices;
    uint32_t vtop = 0, vbot = 0;
    int32_t ytop = 192, ybot = 0, xtop = 256, xbot = 0;
    for (uint32_t i = 0; i < n; i++) {
        const Vertex *v = o.Vertices[i];
        if (v->FinalPosition[1] < ytop) xtop = v->FinalPosition[0], ytop = v->FinalPosition[1], vtop = i;
        if (v->FinalPosition[1] > ybot || (v->FinalPosition[1] == ybot && v->FinalPosition[0] > xbot))
            xbot = v->FinalPosition[0], ybot = v->FinalPosition[1], vbot = i;
    }
    o.VTop = vtop, o.VBottom = vbot;
    o.YTop = ytop, o.YBottom = ybot;
    o.XTop = xtop, o.XBottom = xbot;
    o.SortKey = (uint32_t)(ybot << 8 | ytop) | (o.Translucent ? 0x10000u : 0);
    if (!depth) return;
    uint32_t wsize = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = (uint32_t)o.Vertices[i]->Position[3];
        while (wsize < 32 && (w >> wsize)) wsize += 4;
    }
    for (uint32_t i = 0; i < n; i++) {
        const Vertex *v = o.Vertices[i];
        int32_t w, wshifted;
        if (wsize < 16) {
            w = v->Position[3] << (16 - wsize);
            wshifted = w >> (16 - wsize);
        } else {
            w = v->Position[3] >> (wsize - 16);
            wshifted = w << (wsize - 16);
        }
        int32_t z;
        if (o.WBuffer) z = wshifted;
        else if (v->Position[3]) z = (int32_t)((((int64_t)v->Position[2] * 0x4000) / v->Position[3]) + 0x3FFF) * 0x200;
        else z = 0x7FFE00;
        o.FinalZ[i] = std::clamp(z, 0, 0xFFFFFF);
        o.FinalW[i] = w;
    }
}

// A polygon with sent_way on the way (t): its vertices as sent, t of the way from where
// they were (clip coordinates, colour, texture place), culled, clipped and put on the
// screen as melonDS's SubmitPolygon does. False: nothing of it shows then (turned away,
// out of view).
bool rebuild(const Poly &c, float t, Polygon &o, Vertex *verts) {
    uint32_t n = c.p.NumSent;
    Vertex in[kClipBuf];
    bool tc_way[2] = {true, true};
    for (int k = 0; k < 2; k++)
        for (uint32_t v = 0; v < n; v++)
            if (std::abs(c.p.Sent[v].TexCoords[k] - c.sent_tc[v][k]) > quarter(c, k)) tc_way[k] = false;
    for (uint32_t v = 0; v < n; v++) {
        Vertex &x = in[v];
        x = c.p.Sent[v];
        for (int i = 0; i < 4; i++) x.Position[i] = lerp64(c.sent_pos[v][i], x.Position[i], t);
        for (int i = 0; i < 3; i++) x.Color[i] = lerp(c.sent_col[v][i], x.Color[i], t);
        for (int k = 0; k < 2; k++)
            if (tc_way[k]) x.TexCoords[k] = (int16_t)lerp(c.sent_tc[v][k], x.TexCoords[k], t);
        x.Clipped = false;
    }
    // which way it faces (and culled so)
    const Vertex *v0 = &in[0], *v1 = &in[1], *v2 = &in[2];
    int64_t nx = ((int64_t)(v0->Position[1] - v1->Position[1]) * (v2->Position[3] - v1->Position[3])) -
                 ((int64_t)(v0->Position[3] - v1->Position[3]) * (v2->Position[1] - v1->Position[1]));
    int64_t ny = ((int64_t)(v0->Position[3] - v1->Position[3]) * (v2->Position[0] - v1->Position[0])) -
                 ((int64_t)(v0->Position[0] - v1->Position[0]) * (v2->Position[3] - v1->Position[3]));
    int64_t nz = ((int64_t)(v0->Position[0] - v1->Position[0]) * (v2->Position[1] - v1->Position[1])) -
                 ((int64_t)(v0->Position[1] - v1->Position[1]) * (v2->Position[0] - v1->Position[0]));
    while ((((nx >> 31) ^ (nx >> 63)) != 0) || (((ny >> 31) ^ (ny >> 63)) != 0) || (((nz >> 31) ^ (nz >> 63)) != 0))
        nx >>= 4, ny >>= 4, nz >>= 4;
    int64_t dot = (int64_t)v1->Position[0] * nx + (int64_t)v1->Position[1] * ny + (int64_t)v1->Position[3] * nz;
    if (dot < 0 && !(c.p.Attr & (1 << 7))) return false;
    if (dot > 0 && !(c.p.Attr & (1 << 6))) return false;
    int m = clip_plane<2>(in, (int)n, c.p.Attr);
    m = m ? clip_plane<1>(in, m, c.p.Attr) : 0;
    m = m ? clip_plane<0>(in, m, c.p.Attr) : 0;
    if (m < 1 || m > 10) return false;
    o = c.p;
    o.FacingView = dot <= 0;
    // a fading polygon (sparkles, smoke) fades on the way, while it stays translucent
    uint32_t a0 = c.sent_alpha, a1 = c.p.Attr >> 16 & 31;
    if (a0 != a1 && a0 && a0 < 31 && a1 && a1 < 31) o.Attr = (o.Attr & ~(31u << 16)) | (uint32_t)lerp((int32_t)a0, (int32_t)a1, t) << 16;
    o.NumVertices = (uint32_t)m;
    for (int v = 0; v < m; v++) {
        to_screen(in[v], c.p.SentViewport);
        verts[v] = in[v];
        o.Vertices[v] = &verts[v];
    }
    finish(o, true);
    return true;
}

// The current scene with its vertices t of the way from where they were.
void build(const Scene &s, float t) {
    size_t n = s.order.size(), shown = 0, gone = 0;
    g_out.resize(n + s.gone.size());
    g_out_verts.resize(g_out.size() * 10);
    g_list.resize(g_out.size());
    auto draw_gone = [&](long upto) {   // the previous scene's not sent again
        for (; gone < s.gone.size() && s.gone[gone].first <= upto; gone++)
            if (rebuild(s.gone[gone].second, t, g_out[shown], &g_out_verts[shown * 10])) g_list[shown] = &g_out[shown], shown++;
    };
    for (size_t r = 0; r < n; r++) {
        draw_gone((long)r - 1);
        const Poly &c = s.polys[s.order[r]];
        Polygon &o = g_out[shown];
        Vertex *verts = &g_out_verts[shown * 10];
        if (c.sent_way) {
            if (rebuild(c, t, o, verts)) g_list[shown++] = &o;
            continue;
        }
        o = c.p;
        uint32_t nv = std::min<uint32_t>(o.NumVertices, 10);
        for (uint32_t v = 0; v < nv; v++) {
            verts[v] = c.v[v];
            o.Vertices[v] = &verts[v];
        }
        g_list[shown++] = &o;
        if (!c.has_prev) continue;
        // The texture goes from where it was on the polygon only while no corner's place in
        // it moved over a quarter of the texture: a static model's own corners keep theirs.
        // More is a texture going round (scrolling past its wrap) or a pair made with the
        // polygon's neighbour (a floor tile with one corner of its own on the screen, the
        // one it shares with the tile next to it): with only some corners on their way there
        // the texture is squeezed across the polygon (dark wedges).
        bool tc_way[2] = {true, true};
        for (int k = 0; k < 2; k++)
            for (uint32_t v = 0; v < nv; v++)
                if (std::abs(c.v[v].TexCoords[k] - c.prev_tc[v][k]) > quarter(c, k)) tc_way[k] = false;
        for (uint32_t v = 0; v < nv; v++) {
            Vertex &x = verts[v];
            x.HiresPosition[0] = lerp(c.prev_hx[v], x.HiresPosition[0], t);
            x.HiresPosition[1] = lerp(c.prev_hy[v], x.HiresPosition[1], t);
            x.FinalPosition[0] = lerp(c.prev_fx[v], x.FinalPosition[0], t);
            x.FinalPosition[1] = lerp(c.prev_fy[v], x.FinalPosition[1], t);
            // on screen, as melonDS's clipping leaves them (the renderer counts on it)
            x.HiresPosition[0] = std::clamp(x.HiresPosition[0], 0, 256 * 16);
            x.HiresPosition[1] = std::clamp(x.HiresPosition[1], 0, 192 * 16);
            x.FinalPosition[0] = std::clamp(x.FinalPosition[0], 0, 256);
            x.FinalPosition[1] = std::clamp(x.FinalPosition[1], 0, 192);
            if (!c.has_depth) continue;
            x.Position[2] = lerp(c.prev_z[v], x.Position[2], t);
            x.Position[3] = lerp(c.prev_w[v], x.Position[3], t);
            for (int k = 0; k < 2; k++)
                if (tc_way[k]) x.TexCoords[k] = (int16_t)lerp(c.prev_tc[v][k], x.TexCoords[k], t);
            for (int k = 0; k < 3; k++) x.FinalColor[k] = lerp(c.prev_col[v][k], x.FinalColor[k], t);
        }
        // Corners in a row on one edge of the screen keep their order along it: each slides
        // along the edge its own way, and crossing they fold the polygon (a crack along its
        // side). The one clipping made goes where the other is (that one its neighbours
        // share); two alike meet halfway.
        for (uint32_t v = 0; v < nv; v++) {
            uint32_t u = (v + 1) % nv;
            int e = edges(c.v[v]) & edges(c.v[u]);
            if (!e) continue;
            int k = (e & 3) ? 1 : 0;   // on the left or right edge they slide up and down
            int32_t now_d = c.v[u].HiresPosition[k] - c.v[v].HiresPosition[k];
            int32_t way_d = verts[u].HiresPosition[k] - verts[v].HiresPosition[k];
            if (!((now_d > 0 && way_d < 0) || (now_d < 0 && way_d > 0))) continue;
            Vertex &a = verts[v], &b = verts[u];
            if (c.v[v].Clipped != c.v[u].Clipped) {
                Vertex &moving = c.v[v].Clipped ? a : b, &staying = c.v[v].Clipped ? b : a;
                moving.HiresPosition[k] = staying.HiresPosition[k];
                moving.FinalPosition[k] = staying.FinalPosition[k];
            } else {
                a.HiresPosition[k] = b.HiresPosition[k] = (a.HiresPosition[k] + b.HiresPosition[k]) / 2;
                a.FinalPosition[k] = b.FinalPosition[k] = a.HiresPosition[k] >> 4;
            }
        }
        // turned over or bent on the way (seen edge-on), or stretched longer than it is in
        // either scene (its corners paired with places that do not belong together: a
        // sliver across the picture): drawn where it is. One flat now (under a square pixel:
        // the top of a wall whose edge lies just on the screen's, the rest of it beyond)
        // turns as it lay before: it has no side now.
        bool convex_now, convex_then;
        int64_t now = shape(c.p.Vertices, nv, convex_now), then = shape(o.Vertices, nv, convex_then);
        if (std::llabs(now) < 2 * 16 * 16) {
            now = 0;
            for (uint32_t v = 0; v < nv; v++) {
                uint32_t u = (v + 1) % nv;
                now += (int64_t)c.prev_hx[v] * c.prev_hy[u] - (int64_t)c.prev_hx[u] * c.prev_hy[v];
            }
        }
        if (nv >= 3 && ((now > 0) != (then > 0) || (now < 0) != (then < 0) || (convex_now && !convex_then) ||
                        stretched(c, o.Vertices, nv))) {
            for (uint32_t v = 0; v < nv; v++) verts[v] = c.v[v];
            continue;
        }
        finish(o, c.has_depth);
    }
    draw_gone(LONG_MAX);
    g_list.resize(shown);
}

melonDS::ComputeRenderer *compute(Machine &m) {
    auto &r = m.GPU.GetRenderer3D();
    if (!r.Accelerated) return nullptr;
    auto *c = dynamic_cast<melonDS::ComputeRenderer *>(&r);
    return c && !c->NeedsShaderCompile() ? c : nullptr;
}

// the PBOs left bound by others would turn the compositor's uploads into offsets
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

// The pairing of a new scene with the one before (pair_scenes, match_matrices, reproject: a
// few ms, more on a slow processor with a thousand polygons) goes on a thread of its own
// while the game goes on to its next frame. The frame the scene came on shows the scene
// before as it was (t 0: nothing of the pairing), and the first frame that needs it comes
// after: at 60 Hz the next emulated frame, on a faster display one in between a few ms
// later. Frames shown are not held up for it: until it is over they show the game's own
// image (over() without waiting). What changes the scenes waits for it (settle). Joined
// before the scenes go at exit.
struct Pairing {
    std::thread thread;
    std::atomic<bool> done{false};
    bool usable_before = false;   // the pair before was usable: what interp_active goes by meanwhile
    bool pending() const { return thread.joinable(); }
    // whether there is no pairing going on (any one that was, joined); wait: until it is over
    bool over(bool wait) {
        if (!thread.joinable()) return true;
        if (!wait && !done.load(std::memory_order_acquire)) return false;
        thread.join();
        InterpStats &a = g_stats, &b = g_pair_stats;
        a.usable += b.usable, a.polygons += b.polygons, a.paired += b.paired, a.moved += b.moved;
        a.exact += b.exact, a.gone += b.gone, a.pair_ms += b.pair_ms;
        b = InterpStats();
        return true;
    }
    void settle() { over(true); }
    ~Pairing() { settle(); }
} g_pairing;

}  // namespace

bool interp_available(Machine &m) { return g_cfg.smooth_3d && compute(m) != nullptr; }

bool interp_active(Machine &m) {
    // a scene that comes late holds meanwhile (as in the game); one that does not come for
    // half a second (2D screens) ends it. While a new one is being paired, as the pair before
    // was: frames that need the pairing show the frame as it came until it is over, and after
    // it if the pair is not usable after all.
    bool usable = g_pairing.pending() ? g_pairing.usable_before : g_cur->usable;
    return g_cur->valid && g_prev->valid && usable && interp_available(m) && m.NumFrames < g_cur->frame + 30;
}

void interp_reset() {
    g_pairing.settle();
    g_scenes[0].valid = g_scenes[1].valid = false;
    g_scenes[0].usable = g_scenes[1].usable = false;
    g_hash = 0;
    g_extra = false;
    g_drawn_frame = ~0u;
}

void interp_frame(Machine &m) {
    // the clip matrices each scene's vertices are sent with (reproject)
    m.GPU.GPU3D.LogMatrices = interp_available(m);
    if (!m.GPU.GPU3D.LogMatrices) {
        if (g_cur->valid) interp_reset();
        return;
    }
    const melonDS::GPU3D &g3 = m.GPU.GPU3D;
    uint64_t h = scene_hash(g3);
    if (h == g_hash && g_cur->valid) return;
    g_hash = h;
    g_pairing.settle();
    std::swap(g_prev, g_cur);
    auto t0 = std::chrono::steady_clock::now();
    take(*g_cur, g3, m.NumFrames);   // now: melonDS's polygons are the next scene's soon
    g_stats.scenes++;
    if (!g_prev->valid) {
        g_stats.pair_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return;
    }
    g_pairing.usable_before = g_prev->usable;
    g_pairing.done.store(false);
    Scene *prev = g_prev, *cur = g_cur;
    g_pairing.thread = std::thread([prev, cur, t0] {
        pair_scenes(*prev, *cur);
        match_matrices(*prev, *cur);
        reproject(*prev, *cur);
        if (cur->usable) g_pair_stats.usable++;
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        g_pair_stats.pair_ms += ns / 1e6;
        g_pair_ns.store((uint64_t)ns, std::memory_order_relaxed);
        g_pairing.done.store(true, std::memory_order_release);
    });
}

void interp_prepare(Machine &m, double frac, bool draw_t0, bool wait) {
    g_extra = false;
    melonDS::ComputeRenderer *r = compute(m);
    if (!r || !g_cfg.smooth_3d || !g_cur->valid || !g_prev->valid) return;
    // the new scene shows in full when the next is due (as many frames after it as it came
    // after the previous one); until then, part of the way. frac: from this emulated frame
    // (0) to the next (1), or back towards the one before (-1)
    double gap = (double)(g_cur->frame - g_prev->frame);
    double t = std::clamp(((double)m.NumFrames + frac - (double)g_cur->frame) / gap, 0.0, 1.0);
    // the frame's own image shows the previous scene (t 0) on the frame the current one
    // came, the current one (t 1) after that
    double own = m.NumFrames == g_cur->frame ? 0.0 : 1.0;
    if (std::fabs(t - own) <= 0.004 && !draw_t0) return;
    // a frame in between: the pairing is needed now; still going on, the frame's own image
    if (!g_pairing.over(wait)) {
        g_stats.unpaired++;
        return;
    }
    if (!g_cur->usable) return;
    float tf = (float)t;
    if (g_drawn_frame != m.NumFrames || std::fabs(g_drawn_t - tf) > 0.002f) {
        auto t0 = std::chrono::steady_clock::now();
        build(*g_cur, tf);
        NoPixelBuffers no_pbo;
        r->RenderExtraFrame(m.GPU, g_list.data(), (int)g_list.size());
        g_stats.draw_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        g_drawn_frame = m.NumFrames;
        g_drawn_t = tf;
        g_stats.drawn++;
    }
    g_extra = true;
}

bool interp_extra_output() { return g_extra; }

uint64_t interp_pair_ns() { return g_pair_ns.load(std::memory_order_relaxed); }

InterpStats interp_stats() {
    g_pairing.over(false);   // one going on counts next time
    InterpStats s = g_stats;
    g_stats = InterpStats();
    return s;
}

}  // namespace rt
