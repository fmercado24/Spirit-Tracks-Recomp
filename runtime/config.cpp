#include "config.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include "i18n.h"
#include "langpack.h"

namespace rt {

Config g_cfg;

Config::Config() { config_default_controls(*this); }

void config_default_controls(Config &c) {
    for (int i = 0; i < kActCount; i++) {
        c.key[i] = SDL_SCANCODE_UNKNOWN;
        c.pad[i] = kPadNone;
    }
    // the same on both styles
    c.key[kActStart] = SDL_SCANCODE_RETURN;
    c.key[kActSelect] = SDL_SCANCODE_BACKSPACE;
    c.key[kActBlow] = SDL_SCANCODE_M;
    c.key[kActFast] = SDL_SCANCODE_TAB;
    c.key[kActSwap] = SDL_SCANCODE_F3;
    c.key[kActShot] = SDL_SCANCODE_F12;
    c.key[kActFullscreen] = SDL_SCANCODE_F11;
    c.pad[kActStart] = SDL_GAMEPAD_BUTTON_START;
    c.pad[kActUp] = SDL_GAMEPAD_BUTTON_DPAD_UP;
    c.pad[kActDown] = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
    c.pad[kActLeft] = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
    c.pad[kActRight] = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
    c.pad[kActBlow] = kPadLeftTrigger;
    c.pad[kActTouch] = kPadRightTrigger;
    c.pad[kActSwap] = SDL_GAMEPAD_BUTTON_LEFT_STICK;
    c.pad[kActFast] = SDL_GAMEPAD_BUTTON_RIGHT_STICK;
    c.right_stick_cursor = true;
    c.sword_target = true;
    for (int i = 0; i < 2; i++) {
        c.stick_sensitivity[i] = 100;
        c.stick_deadzone[i] = 20;
    }

    if (c.control_style == kControlPad) {
        // Buttons by position, Nintendo layout: right = action, left = sword, bottom =
        // roll, top = the item (aimed while held). The shoulders open the menu bar (DS Y)
        // and the map (DS B). Keyboard: the same positions.
        c.key[kActMoveUp] = SDL_SCANCODE_UP;
        c.key[kActMoveDown] = SDL_SCANCODE_DOWN;
        c.key[kActMoveLeft] = SDL_SCANCODE_LEFT;
        c.key[kActMoveRight] = SDL_SCANCODE_RIGHT;
        c.key[kActWalk] = SDL_SCANCODE_LSHIFT;
        c.key[kActTalk] = SDL_SCANCODE_X;
        c.key[kActRoll] = SDL_SCANCODE_Z;
        c.key[kActSword] = SDL_SCANCODE_A;
        c.key[kActItem] = SDL_SCANCODE_S;
        c.key[kActY] = SDL_SCANCODE_Q;
        c.key[kActB] = SDL_SCANCODE_W;
        c.key[kActUp] = SDL_SCANCODE_I;
        c.key[kActDown] = SDL_SCANCODE_K;
        c.key[kActLeft] = SDL_SCANCODE_J;
        c.key[kActRight] = SDL_SCANCODE_L;
        c.pad[kActTalk] = SDL_GAMEPAD_BUTTON_EAST;
        c.pad[kActRoll] = SDL_GAMEPAD_BUTTON_SOUTH;
        c.pad[kActSword] = SDL_GAMEPAD_BUTTON_WEST;
        c.pad[kActItem] = SDL_GAMEPAD_BUTTON_NORTH;
        c.pad[kActY] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
        c.pad[kActB] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
        c.pad[kActSelect] = SDL_GAMEPAD_BUTTON_BACK;
        c.left_stick = kStickMove;
    } else {
        // the DS as it is; Nintendo layout: A is the right face button, B the bottom one
        c.key[kActA] = SDL_SCANCODE_X;
        c.key[kActB] = SDL_SCANCODE_Z;
        c.key[kActX] = SDL_SCANCODE_S;
        c.key[kActY] = SDL_SCANCODE_A;
        c.key[kActL] = SDL_SCANCODE_Q;
        c.key[kActR] = SDL_SCANCODE_W;
        c.key[kActUp] = SDL_SCANCODE_UP;
        c.key[kActDown] = SDL_SCANCODE_DOWN;
        c.key[kActLeft] = SDL_SCANCODE_LEFT;
        c.key[kActRight] = SDL_SCANCODE_RIGHT;
        c.pad[kActA] = SDL_GAMEPAD_BUTTON_EAST;
        c.pad[kActB] = SDL_GAMEPAD_BUTTON_SOUTH;
        c.pad[kActX] = SDL_GAMEPAD_BUTTON_NORTH;
        c.pad[kActY] = SDL_GAMEPAD_BUTTON_WEST;
        c.pad[kActL] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
        c.pad[kActR] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
        c.pad[kActSelect] = SDL_GAMEPAD_BUTTON_BACK;
        c.left_stick = kStickDpad;
    }
}

const char *action_label(int a) {
    // the DS buttons with what they do in Spirit Tracks
    static const char *names[kActCount] = {
        N_("A (pasar texto)"), N_("B (mapa)"), N_("Select (colección)"), N_("Start (pausa)"),
        N_("Cruceta derecha"), N_("Cruceta izquierda"), N_("Cruceta arriba"), N_("Cruceta abajo"),
        N_("R (sacar objeto)"), N_("L (sacar objeto)"), "X", N_("Y (barra de menú)"),
        N_("Soplar (micrófono)"), N_("Tocar con el puntero del mando"), N_("Avance rápido (mantener)"),
        N_("Cambiar pantallas"), N_("Captura de pantalla"), N_("Pantalla completa"),
        N_("Acción: hablar, mirar, coger, lanzar"), N_("Espada / cañón del tren"),
        N_("Voltereta / silbato del tren"),
        N_("Mover a Link: arriba"), N_("Mover a Link: abajo"), N_("Mover a Link: izquierda"),
        N_("Mover a Link: derecha"), N_("Caminar (mantener)"), N_("Usar objeto (mantener: apuntar, soltar: usar)"),
    };
    return (a >= 0 && a < kActCount) ? tr(names[a]) : "?";
}

const std::string &base_dir() {
    static std::string dir = [] {
        const char *p = SDL_GetBasePath();
        return std::string(p ? p : "");
    }();
    return dir;
}

bool g_fullscreen_once;

namespace {
std::string g_data_dir;
}

void set_data_dir(const std::string &dir) {
    if (dir.empty()) return;
    g_data_dir = dir;
    char last = g_data_dir.back();
    if (last != '/' && last != '\\') {
#ifdef _WIN32
        g_data_dir += '\\';
#else
        g_data_dir += '/';
#endif
    }
    SDL_CreateDirectory(g_data_dir.c_str());   // with the folders above it
    // where texture packs, language packs and screenshots go, there for a launcher's buttons to open
    SDL_CreateDirectory((g_data_dir + "texturas").c_str());
    SDL_CreateDirectory((g_data_dir + "idiomas").c_str());
    SDL_CreateDirectory((g_data_dir + "capturas").c_str());
}

const std::string &data_dir() { return g_data_dir.empty() ? base_dir() : g_data_dir; }
bool data_dir_given() { return !g_data_dir.empty(); }

std::string config_path() { return data_dir() + "spirit-tracks.ini"; }

const char *language_name(int lang) {
    switch (lang) {
    case kLangEnglish: return "English";
    case kLangFrench: return "Français";
    case kLangGerman: return "Deutsch";
    case kLangItalian: return "Italiano";
    case kLangSpanish: return "Español";
    default: return "";
    }
}

const std::vector<std::string> &preferred_languages() {
    static const std::vector<std::string> codes = [] {
        std::vector<std::string> out;
        int count = 0;
        if (SDL_Locale **locales = SDL_GetPreferredLocales(&count)) {
            for (int i = 0; i < count; i++) {
                if (!locales[i]->language) continue;
                std::string code = locales[i]->language;
                for (char &ch : code) ch = (char)SDL_tolower((unsigned char)ch);
                if (std::find(out.begin(), out.end(), code) == out.end()) out.push_back(code);
            }
            SDL_free(locales);
        }
        return out;
    }();
    return codes;
}

int system_language() {
    // the first of the computer's preferred languages that this version of the game has
    static const char *const codes[] = {"", "en", "fr", "de", "it", "es"};
    uint32_t have = game_languages();
    for (const std::string &code : preferred_languages())
        for (int l = kLangEnglish; l <= kLangSpanish; l++)
            if (code == codes[l] && (have & (1u << l))) return l;
    if (have & (1u << kLangEnglish)) return kLangEnglish;
    for (int l = kLangEnglish; l <= kLangSpanish; l++)
        if (have & (1u << l)) return l;
    return kLangEnglish;
}

int game_language() {
    if (const LangPack *p = langpack_active()) return p->base;   // its texts are in place of the base's
    int l = g_cfg.language;
    return l != kLangAuto && (game_languages() & (1u << l)) ? l : system_language();
}

namespace {

// keys of the ini file for the bindings: key.<id> / pad.<id>
const char *action_id(int a) {
    static const char *ids[kActCount] = {
        "a", "b", "select", "start", "right", "left", "up", "down", "r", "l", "x", "y",
        "blow", "touch", "fast", "swap", "screenshot", "fullscreen",
        "talk", "sword", "roll", "move_up", "move_down", "move_left", "move_right", "walk", "item",
    };
    return ids[a];
}

struct Field {
    const char *name;
    int *i;
    bool *b;
    std::string *s;
};

std::vector<Field> fields(Config &c) {
    return {
        {"renderer", &c.renderer, nullptr, nullptr},
        {"scale", &c.scale, nullptr, nullptr},
        {"auto_scale_limit", &c.auto_limit, nullptr, nullptr},
        {"auto_scale_gpu", nullptr, nullptr, &c.auto_limit_gpu},
        {"hires_coords", nullptr, &c.hires_coords, nullptr},
        {"better_polygons", nullptr, &c.better_polygons, nullptr},
        {"texture_scale", &c.tex_scale, nullptr, nullptr},
        {"texture_filter", nullptr, &c.tex_filter, nullptr},
        {"texture_packs", nullptr, &c.tex_packs, nullptr},
        {"texture_dump", nullptr, &c.tex_dump, nullptr},
        {"smooth_2d", nullptr, &c.smooth_2d, nullptr},
        {"filter", &c.filter, nullptr, nullptr},
        {"vsync", nullptr, &c.vsync, nullptr},
        {"show_fps", nullptr, &c.show_fps, nullptr},
        {"fps_limit", &c.fps_limit, nullptr, nullptr},
        {"smooth_3d", nullptr, &c.smooth_3d, nullptr},
        {"soft_threaded", nullptr, &c.soft_threaded, nullptr},
        {"present_vulkan", nullptr, &c.present_vulkan, nullptr},
        {"dlss_frame_generation", nullptr, &c.dlss_fg, nullptr},
        {"reflex", &c.reflex, nullptr, nullptr},
        {"layout", &c.layout, nullptr, nullptr},
        {"main_screen", &c.main_screen, nullptr, nullptr},
        {"swap", nullptr, &c.swap, nullptr},
        {"gap", &c.gap, nullptr, nullptr},
        {"hybrid_small_size", &c.hybrid_small, nullptr, nullptr},
        {"hybrid_auto_vertical", nullptr, &c.hybrid_auto_vertical, nullptr},
        {"integer_scale", nullptr, &c.integer_scale, nullptr},
        {"fullscreen", nullptr, &c.fullscreen, nullptr},
        {"window_width", &c.win_w, nullptr, nullptr},
        {"window_height", &c.win_h, nullptr, nullptr},
        {"pause_unfocused", nullptr, &c.pause_unfocused, nullptr},
        {"volume", &c.volume, nullptr, nullptr},
        {"interpolation", &c.interpolation, nullptr, nullptr},
        {"real_mic", nullptr, &c.real_mic, nullptr},
        {"link_speed", &c.link_speed, nullptr, nullptr},
        {"cheat_infinite_health", nullptr, &c.cheat_health, nullptr},
        {"cheat_infinite_ammo", nullptr, &c.cheat_ammo, nullptr},
        {"lan_sync", nullptr, &c.lan_sync, nullptr},
        {"lan_sync_story", nullptr, &c.lan_story, nullptr},
        {"lan_sync_world", nullptr, &c.lan_world, nullptr},
        {"lan_group", nullptr, nullptr, &c.lan_group},
        {"lan_name", nullptr, nullptr, &c.lan_name},
        {"lan_peer", nullptr, nullptr, &c.lan_peer},
        {"lan_port", &c.lan_port, nullptr, nullptr},
        {"coop", nullptr, &c.coop, nullptr},
        {"coop_look", &c.coop_look, nullptr, nullptr},
        {"config_version", &c.version, nullptr, nullptr},
        {"control_style", &c.control_style, nullptr, nullptr},
        {"left_stick", &c.left_stick, nullptr, nullptr},
        {"right_stick_cursor", nullptr, &c.right_stick_cursor, nullptr},
        {"sword_lock_on", nullptr, &c.sword_target, nullptr},
        {"touchpad", &c.touchpad, nullptr, nullptr},
        {"left_stick_sensitivity", &c.stick_sensitivity[0], nullptr, nullptr},
        {"right_stick_sensitivity", &c.stick_sensitivity[1], nullptr, nullptr},
        {"left_stick_deadzone", &c.stick_deadzone[0], nullptr, nullptr},
        {"right_stick_deadzone", &c.stick_deadzone[1], nullptr, nullptr},
        {"language", &c.language, nullptr, nullptr},
        {"language_pack", nullptr, nullptr, &c.language_pack},
        {"menu_language", &c.menu_language, nullptr, nullptr},
        {"rom", nullptr, nullptr, &c.rom},
        {"save", nullptr, nullptr, &c.save},
    };
}

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void sanitize(Config &c) {
    c.renderer = clampi(c.renderer, 0, 2);
    if (c.fps_limit != 0) c.fps_limit = clampi(c.fps_limit, 30, 1000);
    c.reflex = clampi(c.reflex, 0, 2);
    c.lan_port = clampi(c.lan_port, 1024, 65535);
    c.coop_look = clampi(c.coop_look, 0, 2);
    c.scale = clampi(c.scale, 0, 8);
    c.auto_limit = clampi(c.auto_limit, 2, 8);
    c.tex_scale = clampi(c.tex_scale, 1, 6);
    c.filter = clampi(c.filter, 0, 2);
    c.layout = clampi(c.layout, 0, 3);
    c.main_screen = clampi(c.main_screen, 0, 2);
    c.gap = clampi(c.gap, 0, 96);
    c.hybrid_small = clampi(c.hybrid_small, 20, 50);
    c.volume = clampi(c.volume, 0, 100);
    c.interpolation = clampi(c.interpolation, 0, 4);
    c.link_speed = clampi(c.link_speed, 100, 200);
    c.left_stick = clampi(c.left_stick, 0, 2);
    c.control_style = clampi(c.control_style, 0, 1);
    c.touchpad = clampi(c.touchpad, kTouchpadOff, kTouchpadClick);
    c.language = clampi(c.language, kLangAuto, kLangSpanish);
    c.menu_language = clampi(c.menu_language, kUiAuto, kUiLanguageCount - 1);
    for (int i = 0; i < 2; i++) {
        c.stick_sensitivity[i] = clampi(c.stick_sensitivity[i], 50, 200);
        c.stick_deadzone[i] = clampi(c.stick_deadzone[i], 0, 50);
    }
    for (int a = 0; a < kActCount; a++) {
        c.key[a] = clampi(c.key[a], 0, SDL_SCANCODE_COUNT - 1);
        if (c.pad[a] != kPadLeftTrigger && c.pad[a] != kPadRightTrigger)
            c.pad[a] = clampi(c.pad[a], kPadNone, SDL_GAMEPAD_BUTTON_COUNT - 1);
    }
}

}  // namespace

void config_load() {
    FILE *f = fopen(config_path().c_str(), "rb");
    if (!f) return;
    Config &c = g_cfg;
    c.version = 1;   // files from before config_version was written
    auto fl = fields(c);
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        *eq = 0;
        std::string key(line), val(eq + 1);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        while (!val.empty() && (val.back() == '\n' || val.back() == '\r' || val.back() == ' ')) val.pop_back();
        size_t vs = val.find_first_not_of(" \t");
        val = vs == std::string::npos ? "" : val.substr(vs);
        bool done = false;
        for (Field &fd : fl) {
            if (key != fd.name) continue;
            if (fd.i) *fd.i = atoi(val.c_str());
            if (fd.b) *fd.b = val == "1" || val == "true" || val == "si";
            if (fd.s) *fd.s = val;
            done = true;
        }
        if (done) continue;
        for (int a = 0; a < kActCount; a++) {
            if (key == std::string("key.") + action_id(a)) {
                SDL_Scancode sc = val.empty() ? SDL_SCANCODE_UNKNOWN : SDL_GetScancodeFromName(val.c_str());
                c.key[a] = sc;
            } else if (key == std::string("pad.") + action_id(a)) {
                if (val == "lefttrigger") c.pad[a] = kPadLeftTrigger;
                else if (val == "righttrigger") c.pad[a] = kPadRightTrigger;
                else if (val.empty()) c.pad[a] = kPadNone;
                else c.pad[a] = SDL_GetGamepadButtonFromString(val.c_str());
            }
        }
    }
    fclose(f);
    if (c.version < 2) {
        // version 2 brought the gamepad-style controls: start them with their own bindings
        c.control_style = kControlPad;
        config_default_controls(c);
    } else if (c.version < 3) {
        // version 3: the item button, where the DS R was (aimed and used from there); the
        // touch screen style has none
        bool pad = c.control_style == kControlPad;
        c.pad[kActItem] = pad ? c.pad[kActR] : kPadNone;
        c.key[kActItem] = pad ? c.key[kActR] : 0;
        if (pad) {
            c.pad[kActR] = kPadNone;
            c.key[kActR] = 0;
        }
    }
    c.version = kConfigVersion;
    sanitize(c);
}

void config_save() {
    std::string path = config_path(), tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    Config &c = g_cfg;
    fprintf(f, "# Zelda: Spirit Tracks (port de PC) - configuración. Se edita desde el menú (F1).\n");
    for (Field &fd : fields(c)) {
        if (fd.i) fprintf(f, "%s=%d\n", fd.name, *fd.i);
        if (fd.b) fprintf(f, "%s=%d\n", fd.name, *fd.b && !(fd.b == &c.fullscreen && g_fullscreen_once) ? 1 : 0);
        if (fd.s) fprintf(f, "%s=%s\n", fd.name, fd.s->c_str());
    }
    for (int a = 0; a < kActCount; a++) {
        const char *kn = c.key[a] ? SDL_GetScancodeName((SDL_Scancode)c.key[a]) : "";
        fprintf(f, "key.%s=%s\n", action_id(a), kn ? kn : "");
    }
    for (int a = 0; a < kActCount; a++) {
        const char *pn = "";
        if (c.pad[a] == kPadLeftTrigger) pn = "lefttrigger";
        else if (c.pad[a] == kPadRightTrigger) pn = "righttrigger";
        else if (c.pad[a] >= 0) pn = SDL_GetGamepadStringForButton((SDL_GamepadButton)c.pad[a]);
        fprintf(f, "pad.%s=%s\n", action_id(a), pn ? pn : "");
    }
    bool ok = fclose(f) == 0;
    if (ok) {
        SDL_RemovePath(path.c_str());
        SDL_RenamePath(tmp.c_str(), path.c_str());
    }
}

}  // namespace rt
