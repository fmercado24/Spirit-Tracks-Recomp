#include "langpack.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>

#include "config.h"
#include "i18n.h"

namespace rt {
namespace {

const char *const kBaseFolder[] = {"", "English", "French", "German", "Italian", "Spanish"};
const struct { const char *code; int lang; } kBaseCodes[] = {
    {"en", kLangEnglish}, {"fr", kLangFrench}, {"de", kLangGerman}, {"it", kLangItalian}, {"es", kLangSpanish}};

bool g_failed = false;

uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t rd32(const uint8_t *p) { return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }
void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
void put16(std::string &s, uint32_t v) { s += (char)(v & 0xFF), s += (char)(v >> 8 & 0xFF); }
void pad(std::vector<uint8_t> &v, size_t to) { v.resize((v.size() + to - 1) / to * to, 0); }

std::string lower(std::string s) {
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

bool load(const std::string &path, std::string &out) {
    size_t n = 0;
    void *p = SDL_LoadFile(path.c_str(), &n);
    if (!p) return false;
    out.assign((const char *)p, n);
    SDL_free(p);
    return true;
}

bool is_dir(const std::string &path) {
    SDL_PathInfo info;
    return SDL_GetPathInfo(path.c_str(), &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

// the files under dir (its own and its folders'), as paths relative to it with '/'
void list_files(const std::string &dir, const std::string &rel, std::vector<std::string> &out, int depth = 0) {
    std::vector<std::string> names;
    SDL_EnumerateDirectory(
        dir.c_str(),
        [](void *user, const char *, const char *name) {
            static_cast<std::vector<std::string> *>(user)->push_back(name);
            return SDL_ENUM_CONTINUE;
        },
        &names);
    std::sort(names.begin(), names.end());
    for (const std::string &n : names) {
        if (is_dir(dir + n)) {
            if (depth < 8) list_files(dir + n + "/", rel + n + "/", out, depth + 1);
        } else {
            out.push_back(rel + n);
        }
    }
}

std::vector<LangPack> scan() {
    std::vector<LangPack> out;
    std::string root = data_dir() + "idiomas/";
    std::vector<std::string> dirs;
    SDL_EnumerateDirectory(
        root.c_str(),
        [](void *user, const char *, const char *name) {
            static_cast<std::vector<std::string> *>(user)->push_back(name);
            return SDL_ENUM_CONTINUE;
        },
        &dirs);
    for (const std::string &d : dirs) {
        LangPack p;
        p.id = d;
        p.dir = root + d + "/";
        std::string ini;
        if (!load(p.dir + "idioma.ini", ini)) continue;
        size_t pos = 0;
        while (pos < ini.size()) {
            size_t end = ini.find('\n', pos);
            if (end == std::string::npos) end = ini.size();
            std::string line = trim(ini.substr(pos, end - pos));
            pos = end + 1;
            if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line = line.substr(3);
            size_t eq = line.find('=');
            if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
            std::string key = lower(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
            if (key == "name") p.name = value;
            else if (key == "language") p.language = lower(value);
            else if (key == "base") {
                for (auto &b : kBaseCodes)
                    if (lower(value) == b.code || lower(value) == lower(kBaseFolder[b.lang])) p.base = b.lang;
            }
        }
        if (!p.base) {
            fprintf(stderr, "[rt] language pack %s: no base= (es, en, fr, de, it) in idioma.ini\n", d.c_str());
            continue;
        }
        if (p.name.empty()) p.name = d;
        out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const LangPack &a, const LangPack &b) { return a.name < b.name; });
    return out;
}

// --- text files -------------------------------------------------------------------------

// UTF-8 to code points; false if it isn't UTF-8
bool utf8_decode(const std::string &s, std::u32string &out) {
    out.clear();
    for (size_t i = 0; i < s.size();) {
        uint8_t c = (uint8_t)s[i];
        int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (n < 0 || (n > 0 && i + n >= s.size())) return false;
        char32_t cp = n == 0 ? c : n == 1 ? c & 0x1F : n == 2 ? c & 0x0F : c & 0x07;
        for (int k = 1; k <= n; k++) {
            uint8_t t = (uint8_t)s[i + k];
            if ((t & 0xC0) != 0x80) return false;
            cp = cp << 6 | (t & 0x3F);
        }
        out += cp;
        i += n + 1;
    }
    return true;
}

std::string utf8(const std::u32string &s) {
    std::string out;
    for (char32_t c : s) {
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 0x3F));
        else if (c < 0x10000) out += (char)(0xE0 | c >> 12), out += (char)(0x80 | (c >> 6 & 0x3F)), out += (char)(0x80 | (c & 0x3F));
        else out += (char)(0xF0 | c >> 18), out += (char)(0x80 | (c >> 12 & 0x3F)), out += (char)(0x80 | (c >> 6 & 0x3F)), out += (char)(0x80 | (c & 0x3F));
    }
    return out;
}

// A pack's text file: {message number: text}. Lines "@<number>" start a message; lines
// starting with # before the first one are comments.
bool read_text_file(const std::string &src, std::map<int, std::u32string> &out, std::string &error) {
    std::u32string all;
    if (!utf8_decode(src, all)) {
        error = "not UTF-8";
        return false;
    }
    if (!all.empty() && all[0] == 0xFEFF) all.erase(0, 1);
    std::vector<std::u32string> lines;
    size_t pos = 0;
    while (true) {
        size_t end = all.find(U'\n', pos);
        std::u32string line = all.substr(pos, end == std::u32string::npos ? std::u32string::npos : end - pos);
        if (!line.empty() && line.back() == U'\r') line.pop_back();
        lines.push_back(line);
        if (end == std::u32string::npos) break;
        pos = end + 1;
    }
    int cur = -1;
    std::u32string text;
    bool first_line = true;
    auto finish = [&] {
        if (cur >= 0) out[cur] = text;
    };
    for (size_t n = 0; n < lines.size(); n++) {
        const std::u32string &line = lines[n];
        // a header: @ and digits, then only spaces
        size_t k = 1;
        bool header = !line.empty() && line[0] == U'@' && line.size() > 1;
        int num = 0;
        while (header && k < line.size() && line[k] >= U'0' && line[k] <= U'9' && num < 100000) num = num * 10 + (int)(line[k++] - U'0');
        if (header) header = k > 1;
        for (size_t j = k; header && j < line.size(); j++)
            if (line[j] != U' ' && line[j] != U'\t') header = false;
        if (header) {
            finish();
            if (out.count(num)) {
                error = "line " + std::to_string(n + 1) + ": message @" + std::to_string(num) + " twice";
                return false;
            }
            cur = num;
            text.clear();
            first_line = true;
        } else if (cur < 0) {
            if (!trim(utf8(line)).empty() && line[0] != U'#') {
                error = "line " + std::to_string(n + 1) + ": text before the first @number line";
                return false;
            }
        } else {
            if (n == lines.size() - 1 && line.empty()) break;   // the file's own final line break
            if (!first_line) text += U'\n';
            text += line;
            first_line = false;
        }
    }
    finish();
    return true;
}

int hexval(char32_t c) {
    return c >= U'0' && c <= U'9' ? (int)(c - U'0') : c >= U'a' && c <= U'f' ? (int)(c - U'a' + 10) : -1;
}

// A message's text to the game's bytes: UTF-16LE, with its codes [group.type:params]
bool encode(const std::u32string &t, std::string &out, std::set<char32_t> &used, std::string &error) {
    out.clear();
    for (size_t i = 0; i < t.size();) {
        char32_t c = t[i];
        if (c == U'[' && i + 1 < t.size() && t[i + 1] == U'[') {
            put16(out, '[');
            used.insert(U'[');
            i += 2;
            continue;
        }
        if (c == U'[') {
            size_t j = i + 1;
            auto hex_run = [&](int max, uint32_t &v) {
                int n = 0;
                v = 0;
                while (j < t.size() && hexval(t[j]) >= 0 && n < max) v = v << 4 | (uint32_t)hexval(t[j++]), n++;
                return n > 0;
            };
            uint32_t g = 0, ty = 0;
            std::string params;
            bool ok = hex_run(2, g) && j < t.size() && t[j++] == U'.' && hex_run(4, ty);
            if (ok && j < t.size() && t[j] == U':') {
                j++;
                std::string hex;
                while (j < t.size() && hexval(t[j]) >= 0) hex += (char)t[j++];
                ok = hex.size() % 2 == 0;
                for (size_t k = 0; ok && k < hex.size(); k += 2)
                    params += (char)(hexval((char32_t)hex[k]) << 4 | hexval((char32_t)hex[k + 1]));
                bool first = true;
                while (ok && j < t.size() && t[j] == U'|') {   // the words of a plural: 4.1 only
                    j++;
                    if (g != 4 || ty != 1) ok = false;
                    if (!first) put16(params, 0);
                    first = false;
                    while (ok && j < t.size() && t[j] != U'|' && t[j] != U']' && t[j] != U'\n') {
                        if (t[j] > 0xFFFF) ok = false;
                        put16(params, t[j]);
                        used.insert(t[j]);
                        j++;
                    }
                }
            }
            ok = ok && j < t.size() && t[j] == U']' && 6 + params.size() <= 0xFF;
            if (!ok) {
                error = "a [ that is no code (write [[ for a [): " + utf8(t.substr(i, 20));
                return false;
            }
            put16(out, 0x1A);
            out += (char)(6 + params.size());
            out += (char)g;
            put16(out, ty);
            out += params;
            i = j + 1;
            continue;
        }
        if (c > 0xFFFF || (c < 0x20 && c != U'\n')) {
            error = "a character that can't be in a message: U+" + std::to_string((unsigned)c);
            return false;
        }
        put16(out, c);
        if (c != U'\n') used.insert(c);
        i++;
    }
    return true;
}

// --- BMG message files --------------------------------------------------------------------

struct Bmg {
    std::vector<uint8_t> head;
    std::vector<std::vector<uint8_t>> sections;   // each whole: magic, size, body
    int inf = -1, dat = -1;
    uint16_t count = 0, esz = 0;
    std::vector<std::string> msgs;   // UTF-16LE with the codes, without the final 0000
};

bool bmg_parse(const uint8_t *d, size_t n, Bmg &b) {
    if (n < 0x20 || memcmp(d, "MESGbmg1", 8) != 0 || d[16] != 2) return false;
    b.head.assign(d, d + 0x20);
    uint32_t nsec = rd32(d + 12);
    size_t off = 0x20;
    for (uint32_t s = 0; s < nsec && s < 16; s++) {
        if (off + 8 > n) return false;
        uint32_t sz = rd32(d + off + 4);
        if (sz < 8 || sz > (16u << 20)) return false;
        std::vector<uint8_t> sec(sz, 0);
        memcpy(sec.data(), d + off, std::min<size_t>(sz, n - off));   // the last can be cut short
        if (!memcmp(sec.data(), "INF1", 4)) b.inf = (int)b.sections.size();
        if (!memcmp(sec.data(), "DAT1", 4)) b.dat = (int)b.sections.size();
        b.sections.push_back(std::move(sec));
        off += sz;
    }
    if (b.inf < 0 || b.dat < 0) return false;
    const std::vector<uint8_t> &inf = b.sections[b.inf], &dat = b.sections[b.dat];
    if (inf.size() < 16) return false;
    b.count = rd16(&inf[8]);
    b.esz = rd16(&inf[10]);
    if (b.esz < 4 || 16 + (size_t)b.count * b.esz > inf.size()) return false;
    for (int i = 0; i < b.count; i++) {
        size_t o = 8 + rd32(&inf[16 + i * b.esz]), j = o;
        if (o > dat.size()) return false;
        while (j + 1 < dat.size()) {
            uint16_t c = rd16(&dat[j]);
            if (c == 0) break;
            j += c == 0x1A && j + 2 < dat.size() ? std::max<uint8_t>(dat[j + 2], 2) : 2;
        }
        b.msgs.emplace_back((const char *)dat.data() + o, (const char *)dat.data() + std::min(j, dat.size()));
    }
    return true;
}

std::vector<uint8_t> bmg_build(const Bmg &b) {
    std::vector<uint8_t> dat = {'D', 'A', 'T', '1', 0, 0, 0, 0, 0, 0};   // offset 0: the empty message
    std::map<std::string, uint32_t> where = {{"", 0}};
    std::vector<uint32_t> offsets;
    for (const std::string &m : b.msgs) {
        auto it = where.find(m);
        if (it == where.end()) {
            it = where.emplace(m, (uint32_t)(dat.size() - 8)).first;
            dat.insert(dat.end(), m.begin(), m.end());
            dat.push_back(0), dat.push_back(0);
        }
        offsets.push_back(it->second);
    }
    pad(dat, 32);
    wr32(&dat[4], (uint32_t)dat.size());
    std::vector<uint8_t> out = b.head;
    for (size_t s = 0; s < b.sections.size(); s++) {
        if ((int)s == b.dat) {
            out.insert(out.end(), dat.begin(), dat.end());
            continue;
        }
        std::vector<uint8_t> sec = b.sections[s];
        if ((int)s == b.inf)
            for (size_t i = 0; i < offsets.size(); i++) wr32(&sec[16 + i * b.esz], offsets[i]);
        out.insert(out.end(), sec.begin(), sec.end());
    }
    wr32(&out[8], (uint32_t)out.size());
    return out;
}

// --- LZ10 -----------------------------------------------------------------------------------

bool lz10_decompress(const uint8_t *d, size_t n, std::vector<uint8_t> &out) {
    if (n < 4 || d[0] != 0x10) return false;
    size_t size = d[1] | d[2] << 8 | d[3] << 16, i = 4;
    out.clear();
    out.reserve(size);
    while (out.size() < size) {
        if (i >= n) return false;
        uint8_t flags = d[i++];
        for (int b = 0; b < 8 && out.size() < size; b++) {
            if (flags & (0x80 >> b)) {
                if (i + 1 >= n) return false;
                unsigned x = d[i] << 8 | d[i + 1];
                i += 2;
                size_t disp = (x & 0xFFF) + 1, len = (x >> 12) + 3;
                if (disp > out.size()) return false;
                for (size_t k = 0; k < len; k++) out.push_back(out[out.size() - disp]);
            } else {
                if (i >= n) return false;
                out.push_back(d[i++]);
            }
        }
    }
    return true;
}

std::vector<uint8_t> lz10_compress(const std::vector<uint8_t> &in) {
    std::vector<uint8_t> out = {0x10, (uint8_t)in.size(), (uint8_t)(in.size() >> 8), (uint8_t)(in.size() >> 16)};
    size_t i = 0;
    while (i < in.size()) {
        size_t flag_at = out.size();
        out.push_back(0);
        for (int b = 0; b < 8 && i < in.size(); b++) {
            size_t best = 0, best_disp = 0;
            size_t max_len = std::min<size_t>(18, in.size() - i);
            for (size_t disp = 1; disp <= 4096 && disp <= i; disp++) {
                size_t len = 0;
                while (len < max_len && in[i + len] == in[i + len - disp]) len++;
                if (len > best) best = len, best_disp = disp;
                if (best == max_len) break;
            }
            if (best >= 3) {
                out[flag_at] |= (uint8_t)(0x80 >> b);
                unsigned x = (unsigned)((best - 3) << 12 | (best_disp - 1));
                out.push_back((uint8_t)(x >> 8)), out.push_back((uint8_t)x);
                i += best;
            } else {
                out.push_back(in[i++]);
            }
        }
    }
    pad(out, 4);
    return out;
}

// --- NFTR fonts ---------------------------------------------------------------------------

struct Nftr {
    std::vector<uint8_t> head, finf;
    uint8_t cw = 0, ch = 0, baseline = 0, maxw = 0, bpp = 0, flags = 0;
    uint16_t bpg = 0;
    std::vector<uint8_t> glyphs;
    std::vector<std::array<uint8_t, 3>> widths;
    struct Cmap {
        uint16_t first, last, type;
        std::vector<uint8_t> data;   // what follows the block's 12 bytes of fields
    };
    std::vector<Cmap> cmaps;

    int count() const { return bpg ? (int)(glyphs.size() / bpg) : 0; }

    bool parse(const std::vector<uint8_t> &d) {
        if (d.size() < 0x10 || memcmp(d.data(), "RTFN", 4) != 0) return false;
        uint16_t hs = rd16(&d[0xC]);
        if (hs < 0x10 || hs + 0x1C > d.size() || memcmp(&d[hs], "FNIF", 4) != 0) return false;
        head.assign(d.begin(), d.begin() + hs);
        uint32_t fsz = rd32(&d[hs + 4]);
        if (fsz < 0x1C || hs + fsz > d.size()) return false;
        finf.assign(d.begin() + hs, d.begin() + hs + fsz);
        uint32_t pg = rd32(&finf[0x10]), pw = rd32(&finf[0x14]), pm = rd32(&finf[0x18]);
        auto in = [&](uint32_t p, uint32_t n) { return p >= 8 && (size_t)p + n <= d.size(); };
        if (!in(pg, 8) || memcmp(&d[pg - 8], "PLGC", 4) != 0) return false;
        cw = d[pg], ch = d[pg + 1], bpg = rd16(&d[pg + 2]), baseline = d[pg + 4], maxw = d[pg + 5];
        bpp = d[pg + 6], flags = d[pg + 7];
        uint32_t gsz = rd32(&d[pg - 4]);
        if (!bpg || !bpp || bpp > 8 || gsz < 16 || !in(pg, gsz - 8) || (size_t)cw * ch * bpp > bpg * 8u) return false;
        int n = (int)((gsz - 16) / bpg);
        glyphs.assign(d.begin() + pg + 8, d.begin() + pg + 8 + (size_t)n * bpg);
        widths.assign(n, {finf[0x0C], finf[0x0D], finf[0x0E]});
        for (int guard = 0; pw && guard < 64; guard++) {
            if (!in(pw, 8) || memcmp(&d[pw - 8], "HDWC", 4) != 0) return false;
            uint16_t first = rd16(&d[pw]), last = rd16(&d[pw + 2]);
            if (last < first || !in(pw + 8, (last - first + 1) * 3u)) return false;
            for (int g = first; g <= last && g < n; g++)
                widths[g] = {d[pw + 8 + 3 * (g - first)], d[pw + 9 + 3 * (g - first)], d[pw + 10 + 3 * (g - first)]};
            pw = rd32(&d[pw + 4]);
        }
        for (int guard = 0; pm && guard < 64; guard++) {
            if (!in(pm, 12) || memcmp(&d[pm - 8], "PAMC", 4) != 0) return false;
            Cmap c{rd16(&d[pm]), rd16(&d[pm + 2]), rd16(&d[pm + 4]), {}};
            size_t len = c.type == 0 ? 2 : c.type == 1 ? 2u * (c.last - c.first + 1) : c.type == 2 && in(pm + 12, 2) ? 2 + 4u * rd16(&d[pm + 12]) : 0;
            if (!len || c.last < c.first || !in(pm + 12, (uint32_t)len)) return false;
            c.data.assign(d.begin() + pm + 12, d.begin() + pm + 12 + len);
            cmaps.push_back(std::move(c));
            pm = rd32(&d[pm + 8]);
        }
        return !cmaps.empty();
    }

    int glyph_of(char32_t c) const {
        for (const Cmap &m : cmaps) {
            if (c < m.first || c > m.last) continue;
            if (m.type == 0) return rd16(&m.data[0]) + (int)(c - m.first);
            if (m.type == 1) {
                uint16_t g = rd16(&m.data[2 * (c - m.first)]);
                if (g != 0xFFFF) return g;
                continue;
            }
            for (int k = 0, n = rd16(&m.data[0]); k < n; k++)
                if (rd16(&m.data[2 + 4 * k]) == c) return rd16(&m.data[4 + 4 * k]);
        }
        return -1;
    }

    using Pixels = std::vector<std::vector<uint8_t>>;
    Pixels pixels(int g) const {
        Pixels px(ch, std::vector<uint8_t>(cw));
        const uint8_t *b = &glyphs[(size_t)g * bpg];
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++) {
                int k = (y * cw + x) * bpp;
                px[y][x] = (uint8_t)(b[k / 8] >> (8 - bpp - k % 8) & ((1 << bpp) - 1));
            }
        return px;
    }

    void add(char32_t c, const Pixels &px, const std::array<uint8_t, 3> &w) {
        int g = count();
        glyphs.resize(glyphs.size() + bpg, 0);
        uint8_t *b = &glyphs[(size_t)g * bpg];
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++) {
                int k = (y * cw + x) * bpp;
                b[k / 8] |= (uint8_t)(px[y][x] << (8 - bpp - k % 8));
            }
        widths.push_back(w);
        for (Cmap &m : cmaps)
            if (m.type == 1 && c >= m.first && c <= m.last) {
                wr16(&m.data[2 * (c - m.first)], (uint32_t)g);
                return;
            }
        Cmap *scan = nullptr;
        for (Cmap &m : cmaps)
            if (m.type == 2) scan = &m;
        if (!scan) {
            cmaps.push_back({0, 0xFFFF, 2, {0, 0}});
            scan = &cmaps.back();
        }
        int n = rd16(&scan->data[0]), at = 0;
        while (at < n && rd16(&scan->data[2 + 4 * at]) < c) at++;
        uint8_t pair[4];
        wr16(pair, c), wr16(pair + 2, (uint32_t)g);
        scan->data.insert(scan->data.begin() + 2 + 4 * at, pair, pair + 4);
        wr16(&scan->data[0], (uint32_t)n + 1);
    }

    std::vector<uint8_t> build() const {
        std::vector<uint8_t> out = head, sec;
        size_t finf_at = out.size();
        out.insert(out.end(), finf.begin(), finf.end());
        pad(out, 4);
        size_t pg = out.size() + 8;
        sec = {'P', 'L', 'G', 'C', 0, 0, 0, 0, cw, ch, (uint8_t)bpg, (uint8_t)(bpg >> 8), baseline, maxw, bpp, flags};
        sec.insert(sec.end(), glyphs.begin(), glyphs.end());
        pad(sec, 4);
        wr32(&sec[4], (uint32_t)sec.size());
        out.insert(out.end(), sec.begin(), sec.end());
        size_t pw = out.size() + 8;
        sec = {'H', 'D', 'W', 'C', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        wr16(&sec[10], (uint32_t)count() - 1);
        for (auto &w : widths) sec.insert(sec.end(), w.begin(), w.end());
        pad(sec, 4);
        wr32(&sec[4], (uint32_t)sec.size());
        out.insert(out.end(), sec.begin(), sec.end());
        size_t pm = out.size() + 8, prev_next = 0;
        for (const Cmap &m : cmaps) {
            if (prev_next) wr32(&out[prev_next], (uint32_t)(out.size() + 8));
            sec = {'P', 'A', 'M', 'C', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            wr16(&sec[8], m.first), wr16(&sec[10], m.last), wr16(&sec[12], m.type);
            sec.insert(sec.end(), m.data.begin(), m.data.end());
            pad(sec, 4);
            wr32(&sec[4], (uint32_t)sec.size());
            prev_next = out.size() + 16;
            out.insert(out.end(), sec.begin(), sec.end());
        }
        wr32(&out[finf_at + 0x10], (uint32_t)pg);
        wr32(&out[finf_at + 0x14], (uint32_t)pw);
        wr32(&out[finf_at + 0x18], (uint32_t)pm);
        wr32(&out[8], (uint32_t)out.size());
        wr16(&out[0xE], (uint32_t)(3 + cmaps.size()));
        return out;
    }
};

// Letters made from others: the accented letter (á) with its accent swapped for the
// mark of another (the tilde of ñ).
struct Made {
    char32_t letter, accented, base, donor, donor_plain;
};
const Made kMade[] = {
    {U'ã', U'á', U'a', U'ñ', U'n'}, {U'õ', U'ó', U'o', U'ñ', U'n'},
    {U'Ã', U'Á', U'A', U'Ñ', U'N'}, {U'Õ', U'Ó', U'O', U'Ñ', U'N'},
};

using Pixels = Nftr::Pixels;

int top_row(const Pixels &px) {
    for (size_t y = 0; y < px.size(); y++)
        for (uint8_t v : px[y])
            if (v) return (int)y;
    return -1;
}

bool empty_row(const Pixels &px, int y) {
    for (uint8_t v : px[y])
        if (v) return false;
    return true;
}

// The rows of the mark on top of a letter: those above the first empty row under its top,
// or, with no such gap, those above where the plain letter starts (when the rest is it).
bool mark_rows(const Pixels &acc, const Pixels &plain, int &top, int &bottom) {
    top = top_row(acc);
    if (top < 0) return false;
    for (int y = top; y < (int)acc.size(); y++)
        if (empty_row(acc, y)) {
            for (int k = y; k < (int)acc.size(); k++)
                if (!empty_row(acc, k)) return bottom = y - 1, true;
            break;
        }
    int pt = top_row(plain);
    if (pt <= top) return false;
    for (int y = pt; y < (int)acc.size(); y++)
        if (acc[y] != plain[y]) return false;
    bottom = pt - 1;
    return true;
}

double x_center(const Pixels &px, int top, int bottom) {
    int lo = 1 << 20, hi = -1;
    for (int y = top; y <= bottom; y++)
        for (int x = 0; x < (int)px[y].size(); x++)
            if (px[y][x]) lo = std::min(lo, x), hi = std::max(hi, x);
    return hi < 0 ? -1 : (lo + hi) / 2.0;
}

bool make_letter(const Nftr &f, const Made &m, Pixels &out, std::array<uint8_t, 3> &w) {
    int ga = f.glyph_of(m.accented), gb = f.glyph_of(m.base), gd = f.glyph_of(m.donor), gp = f.glyph_of(m.donor_plain);
    if (ga < 0 || gb < 0 || gd < 0 || gp < 0 || ga >= f.count() || gb >= f.count() || gd >= f.count() || gp >= f.count())
        return false;
    Pixels acc = f.pixels(ga), base = f.pixels(gb), donor = f.pixels(gd), plain = f.pixels(gp);
    int at, ab, dt, db;
    if (!mark_rows(acc, base, at, ab)) return false;
    if (!mark_rows(donor, plain, dt, db)) {
        // the mark touches the letter: take as many rows as the accent has
        dt = top_row(donor);
        db = dt + (ab - at);
        if (dt < 0 || db >= (int)donor.size()) return false;
    }
    double ca = x_center(acc, at, ab), cd = x_center(donor, dt, db);
    if (ca < 0 || cd < 0) return false;
    int dx = (int)(ca - cd + 100.5) - 100, dy = ab - db;
    out = acc;
    for (int y = at; y <= ab; y++) std::fill(out[y].begin(), out[y].end(), 0);
    for (int y = dt; y <= db; y++)
        for (int x = 0; x < (int)donor[y].size(); x++)
            if (donor[y][x] && y + dy >= 0 && y + dy < (int)out.size() && x + dx >= 0 && x + dx < (int)out[0].size())
                out[y + dy][x + dx] = donor[y][x];
    w = f.widths[ga];
    return true;
}

// --- the ROM's files ------------------------------------------------------------------------

struct Nitro {
    std::map<std::string, uint32_t> ids;   // path -> file id
    uint32_t fat = 0, files = 0;
};

bool nitro_read(const uint8_t *rom, uint32_t len, Nitro &n) {
    uint32_t fnt = rd32(rom + 0x40), fnt_size = rd32(rom + 0x44);
    n.fat = rd32(rom + 0x48);
    n.files = rd32(rom + 0x4C) / 8;
    if ((uint64_t)fnt + fnt_size > len || (uint64_t)n.fat + n.files * 8ull > len || fnt_size < 8) return false;
    const uint8_t *base = rom + fnt, *end = base + fnt_size;
    std::function<bool(uint16_t, const std::string &, int)> walk = [&](uint16_t dir, const std::string &prefix, int depth) {
        if (depth > 16 || (size_t)(dir & 0xFFF) * 8 + 8 > fnt_size) return false;
        const uint8_t *e = base + (dir & 0xFFF) * 8;
        const uint8_t *p = base + rd32(e);
        uint32_t file = rd16(e + 4);
        while (p < end && *p) {
            int tl = *p++, nl = tl & 0x7F;
            if (p + nl > end) return false;
            std::string name((const char *)p, nl);
            p += nl;
            if (tl & 0x80) {
                if (p + 2 > end) return false;
                uint16_t sub = rd16(p);
                p += 2;
                if (!walk(sub, prefix + name + "/", depth + 1)) return false;
            } else {
                n.ids[prefix + name] = file++;
            }
        }
        return p < end;
    };
    return walk(0xF000, "", 0);
}

std::string file_of(const uint8_t *rom, const Nitro &n, uint32_t id) {
    uint32_t s = rd32(rom + n.fat + id * 8), e = rd32(rom + n.fat + id * 8 + 4);
    return std::string((const char *)rom + s, (const char *)rom + e);
}

}  // namespace

const std::vector<LangPack> &langpacks() {
    static const std::vector<LangPack> packs = scan();
    return packs;
}

const LangPack *langpack_find(const std::string &id) {
    for (const LangPack &p : langpacks())
        if (p.id == id) return &p;
    return nullptr;
}

bool langpack_usable(const LangPack &p) { return p.base && (game_languages() & (1u << p.base)); }

const LangPack *langpack_auto() {
    static const char *const game_codes[] = {"", "en", "fr", "de", "it", "es"};
    for (const std::string &code : preferred_languages()) {
        for (int l = kLangEnglish; l <= kLangSpanish; l++)
            if (code == game_codes[l] && (game_languages() & (1u << l))) return nullptr;
        for (const LangPack &p : langpacks())
            if (p.language == code && langpack_usable(p)) return &p;
    }
    return nullptr;
}

const LangPack *langpack_active() {
    if (g_failed) return nullptr;
    if (!g_cfg.language_pack.empty()) {
        const LangPack *p = langpack_find(g_cfg.language_pack);
        return p && langpack_usable(*p) ? p : nullptr;
    }
    return g_cfg.language == kLangAuto ? langpack_auto() : nullptr;
}

void langpack_failed() { g_failed = true; }

std::string &langpack_notice() {
    static std::string notice;
    return notice;
}

bool langpack_apply(const LangPack &p, std::unique_ptr<uint8_t[]> &rom, uint32_t &len, std::string &why,
                    std::vector<std::string> &notes) {
    Nitro nitro;
    if (len < 0x200 || !nitro_read(rom.get(), len, nitro)) {
        why = tr("No se puede leer la lista de archivos de la ROM.");
        return false;
    }
    std::string folder = kBaseFolder[p.base];
    std::map<uint32_t, std::vector<uint8_t>> replace;   // file id -> its new contents
    std::set<char32_t> used;
    int texts = 0, messages = 0;

    // a text file in place of a message file
    auto apply_text = [&](const std::string &file, const std::string &rom_path) {
        auto it = nitro.ids.find(rom_path);
        if (it == nitro.ids.end()) {
            notes.push_back(file + ": the game has no " + rom_path);
            return;
        }
        std::string src, err;
        std::map<int, std::u32string> text;
        if (!load(p.dir + file, src) || !read_text_file(src, text, err)) {
            notes.push_back(file + ": " + (err.empty() ? "can't be read" : err));
            return;
        }
        std::string orig = file_of(rom.get(), nitro, it->second);
        Bmg bmg;
        if (!bmg_parse((const uint8_t *)orig.data(), orig.size(), bmg)) {
            notes.push_back(rom_path + ": not a message file the port knows");
            return;
        }
        for (auto &[i, t] : text) {
            std::string bytes;
            if (i >= bmg.count) {
                notes.push_back(file + " @" + std::to_string(i) + ": " + rom_path + " has messages 0-" +
                                std::to_string(bmg.count - 1));
            } else if (!encode(t, bytes, used, err)) {
                notes.push_back(file + " @" + std::to_string(i) + ": " + err);
            } else {
                bmg.msgs[i] = bytes;
                messages++;
            }
        }
        replace[it->second] = bmg_build(bmg);
        texts++;
    };

    std::vector<std::string> files;
    list_files(p.dir + "Message/", "", files);
    for (const std::string &f : files)
        if (f.size() > 4 && f.compare(f.size() - 4, 4, ".txt") == 0 && f.find('/') == std::string::npos)
            apply_text("Message/" + f, folder + "/Message/" + f.substr(0, f.size() - 4) + ".bmg");
    files.clear();
    list_files(p.dir + "archivos/", "", files);
    for (const std::string &f : files) {
        auto it = nitro.ids.find(f);
        if (it != nitro.ids.end()) {
            std::string data;
            if (load(p.dir + "archivos/" + f, data)) replace[it->second].assign(data.begin(), data.end());
            else notes.push_back("archivos/" + f + ": can't be read");
        } else if (f.size() > 4 && f.compare(f.size() - 4, 4, ".txt") == 0) {
            apply_text("archivos/" + f, f.substr(0, f.size() - 4) + ".bmg");
        } else {
            notes.push_back("archivos/" + f + ": the game has no such file");
        }
    }
    if (replace.empty()) {
        why = tr("El paquete no tiene ningún texto que se pueda usar.");
        return false;
    }

    // the letters the texts use that the fonts lack
    for (auto &[path, id] : nitro.ids) {
        if (path.compare(0, 5, "Font/") != 0 || path.size() < 5 || path.compare(path.size() - 5, 5, ".nftr") != 0)
            continue;
        std::string src = file_of(rom.get(), nitro, id);
        std::vector<uint8_t> raw;
        bool packed = lz10_decompress((const uint8_t *)src.data(), src.size(), raw);
        if (!packed) raw.assign(src.begin(), src.end());
        Nftr font;
        if (!font.parse(raw)) {
            notes.push_back(path + ": not a font the port knows");
            continue;
        }
        int added = 0;
        for (const Made &m : kMade) {
            if (!used.count(m.letter) || font.glyph_of(m.letter) >= 0) continue;
            Pixels px;
            std::array<uint8_t, 3> w;
            if (make_letter(font, m, px, w)) {
                font.add(m.letter, px, w);
                added++;
            } else {   // the credits' fonts draw them differently: only the log says so
                fprintf(stderr, "[rt] language pack %s: %s: can't make %s\n", p.id.c_str(), path.c_str(),
                        utf8(std::u32string(1, m.letter)).c_str());
            }
        }
        if (added) {
            std::vector<uint8_t> built = font.build();
            replace[id] = packed ? lz10_compress(built) : built;
        }
    }
    if (auto it = nitro.ids.find("Font/DSZ2_msg.nftr"); it != nitro.ids.end()) {   // the dialogue font
        std::string src = file_of(rom.get(), nitro, it->second);
        std::vector<uint8_t> raw;
        Nftr font;
        if (lz10_decompress((const uint8_t *)src.data(), src.size(), raw) && font.parse(raw))
            for (char32_t c : used) {
                bool made = false;
                for (const Made &m : kMade) made = made || m.letter == c;
                if (!made && font.glyph_of(c) < 0)
                    notes.push_back("the game's fonts have no " + utf8(std::u32string(1, c)));
            }
    }

    // the new files go after the last one, where the cartridge is empty
    uint32_t end = rd32(rom.get() + 0x80);
    for (uint32_t i = 0; i < nitro.files; i++) end = std::max(end, rd32(rom.get() + nitro.fat + i * 8 + 4));
    uint64_t need = (end + 0x1FFull) & ~0x1FFull;
    for (auto &[id, data] : replace) need = (need + data.size() + 0x1FF) & ~0x1FFull;
    if (need > (512u << 20)) {
        why = tr("El paquete no cabe en el cartucho.");
        return false;
    }
    if (need > len) {
        uint32_t size = len;
        while (size < need) size *= 2;
        std::unique_ptr<uint8_t[]> bigger(new uint8_t[size]);
        memcpy(bigger.get(), rom.get(), len);
        memset(bigger.get() + len, 0xFF, size - len);
        rom = std::move(bigger);
        len = size;
    }
    uint32_t at = (end + 0x1FF) & ~0x1FFu;
    for (auto &[id, data] : replace) {
        memcpy(rom.get() + at, data.data(), data.size());
        wr32(rom.get() + nitro.fat + id * 8, at);
        wr32(rom.get() + nitro.fat + id * 8 + 4, at + (uint32_t)data.size());
        at = (at + (uint32_t)data.size() + 0x1FF) & ~0x1FFu;
    }
    fprintf(stderr, "[rt] language pack %s (%s): %d text files, %d messages, %d files in all\n", p.id.c_str(),
            p.name.c_str(), texts, messages, (int)replace.size());
    return true;
}

}  // namespace rt
