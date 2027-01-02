// Entry point: settings, the window, the ROM, melonDS (direct boot, in the system
// language the game is to use), then the recompiled ARM9 program.
//
//   spirit-tracks [rom.nds] [--game=rom.nds] [--data=folder]
//   spirit-tracks --check-rom=rom.nds
// Without a ROM the ROM is the one the user picked before (kept in the ini); the first
// time, or when that file is gone, the program asks for it (setup.cpp) instead of
// searching the disk. The save file goes next to the ROM (.sav) unless the user chose
// another one. --data (or RECOMPLAUNCHER_DATA, set by RecompLauncher) is the one folder
// the program writes to: settings, log, screenshots, texture packs and the save.
// --check-rom only checks a ROM, without a window, for RecompLauncher's setup step
// (recomplauncher.json "prepare"): it prints "wrong-input game <why>" and exits with 20
// when it is not one this program runs, with the versions that are.
//
// Exit codes (named in recomplauncher.json): 20 not the ROM this port runs, 21 the ROM
// can't be read, 22 no usable OpenGL / window, 23 melonDS refused the ROM.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#include "Args.h"
#include "NDS.h"
#include "NDSCart.h"
#include "SPI_Firmware.h"
#include "config.h"
#include "i18n.h"
#include "langpack.h"
#include "machine.h"
#include "ui.h"
#include "version.h"

#ifdef _WIN32
// Laptops with two GPUs (NVIDIA Optimus, AMD PowerXpress): run on the dedicated one.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace rt {
std::string g_save_path;
}

using namespace melonDS;

namespace {

enum ExitCode : int { kExitRom = 20, kExitRomRead = 21, kExitVideo = 22, kExitCart = 23 };

const char *kTitle = "Zelda: Spirit Tracks";

void error_box(const std::string &msg) {
    fprintf(stderr, "%s\n", msg.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kTitle, msg.c_str(), nullptr);
}

std::unique_ptr<u8[]> read_file(const std::string &path, u32 &len) {
    SDL_IOStream *io = SDL_IOFromFile(path.c_str(), "rb");
    if (!io) return nullptr;
    Sint64 n = SDL_GetIOSize(io);
    if (n <= 0 || n > (1 << 30)) {
        SDL_CloseIO(io);
        return nullptr;
    }
    auto buf = std::make_unique<u8[]>((size_t)n);
    size_t got = SDL_ReadIO(io, buf.get(), (size_t)n);
    SDL_CloseIO(io);
    if (got != (size_t)n) return nullptr;
    len = (u32)n;
    return buf;
}

std::string absolute(const std::string &path) {
    if (path.empty() || path[0] == '/' || path[0] == '\\' || (path.size() > 1 && path[1] == ':')) return path;
    char *cwd = SDL_GetCurrentDirectory();
    std::string r = cwd ? std::string(cwd) + path : path;
    SDL_free(cwd);
    return r;
}

#ifndef _WIN32
bool is_wsl() {
    FILE *f = fopen("/proc/sys/kernel/osrelease", "r");
    if (!f) return false;
    char buf[256] = {};
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "microsoft") || strstr(buf, "Microsoft") || strstr(buf, "WSL");
}
#endif

// The messages go to spirit-tracks.log in the data folder: always on Windows (a windowed
// program has no console), on Linux when a data folder is given or in the release build
// (ST_LOG_FILE). The previous run's stays as spirit-tracks.previous.log.
void open_log() {
#if !defined(_WIN32) && !defined(ST_LOG_FILE)
    if (!rt::data_dir_given()) return;
#endif
    std::string log = rt::data_dir() + "spirit-tracks.log", old = rt::data_dir() + "spirit-tracks.previous.log";
    SDL_RemovePath(old.c_str());
    SDL_RenamePath(log.c_str(), old.c_str());
    if (FILE *f = freopen(log.c_str(), "w", stderr)) setvbuf(f, nullptr, _IONBF, 0);
}

// --check-rom: the launcher shows the last lines printed, the reason on one line.
int check_rom(const std::string &path) {
    rt::ui_language_set(rt::kUiAuto);
    const RProgram *prog = nullptr;
    std::string why = rt::rom_problem(path, &prog);
    if (why.empty()) {
        printf("%s\n", rt::trf("Correcto: Zelda: Spirit Tracks, versión de %s.", rt::tr(prog->name)).c_str());
        fflush(stdout);
        return 0;
    }
    for (char &ch : why)
        if (ch == '\n') ch = ' ';
    size_t dbl;
    while ((dbl = why.find("  ")) != std::string::npos) why.erase(dbl, 1);
    printf("wrong-input game %s\n", why.c_str());
    fflush(stdout);
    return kExitRom;
}

}  // namespace

int main(int argc, char **argv) {
    rt::frontend_keep_args(argc, argv);   // for a restart (F1 > Sistema)
    // the ROM (--game=path, --game path, or the path alone) and the data folder
    std::string game_arg, data_arg, check_arg, bad_args;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto option = [&](const char *name, std::string &out) {
            size_t n = strlen(name);
            if (a == name && i + 1 < argc) {
                out = argv[++i];
                return true;
            }
            if (a.size() > n && a.compare(0, n, name) == 0 && a[n] == '=') {
                out = a.substr(n + 1);
                return true;
            }
            return false;
        };
        if (option("--game", game_arg) || option("--data", data_arg) || option("--check-rom", check_arg)) continue;
        if (!a.empty() && a[0] != '-') game_arg = a;
        else bad_args += " " + a;
    }
    if (!check_arg.empty()) return check_rom(absolute(check_arg));
    if (data_arg.empty())
        if (const char *v = getenv("RECOMPLAUNCHER_DATA")) data_arg = v;
    rt::set_data_dir(data_arg);
    open_log();
    fprintf(stderr, "[rt] Spirit Tracks Recomp %s\n", ST_VERSION);
    if (!bad_args.empty()) fprintf(stderr, "[rt] unknown options:%s\n", bad_args.c_str());
    if (rt::data_dir_given()) fprintf(stderr, "[rt] data folder %s\n", rt::data_dir().c_str());
#ifndef _WIN32
    // WSL: draw on the real GPU through Direct3D 12 (the NVIDIA one if there is one), and
    // without Mesa's driver thread: as fast here, and one less place for that driver's
    // texture upload deadlock (see TexcacheUploadViaBuffer in video.cpp) to hide.
    if (is_wsl()) {
        setenv("GALLIUM_DRIVER", "d3d12", 0);
        setenv("MESA_D3D12_DEFAULT_ADAPTER_NAME", "NVIDIA", 0);
        setenv("GALLIUM_THREAD", "0", 0);
    }
#endif
    rt::config_load();
    rt::ui_language_set(rt::g_cfg.menu_language);
    // RecompLauncher's Big Picture mode (a controller and a TV): full screen, this time
    if (const char *mode = getenv("RECOMPLAUNCHER_MODE"))
        if (strcmp(mode, "bigpicture") == 0 && !rt::g_cfg.fullscreen) rt::g_cfg.fullscreen = rt::g_fullscreen_once = true;

    std::string error;
    if (!rt::frontend_init(kTitle, error)) {
        error_box(error);
        return kExitVideo;
    }

    // the ROM: the command line, else the one the user picked before, else ask
    std::string rom_path, save_choice = rt::g_cfg.save;
    if (!game_arg.empty()) {
        rom_path = absolute(game_arg);
        std::string why = rt::rom_problem(rom_path);
        if (!why.empty()) {
            error_box(why + "\n\n" + rom_path);
            return kExitRom;
        }
        if (rom_path != rt::g_cfg.rom) save_choice.clear();
    } else {
        std::string notice;
        rom_path = rt::g_cfg.rom;
        if (!rom_path.empty()) {
            std::string why = rt::rom_problem(rom_path);
            if (!why.empty()) notice = rt::tr("No he podido usar el juego que elegiste la última vez: elígelo de nuevo.");
        }
        if (rom_path.empty() || !notice.empty() || getenv("ST_SETUP_SHOT")) {
            if (!rt::setup_choose_game(rom_path, save_choice, notice)) return 0;
            rom_path = absolute(rom_path);
        }
    }
    u32 rom_len = 0;
    std::unique_ptr<u8[]> rom = read_file(rom_path, rom_len);
    if (!rom) {
        error_box(rt::trf("No se pudo leer la ROM: %s", rom_path.c_str()));
        return kExitRomRead;
    }
    // the version of the game (checked again: the file may have changed since it was chosen)
    std::string why = rt::rom_problem_data(rom.get(), rom_len, &rt::g_game);
    if (!rt::g_game) {
        error_box(why + "\n\n" + rom_path);
        return kExitRom;
    }
    fprintf(stderr, "[rt] game: %s (%s)\n", rt::g_game->name, rt::g_game->gamecode);
    rt::g_cfg.rom = rom_path;
    rt::g_cfg.save = save_choice;
    if (!getenv("ST_SAVE")) rt::config_save();   // remember the choice now, not only at exit

    rt::g_save_path = save_choice.empty() ? rt::default_save_path(rom_path) : save_choice;
    if (const char *v = getenv("ST_SAVE")) rt::g_save_path = v;   // debug: use another save file
    size_t slash = rt::g_save_path.find_last_of("/\\");
    if (slash != std::string::npos) SDL_CreateDirectory(rt::g_save_path.substr(0, slash).c_str());   // saves/ the first time
    u32 save_len = 0;
    auto save = read_file(rt::g_save_path, save_len);
    fprintf(stderr, "[rt] ROM %s\n[rt] save %s%s\n", rom_path.c_str(), rt::g_save_path.c_str(),
            save ? "" : " (new)");

    // a language pack: its texts in place of those of one of the game's languages
    if (const rt::LangPack *pack = rt::langpack_active()) {
        std::string why;
        std::vector<std::string> notes;
        if (rt::langpack_apply(*pack, rom, rom_len, why, notes)) {
            rt::langpack_notice() = notes.empty() ? rt::trf("Paquete de idioma: %s", pack->name.c_str())
                                                  : rt::trf("Paquete de idioma: %s (%d avisos en spirit-tracks.log)",
                                                            pack->name.c_str(), (int)notes.size());
        } else {
            rt::langpack_failed();
            rt::langpack_notice() = rt::trf("No se pudo usar el paquete de idioma «%s»: %s", pack->name.c_str(), why.c_str());
        }
        for (const std::string &n : notes) fprintf(stderr, "[rt] language pack %s: %s\n", pack->id.c_str(), n.c_str());
    } else if (!rt::g_cfg.language_pack.empty()) {
        const rt::LangPack *p = rt::langpack_find(rt::g_cfg.language_pack);
        rt::langpack_notice() = p ? rt::trf("El paquete de idioma «%s» se basa en un idioma que tu versión del juego no trae (%s).",
                                            p->name.c_str(), rt::language_name(p->base))
                                  : rt::trf("No está el paquete de idioma «%s» (en la carpeta idiomas).",
                                            rt::g_cfg.language_pack.c_str());
    }
    if (!rt::langpack_notice().empty()) fprintf(stderr, "[rt] %s\n", rt::langpack_notice().c_str());

    // the game shows its text in the DS's system language
    int lang = rt::game_language();
    const rt::LangPack *pack = rt::langpack_active();
    fprintf(stderr, "[rt] language %s%s%s%s\n", rt::language_name(lang), pack ? " with the language pack " : "",
            pack ? pack->id.c_str() : "", !pack && rt::g_cfg.language == rt::kLangAuto ? " (the computer's)" : "");
    NDSArgs args;
    args.JIT = std::nullopt;
    for (auto &ud : args.Firmware.GetUserData()) {
        ud.Settings = (u16)((ud.Settings & ~7u) | (u16)lang);
        const char16_t name[] = u"Link";   // the console owner's name, offered as the hero's name
        memset(ud.Nickname, 0, sizeof ud.Nickname);
        memcpy(ud.Nickname, name, 4 * sizeof(char16_t));
        ud.NameLength = 4;
        ud.UpdateChecksum();
    }

    auto *m = new rt::Machine(std::move(args));
    rt::M = m;
    NDS::Current = m;

    NDSCart::NDSCartArgs cart_args{};
    if (save) {
        cart_args.SRAM = std::move(save);
        cart_args.SRAMLength = save_len;
    }
    auto cart = NDSCart::ParseROM(std::move(rom), rom_len, nullptr, std::move(cart_args));
    if (!cart) {
        error_box(rt::tr("melonDS no pudo cargar la ROM."));
        return kExitCart;
    }
    m->SetNDSCart(std::move(cart));
    m->Reset();
    std::string rom_name = rom_path.substr(rom_path.find_last_of("/\\") + 1);
    m->SetupDirectBoot(rom_name);
    {
        time_t t = time(nullptr);
        struct tm lt;
#ifdef _WIN32
        localtime_s(&lt, &t);
#else
        localtime_r(&t, &lt);
#endif
        m->RTC.SetDateTime(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);
        // debug: one fixed time, so that a run with the same input (ST_INPUT) plays the same
        if (getenv("ST_FIXED_TIME")) m->RTC.SetDateTime(2026, 12, 30, 12, 0, 0);
    }
    m->Start();

    rt::frontend_attach(*m);

    rt::init_dispatch();
    rt::import_arm9_state(&rt::g_cpu);
    rt::map_memory();
    rt::watch_setup();
    rt::g_cpu.r[15] = rt::game_addrs().entry;
    m->StartFrame();
    m->Sync(&rt::g_cpu);
    rt::run_game();
}
