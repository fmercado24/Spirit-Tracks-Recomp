// tr(): the port's texts in the menu's language (i18n.h).
#include "i18n.h"

#include <SDL3/SDL.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace rt {
namespace {

struct Entry {
    const char *es, *en, *pt;
};

const Entry kEntries[] = {
#define T(es, en, pt) {es, en, pt},
#include "i18n_text.inc"
#undef T
};

int g_setting = kUiAuto;
int g_lang = kUiSpanish;
std::mutex g_mutex;   // tr() is also called from the network thread (netsync's messages)

const std::unordered_map<std::string_view, const Entry *> &table() {
    static const std::unordered_map<std::string_view, const Entry *> map = [] {
        std::unordered_map<std::string_view, const Entry *> m;
        m.reserve(sizeof kEntries / sizeof kEntries[0]);
        for (const Entry &e : kEntries) m.emplace(e.es, &e);
        return m;
    }();
    return map;
}

const char *pick(const Entry &e, int lang) {
    const char *t = lang == kUiEnglish ? e.en : lang == kUiPortuguese ? e.pt : e.es;
    return t && *t ? t : e.es;
}

}  // namespace

int ui_system_language() {
    static const int lang = [] {
        int count = 0, found = kUiEnglish;
        if (SDL_Locale **locales = SDL_GetPreferredLocales(&count)) {
            for (int i = 0; i < count; i++) {
                const char *l = locales[i]->language;
                if (!l) continue;
                if (SDL_strcasecmp(l, "es") == 0) found = kUiSpanish;
                else if (SDL_strcasecmp(l, "pt") == 0) found = kUiPortuguese;
                else if (SDL_strcasecmp(l, "en") != 0) continue;
                break;
            }
            SDL_free(locales);
        }
        return found;
    }();
    return lang;
}

void ui_language_set(int lang) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_setting = lang >= kUiAuto && lang < kUiLanguageCount ? lang : kUiAuto;
    g_lang = g_setting == kUiAuto ? ui_system_language() : g_setting;
}

int ui_language() { return g_lang; }

const char *ui_language_name(int lang) {
    switch (lang) {
    case kUiSpanish: return "Español";
    case kUiEnglish: return "English";
    case kUiPortuguese: return "Português";
    default: return "";
    }
}

const char *tr(const char *es) {
    if (!es || !*es) return es;
    int lang = g_lang;
    const char *id = strstr(es, "##");
    if (!id) {
        if (lang == kUiSpanish) return es;
        auto it = table().find(std::string_view(es));
        return it == table().end() ? es : pick(*it->second, lang);
    }
    // a label with an ImGui id: the translation and the same id, kept for the next call
    std::lock_guard<std::mutex> lock(g_mutex);
    static std::unordered_map<std::string, std::string> cache[kUiLanguageCount];
    auto &c = cache[lang];
    auto found = c.find(es);
    if (found != c.end()) return found->second.c_str();
    std::string_view label(es, (size_t)(id - es));
    auto it = table().find(label);
    std::string out = (it == table().end() || lang == kUiSpanish ? std::string(label) : std::string(pick(*it->second, lang))) + id;
    return c.emplace(es, std::move(out)).first->second.c_str();
}

std::string trf(const char *es, ...) {
    const char *fmt = tr(es);
    va_list ap, ap2;
    va_start(ap, es);
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    std::string out(n > 0 ? (size_t)n : 0, '\0');
    if (n > 0) vsnprintf(out.data(), out.size() + 1, fmt, ap2);
    va_end(ap2);
    return out;
}

}  // namespace rt
