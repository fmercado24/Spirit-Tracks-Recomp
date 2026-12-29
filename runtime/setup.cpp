// Where the game is: the first-start screen that asks for the ROM (and shows where the
// save file goes), and the file dialogs shared with the F1 menu. Nothing is searched
// for on its own: the program uses the ROM the user picked, remembered in the ini.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>

#include "config.h"
#include "imgui.h"
#include "machine.h"
#include "ui.h"
#include "video.h"

namespace rt {

// ------------------------------------------------------------------ checks

std::string rom_problem(const std::string &path) {
    if (path.empty()) return "No has elegido ningún archivo.";
    SDL_IOStream *io = SDL_IOFromFile(path.c_str(), "rb");
    if (!io) return "No se puede abrir el archivo (¿se ha movido o borrado?).";
    uint8_t hdr[0x200] = {};
    Sint64 size = SDL_GetIOSize(io);
    size_t got = SDL_ReadIO(io, hdr, sizeof hdr);
    SDL_CloseIO(io);
    if (got != sizeof hdr || size < 0x200) return "El archivo es demasiado pequeño para ser una ROM de DS.";
    if (memcmp(hdr + 0x0C, "BKI", 3) != 0)
        return "Este archivo no es Zelda: Spirit Tracks (o no es una ROM de DS).";
    if (hdr[0x0F] != 'P') {
        const char *region = hdr[0x0F] == 'E' ? "Estados Unidos" : hdr[0x0F] == 'J' ? "Japón" : hdr[0x0F] == 'K' ? "Corea" : "otra región";
        return std::string("Es Zelda: Spirit Tracks, pero la versión de ") + region +
               ". Este port está hecho a partir de la versión europea (código BKIP) y solo funciona con ella.";
    }
    uint32_t entry;
    memcpy(&entry, hdr + 0x24, 4);
    if (entry != game::kEntry) return "Es Spirit Tracks europeo, pero una revisión distinta de la que conoce este port.";
    return "";
}

std::string default_save_path(const std::string &rom) {
    // a data folder given by a launcher: everything the game makes stays there, whatever
    // the ROM is called or wherever it is
    if (data_dir_given()) return data_dir() + "saves" + data_dir().back() + "spirit-tracks.sav";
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
    static const SDL_DialogFileFilter rom_filter[] = {{"ROM de Nintendo DS (*.nds)", "nds"}};
    static const SDL_DialogFileFilter save_filter[] = {{"Partida guardada de DS (*.sav)", "sav"}};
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
    std::string rom_sel = rom, save_sel = save, status = rom.empty() ? "" : rom_problem(rom);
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
                    status = rom_problem(rom_sel);
                }
            }
        }
        int kind;
        std::string picked;
        if (pick_take(kind, picked)) {
            if (kind == kPickRom) {
                rom_sel = picked;
                status = rom_problem(rom_sel);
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
        ImGui::Begin("Zelda: Spirit Tracks - dónde está tu juego", nullptr,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::TextWrapped("Antes de empezar, dime dónde tienes tu copia del juego: el archivo .nds de tu cartucho de "
                           "Zelda: Spirit Tracks (versión europea).");
        if (!notice.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
            ImGui::TextWrapped("%s", notice.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::SeparatorText("Juego (ROM)");
        if (rom_sel.empty()) ImGui::TextDisabled("Todavía no has elegido el archivo.");
        else ImGui::TextWrapped("%s", rom_sel.c_str());
        ImGui::BeginDisabled(pick_busy());
        if (ImGui::Button(rom_sel.empty() ? "Buscar el archivo .nds..." : "Elegir otro archivo...")) pick_file(kPickRom, rom_sel);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("(o arrástralo a esta ventana)");
        if (!rom_sel.empty()) {
            if (ok) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f), "Correcto: Zelda: Spirit Tracks, versión europea.");
            else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
                ImGui::TextWrapped("%s", status.c_str());
                ImGui::PopStyleColor();
            }
        }

        ImGui::SeparatorText("Partida guardada");
        if (save_path.empty()) {
            ImGui::TextDisabled("Se guardará junto al archivo del juego.");
        } else {
            ImGui::TextWrapped("%s", save_path.c_str());
            if (file_exists(save_path)) ImGui::TextDisabled("Ya existe: se continuará esa partida.");
            else ImGui::TextDisabled("Todavía no existe: se creará la primera vez que guardes dentro del juego.");
            ImGui::BeginDisabled(pick_busy());
            if (ImGui::SmallButton("Usar otro archivo de partida (.sav)...")) pick_file(kPickSave, save_path);
            ImGui::EndDisabled();
            if (!save_sel.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Junto al juego")) save_sel.clear();
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::BeginDisabled(!ok);
        if (ImGui::Button("Jugar", ImVec2(fs * 9, 0))) play = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Salir", ImVec2(fs * 9, 0))) {
            ImGui::End();
            ui_end_frame();
            video_swap();
            return false;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("Se recuerda para la próxima vez. Puedes cambiarlo en el menú (F1), página Sistema.");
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
