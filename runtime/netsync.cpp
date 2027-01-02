// Local network: copies of the game on the same network share their progress.
//
// Each copy sends what it has as one UDP datagram (see Packet), broadcast on every
// network the computer is on, once a second and as soon as something changes; also
// straight to the copies it has heard from and to the IP written in F1 > Red local (for
// networks that do not pass broadcasts). Copies with another group name ignore it.
// Shared: the items (the inventory's flags), the quiver and bomb bag sizes, the heart
// containers and, unless F1 > Red local leaves them out, the story (the game's adventure
// flags) and the world (the marks it keeps of each course and room: chests opened, doors
// unlocked, switches...; and, between copies in the same scene, the marks that last only
// while Link is there: a switch pressed by one is pressed for the other). cheats.cpp.
//
// What another copy gets is given here too, as the game gives it (cheats.cpp), between
// frames. Each copy sends only what its own game did: a mark that came from another copy
// is not sent back as its own (sent back, a mark the game that set it has cleared since
// would come back to it: some are only for a while, a passenger on board, what an event
// is doing...). Nothing is taken away, but what the copy it came from takes away itself,
// in the same session: a mark its game clears goes from the copies that got it from it
// (if their games have not changed it), and an item it loses while it plays (a sword
// swapped for a better one, a cheat) goes from them too. A copy that starts its
// adventure again (it loads a file) starts a new session, and from a new session the
// others only add what they lack: loading an older file takes nothing from anyone. Of the
// passing marks, only what one copy does while both are in the scene.
#include "netsync.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>

#include "cheats.h"
#include "config.h"
#include "coop.h"
#include "i18n.h"
#include "ui.h"

namespace rt {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
using AddrLen = int;
void close_socket(Socket s) { closesocket(s); }
int last_error() { return WSAGetLastError(); }
bool in_use(int e) { return e == WSAEADDRINUSE; }
bool reset_by_peer(int e) { return e == WSAECONNRESET; }   // an ICMP "unreachable" for an earlier send
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
using AddrLen = socklen_t;
void close_socket(Socket s) { close(s); }
int last_error() { return errno; }
bool in_use(int e) { return e == EADDRINUSE; }
bool reset_by_peer(int e) { return e == ECONNREFUSED; }
#endif

constexpr uint64_t kSecond = 1000000000ull;

// What a copy has. In the datagram, little-endian:
//   0 u32 magic  4 u16 version  6 u16 bits: 1 in the adventure (what follows is valid),
//   2 the story is shared  8 u32 group (hash of its name)  12 u32 sender (random, per
//   run)  16 u32 session (random, new each time its adventure starts)  20 name, UTF-8,
//   24 bytes, zero-padded  44 u32 items[2]  52 u8 quiver, bomb bag, maximum health
//   (quarter hearts), 0  56 u32 story[32]  184 u32 courses[96]  568 u32 rooms[256][2]
//   2616 s32 scene (of the passing marks; -1 none)  2620 u32 the course's  2624 u8 rooms,
//   3 zero  2628 each room: u8 number, 3 zero, u32 marks[11]
//   (bits 4: the world is shared; story, world and passing marks zero when not shared)
struct Progress {
    uint32_t items[2] = {};
    uint8_t quiver = 0, bomb_bag = 0, health_max = 0;
    uint32_t story[32] = {};
    CheatWorld world;
    CheatCourseMarks marks;

    bool operator==(const Progress &o) const {
        return !memcmp(items, o.items, sizeof items) && quiver == o.quiver && bomb_bag == o.bomb_bag &&
               health_max == o.health_max && !memcmp(story, o.story, sizeof story) &&
               !memcmp(&world, &o.world, sizeof world) && marks.scene == o.marks.scene &&
               marks.course == o.marks.course && marks.rooms == o.marks.rooms &&
               !memcmp(marks.room, o.marks.room, sizeof marks.room) && !memcmp(marks.marks, o.marks.marks, sizeof marks.marks);
    }
};

constexpr uint32_t kMagic = 0x79735453;   // "STsy"
constexpr uint16_t kVersion = 3;          // 3: only what each copy's game did (0.3.0)
constexpr int kPacketSize = 2628;         // and 48 bytes per room of the passing marks
constexpr int kRoomBytes = 4 + 4 * CheatCourseMarks::kWords;
constexpr int kNameBytes = 24;

void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v), put16(p + 2, (uint16_t)(v >> 16)); }
uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

int bits(uint32_t v) {
    int n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

struct Peer {
    uint32_t id = 0;
    sockaddr_in addr{};
    std::string name;
    uint64_t last_ns = 0;
    bool in_game = false;
    // what it had when its progress was last applied here, in its session
    bool have_base = false;
    uint32_t session = 0;
    Progress base;
};

// The marks that came from other copies and are in this game as they came (its game has
// not cleared them since): not this copy's own, so not sent; and when the copy they
// came from clears one, it is cleared here too. The passing marks, of one visit to a
// scene: by room number.
struct Given {
    uint32_t story[32] = {};
    CheatWorld world;
    int scene = -1;
    uint32_t stage = 0;
    uint32_t course = 0;
    uint32_t rooms[256][CheatCourseMarks::kWords] = {};
};
Given g_given;

Socket g_sock = kNoSocket;
int g_port = 0;
uint64_t g_retry_ns;
std::string g_error, g_peer_error;
uint32_t g_id, g_session;
std::vector<Peer> g_peers;
std::vector<std::string> g_log;
std::vector<sockaddr_in> g_broadcasts;
uint64_t g_broadcasts_ns;
std::string g_peer_text = "\x01";   // lan_peer as last parsed (never a real value at first)
sockaddr_in g_peer_addr{};
bool g_peer_valid;
bool g_in_game, g_story_shared, g_world_shared;
uint64_t g_game_ns;                 // when this copy's adventure started
Progress g_sent;
bool g_sent_in_game;
uint64_t g_sent_ns;

uint32_t random32() {
    static std::mt19937 rng(std::random_device{}() ^ (uint32_t)SDL_GetTicksNS() ^ (uint32_t)time(nullptr));
    uint32_t v;
    do v = rng();
    while (v == 0);
    return v;
}

uint32_t group_hash() {
    std::string g = g_cfg.lan_group;
    while (!g.empty() && (g.back() == ' ' || g.back() == '\t')) g.pop_back();
    size_t start = g.find_first_not_of(" \t");
    g = start == std::string::npos ? "" : g.substr(start);
    if (g.empty()) g = "zelda";
    // another version of the game (the USA one...) is another group: its memory is not laid
    // out the same (the European one keeps the hash it always had)
    if (!game_is_reference()) g += std::string("\n") + game_version_id();
    uint32_t h = 2166136261u;   // FNV-1a, ASCII letters in either case alike
    for (unsigned char ch : g) h = (h ^ (ch < 128 ? (unsigned char)tolower(ch) : ch)) * 16777619u;
    return h;
}

std::string my_name() {
    if (!g_cfg.lan_name.empty()) return g_cfg.lan_name;
    static std::string host = [] {
        char b[256] = {};
        return gethostname(b, sizeof b - 1) == 0 && b[0] ? std::string(b) : std::string(tr("Jugador"));
    }();
    return host;
}

std::string address_text(const sockaddr_in &a) {
    char b[64] = {};
    inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
    return b;
}

void log_line(const std::string &text) {
    time_t t = time(nullptr);
    char when[16] = "";
    if (const tm *lt = localtime(&t)) strftime(when, sizeof when, "%H:%M", lt);
    g_log.push_back(std::string(when) + "  " + text);
    if (g_log.size() > 30) g_log.erase(g_log.begin());
    fprintf(stderr, "[lan] %s\n", text.c_str());
}

void close_net() {
    if (g_sock != kNoSocket) close_socket(g_sock);
    g_sock = kNoSocket;
    g_peers.clear();
}

bool open_net(int port) {
#ifdef _WIN32
    static bool wsa = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    if (!wsa) {
        g_error = tr("Windows no deja usar la red (WSAStartup).");
        return false;
    }
#endif
    Socket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNoSocket) {
        g_error = trf("No se pudo usar la red (socket, error %d).", last_error());
        return false;
    }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);   // two copies on one PC
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
    int room = 1 << 20;   // the other Link comes in datagrams of several KB, 30 a second
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&room, sizeof room);
#ifdef _WIN32
    u_long nonblocking = 1;
    ioctlsocket(s, FIONBIO, &nonblocking);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(s, (const sockaddr *)&a, sizeof a) != 0) {
        int e = last_error();
        g_error = in_use(e) ? trf("El puerto UDP %d ya lo usa otro programa.", port)
                            : trf("No se pudo abrir el puerto UDP %d (error %d).", port, e);
        close_socket(s);
        return false;
    }
    g_sock = s;
    g_port = port;
    g_error.clear();
    g_broadcasts_ns = 0;
    g_sent_ns = 0;
    return true;
}

// Where broadcasts go: everyone on each network this computer is on (a router does not
// pass 255.255.255.255 from every network card alike), and 255.255.255.255.
void find_broadcasts() {
    g_broadcasts.clear();
    auto add = [](uint32_t host_order) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(host_order);
        a.sin_port = htons((uint16_t)g_port);
        for (const sockaddr_in &b : g_broadcasts)
            if (b.sin_addr.s_addr == a.sin_addr.s_addr) return;
        g_broadcasts.push_back(a);
    };
    add(INADDR_BROADCAST);
#ifdef _WIN32
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
    }
    if (r != NO_ERROR) return;
    for (auto *ad = (IP_ADAPTER_ADDRESSES *)buf.data(); ad; ad = ad->Next) {
        if (ad->OperStatus != IfOperStatusUp || ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto *u = ad->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            uint32_t ip = ntohl(((const sockaddr_in *)u->Address.lpSockaddr)->sin_addr.s_addr);
            int prefix = u->OnLinkPrefixLength;
            if (prefix <= 0 || prefix >= 31) continue;
            add(ip | ~(0xFFFFFFFFu << (32 - prefix)));
        }
    }
#else
    ifaddrs *list = nullptr;
    if (getifaddrs(&list) != 0) return;
    for (ifaddrs *i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) ||
            !(i->ifa_flags & IFF_BROADCAST) || !i->ifa_broadaddr)
            continue;
        add(ntohl(((const sockaddr_in *)i->ifa_broadaddr)->sin_addr.s_addr));
    }
    freeifaddrs(list);
#endif
}

// F1 > Red local's "IP del otro PC": an IPv4 address, with :port when it is not ours.
void parse_peer() {
    if (g_peer_text == g_cfg.lan_peer) return;
    g_peer_text = g_cfg.lan_peer;
    g_peer_valid = false;
    g_peer_error.clear();
    std::string t = g_peer_text;
    t.erase(std::remove_if(t.begin(), t.end(), [](char ch) { return ch == ' ' || ch == '\t'; }), t.end());
    if (t.empty()) return;
    int port = g_cfg.lan_port;
    size_t colon = t.find(':');
    if (colon != std::string::npos) {
        port = atoi(t.c_str() + colon + 1);
        t.resize(colon);
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, t.c_str(), &a.sin_addr) != 1) {
        g_peer_error = tr("La IP del otro PC no es válida (tiene que ser como 192.168.1.20).");
        return;
    }
    g_peer_addr = a;
    g_peer_valid = true;
}

bool read_progress(Progress &p) {
    CheatState s;
    if (!cheats_read(s) || !cheats_read_story(p.story) || !cheats_read_world(p.world)) return false;
    cheats_read_course_marks(p.marks);
    p.items[0] = s.flags[0];
    p.items[1] = s.flags[1];
    p.quiver = (uint8_t)s.quiver;
    p.bomb_bag = (uint8_t)s.bomb_bag;
    p.health_max = (uint8_t)s.health_max;
    return true;
}

// What this game has of its own: what it has now, less what came from other copies. A
// given mark the game has cleared is its own again (if it sets it again, that is its own).
void keep_own(Progress &p) {
    Given &g = g_given;
    for (int i = 0; i < 32; i++) {
        g.story[i] &= p.story[i];
        p.story[i] &= ~g.story[i];
    }
    for (int i = 0; i < CheatWorld::kCourses; i++) {
        g.world.courses[i] &= p.world.courses[i];
        p.world.courses[i] &= ~g.world.courses[i];
    }
    for (int i = 0; i < CheatWorld::kRooms; i++)
        for (int j = 0; j < 2; j++) {
            g.world.rooms[i][j] &= p.world.rooms[i][j];
            p.world.rooms[i][j] &= ~g.world.rooms[i][j];
        }
    CheatCourseMarks &m = p.marks;
    if (m.scene != g.scene || m.stage != g.stage) {   // another visit: its marks start at zero
        g.scene = m.scene;
        g.stage = m.stage;
        g.course = 0;
        memset(g.rooms, 0, sizeof g.rooms);
    }
    if (m.scene < 0) return;
    g.course &= m.course;
    m.course &= ~g.course;
    for (int k = 0; k < m.rooms; k++)
        for (int j = 0; j < CheatCourseMarks::kWords; j++) {
            uint32_t &given = g.rooms[m.room[k]][j];
            given &= m.marks[k][j];
            m.marks[k][j] &= ~given;
        }
}

void send_progress(bool in_game, const Progress &p) {
    static std::vector<uint8_t> packet;
    int rooms = in_game && g_cfg.lan_world && p.marks.scene >= 0 ? std::min(p.marks.rooms, CheatCourseMarks::kRooms) : 0;
    int size = kPacketSize + kRoomBytes * rooms;
    packet.assign(size, 0);
    uint8_t *b = packet.data();
    put32(b, kMagic);
    put16(b + 4, kVersion);
    put16(b + 6, (uint16_t)((in_game ? 1 : 0) | (g_cfg.lan_story ? 2 : 0) | (g_cfg.lan_world ? 4 : 0)));
    put32(b + 8, group_hash());
    put32(b + 12, g_id);
    put32(b + 16, g_session);
    std::string name = my_name();
    size_t n = std::min(name.size(), (size_t)kNameBytes - 1);
    while (n > 0 && n < name.size() && ((unsigned char)name[n] & 0xC0) == 0x80) n--;   // whole UTF-8 letters
    memcpy(b + 20, name.data(), n);
    if (in_game) {
        put32(b + 44, p.items[0]);
        put32(b + 48, p.items[1]);
        b[52] = p.quiver;
        b[53] = p.bomb_bag;
        b[54] = p.health_max;
        if (g_cfg.lan_story)
            for (int i = 0; i < 32; i++) put32(b + 56 + 4 * i, p.story[i]);
        if (g_cfg.lan_world) {
            for (int i = 0; i < CheatWorld::kCourses; i++) put32(b + 184 + 4 * i, p.world.courses[i]);
            for (int i = 0; i < CheatWorld::kRooms; i++)
                for (int j = 0; j < 2; j++) put32(b + 568 + 8 * i + 4 * j, p.world.rooms[i][j]);
        }
        put32(b + 2616, (uint32_t)(rooms ? p.marks.scene : -1));
        if (rooms) {
            put32(b + 2620, p.marks.course);
            b[2624] = (uint8_t)rooms;
            for (int k = 0; k < rooms; k++) {
                uint8_t *q = b + kPacketSize + kRoomBytes * k;
                q[0] = p.marks.room[k];
                for (int j = 0; j < CheatCourseMarks::kWords; j++) put32(q + 4 + 4 * j, p.marks.marks[k][j]);
            }
        }
    } else {
        put32(b + 2616, (uint32_t)-1);
    }
    std::vector<sockaddr_in> to = g_broadcasts;
    if (g_peer_valid) to.push_back(g_peer_addr);
    for (const Peer &peer : g_peers) to.push_back(peer.addr);
    for (size_t i = 0; i < to.size(); i++) {
        bool dup = false;
        for (size_t j = 0; j < i && !dup; j++)
            dup = to[j].sin_addr.s_addr == to[i].sin_addr.s_addr && to[j].sin_port == to[i].sin_port;
        if (!dup) sendto(g_sock, (const char *)b, size, 0, (const sockaddr *)&to[i], sizeof to[i]);
    }
}

// The passing marks one has set since its last message, while both are in its scene.
bool new_marks(const CheatCourseMarks &now, const CheatCourseMarks &before, CheatCourseMarks &add) {
    add = CheatCourseMarks();
    if (now.scene < 0 || now.scene != before.scene) return false;
    add.scene = now.scene;
    add.course = now.course & ~before.course;
    bool any = add.course != 0;
    add.rooms = now.rooms;
    for (int i = 0; i < now.rooms; i++) {
        add.room[i] = now.room[i];
        int was = -1;
        for (int k = 0; k < before.rooms && was < 0; k++)
            if (before.room[k] == now.room[i]) was = k;
        for (int j = 0; j < CheatCourseMarks::kWords; j++) {
            add.marks[i][j] = now.marks[i][j] & ~(was >= 0 ? before.marks[was][j] : 0);
            any |= add.marks[i][j] != 0;
        }
    }
    return any;
}

// The passing marks one has cleared since its last message, while in its scene.
bool gone_marks(const CheatCourseMarks &now, const CheatCourseMarks &before, CheatCourseMarks &gone) {
    gone = CheatCourseMarks();
    if (now.scene < 0 || now.scene != before.scene) return false;
    gone.scene = now.scene;
    gone.course = before.course & ~now.course;
    bool any = gone.course != 0;
    gone.rooms = now.rooms;
    for (int i = 0; i < now.rooms; i++) {
        gone.room[i] = now.room[i];
        int was = -1;
        for (int k = 0; k < before.rooms && was < 0; k++)
            if (before.room[k] == now.room[i]) was = k;
        if (was < 0) continue;
        for (int j = 0; j < CheatCourseMarks::kWords; j++) {
            gone.marks[i][j] = before.marks[was][j] & ~now.marks[i][j];
            any |= gone.marks[i][j] != 0;
        }
    }
    return any;
}

// Of those passing marks (another copy's, in this scene), what this game has (set) or
// lacks (!set), and, with given, of what came from other copies; kept in out. False if
// none.
bool marks_here(const CheatCourseMarks &m, const CheatCourseMarks &mine, bool set, bool given, CheatCourseMarks &out) {
    out = m;
    const Given &g = g_given;
    bool same_visit = g.scene == mine.scene && g.stage == mine.stage;
    if (given && !same_visit) return false;
    out.course &= (set ? mine.course : ~mine.course) & (given ? g.course : ~0u);
    bool any = out.course != 0;
    for (int i = 0; i < out.rooms; i++) {
        int k = -1;
        for (int q = 0; q < mine.rooms && k < 0; q++)
            if (mine.room[q] == out.room[i]) k = q;
        for (int j = 0; j < CheatCourseMarks::kWords; j++) {
            uint32_t have = k >= 0 ? mine.marks[k][j] : 0;
            out.marks[i][j] &= (set ? have : ~have) & (given ? g.rooms[out.room[i]][j] : ~0u);
            any |= out.marks[i][j] != 0;
        }
    }
    return any;
}

// Another copy's progress, from its session: join (its first message here, or a new
// session) adds what it has and this copy lacks; after that, what it got since its last
// message, and the items it lost and the marks it cleared then.
void apply(Peer &peer, const Progress &r, bool join, bool story, bool world) {
    CheatState s;
    if (!cheats_read(s)) return;
    std::vector<std::string> what;
    auto item_name = [](int i) {
        const char *n = cheats_item_name(i);
        return n ? std::string(n) : trf("objeto %d", i);
    };
    uint32_t lost[2] = {join ? 0 : peer.base.items[0] & ~r.items[0], join ? 0 : peer.base.items[1] & ~r.items[1]};
    bool take = bits(lost[0]) + bits(lost[1]) <= 2;   // more at once is no item swap: left alone
    for (int i = 0; i < 64; i++) {
        uint32_t bit = 1u << (i & 31);
        int w = i >> 5;
        bool has = r.items[w] & bit, had = peer.base.items[w] & bit, mine = s.flags[w] & bit;
        if (has && !mine && (join || !had)) {
            cheats_set_item(i, true);
            what.push_back(item_name(i));
        } else if (take && (lost[w] & bit) && mine) {
            cheats_set_item(i, false);
            what.push_back(trf("sin %s", item_name(i).c_str()));
        }
    }
    // the sizes and the hearts only grow: the bigger one (after the items: a bow comes
    // with the small quiver)
    if (cheats_read(s)) {
        if (r.quiver > s.quiver && r.quiver <= 2) {
            cheats_set_quiver(r.quiver);
            what.push_back(r.quiver == 1 ? tr("carcaj mediano") : tr("carcaj grande"));
        }
        if (r.bomb_bag > s.bomb_bag && r.bomb_bag <= 2) {
            cheats_set_bomb_bag(r.bomb_bag);
            what.push_back(r.bomb_bag == 1 ? tr("bolsa de bombas mediana") : tr("bolsa de bombas grande"));
        }
        int hearts = (r.health_max + 3) / 4, mine = (s.health_max + 3) / 4;
        if (hearts > mine && hearts <= 16) {
            cheats_set_hearts(hearts);
            what.push_back(trf("%d corazones", hearts));
        }
    }
    // marks it cleared (since its last message) that this copy got from another and has
    // as they came: cleared here too (not told on screen: they were only for a while)
    int cleared = 0;
    Given &g = g_given;
    if (story) {
        uint32_t now[32], add[32], clear[32];
        int n = 0, nc = 0;
        if (cheats_read_story(now)) {
            for (int i = 0; i < 32; i++) {
                add[i] = (join ? r.story[i] : r.story[i] & ~peer.base.story[i]) & ~now[i];
                clear[i] = join ? 0 : peer.base.story[i] & ~r.story[i] & g.story[i] & now[i];
                g.story[i] = (g.story[i] | add[i]) & ~clear[i];
                n += bits(add[i]);
                nc += bits(clear[i]);
            }
            if (n) {
                cheats_add_story(add);
                what.push_back(n == 1 ? std::string(tr("avance de la historia (1 marca)"))
                                      : trf("avance de la historia (%d marcas)", n));
            }
            if (nc) cheats_clear_story(clear);
            cleared += nc;
        }
    }
    if (world) {
        CheatWorld now, add, clear;
        int n = 0, nc = 0;
        if (cheats_read_world(now)) {
            for (int i = 0; i < CheatWorld::kCourses; i++) {
                uint32_t had = join ? 0 : peer.base.world.courses[i];
                add.courses[i] = r.world.courses[i] & ~had & ~now.courses[i];
                clear.courses[i] = join ? 0 : had & ~r.world.courses[i] & g.world.courses[i] & now.courses[i];
                g.world.courses[i] = (g.world.courses[i] | add.courses[i]) & ~clear.courses[i];
                n += bits(add.courses[i]);
                nc += bits(clear.courses[i]);
            }
            for (int i = 0; i < CheatWorld::kRooms; i++)
                for (int j = 0; j < 2; j++) {
                    uint32_t had = join ? 0 : peer.base.world.rooms[i][j];
                    add.rooms[i][j] = r.world.rooms[i][j] & ~had & ~now.rooms[i][j];
                    clear.rooms[i][j] = had & ~r.world.rooms[i][j] & g.world.rooms[i][j] & now.rooms[i][j];
                    g.world.rooms[i][j] = (g.world.rooms[i][j] | add.rooms[i][j]) & ~clear.rooms[i][j];
                    n += bits(add.rooms[i][j]);
                    nc += bits(clear.rooms[i][j]);
                }
            if (n) {
                cheats_add_world(add);
                what.push_back(n == 1 ? std::string(tr("cofres, puertas e interruptores (1 marca)"))
                                      : trf("cofres, puertas e interruptores (%d marcas)", n));
            }
            if (nc) cheats_clear_world(clear);
            cleared += nc;
        }
        // what it did in the scene this copy is in too, since its last message
        CheatCourseMarks mine, did, add_marks, clear_marks;
        if (!join && cheats_read_course_marks(mine) && mine.scene == r.marks.scene) {
            if (g.scene != mine.scene || g.stage != mine.stage) {   // this copy's visit, as keep_own sees it
                g.scene = mine.scene;
                g.stage = mine.stage;
                g.course = 0;
                memset(g.rooms, 0, sizeof g.rooms);
            }
            if (gone_marks(r.marks, peer.base.marks, did) && marks_here(did, mine, true, true, clear_marks)) {
                cheats_clear_course_marks(clear_marks);
                g.course &= ~clear_marks.course;
                for (int i = 0; i < clear_marks.rooms; i++)
                    for (int j = 0; j < CheatCourseMarks::kWords; j++) {
                        g.rooms[clear_marks.room[i]][j] &= ~clear_marks.marks[i][j];
                        cleared += bits(clear_marks.marks[i][j]);
                    }
                cleared += bits(clear_marks.course);
            }
            if (new_marks(r.marks, peer.base.marks, did) && marks_here(did, mine, false, false, add_marks)) {
                cheats_add_course_marks(add_marks);
                g.course |= add_marks.course;
                for (int i = 0; i < add_marks.rooms; i++)
                    for (int j = 0; j < CheatCourseMarks::kWords; j++) g.rooms[add_marks.room[i]][j] |= add_marks.marks[i][j];
                what.push_back(tr("algo en esta zona (un interruptor, una puerta...)"));
            }
        }
    }
    if (cleared)
        log_line(cleared == 1 ? trf("%s: 1 marca que su juego ha quitado, quitada aquí también", peer.name.c_str())
                              : trf("%s: %d marcas que su juego ha quitado, quitadas aquí también", peer.name.c_str(), cleared));
    if (what.empty()) return;
    std::string text;
    for (const std::string &w : what) text += (text.empty() ? "" : ", ") + w;
    log_line(peer.name + ": " + text);
    osd_message("%s", trf("Red local (%s): %s", peer.name.c_str(), text.c_str()).c_str());
}

void receive(bool ready, bool apply_now) {
    uint64_t now = SDL_GetTicksNS();
    static std::vector<uint8_t> buf(65536);
    for (int count = 0; count < 64; count++) {
        uint8_t *b = buf.data();
        sockaddr_in from{};
        AddrLen len = sizeof from;
        int got = (int)recvfrom(g_sock, (char *)b, (int)buf.size(), 0, (sockaddr *)&from, &len);
        if (got < 0) {
            if (reset_by_peer(last_error())) continue;
            break;
        }
        if (got >= 16 && get32(b) == kCoopMagic) {   // the other Link (coop.cpp)
            if (get32(b + 8) != group_hash() || get32(b + 12) == g_id) continue;
            uint32_t id = get32(b + 12);
            auto it = std::find_if(g_peers.begin(), g_peers.end(), [id](const Peer &p) { return p.id == id; });
            coop_receive(b, got, it != g_peers.end() ? it->name : address_text(from));
            continue;
        }
        if (got < kPacketSize || get32(b) != kMagic || get16(b + 4) != kVersion) continue;
        int rooms = b[2624];
        if (rooms > CheatCourseMarks::kRooms || got < kPacketSize + kRoomBytes * rooms) continue;
        if (get32(b + 8) != group_hash() || get32(b + 12) == g_id) continue;
        uint32_t id = get32(b + 12);
        auto it = std::find_if(g_peers.begin(), g_peers.end(), [id](const Peer &p) { return p.id == id; });
        if (it == g_peers.end()) {
            g_peers.push_back(Peer());
            it = g_peers.end() - 1;
            it->id = id;
        }
        Peer &peer = *it;
        char name[kNameBytes + 1] = {};
        memcpy(name, b + 20, kNameBytes);
        bool fresh = peer.last_ns == 0;
        peer.addr = from;
        peer.name = name[0] ? name : "?";
        peer.last_ns = now;
        if (fresh) log_line(trf("%s (%s) se ha unido", peer.name.c_str(), address_text(from).c_str()));
        uint16_t flags = get16(b + 6);
        peer.in_game = flags & 1;
        // a new adventure here joins again (see netsync_frame); paused, later
        if (!peer.in_game || !ready || !apply_now) continue;
        Progress r;
        r.items[0] = get32(b + 44);
        r.items[1] = get32(b + 48);
        r.quiver = b[52];
        r.bomb_bag = b[53];
        r.health_max = b[54];
        for (int i = 0; i < 32; i++) r.story[i] = get32(b + 56 + 4 * i);
        for (int i = 0; i < CheatWorld::kCourses; i++) r.world.courses[i] = get32(b + 184 + 4 * i);
        for (int i = 0; i < CheatWorld::kRooms; i++)
            for (int j = 0; j < 2; j++) r.world.rooms[i][j] = get32(b + 568 + 8 * i + 4 * j);
        r.marks.scene = (int32_t)get32(b + 2616);
        if (r.marks.scene >= 0) {
            r.marks.course = get32(b + 2620);
            r.marks.rooms = rooms;
            for (int k = 0; k < rooms; k++) {
                const uint8_t *q = b + kPacketSize + kRoomBytes * k;
                r.marks.room[k] = q[0];
                for (int j = 0; j < CheatCourseMarks::kWords; j++) r.marks.marks[k][j] = get32(q + 4 + 4 * j);
            }
        }
        uint32_t session = get32(b + 16);
        bool join = !peer.have_base || peer.session != session;
        apply(peer, r, join, g_cfg.lan_story && (flags & 2), g_cfg.lan_world && (flags & 4));
        peer.have_base = true;
        peer.session = session;
        peer.base = r;
    }
}

}  // namespace

void netsync_frame(bool game_runs) {
    Config &c = g_cfg;
    if (!c.lan_sync) {
        if (g_sock != kNoSocket) {
            close_net();
            log_line(tr("Compartir desactivado"));
        }
        g_error.clear();
        return;
    }
    uint64_t now = SDL_GetTicksNS();
    if (g_sock != kNoSocket && g_port != c.lan_port) close_net();
    if (g_sock == kNoSocket) {
        if (now < g_retry_ns) return;
        g_retry_ns = now + 5 * kSecond;
        if (!g_id) g_id = random32();
        if (!open_net(c.lan_port)) return;
        log_line(trf("Buscando otras partidas (grupo \"%s\", puerto %d)",
                     c.lan_group.empty() ? "zelda" : c.lan_group.c_str(), c.lan_port));
    }
    if (now - g_broadcasts_ns > 10 * kSecond || !g_broadcasts_ns) {   // the computer may change networks
        find_broadcasts();
        g_broadcasts_ns = now;
    }
    parse_peer();

    // this copy's adventure: a new one is a new session, and every other copy joins again
    Progress mine;
    bool in_game = read_progress(mine);
    if (in_game && !g_in_game) {
        g_session = random32();
        g_game_ns = now;
        g_given = Given();   // what the file has is this copy's own
    }
    if (in_game != g_in_game || c.lan_story != g_story_shared || c.lan_world != g_world_shared)
        for (Peer &p : g_peers) p.have_base = false;
    g_in_game = in_game;
    g_story_shared = c.lan_story;
    g_world_shared = c.lan_world;
    // a few seconds in, so that a file being loaded is all there
    bool ready = in_game && now - g_game_ns >= 3 * kSecond;

    receive(ready, game_runs);
    if (ready) read_progress(mine);
    if (in_game) keep_own(mine);   // what goes out: this game's own
    // once a second, and as soon as the progress changes (a quarter of a second apart)
    bool changed = ready != g_sent_in_game || (ready && !(mine == g_sent));
    if (now - g_sent_ns >= kSecond || (changed && now - g_sent_ns >= kSecond / 4)) {
        send_progress(ready, mine);
        g_sent = mine;
        g_sent_in_game = ready;
        g_sent_ns = now;
    }
    // copies not heard from for a minute are gone
    for (size_t i = g_peers.size(); i-- > 0;)
        if (g_peers[i].last_ns + 60 * kSecond < now) {
            log_line(trf("%s se ha ido", g_peers[i].name.c_str()));
            g_peers.erase(g_peers.begin() + (long)i);
        }
}

void netsync_send_ghost(std::vector<uint8_t> &packet) {
    if (g_sock == kNoSocket || packet.size() < 16) return;
    put32(packet.data() + 8, group_hash());
    put32(packet.data() + 12, g_id);
    uint64_t now = SDL_GetTicksNS();
    std::vector<sockaddr_in> to;
    if (g_peer_valid) to.push_back(g_peer_addr);
    for (const Peer &peer : g_peers)
        if (peer.last_ns + 10 * kSecond > now) to.push_back(peer.addr);
    for (size_t i = 0; i < to.size(); i++) {
        bool dup = false;
        for (size_t j = 0; j < i && !dup; j++)
            dup = to[j].sin_addr.s_addr == to[i].sin_addr.s_addr && to[j].sin_port == to[i].sin_port;
        if (!dup)
            sendto(g_sock, (const char *)packet.data(), (int)packet.size(), 0, (const sockaddr *)&to[i], sizeof to[i]);
    }
}

void netsync_status(NetsyncStatus &s) {
    s = NetsyncStatus();
    s.on = g_cfg.lan_sync;
    s.in_game = g_in_game;
    s.error = !g_error.empty() ? g_error : g_peer_error;
    uint64_t now = SDL_GetTicksNS();
    for (const Peer &p : g_peers) {
        NetsyncStatus::Peer q;
        q.name = p.name;
        q.address = address_text(p.addr);
        q.seconds = p.last_ns < now ? (float)((now - p.last_ns) / 1e9) : 0.0f;
        q.in_game = p.in_game;
        s.peers.push_back(q);
    }
    s.log = g_log;
}

}  // namespace rt
