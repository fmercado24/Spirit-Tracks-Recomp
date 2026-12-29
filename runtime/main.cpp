// Entry point: settings, the window, the ROM, melonDS (direct boot, Spanish system
// language), then the recompiled ARM9 program.
//
//   spirit-tracks [rom.nds]
// Without an argument the ROM is the one the user picked before (kept in the ini); the
// first time, or when that file is gone, the program asks for it (setup.cpp) instead of
// searching the disk. The save file goes next to the ROM (.sav) unless the user chose
// another one.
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
#include "machine.h"
#include "ui.h"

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

}  // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
    // a windowed program has no console: keep the messages in a log next to it
    if (FILE *f = freopen((rt::base_dir() + "spirit-tracks.log").c_str(), "w", stderr)) setvbuf(f, nullptr, _IONBF, 0);
#else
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

    std::string error;
    if (!rt::frontend_init(kTitle, error)) {
        error_box(error);
        return 1;
    }

    // the ROM: the command line, else the one the user picked before, else ask
    std::string rom_path, save_choice = rt::g_cfg.save;
    if (argc > 1) {
        rom_path = absolute(argv[1]);
        std::string why = rt::rom_problem(rom_path);
        if (!why.empty()) {
            error_box(why + "\n\n" + rom_path);
            return 1;
        }
        if (rom_path != rt::g_cfg.rom) save_choice.clear();
    } else {
        std::string notice;
        rom_path = rt::g_cfg.rom;
        if (!rom_path.empty()) {
            std::string why = rt::rom_problem(rom_path);
            if (!why.empty()) notice = "No he podido usar el juego que elegiste la última vez: elígelo de nuevo.";
        }
        if (rom_path.empty() || !notice.empty() || getenv("ST_SETUP_SHOT")) {
            if (!rt::setup_choose_game(rom_path, save_choice, notice)) return 0;
            rom_path = absolute(rom_path);
        }
    }
    u32 rom_len = 0;
    std::unique_ptr<u8[]> rom = read_file(rom_path, rom_len);
    if (!rom) {
        error_box("No se pudo leer la ROM: " + rom_path);
        return 1;
    }
    rt::g_cfg.rom = rom_path;
    rt::g_cfg.save = save_choice;
    if (!getenv("ST_SAVE")) rt::config_save();   // remember the choice now, not only at exit

    rt::g_save_path = save_choice.empty() ? rt::default_save_path(rom_path) : save_choice;
    if (const char *v = getenv("ST_SAVE")) rt::g_save_path = v;   // debug: use another save file
    u32 save_len = 0;
    auto save = read_file(rt::g_save_path, save_len);
    fprintf(stderr, "[rt] ROM %s\n[rt] save %s%s\n", rom_path.c_str(), rt::g_save_path.c_str(),
            save ? "" : " (new)");

    NDSArgs args;
    args.JIT = std::nullopt;
    for (auto &ud : args.Firmware.GetUserData()) {
        ud.Settings = (u16)((ud.Settings & ~7u) | Firmware::Language::Spanish);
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
        error_box("melonDS no pudo cargar la ROM.");
        return 1;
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
    }
    m->Start();

    rt::frontend_attach(*m);

    rt::init_dispatch();
    rt::import_arm9_state(&rt::g_cpu);
    rt::map_memory();
    rt::watch_setup();
    rt::g_cpu.r[15] = rt::game::kEntry;
    m->StartFrame();
    m->Sync(&rt::g_cpu);
    rt::run_game();
}
