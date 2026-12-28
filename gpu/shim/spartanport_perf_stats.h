// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: numbers for the performance overlay (spartanport_overlay.cpp). A thread started once samples
// CPU, RAM, GPU use (Windows counters) and VRAM (VK_EXT_memory_budget) twice a second;
// a value that cannot be measured stays negative and shows as "n/a".

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace Vulkan {
class Instance;
}

namespace SpartanPerfStats {

/// Overlay items (SpartanSettings::Values::overlay_items).
enum Item : unsigned {
    Fps = 1u << 0,
    FrameTime = 1u << 1,
    Upscaler = 1u << 2,
    Gpu = 1u << 3,
    Cpu = 1u << 4,
    Ram = 1u << 5,
    Vram = 1u << 6,
    Lows = 1u << 7,    ///< 1% and 0.1% lows of the last 2 s (spartanport_frame_stats.h)
    Renderer = 1u << 8, ///< native or emulated, by what draws (spartanport_renderer_state.h)
    AllItems = (1u << 9) - 1,
};
inline constexpr unsigned DefaultItems = Fps | FrameTime | Upscaler | Renderer;

struct Sample {
    float fps = 0.0f, frame_ms = 0.0f;
    /// Frame generation on: the game's own frames per second (`fps` counts the shown ones).
    float game_fps = 0.0f;
    /// 0 before the first 2 s window.
    float low1_fps = 0.0f, low01_fps = 0.0f;
    std::string cpu_name;
    std::string upscaler;
    const char* renderer = nullptr; ///< null before the first scene
    std::string gpu_name;
    float gpu_percent = -1.0f, cpu_percent = -1.0f;
    double ram_used_gb = -1.0, ram_total_gb = -1.0, vram_used_gb = -1.0, vram_total_gb = -1.0;
};

/// Process CPU time over wall time on every core, 0 to 100; -1 without a wall interval.
inline float CpuPercent(uint64_t process_delta, uint64_t wall_delta, unsigned cores) {
    if (!wall_delta || !cores) {
        return -1.0f;
    }
    return std::clamp(float(double(process_delta) * 100.0 / (double(wall_delta) * cores)), 0.0f, 100.0f);
}

/// The model in a CPU's brand name, as short as the graphics card's: "AMD Ryzen 5 5600X 6-Core
/// Processor" is "Ryzen 5 5600X", "Intel(R) Core(TM) i7-9700K CPU @ 3.60GHz" is "Core i7-9700K".
inline std::string ShortCpuName(std::string name) {
    for (const char* mark : {"(R)", "(TM)", "(r)", "(tm)", "AMD ", "Intel ", "Genuine "}) {
        for (size_t at; (at = name.find(mark)) != std::string::npos;) {
            name.erase(at, std::strlen(mark));
        }
    }
    for (const char* tail : {" CPU", " @", " Processor", " with ", " w/"}) {
        name = name.substr(0, name.find(tail));
    }
    if (const size_t cores = name.find("-Core"); cores != std::string::npos) {
        name = name.substr(0, name.rfind(' ', cores));
    }
    const size_t first = name.find_first_not_of(' ');
    return first == std::string::npos ? "" : name.substr(first, name.find_last_not_of(' ') - first + 1);
}

/// The overlay text for the items in `mask`: one line each, or one line when `row`.
inline std::string Format(const Sample& s, unsigned mask, bool row) {
    std::string out;
    char part[160];
    const auto add = [&] {
        if (!out.empty()) {
            out += row ? "   " : "\n";
        }
        out += part;
    };
    const auto pair = [](char* to, size_t size, const char* label, double used, double total) {
        if (used < 0.0) {
            std::snprintf(to, size, "%s n/a", label);
        } else if (total < 0.0) {
            std::snprintf(to, size, "%s %.1f GB", label, used);
        } else {
            std::snprintf(to, size, "%s %.1f / %.1f GB", label, used, total);
        }
    };
    if (mask & Fps) {
        if (s.game_fps > 0.0f) {
            std::snprintf(part, sizeof(part), "FG %.0f FPS (%.0fFPS Game)", s.fps, s.game_fps);
        } else {
            std::snprintf(part, sizeof(part), "%.0f FPS", s.fps);
        }
        add();
    }
    if ((mask & Renderer) && s.renderer) {
        std::snprintf(part, sizeof(part), "Renderer: %s", s.renderer);
        add();
    }
    if (mask & FrameTime) {
        std::snprintf(part, sizeof(part), "%.1f ms", s.frame_ms);
        add();
    }
    if (mask & Lows) {
        if (s.low1_fps <= 0.0f) {
            std::snprintf(part, sizeof(part), "Low n/a");
        } else {
            std::snprintf(part, sizeof(part), "Low 1%% %.0f / 0.1%% %.0f FPS", s.low1_fps, s.low01_fps);
        }
        add();
    }
    if (mask & Upscaler) {
        std::snprintf(part, sizeof(part), "%s", s.upscaler.empty() ? "No upscaler" : s.upscaler.c_str());
        add();
    }
    if (mask & Gpu) {
        const char* name = s.gpu_name.empty() ? "GPU" : s.gpu_name.c_str();
        if (s.gpu_percent < 0.0f) {
            std::snprintf(part, sizeof(part), "%s n/a", name);
        } else {
            std::snprintf(part, sizeof(part), "%s %.0f%%", name, s.gpu_percent);
        }
        add();
    }
    if (mask & Cpu) {
        const char* name = s.cpu_name.empty() ? "CPU" : s.cpu_name.c_str();
        if (s.cpu_percent < 0.0f) {
            std::snprintf(part, sizeof(part), "%s n/a", name);
        } else {
            std::snprintf(part, sizeof(part), "%s %.0f%%", name, s.cpu_percent);
        }
        add();
    }
    if (mask & Ram) {
        pair(part, sizeof(part), "RAM", s.ram_used_gb, s.ram_total_gb);
        add();
    }
    if (mask & Vram) {
        pair(part, sizeof(part), "VRAM", s.vram_used_gb, s.vram_total_gb);
        add();
    }
    return out;
}

/// Starts the sampling thread the first time; later calls do nothing.
void Start(const Vulkan::Instance& instance);
/// The latest CPU, RAM, GPU and VRAM values (the caller fills FPS, frametime and upscaler).
Sample Latest();

/// The overlay's numbers change together, once per interval, with the average frame of that interval.
class Interval {
public:
    void Add(float ms) {
        if (sum > 4000.0f) { // nobody asked for a while (overlay and menu hidden): only the last frames count
            sum = 0.0f;
            frames = 0;
        }
        sum += ms;
        ++frames;
    }
    /// The average frame in milliseconds when the interval is over (the first time, at once), else 0.
    float Take(float seconds) {
        if (!frames || (taken && sum < seconds * 1000.0f)) {
            return 0.0f;
        }
        const float average = sum / float(frames);
        taken = true;
        sum = 0.0f;
        frames = 0;
        return average;
    }

private:
    float sum = 0.0f;
    unsigned frames = 0;
    bool taken = false;
};

} // namespace SpartanPerfStats
