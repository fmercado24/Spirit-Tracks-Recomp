// The port's own texts (the F1 menu, the first screen, messages) in the player's language.
// The code writes them in Spanish: tr() gives each one in the menu's language, from the
// table in i18n_text.inc (Spanish, English, Portuguese; tools/i18n.py checks it has them all).
#pragma once

#include <string>

// Marks a Spanish text kept somewhere else (a table) and given to tr() later.
#define N_(text) text

namespace rt {

enum UiLanguage : int { kUiAuto = 0, kUiSpanish = 1, kUiEnglish = 2, kUiPortuguese = 3 };
constexpr int kUiLanguageCount = 4;

// kUi*: kUiAuto is the computer's (Spanish or Portuguese if it prefers them, else English)
void ui_language_set(int lang);
int ui_language();                       // the one in use, never kUiAuto
int ui_system_language();                // what kUiAuto gives
const char *ui_language_name(int lang);  // in that language: "Español", "English", "Português"

// A text in the menu's language. "Label##id" and "Label###id" keep their ImGui id as is.
const char *tr(const char *es);
// tr() of a printf format, filled in.
std::string trf(const char *es, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

}  // namespace rt
