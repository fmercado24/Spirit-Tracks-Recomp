// The F1 menu (Dear ImGui): graphics, screens, controls, sound and system pages.
// The game is paused while it is open; every change applies at once and is saved
// to spirit-tracks.ini when the menu closes.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <initializer_list>
#include <string>

#include "SPU.h"
#include "cheats.h"
#include "config.h"
#include "coop.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include "i18n.h"
#include "langpack.h"
#include "interp.h"
#include "machine.h"
#include "netsync.h"
#include "ui.h"
#include "video.h"
#include "vkpresent.h"

namespace rt {
namespace {

SDL_Window *g_win;
bool g_open, g_quit;
float g_ui_scale = 0;
ImGuiStyle g_base_style;

// binding being captured: action, and whether it is a key (true) or a pad button
int g_capture = -1;
bool g_capture_key;

int g_force_tab = -1;
bool g_scroll_to_end;   // automated tests

char g_osd[256];
uint64_t g_osd_until;

void apply_style(float scale) {
    ImGuiStyle &st = ImGui::GetStyle();
    st = g_base_style;
    st.ScaleAllSizes(scale);
    st.FontScaleMain = scale;
    g_ui_scale = scale;
}

void setup_base_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle &st = ImGui::GetStyle();
    st.WindowRounding = 10;
    st.FrameRounding = 6;
    st.GrabRounding = 6;
    st.TabRounding = 6;
    st.PopupRounding = 6;
    st.ScrollbarRounding = 6;
    st.WindowPadding = ImVec2(18, 14);
    st.FramePadding = ImVec2(10, 6);
    st.ItemSpacing = ImVec2(10, 8);
    st.WindowBorderSize = 1;
    ImVec4 *c = st.Colors;
    const ImVec4 green(0.27f, 0.62f, 0.38f, 1.0f), green_hi(0.33f, 0.74f, 0.46f, 1.0f), green_lo(0.20f, 0.45f, 0.29f, 1.0f);
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.09f, 0.08f, 0.96f);
    c[ImGuiCol_PopupBg] = ImVec4(0.09f, 0.11f, 0.10f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.30f, 0.45f, 0.35f, 0.6f);
    c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.18f, 0.16f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.26f, 0.22f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.32f, 0.26f, 1.0f);
    c[ImGuiCol_TitleBgActive] = green_lo;
    c[ImGuiCol_CheckMark] = green_hi;
    c[ImGuiCol_SliderGrab] = green;
    c[ImGuiCol_SliderGrabActive] = green_hi;
    c[ImGuiCol_Button] = ImVec4(0.17f, 0.25f, 0.20f, 1.0f);
    c[ImGuiCol_ButtonHovered] = green_lo;
    c[ImGuiCol_ButtonActive] = green;
    c[ImGuiCol_Header] = ImVec4(0.17f, 0.25f, 0.20f, 1.0f);
    c[ImGuiCol_HeaderHovered] = green_lo;
    c[ImGuiCol_HeaderActive] = green;
    c[ImGuiCol_Tab] = ImVec4(0.12f, 0.17f, 0.14f, 1.0f);
    c[ImGuiCol_TabHovered] = green;
    c[ImGuiCol_TabSelected] = green_lo;
    c[ImGuiCol_SeparatorHovered] = green;
    c[ImGuiCol_NavCursor] = green_hi;
    c[ImGuiCol_Text] = ImVec4(0.93f, 0.95f, 0.93f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.62f, 0.58f, 1.0f);
    g_base_style = st;
}

void load_font() {
    ImGuiIO &io = ImGui::GetIO();
    static const char *candidates[] = {
#ifdef _WIN32
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
#endif
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/opentype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    for (const char *path : candidates) {
        if (SDL_GetPathInfo(path, nullptr) && io.Fonts->AddFontFromFileTTF(path)) return;
    }
    io.Fonts->AddFontDefaultVector();
}

void help_marker(const char *text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool combo(const char *label, int *value, const char *const items[], int count) {
    return ImGui::Combo(label, value, items, count);
}

std::string key_name(int sc) {
    if (sc <= 0) return "-";
    const char *n = SDL_GetScancodeName((SDL_Scancode)sc);
    return (n && *n) ? n : "?";
}

// The gamepad's family, by its buttons' names: PlayStation, Xbox, Nintendo, or none
// connected (then the buttons are named by where they are).
enum PadFamily { kFamilyNone, kFamilyPlayStation, kFamilyXbox, kFamilyNintendo, kFamilyOther };

PadFamily pad_family() {
    SDL_Gamepad *pad = frontend_gamepad();
    if (!pad) return kFamilyNone;
    switch (SDL_GetGamepadType(pad)) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: return kFamilyPlayStation;
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return kFamilyXbox;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return kFamilyNintendo;
    default: return kFamilyOther;
    }
}

// A gamepad button as the connected gamepad names it (by position with none connected).
std::string pad_name(int b) {
    PadFamily f = pad_family();
    SDL_Gamepad *pad = frontend_gamepad();
    bool ps = f == kFamilyPlayStation, xbox = f == kFamilyXbox || f == kFamilyOther, nin = f == kFamilyNintendo;
    if (pad && b >= SDL_GAMEPAD_BUTTON_SOUTH && b <= SDL_GAMEPAD_BUTTON_NORTH) {
        switch (SDL_GetGamepadButtonLabel(pad, (SDL_GamepadButton)b)) {
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return tr("Cruz");
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return tr("Círculo");
        case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return tr("Cuadrado");
        case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return tr("Triángulo");
        case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
        case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
        case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
        default: break;
        }
    }
    switch (b) {
    case kPadNone: return "-";
    case kPadLeftTrigger: return ps ? "L2" : xbox ? "LT" : nin ? "ZL" : "ZL / LT";
    case kPadRightTrigger: return ps ? "R2" : xbox ? "RT" : nin ? "ZR" : "ZR / RT";
    case SDL_GAMEPAD_BUTTON_SOUTH: return tr("Abajo (B / A Xbox)");
    case SDL_GAMEPAD_BUTTON_EAST: return tr("Derecha (A / B Xbox)");
    case SDL_GAMEPAD_BUTTON_WEST: return tr("Izquierda (Y / X Xbox)");
    case SDL_GAMEPAD_BUTTON_NORTH: return tr("Arriba (X / Y Xbox)");
    case SDL_GAMEPAD_BUTTON_BACK:
        return ps ? (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5 ? "Create" : "Share") : xbox ? "View"
               : nin ? "-" : "Select / Back";
    case SDL_GAMEPAD_BUTTON_START: return ps ? "Options" : xbox ? "Menu" : nin ? "+" : "Start";
    case SDL_GAMEPAD_BUTTON_GUIDE: return ps ? "PS" : xbox ? "Xbox" : nin ? "Home" : "Guide / Home";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return ps ? "L3" : tr("Clic stick izq.");
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return ps ? "R3" : tr("Clic stick der.");
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ps ? "L1" : xbox ? "LB" : nin ? "L" : "L / LB";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ps ? "R1" : xbox ? "RB" : nin ? "R" : "R / RB";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return tr("Cruceta arriba");
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return tr("Cruceta abajo");
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return tr("Cruceta izquierda");
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return tr("Cruceta derecha");
    case SDL_GAMEPAD_BUTTON_TOUCHPAD: return tr("Pulsar el panel táctil");
    default: {
        const char *n = SDL_GetGamepadStringForButton((SDL_GamepadButton)b);
        return n ? n : "?";
    }
    }
}

// What does an action: its gamepad button and / or its key, for the guide.
std::string bound(int a) {
    const Config &c = g_cfg;
    std::string pad = c.pad[a] != kPadNone ? pad_name(c.pad[a]) : "";
    std::string key = c.key[a] > 0 ? key_name(c.key[a]) : "";
    if (pad.empty()) return key.empty() ? std::string(tr("(sin asignar)")) : trf("tecla %s", key.c_str());
    if (key.empty()) return pad;
    return trf("%s (tecla %s)", pad.c_str(), key.c_str());
}

// ------------------------------------------------------------------ pages

// NVIDIA: presentation through Vulkan, DLSS Frame Generation and Reflex (vkpresent.h)
void page_nvidia() {
    Config &c = g_cfg;
    ImGui::SeparatorText("NVIDIA");
    VkpStatus st = vkp_status();
    bool vulkan = video_vulkan();
#ifdef _WIN32
    const ImVec4 warn(1.0f, 0.8f, 0.4f, 1.0f);
    const char *presenters[] = {"OpenGL", tr("Vulkan (para DLSS Frame Generation)")};
    int pv = c.present_vulkan ? 1 : 0;
    if (combo(tr("Presentación"), &pv, presenters, 2)) {
        c.present_vulkan = pv == 1;
        config_save();
    }
    help_marker(tr("Cómo llega la imagen a la pantalla. El juego dibuja siempre con OpenGL; con Vulkan, la "
                   "imagen pasa a Vulkan para presentarla, que es lo que necesita DLSS Frame Generation. Se "
                   "aplica al reiniciar el juego."));
    if (c.present_vulkan != vulkan) {
        if (c.present_vulkan && !st.reason.empty())   // it was tried at start and failed
            ImGui::TextWrapped(tr("Al empezar no se pudo usar Vulkan: %s."), st.reason.c_str());
        ImGui::TextColored(warn, "%s", tr("Se aplica al reiniciar el juego."));
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Reiniciar ahora"))) {
            config_save();
            frontend_restart();
        }
        ImGui::TextDisabled("%s", tr("Lo que no hayas guardado dentro del juego se pierde al reiniciar."));
    }
#else
    ImGui::TextDisabled("%s", tr("DLSS Frame Generation y Reflex son de la versión de Windows."));
#endif
    ImGui::BeginDisabled(!vulkan || !st.fg_available);
    ImGui::Checkbox("DLSS Frame Generation (x2)", &c.dlss_fg);
    ImGui::EndDisabled();
    help_marker(tr("La tarjeta gráfica genera una imagen intermedia entre cada dos del juego: 120 imágenes por "
                   "segundo en lugar de 60, más fluidas en pantallas de 120 Hz o más. El juego sigue funcionando "
                   "a su velocidad. Necesita una NVIDIA GeForce RTX 40 o 50, la presentación con Vulkan y la "
                   "«Programación de GPU acelerada por hardware» de Windows. Con ella la sincronización vertical "
                   "la pone G-SYNC o el panel de control de NVIDIA, no el juego."));
    if (!vulkan) {
        ImGui::TextDisabled("%s", tr("Necesita la presentación con Vulkan."));
    } else if (!st.fg_available) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled(tr("No disponible: %s"), st.reason.c_str());
        ImGui::PopTextWrapPos();
    } else if (c.dlss_fg) {
        std::string why = frontend_frame_gen_blocker();
        ImGui::PushTextWrapPos(0);
        if (why.empty()) ImGui::TextDisabled("%s", tr("Lista: genera imágenes durante el juego (en este menú está en pausa)."));
        else ImGui::TextDisabled("%s", why.c_str());
        ImGui::PopTextWrapPos();
    }
    const char *reflex[] = {tr("Desactivado"), tr("Activado"), tr("Activado + Boost")};
    bool fg_on = vulkan && st.fg_available && c.dlss_fg && frontend_frame_gen_blocker().empty();
    int shown = fg_on ? std::max(c.reflex, 1) : c.reflex;
    ImGui::BeginDisabled(!st.reflex);
    if (combo(tr("NVIDIA Reflex (baja latencia)"), &shown, reflex, 3)) c.reflex = shown;
    ImGui::EndDisabled();
    help_marker(tr("Reduce el retraso entre pulsar un botón y verlo en pantalla. Boost además mantiene la "
                   "tarjeta gráfica a más frecuencia. Con DLSS Frame Generation va siempre activado."));
    if (vulkan && !st.versions.empty()) ImGui::TextDisabled("%s", st.versions.c_str());
    if (vulkan) ImGui::TextDisabled(tr("Vulkan presenta (%s), pantalla a %.0f Hz"), st.present_mode.c_str(), frontend_display_hz());
}

void page_graphics(Machine &m) {
    Config &c = g_cfg;
    bool changed = false;

    ImGui::SeparatorText(tr("Renderizado 3D"));
    const char *renderers[] = {tr("Software (CPU)"), tr("OpenGL clásico"), tr("Alta calidad (compute)")};
    if (ImGui::BeginCombo(tr("Renderizador"), renderers[c.renderer])) {
        for (int i = 0; i < 3; i++) {
            bool ok = video_supports(i);
            ImGui::BeginDisabled(!ok);
            if (ImGui::Selectable(renderers[i], c.renderer == i)) {
                c.renderer = i;
                changed = true;
            }
            ImGui::EndDisabled();
            if (!ok && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(tr("Necesita OpenGL 4.3 (la tarjeta gráfica ofrece %s)"), video_gl_version().c_str());
        }
        ImGui::EndCombo();
    }
    help_marker(tr("El de alta calidad usa la tarjeta gráfica (compute shaders) y es el que mejor se ve en alta "
                   "resolución. 'Software' imita la DS exactamente, pero solo a 256x192."));

    bool soft = video_active_renderer() == kRendererSoftware;
    bool compute = video_active_renderer() == kRendererCompute;

    ImGui::BeginDisabled(soft);
    const char *scales[] = {tr("Automática (según la ventana)"), tr("1x nativa (256x192)"), "2x (512x384)", "3x (768x576)",
                            "4x (1024x768)", "5x (1280x960)", "6x (1536x1152)", "7x (1792x1344)", "8x (2048x1536)"};
    char preview[64];
    int now_scale = video_active_scale();
    if (c.scale == 0 && !soft) snprintf(preview, sizeof preview, tr("Automática: ahora %dx (%dx%d)"), now_scale, 256 * now_scale, 192 * now_scale);
    else snprintf(preview, sizeof preview, "%s", scales[c.scale]);
    if (ImGui::BeginCombo(tr("Resolución interna"), preview)) {
        for (int i = 0; i < 9; i++)
            if (ImGui::Selectable(scales[i], c.scale == i)) {
                c.scale = i;
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    help_marker(tr("Resolución a la que se dibuja el 3D. Si es mayor que la ventana, la imagen se reduce "
                   "con supermuestreo (bordes sin dientes de sierra). En automática, si la tarjeta gráfica no "
                   "llega a 60 FPS, se baja sola un paso y se recuerda para esta tarjeta."));
    if (!soft && c.scale == 0 && c.auto_limit < video_window_scale()) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), tr("Limitada a %dx para mantener los 60 FPS (la ventana pide %dx)."),
                           c.auto_limit, video_window_scale());
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Quitar límite"))) {
            frontend_reset_auto_limit();
            changed = true;
        }
    }

    if (compute) {
        if (ImGui::Checkbox(tr("Coordenadas de alta precisión"), &c.hires_coords)) changed = true;
        help_marker(tr("Coloca los vértices con precisión de subpíxel: menos temblor en los polígonos."));
    } else if (video_active_renderer() == kRendererOpenGL) {
        if (ImGui::Checkbox(tr("Polígonos mejorados"), &c.better_polygons)) changed = true;
    } else {
        if (ImGui::Checkbox(tr("Usar varios hilos de la CPU"), &c.soft_threaded)) changed = true;
    }

    ImGui::SeparatorText(tr("Texturas"));
    ImGui::BeginDisabled(!compute);
    const char *tex[] = {tr("Desactivado"), "", "xBRZ 2x", "xBRZ 3x", "xBRZ 4x", "xBRZ 5x", "xBRZ 6x"};
    if (ImGui::BeginCombo(tr("Escalado de texturas"), tex[c.tex_scale == 1 ? 0 : c.tex_scale])) {
        for (int i : {1, 2, 3, 4, 5, 6}) {
            if (ImGui::Selectable(tex[i == 1 ? 0 : i], c.tex_scale == i)) {
                c.tex_scale = i;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    help_marker(tr("Redibuja cada textura del juego a mayor resolución con el algoritmo xBRZ: bordes "
                   "limpios en lugar de píxeles grandes."));
    if (ImGui::Checkbox(tr("Suavizado de texturas (filtro bilineal)"), &c.tex_filter)) changed = true;
    if (ImGui::Checkbox(tr("Paquetes de texturas HD (carpeta 'texturas')"), &c.tex_packs)) changed = true;
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Recargar"))) {
        int n = texenhance_reload_packs();
        osd_message(tr("%d texturas de reemplazo encontradas"), n);
    }
    help_marker(tr("Mods: cualquier PNG en 'texturas' cuyo nombre termine en el código de una textura del juego "
                   "la sustituye. Para obtener los códigos, activa el volcado de texturas."));
    if (ImGui::Checkbox(tr("Volcar las texturas del juego a 'texturas/volcado'"), &c.tex_dump)) changed = true;
    ImGui::EndDisabled();
    if (!compute) ImGui::TextDisabled("%s", tr("Las opciones de texturas necesitan el renderizador de alta calidad."));
    TexStats ts = texenhance_stats();
    if (compute)
        ImGui::TextDisabled(tr("Texturas mejoradas: %llu  reemplazadas: %llu  volcadas: %llu  (%d en paquetes)"),
                            (unsigned long long)ts.enhanced, (unsigned long long)ts.replaced,
                            (unsigned long long)ts.dumped, ts.pack_files);

    ImGui::SeparatorText(tr("Gráficos 2D"));
    ImGui::BeginDisabled(soft);
    if (ImGui::Checkbox(tr("Suavizar textos, menús e iconos (xBRZ)"), &c.smooth_2d)) changed = true;
    ImGui::EndDisabled();
    help_marker(tr("Los diálogos, menús, iconos, el mapa y el marcador son gráficos 2D de la DS (256x192 "
                   "píxeles). Con esto se redibujan a la resolución interna con las reglas de xBRZ: letras y "
                   "bordes redondeados en lugar de cuadrados. El 3D no cambia."));
    if (soft) ImGui::TextDisabled("%s", tr("Necesita uno de los renderizadores OpenGL."));

    ImGui::SeparatorText(tr("Imagen"));
    const char *filters[] = {tr("Nítido (píxeles exactos)"), tr("Suave (bilineal)"), tr("Nítido sin dientes (sharp bilinear)")};
    combo(tr("Filtro de escalado"), &c.filter, filters, 3);
    if (ImGui::Checkbox(tr("Sincronización vertical (VSync)"), &c.vsync)) video_set_vsync(c.vsync);
    help_marker(tr("Evita el 'tearing'. Con monitores de 60 Hz el juego se sincroniza con la pantalla."));
    ImGui::Checkbox(tr("Mostrar FPS"), &c.show_fps);

    ImGui::SeparatorText(tr("Fotogramas por segundo"));
    static const int kFps[] = {30, 60, 120, 144, 165, 240, 0};
    const char *fps_names[] = {"30", tr("60 (como la DS)"), "120", "144", "165", "240", tr("Ilimitado (con VSync, los de la pantalla)")};
    int fps_sel = -1;
    for (int i = 0; i < 7; i++)
        if (c.fps_limit == kFps[i]) fps_sel = i;
    char fps_preview[48];
    if (fps_sel >= 0) snprintf(fps_preview, sizeof fps_preview, "%s", fps_names[fps_sel]);
    else snprintf(fps_preview, sizeof fps_preview, tr("Otro: %d"), c.fps_limit);
    if (ImGui::BeginCombo(tr("Límite de FPS"), fps_preview)) {
        for (int i = 0; i < 7; i++)
            if (ImGui::Selectable(fps_names[i], fps_sel == i)) c.fps_limit = kFps[i];
        if (ImGui::Selectable(tr("Otro valor..."), fps_sel < 0) && fps_sel >= 0) c.fps_limit = 200;
        ImGui::EndCombo();
    }
    help_marker(tr("Cuántas imágenes por segundo se muestran. El juego sigue funcionando a la velocidad de la "
                   "DS (60 por segundo): por encima de 60, entre dos fotogramas del juego se dibujan imágenes "
                   "intermedias con el 3D a medio camino (movimiento 3D fluido, experimental); por debajo, se "
                   "muestran menos. Con VSync, como mucho la frecuencia de la pantalla."));
    if (fps_sel < 0) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
        if (ImGui::InputInt("FPS##otro", &c.fps_limit, 1, 10)) c.fps_limit = std::clamp(c.fps_limit, 30, 1000);
    }
    if (ImGui::Checkbox(tr("Movimiento 3D fluido (experimental)"), &c.smooth_3d)) interp_reset();
    help_marker(tr("La DS dibuja el 3D de este juego 30 veces por segundo. Con esto se calcula dónde está cada "
                   "polígono entre dos de esos dibujos, para mover el 3D a 60 FPS o más. Los textos, menús e "
                   "iconos (2D) siguen como en la DS. El 3D se ve 1/60 s más tarde, y por encima de 60 FPS toda "
                   "la imagen unos milisegundos más. En cortes de cámara y cambios de escena se ve tal cual. "
                   "Necesita el renderizador de alta calidad.\n\nEs experimental y viene desactivado: aún tiene "
                   "algunos fallos (algún objeto que se ve raro o se mueve mal un momento). Si ves alguno, "
                   "desmárcalo y el 3D se ve como en la DS."));
    {
        bool over = c.fps_limit == 0 || c.fps_limit > 60;
        double hz = frontend_display_hz();
        const char *why = nullptr;
        char buf[160];
        if (c.smooth_3d && !compute) why = tr("El movimiento 3D fluido necesita el renderizador de alta calidad.");
        else if (over && !c.smooth_3d) why = tr("Sin el movimiento 3D fluido, como mucho 60 FPS.");
        else if (over && vkp_frame_gen_available() && c.dlss_fg && video_vulkan() && hz >= 99.0)
            why = tr("Con DLSS Frame Generation, las imágenes de más las genera DLSS (60 + 60).");
        else if (over && c.vsync && hz > 1.0 && (c.fps_limit == 0 || c.fps_limit > hz + 0.5)) {
            snprintf(buf, sizeof buf, tr("Con VSync, como mucho %.0f FPS (la frecuencia de esta pantalla)."), hz);
            why = buf;
        } else if (over && !interp_available(m))
            why = tr("El movimiento 3D fluido se activa al terminar de preparar los shaders.");
        if (why) {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s", why);
            ImGui::PopTextWrapPos();
        }
    }

    page_nvidia();
    if (changed) video_apply(m);
}

void page_screens(Machine &m) {
    Config &c = g_cfg;
    bool changed = false;
    ImGui::SeparatorText(tr("Disposición"));
    const char *layouts[] = {tr("Vertical (como la DS)"), tr("Horizontal (lado a lado)"),
                             tr("Híbrida (grande + minimapa)"), tr("Una sola pantalla")};
    for (int i = 0; i < 4; i++)
        if (ImGui::RadioButton(layouts[i], &c.layout, i)) changed = true;
    help_marker(tr("La híbrida aprovecha los monitores panorámicos (16:9): la pantalla del juego en "
                   "grande y la otra (el mapa) pequeña a su lado."));

    if (c.layout == kLayoutHybrid) {
        if (ImGui::SliderInt(tr("Tamaño del minimapa"), &c.hybrid_small, 20, 50, "%d %%")) changed = true;
        help_marker(tr("Ancho de la pantalla pequeña respecto de la grande. Con 33 % las dos llenan "
                       "una pantalla 16:9."));
        ImGui::Checkbox(tr("Vertical cuando el juego usa las dos pantallas"), &c.hybrid_auto_vertical);
        help_marker(tr("En las escenas con texto o imágenes en las dos pantallas, los menús y la "
                       "pantalla de título, las muestra una encima de otra, como en la DS, y vuelve "
                       "al minimapa al terminar."));
    }
    if (c.layout == kLayoutHybrid || c.layout == kLayoutSingle) {
        const char *mains[] = {tr("Automática (el 3D, o el mapa al dibujar en él)"), tr("Superior"), tr("Inferior")};
        if (combo(tr("Pantalla principal"), &c.main_screen, mains, 3)) changed = true;
    } else {
        if (ImGui::Checkbox(tr("Intercambiar pantallas"), &c.swap)) changed = true;
    }
    ImGui::TextDisabled(tr("Tecla para intercambiar: %s"), key_name(c.key[kActSwap]).c_str());

    if (ImGui::SliderInt(tr("Separación entre pantallas"), &c.gap, 0, 96, "%d px")) changed = true;
    if (ImGui::Checkbox(tr("Escalado entero (píxeles del mismo tamaño)"), &c.integer_scale)) changed = true;

    ImGui::SeparatorText(tr("Ventana"));
    bool fs = c.fullscreen;
    if (ImGui::Checkbox(tr("Pantalla completa"), &fs)) frontend_set_fullscreen(fs);
    ImGui::SameLine();
    ImGui::TextDisabled("(%s)", key_name(c.key[kActFullscreen]).c_str());
    ImGui::Checkbox(tr("Pausar cuando la ventana no está activa"), &c.pause_unfocused);

    // the automatic internal resolution depends on the size of the screens
    if (changed && c.scale == 0) video_apply(m);
}

void binding_button(int action, bool key) {
    Config &c = g_cfg;
    bool capturing = g_capture == action && g_capture_key == key;
    std::string label = capturing ? (key ? tr("Pulsa una tecla...") : tr("Pulsa un botón..."))
                                  : (key ? key_name(c.key[action]) : pad_name(c.pad[action]));
    label += key ? "##k" : "##p";
    label += std::to_string(action);
    if (ImGui::Button(label.c_str(), ImVec2(-FLT_MIN, 0))) {
        g_capture = action;
        g_capture_key = key;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (key) c.key[action] = 0;
        else c.pad[action] = kPadNone;
    }
}

void page_controls() {
    Config &c = g_cfg;
    SDL_Gamepad *pad = frontend_gamepad();
    if (pad) {
        const char *n = SDL_GetGamepadName(pad);
        ImGui::Text(tr("Mando conectado: %s"), n ? n : tr("sí"));
    } else {
        ImGui::TextDisabled("%s", tr("Ningún mando conectado (se detecta al enchufarlo)."));
    }

    ImGui::SeparatorText(tr("Forma de jugar"));
    int style = c.control_style;
    ImGui::RadioButton(tr("Mando: sin pantalla táctil (experimental)"), &style, kControlPad);
    ImGui::SameLine();
    ImGui::RadioButton(tr("Pantalla táctil (como en la DS)"), &style, kControlTouch);
    if (style != c.control_style) {   // each way of playing has its own controls
        c.control_style = style;
        config_default_controls(c);
        g_capture = -1;
    }
    bool pad_style = c.control_style == kControlPad;
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    if (pad_style)
        ImGui::TextWrapped("%s", tr("Los botones hacen lo que en la DS se hace con el lápiz: mover a Link, hablar, la "
                                    "espada, la voltereta, los objetos, el tren y las respuestas. Es experimental: la "
                                    "pestaña \"Cómo jugar\" lo explica todo."));
    else
        ImGui::TextWrapped("%s", tr("Como en la DS: el ratón (clic izquierdo) o el puntero del mando (stick derecho y "
                                    "gatillo derecho) son el lápiz sobre la pantalla inferior."));
    ImGui::TextWrapped("%s", tr("Clic en un control para cambiarlo, clic derecho para borrarlo, Esc para cancelar."));
    ImGui::PopStyleColor();

    float below = ImGui::GetFrameHeightWithSpacing() * (pad_style ? 8.6f : 6.6f);
    if (ImGui::BeginTable("binds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY,
                          ImVec2(0, std::fmax(ImGui::GetContentRegionAvail().y - below, ImGui::GetFontSize() * 8)))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Acción"), ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn(tr("Teclado"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(tr("Mando"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableHeadersRow();
        auto group = [](const char *name) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
            ImGui::TextUnformatted(name);
            ImGui::PopStyleColor();
        };
        auto rows = [](std::initializer_list<int> actions) {
            for (int a : actions) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(action_label(a));
                ImGui::TableNextColumn();
                binding_button(a, true);
                ImGui::TableNextColumn();
                binding_button(a, false);
            }
        };
        if (pad_style) {
            group(tr("Link a pie y el tren"));
            rows({kActTalk, kActSword, kActRoll, kActItem, kActMoveUp, kActMoveDown, kActMoveLeft, kActMoveRight,
                  kActWalk});
        }
        group(tr("Botones de la DS"));
        rows({kActA, kActB, kActX, kActY, kActL, kActR, kActStart, kActSelect, kActUp, kActDown, kActLeft, kActRight});
        group(tr("Otros"));
        rows({kActBlow, kActTouch, kActFast, kActSwap, kActShot, kActFullscreen});
        ImGui::EndTable();
    }
    if (pad_style) {
        const char *sticks[] = {tr("Mover a Link (cruceta en los menús)"), tr("Cruceta"), tr("Nada")};
        combo(tr("Stick izquierdo"), &c.left_stick, sticks, 3);
        help_marker(tr("'Mover a Link': poco inclinado camina, del todo corre. En el tren es la palanca: cada "
                       "empujón arriba o abajo cambia una marcha (mantenido, sigue cambiando) e izquierda o derecha "
                       "elige el desvío cuando aparece. En los menús y el mapa hace de cruceta."));
        ImGui::Checkbox(tr("Espada: atacar al enemigo más cercano"), &c.sword_target);
        help_marker(tr("Con un enemigo cerca, el botón de la espada hace que Link salte hacia él y le ataque (como "
                       "tocarlo en la DS); si no hay ninguno, da un tajo hacia donde mira. Mantenido y soltado: "
                       "ataque circular; con el Esgrimidorium y manteniéndolo casi un segundo, el gran ataque "
                       "circular."));
    } else {
        bool dpad = c.left_stick != kStickOff;
        if (ImGui::Checkbox(tr("El stick izquierdo hace de cruceta"), &dpad)) c.left_stick = dpad ? kStickDpad : kStickOff;
    }
    ImGui::Checkbox(tr("El stick derecho mueve un puntero en la pantalla inferior"), &c.right_stick_cursor);
    help_marker(tr("El puntero toca la pantalla con 'Tocar con el puntero del mando' (gatillo derecho). Con los "
                   "controles de mando, conduciendo el tren el stick derecho mira alrededor; si hay un mensaje en "
                   "pantalla vuelve a mover el puntero, para poder elegir la respuesta."));
    const char *touchpads[] = {tr("Desactivado"), tr("Toca donde está el dedo"), tr("El dedo mueve el puntero; pulsarlo toca")};
    if (combo(tr("Panel táctil"), &c.touchpad, touchpads, 3)) frontend_apply_touchpad();
    help_marker(tr("El panel táctil de los mandos de PlayStation 5 y 4 hace de pantalla táctil de la DS: cada punto "
                   "del panel es un punto de la pantalla de abajo, y se ve dónde está el dedo. \"Toca donde está el "
                   "dedo\": apoyarlo es tocar, como con el lápiz. \"El dedo mueve el puntero\": apoyarlo solo mueve "
                   "el puntero, y al pulsar el panel (hundirlo hasta el clic) se toca; más preciso para botones "
                   "pequeños. Con Steam abierto, desactiva Steam Input para este juego o el panel no llega."));
    for (int i = 0; i < 2; i++) {   // per stick: sensitivity and dead zone, side by side
        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(i == 0 ? tr("Stick izquierdo") : tr("Stick derecho"));
        ImGui::SameLine(ImGui::GetFontSize() * 7.5f);
        float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x - ImGui::GetFontSize() * 1.6f) * 0.5f;
        ImGui::SetNextItemWidth(w);
        if (ImGui::SliderInt("##sens", &c.stick_sensitivity[i], 50, 200, tr("sensibilidad %d %%")))
            c.stick_sensitivity[i] = (c.stick_sensitivity[i] + 2) / 5 * 5;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(w);
        ImGui::SliderInt("##dead", &c.stick_deadzone[i], 0, 50, tr("zona muerta %d %%"));
        if (i == 0)
            help_marker(tr("Sensibilidad: con más, el stick izquierdo hace correr a Link inclinándolo menos y el "
                           "derecho mueve el puntero más deprisa. Zona muerta: cuánto se puede mover el stick sin "
                           "que haga nada; súbela si Link o el puntero se mueven solos."));
        ImGui::PopID();
    }
    if (ImGui::Button(tr("Restaurar controles por defecto"))) {
        config_default_controls(c);
        g_capture = -1;
    }
}

// How to play with a gamepad: what each button does where, with the buttons as bound now.
void page_howto() {
    Config &c = g_cfg;
    const ImVec4 warn(1.0f, 0.8f, 0.4f, 1.0f);
    ImGui::SeparatorText(tr("Jugar con mando (experimental)"));
    ImGui::TextWrapped("%s", tr("Spirit Tracks se hizo para jugar con el lápiz de la DS. Con la forma de jugar \"Mando: sin "
                                "pantalla táctil\", los botones hacen esos toques por ti: Link se mueve con el stick, y hablar, "
                                "la espada, los objetos, el tren y las preguntas tienen su botón."));
    ImGui::TextColored(warn, "%s", tr("Es una función experimental."));
    ImGui::TextWrapped(tr("Puede que algo no responda como esperas. Siempre puedes tocar la pantalla de abajo "
                          "como en la DS: con el ratón, con el puntero del stick derecho (%s toca) o con el panel "
                          "táctil de un mando de PlayStation."),
                       bound(kActTouch).c_str());
    if (c.control_style != kControlPad) {
        ImGui::Spacing();
        ImGui::TextColored(warn, "%s", tr("Ahora está elegida la forma \"Pantalla táctil (como en la DS)\"."));
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Jugar con mando"))) {
            c.control_style = kControlPad;
            config_default_controls(c);
        }
    }
    auto section = [](const char *name) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
        ImGui::TextUnformatted(name);
        ImGui::PopStyleColor();
    };
    auto row = [](const std::string &what, const std::string &how) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", what.c_str());
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", how.c_str());
    };
    const std::string talk = bound(kActTalk), sword = bound(kActSword), roll = bound(kActRoll),
                      item = bound(kActItem);
    ImGui::Spacing();
    if (ImGui::BeginTable("howto", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn(tr("Qué"), ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn(tr("Cómo"), ImGuiTableColumnFlags_WidthStretch, 2.6f);
        ImGui::TableHeadersRow();
        section(tr("A pie"));
        const char *t = talk.c_str(), *sw = sword.c_str(), *ro = roll.c_str(), *it = item.c_str();
        const std::string blow = bound(kActBlow), touch = bound(kActTouch);
        row(tr("Moverse"), tr("Stick izquierdo: poco inclinado, Link camina; del todo, corre."));
        row(tr("Hablar, mirar, coger, lanzar"), trf("%s: con la persona más cercana hacia la que mira Link, o con lo "
                                                    "que tiene delante. También pasa los mensajes.", t));
        row(tr("Espada"), trf("%s: salta hacia el enemigo más cercano y le ataca; sin ninguno, un tajo. Mantenido y "
                              "soltado, ataque circular (con el Esgrimidorium, casi un segundo: el gran ataque "
                              "circular).", sw));
        row(tr("Voltereta"), trf("%s, hacia donde va Link.", ro));
        section(tr("Objetos"));
        row(tr("Apuntar y usar"), trf("Mantén %s: Link saca el objeto y sale un punto de mira. Apunta con el stick "
                                      "izquierdo (si no lo mueves, apunta al enemigo más cercano) y suelta el botón "
                                      "para usarlo.", it));
        row(tr("Arco, bombas"), tr("La flecha va, o la bomba cae, donde está el punto de mira."));
        row(tr("Látigo"), tr("Se lanza en línea recta hacia el punto de mira."));
        row(tr("Bumerán, báculo"), tr("Siguen el camino que haga el punto de mira mientras mantienes el botón: "
                                      "mueve el stick en curva para que el bumerán dé la vuelta."));
        row(tr("Vórtice del viento"), trf("Mientras mantienes el botón, Link mira hacia el punto de mira; al soltarlo, "
                                          "sopla solo (también puedes soplar tú con %s).", blow.c_str()));
        row(tr("Sin guardarlo"), trf("%s con el objeto fuera lo usa y sigue apuntando; %s lo guarda sin usarlo.", sw, ro));
        section(tr("Preguntas"));
        row(tr("Elegir la respuesta"), trf("Cruceta (o stick) arriba y abajo: una flecha señala la respuesta. %s la "
                                           "elige.", t));
        section(tr("El tren"));
        row(tr("Palanca y desvíos"), tr("Stick izquierdo arriba y abajo cambia de marcha (mantenido, sigue cambiando); "
                                        "a la izquierda o a la derecha elige el desvío cuando aparece su palanca."));
        row(tr("Silbato, cañón"), trf("%s hace sonar el silbato mientras lo mantienes; %s dispara el cañón al enemigo "
                                      "más cercano.", ro, sw));
        row(tr("Mirar alrededor"), trf("Stick derecho. %s pasa los mensajes.", t));
        section(tr("Menús y lo demás"));
        row(tr("Barra de menú, mapa"), trf("%s abre la barra de menú y %s el mapa. En los menús, los botones son los "
                                           "de la DS.", bound(kActY).c_str(), bound(kActB).c_str()));
        row(tr("Tocar la pantalla"), trf("Para dibujar la ruta en el mapa, la flauta, el inventario o guiar a Zelda: "
                                         "el stick derecho mueve un puntero y %s toca (mantenlo para arrastrar). El "
                                         "ratón y el panel táctil también sirven.", touch.c_str()));
        row(tr("Soplar"), trf("%s (la flauta, el Vórtice del viento), o el micrófono del PC (F1 > Sonido).", blow.c_str()));
        ImGui::EndTable();
    }

    ImGui::SeparatorText(tr("Panel táctil (DualSense / DualShock 4)"));
    SDL_Gamepad *pad = frontend_gamepad();
    int touchpads = pad ? SDL_GetNumGamepadTouchpads(pad) : 0;
    if (touchpads > 0) {
        ImGui::TextWrapped("%s", tr("Este mando tiene panel táctil: es la pantalla de abajo de la DS, cada punto del panel "
                                    "un punto de la pantalla."));
    } else if (pad) {
        ImGui::TextDisabled("%s", tr("Este mando no tiene panel táctil (o no llega: con Steam, desactiva Steam Input)."));
    } else {
        ImGui::TextDisabled("%s", tr("Ningún mando conectado."));
    }
    const char *touchpad_modes[] = {tr("Desactivado"), tr("Toca donde está el dedo"), tr("El dedo mueve el puntero; pulsarlo toca")};
    if (combo(tr("Panel táctil"), &c.touchpad, touchpad_modes, 3)) frontend_apply_touchpad();
    ImGui::TextWrapped("%s", c.touchpad == kTouchpadDirect ? tr("Apoyar el dedo es tocar, como con el lápiz: para dibujar "
                                                                "la ruta, arrastra el dedo por el panel.")
                           : c.touchpad == kTouchpadClick ? tr("El dedo mueve el puntero y pulsar el panel (hasta el "
                                                               "clic) toca: mantenlo pulsado para arrastrar.")
                           : tr("El panel no hace nada."));
}

void page_game() {
    Config &c = g_cfg;
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", tr("Cambios sobre el juego original. Con todo en su valor por defecto, el juego es como en la DS."));
    ImGui::PopStyleColor();

    ImGui::SeparatorText("Link");
    if (ImGui::SliderInt(tr("Velocidad de Link"), &c.link_speed, 100, 200, "%d %%"))
        c.link_speed = (c.link_speed + 2) / 5 * 5;
    help_marker(tr("Lo rápido que va Link cuando lo mueves tú, al correr y al caminar. 100 % es la velocidad "
                   "original; las escenas en las que el juego lo mueve solo, la voltereta y el tren no cambian. "
                   "Ctrl + clic para escribir el número."));
    if (c.link_speed != 100) {
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Original"))) c.link_speed = 100;
    }
}

// F1 > Trucos (cheats.cpp): the adventure's hearts, rupees, items and ammunition, read
// from the game each time the page is drawn and written as soon as they change.
void page_cheats() {
    Config &c = g_cfg;
    CheatState s;
    bool ok = cheats_read(s);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", tr("Cambian la partida en curso al momento. Se quedan para siempre cuando guardas dentro del "
                                "juego (Menú > Guardar); si no guardas, al cargar la partida todo sigue como estaba."));
    ImGui::PopStyleColor();
    if (!ok) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "%s", tr("Carga tu partida: los trucos son para la aventura."));

    ImGui::BeginDisabled(!ok);
    ImGui::SeparatorText(tr("Vida y rupias"));
    int hearts = s.health_max / 4;
    if (ImGui::SliderInt(tr("Corazones"), &hearts, 3, 16)) cheats_set_hearts(hearts);
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Rellenar"))) cheats_refill_health();
    help_marker(tr("Contenedores de corazón (el juego llega hasta 16). Al cambiarlos se rellena la vida."));
    int rupees = s.rupees;
    if (ImGui::InputInt(tr("Rupias"), &rupees, 10, 100)) cheats_set_rupees(rupees);
    ImGui::SameLine();
    if (ImGui::SmallButton("9999")) cheats_set_rupees(9999);
    ImGui::EndDisabled();
    ImGui::Checkbox(tr("Vida infinita"), &c.cheat_health);
    help_marker(tr("Los corazones se rellenan en cuanto pierdes alguno. Se puede caer igual en un precipicio o "
                   "al agua (vuelves al borde, como siempre)."));
    ImGui::SameLine(0, ImGui::GetFontSize() * 2);
    ImGui::Checkbox(tr("Flechas y bombas infinitas"), &c.cheat_ammo);

    ImGui::BeginDisabled(!ok);
    ImGui::SeparatorText(tr("Objetos"));
    if (ImGui::BeginTable("items", 2)) {
        for (int i = 0; i < kCheatItemCount; i++) {
            const CheatItemInfo &it = kCheatItems[i];
            ImGui::TableNextColumn();
            bool have = (s.flags[it.id >> 5] >> (it.id & 31)) & 1;
            ImGui::PushID(it.id);
            if (ImGui::Checkbox(tr(it.name), &have)) cheats_set_item(it.id, have);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", tr("Los objetos nuevos se eligen en el menú de objetos del juego. Darte uno antes de tiempo "
                                "no adelanta la historia: solo te deja usarlo."));
    ImGui::PopStyleColor();

    ImGui::SeparatorText(tr("Munición y pociones"));
    bool bow = s.flags[0] & (1u << kItemBow), bombs = s.flags[0] & (1u << kItemBombs);
    const char *quivers[] = {tr("Carcaj pequeño (20 flechas)"), tr("Carcaj mediano (30)"), tr("Carcaj grande (50)")};
    const char *bags[] = {tr("Bolsa pequeña (10 bombas)"), tr("Bolsa mediana (20)"), tr("Bolsa grande (30)")};
    ImGui::BeginDisabled(!bow);
    int quiver = s.quiver;
    if (combo(tr("Flechas"), &quiver, quivers, 3)) cheats_set_quiver(quiver);
    ImGui::SameLine();
    ImGui::TextDisabled("%d", s.arrows);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!bombs);
    int bag = s.bomb_bag;
    if (combo(tr("Bombas"), &bag, bags, 3)) cheats_set_bomb_bag(bag);
    ImGui::SameLine();
    ImGui::TextDisabled("%d", s.bombs);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!bow && !bombs);
    if (ImGui::SmallButton(tr("Llenar flechas y bombas"))) cheats_refill_ammo();
    ImGui::EndDisabled();
    const char *potions[] = {tr("Vacío"), tr("Poción roja"), tr("Poción púrpura"), tr("Poción amarilla")};
    for (int i = 0; i < 2; i++) {
        int kind = std::clamp(s.potions[i], 0, 3);
        ImGui::PushID(100 + i);
        if (combo(i == 0 ? tr("Frasco 1") : tr("Frasco 2"), &kind, potions, 4)) cheats_set_potion(i, kind);
        ImGui::PopID();
    }

    ImGui::SeparatorText(tr("Otros"));
    int tears = s.tears, keys = s.keys;
    if (ImGui::SliderInt(tr("Lágrimas de la luz"), &tears, 0, 3)) cheats_set_tears(tears);
    help_marker(tr("Las de la Torre de los Dioses: con tres, la espada puede con los espectros."));
    if (ImGui::SliderInt(tr("Llaves pequeñas"), &keys, 0, 8)) cheats_set_keys(keys);
    help_marker(tr("Las de la mazmorra en la que estás."));
    ImGui::EndDisabled();
}

// A text setting: ImGui edits a fixed buffer.
bool input_text(const char *label, std::string &value, const char *hint = nullptr) {
    char buf[64];
    snprintf(buf, sizeof buf, "%s", value.c_str());
    bool changed = hint ? ImGui::InputTextWithHint(label, hint, buf, sizeof buf) : ImGui::InputText(label, buf, sizeof buf);
    if (changed) value = buf;
    return changed;
}

// F1 > Red local (netsync.cpp): two copies of the game on one network share their progress.
void page_lan() {
    Config &c = g_cfg;
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", tr("Para jugar cada uno en su PC y avanzar juntos: lo que consigue uno le llega también al "
                                "otro. Los dos PC en la misma red (el mismo router o wifi), con esto activado y el mismo "
                                "nombre de grupo. Cada uno juega con su propio archivo de guardado."));
    ImGui::PopStyleColor();
    ImGui::Checkbox(tr("Compartir el progreso con otras partidas de la red local"), &c.lan_sync);
    help_marker(tr("Se comparten los objetos, el tamaño del carcaj y de la bolsa de bombas y los contenedores de "
                   "corazón; y, si lo dejas marcado abajo, el avance de la historia. Lo que tiene el otro y tú no, "
                   "te llega al momento (y al revés). Nada se quita, salvo un objeto que el otro pierde mientras "
                   "juega (al cambiarlo por uno mejor, o con los trucos)."));
    ImGui::BeginDisabled(!c.lan_sync);
    input_text(tr("Nombre del grupo"), c.lan_group, "zelda");
    help_marker(tr("El mismo en los dos PC. Sirve para no mezclarse con otras partidas de la misma red."));
    input_text(tr("Tu nombre"), c.lan_name, tr("el nombre del PC"));
    ImGui::Checkbox(tr("Compartir también el avance de la historia"), &c.lan_story);
    help_marker(tr("Las marcas con las que el juego recuerda lo que ya ha pasado: escenas vistas, gente conocida, "
                   "vías recuperadas... Si vais por partes distintas de la historia, el que va por detrás se "
                   "encontrará cosas ya hechas, y alguna escena puede saltarse. Haz antes una copia de tu archivo "
                   "de guardado (.sav)."));
    ImGui::Checkbox(tr("Compartir también cofres, puertas e interruptores"), &c.lan_world);
    help_marker(tr("Lo que el juego recuerda de cada mazmorra, pueblo o zona: cofres abiertos, puertas abiertas con "
                   "llave, interruptores que se quedan pulsados, muros rotos... Lo que hace uno queda hecho para los "
                   "dos (un cofre que abre el otro ya lo encuentras abierto). Y si estáis en la misma zona a la vez, "
                   "lo que activa uno se activa también en el mundo del otro: un interruptor, una antorcha, una sala "
                   "sin enemigos... Las llaves pequeñas no se comparten: la puerta la abre el que tiene la llave."));
    ImGui::Checkbox(tr("Ver al otro jugador en tu mundo"), &c.coop);
    help_marker(tr("Cuando los dos estáis en el mismo sitio (la misma zona y la misma sala), ves al Link del otro "
                   "donde está, moviéndose como se mueve él, con su espada y sus objetos. Cada uno sigue en su propio "
                   "mundo: los enemigos, lo que hay en el suelo y lo que se mueve en la sala son de cada uno; lo que "
                   "el otro consigue te llega como se explica arriba. A pie, no en el tren."));
    ImGui::BeginDisabled(!c.coop);
    const char *looks[] = {tr("Como es"), tr("Más oscuro"), tr("Medio transparente")};
    combo(tr("Aspecto del otro Link"), &c.coop_look, looks, 3);
    help_marker(tr("Para distinguirlo del tuyo: los dos Links son iguales."));
    ImGui::EndDisabled();
    input_text(tr("IP del otro PC (opcional)"), c.lan_peer, tr("por ejemplo 192.168.1.20"));
    help_marker(tr("Solo si no os encontráis solos: algunas redes no dejan pasar los avisos que se envían a "
                   "todos. La IP del otro PC la da 'ipconfig' en su Símbolo del sistema (Dirección IPv4)."));
    ImGui::EndDisabled();

    NetsyncStatus st;
    netsync_status(st);
    ImGui::SeparatorText(tr("Estado"));
    if (!st.on) {
        ImGui::TextDisabled("%s", tr("Desactivado."));
    } else {
        if (!st.error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "%s", st.error.c_str());
        ImGui::Text(tr("Esta partida: %s"), st.in_game ? tr("en la aventura") : tr("sin cargar (lo compartido llega al cargarla)"));
        if (st.peers.empty()) {
            ImGui::TextDisabled("%s", tr("Buscando otras partidas..."));
        } else if (ImGui::BeginTable("peers", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn(tr("Partida"));
            ImGui::TableSetupColumn("IP");
            ImGui::TableSetupColumn(tr("Estado"));
            ImGui::TableHeadersRow();
            for (const NetsyncStatus::Peer &p : st.peers) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.address.c_str());
                ImGui::TableNextColumn();
                if (p.seconds > 5) ImGui::TextDisabled(tr("sin noticias desde hace %d s"), (int)p.seconds);
                else ImGui::TextUnformatted(p.in_game ? tr("jugando") : tr("sin cargar su partida"));
            }
            ImGui::EndTable();
        }
        CoopStatus cs;
        coop_status(cs);
        if (cs.on && !st.peers.empty()) {
            if (cs.other.seconds < 0 || cs.other.seconds > 3) {
                ImGui::TextDisabled("%s", tr("El otro Link: no se le ve (está en el tren, en un menú o sin jugar)."));
            } else if (cs.other.here) {
                ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), tr("%s está contigo, en la misma sala."),
                                   cs.other.name.c_str());
            } else {
                ImGui::Text(tr("%s está en otro sitio (zona %d, sala %d; tú: zona %d, sala %d)."), cs.other.name.c_str(),
                            cs.other.scene, cs.other.room, cs.scene, cs.room);
            }
        }
    }
    if (!st.log.empty()) {
        ImGui::SeparatorText(tr("Recibido"));
        for (size_t i = st.log.size(); i-- > 0;) ImGui::TextWrapped("%s", st.log[i].c_str());
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", tr("Lo recibido se queda al guardar dentro del juego, como lo que consigues tú. La primera vez, "
                                "Windows puede preguntar si el juego puede usar la red: permítelo en redes privadas."));
    ImGui::PopStyleColor();
}

void page_sound(Machine &m) {
    Config &c = g_cfg;
    if (ImGui::SliderInt(tr("Volumen"), &c.volume, 0, 100, "%d %%")) frontend_apply_audio();
    const char *interp[] = {tr("Ninguna (como la DS)"), tr("Lineal"), tr("Coseno"), tr("Cúbica"), tr("Gaussiana (SNES)")};
    if (combo(tr("Interpolación"), &c.interpolation, interp, 5))
        m.SPU.SetInterpolation((melonDS::AudioInterpolation)c.interpolation);
    help_marker(tr("Suaviza los sonidos de baja frecuencia de muestreo. 'Ninguna' suena exactamente como la consola."));
    ImGui::SeparatorText(tr("Micrófono"));
    if (ImGui::Checkbox(tr("Usar el micrófono del PC"), &c.real_mic)) frontend_apply_audio();
    help_marker(tr("Para tocar la Flauta terrenal soplando de verdad. Si no, mantén pulsada la tecla o el botón "
                   "de 'Soplar'. La flauta se desliza arrastrando con el ratón o con el puntero del mando (stick "
                   "derecho con el gatillo derecho pulsado)."));
    ImGui::TextDisabled(tr("Soplar: %s / %s"), key_name(c.key[kActBlow]).c_str(), pad_name(c.pad[kActBlow]).c_str());
}

// A new ROM / save file chosen from the menu: used from the next start.
std::string g_files_msg;
bool g_files_changed, g_files_error;

void page_system(Machine &m) {
    Config &c = g_cfg;
    int kind;
    std::string picked;
    if (pick_take(kind, picked)) {
        if (kind == kPickRom) {
            std::string why = rom_problem(picked);
            g_files_error = !why.empty();
            if (why.empty() && picked != c.rom) {
                c.rom = picked;
                c.save.clear();   // its own save, next to it
                g_files_changed = true;
                config_save();
            }
            g_files_msg = why.empty() ? "" : why;
        } else if (picked != g_save_path) {
            c.save = picked;
            g_files_changed = true;
            g_files_error = false;
            g_files_msg.clear();
            config_save();
        }
    }

    ImGui::SeparatorText(tr("Tu juego"));
    ImGui::TextWrapped(tr("ROM: %s (versión de %s)"), c.rom.c_str(), tr(g_game->name));
    ImGui::TextWrapped(tr("Partida guardada: %s"), g_save_path.c_str());
    // the game reads its language from the DS's settings when it starts; a language pack
    // (langpack.h) puts its texts in place of those of one of them
    {
        const LangPack *auto_pack = langpack_auto();
        std::string auto_label =
            trf("El del ordenador (%s)", auto_pack ? auto_pack->name.c_str() : language_name(system_language()));
        const LangPack *chosen = c.language_pack.empty() ? nullptr : langpack_find(c.language_pack);
        bool have = c.language != kLangAuto && (game_languages() & (1u << c.language));   // else the computer's
        std::string current = chosen && langpack_usable(*chosen) ? chosen->name
                              : have                              ? std::string(language_name(c.language))
                                                                  : auto_label;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::BeginCombo(tr("Idioma del juego"), current.c_str())) {
            for (int l = kLangAuto; l <= kLangSpanish; l++) {
                if (l != kLangAuto && !(game_languages() & (1u << l))) continue;
                bool sel = c.language_pack.empty() && c.language == l;
                if (ImGui::Selectable(l == kLangAuto ? auto_label.c_str() : language_name(l), sel) && !sel) {
                    c.language = l;
                    c.language_pack.clear();
                    g_files_changed = true;
                    config_save();
                }
            }
            for (const LangPack &p : langpacks()) {
                if (!langpack_usable(p)) continue;
                bool sel = c.language_pack == p.id;
                if (ImGui::Selectable(p.name.c_str(), sel) && !sel) {
                    c.language_pack = p.id;
                    g_files_changed = true;
                    config_save();
                }
            }
            ImGui::EndCombo();
        }
        help_marker(tr("El idioma de los textos del juego: los que trae tu versión (la europea, inglés, francés, "
                       "alemán, italiano y español; la de Estados Unidos, inglés, francés y español) y los "
                       "paquetes de idioma de la carpeta 'idiomas'. Se aplica al reiniciar. La partida guardada "
                       "sirve en cualquiera de ellos."));
        ui_language_combo();
        help_marker(tr("El idioma de este menú, de la pantalla de inicio y de los avisos del port. Cambia al "
                       "momento."));
    }
    ImGui::BeginDisabled(pick_busy());
    if (ImGui::Button(tr("Elegir otra ubicación del juego..."))) pick_file(kPickRom, c.rom);
    ImGui::SameLine();
    if (ImGui::Button(tr("Usar otro archivo de partida..."))) pick_file(kPickSave, g_save_path);
    ImGui::EndDisabled();
    if (g_files_error) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
        ImGui::TextWrapped("%s", g_files_msg.c_str());
        ImGui::PopStyleColor();
    }
    if (g_files_changed) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "%s", tr("Se usará la próxima vez que abras el juego."));
        ImGui::TextWrapped("%s", tr("Si reinicias ahora, se pierde lo que no hayas guardado dentro del juego."));
        if (ImGui::Button(tr("Reiniciar ahora"))) frontend_restart();
    }

    ImGui::SeparatorText(tr("Información"));
    ImGui::TextWrapped(tr("Tarjeta gráfica: %s"), video_gpu_name().c_str());
    ImGui::TextWrapped("OpenGL: %s", video_gl_version().c_str());
    ImGui::Text(tr("Presentación: %s"), video_vulkan() ? "Vulkan" : "OpenGL");
    const char *names[] = {tr("Software (CPU)"), tr("OpenGL clásico"), tr("Alta calidad (compute)")};
    int r = video_active_renderer();
    ImGui::Text(tr("Renderizador: %s, %dx"), r >= 0 ? names[r] : "-", video_active_scale());
    ImGui::Text(tr("Velocidad: %.1f FPS (la DS va a 59,8)"), frontend_fps());
    float gpu_ms;
    int gpu_scale;
    if (frontend_gpu_ms(gpu_ms, gpu_scale)) {
        ImGui::Text(tr("Trabajo de la tarjeta gráfica: %.1f ms por imagen a %dx (%.0f %% del tiempo)"), gpu_ms, gpu_scale,
                    gpu_ms / 16.74f * 100.0f);
        help_marker(tr("Lo que tarda la tarjeta gráfica en dibujar cada imagen del juego (el 3D, las capas 2D y "
                       "la ventana), medido mientras juegas. Cada imagen dura 16,7 ms: si se acerca, la "
                       "resolución automática baja."));
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped(tr("Configuración: %s"), config_path().c_str());
    ImGui::PopStyleColor();
    ImGui::Spacing();
    ImGui::TextWrapped("%s", tr("El juego guarda la partida él solo cuando guardas dentro del juego. "
                                "Cerrar sin guardar pierde lo que no se haya guardado."));
    ImGui::Spacing();
    if (ImGui::Button(tr("Volver al juego"), ImVec2(ImGui::GetFontSize() * 10, 0))) menu_set_open(false);
    ImGui::SameLine();
    if (ImGui::Button(tr("Salir del juego"), ImVec2(ImGui::GetFontSize() * 10, 0))) g_quit = true;
}

ImGuiTabItemFlags tab_flags(int tab) { return g_force_tab == tab ? ImGuiTabItemFlags_SetSelected : 0; }

}  // namespace

void ui_language_combo() {
    Config &c = g_cfg;
    std::string auto_label = trf("El del ordenador (%s)", ui_language_name(ui_system_language()));
    int cur = c.menu_language;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo(tr("Idioma del menú###menu_language"), cur == kUiAuto ? auto_label.c_str() : ui_language_name(cur))) {
        for (int l = kUiAuto; l < kUiLanguageCount; l++)
            if (ImGui::Selectable(l == kUiAuto ? auto_label.c_str() : ui_language_name(l), cur == l) && cur != l) {
                c.menu_language = l;
                ui_language_set(l);
                config_save();
            }
        ImGui::EndCombo();
    }
}

void menu_debug_select_tab(int tab) { g_force_tab = tab; }
int menu_page_count() { return 9; }
void menu_debug_scroll_to_end() { g_scroll_to_end = true; }

namespace {
void end_page_child() {
    if (g_scroll_to_end) ImGui::SetScrollY(ImGui::GetScrollMaxY());
    ImGui::EndChild();
}
}  // namespace

bool ui_init(SDL_Window *win, SDL_GLContext gl) {
    g_win = win;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    setup_base_style();
    load_font();
    if (!ImGui_ImplSDL3_InitForOpenGL(win, gl)) return false;
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) return false;
    return true;
}

void ui_process_event(const SDL_Event &e) { ImGui_ImplSDL3_ProcessEvent(&e); }

void ui_begin_frame() {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(g_win, &w, &h);
    float scale = std::fmin(w / 1000.0f, h / 720.0f);
    scale = std::fmax(0.8f, std::fmin(scale, 3.0f));
    if (std::fabs(scale - g_ui_scale) > 0.02f) apply_style(scale);
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
}

void ui_end_frame() {
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

bool menu_is_open() { return g_open; }

void menu_set_open(bool open) {
    g_open = open;
    g_capture = -1;
}

bool menu_quit_requested() { return g_quit; }

bool menu_capture_event(const SDL_Event &e) {
    if (g_capture < 0) return false;
    Config &c = g_cfg;
    if (g_capture_key) {
        if (e.type == SDL_EVENT_KEY_DOWN) {
            if (e.key.scancode != SDL_SCANCODE_ESCAPE) {
                for (int a = 0; a < kActCount; a++)   // a key does one thing
                    if (c.key[a] == (int)e.key.scancode) c.key[a] = 0;
                c.key[g_capture] = e.key.scancode;
            }
            g_capture = -1;
            return true;
        }
        return e.type == SDL_EVENT_KEY_UP || e.type == SDL_EVENT_TEXT_INPUT;
    }
    int bound = kPadNone - 1;
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) bound = e.gbutton.button;
    if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e.gaxis.value > 20000) {
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) bound = kPadLeftTrigger;
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) bound = kPadRightTrigger;
    }
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) {
        g_capture = -1;
        return true;
    }
    if (bound >= kPadNone) {
        for (int a = 0; a < kActCount; a++)
            if (c.pad[a] == bound) c.pad[a] = kPadNone;
        c.pad[g_capture] = bound;
        g_capture = -1;
        return true;
    }
    return e.type == SDL_EVENT_GAMEPAD_BUTTON_UP || e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION;
}

void menu_draw(Machine &m) {
    ImGuiIO &io = ImGui::GetIO();
    ImVec2 size(std::fmin(io.DisplaySize.x * 0.94f, 980 * g_ui_scale), std::fmin(io.DisplaySize.y * 0.92f, 700 * g_ui_scale));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::Begin(tr("Zelda: Spirit Tracks  -  Menú (F1 / Esc para volver)###menu"), nullptr,
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);   // widgets left, labels right
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem(tr("Gráficos###tab0"), nullptr, tab_flags(0))) {
            ImGui::BeginChild("g");
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            page_graphics(m);
            ImGui::PopItemWidth();
            end_page_child();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Pantallas###tab1"), nullptr, tab_flags(1))) {
            ImGui::BeginChild("p");
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            page_screens(m);
            ImGui::PopItemWidth();
            end_page_child();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Controles###tab2"), nullptr, tab_flags(2))) {
            ImGui::BeginChild("c");
            page_controls();
            end_page_child();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Cómo jugar###tab3"), nullptr, tab_flags(3))) {
            ImGui::BeginChild("h");
            page_howto();
            end_page_child();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Juego###tab4"), nullptr, tab_flags(4))) {
            page_game();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Trucos###tab5"), nullptr, tab_flags(5))) {
            ImGui::BeginChild("t");
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            page_cheats();
            ImGui::PopItemWidth();
            end_page_child();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Red local###tab6"), nullptr, tab_flags(6))) {
            ImGui::BeginChild("r");
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            page_lan();
            ImGui::PopItemWidth();
            end_page_child();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Sonido###tab7"), nullptr, tab_flags(7))) {
            page_sound(m);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Sistema###tab8"), nullptr, tab_flags(8))) {
            ImGui::BeginChild("s");
            page_system(m);
            end_page_child();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::PopItemWidth();
    ImGui::End();
    g_force_tab = -1;
    g_scroll_to_end = false;
}

void osd_message(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_osd, sizeof g_osd, fmt, ap);
    va_end(ap);
    g_osd_until = SDL_GetTicksNS() + 2500000000ull;
}

bool ui_overlays_active() { return g_osd_until > SDL_GetTicksNS(); }

void ui_draw_overlays(float fps, bool show_fps, const float *cursor, float frame_gen, const UiMarker *marker) {
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float fs = ImGui::GetFontSize();
    ImVec2 pos(fs * 0.6f, fs * 0.5f);
    auto text = [&](const char *s) {
        ImVec2 sz = ImGui::CalcTextSize(s);
        dl->AddRectFilled(ImVec2(pos.x - fs * 0.3f, pos.y - fs * 0.15f), ImVec2(pos.x + sz.x + fs * 0.3f, pos.y + sz.y + fs * 0.15f),
                          IM_COL32(0, 0, 0, 150), fs * 0.3f);
        dl->AddText(pos, IM_COL32(235, 245, 235, 255), s);
        pos.y += sz.y + fs * 0.5f;
    };
    if (show_fps) {
        char buf[96];
        if (frame_gen > 1.05f) snprintf(buf, sizeof buf, tr("%.0f FPS  (%.0f en pantalla con DLSS FG)"), fps, fps * frame_gen);
        else snprintf(buf, sizeof buf, "%.0f FPS", fps);
        text(buf);
    }
    if (ui_overlays_active()) text(g_osd);
    if (cursor) {
        const ScreenRect &r = video_screens()[1];
        if (r.visible) {
            ImVec2 p(r.x + cursor[0] / 256.0f * r.w, r.y + cursor[1] / 192.0f * r.h);
            float s = std::fmax(6.0f, r.h / 40.0f);
            dl->AddCircle(p, s, IM_COL32(0, 0, 0, 200), 0, 4.0f);
            dl->AddCircle(p, s, IM_COL32(255, 255, 255, 230), 0, 2.0f);
            dl->AddLine(ImVec2(p.x - s * 1.6f, p.y), ImVec2(p.x - s * 0.6f, p.y), IM_COL32(255, 255, 255, 230), 2.0f);
            dl->AddLine(ImVec2(p.x + s * 0.6f, p.y), ImVec2(p.x + s * 1.6f, p.y), IM_COL32(255, 255, 255, 230), 2.0f);
            dl->AddLine(ImVec2(p.x, p.y - s * 1.6f), ImVec2(p.x, p.y - s * 0.6f), IM_COL32(255, 255, 255, 230), 2.0f);
            dl->AddLine(ImVec2(p.x, p.y + s * 0.6f), ImVec2(p.x, p.y + s * 1.6f), IM_COL32(255, 255, 255, 230), 2.0f);
        }
    }
    const ScreenRect &r = video_screens()[1];
    if (marker && marker->kind && r.visible) {
        auto at = [&](float x, float y) { return ImVec2(r.x + x / 256.0f * r.w, r.y + y / 192.0f * r.h); };
        float s = std::fmax(5.0f, r.h / 48.0f);
        ImVec2 p = at(marker->x, marker->y);
        if (marker->kind == 1) {
            // the way from Link: a dot every 7 DS pixels, then a ring with a dot at the aim
            float carry = 0;
            for (int i = 1; i < marker->path_n; i++) {
                float x0 = marker->path[2 * i - 2], y0 = marker->path[2 * i - 1];
                float x1 = marker->path[2 * i], y1 = marker->path[2 * i + 1];
                float len = std::hypot(x1 - x0, y1 - y0);
                for (float d = carry; d < len; d += 7.0f) {
                    ImVec2 q = at(x0 + (x1 - x0) * d / len, y0 + (y1 - y0) * d / len);
                    dl->AddCircleFilled(q, s * 0.42f, IM_COL32(0, 0, 0, 130));
                    dl->AddCircleFilled(q, s * 0.28f, IM_COL32(255, 235, 120, 230));
                }
                carry = std::fmod(carry - len, 7.0f);
                if (carry < 0) carry += 7.0f;
            }
            dl->AddCircle(p, s * 1.3f, IM_COL32(0, 0, 0, 200), 0, 4.0f);
            dl->AddCircle(p, s * 1.3f, IM_COL32(255, 235, 120, 240), 0, 2.0f);
            dl->AddCircleFilled(p, s * 0.3f, IM_COL32(255, 235, 120, 240));
        } else {
            // the answer chosen: an arrow at its left end, pointing at it
            float k = 0.75f + 0.25f * std::sin((float)(SDL_GetTicks() % 100000) * 0.008f);
            ImVec2 a(p.x - s * 0.2f, p.y), b(p.x - s * 2.2f * k, p.y - s * 1.1f), c(p.x - s * 2.2f * k, p.y + s * 1.1f);
            dl->AddTriangleFilled(a, b, c, IM_COL32(255, 255, 255, 240));
            dl->AddTriangle(a, b, c, IM_COL32(0, 0, 0, 220), 2.0f);
        }
    }
}

void ui_draw_progress(const char *title, int current, int count) {
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::fmin(io.DisplaySize.x * 0.8f, 520 * g_ui_scale), 0));
    ImGui::Begin("##progress", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoInputs);
    ImGui::TextUnformatted(title);
    char buf[32];
    snprintf(buf, sizeof buf, "%d / %d", current, count);
    ImGui::ProgressBar(count > 0 ? (float)current / count : 0.0f, ImVec2(-FLT_MIN, 0), buf);
    ImGui::TextDisabled("%s", tr("Solo tarda la primera vez: después se usa la caché de shaders."));
    ImGui::End();
}

}  // namespace rt
