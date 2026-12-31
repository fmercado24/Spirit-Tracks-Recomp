// Frame interpolation.
//
// Spirit Tracks sends a new 3D scene every other DS frame (30 per second; the 2D, at 60).
// Each new scene is kept here (its polygons and vertices, as melonDS hands them to the
// renderer) and its polygons are paired with the previous scene's: the same attributes,
// texture and number of vertices, close in the order the game sent them, and close on
// screen. Between the two, frames are drawn with every paired vertex part of the way from
// where it was to where it is (screen position, depth and W), so the 3D moves as smoothly
// as the screen shows it: at 60 fps with the DS's own pace, more with fps_limit over 60
// (frontend.cpp shows frames between the emulated ones). The cost is up to one emulated
// frame (16.7 ms) of delay on the 3D, which reaches each new scene once the next arrives.
//
// What has no pair: a polygon clipped differently (other number of vertices) moves with
// the nearest paired vertices around it (the rest of its model, the ground around); one
// with nothing paired near (something new) is drawn where it is. A scene with little in
// common with the previous one (a cut, a camera jump, games that alternate the 3D between
// the screens) is shown as the game drew it, and so is everything the game did not draw
// at 30 fps (menus, the 2D).
//
// Against tears while the camera moves: how the picture moved is measured region by
// region (4x4), and a region that moved unlike every region around it was measured
// wrong (a model coming into view at the edge, its alike faces paired one off) and takes
// its neighbours' movement; each polygon goes by the regions' movements blended at where
// it is (a zoom moves every place differently); and corners that polygons share (one
// place, one depth) are given one movement, so neighbours paired in different ways do
// not open cracks between them.
//
// Only the compute renderer draws these frames: melonDS's ComputeRenderer::RenderExtraFrame
// (patches/melonDS-port.patch) draws a polygon list into textures of its own, so the
// frame's own 3D (and the display capture's) stay as they are, and the compositor puts it
// together with the 2D on show into a third output, which video.cpp then shows.

#include "interp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
constexpr int kMaxMove = 48 * 16;     // the most a paired vertex moves between scenes (1/16 pixels)
constexpr int kNearVertex = 24 * 16;  // how near a paired vertex must be to lend its movement
constexpr int kDonors = 5;            // paired vertices whose movement an unpaired one takes
constexpr long kNearPolys = 32;       // looked for among this many polygons before and after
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
    int32_t prev_hx[10], prev_hy[10];   // HiresPosition
    int32_t prev_fx[10], prev_fy[10];   // FinalPosition
    int32_t prev_z[10], prev_w[10];     // Position[2], Position[3] (with has_depth)
    int16_t prev_tc[10][2];             // TexCoords, FinalColor (with has_depth): where clipping
    int32_t prev_col[10][3];            // cuts an edge, these change along with the position
};

struct Scene {
    std::vector<Poly> polys;   // in the order the game sent them
    std::vector<int> order;    // indices into polys, in the order melonDS draws them
    uint32_t frame = 0;        // the emulated frame it arrived on
    bool usable = false;       // paired well enough with the previous scene
    bool valid = false;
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

InterpStats g_stats;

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
        s.order[sent[k].second] = (int)k;
    }
    s.frame = frame;
    s.valid = true;
    s.usable = false;
}

// The longest common subsequence of two lists (Myers' O((N+M)D) diff), items i of the
// first and j of the second being alike when eq(i, j): for each item of the second, the
// one of the first it lines up with, or -1. False when more than max_d items differ.
template <class Eq>
bool align(long n, long m, Eq eq, long max_d, std::vector<long> &with) {
    with.assign((size_t)m, -1);
    std::vector<long> v(2 * (size_t)max_d + 3, 0);
    long o = max_d + 1;                        // v[o + k]: the furthest x on diagonal k
    std::vector<std::vector<long>> trace;      // v[k - d - 1 .. k + d + 1] before step d
    for (long d = 0; d <= max_d; d++) {
        trace.emplace_back(v.begin() + (o - d - 1), v.begin() + (o + d + 2));
        for (long k = -d; k <= d; k += 2) {
            long x = (k == -d || (k != d && v[o + k - 1] < v[o + k + 1])) ? v[o + k + 1] : v[o + k - 1] + 1;
            long y = x - k;
            while (x < n && y < m && eq(x, y)) x++, y++;
            v[o + k] = x;
            if (x < n || y < m) continue;
            // back from the end, step by step
            long px = n, py = m;
            for (long e = d; e >= 0; e--) {
                const std::vector<long> &t = trace[e];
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

// The most any vertex of c moved otherwise than (mx, my) since p, p's list of vertices
// turned by the best of rot (clipped polygons may start elsewhere); also the average.
// Vertices made by clipping lie on the screen's edges and slide along them as the picture
// moves: they only have to be near (kMaxMove) and on the same edge.
int residual(const Poly &c, const Poly &p, int32_t mx, int32_t my, uint32_t &rot, int &average) {
    uint32_t n = c.p.NumVertices, rots = (c.clipped || p.clipped) ? n : 1;
    int best = 1 << 30, best_total = 1 << 30;
    for (uint32_t r = 0; r < rots; r++) {
        int largest = 0, total = 0;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &a = c.v[v], &b = p.v[(v + r) % n];
            int32_t ex = a.HiresPosition[0] - b.HiresPosition[0], ey = a.HiresPosition[1] - b.HiresPosition[1];
            if (a.Clipped || b.Clipped) {
                int d = std::abs(ex) + std::abs(ey), ea = edges(a), eb = edges(b);
                if (d > kMaxMove || ((ea | eb) && !(ea & eb))) largest = 1 << 29;
                total += d / 4;
                continue;
            }
            int d = std::abs(ex - mx) + std::abs(ey - my);
            largest = std::max(largest, d);
            total += d;
        }
        if (largest < best || (largest == best && total < best_total)) best = largest, best_total = total, rot = r;
    }
    average = best_total / (int)n;
    return best;
}

// A polygon without a pair, moved by (dx, dy) since the previous scene: where it was taken
// to be. Vertices on the screen's edges (most of them put there by clipping) stay there
// (else the screen's edge shows a gap while it moves), sliding along.
void set_moved(Poly &c, const int32_t *dx, const int32_t *dy) {
    for (uint32_t v = 0; v < c.p.NumVertices; v++) {
        int e = edges(c.v[v]);
        int32_t mx = (e & 3) ? 0 : dx[v], my = (e & 12) ? 0 : dy[v];
        c.prev_hx[v] = c.v[v].HiresPosition[0] - mx;
        c.prev_hy[v] = c.v[v].HiresPosition[1] - my;
        c.prev_fx[v] = c.v[v].FinalPosition[0] - (mx >> 4);
        c.prev_fy[v] = c.v[v].FinalPosition[1] - (my >> 4);
    }
    c.has_prev = true;
}

// Corners that two or more polygons share (the same place on screen and the same depth:
// the vertex of an edge they have in common) move as one, the way the most trusted of
// them moved: a pair's own vertex before one clipping made, and either before one moved
// with its neighbours; the median of those. Else the shared edge opens on the way (a
// black crack across the picture) and a polygon stretches between its rightly and
// wrongly placed corners.
void weld(Scene &s) {
    struct Corner {
        int poly, vert, trust;
        int32_t dx, dy;
    };
    std::unordered_map<uint64_t, std::vector<Corner>> at;
    for (int j = 0; j < (int)s.polys.size(); j++) {
        const Poly &c = s.polys[j];
        if (!c.has_prev) continue;
        for (uint32_t v = 0; v < c.p.NumVertices && v < 10; v++) {
            const Vertex &x = c.v[v];
            uint64_t key = (uint64_t)(uint32_t)(x.HiresPosition[0] & 0x1FFF) | (uint64_t)(uint32_t)(x.HiresPosition[1] & 0xFFF) << 13 |
                           (uint64_t)((c.p.FinalZ[v] >> 12) & 0xFFF) << 25;
            int trust = !c.has_depth ? 0 : x.Clipped ? 1 : 2;
            at[key].push_back({j, (int)v, trust, x.HiresPosition[0] - c.prev_hx[v], x.HiresPosition[1] - c.prev_hy[v]});
        }
    }
    std::vector<int32_t> xs, ys;
    for (auto &e : at) {
        std::vector<Corner> &g = e.second;
        if (g.size() < 2) continue;
        int best = 0;
        for (const Corner &k : g) best = std::max(best, k.trust);
        xs.clear(), ys.clear();
        for (const Corner &k : g)
            if (k.trust == best) xs.push_back(k.dx), ys.push_back(k.dy);
        int32_t dx = median(xs), dy = median(ys);
        for (const Corner &k : g) {
            if (k.dx == dx && k.dy == dy) continue;
            Poly &c = s.polys[k.poly];
            const Vertex &x = c.v[k.vert];
            c.prev_hx[k.vert] = x.HiresPosition[0] - dx;
            c.prev_hy[k.vert] = x.HiresPosition[1] - dy;
            c.prev_fx[k.vert] = x.FinalPosition[0] - (dx >> 4);
            c.prev_fy[k.vert] = x.FinalPosition[1] - (dy >> 4);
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
    auto alike = [&](long i, long j) { return prev.polys[i].sig == cur.polys[j].sig; };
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
            int64_t area = 0;
            for (uint32_t v = 0; v < n; v++) {
                const Vertex &a = c.v[v], &b = c.v[(v + 1) % n];
                area += (int64_t)a.FinalPosition[0] * b.FinalPosition[1] - (int64_t)b.FinalPosition[0] * a.FinalPosition[1];
            }
            int64_t w = std::max<int64_t>(1, std::abs(area) / 2);
            int r = Motion::region(c);
            xs[r].push_back({sx / k, w}), ys[r].push_back({sy / k, w});
            xs[16].push_back({sx / k, w}), ys[16].push_back({sy / k, w});
        }
        if (xs[16].empty()) return;
        int32_t gx = weighted_median(xs[16]), gy = weighted_median(ys[16]);
        int32_t rx[16], ry[16];
        for (int r = 0; r < 16; r++) {
            bool few = xs[r].size() < 4;
            rx[r] = few ? gx : weighted_median(xs[r]);
            ry[r] = few ? gy : weighted_median(ys[r]);
        }
        // The picture moves smoothly over the screen (a pan, a turn, a zoom): a region that
        // moved much otherwise than the ones around it lined up wrong in the first pass
        // (a model coming into view at the screen's edge, its alike faces one off: a pillar's
        // faces paired with the faces above them), and it takes theirs. Else its polygons
        // come from far away and tear from the rightly paired ones around them.
        for (int r = 0; r < 16; r++) {
            std::vector<int32_t> nx, ny;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int x = r % 4 + dx, y = r / 4 + dy;
                    if ((dx || dy) && x >= 0 && x < 4 && y >= 0 && y < 4) nx.push_back(rx[x + 4 * y]), ny.push_back(ry[x + 4 * y]);
                }
            int32_t mx = median(nx), my = median(ny);
            bool odd = std::abs(rx[r] - mx) + std::abs(ry[r] - my) > kAlong;
            mo.dx[r] = odd ? mx : rx[r];
            mo.dy[r] = odd ? my : ry[r];
        }
    }
    // each polygon's: the regions' movements taken at their middles and blended across
    // the screen by where it is (a zoom or a turn moves every place differently)
    std::vector<int32_t> mvx((size_t)nc), mvy((size_t)nc);
    for (long j = 0; j < nc; j++) mo.at(cur.polys[j], mvx[j], mvy[j]);
    auto along = [&](long i, long j) {
        if (prev.polys[i].sig != cur.polys[j].sig) return false;
        uint32_t rot;
        int avg;
        return residual(cur.polys[j], prev.polys[i], mvx[j], mvy[j], rot, avg) <= kAlong;
    };
    if (!align(np, nc, along, kMaxEdits, with)) return;
    std::vector<char> used((size_t)np, 0);
    // A vertex clipping made (on the screen's edge) is another place of the surface in each
    // scene: what it was is where its surface was, moved as the polygon's own vertices
    // moved (sliding along the edge), with what it has now (texture, depth, colour). Taken
    // from the pair's vertex, the texture between the two places shifts across the polygon
    // on the way (a big floor polygon with one vertex of its own waves).
    auto take_pair = [&](long j, long i, uint32_t rot) {
        Poly &c = cur.polys[j];
        const Poly &p = prev.polys[i];
        used[i] = 1;
        uint32_t n = c.p.NumVertices;
        int32_t sx = 0, sy = 0, k = 0;
        for (uint32_t v = 0; v < n; v++) {
            const Vertex &a = c.v[v], &q = p.v[(v + rot) % n];
            if (a.Clipped || q.Clipped) continue;
            sx += a.HiresPosition[0] - q.HiresPosition[0], sy += a.HiresPosition[1] - q.HiresPosition[1], k++;
        }
        int32_t odx = k ? sx / k : mvx[j], ody = k ? sy / k : mvy[j];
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
                c.prev_z[v] = a.Position[2];
                c.prev_w[v] = a.Position[3];
                c.prev_tc[v][0] = a.TexCoords[0];
                c.prev_tc[v][1] = a.TexCoords[1];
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
        take_pair(j, with[j], rot);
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
            if (used[i]) continue;
            uint32_t rot;
            int avg;
            if (residual(c, prev.polys[i], mvx[j], mvy[j], rot, avg) > kAlong) continue;
            if (avg < best_avg) best = i, best_avg = avg, best_rot = rot;
        }
        if (best >= 0) take_pair(j, best, best_rot);
    }
    // Clipped polygons that gained or lost vertices (a big floor polygon at the screen's
    // edge): moved as much as the vertices they share with an alike clipped polygon of
    // prev, the ones clipping did not make.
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
        int32_t dx[10], dy[10];
        for (uint32_t v = 0; v < n; v++) dx[v] = best_dx, dy[v] = best_dy;
        set_moved(c, dx, dy);
        moved++;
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
        int32_t dx[10], dy[10];
        for (uint32_t v = 0; v < n; v++) {
            struct Near {
                int d;
                int32_t x, y;
            } donor[kDonors];
            int k = 0;
            for (long i = lo; i < hi; i++) {
                const Poly &q = cur.polys[i];
                if (!q.has_depth) continue;   // paired ones only...
                for (uint32_t u = 0; u < q.p.NumVertices; u++) {
                    if (q.v[u].Clipped) continue;   // ...and their own vertices: those of clipping slide
                    int d = std::abs(q.v[u].HiresPosition[0] - c.v[v].HiresPosition[0]) +
                            std::abs(q.v[u].HiresPosition[1] - c.v[v].HiresPosition[1]);
                    if (d > kNearVertex || (k == kDonors && d >= donor[k - 1].d)) continue;
                    int at = k < kDonors ? k++ : k - 1;
                    while (at > 0 && donor[at - 1].d > d) donor[at] = donor[at - 1], at--;
                    donor[at] = {d, q.v[u].HiresPosition[0] - q.prev_hx[u], q.v[u].HiresPosition[1] - q.prev_hy[u]};
                }
            }
            dx[v] = mx, dy[v] = my;
            if (!k) continue;
            std::vector<int32_t> xs, ys;
            for (int i = 0; i < k; i++) xs.push_back(donor[i].x), ys.push_back(donor[i].y);
            int32_t ax = median(xs), ay = median(ys);
            if (std::abs(ax - mx) + std::abs(ay - my) <= kAlong) dx[v] = ax, dy[v] = ay;
        }
        set_moved(c, dx, dy);
        moved++;
    }
    weld(cur);
    // a cut, a new camera, the 3D on the other screen: nothing in between
    cur.usable = nc > 0 && paired * 10 >= nc * 6 && cur.frame - prev.frame <= kMaxGap;
    g_stats.polygons += (unsigned)nc;
    g_stats.paired += paired;
    g_stats.moved += moved;
    if (cur.usable) g_stats.usable++;
}

int32_t lerp(int32_t a, int32_t b, float t) { return a + (int32_t)std::lround((b - a) * t); }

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

// The current scene with its vertices t of the way from where they were.
void build(const Scene &s, float t) {
    size_t n = s.order.size();
    g_out.resize(n);
    g_out_verts.resize(n * 10);
    g_list.resize(n);
    for (size_t r = 0; r < n; r++) {
        const Poly &c = s.polys[s.order[r]];
        Polygon &o = g_out[r];
        Vertex *verts = &g_out_verts[r * 10];
        o = c.p;
        uint32_t nv = std::min<uint32_t>(o.NumVertices, 10);
        for (uint32_t v = 0; v < nv; v++) {
            verts[v] = c.v[v];
            o.Vertices[v] = &verts[v];
        }
        g_list[r] = &o;
        if (!c.has_prev) continue;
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
            for (int k = 0; k < 2; k++)   // not across a scrolling texture's wrap
                if (std::abs(x.TexCoords[k] - c.prev_tc[v][k]) < 4096)
                    x.TexCoords[k] = (int16_t)lerp(c.prev_tc[v][k], x.TexCoords[k], t);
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
        // sliver across the picture): drawn where it is
        bool convex_now, convex_then;
        int64_t now = shape(c.p.Vertices, nv, convex_now), then = shape(o.Vertices, nv, convex_then);
        if (nv >= 3 && ((now > 0) != (then > 0) || (now < 0) != (then < 0) || (convex_now && !convex_then) ||
                        stretched(c, o.Vertices, nv))) {
            for (uint32_t v = 0; v < nv; v++) verts[v] = c.v[v];
            continue;
        }
        finish(o, c.has_depth);
    }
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

}  // namespace

bool interp_available(Machine &m) { return g_cfg.smooth_3d && compute(m) != nullptr; }

bool interp_active(Machine &m) {
    // a scene that comes late holds meanwhile (as in the game); one that does not come for
    // half a second (2D screens) ends it
    return g_cur->valid && g_prev->valid && g_cur->usable && interp_available(m) && m.NumFrames < g_cur->frame + 30;
}

void interp_reset() {
    g_scenes[0].valid = g_scenes[1].valid = false;
    g_scenes[0].usable = g_scenes[1].usable = false;
    g_hash = 0;
    g_extra = false;
    g_drawn_frame = ~0u;
}

void interp_frame(Machine &m) {
    if (!interp_available(m)) {
        if (g_cur->valid) interp_reset();
        return;
    }
    const melonDS::GPU3D &g3 = m.GPU.GPU3D;
    uint64_t h = scene_hash(g3);
    if (h == g_hash && g_cur->valid) return;
    g_hash = h;
    std::swap(g_prev, g_cur);
    auto t0 = std::chrono::steady_clock::now();
    take(*g_cur, g3, m.NumFrames);
    g_stats.scenes++;
    if (g_prev->valid) pair_scenes(*g_prev, *g_cur);
    g_stats.pair_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void interp_prepare(Machine &m, double frac, bool draw_t0) {
    g_extra = false;
    melonDS::ComputeRenderer *r = compute(m);
    if (!r || !g_cfg.smooth_3d || !g_cur->valid || !g_prev->valid || !g_cur->usable) return;
    // the new scene shows in full when the next is due (as many frames after it as it came
    // after the previous one); until then, part of the way. frac: from this emulated frame
    // (0) to the next (1), or back towards the one before (-1)
    double gap = (double)(g_cur->frame - g_prev->frame);
    double t = std::clamp(((double)m.NumFrames + frac - (double)g_cur->frame) / gap, 0.0, 1.0);
    // the frame's own image shows the previous scene (t 0) on the frame the current one
    // came, the current one (t 1) after that
    double own = m.NumFrames == g_cur->frame ? 0.0 : 1.0;
    if (std::fabs(t - own) <= 0.004 && !draw_t0) return;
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

InterpStats interp_stats() {
    InterpStats s = g_stats;
    g_stats = InterpStats();
    return s;
}

}  // namespace rt
