// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: what the bars call an enemy. The game's own words come from its language file (the texts of
// R_LANG_xx.WAD: the arena's list of enemies and the gods' names); a family the port knows stands in for
// what is not there. An object nobody knows has no name.
#pragma once
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../../src/health_hook.h"

namespace SpartanHealth {

struct GameNames {
    std::vector<std::pair<std::string, std::string>> kinds; ///< the object's name without "go", in small letters
    std::array<std::string, SPARTAN_BOSSES> bosses;
};

/// The texts of a language WAD; empty when it is not one or is cut short.
inline std::string ReadMessages(const char* path) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file{std::fopen(path, "rb"), std::fclose};
    unsigned char head[0x40];
    while (file && std::fread(head, 1, sizeof(head), file.get()) == sizeof(head)) {
        uint16_t tag;
        uint32_t size;
        std::memcpy(&tag, head, 2);
        std::memcpy(&size, head + 4, 4);
        head[sizeof(head) - 1] = 0;
        const std::string_view name = reinterpret_cast<const char*>(head + 8);
        if (tag == 0 && name == "EntityCount") size = 0;
        if (size > 64u << 20) return {};
        if (name == "MSGS_TXT") {
            std::string text(size, '\0');
            return std::fread(text.data(), 1, size, file.get()) == size ? text : std::string{};
        }
        if (std::fseek(file.get(), long((size + 15) & ~15u), SEEK_CUR)) return {};
    }
    return {};
}

inline std::string SmallLetters(std::string_view text) {
    std::string out{text};
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return out;
}

/// The names in the texts: "*number*" on a line of its own, then the text's lines.
inline GameNames ParseNames(std::string_view text) {
    // The arena's enemies: the kind of object, what it is called, how many fit. The gods have a number each.
    constexpr int First = 9400, Last = 9499;
    constexpr std::pair<int, int> Gods[] = {
        {824, SPARTAN_BOSS_HERA}, {825, SPARTAN_BOSS_HERCULES}, {827, SPARTAN_BOSS_POSEIDON}, {831, SPARTAN_BOSS_HEPHAESTUS},
        {832, SPARTAN_BOSS_HADES}, {833, SPARTAN_BOSS_HELIOS}, {834, SPARTAN_BOSS_HERMES}, {838, SPARTAN_BOSS_CRONOS},
        {839, SPARTAN_BOSS_ZEUS}};
    constexpr size_t Longest = 60;
    GameNames names;
    int number = -1, line = 0;
    std::string kind;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view its = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (its.ends_with('\r')) its.remove_suffix(1);
        if (its.size() > 2 && its.size() < 12 && its.front() == '*' && its[1] >= '0' && its[1] <= '9') {
            number = line = 0;
            for (const char c : its.substr(1)) {
                if (c < '0' || c > '9') break;
                number = number * 10 + (c - '0');
            }
            continue;
        }
        ++line;
        if (its.empty() || its.size() > Longest) continue;
        if (number >= First && number <= Last && line <= 2) {
            if (line == 1) kind = SmallLetters(its);
            else if (!kind.empty()) names.kinds.emplace_back(std::exchange(kind, {}), its);
        }
        for (const auto& [god, boss] : Gods)
            if (god == number && line == 1) names.bosses[size_t(boss)] = its;
    }
    return names;
}

/// The port's own name of a boss and of a creature's family, in English (a key of the menu's tables); null: none.
inline const char* BossName(int boss) {
    static constexpr const char* names[SPARTAN_BOSSES] = {"Poseidon", "Hades",  "Helios", "Hermes",   "Hercules",
                                                          "Hera",     "Cronos", "Zeus",   "Skorpius", "Hephaestus"};
    return boss >= 0 && boss < SPARTAN_BOSSES ? names[boss] : nullptr;
}
inline std::string_view CreatureKind(std::string_view object) {
    return object.starts_with("go") ? object.substr(2) : std::string_view{};
}
inline const char* FamilyName(std::string_view object) {
    static constexpr std::pair<std::string_view, const char*> families[] = {
        {"archer", "Archer"}, {"grunt", "Soldier"}, {"soldier", "Soldier"}, {"axe", "Soldier"}, {"sword", "Soldier"},
        {"spear", "Soldier"}, {"shield", "Soldier"}, {"bomber", "Fiend"}, {"brute", "Talos"}, {"centaur", "Centaur"},
        {"cerberus", "Cerberus"}, {"chimera", "Chimera"}, {"civilianf", "Citizen"}, {"civilianm", "Citizen"},
        {"cyclops", "Cyclops"}, {"harpy", "Harpy"}, {"medusa", "Gorgon"}, {"skorpiusmini", "Scorpion"},
        {"minotaur", "Minotaur"}, {"rabiddog", "Hound"}, {"satyr", "Satyr"}, {"siren", "Siren"},
        {"underman", "Lost Soul"}, {"soulriver", "Lost Soul"}, {"wraith", "Wraith"}};
    std::string_view kind = CreatureKind(object);
    while (!kind.empty() && kind.back() >= '0' && kind.back() <= '9') kind.remove_suffix(1);
    for (int whole = 1; whole >= 0; --whole) {
        for (const auto& [name, family] : families)
            if (kind == name) return family;
        if (!whole || !kind.starts_with("soul")) return nullptr;
        kind.remove_prefix(4); // the river's souls of the others
    }
    return nullptr;
}

/// The game's words for an object; null: it has none.
inline const char* GameName(const GameNames& names, std::string_view object, int boss) {
    if (boss >= 0 && boss < SPARTAN_BOSSES && !names.bosses[size_t(boss)].empty()) return names.bosses[size_t(boss)].c_str();
    const std::string_view kind = CreatureKind(object);
    for (const auto& [its, name] : names.kinds)
        if (!kind.empty() && its == kind) return name.c_str();
    return nullptr;
}
} // namespace SpartanHealth
