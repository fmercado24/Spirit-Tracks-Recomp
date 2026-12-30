// Texture enhancement for the compute renderer, hooked into melonDS's texture cache
// (patches/melonDS-port.patch):
//   - replacement packs: PNG files under texturas/ named after the texture's hash,
//     "<anything>_<16 hex digits>.png", at any resolution
//   - dumping: every texture the game uses goes to texturas/volcado/<w>x<h>_<hash>.png,
//     ready to be edited or upscaled and put back as a pack
//   - xBRZ upscaling (2x-6x) of everything else, spread over several CPU threads
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "GPU3D_Texcache.h"
#include "config.h"
#include "video.h"
#include "xbrz.h"

namespace rt {
namespace {

// DS texels as decoded by melonDS for the GPU: r, g, b 6 bits, alpha 5 bits, one per byte.
inline uint32_t to_argb8(uint32_t p) {
    uint32_t r = p & 0x3F, g = (p >> 8) & 0x3F, b = (p >> 16) & 0x3F, a = (p >> 24) & 0x1F;
    r = r << 2 | r >> 4;
    g = g << 2 | g >> 4;
    b = b << 2 | b >> 4;
    a = a << 3 | a >> 2;
    return a << 24 | r << 16 | g << 8 | b;
}

inline uint32_t from_rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a, bool cutout) {
    uint32_t a5 = cutout ? (a >= 128 ? 31 : 0) : (a * 31 + 127) / 255;
    return (r * 63 + 127) / 255 | ((g * 63 + 127) / 255) << 8 | ((b * 63 + 127) / 255) << 16 | a5 << 24;
}

inline uint32_t from_argb8(uint32_t p, bool cutout) {
    return from_rgba((p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF, p >> 24, cutout);
}

// What xBRZ sees past an edge of a texture (it looks two texels around each one): the
// texture again (it tiles), its mirror image (the DS's flip), or the edge texels repeated.
enum class Edge { Clamp, Tile, Mirror };

// Index of texel i, which may be outside 0..n-1, with the edges extended that way
inline int edge_index(int i, int n, Edge e) {
    if (e == Edge::Tile) return (i % n + n) % n;
    if (e == Edge::Mirror) {
        int m = (i % (2 * n) + 2 * n) % (2 * n);
        return m < n ? m : 2 * n - 1 - m;
    }
    return std::clamp(i, 0, n - 1);
}

// How different two texels look: alpha weighs most, and the colour of two transparent
// texels doesn't count
inline int texel_diff(uint32_t p, uint32_t q) {
    int ap = (p >> 24) & 0x1F, aq = (q >> 24) & 0x1F;
    if (ap == 0 && aq == 0) return 0;
    int d = 4 * std::abs(ap - aq);
    for (int sh = 0; sh < 24; sh += 8) d += std::abs((int)((p >> sh) & 0x3F) - (int)((q >> sh) & 0x3F));
    return d;
}

// Whether a texture set to repeat really tiles along one axis: its last column (row)
// leads into its first about as smoothly as neighbouring columns (rows) inside it do.
// Many don't: a big picture cut into textures (the paths' cobblestones), or a sprite the
// game never repeats (the boulders). Tiling those brings the far edge in as a seam.
// Measured in Aldobá: textures that tile cross their edge at 0-1.5 times the usual
// difference between neighbours, cut ones mostly at 2.3-40 (the boulders, 6).
bool tiles(const uint32_t *in, int w, int h, bool along_x) {
    int n = along_x ? w : h, lines = along_x ? h : w;
    if (n < 4) return true;
    auto at = [&](int i, int j) { return along_x ? in[(size_t)j * w + i] : in[(size_t)i * w + j]; };
    double inner = 0, cross = 0;
    for (int j = 0; j < lines; j++) {
        for (int i = 0; i + 1 < n; i++) inner += texel_diff(at(i, j), at(i + 1, j));
        cross += texel_diff(at(n - 1, j), at(0, j));
    }
    inner /= (double)(n - 1) * lines;
    cross /= lines;
    return cross <= inner * 2.0 + 2.0;
}

// bits 16-19 of TEXIMAGE_PARAM: repeat S, repeat T, flip S, flip T
Edge edge_mode(const uint32_t *in, int w, int h, uint32_t wrap, bool along_x) {
    bool repeat = (wrap >> (along_x ? 0 : 1)) & 1, flip = (wrap >> (along_x ? 2 : 3)) & 1;
    if (!repeat) return Edge::Clamp;
    if (flip) return Edge::Mirror;
    return tiles(in, w, h, along_x) ? Edge::Tile : Edge::Clamp;
}

// Worker threads for xBRZ. A texture is scaled in bands of rows at the same time on
// these and on the calling thread, so a new area with many textures doesn't stall a frame.
class Workers {
public:
    // fn(0) .. fn(n - 1), spread over the workers and the calling thread; returns when all are done
    void run(int n, const std::function<void(int)> &fn) {
        if (n <= 1 || count() == 0) {
            for (int i = 0; i < n; i++) fn(i);
            return;
        }
        std::unique_lock<std::mutex> lk(mu_);
        fn_ = &fn;
        next_ = 0;
        tasks_ = n;
        left_ = n;
        gen_++;
        lk.unlock();
        wake_.notify_all();
        work();
        lk.lock();
        done_.wait(lk, [this] { return left_ == 0; });
        fn_ = nullptr;
    }

private:
    std::mutex mu_;
    std::condition_variable wake_, done_;
    const std::function<void(int)> *fn_ = nullptr;
    int next_ = 0, tasks_ = 0, left_ = 0;
    uint64_t gen_ = 0;

    // (a local static rather than std::call_once, which MinGW's win32-thread libstdc++
    // lacks; both are thread-safe)
    int count() {
        static const int n = [this] {
            int k = std::clamp((int)std::thread::hardware_concurrency() - 1, 0, 7);
            for (int i = 0; i < k; i++) std::thread([this] { loop(); }).detach();
            return k;
        }();
        return n;
    }

    void work() {
        for (;;) {
            int i;
            const std::function<void(int)> *fn;
            {
                std::lock_guard<std::mutex> g(mu_);
                if (!fn_ || next_ >= tasks_) return;
                i = next_++;
                fn = fn_;
            }
            (*fn)(i);
            std::lock_guard<std::mutex> g(mu_);
            if (--left_ == 0) done_.notify_all();
        }
    }

    void loop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(mu_);
                wake_.wait(lk, [&] { return gen_ != seen; });
                seen = gen_;
            }
            work();
        }
    }
};

// never destroyed: the workers wait on it until the program exits
Workers &g_workers = *new Workers;

// Dumped textures are encoded and written on a thread of their own: a PNG takes a few
// milliseconds, far more in a folder on the network or inside WSL, and a new area brings
// dozens. A file already there (from an earlier session) is left as it is.
class DumpWriter {
public:
    struct Job {
        std::string root, dir, name;   // texturas/, texturas/volcado, file name
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };

    std::atomic<uint64_t> done{0};   // written, or already in the folder

    void push(Job job) {
        std::lock_guard<std::mutex> g(mu_);
        if (!started_) {
            started_ = true;
            std::thread([this] { loop(); }).detach();
        }
        if (queue_.size() >= 2048) return;   // far behind: this one waits for another session
        queue_.push_back(std::move(job));
        wake_.notify_one();
    }

    // At exit: a few seconds at most for the files still queued, so none is cut in half.
    void finish() {
        for (int i = 0; i < 300; i++) {
            {
                std::lock_guard<std::mutex> g(mu_);
                if (queue_.empty() && !busy_) return;
            }
            SDL_Delay(10);
        }
    }

private:
    std::mutex mu_;
    std::condition_variable wake_;
    std::deque<Job> queue_;
    bool started_ = false, busy_ = false;
    std::string made_dir_;

    void loop() {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lk(mu_);
                busy_ = false;
                wake_.wait(lk, [this] { return !queue_.empty(); });
                job = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            if (job.dir != made_dir_) {
                // one level at a time: on a \\server\share path (a folder inside WSL
                // opened from Windows) SDL gives up on creating missing parent folders
                SDL_CreateDirectory(job.root.c_str());
                SDL_CreateDirectory(job.dir.c_str());
                made_dir_ = job.dir;
            }
            std::string path = job.dir + job.name;
            SDL_PathInfo info;
            if (SDL_GetPathInfo(path.c_str(), &info) || image_write_png(path, job.w, job.h, job.rgba.data())) done++;
        }
    }
};

// never destroyed either: its thread may still be writing when the program exits
DumpWriter &g_dumps = *new DumpWriter;

struct Replacement {
    std::string path;
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    bool tried = false;
};

class Enhancer final : public melonDS::TexcacheEnhancer {
public:
    int scale = 1;
    bool packs = false, dump = false;
    std::unordered_map<uint64_t, Replacement> pack;
    std::unordered_set<uint64_t> dumped;
    TexStats stats{};

    melonDS::u32 Scale(melonDS::u32 w, melonDS::u32 h) override {
        melonDS::u32 s = (melonDS::u32)scale;
        while (s > 1 && std::max(w, h) * s > 2048) s--;
        return s;
    }

    bool Enhance(const melonDS::u32 *in, melonDS::u32 w, melonDS::u32 h, melonDS::u32 fmt, melonDS::u32 wrap,
                 melonDS::u32 s, melonDS::u32 *out) override {
        (void)fmt;
        if (s <= 1 && !packs && !dump) return false;
        uint64_t t0 = SDL_GetTicksNS();
        size_t n = (size_t)w * h;
        uint64_t hash = XXH64(in, n * 4, ((uint64_t)w << 16) | h);
        bool cutout = true;   // alpha only 0 or 31: keep hard edges
        for (size_t i = 0; i < n && cutout; i++) {
            uint32_t a = in[i] >> 24;
            cutout = a == 0 || a == 31;
        }

        if (dump && dumped.insert(hash).second) write_dump(in, w, h, hash);

        bool done = false;
        if (packs) {
            auto it = pack.find(hash);
            if (it != pack.end() && load(it->second)) {
                resample(it->second, out, w * s, h * s, cutout);
                stats.replaced++;
                done = true;
            }
        }
        if (!done && s > 1) {
            Edge ex = edge_mode(in, (int)w, (int)h, wrap, true), ey = edge_mode(in, (int)w, (int)h, wrap, false);
            uint64_t key = hash * 0x9E3779B97F4A7C15ull + s + (uint64_t)((int)ex * 3 + (int)ey) * 16;
            auto c = cache.find(key);
            if (c != cache.end()) {
                memcpy(out, c->second.data(), c->second.size() * 4);
            } else {
                upscale(in, w, h, s, out, cutout, ex, ey);
                remember(key, out, n * s * s);
            }
            stats.enhanced++;
            done = true;
        }
        stats.ms += (double)(SDL_GetTicksNS() - t0) / 1e6;
        return done;
    }

    int reload_packs() {
        pack.clear();
        std::string root = data_dir() + "texturas";
        scan(root);
        stats.pack_files = (int)pack.size();
        Generation++;
        return (int)pack.size();
    }

private:
    // results of xBRZ, so a texture that leaves the cache and comes back isn't scaled again
    std::unordered_map<uint64_t, std::vector<uint32_t>> cache;
    std::deque<uint64_t> cache_order;
    size_t cache_bytes = 0;
    static constexpr size_t kCacheBudget = 256u << 20;
    std::vector<uint32_t> src, dst;

    void remember(uint64_t key, const uint32_t *px, size_t count) {
        size_t bytes = count * 4;
        if (bytes > kCacheBudget / 4) return;
        while (cache_bytes + bytes > kCacheBudget && !cache_order.empty()) {
            auto it = cache.find(cache_order.front());
            cache_order.pop_front();
            if (it == cache.end()) continue;
            cache_bytes -= it->second.size() * 4;
            cache.erase(it);
        }
        cache.emplace(key, std::vector<uint32_t>(px, px + count));
        cache_order.push_back(key);
        cache_bytes += bytes;
    }

    // xBRZ looks two texels around each one: a border of that width is added the way the
    // texture continues on screen (edge_mode), so tiled surfaces stay seamless and the
    // edges of the rest don't take colour from the far side.
    void upscale(const uint32_t *in, uint32_t w, uint32_t h, uint32_t s, uint32_t *out, bool cutout, Edge ex, Edge ey) {
        const int P = 2;
        int pw = (int)w + 2 * P, ph = (int)h + 2 * P;
        src.resize((size_t)pw * ph);
        dst.resize((size_t)pw * ph * s * s);
        for (int y = 0; y < ph; y++) {
            int sy = edge_index(y - P, (int)h, ey);
            for (int x = 0; x < pw; x++) {
                int sx = edge_index(x - P, (int)w, ex);
                src[(size_t)y * pw + x] = to_argb8(in[(size_t)sy * w + sx]);
            }
        }
        size_t dw = (size_t)pw * s, ow = (size_t)w * s;
        const int band = ph >= 128 ? 16 : 8;   // xBRZ: slices of 8-16 rows or more are efficient
        auto slice = [&](int t) {
            int y0 = t * band, y1 = std::min(ph, y0 + band);
            xbrz::scale(s, src.data(), dst.data(), pw, ph, xbrz::ColorFormat::ARGB, xbrz::ScalerCfg(), y0, y1);
            int oy0 = std::max(y0, P) * (int)s, oy1 = std::min(y1, P + (int)h) * (int)s;
            for (int y = oy0; y < oy1; y++) {
                const uint32_t *row = &dst[(size_t)y * dw + P * s];
                uint32_t *o = out + (size_t)(y - P * (int)s) * ow;
                for (size_t x = 0; x < ow; x++) o[x] = from_argb8(row[x], cutout);
            }
        };
        int tasks = (ph + band - 1) / band;
        if ((size_t)pw * ph * s * s >= 16384) g_workers.run(tasks, slice);
        else
            for (int t = 0; t < tasks; t++) slice(t);
    }

    bool load(Replacement &r) {
        if (!r.rgba.empty()) return true;
        if (r.tried) return false;
        r.tried = true;
        int w = 0, h = 0;
        uint8_t *px = image_load(r.path, w, h);
        if (!px) {
            fprintf(stderr, "[texturas] no se pudo leer %s\n", r.path.c_str());
            return false;
        }
        r.w = w;
        r.h = h;
        r.rgba.assign(px, px + (size_t)w * h * 4);
        image_free(px);
        return true;
    }

    // Box filter when shrinking, bilinear when enlarging.
    static void resample(const Replacement &r, uint32_t *out, uint32_t tw, uint32_t th, bool cutout) {
        float fx = (float)r.w / tw, fy = (float)r.h / th;
        for (uint32_t y = 0; y < th; y++) {
            for (uint32_t x = 0; x < tw; x++) {
                float acc[4] = {0, 0, 0, 0};
                if (fx >= 1.0f && fy >= 1.0f) {
                    int x0 = (int)(x * fx), x1 = std::max(x0 + 1, (int)((x + 1) * fx));
                    int y0 = (int)(y * fy), y1 = std::max(y0 + 1, (int)((y + 1) * fy));
                    x1 = std::min(x1, r.w);
                    y1 = std::min(y1, r.h);
                    int cnt = 0;
                    for (int yy = y0; yy < y1; yy++)
                        for (int xx = x0; xx < x1; xx++, cnt++)
                            for (int c = 0; c < 4; c++) acc[c] += r.rgba[((size_t)yy * r.w + xx) * 4 + c];
                    for (float &v : acc) v /= (float)std::max(cnt, 1);
                } else {
                    float sx = std::clamp((x + 0.5f) * fx - 0.5f, 0.0f, (float)r.w - 1);
                    float sy = std::clamp((y + 0.5f) * fy - 0.5f, 0.0f, (float)r.h - 1);
                    int ix = (int)sx, iy = (int)sy;
                    int jx = std::min(ix + 1, r.w - 1), jy = std::min(iy + 1, r.h - 1);
                    float ax = sx - ix, ay = sy - iy;
                    for (int c = 0; c < 4; c++) {
                        auto at = [&](int xx, int yy) { return (float)r.rgba[((size_t)yy * r.w + xx) * 4 + c]; };
                        float top = at(ix, iy) * (1 - ax) + at(jx, iy) * ax;
                        float bot = at(ix, jy) * (1 - ax) + at(jx, jy) * ax;
                        acc[c] = top * (1 - ay) + bot * ay;
                    }
                }
                out[(size_t)y * tw + x] = from_rgba((uint32_t)(acc[0] + 0.5f), (uint32_t)(acc[1] + 0.5f),
                                                    (uint32_t)(acc[2] + 0.5f), (uint32_t)(acc[3] + 0.5f), cutout);
            }
        }
    }

    void write_dump(const uint32_t *in, uint32_t w, uint32_t h, uint64_t hash) {
        DumpWriter::Job job;
        job.root = data_dir() + "texturas";
        job.dir = job.root + "/volcado";
        char name[96];
        snprintf(name, sizeof name, "/%ux%u_%016llx.png", w, h, (unsigned long long)hash);
        job.name = name;
        job.w = (int)w;
        job.h = (int)h;
        job.rgba.resize((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; i++) {
            uint32_t p = to_argb8(in[i]);
            job.rgba[i * 4 + 0] = (uint8_t)(p >> 16);
            job.rgba[i * 4 + 1] = (uint8_t)(p >> 8);
            job.rgba[i * 4 + 2] = (uint8_t)p;
            job.rgba[i * 4 + 3] = (uint8_t)(p >> 24);
        }
        g_dumps.push(std::move(job));
    }

    static bool hex16(const std::string &s, uint64_t &v) {
        if (s.size() != 16) return false;
        v = 0;
        for (char ch : s) {
            int d = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10
                  : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : -1;
            if (d < 0) return false;
            v = v << 4 | (uint64_t)d;
        }
        return true;
    }

    static SDL_EnumerationResult on_entry(void *ud, const char *dirname, const char *fname) {
        auto *self = static_cast<Enhancer *>(ud);
        std::string path = std::string(dirname) + fname;
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(path.c_str(), &info)) return SDL_ENUM_CONTINUE;
        if (info.type == SDL_PATHTYPE_DIRECTORY) {
            if (SDL_strcasecmp(fname, "volcado") != 0) self->scan(path);
            return SDL_ENUM_CONTINUE;
        }
        std::string name(fname);
        if (name.size() < 4 || SDL_strcasecmp(name.c_str() + name.size() - 4, ".png") != 0) return SDL_ENUM_CONTINUE;
        std::string stem = name.substr(0, name.size() - 4);
        uint64_t hash;
        if (stem.size() >= 16 && hex16(stem.substr(stem.size() - 16), hash)) self->pack[hash].path = path;
        return SDL_ENUM_CONTINUE;
    }

    void scan(const std::string &dir) { SDL_EnumerateDirectory(dir.c_str(), on_entry, this); }
};

Enhancer g_enh;
bool g_packs_loaded;

}  // namespace

void texenhance_configure(int scale, bool packs, bool dump) {
    melonDS::TexEnhancer = &g_enh;
    if (scale > 1) {
        // xBRZ builds a 64 MB colour-distance table the first time it runs (~50 ms): do
        // that now, on another thread, rather than in the middle of the first scene.
        static const bool warming = [] {
            std::thread([] {
                uint32_t in[16], out[64];   // varied colours: a flat image never reaches the table
                for (uint32_t i = 0; i < 16; i++) in[i] = 0xFF000000u | (i * 0x01234567u);
                xbrz::scale(2, in, out, 4, 4, xbrz::ColorFormat::ARGB);
            }).detach();
            return true;
        }();
        (void)warming;
    }
    if (packs && !g_packs_loaded) {
        g_packs_loaded = true;
        g_enh.reload_packs();
    }
    if (scale != g_enh.scale || packs != g_enh.packs || dump != g_enh.dump) {
        g_enh.scale = scale;
        g_enh.packs = packs;
        g_enh.dump = dump;
        g_enh.Generation++;
    }
}

int texenhance_reload_packs() {
    g_packs_loaded = true;
    return g_enh.reload_packs();
}

TexStats texenhance_stats() {
    TexStats s = g_enh.stats;
    s.dumped = g_dumps.done;
    return s;
}

void texenhance_finish() { g_dumps.finish(); }

}  // namespace rt
