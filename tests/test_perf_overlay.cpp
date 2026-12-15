// Performance overlay text and settings (spartanport_perf_stats.h, spartanport_settings.cpp).
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include "spartanport_perf_stats.h"
#include "spartanport_settings.h"

namespace P = SpartanPerfStats;

static std::string Read(const char* path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

int main() {
    assert(P::CpuPercent(50, 100, 1) == 50.0f);
    assert(P::CpuPercent(400, 100, 8) == 50.0f);
    assert(P::CpuPercent(5000, 100, 4) == 100.0f);
    assert(P::CpuPercent(10, 0, 4) < 0.0f && P::CpuPercent(10, 100, 0) < 0.0f);

    P::Sample s;
    s.fps = 238.4f;
    s.frame_ms = 4.19f;
    s.upscaler = "FSR 3.1";
    s.gpu_name = "RTX 4070";
    s.gpu_percent = 87.2f;
    s.cpu_percent = 34.0f;
    s.ram_used_gb = 6.12;
    s.ram_total_gb = 31.9;
    s.vram_used_gb = 5.4;
    s.vram_total_gb = 12.0;
    assert(P::Format(s, P::DefaultItems, true) == "238 FPS   4.2 ms   FSR 3.1");
    assert(P::Format(s, P::AllItems, false) ==
           "238 FPS\n4.2 ms\nLow n/a\nFSR 3.1\nRTX 4070 87%\nCPU 34%\nCPU name n/a\nRAM 6.1 / 31.9 GB\n"
           "VRAM 5.4 / 12.0 GB");
    assert(P::Format(s, P::Cpu | P::Vram, true) == "CPU 34%   VRAM 5.4 / 12.0 GB");
    assert(P::Format(s, 0, true).empty());

    // 3.3.0: the lows of the last 2 s next to the frame rate, the CPU name next to its use.
    s.low1_fps = 180.4f;
    s.low01_fps = 120.0f;
    s.cpu_name = "AMD Ryzen 5 5600X 6-Core Processor";
    assert(P::Format(s, P::Lows, true) == "Low 1% 180 / 0.1% 120 FPS");
    assert(P::Format(s, P::CpuName, true) == "AMD Ryzen 5 5600X 6-Core Processor");
    assert(P::Format(s, P::Fps | P::Lows | P::CpuName | P::Cpu, true) ==
           "238 FPS   Low 1% 180 / 0.1% 120 FPS   CPU 34%   AMD Ryzen 5 5600X 6-Core Processor");
    assert(P::AllItems == (1u << 9) - 1);

    P::Sample fg;
    fg.fps = 120.0f;
    fg.game_fps = 60.0f;
    assert(P::Format(fg, P::Fps, true) == "FG 120 FPS (60FPS Game)");
    assert(P::Format(fg, P::Fps, false) == "FG 120 FPS (60FPS Game)");
    fg.game_fps = 0.0f;
    assert(P::Format(fg, P::Fps, true) == "120 FPS");

    P::Sample unknown;
    unknown.upscaler = "";
    assert(P::Format(unknown, P::Upscaler | P::Gpu | P::Cpu | P::Ram | P::Vram, false) ==
           "Native\nGPU n/a\nCPU n/a\nRAM n/a\nVRAM n/a");
    unknown.ram_used_gb = 2.0;
    assert(P::Format(unknown, P::Ram, true) == "RAM 2.0 GB");
    assert(P::Format(unknown, P::Lows | P::CpuName, false) == "Low n/a\nCPU name n/a");

    const char* path = "perf-overlay-test.ini";
    {
        std::ofstream out(path);
        out << "show_fps=1\noverlay_fps=0\noverlay_frametime=1\noverlay_upscaler=0\noverlay_gpu=1\n"
               "overlay_cpu=1\noverlay_ram=0\noverlay_vram=1\noverlay_scale=400\noverlay_corner=2\n"
               "overlay_opacity=-5\noverlay_layout=1\nmenu_tab=3\noverlay_lows=1\n";
    }
    _putenv_s("SPARTAN_CONFIG", path);
    auto& v = SpartanSettings::Get();
    assert(v.overlay_items == P::DefaultItems && v.overlay_scale == 100 && v.overlay_corner == 1);
    SpartanSettings::Load();
    assert(v.overlay_items == (P::FrameTime | P::Gpu | P::Cpu | P::Vram | P::Lows));
    assert(v.overlay_scale == 300 && v.overlay_corner == 2 && v.overlay_opacity == 0);
    assert(v.overlay_layout == 1 && v.menu_tab == 3);
    v.overlay_items = P::Fps | P::Ram | P::CpuName;
    v.overlay_scale = 150;
    v.overlay_opacity = 70;
    v.menu_tab = 1;
    SpartanSettings::Save();
    const std::string saved = Read(path);
    for (const char* line : {"overlay_fps=1\n", "overlay_frametime=0\n", "overlay_ram=1\n", "overlay_vram=0\n",
                             "overlay_scale=150\n", "overlay_corner=2\n", "overlay_opacity=70\n",
                             "overlay_layout=1\n", "menu_tab=1\n", "overlay_lows=0\n", "overlay_cpu_name=1\n"}) {
        assert(saved.find(line) != std::string::npos);
    }
    {
        std::ofstream out(path);
        out << "overlay_corner=9\nmenu_tab=-1\noverlay_scale=10\n";
    }
    SpartanSettings::Load();
    assert(v.overlay_corner == 1 && v.menu_tab == 0 && v.overlay_scale == 50);
    std::remove(path);
    std::puts("PASS: performance overlay");
}
