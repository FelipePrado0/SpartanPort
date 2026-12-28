// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: what this PC is, read once at start (spartanport_system_info.cpp): the overlay's
// System section, the "Copy report" text and the "System:" header of last_run.log. Nothing here
// runs per frame. A value that could not be read is empty (shown as "unavailable").

#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Vulkan {
class Instance;
}

namespace SpartanSystemInfo {

struct Info {
    std::string port, cpu, os, gpu, driver, vulkan, display, output, render, upscaler, renderer, game;
    std::string renderer_note; ///< why it is not the native one, English
    std::string started; ///< local start time, "2026-12-13 09:40:12 -0300"
    unsigned cores = 0, threads = 0;
    double ram_gb = -1.0, vram_gb = -1.0;
    int hdr = -1; ///< -1 unknown, 0 off, 1 on
};

using Translate = const char* (*)(const char*);
inline const char* Same(const char* text) {
    return text;
}

/// The Game row: serial and the eboot's APP_VER, else the dump's the launcher passes (the port's own
/// param.sfo has none).
inline std::string GameLabel(std::string_view serial, std::string_view app_ver, std::string_view launcher_ver) {
    const std::string_view version = app_ver.empty() ? launcher_ver : app_ver;
    return std::string(serial) + (version.empty() ? "" : " v" + std::string(version));
}

/// The CPUID brand string (leaves 0x80000002 to 0x80000004, EAX EBX ECX EDX each), trimmed.
inline std::string CpuBrand(const uint32_t (&regs)[12]) {
    std::string text(reinterpret_cast<const char*>(regs), sizeof(regs));
    text.resize(text.find('\0') == std::string::npos ? text.size() : text.find('\0'));
    const size_t first = text.find_first_not_of(' ');
    if (first == std::string::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(' ') - first + 1);
}

/// RtlGetVersion's numbers as a name: Windows 11 still reports 10.0, from build 22000 on.
inline std::string WindowsName(unsigned major, unsigned minor, unsigned build) {
    if (!major) {
        return {};
    }
    char text[64];
    if (major == 10 && minor == 0) {
        std::snprintf(text, sizeof(text), "Windows %u (build %u)", build >= 22000 ? 11u : 10u, build);
    } else {
        std::snprintf(text, sizeof(text), "Windows %u.%u (build %u)", major, minor, build);
    }
    return text;
}

inline std::string Gb(double gb) {
    if (gb < 0.0) {
        return {};
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f GB", gb);
    return text;
}

/// "6 cores, 12 threads", with the words through `tr`; empty when neither is known.
inline std::string CoresText(const Info& info, Translate tr) {
    std::string out;
    if (info.cores) {
        out = std::to_string(info.cores) + " " + tr("cores");
    }
    if (info.threads) {
        out += (out.empty() ? "" : ", ") + std::to_string(info.threads) + " " + tr("threads");
    }
    return out;
}

/// The overlay's rows: English label (the menu translates it) and value, "unavailable" when unread.
inline std::vector<std::pair<const char*, std::string>> Rows(const Info& info, Translate tr = Same) {
    std::string renderer = info.renderer.empty() ? "" : tr(info.renderer.c_str());
    if (!info.renderer_note.empty()) {
        renderer += std::string(" (") + tr(info.renderer_note.c_str()) + ")";
    }
    std::vector<std::pair<const char*, std::string>> rows = {
        {"Version", info.port},
        {"CPU", info.cpu},
        {"Cores", CoresText(info, tr)},
        {"Windows", info.os},
        {"GPU", info.gpu},
        {"Driver", info.driver},
        {"VRAM", Gb(info.vram_gb)},
        {"RAM", Gb(info.ram_gb)},
        {"Display", info.display},
        {"Output resolution", info.output},
        {"Render resolution", info.render},
        {"Upscaler", info.upscaler == "off" ? std::string(tr("Off")) : info.upscaler},
        {"Renderer", renderer},
        {"HDR", info.hdr < 0 ? std::string() : tr(info.hdr ? "On" : "Off")},
        {"Game", info.game},
    };
    for (auto& row : rows) {
        if (row.second.empty()) {
            row.second = tr("unavailable");
        }
    }
    return rows;
}

/// The "System:" lines of last_run.log, in English.
inline std::string Header(const Info& info) {
    const auto v = [](const std::string& text) { return text.empty() ? std::string("unavailable") : text; };
    const std::string cores = CoresText(info, Same);
    std::string out;
    out += "System: port " + v(info.port) + (info.started.empty() ? "" : ", started " + info.started) + "\n";
    out += "System: CPU " + v(info.cpu) + (cores.empty() ? "" : " (" + cores + ")") + ", RAM " + v(Gb(info.ram_gb)) +
           "\n";
    out += "System: OS " + v(info.os) + "\n";
    out += "System: GPU " + v(info.gpu) + ", driver " + v(info.driver) + ", Vulkan " + v(info.vulkan) + ", VRAM " +
           v(Gb(info.vram_gb)) + "\n";
    out += "System: display " + v(info.display) + "\n";
    out += "System: render " + v(info.render) + ", output " + v(info.output) + ", upscaler " + v(info.upscaler) +
           ", renderer " + v(info.renderer) + (info.renderer_note.empty() ? "" : " (" + info.renderer_note + ")") +
           ", HDR " +
           (info.hdr < 0 ? std::string("unavailable") : info.hdr ? "on" : "off") + "\n";
    out += "System: game " + v(info.game) + "\n";
    return out;
}

/// `text` with the folder named `user` under Users\ or home/ (any case, either slash) as <user>.
inline std::string RedactUser(std::string text, std::string_view user) {
    if (user.empty()) {
        return text;
    }
    const auto lower = [](std::string_view s) {
        std::string out(s);
        for (char& c : out) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
        return out;
    };
    const std::string name = lower(user);
    for (const char* parent : {"users", "home"}) {
        const std::string low = lower(text);
        std::string out;
        size_t from = 0;
        for (size_t at = low.find(parent); at != std::string::npos; at = low.find(parent, at + 1)) {
            const size_t start = at + std::char_traits<char>::length(parent) + 1;
            const bool parent_folder = (at == 0 || low[at - 1] == '\\' || low[at - 1] == '/') && start <= low.size() &&
                                       (low[start - 1] == '\\' || low[start - 1] == '/');
            const size_t end = start + name.size();
            if (!parent_folder || low.compare(start, name.size(), name) != 0 ||
                (end < low.size() && low[end] != '\\' && low[end] != '/')) {
                continue;
            }
            out += text.substr(from, start - from) + "<user>";
            from = end;
        }
        text = out + text.substr(from);
    }
    return text;
}

/// The name RedactUser hides: the last part of `userprofile` (USERPROFILE), which can differ from
/// `username` (USERNAME) after an account rename; `username` when there is no profile.
inline std::string ProfileUser(std::string_view userprofile, std::string_view username) {
    while (!userprofile.empty() && (userprofile.back() == '\\' || userprofile.back() == '/')) {
        userprofile.remove_suffix(1);
    }
    const size_t slash = userprofile.find_last_of("\\/");
    const std::string_view leaf = slash == std::string_view::npos ? userprofile : userprofile.substr(slash + 1);
    return std::string(leaf.empty() ? username : leaf);
}

/// The settings file on one line: "key=value" pairs, trimmed; comments and blank lines left out.
inline std::string IniLine(std::string_view text) {
    std::string out;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        std::string pair;
        for (const char c : line) {
            if (c != ' ' && c != '\t' && c != '\r') pair += c;
        }
        if (pair.empty() || pair[0] == '#' || pair[0] == ';') {
            continue;
        }
        out += (out.empty() ? "" : " ") + pair;
    }
    return out;
}

/// The last `count` lines of `text`, each ending in a newline.
inline std::string LastLines(std::string_view text, size_t count) {
    if (!text.empty() && text.back() == '\n') {
        text.remove_suffix(1);
    }
    if (text.empty() || !count) {
        return {};
    }
    size_t start = text.size(), seen = 0;
    while (start > 0 && !(text[start - 1] == '\n' && ++seen == count)) {
        --start;
    }
    return std::string(text.substr(start)) + "\n";
}

/// The text "Copy report" puts on the clipboard, without the Windows user name.
inline std::string Report(const Info& info, std::string_view settings, std::string_view log, size_t log_lines,
                          std::string_view user) {
    std::string out = "SpartanPort report\n" + Header(info) + "Settings: " + std::string(settings) + "\n";
    if (!log.empty()) {
        out += "--- last_run.log, last lines ---\n" + LastLines(log, log_lines);
    }
    return RedactUser(std::move(out), user);
}

/// Reads this PC once (CPU, Windows, RAM, GPU, display) and prints the System header with the
/// settings and SPARTAN_* variables; later calls return what the first read. `hdr`: the swapchain
/// is HDR10; `upscaler`: the chosen one's name, empty for none.
const Info& Collect(const Vulkan::Instance& instance, bool hdr, const std::string& upscaler);
/// What Collect read; empty before it.
const Info& Get();
/// spartanport.ini as it is now, on one line (IniLine).
std::string SettingsLine();
/// The Windows user name (ProfileUser of USERPROFILE and USERNAME), for RedactUser.
std::string UserName();

} // namespace SpartanSystemInfo
