// Where the game is: the first-start screen that asks for the ROM (and shows where the
// save file goes), and the file dialogs shared with the F1 menu. Nothing is searched
// for on its own: the program uses the ROM the user picked, remembered in the ini.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"
#include "i18n.h"
#include "imgui.h"
#include "machine.h"
#include "ui.h"
#include "video.h"

namespace rt {

// ------------------------------------------------------------------ checks

namespace {

// A ROM's bytes, read from its file or from memory.
struct RomBytes {
    SDL_IOStream *io = nullptr;
    const uint8_t *mem = nullptr;
    uint64_t size = 0;
    bool read(uint64_t off, uint8_t *dst, size_t n) const {
        if (off > size || n > size - off) return false;
        if (mem) {
            memcpy(dst, mem + off, n);
            return true;
        }
        return SDL_SeekIO(io, (Sint64)off, SDL_IO_SEEK_SET) == (Sint64)off && SDL_ReadIO(io, dst, n) == n;
    }
};

uint32_t rd32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n) {
    static const std::vector<uint32_t> table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// CRC-32 of the game's code, as tools/ndsrom.py code_crc32 reckons it: the ARM9 binary
// after its first 2 KB (encrypted in some dumps), the ARM9 overlay table and every
// overlay's file. false if the ROM's tables point outside it.
bool code_crc(const RomBytes &r, const uint8_t *hdr, uint32_t &out) {
    uint32_t a9 = rd32le(hdr + 0x20), a9size = rd32le(hdr + 0x2C), fat = rd32le(hdr + 0x48);
    uint32_t ovt = rd32le(hdr + 0x50), ovtsize = rd32le(hdr + 0x54);
    if (a9size < 0x800 || a9size > (8u << 20) || ovtsize > 0x10000 || ovtsize % 32) return false;
    std::vector<uint8_t> buf(a9size - 0x800), table(ovtsize);
    if (!r.read(a9 + 0x800, buf.data(), buf.size()) || !r.read(ovt, table.data(), table.size())) return false;
    uint32_t crc = crc32(0, buf.data(), buf.size());
    crc = crc32(crc, table.data(), table.size());
    for (uint32_t i = 0; i < ovtsize; i += 32) {
        uint8_t ent[8];
        if (!r.read(fat + (uint64_t)rd32le(&table[i + 0x18]) * 8, ent, 8)) return false;
        uint32_t start = rd32le(ent), end = rd32le(ent + 4);
        if (end < start || end - start > (8u << 20)) return false;
        buf.resize(end - start);
        if (!r.read(start, buf.data(), buf.size())) return false;
        crc = crc32(crc, buf.data(), buf.size());
    }
    out = crc;
    return true;
}

// The ROM's title in its header (12 ASCII characters), if it looks like one.
std::string header_title(const uint8_t *hdr) {
    std::string t;
    for (int i = 0; i < 12 && hdr[i]; i++) {
        if (hdr[i] < 0x20 || hdr[i] > 0x7E) return "";
        t += (char)hdr[i];
    }
    while (!t.empty() && t.back() == ' ') t.pop_back();
    return t;
}

std::string game_code(const uint8_t *hdr) {
    for (int i = 0x0C; i < 0x10; i++)
        if (hdr[i] < 0x20 || hdr[i] > 0x7E) return "";
    return std::string((const char *)hdr + 0x0C, 4);
}

std::string check(const RomBytes &r, const RProgram **prog) {
    uint8_t hdr[0x200] = {};
    if (r.size < 0x200 || !r.read(0, hdr, sizeof hdr))
        return std::string(tr("El archivo es demasiado pequeño para ser una ROM de DS.")) + "\n\n" + versions_list();
    std::string code = game_code(hdr), title = header_title(hdr);
    // every DS cartridge carries the same logo, whose checksum is at 0x15C
    bool ds = hdr[0x15C] == 0x56 && hdr[0x15D] == 0xCF;
    if (!ds || memcmp(hdr + 0x0C, "BKI", 3) != 0) {
        std::string what = ds && !code.empty() && !title.empty()
                               ? trf("Este archivo es «%s» (%s), no Zelda: Spirit Tracks.", title.c_str(), code.c_str())
                               : std::string(tr("Este archivo no es una ROM de Nintendo DS."));
        return what + "\n\n" + versions_list();
    }
    if (const RProgram *p = program_for_rom(hdr)) {
        uint32_t crc = 0;
        if (!code_crc(r, hdr, crc) || crc != p->code_crc)
            return trf("Es Zelda: Spirit Tracks de %s, pero su código está modificado (un parche o un hack de la "
                       "ROM, o un volcado dañado). El port necesita la ROM original, sin modificar.",
                       tr(p->name)) + "\n\n" + versions_list();
        if (prog) *prog = p;
        return "";
    }
    for (const RProgram *const *p = rt_programs; *p; p++)
        if ((*p)->gamecode[3] == (char)hdr[0x0F])
            return trf("Es Zelda: Spirit Tracks de %s, pero una revisión distinta de la que conoce este port.",
                       tr((*p)->name)) + "\n\n" + versions_list();
    const char *region = hdr[0x0F] == 'P' ? N_("Europa") : hdr[0x0F] == 'E' ? N_("Estados Unidos")
                       : hdr[0x0F] == 'J' ? N_("Japón") : hdr[0x0F] == 'K' ? N_("Corea") : N_("otra región");
    return trf("Es Zelda: Spirit Tracks, pero la versión de %s (%s), que este port todavía no admite.", tr(region),
               code.c_str()) + "\n\n" + versions_list();
}

}  // namespace

// The versions this program has, as the player reads them.
std::string versions_list() {
    std::string list;
    int n = 0;
    for (const RProgram *const *p = rt_programs; *p; p++) n++;
    for (int i = 0; i < n; i++) {
        const RProgram *p = rt_programs[i];
        if (i) list += i == n - 1 ? tr(" y ") : ", ";
        list += trf("%s (%s, CRC32 %08x)", tr(p->name), p->gamecode, p->rom_crc);
    }
    return trf("Este port funciona con la ROM original de Zelda: Spirit Tracks de %s.", list.c_str());
}

std::string versions_short() {
    std::string list;
    int n = 0;
    for (const RProgram *const *p = rt_programs; *p; p++) n++;
    for (int i = 0; i < n; i++) {
        if (i) list += i == n - 1 ? tr(" y ") : ", ";
        list += trf("%s (%s)", tr(rt_programs[i]->name), rt_programs[i]->gamecode);
    }
    return list;
}

std::string rom_problem(const std::string &path, const RProgram **prog) {
    if (prog) *prog = nullptr;
    if (path.empty()) return tr("No has elegido ningún archivo.");
    SDL_IOStream *io = SDL_IOFromFile(path.c_str(), "rb");
    if (!io) return tr("No se puede abrir el archivo (¿se ha movido o borrado?).");
    Sint64 size = SDL_GetIOSize(io);
    RomBytes r;
    r.io = io;
    r.size = size > 0 ? (uint64_t)size : 0;
    std::string why = check(r, prog);
    SDL_CloseIO(io);
    return why;
}

std::string rom_problem_data(const uint8_t *rom, size_t size, const RProgram **prog) {
    if (prog) *prog = nullptr;
    RomBytes r;
    r.mem = rom;
    r.size = size;
    return check(r, prog);
}

std::string default_save_path(const std::string &rom) {
    // a data folder given by a launcher: everything the game makes stays there, whatever
    // the ROM is called or wherever it is; one save per version of the game (the
    // European one keeps the name it always had)
    if (data_dir_given()) {
        const RProgram *prog = nullptr;
        rom_problem(rom, &prog);
        std::string name = !prog || !strcmp(prog->id, "eur") ? "spirit-tracks" : std::string("spirit-tracks-") + prog->id;
        return data_dir() + "saves" + data_dir().back() + name + ".sav";
    }
    size_t slash = rom.find_last_of("/\\");
    size_t dot = rom.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return rom + ".sav";
    return rom.substr(0, dot) + ".sav";
}

namespace {

bool file_exists(const std::string &path) {
    SDL_PathInfo info;
    return !path.empty() && SDL_GetPathInfo(path.c_str(), &info) && info.type == SDL_PATHTYPE_FILE;
}

std::string folder_of(const std::string &path) {
    size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

}  // namespace

// ------------------------------------------------------------------ file dialogs

// The system's file dialog runs on its own (on Windows, on another thread): the
// result waits here until the frame loop takes it.
struct FilePick {
    std::mutex mu;
    bool busy = false, ready = false;
    std::string path;
    int kind = 0;
};

static FilePick g_pick;

static void SDLCALL on_picked(void *, const char *const *files, int) {
    std::lock_guard<std::mutex> g(g_pick.mu);
    g_pick.busy = false;
    if (files && files[0]) {
        g_pick.path = files[0];
        g_pick.ready = true;
    }
}

void pick_file(int kind, const std::string &start) {
    // (they have to last until the dialog answers)
    static SDL_DialogFileFilter rom_filter[1], save_filter[1];
    rom_filter[0] = {tr("ROM de Nintendo DS (*.nds)"), "nds"};
    save_filter[0] = {tr("Partida guardada de DS (*.sav)"), "sav"};
    {
        std::lock_guard<std::mutex> g(g_pick.mu);
        if (g_pick.busy) return;
        g_pick.busy = true;
        g_pick.ready = false;
        g_pick.kind = kind;
    }
    std::string dir = folder_of(start);
    SDL_ShowOpenFileDialog(on_picked, nullptr, frontend_window(), kind == kPickRom ? rom_filter : save_filter, 1,
                           dir.empty() ? nullptr : dir.c_str(), false);
}

bool pick_take(int &kind, std::string &path) {
    std::lock_guard<std::mutex> g(g_pick.mu);
    if (!g_pick.ready) return false;
    g_pick.ready = false;
    kind = g_pick.kind;
    path = g_pick.path;
    return true;
}

bool pick_busy() {
    std::lock_guard<std::mutex> g(g_pick.mu);
    return g_pick.busy;
}

// ------------------------------------------------------------------ first start

bool setup_choose_game(std::string &rom, std::string &save, const std::string &notice) {
    const RProgram *sel_prog = nullptr;
    std::string rom_sel = rom, save_sel = save, status = rom.empty() ? "" : rom_problem(rom, &sel_prog);
    bool play = false;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ui_process_event(e);
            if (e.type == SDL_EVENT_QUIT) return false;
            if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {   // a file dragged onto the window
                std::string p = e.drop.data;
                if (p.size() > 4 && SDL_strcasecmp(p.c_str() + p.size() - 4, ".sav") == 0) save_sel = p;
                else {
                    rom_sel = p;
                    status = rom_problem(rom_sel, &sel_prog);
                }
            }
        }
        int kind;
        std::string picked;
        if (pick_take(kind, picked)) {
            if (kind == kPickRom) {
                rom_sel = picked;
                status = rom_problem(rom_sel, &sel_prog);
            } else {
                save_sel = picked;
            }
        }
        bool ok = !rom_sel.empty() && status.empty();
        std::string save_path = !save_sel.empty() ? save_sel : ok ? default_save_path(rom_sel) : "";

        video_clear(0.04f, 0.06f, 0.05f);
        ui_begin_frame();
        ImGuiIO &io = ImGui::GetIO();
        float fs = ImGui::GetFontSize();
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x * 0.94f, fs * 40), 0), ImGuiCond_Always);
        ImGui::Begin(tr("Zelda: Spirit Tracks - dónde está tu juego###setup"), nullptr,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::TextWrapped(tr("Antes de empezar, dime dónde tienes tu copia del juego: el archivo .nds de tu cartucho de "
                              "Zelda: Spirit Tracks (versión de %s)."), versions_short().c_str());
        ui_language_combo();
        if (!notice.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
            ImGui::TextWrapped("%s", notice.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::SeparatorText(tr("Juego (ROM)"));
        if (rom_sel.empty()) ImGui::TextDisabled("%s", tr("Todavía no has elegido el archivo."));
        else ImGui::TextWrapped("%s", rom_sel.c_str());
        ImGui::BeginDisabled(pick_busy());
        if (ImGui::Button(rom_sel.empty() ? tr("Buscar el archivo .nds...") : tr("Elegir otro archivo..."))) pick_file(kPickRom, rom_sel);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", tr("(o arrástralo a esta ventana)"));
        if (!rom_sel.empty()) {
            if (ok) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f), tr("Correcto: Zelda: Spirit Tracks, versión de %s."),
                                   sel_prog ? tr(sel_prog->name) : "?");
            else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
                ImGui::TextWrapped("%s", status.c_str());
                ImGui::PopStyleColor();
            }
        }

        ImGui::SeparatorText(tr("Partida guardada"));
        if (save_path.empty()) {
            ImGui::TextDisabled("%s", tr("Se guardará junto al archivo del juego."));
        } else {
            ImGui::TextWrapped("%s", save_path.c_str());
            if (file_exists(save_path)) ImGui::TextDisabled("%s", tr("Ya existe: se continuará esa partida."));
            else ImGui::TextDisabled("%s", tr("Todavía no existe: se creará la primera vez que guardes dentro del juego."));
            ImGui::BeginDisabled(pick_busy());
            if (ImGui::SmallButton(tr("Usar otro archivo de partida (.sav)..."))) pick_file(kPickSave, save_path);
            ImGui::EndDisabled();
            if (!save_sel.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton(tr("Junto al juego"))) save_sel.clear();
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::BeginDisabled(!ok);
        if (ImGui::Button(tr("Jugar"), ImVec2(fs * 9, 0))) play = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Salir"), ImVec2(fs * 9, 0))) {
            ImGui::End();
            ui_end_frame();
            video_swap();
            return false;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", tr("Se recuerda para la próxima vez. Puedes cambiarlo en el menú (F1), página Sistema."));
        ImGui::PopStyleColor();
        ImGui::End();
        ui_end_frame();
        static int shot_frames = 0;   // debug: ST_SETUP_SHOT=file.png saves this screen and quits
        if (const char *shot = getenv("ST_SETUP_SHOT"); shot && ++shot_frames == 10) {
            video_save_window_png(shot);
            return false;
        }
        video_swap();
        if (play) {
            rom = rom_sel;
            save = save_sel;
            return true;
        }
        SDL_Delay(8);
    }
}

}  // namespace rt
