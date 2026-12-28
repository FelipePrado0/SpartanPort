// The overlay's System section, the report it copies and the hardware header of last_run.log
// (gpu/shim/spartanport_system_info.h); the frame time windows behind the lows (spartanport_frame_stats.h).
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "spartanport_frame_stats.h"
#include "spartanport_system_info.h"

namespace I = SpartanSystemInfo;
namespace F = SpartanFrameStats;

static void Pack(uint32_t (&regs)[12], const char* text) {
    char bytes[48] = {};
    std::memcpy(bytes, text, std::strlen(text));
    std::memcpy(regs, bytes, sizeof(bytes));
}

static const char* Shout(const char* text) {
    static std::string out;
    out = std::string("<") + text + ">";
    return out.c_str();
}

int main() {
    // CPUID 0x80000002..4: the brand string, padded with spaces or zeros.
    uint32_t regs[12];
    Pack(regs, "AMD Ryzen 5 5600X 6-Core Processor             ");
    assert(I::CpuBrand(regs) == "AMD Ryzen 5 5600X 6-Core Processor");
    Pack(regs, "       Intel(R) Core(TM) i7-8700K CPU @ 3.70GHz");
    assert(I::CpuBrand(regs) == "Intel(R) Core(TM) i7-8700K CPU @ 3.70GHz");
    Pack(regs, "");
    assert(I::CpuBrand(regs).empty());

    // RtlGetVersion: Windows 11 still says 10.0, the build tells them apart.
    assert(I::WindowsName(10, 0, 22631) == "Windows 11 (build 22631)");
    assert(I::WindowsName(10, 0, 19045) == "Windows 10 (build 19045)");
    assert(I::WindowsName(6, 1, 7601) == "Windows 6.1 (build 7601)");
    assert(I::WindowsName(0, 0, 0).empty());

    // Game row: the eboot's APP_VER, else the dump's from the launcher (the port's SFO has none).
    assert(I::GameLabel("CUSA01623", "01.02", "01.00") == "CUSA01623 v01.02");
    assert(I::GameLabel("CUSA01623", "", "01.02") == "CUSA01623 v01.02");
    assert(I::GameLabel("CUSA01623", "", "") == "CUSA01623");

    I::Info info;
    info.port = "3.3.0 (264eaebf8)";
    info.cpu = "AMD Ryzen 5 5600X 6-Core Processor";
    info.cores = 6;
    info.threads = 12;
    info.ram_gb = 31.9;
    info.os = "Windows 11 (build 22631)";
    info.gpu = "AMD Radeon RX 6700 XT";
    info.driver = "AMD proprietary driver 24.10.1";
    info.vulkan = "1.3.292";
    info.vram_gb = 12.0;
    info.display = "LG ULTRAGEAR 3440x1440 @ 144 Hz";
    info.output = "3440x1440";
    info.render = "2646x1108";
    info.upscaler = "FSR 3.1";
    info.renderer = "Emulated";
    info.renderer_note = "it needs the two-stage GPU pipeline";
    info.hdr = 0;
    info.game = "CUSA01623 v01.02";
    const auto rows = I::Rows(info);
    assert(rows.size() == 15);
    assert(rows[0].first == std::string("Version") && rows[0].second == "3.3.0 (264eaebf8)");
    assert(rows[1].first == std::string("CPU") && rows[1].second == "AMD Ryzen 5 5600X 6-Core Processor");
    assert(rows[2].first == std::string("Cores") && rows[2].second == "6 cores, 12 threads");
    assert(rows[6].first == std::string("VRAM") && rows[6].second == "12.0 GB");
    assert(rows[7].first == std::string("RAM") && rows[7].second == "31.9 GB");
    assert(rows[13].first == std::string("HDR") && rows[13].second == "Off");
    const std::string header = I::Header(info);
    assert(header.find("System: port 3.3.0 (264eaebf8)\n") == 0);
    assert(header.find("System: CPU AMD Ryzen 5 5600X 6-Core Processor (6 cores, 12 threads), RAM 31.9 GB\n") !=
           std::string::npos);
    assert(header.find("System: GPU AMD Radeon RX 6700 XT, driver AMD proprietary driver 24.10.1, Vulkan 1.3.292, "
                       "VRAM 12.0 GB\n") != std::string::npos);
    assert(header.find("System: render 2646x1108, output 3440x1440, upscaler FSR 3.1, renderer Emulated (it needs the two-stage "
                       "GPU pipeline), HDR off\n") != std::string::npos);
    assert(header.back() == '\n');
    assert(header.find("System: started") == std::string::npos); // no start time read: no line
    info.started = "2026-12-13 09:40:12 -0300";
    assert(I::Header(info).find("System: port 3.3.0 (264eaebf8), started 2026-12-13 09:40:12 -0300\n") == 0);
    info.started.clear();

    // A value that cannot be read is \"unavailable\" (translated in the menu), never a crash or a blank.
    I::Info empty;
    for (const auto& [label, value] : I::Rows(empty)) {
        assert(value == "unavailable");
    }
    for (const auto& [label, value] : I::Rows(empty, Shout)) {
        assert(value == "<unavailable>");
    }
    assert(I::Rows(info, Shout)[2].second == "6 <cores>, 12 <threads>");
    assert(I::Rows(info, Shout)[12].second == "<Emulated> (<it needs the two-stage GPU pipeline>)");
    assert(I::Rows(info, Shout)[13].second == "<Off>");
    info.upscaler = "off"; // the log's English word; the menu says it in the player's language
    assert(I::Rows(info, Shout)[11].second == "<Off>");
    assert(I::Header(info).find("upscaler off,") != std::string::npos);
    info.upscaler = "FSR 3.1";
    assert(I::Header(empty).find("System: CPU unavailable, RAM unavailable\n") != std::string::npos);
    empty.hdr = 1;
    assert(I::Rows(empty)[13].second == "On");

    // The Windows user name never leaves the PC: any case, either slash, only a whole folder name.
    assert(I::RedactUser("C:\\Users\\Felip\\AppData\\x.ini and c:/users/felip/a", "felip") ==
           "C:\\Users\\<user>\\AppData\\x.ini and c:/users/<user>/a");
    assert(I::RedactUser("C:\\Users\\felipe\\x C:\\Users\\felip", "felip") == "C:\\Users\\felipe\\x C:\\Users\\<user>");
    assert(I::RedactUser("/home/felip/.local", "felip") == "/home/<user>/.local");
    assert(I::RedactUser("felip plays", "felip") == "felip plays");
    assert(I::RedactUser("C:\\Users\\felip", "") == "C:\\Users\\felip");
    // The name to hide is the profile folder's (it can differ from USERNAME after a rename).
    assert(I::ProfileUser("C:\\Users\\Felipe Prado", "felip") == "Felipe Prado");
    assert(I::ProfileUser("C:/Users/felip/", "x") == "felip");
    assert(I::ProfileUser("", "felip") == "felip");

    // The active spartanport.ini on one line; comments and blank lines left out.
    assert(I::IniLine("# c\r\nfov=90\r\n\r\n; x\nhdr=0\n  vsync = 1 \n") == "fov=90 hdr=0 vsync=1");
    assert(I::IniLine("").empty());

    // The report: header, settings, then the log's last lines with the user name gone.
    const std::string log = "one\ntwo C:\\Users\\felip\\x\nthree\n";
    const std::string report = I::Report(info, "fov=90", log, 2, "felip");
    assert(report.find("SpartanPort report\n") == 0);
    assert(report.find(header) != std::string::npos);
    assert(report.find("Settings: fov=90\n") != std::string::npos);
    assert(report.find("one") == std::string::npos);
    assert(report.find("two C:\\Users\\<user>\\x\nthree\n") != std::string::npos);
    assert(I::LastLines("a\nb\nc", 2) == "b\nc\n");
    assert(I::LastLines("a\nb\n", 5) == "a\nb\n");
    assert(I::LastLines("", 5).empty());

    // Frame time windows: 0.1 ms buckets; the X% low is the fastest of the slowest X% of frames
    // (at least one).
    F::Window w;
    assert(!w.Add(4.0f, 1000.0f));
    for (int i = 0; i < 989; ++i) w.Add(4.0f, 1000.0f);
    for (int i = 0; i < 9; ++i) w.Add(10.0f, 1000.0f);
    const bool due = w.Add(60.0f, 1000.0f);
    assert(due); // 990 x 4 + 9 x 10 + 60 = 4110 ms >= 1000 ms
    const F::Summary s = w.Take();
    assert(s.frames == 1000);
    assert(s.seconds > 4.10f && s.seconds < 4.12f);
    assert(s.avg_fps > 243.0f && s.avg_fps < 244.0f);
    assert(s.low1_fps > 99.0f && s.low1_fps < 101.0f);    // the 991st of 1000 is 10 ms
    assert(s.low01_fps > 16.6f && s.low01_fps < 16.8f);   // the slowest one is 60 ms
    assert(s.worst_ms == 60.0f && s.hitches == 1);
    assert(w.Take().frames == 0); // taken once, then empty
    char line[256];
    F::Line(s, "last 4 s", line, sizeof(line));
    assert(std::strcmp(line, "Perf: last 4 s: 243 FPS avg (4.11 ms), 1% low 100 FPS, 0.1% low 17 FPS, worst 60.0 ms, "
                             "1 hitch over 50 ms\n") == 0);
    // Frames past the last bucket count in it, and times out of range are ignored.
    F::Window big;
    big.Add(500.0f, 0.0f);
    big.Add(-1.0f, 0.0f);
    big.Add(2000.0f, 0.0f);
    const F::Summary b = big.Take();
    assert(b.frames == 1 && b.worst_ms == 500.0f && b.low1_fps > 1.99f && b.low1_fps < 2.01f);
    assert(F::Window{}.Take().avg_fps == 0.0f);

    std::puts("PASS: system info");
}
