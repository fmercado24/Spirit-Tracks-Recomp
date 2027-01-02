// Language packs: the game's text in another language, from plain text files in the
// data folder's idiomas/<pack>/ (the format is in tools/langpack.py). When the game
// starts, the ROM is rebuilt in memory with the pack's message files in place of those of
// one of the game's own languages (its base), and the letters the fonts lack are added
// to them where they can be made from others (ã õ Ã Õ). The ROM file is never changed.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rt {

struct LangPack {
    std::string id;         // its folder's name, as in the ini's language_pack
    std::string name;       // as the player reads it: "Português (Brasil)"
    std::string language;   // the computer language it is for ("pt"), lower case; may be empty
    int base = 0;           // the game's language it replaces (config.h Language)
    std::string dir;        // its folder, ending in a separator
};

const std::vector<LangPack> &langpacks();   // the ones installed (read once)
const LangPack *langpack_find(const std::string &id);
// The pack the computer's language picks: one for a language the game hasn't, when that
// comes before any the game has in the computer's list. nullptr if none.
const LangPack *langpack_auto();
// The pack the game starts (or started) with, from the settings; nullptr if none.
const LangPack *langpack_active();
bool langpack_usable(const LangPack &p);   // the version being played has its base

// Rebuilds rom (len bytes) with the pack's files. On false, why says what went wrong and
// the ROM is the same; notes gets what was left out (a file or message that could not
// be used), for the log.
bool langpack_apply(const LangPack &p, std::unique_ptr<uint8_t[]> &rom, uint32_t &len, std::string &why,
                    std::vector<std::string> &notes);
void langpack_failed();   // the pack could not be applied: the game starts without it
std::string &langpack_notice();   // what to tell the player about the pack when the game shows up

}  // namespace rt
