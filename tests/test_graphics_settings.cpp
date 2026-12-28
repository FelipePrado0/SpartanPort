// spartanport.ini graphics keys (spartanport_settings.cpp, spartanport_graphics.h).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <fcntl.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#include "spartanport_arena.h"
#include "spartanport_graphics.h"
#include "spartanport_settings.h"
#include "../gpu/spartanportgpu.h"
#include "../src/atomic_file.h"
#include "../src/graphics_hook.h"

// src/probe.c's side of Options > Graphics (src/graphics_hook.h).
extern "C" uintptr_t spartanport_graphics_flag(unsigned id);
extern "C" void spartanport_graphics_status(unsigned id);
extern "C" void spartanportgpu_fov_title(int title);

namespace G = SpartanGraphics;

static int SetEnvironment(const char* name, const char* value) {
#if defined(_WIN32)
    return _putenv_s(name, value);
#else
    return value[0] ? setenv(name, value, 1) : unsetenv(name);
#endif
}

static std::string Read(const char* path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// SyncEngineFps's log lines (stdout) while fn runs.
template <typename Fn>
static std::string CaptureLog(Fn fn) {
    std::fflush(stdout);
    const char* file = "graphics-settings-test.log";
    const int saved = dup(1);
    FILE* log = std::fopen(file, "w");
    assert(saved >= 0 && log);
    dup2(fileno(log), 1);
    fn();
    std::fflush(stdout);
    dup2(saved, 1);
    close(saved);
    std::fclose(log);
    const std::string text = Read(file);
    std::remove(file);
    return text;
}

// F2 (docs/specs/2026-10-29-high-fps-f2-qte.md): the QTE cap of the engine rate.
static void TestEngineFpsCap(const char* path) {
    auto& v = SpartanSettings::Get();
    float live = 240;
    int32_t live_int = 240;
    v.engine_fps_global = &live;
    v.engine_fps_int_global = &live_int;
    v.applied_engine_fps = 240;
    v.engine_fps = 144;
    v.auto_safe_fps = true;
    SpartanSettings::SyncEngineFps();
    assert(live == 144 && live_int == 144);

    // engine_fps_cap_limits_rate: 60 in effect, written in one sync, with one log line.
    std::string log = CaptureLog([] {
        spartanportgpu_engine_fps_cap_qte(1u << 0 | 1u << 2, 2);  // update and repeat counting
        spartanportgpu_engine_fps_cap(60);
        assert(SpartanSettings::EngineFpsNow() == 60);
        SpartanSettings::SyncEngineFps();
        SpartanSettings::SyncEngineFps();
    });
    assert(live == 59.94f && live_int == 60);
    assert(log == "Engine FPS: 60 during a QTE (was 144), kinds: update,repeat, prompt type 2\n");

    // engine_fps_cap_not_saved: the file keeps the player's rate and never the cap.
    SpartanSettings::Save();
    std::string saved = Read(path);
    assert(saved.find("engine_fps=144\n") != std::string::npos);
    assert(saved.find("auto_safe_fps=1\n") != std::string::npos);
    assert(saved.find("engine_fps_cap") == std::string::npos);
    assert(v.engine_fps == 144);

    // step_during_cap_keeps_choice: R3 + R1 steps from 144 (saved), the cap stays until the QTE ends.
    assert(SpartanSettings::StepEngineFps(1) == 145 && SpartanSettings::StepEngineFps(-1) == 144);
    v.engine_fps = 180;
    assert(SpartanSettings::StepEngineFps(1) == 185 && SpartanSettings::StepEngineFps(-1) == 180);
    // F9 + Up / Down: the field of view by 5%, live, stopping at both ends and saved.
    v.fov_scale = 195;
    assert(SpartanSettings::StepFov(1) == 200 && SpartanSettings::StepFov(1) == 200);
    assert(SpartanSettings::StepFov(-1) == 195 && v.fov_scale == 195);
    v.fov_scale = 100;
    assert(SpartanSettings::StepFov(-1) == 100 && v.fov_scale == 100);
    assert(v.engine_fps == 180 && SpartanSettings::EngineFpsNow() == 60);
    assert(Read(path).find("engine_fps=180\n") != std::string::npos);
    log = CaptureLog([] { SpartanSettings::SyncEngineFps(); });
    assert(live == 59.94f && log.empty());
    // A cap held 20 s (runtime_pad.c): one line with the kinds still counting.
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap_held(1u << 1 | 1u << 4);
        SpartanSettings::SyncEngineFps();
        SpartanSettings::SyncEngineFps();
    });
    assert(live == 59.94f && log == "Engine FPS: QTE cap held 20 s, kinds: timed,circle\n");
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap(0);
        SpartanSettings::SyncEngineFps();
        SpartanSettings::SyncEngineFps();
    });
    assert(live == 180 && live_int == 180 && SpartanSettings::EngineFpsNow() == 180);
    assert(log == "Engine FPS: back to 180 after the QTE\n");
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap_held(1u << 2);  // late, the cap is gone: nothing
        SpartanSettings::SyncEngineFps();
    });
    assert(log.empty());

    // A menu change during the cap is kept the same way.
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap_qte(1u << 3, -1);
        spartanportgpu_engine_fps_cap(60);
        SpartanSettings::SyncEngineFps();
    });
    assert(log == "Engine FPS: 60 during a QTE (was 180), kinds: charged\n");
    v.engine_fps = 240;
    log = CaptureLog([] {
        SpartanSettings::SyncEngineFps();
        spartanportgpu_engine_fps_cap(0);
        SpartanSettings::SyncEngineFps();
    });
    assert(live == 240 && log == "Engine FPS: back to 240 after the QTE\n");

    // qte_fps_cap_disabled: auto_safe_fps=0 behaves as before (no cap, no line).
    v.auto_safe_fps = false;
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap(60);
        SpartanSettings::SyncEngineFps();
    });
    assert(SpartanSettings::EngineFpsNow() == 240 && live == 240 && log.empty());
    // Turned on again in the menu while the prompt is up: the cap applies at once.
    v.auto_safe_fps = true;
    log = CaptureLog([] { SpartanSettings::SyncEngineFps(); });
    assert(live == 59.94f && log == "Engine FPS: 60 during a QTE (was 240), kinds: charged\n");
    // Turned off while capped: back to the player's rate.
    v.auto_safe_fps = false;
    log = CaptureLog([] { SpartanSettings::SyncEngineFps(); });
    assert(live == 240 && log == "Engine FPS: back to 240 after the QTE\n");
    spartanportgpu_engine_fps_cap(0);
    v.auto_safe_fps = true;

    // A player rate of 60: the cap changes nothing and logs nothing.
    v.engine_fps = 60;
    log = CaptureLog([] {
        SpartanSettings::SyncEngineFps();
        spartanportgpu_engine_fps_cap(60);
        SpartanSettings::SyncEngineFps();
        spartanportgpu_engine_fps_cap(0);
        SpartanSettings::SyncEngineFps();
    });
    assert(live == 59.94f && log == "Engine FPS: 60\n");

    // No frame rate patch (applied 60) or no globals: nothing.
    v.engine_fps = 240;
    v.applied_engine_fps = 60;
    live = 59.94f;
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap(60);
        SpartanSettings::SyncEngineFps();
        spartanportgpu_engine_fps_cap(0);
        SpartanSettings::SyncEngineFps();
    });
    assert(live == 59.94f && log.empty());
    v.applied_engine_fps = 240;
    v.engine_fps_global = nullptr;
    v.engine_fps_int_global = nullptr;
    log = CaptureLog([] {
        spartanportgpu_engine_fps_cap(60);
        SpartanSettings::SyncEngineFps();
        spartanportgpu_engine_fps_cap(0);
        SpartanSettings::SyncEngineFps();
    });
    assert(log.empty());

    // auto_safe_fps in the ini: on by default, 0 read and written back; SPARTAN_AUTO_SAFE_FPS overrides.
    {
        std::ofstream out(path);
        out << "engine_fps=240\n";
    }
    SpartanSettings::Load();
    assert(v.auto_safe_fps);
    // The slider's rates load back as saved; out of range or text is the default.
    for (const auto& [text, rate] : {std::pair{"75", 75}, {"30", 30}, {"241", 120}, {"ninety", 120}}) {
        {
            std::ofstream out(path);
            out << "engine_fps=" << text << "\n";
        }
        SpartanSettings::Load();
        assert(v.engine_fps == rate);
    }
    {
        std::ofstream out(path);
        out << "engine_fps=240\nauto_safe_fps=0\nengine_fps_cap=60\n";
    }
    SpartanSettings::Load();
    assert(!v.auto_safe_fps && v.engine_fps_cap == 0);
    SpartanSettings::Save();
    assert(Read(path).find("auto_safe_fps=0\n") != std::string::npos);
    SetEnvironment("SPARTAN_AUTO_SAFE_FPS", "1");
    SpartanSettings::Load();
    assert(v.auto_safe_fps);
    SetEnvironment("SPARTAN_AUTO_SAFE_FPS", "");
}

// The ini is replaced whole: a save that fails, or a crash during one, keeps the old settings.
static void TestSaveKeepsTheOldFile(const char* path) {
    namespace fs = std::filesystem;
    const std::string temp = std::string(path) + ".tmp", link = std::string(path) + ".link";
    const std::string old = "fov_scale=130\nkept=1\n";
    auto& v = SpartanSettings::Get();
    const auto reset = [&] { std::ofstream(path) << old; };

    // The old content is never emptied: a second name of the old file still has all of it.
    reset();
    fs::create_hard_link(path, link);
    v.fov_scale = 150;
    SpartanSettings::Save();
    assert(Read(path).find("fov_scale=150\n") != std::string::npos);
    assert(Read(link.c_str()) == old);
    fs::remove(link);
    assert(!fs::exists(temp));

    // The temporary file cannot be made: the old one stays, with one line in the log.
    reset();
    fs::create_directory(temp);
    const std::string log = CaptureLog([] { SpartanSettings::Save(); });
    assert(Read(path) == old);
    assert(log == std::string("Settings: cannot write ") + path + "\n");
    fs::remove(temp);

    // A crash between the write and the replace: the leftover is not read, and the next save replaces it.
    std::ofstream(temp) << "fov_scale=1";
    SpartanSettings::Load();
    assert(v.fov_scale == 130);
    SpartanSettings::Save();
    assert(Read(path).find("fov_scale=130\n") != std::string::npos && !fs::exists(temp));

    // The writes fail (a full disk; here a descriptor that refuses them).
    reset();
    static AtomicFile out;
    assert(!atomic_file_open(&out, path, "w"));
#if defined(_WIN32)
    const int refuses = open("NUL", O_RDONLY);
#else
    const int refuses = open("/dev/null", O_RDONLY);
#endif
    assert(refuses >= 0 && dup2(refuses, fileno(out.file)) >= 0);
    close(refuses);
    std::fputs("new", out.file);
    assert(atomic_file_commit(&out) == -1);
    assert(Read(path) == old && !fs::exists(temp));

#if defined(_WIN32)
    const auto hold = [&](DWORD share) {
        return CreateFileA(path, GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    };
    // A reader that does not share the file's removal for as long as the save tries: the old file stays.
    HANDLE reader = hold(FILE_SHARE_READ | FILE_SHARE_WRITE);
    SpartanSettings::Save();
    assert(Read(path) == old && !fs::exists(temp));
    // One that lets go meanwhile (an antivirus, the launcher reading it): the save goes through.
    std::thread release([&] { Sleep(30); CloseHandle(reader); });
    SpartanSettings::Save();
    release.join();
    assert(Read(path).find("fov_scale=130\n") != std::string::npos);
#else
    // A linked ini stays a link and keeps its permissions; a read-only one is left alone, as before.
    fs::create_symlink(path, link);
    fs::permissions(path, fs::perms(0640));
    SetEnvironment("SPARTAN_CONFIG", link.c_str());
    v.fov_scale = 140;
    SpartanSettings::Save();
    assert(fs::is_symlink(link) && Read(path).find("fov_scale=140\n") != std::string::npos);
    assert(fs::status(path).permissions() == fs::perms(0640));
    SetEnvironment("SPARTAN_CONFIG", path);
    fs::remove(link);
    reset();
    fs::permissions(path, fs::perms(0444));
    if (geteuid() != 0) {
        SpartanSettings::Save();
        assert(Read(path) == old);
    }
    fs::permissions(path, fs::perms(0644));
#endif
    v.fov_scale = SpartanGraphics::FovScaleNeutral;
}

int main() {
#if defined(_WIN32)
    _set_error_mode(_OUT_TO_STDERR);
#endif
    assert(G::ParseDisplayMode("borderless") == G::Borderless && G::ParseDisplayMode("bogus") == G::Windowed);
    // Monitor preference (window.cpp): empty means the primary display, and that default is distinct
    // from an explicit index 0. The launcher's value is untrusted text, so anything else falls back.
    assert(G::ParseMonitor("") == G::PrimaryMonitor && G::PrimaryMonitor != 0);
    assert(G::ParseMonitor("0") == 0);
    assert(G::ParseMonitor("1") == 1 && G::ParseMonitor("2") == 2 && G::ParseMonitor("42") == 42);
    assert(G::ParseMonitor("007") == 7);  // leading zeros are still an index
    assert(G::ParseMonitor(" 1") == G::PrimaryMonitor && G::ParseMonitor("1 ") == G::PrimaryMonitor);
    assert(G::ParseMonitor("abc") == G::PrimaryMonitor && G::ParseMonitor("1x") == G::PrimaryMonitor);
    assert(G::ParseMonitor("-1") == G::PrimaryMonitor && G::ParseMonitor("+1") == G::PrimaryMonitor);
    // Too large for an int falls back instead of wrapping into a bogus index: the exact INT_MAX + 1
    // boundary, and an input far past any int.
    const std::string widest = std::to_string(std::numeric_limits<int>::max());
    assert(G::ParseMonitor(widest) == std::numeric_limits<int>::max());
    assert(G::ParseMonitor(std::to_string(std::numeric_limits<int>::max() + 1LL)) == G::PrimaryMonitor);
    assert(G::ParseMonitor("99999999999999999999") == G::PrimaryMonitor);
    // HDR on for the window's display (window.cpp): SDL's flag, or an SDR white level above 1 (80 nits),
    // which SDL reports only while Windows drives the display in HDR10. A 400-nit display with the SDR
    // slider at 480 nits has a headroom under 1, so SDL's flag is off; the white level (6) still says on.
    assert(G::HdrOnForDisplay(true, 1.0f) && G::HdrOnForDisplay(true, 2.5f));
    assert(G::HdrOnForDisplay(false, 6.0f) && G::HdrOnForDisplay(false, 1.05f));
    assert(!G::HdrOnForDisplay(false, 1.0f) && !G::HdrOnForDisplay(false, 0.0f));
    assert(G::ParseFpsLimit(240) == 240 && G::ParseFpsLimit(144) == 144 && G::ParseFpsLimit(180) == 180 && G::ParseFpsLimit(100) == 100 && G::ParseFpsLimit(75) == 0);
    assert(G::ParseResolution("900p") == 3 && G::ParseResolution("1440p") == 4 && G::ParseResolution("8K") == 25);
    // #964, #1038: 2880x1800 (16:10) and 5120x2880 (5K, 16:9).
    assert(G::ParseResolution("2880x1800") == 22 && G::ParseResolution("5120x2880") == 23);
    assert(G::ResolutionSize("5120x2880") == std::make_pair(5120, 2880));
    // #719: 11520x2160 (48:9, three 4K screens).
    assert(G::ParseResolution("11520x2160") == 24 && G::ResolutionSize("11520x2160") == std::make_pair(11520, 2160));
    // #238: 900p (1600x900) sits between 720p and 1440p in the built-in list.
    assert(G::Resolutions[3] == "900p" && G::Resolutions[2] == "720p" && G::Resolutions[4] == "1440p");
    // The window's starting size (window.cpp): built-in names, a mod's size, native otherwise.
    assert(G::ResolutionSize("720p") == std::make_pair(1280, 720));
    assert(G::ResolutionSize("900p") == std::make_pair(1600, 900));
    assert(G::ResolutionSize("4K") == std::make_pair(3840, 2160));
    assert(G::ResolutionSize("3440x1440") == std::make_pair(3440, 1440));
    assert(G::ResolutionSize("native") == std::make_pair(1920, 1080));
    assert(G::ResolutionSize("8K") == std::make_pair(7680, 4320));
    assert(G::ParseResolution("invalid") == 0);
    for (const auto name : G::Resolutions) assert(G::ResolutionSize(name).first > 0);
    // Any whole rate from 30 to 240 (#831); anything else is the default 120.
    assert(G::ParseEngineFps(240) == 240 && G::ParseEngineFps(144) == 144 && G::ParseEngineFps(75) == 75);
    assert(G::ParseEngineFps(30) == 30 && G::ParseEngineFps(29) == 120 && G::ParseEngineFps(241) == 120);
    assert(G::ParseEngineFps(0) == 120 && G::ParseEngineFps(-60) == 120);
    // In-game arrows, R3 + R1 / L1 and F9 + arrows: steps of 5 with a stop at 144, a rate off the
    // grid moves to the next stop that way, both ends stop (no wrap), never above the patch.
    assert(G::StepEngineFps(60, 1, 240) == 65 && G::StepEngineFps(60, -1, 240) == 55);
    assert(G::StepEngineFps(140, 1, 240) == 144 && G::StepEngineFps(144, 1, 240) == 145);
    assert(G::StepEngineFps(145, -1, 240) == 144 && G::StepEngineFps(144, -1, 240) == 140);
    assert(G::StepEngineFps(77, 1, 240) == 80 && G::StepEngineFps(77, -1, 240) == 75);
    assert(G::StepEngineFps(240, 1, 240) == 240 && G::StepEngineFps(30, -1, 240) == 30);
    assert(G::StepEngineFps(120, 1, 120) == 120 && G::StepEngineFps(118, 1, 120) == 120);
    assert(G::StepEngineFps(200, -1, 120) == 115);  // a saved rate above this launch's patch
    // Unlimited engine rate: 2x the real rate, 240 to 1000, changed only outside rate/3.5..0.8 x rate.
    assert(G::UnlimitedEngineFps(240, 130.0) == 240);   // 130 sits inside 69..192 at 240
    assert(G::UnlimitedEngineFps(240, 238.0) == 476);   // reached the present limit: go higher
    assert(G::UnlimitedEngineFps(476, 300.0) == 476);
    assert(G::UnlimitedEngineFps(800, 100.0) == 240);   // slowed: back down
    assert(G::UnlimitedEngineFps(800, 700.0) == 1000);  // the top
    assert(G::UnlimitedEngineFps(240, 40.0) == 240);    // never below the 240 patch
    // Arena mirror: ring offsets keep the address mod 256 and wrap at the end; a lookup maps the
    // two used parts of an arena and nothing across them or outside.
    {
        namespace A = SpartanArena;
        A::ring_capacity = 0x1000;
        A::ring_position = 0;
        assert(A::Place(0x1040, 100) == 0x40);
        assert(A::Place(0x2010, 100) == 0x110);  // after the last copy, same mod 256
        assert(A::Place(0x3080, 4000) == 0x80);  // past the end: back to the start
        A::Copy c{};
        c.arenas[0] = {0x10000, 0x100, 0x300, 0x10400, 0x200, 0x800};
        uint64_t at = 0;
        assert(A::Lookup(c, 0x10010, 16, at) && at == 0x210);
        assert(A::Lookup(c, 0x10310, 16, at) && at == 0x810);
        assert(!A::Lookup(c, 0x100f8, 16, at));  // crosses the end of the front part
        assert(!A::Lookup(c, 0x10200, 16, at));  // the free middle
        assert(!A::Lookup(c, 0x20000, 16, at));  // another arena
        A::ring_capacity = 0;
        A::ring_position = 0;
    }
    assert(G::ParseFramesQueued(2) == 2 && G::ParseFramesQueued(0) == 0 && G::ParseFramesQueued(5) == 1);
    assert(G::ParseRcasStrength(100) == 100 && G::ParseRcasStrength(101) == 75 && G::ParseRcasStrength(-1) == 75);
    assert(G::RcasAttenuation(100) == 0.0f && G::RcasAttenuation(0) == 2.0f && G::RcasAttenuation(75) == 0.5f);
    // Picture controls: only the neutral triple leaves the picture alone, and the mappings hold their ends.
    assert(G::PictureNeutral(0, 100, 220, 100) && !G::PictureNeutral(1, 100, 220, 100) &&
           !G::PictureNeutral(0, 99, 220, 100) && !G::PictureNeutral(0, 100, 240, 100) &&
           !G::PictureNeutral(0, 100, 220, 99) && !G::PictureNeutral(0, 100, 220, 101));
    // Field of view scale: the player's, clamped (src/fov_hook.h has the shape's k).
    assert(G::FovScale(100) == 1.0f && G::FovScale(110) == 1.1f && G::FovScale(0) == 1.0f && G::FovScale(900) == 2.0f);
    assert(G::FovScale(50) == 1.0f && G::FovScale(200) == 2.0f);
    assert(G::PictureSaturation(100) == 1.0f && G::PictureSaturation(0) == 0.0f && G::PictureSaturation(200) == 2.0f);
    assert(G::PictureSaturation(-5) == 0.0f && G::PictureSaturation(900) == 2.0f && G::PictureSaturation(50) == 0.5f);
    assert(G::PicturePower(220) == 1.0f && G::PicturePower(180) == 180.0f / 220.0f && G::PicturePower(280) == 280.0f / 220.0f);
    assert(G::PicturePower(100) == G::PicturePower(180) && G::PicturePower(999) == G::PicturePower(280));
    assert(G::PictureContrast(100) == 1.0f && G::PictureContrast(50) == 0.5f && G::PictureContrast(150) == 1.5f);
    assert(G::PictureContrast(0) == 0.5f && G::PictureContrast(400) == 1.5f);
    assert(G::PictureBrightness(0) == 0.0f && G::PictureBrightness(-50) == -0.125f && G::PictureBrightness(50) == 0.125f);
    assert(G::PictureBrightness(-90) == -0.125f && G::PictureBrightness(90) == 0.125f);
    assert(G::ParsePictureGamma("2.4") == 240 && G::ParsePictureGamma("240") == 240 && G::ParsePictureGamma("2.2") == 220);
    assert(G::ParsePictureGamma("") == 220 && G::ParsePictureGamma("9") == 280 && G::ParsePictureGamma("1") == 180);
    assert(G::ParsePictureGamma("bogus") == 180 && G::ParsePictureGamma("-3") == 180 && G::ParsePictureGamma("2.45") == 245);
    assert(G::ParsePictureGamma("nan") == 220 && G::ParsePictureGamma("inf") == 280 && G::ParsePictureGamma("-inf") == 180);
    assert(G::ParsePictureGamma("1e100") == 280 && G::ParsePictureGamma("-1e100") == 180);
    assert(G::FsrPassRuns(true, false, 1280, 720, 2560, 1440) && !G::FsrPassRuns(false, false, 1280, 720, 2560, 1440));
    assert(G::FsrPassRuns(false, true, 1920, 1080, 1920, 1080) && !G::FsrPassRuns(true, false, 1920, 1080, 1920, 1080));
    assert(!G::FsrPassRuns(true, true, 2560, 1440, 1920, 1080));  // larger image: regular scaling
    assert(G::EffectiveFps(0, 120) == 120 && G::EffectiveFps(240, 120) == 120 && G::EffectiveFps(60, 240) == 60);
    // An unpatched engine steps 1/60 s per frame: presenting faster speeds the game up.
    assert(G::PresentLimit(120, 60, 60) == 60 && G::PresentLimit(240, 120, 120) == 120);
    assert(G::PresentLimit(240, 240, 240) == 240 && G::PresentLimit(30, 60, 240) == 30);
    assert(G::PresentLimit(0, 60, 60) == 0 && G::PresentLimit(0, 240, 240) == 0);  // 0: paced by vblank
    // A live engine rate below the vblank (it runs at the highest rate): unlimited is the engine rate.
    assert(G::PresentLimit(0, 60, 240) == 60 && G::PresentLimit(0, 100, 240) == 100);
    assert(G::PresentLimit(240, 100, 240) == 100);

    const char* path = "graphics-settings-test.ini";
    {
        std::ofstream out(path);
        out << "display_mode=borderless\nvsync=0\nfps_limit=240\nasync_shaders=0\n"
               "render_resolution=1440p\nengine_fps=240\ndeferred_readback=0\nstale_readback=1\n"
               "fsr1=1\nrcas=0\nrcas_strength=40\nframes_queued=2\n";
    }
    SetEnvironment("SPARTAN_CONFIG", path);
    SetEnvironment("SPARTAN_ASYNC_SHADERS", "");
    auto& v = SpartanSettings::Get();
    SpartanSettings::Load();
    assert(v.display_mode == G::Borderless && !v.vsync && v.fps_limit == 240 && !v.async_shaders);
    assert(v.render_resolution == 4 && v.engine_fps == 240 && !v.deferred_readback && v.stale_readback);
    // FSR 1 left the menus in 2.2.0: a saved fsr1=1 (or SPARTAN_FSR1) no longer turns it on.
    assert(!v.fsr1 && !v.rcas && v.rcas_strength == 40 && v.frames_queued == 2);
    // The DualSense trigger click starts off without the line (#1376); a saved 1 keeps it on.
    assert(!v.dualsense_triggers && v.dualsense_hitflash && v.dualsense_qte);
    {
        const char* saved = "graphics-settings-test-triggers.ini";
        std::ofstream(saved) << "dualsense_triggers=1\n";
        SetEnvironment("SPARTAN_CONFIG", saved);
        SpartanSettings::Load();
        assert(v.dualsense_triggers);
        std::ofstream(saved) << "dualsense_triggers=0\n";
        SpartanSettings::Load();
        assert(!v.dualsense_triggers);
        // Light bar brightness (#1305): 100% without the line, clamped to 0..100, kept by Save().
        assert(v.light_bar_brightness == 100);
        std::ofstream(saved) << "light_bar_brightness=150\n";
        SpartanSettings::Load();
        assert(v.light_bar_brightness == 100);
        std::ofstream(saved) << "light_bar_brightness=40\n";
        SpartanSettings::Load();
        assert(v.light_bar_brightness == 40);
        SpartanSettings::Save();
        assert(Read(saved).find("light_bar_brightness=40\n") != std::string::npos);
        std::ofstream(saved) << "light_bar_brightness=-5\n";
        SpartanSettings::Load();
        assert(v.light_bar_brightness == 0);
        v.light_bar_brightness = 100;
        std::remove(saved);
        SetEnvironment("SPARTAN_CONFIG", path);
    }
    SetEnvironment("SPARTAN_FSR1", "1");
    SpartanSettings::Load();
    assert(!v.fsr1);
    SetEnvironment("SPARTAN_FSR1", "");
    assert(!SpartanSettings::GraphicsNeedRestart());
    assert(v.applied_engine_fps == 240);  // no SPARTAN_ENGINE_FPS: the configured rate
    SetEnvironment("SPARTAN_ENGINE_FPS", "60");    // run.py: the frame rate patch did not apply
    SpartanSettings::Load();
    assert(v.engine_fps == 240 && v.applied_engine_fps == 60 && !SpartanSettings::GraphicsNeedRestart());
    SetEnvironment("SPARTAN_ENGINE_FPS", "");
    v.render_resolution = 0;
    assert(SpartanSettings::GraphicsNeedRestart());
    v.render_resolution = 4;
    v.fps_limit = 60;   // live: no restart because of them
    v.engine_fps = 120;
    assert(!SpartanSettings::GraphicsNeedRestart());
    v.engine_fps = 240;

    SpartanSettings::Save();
    const std::string saved = Read(path);
    for (const char* line : {"display_mode=borderless\n", "vsync=0\n", "fps_limit=60\n", "async_shaders=0\n",
                             "render_resolution=1440p\n", "engine_fps=240\n", "deferred_readback=0\n",
                             "stale_readback=1\n", "fsr1=0\n", "rcas=0\n", "rcas_strength=40\n",
                             "frames_queued=2\n"}) {
        assert(saved.find(line) != std::string::npos);
    }

    {
        // The launcher's SPARTAN_UPSCALER for one run (native HUD FSR outside 1920x1080) is not saved:
        // the choice in the file stays, unless the menu picks another one.
        {
            std::ofstream out(path);
            out << "upscaler=fsr3ui\n";
        }
        SetEnvironment("SPARTAN_UPSCALER", "fsr3");
        SpartanSettings::Load();
        assert(v.upscaler == SpartanSettings::UpscalerFsr3);
        SpartanSettings::Save();
        assert(Read(path).find("upscaler=fsr3ui\n") != std::string::npos);
        v.upscaler = SpartanSettings::UpscalerFsr4;
        SpartanSettings::Save();
        assert(Read(path).find("upscaler=fsr4\n") != std::string::npos);
        SetEnvironment("SPARTAN_UPSCALER", "");
    }
    {
        std::ofstream out(path);
        out << "render_resolution=8K\n";
    }
    SpartanSettings::Load();
    assert(v.render_resolution == G::ParseResolution("8K"));
    SpartanSettings::Save();
    assert(Read(path).find("render_resolution=8K\n") != std::string::npos);

    {
        // The resolutions of the enabled mods' patch files (run.py: SPARTAN_EXTRA_RESOLUTIONS) follow the built-in
        // ones and keep their names through a load and a save; repeated or built-in names are not added twice.
        SetEnvironment("SPARTAN_EXTRA_RESOLUTIONS", "3840x1080;2880x1200;;2880x1200;4K;3440x1440");
        const auto names = G::ResolutionNames();
        assert(names.size() == 31 && names[25] == "8K" && names[28] == "1080x1440" && names[29] == "3840x1080" &&
               names[30] == "2880x1200");
        {
            std::ofstream out(path);
            out << "render_resolution=2880x1200\n";
        }
        SpartanSettings::Load();
        assert(v.render_resolution == 30);
        SpartanSettings::Save();
        assert(Read(path).find("render_resolution=2880x1200\n") != std::string::npos);
        SetEnvironment("SPARTAN_EXTRA_RESOLUTIONS", "");  // the mod is off: its resolution is unknown, so native
        SpartanSettings::Load();
        assert(v.render_resolution == 0 && G::ResolutionNames().size() == G::Resolutions.size());
    }

    {
        std::ofstream out(path);
        out << "display_mode=huge\nfps_limit=7\nrender_resolution=invalid\nengine_fps=1\n"
               "rcas_strength=250\nframes_queued=9\n";
    }
    SetEnvironment("SPARTAN_ASYNC_SHADERS", "1");  // the environment still wins at start
    v.async_shaders = false;
    SpartanSettings::Load();
    assert(v.display_mode == G::Windowed && v.fps_limit == 0 && v.render_resolution == 0 && v.engine_fps == 120);
    assert(v.rcas_strength == 75 && v.frames_queued == 1);
    assert(v.async_shaders);
    {
        // Audio (src/runtime_audio.c): the master volume is 0 to 200 percent, the speaker layout is
        // named by key, anything unknown is automatic; both survive a save and the environment wins.
        namespace S = SpartanSettings;
        assert(S::ParseAudioChannels("auto") == S::AudioChannelsAuto && S::ParseAudioChannels("stereo") == S::AudioStereo);
        assert(S::ParseAudioChannels("5.1") == S::Audio51 && S::ParseAudioChannels("7.1") == S::Audio71);
        assert(S::ParseAudioChannels("2.0") == S::AudioStereo && S::ParseAudioChannels("6") == S::Audio51);
        assert(S::ParseAudioChannels("8") == S::Audio71 && S::ParseAudioChannels("") == S::AudioChannelsAuto);
        assert(S::ParseAudioChannels("bogus") == S::AudioChannelsAuto && S::ParseAudioChannels("7") == S::AudioChannelsAuto);
        for (int c = 0; c < S::AudioChannelsCount; ++c) assert(S::ParseAudioChannels(S::AudioChannelKeys[c]) == c);
        {
            std::ofstream out(path);
            out << "master_volume=150\naudio_channels=5.1\n";
        }
        SpartanSettings::Load();
        assert(v.master_volume == 150 && v.audio_channels == S::Audio51);
        SpartanSettings::Save();
        const std::string audio_ini = Read(path);
        assert(audio_ini.find("master_volume=150\n") != std::string::npos);
        assert(audio_ini.find("audio_channels=5.1\n") != std::string::npos);
        {
            std::ofstream out(path);
            out << "master_volume=900\naudio_channels=7.1\n";
        }
        SpartanSettings::Load();
        assert(v.master_volume == 200 && v.audio_channels == S::Audio71);
        {
            std::ofstream out(path);
            out << "master_volume=-5\naudio_channels=bogus\n";
        }
        SpartanSettings::Load();
        assert(v.master_volume == 0 && v.audio_channels == S::AudioChannelsAuto);
        {
            std::ofstream out(path);
            out << "master_volume=\n";
        }
        SpartanSettings::Load();
        assert(v.master_volume == 100);
        SetEnvironment("SPARTAN_AUDIO_VOLUME", "80");
        SetEnvironment("SPARTAN_AUDIO_CHANNELS", "stereo");
        SpartanSettings::Load();
        assert(v.master_volume == 80 && v.audio_channels == S::AudioStereo);
        SetEnvironment("SPARTAN_AUDIO_VOLUME", "");
        SetEnvironment("SPARTAN_AUDIO_CHANNELS", "");
    }

    {
        // The game's motion blur (spartanport_motion_blur.h): on by default, a saved 0 turns it off,
        // the environment wins, and an empty value is off like any other flag.
        {
            std::ofstream out(path);
            out << "motion_blur=0\n";
        }
        SpartanSettings::Load();
        assert(!v.motion_blur);
        SpartanSettings::Save();
        assert(Read(path).find("motion_blur=0\n") != std::string::npos);
        SetEnvironment("SPARTAN_MOTION_BLUR", "1");
        SpartanSettings::Load();
        assert(v.motion_blur);
        SetEnvironment("SPARTAN_MOTION_BLUR", "");
        {
            std::ofstream out(path);
            out << "motion_blur=1\n";
        }
        SpartanSettings::Load();
        assert(v.motion_blur);
        SpartanSettings::Save();
        assert(Read(path).find("motion_blur=1\n") != std::string::npos);
    }

    {
        // The game's depth of field (spartanport_depth_of_field.h): the same way.
        {
            std::ofstream out(path);
            out << "depth_of_field=0\n";
        }
        SpartanSettings::Load();
        assert(!v.depth_of_field);
        SpartanSettings::Save();
        assert(Read(path).find("depth_of_field=0\n") != std::string::npos);
        SetEnvironment("SPARTAN_DEPTH_OF_FIELD", "1");
        SpartanSettings::Load();
        assert(v.depth_of_field);
        SetEnvironment("SPARTAN_DEPTH_OF_FIELD", "");
        {
            std::ofstream out(path);
            out << "depth_of_field=1\n";
        }
        SpartanSettings::Load();
        assert(v.depth_of_field);
        SpartanSettings::Save();
        assert(Read(path).find("depth_of_field=1\n") != std::string::npos);
    }

    {
        // Picture controls: neutral by default, clamped, either gamma spelling, kept by Save().
        const SpartanSettings::Values fresh{};
        assert(G::PictureNeutral(fresh.picture_brightness, fresh.picture_contrast, fresh.picture_gamma,
                                 fresh.picture_saturation));
        {
            std::ofstream out(path);
            out << "picture_brightness=-20\npicture_contrast=120\npicture_gamma=2.4\npicture_saturation=130\n";
        }
        SpartanSettings::Load();
        assert(v.picture_brightness == -20 && v.picture_contrast == 120 && v.picture_gamma == 240);
        assert(v.picture_saturation == 130);
        SpartanSettings::Save();
        const std::string picture_ini = Read(path);
        assert(picture_ini.find("picture_brightness=-20\n") != std::string::npos);
        assert(picture_ini.find("picture_contrast=120\n") != std::string::npos);
        assert(picture_ini.find("picture_gamma=240\n") != std::string::npos);
        assert(picture_ini.find("picture_saturation=130\n") != std::string::npos);
        SpartanSettings::Load();  // what Save() wrote reads back the same
        assert(v.picture_brightness == -20 && v.picture_contrast == 120 && v.picture_gamma == 240);
        assert(v.picture_saturation == 130);
        {
            std::ofstream out(path);
            out << "picture_brightness=900\npicture_contrast=900\npicture_gamma=900\npicture_saturation=900\n";
        }
        SpartanSettings::Load();
        assert(v.picture_brightness == 50 && v.picture_contrast == 150 && v.picture_gamma == 280);
        assert(v.picture_saturation == 200);
        {
            std::ofstream out(path);
            out << "picture_brightness=-900\npicture_contrast=-900\npicture_gamma=0\npicture_saturation=-900\n";
        }
        SpartanSettings::Load();
        assert(v.picture_brightness == -50 && v.picture_contrast == 50 && v.picture_gamma == 180);
        assert(v.picture_saturation == 0);
        {
            std::ofstream out(path);
            out << "picture_brightness=\npicture_contrast=\npicture_gamma=\npicture_saturation=\n";
        }
        SpartanSettings::Load();
        assert(G::PictureNeutral(v.picture_brightness, v.picture_contrast, v.picture_gamma, v.picture_saturation));
        SetEnvironment("SPARTAN_PICTURE_BRIGHTNESS", "10");
        SetEnvironment("SPARTAN_PICTURE_CONTRAST", "90");
        SetEnvironment("SPARTAN_PICTURE_GAMMA", "2.6");
        SetEnvironment("SPARTAN_PICTURE_SATURATION", "40");
        SpartanSettings::Load();
        assert(v.picture_brightness == 10 && v.picture_contrast == 90 && v.picture_gamma == 260);
        assert(v.picture_saturation == 40);
        SetEnvironment("SPARTAN_PICTURE_SATURATION", "");
        // fov_scale: neutral by default, clamped, kept by Save(), settable by the environment.
        assert(v.fov_scale == 100);
        {
            std::ofstream out(path);
            out << "fov_scale=115\n";
        }
        SpartanSettings::Load();
        assert(v.fov_scale == 115);
        SpartanSettings::Save();
        assert(Read(path).find("fov_scale=115\n") != std::string::npos);
        {
            std::ofstream out(path);
            out << "fov_scale=900\n";
        }
        SpartanSettings::Load();
        assert(v.fov_scale == 200);
        // Below 100 the camera closes in on Kratos: an older ini's 50 to 95 read as 100.
        {
            std::ofstream out(path);
            out << "fov_scale=50\n";
        }
        SpartanSettings::Load();
        assert(v.fov_scale == 100);
        {
            std::ofstream out(path);
            out << "fov_scale=200\n";
        }
        SpartanSettings::Load();
        assert(v.fov_scale == 200);
        {
            std::ofstream out(path);
            out << "fov_scale=0\n";
        }
        SpartanSettings::Load();
        assert(v.fov_scale == 100);  // not a scale: neutral, as the launcher reads it
        {
            std::ofstream out(path);
            out << "fov_scale=\n";
        }
        SpartanSettings::Load();
        assert(v.fov_scale == 100);
        SetEnvironment("SPARTAN_FOV_SCALE", "120");
        SpartanSettings::Load();
        assert(v.fov_scale == 120);
        // Below 10 it is a factor, as the launcher's patch compiler reads it.
        SetEnvironment("SPARTAN_FOV_SCALE", "1.1");
        SpartanSettings::Load();
        assert(v.fov_scale == 110);
        SetEnvironment("SPARTAN_FOV_SCALE", "0.5");
        SpartanSettings::Load();
        assert(v.fov_scale == 100);
        SetEnvironment("SPARTAN_FOV_SCALE", "2");
        SpartanSettings::Load();
        assert(v.fov_scale == 200);
        SetEnvironment("SPARTAN_FOV_SCALE", "");
        // fov_scale is live (src/fov_hook.h): no restart, and Load() sets the factor the game reads.
        {
            std::ofstream out(path);
            out << "fov_scale=100\n";
        }
        SpartanSettings::Load();
        assert(!SpartanSettings::GraphicsNeedRestart());
        v.fov_scale = 120;
        SpartanSettings::SyncFov();
        assert(!SpartanSettings::GraphicsNeedRestart() && v.fov_world == 1.2f);
        // Only play gets the chosen FOV: the title screen's 3D scene keeps the game's own (100%),
        // and the next level of play gets it back.
        spartanportgpu_fov_title(1);
        assert(v.fov_world == 1.0f);
        SpartanSettings::SyncFov();
        assert(v.fov_world == 1.0f);
        spartanportgpu_fov_title(0);
        assert(v.fov_world == 1.2f);
        v.fov_scale = 100;
        assert(!SpartanSettings::GraphicsNeedRestart());
        // hud_scale (spec 3.3.0 item 3b): 100 by default, clamped to 50..150, kept by Save(); the
        // launcher places the HUD at start, so a change waits for a restart.
        assert(v.hud_scale == 100);
        {
            std::ofstream out(path);
            out << "hud_scale=130\n";
        }
        SpartanSettings::Load();
        assert(v.hud_scale == 130 && !SpartanSettings::GraphicsNeedRestart());
        SpartanSettings::Save();
        assert(Read(path).find("hud_scale=130\n") != std::string::npos);
        v.hud_scale = 150;
        assert(SpartanSettings::GraphicsNeedRestart());
        v.hud_scale = 130;
        assert(!SpartanSettings::GraphicsNeedRestart());
        for (const char* text : {"hud_scale=900\n", "hud_scale=10\n", "hud_scale=0\n", "hud_scale=\n", "hud_scale=big\n"}) {
            {
                std::ofstream out(path);
                out << text;
            }
            SpartanSettings::Load();
            const int want = std::string(text) == "hud_scale=900\n" ? 150 : std::string(text) == "hud_scale=10\n" ? 50 : 100;
            assert(v.hud_scale == want);
        }
        {
            std::ofstream out(path);
            out << "hud_scale=100\n";
        }
        SpartanSettings::Load();
        // hud_hidden (F7): false when the ini lacks it, kept by Save(), read back.
        {
            std::ofstream out(path);
            out << "show_fps=1\n";
        }
        SpartanSettings::Load();
        assert(!v.hud_hidden);
        SpartanSettings::Save();
        assert(Read(path).find("hud_hidden=0\n") != std::string::npos);
        v.hud_hidden = true;
        SpartanSettings::Save();
        assert(Read(path).find("hud_hidden=1\n") != std::string::npos);
        v.hud_hidden = false;
        SpartanSettings::Load();
        assert(v.hud_hidden);
        {
            std::ofstream out(path);
            out << "hud_hidden=0\n";
        }
        SpartanSettings::Load();
        assert(!v.hud_hidden);
        // hud_centered (launcher option, read at start by the launcher): kept by Save().
        {
            std::ofstream out(path);
            out << "hud_centered=1\n";
        }
        SpartanSettings::Load();
        assert(v.hud_centered);
        SpartanSettings::Save();
        assert(Read(path).find("hud_centered=1\n") != std::string::npos);
        {
            std::ofstream out(path);
            out << "hud_centered=0\n";
        }
        SpartanSettings::Load();
        assert(!v.hud_centered);
        SetEnvironment("SPARTAN_PICTURE_BRIGHTNESS", "");
        SetEnvironment("SPARTAN_PICTURE_CONTRAST", "");
        SetEnvironment("SPARTAN_PICTURE_GAMMA", "");
        {
            std::ofstream out(path);
            out << "picture_brightness=0\npicture_contrast=100\npicture_gamma=220\npicture_saturation=100\n";
        }
        SpartanSettings::Load();
        assert(G::PictureNeutral(v.picture_brightness, v.picture_contrast, v.picture_gamma, v.picture_saturation));
    }

    {
        // Native HDR (docs/HDR.md): off by default; its RenoDX sliders (hdr_<Key>) at RenoDX's defaults,
        // parsed as RenoDX parses them, clamped, kept by Save(); UI Brightness follows HDR brightness only
        // with "Match Windows HDR settings" and a value from Windows.
        namespace H = SpartanHdrSettings;
        const SpartanSettings::Values fresh{};
        assert(!fresh.hdr_native);
        assert(fresh.hdr_values[H::ToneMapUINits] == 200.0f && fresh.hdr_values.Parsed(H::SceneGradeStrength) == 1.0f);
        for (const H::Id id : {H::ColorGradeExposure, H::ColorGradeHighlights, H::ColorGradeShadows,
                               H::ColorGradeContrast, H::ColorGradeSaturation}) {
            assert(fresh.hdr_values.Parsed(id) == 1.0f); // neutral: the game's colours untouched
        }
        assert(fresh.hdr_values[H::VideoUpscaling] == 0.0f && fresh.hdr_values[H::VideoAutoHDR] == 0.0f);
        assert(H::FromIniKey("hdr_ToneMapUINits") == H::ToneMapUINits && H::FromIniKey("hdr_native") == H::Count &&
               H::FromIniKey("hdr_paper_white") == H::Count && H::FromIniKey("ToneMapUINits") == H::Count);
        {
            std::ofstream out(path);
            out << "hdr_native=1\nhdr_ToneMapUINits=300\nhdr_SceneGradeStrength=40\nhdr_ColorGradeSaturation=75\n"
                   "hdr_VideoUpscaling=2\nhdr_ToneMapVideoNits=99999\nhdr_ColorGradeExposure=nan\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_native && v.startup_hdr_native);
        assert(v.hdr_values[H::ToneMapUINits] == 300.0f && v.hdr_values[H::VideoUpscaling] == 2.0f);
        assert(std::fabs(v.hdr_values.Parsed(H::SceneGradeStrength) - 0.4f) < 1e-6f);
        assert(std::fabs(v.hdr_values.Parsed(H::ColorGradeSaturation) - 1.5f) < 1e-6f);
        assert(v.hdr_values[H::ToneMapVideoNits] == 1000.0f);  // clamped
        assert(v.hdr_values[H::ColorGradeExposure] == 1.0f);   // not a number: the default
        SpartanSettings::Save();
        const std::string native_ini = Read(path);
        assert(native_ini.find("hdr_native=1\n") != std::string::npos);
        assert(native_ini.find("hdr_ToneMapUINits=300\n") != std::string::npos);
        assert(native_ini.find("hdr_VideoUpscaling=2\n") != std::string::npos);
        SpartanSettings::Load();  // what Save() wrote reads back the same
        assert(v.hdr_values[H::ToneMapUINits] == 300.0f && v.hdr_values[H::SceneGradeStrength] == 40.0f);
        v.hdr_auto = false;
        v.hdr_paper_white = 250;
        assert(SpartanSettings::HdrUiNits(v) == 300.0f);
        v.hdr_auto = true;
        v.hdr_paper_white_known = false;
        assert(SpartanSettings::HdrUiNits(v) == 300.0f);  // Windows reported nothing: the slider
        v.hdr_paper_white_known = true;
        assert(SpartanSettings::HdrUiNits(v) == 250.0f);  // follows HDR brightness, as Windows' SDR content
        v.hdr_paper_white_known = false;
        {
            std::ofstream out(path);
            out << "hdr_native=0\n";
        }
        SpartanSettings::Load();
    }

    {
        // HDR output's paper white and peak: their defaults, clamped, kept by Save(), env overrides.
        const SpartanSettings::Values fresh{};
        assert(fresh.hdr_paper_white == G::HdrPaperWhiteDefault && fresh.hdr_peak == G::HdrPeakDefault);
        assert(fresh.hdr_paper_white == 200 && fresh.hdr_peak == 1000 && !fresh.hdr_active);
        assert(fresh.hdr_auto && !fresh.hdr_paper_white_known && !fresh.hdr_peak_known);
        {
            std::ofstream out(path);
            out << "hdr_paper_white=300\nhdr_peak=600\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_paper_white == 300 && v.hdr_peak == 600);
        SpartanSettings::Save();
        const std::string hdr_ini = Read(path);
        assert(hdr_ini.find("hdr_paper_white=300\n") != std::string::npos);
        assert(hdr_ini.find("hdr_peak=600\n") != std::string::npos);
        SpartanSettings::Load();  // what Save() wrote reads back the same
        assert(v.hdr_paper_white == 300 && v.hdr_peak == 600);
        {
            std::ofstream out(path);
            out << "hdr_paper_white=9000\nhdr_peak=99999\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_paper_white == 500 && v.hdr_peak == 10000);
        {
            std::ofstream out(path);
            out << "hdr_paper_white=10\nhdr_peak=-5\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_paper_white == 80 && v.hdr_peak == 400);
        {
            std::ofstream out(path);
            out << "hdr_paper_white=\nhdr_peak=\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_paper_white == 200 && v.hdr_peak == 1000);
        SetEnvironment("SPARTAN_HDR_PAPER_WHITE", "250");
        SetEnvironment("SPARTAN_HDR_PEAK", "1500");
        SpartanSettings::Load();
        assert(v.hdr_paper_white == 250 && v.hdr_peak == 1500);
        SetEnvironment("SPARTAN_HDR_PAPER_WHITE", "");
        SetEnvironment("SPARTAN_HDR_PEAK", "");
        {
            std::ofstream out(path);
            out << "hdr_paper_white=200\nhdr_peak=1000\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_paper_white == 200 && v.hdr_peak == 1000);

        // Match Windows HDR settings (hdr_auto): on by default and when empty, kept by Save(), env override.
        {
            std::ofstream out(path);
            out << "hdr_auto=0\n";
        }
        SpartanSettings::Load();
        assert(!v.hdr_auto);
        SpartanSettings::Save();
        assert(Read(path).find("hdr_auto=0\n") != std::string::npos);
        {
            std::ofstream out(path);
            out << "hdr_auto=\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_auto);
        SpartanSettings::Save();
        assert(Read(path).find("hdr_auto=1\n") != std::string::npos);
        SetEnvironment("SPARTAN_HDR_AUTO", "0");
        SpartanSettings::Load();
        assert(!v.hdr_auto);
        SetEnvironment("SPARTAN_HDR_AUTO", "");
        {
            std::ofstream out(path);
            out << "hdr_auto=1\n";
        }
        SpartanSettings::Load();
        assert(v.hdr_auto);

        // The display's values (SDL: SDR white level in units of 80 nits, headroom as a multiple of it).
        // Windows at 200 nits on a 1000-nit display: 2.5 and 5.
        const G::HdrNits typical = G::HdrFromDisplay(2.5f, 5.0f);
        assert(typical.paper_white_known && typical.peak_known && typical.paper_white == 200 && typical.peak == 1000);
        // A 400-nit display with Windows' SDR white at 480 nits: SDL's headroom (400 / 480) is raised to
        // its floor of 1, so the display's maximum is lost. Paper white is known; the peak is not and
        // keeps the default (the slider's value is used).
        const G::HdrNits bright = G::HdrFromDisplay(6.0f, 1.0f);
        assert(bright.paper_white_known && bright.paper_white == 480);
        assert(!bright.peak_known && bright.peak == G::HdrPeakDefault);
        // The Windows slider at 0 (80 nits, white level 1) on a 360-nit display: both known, the peak
        // raised to the slider's 400-nit minimum.
        const G::HdrNits dim = G::HdrFromDisplay(1.0f, 4.5f);
        assert(dim.paper_white_known && dim.peak_known && dim.paper_white == 80 && dim.peak == 400);
        // Clamped to the sliders' ranges.
        const G::HdrNits wide = G::HdrFromDisplay(10.0f, 40.0f);
        assert(wide.paper_white_known && wide.peak_known && wide.paper_white == 500 && wide.peak == 10000);
        // Nothing reported (both 1, or not numbers): neither known, with the defaults.
        for (const G::HdrNits none : {G::HdrFromDisplay(1.0f, 1.0f), G::HdrFromDisplay(0.0f, 0.5f),
                                      G::HdrFromDisplay(std::numeric_limits<float>::quiet_NaN(),
                                                        std::numeric_limits<float>::infinity())}) {
            assert(!none.paper_white_known && !none.peak_known && none.paper_white == 200 && none.peak == 1000);
        }
    }

    {
        // Anti-aliasing of the finished frame (aa_pass.cpp): off unless asked, text keys in the ini.
        assert(G::ParseAntiAliasing("off") == G::AaOff && G::ParseAntiAliasing("fxaa") == G::AaFxaa &&
               G::ParseAntiAliasing("smaa") == G::AaSmaa);
        assert(G::ParseAntiAliasing("bogus") == G::AaOff && G::ParseAntiAliasing("2") == G::AaSmaa);
        assert(G::ParseAntiAliasing("") == G::AaOff && G::ParseAntiAliasing("none") == G::AaOff);
        // Too small an image is left alone, and so is "off".
        assert(G::AaPassRuns(G::AaFxaa, 1920, 1080) && G::AaPassRuns(G::AaSmaa, 1280, 720));
        assert(!G::AaPassRuns(G::AaOff, 1920, 1080) && !G::AaPassRuns(G::AaSmaa, 8, 8));
        // Colour spaces: an sRGB view is sampled as linear light, the 10-bit and HDR buffers are not.
        assert(G::AaInputIsLinear(false, false) && !G::AaInputIsLinear(true, false) &&
               !G::AaInputIsLinear(false, true));
        {
            std::ofstream out(path);
            out << "anti_aliasing=smaa\n";
        }
        SpartanSettings::Load();
        assert(v.anti_aliasing == G::AaSmaa);
        SpartanSettings::Save();
        assert(Read(path).find("anti_aliasing=smaa\n") != std::string::npos);
        SetEnvironment("SPARTAN_ANTI_ALIASING", "fxaa");
        SpartanSettings::Load();
        assert(v.anti_aliasing == G::AaFxaa);
        SetEnvironment("SPARTAN_ANTI_ALIASING", "");
        {
            std::ofstream out(path);
            out << "anti_aliasing=garbage\n";
        }
        SpartanSettings::Load();
        assert(v.anti_aliasing == G::AaOff);
        SpartanSettings::Save();
        assert(Read(path).find("anti_aliasing=off\n") != std::string::npos);
        {
            std::ofstream out(path);
            out << "vsync=1\n";
        }
        SpartanSettings::Load();
        assert(v.anti_aliasing == G::AaOff);  // not in the file: off
    }

    {
        std::ofstream out(path);
        out << "cheat_double_jumps=1\ncheat_very_hard=1\n";
    }
    SpartanSettings::Load();
    SpartanSettings::Save();
    const std::string cheats = Read(path);
    assert(cheats.find("cheat_double_jumps=1\n") != std::string::npos);
    assert(cheats.find("cheat_very_hard=1\n") != std::string::npos);
    v.actor_watch_supported = false;
    v.enemy_health_bar = false;
    assert(spartanportgpu_enemy_health_bar(0) == 2);
    assert(spartanportgpu_enemy_health_bar(1) == 2 && !v.enemy_health_bar);
    v.actor_watch_supported = true;
    assert(spartanportgpu_enemy_health_bar(0) == 0);
    assert(spartanportgpu_enemy_health_bar(1) == 1 && v.enemy_health_bar);
    assert(Read(path).find("enemy_health_bar=1\n") != std::string::npos);
    v.enemy_health_bar = false;
    SpartanSettings::Load();
    assert(spartanportgpu_enemy_health_bar(0) == 1);
    assert(spartanportgpu_enemy_health_bar(1) == 0 && !v.enemy_health_bar);
    assert(Read(path).find("enemy_health_bar=0\n") != std::string::npos);

    {
        // Health bars and damage numbers: off by default, a bar from before the choice of place stays at the
        // top, and what the file holds comes back as it was.
        namespace S = SpartanSettings;
        const auto load = [&](const char* text) { std::ofstream(path) << text; S::Load(); };
        const S::Values fresh;
        assert(!fresh.enemy_health_bar && !fresh.boss_health_bar && !fresh.enemy_names && fresh.damage_numbers == S::NumbersOff);
        assert(fresh.enemy_bar_place == S::BarOver && fresh.enemy_bar_when == S::BarHit && fresh.enemy_bar_value == S::ValueNumber);
        assert(fresh.enemy_bar_style == S::StyleClassic && fresh.enemy_bar_colour == 0 && fresh.enemy_bar_distance == 1);
        assert(fresh.enemy_bar_scale == 100 && fresh.enemy_bar_opacity == 100);
        v.enemy_bar_place = S::BarOver;
        load("enemy_health_bar=1\n");
        assert(v.enemy_health_bar && v.enemy_bar_place == S::BarTop);
        S::Save();
        assert(Read(path).find("enemy_bar_place=top\n") != std::string::npos);
        load("enemy_bar_place=over\nenemy_health_bar=1\n"); // in any order
        assert(v.enemy_bar_place == S::BarOver);
        load("enemy_health_bar=0\n");
        assert(!v.enemy_health_bar && v.enemy_bar_place == S::BarOver);
        load("enemy_bar_when=locked\nboss_health_bar=1\ndamage_numbers=numbers+combo\nenemy_names=1\nenemy_bar_value=percent\n"
             "enemy_bar_style=notched\nenemy_bar_colour=silver\nenemy_bar_distance=no limit\nenemy_bar_scale=150\n"
             "enemy_bar_opacity=40\n");
        S::Save();
        const std::string saved = Read(path);
        for (const char* line : {"enemy_bar_when=locked\n", "boss_health_bar=1\n", "damage_numbers=numbers+combo\n",
                                 "enemy_names=1\n", "enemy_bar_value=percent\n", "enemy_bar_style=notched\n",
                                 "enemy_bar_colour=silver\n", "enemy_bar_distance=no limit\n", "enemy_bar_scale=150\n",
                                 "enemy_bar_opacity=40\n"})
            assert(saved.find(line) != std::string::npos);
        load("enemy_bar_when=x\nboss_health_bar=0\ndamage_numbers=9\nenemy_names=\nenemy_bar_value=\nenemy_bar_style=-1\n"
             "enemy_bar_colour=pink\nenemy_bar_distance=1000\nenemy_bar_scale=9999\nenemy_bar_opacity=1\n");
        assert(v.enemy_bar_when == S::BarHit && !v.boss_health_bar && v.damage_numbers == S::NumbersOff && !v.enemy_names);
        assert(v.enemy_bar_value == S::ValueNumber && v.enemy_bar_style == S::StyleClassic && v.enemy_bar_colour == 0);
        assert(v.enemy_bar_distance == 1 && v.enemy_bar_scale == 200 && v.enemy_bar_opacity == 20);
        load("enemy_bar_scale=abc\nenemy_bar_opacity=\n");
        assert(v.enemy_bar_scale == 100 && v.enemy_bar_opacity == 100);
    }
    {
        std::ofstream out(path);
        out << "menu_confirm_swap=1\n";
    }
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 1 && spartanportgpu_menu_confirm_swap() == 1);
    SpartanSettings::Save();
    assert(Read(path).find("menu_confirm_swap=1\n") != std::string::npos);

    {
        std::ofstream out(path);
        out << "menu_confirm=circle\n";
    }
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 1);

    {
        std::ofstream out(path);
        out << "menu_confirm_swap=0\n";
    }
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 0 && spartanportgpu_menu_confirm_swap() == 0);
    SpartanSettings::Save();
    assert(Read(path).find("menu_confirm_swap=0\n") != std::string::npos);

    // Conflicting keys in INI: primary menu_confirm_swap always overrides alias menu_confirm
    {
        std::ofstream out(path);
        out << "menu_confirm_swap=0\nmenu_confirm=circle\n";
    }
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 0);
    {
        std::ofstream out(path);
        out << "menu_confirm=circle\nmenu_confirm_swap=0\n";
    }
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 0);
    {
        std::ofstream out(path);
        out << "menu_confirm_swap=1\nmenu_confirm=cross\n";
    }
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 1);

    SetEnvironment("SPARTAN_MENU_CONFIRM_SWAP", "1");
    SpartanSettings::Load();
    assert(v.menu_confirm_swap == 1);
    SetEnvironment("SPARTAN_MENU_CONFIRM_SWAP", "");
    const auto text = [](unsigned id) { return reinterpret_cast<const char*>(spartanportgpu_native_setting(id)); };
    v.anisotropy = 0;
    assert(spartanportgpu_native_setting(0xf74) != 0);
    assert(std::string(text(0xf94)) == "2x" && v.anisotropy == 2);
    assert(std::string(text(0xf84)) == "Game default" && v.anisotropy == 0);
    assert(spartanportgpu_native_setting(0xfa4) != 0);
    assert(std::string(text(0xfa4)).find("PlayStation") != std::string::npos);
    spartanportgpu_native_setting(0xfb1);
    assert(std::string(text(0xfa4)).find("Xbox") != std::string::npos);
    v.vibration = 0;
    spartanportgpu_native_setting(0xfab);
    assert(v.vibration == 0);
    spartanportgpu_native_setting(0xfb2);
    assert(v.vibration == 5);
    v.mouse_aim_sensitivity = 200;
    spartanportgpu_native_setting(0xfb3);
    assert(v.mouse_aim_sensitivity == 200);
    v.mouse_prompt_distance = 16;
    spartanportgpu_native_setting(0xfae);
    assert(v.mouse_prompt_distance == 16);
    // Controls' free camera row: unavailable without the hook, else On/Off, toggled by 0xf6f.
    v.free_camera_supported = false;
    v.free_camera = false;
    assert(std::string(text(0xf6f)).find("Unavailable") != std::string::npos && !v.free_camera);
    v.free_camera_supported = true;
    assert(std::string(text(0xf6d)) == "[ArrowSpacer]Off[ArrowSpacer]");
    assert(std::string(text(0xf6f)) == "[ArrowSelectionL]On[ArrowSelectionR]" && v.free_camera);
    assert(Read(path).find("free_camera=1\n") != std::string::npos);
    assert(std::string(text(0xf6f)) == "[ArrowSelectionL]Shoulder[ArrowSelectionR]" && v.shoulder_camera && !v.free_camera);
    assert(Read(path).find("shoulder_camera=1\n") != std::string::npos);
    assert(std::string(text(0xf6f)) == "[ArrowSelectionL]Off[ArrowSelectionR]" && !v.shoulder_camera && !v.free_camera);
    text(0xf6f);
    assert(std::string(text(0xf6e)).find("On") != std::string::npos);
    v.anisotropy = 16;
    spartanportgpu_native_setting(0xfb7);
    assert(v.vibration == 100 && v.mouse_aim_sensitivity == 100 && v.mouse_prompt_distance == 48);
    assert(v.mouse_lock && v.mouse_aim_style == 0 && v.anisotropy == 16 && !v.free_camera);
    v.cheats_supported = 0;
    v.cheats[0] = false;
    assert(std::string(text(0xf10)) == "Unavailable" && !v.cheats[0]);
    v.cheats_supported = (1u << SPARTAN_CHEAT_COUNT) - 1;
    for (unsigned i = 0; i < SPARTAN_CHEAT_COUNT; ++i) {
        v.cheats[i] = false;
        assert(std::string(text(0xf00 + i)) == "Off");
        assert(std::string(text(0xf10 + i)) == "On" && v.cheats[i]);
        assert(std::string(text(0xf10 + i)) == "Off" && !v.cheats[i]);
    }
    v.qte_supported = false;
    v.auto_qte = false;
    assert(std::string(text(0xf17)) == "Unavailable" && !v.auto_qte);
    v.qte_supported = true;
    assert(std::string(text(0xf07)) == "Off");
    assert(std::string(text(0xf17)) == "On" && v.auto_qte);
    assert(Read(path).find("auto_qte=1\n") != std::string::npos);
    v.auto_qte = false;
    SpartanSettings::Load();
    assert(std::string(text(0xf07)) == "On");
    assert(std::string(text(0xf17)) == "Off" && !v.auto_qte);
    // #320, F10 + 1 to 8: cheat N switched and saved (8 is Automatic QTE); -1 when unavailable.
    v.cheats[0] = false;
    assert(SpartanSettings::ToggleCheat(1) == 1 && v.cheats[0]);
    assert(Read(path).find("cheat_health=1\n") != std::string::npos);
    assert(SpartanSettings::ToggleCheat(1) == 0 && !v.cheats[0]);
    v.cheats[6] = false;
    assert(SpartanSettings::ToggleCheat(7) == 1 && v.cheats[6]);
    v.cheats[6] = false;
    assert(SpartanSettings::ToggleCheat(8) == 1 && v.auto_qte);
    assert(SpartanSettings::ToggleCheat(8) == 0 && !v.auto_qte);
    assert(SpartanSettings::ToggleCheat(0) == -1 && SpartanSettings::ToggleCheat(9) == -1);
    v.cheats_supported = (1u << SPARTAN_CHEAT_COUNT) - 1 - 1u;
    assert(SpartanSettings::ToggleCheat(1) == -1 && !v.cheats[0]);
    v.cheats_supported = (1u << SPARTAN_CHEAT_COUNT) - 1;
    v.qte_supported = false;
    assert(SpartanSettings::ToggleCheat(8) == -1 && !v.auto_qte);
    v.qte_supported = true;
    // Free camera: off by default, kept in the ini (the launcher writes the same key).
    v.free_camera = true;
    SpartanSettings::Save();
    assert(Read(path).find("free_camera=1\n") != std::string::npos);
    v.free_camera = false;
    SpartanSettings::Load();
    assert(v.free_camera);
    v.free_camera = false;
    SpartanSettings::Save();
    v.red_orbs_supported = true;
    v.orb_pickup_supported = true;
    v.damage_supported = true;
    v.red_orb_multiplier = 1.0f;
    assert(std::string(text(0xf40)) == "1.10x");
    assert(std::string(text(0xf30)) == "1.00x");
    v.red_orb_multiplier = 2.0f;
    assert(std::string(text(0xf40)) == "2.50x");
    assert(std::string(text(0xf30)) == "2.00x");
    v.red_orb_multiplier = 10.0f;
    assert(std::string(text(0xf40)) == "11.00x");
    assert(std::string(text(0xf30)) == "10.00x");
    v.red_orb_multiplier = 1.23f;
    assert(std::string(text(0xf30)) == "1.20x");
    v.red_orb_multiplier = 0.1f;
    assert(std::string(text(0xf30)) == "0.10x" && spartanportgpu_native_setting(0xf50) == 0);
    v.red_orb_multiplier = 100.0f;
    assert(std::string(text(0xf40)) == "100.00x" && spartanportgpu_native_setting(0xf50) == 100);
    v.cheats[SPARTAN_CHEAT_ORBS] = true;
    assert(std::string(text(0xf30)) == "Disabled" && v.red_orb_multiplier == 100.0f);
    v.cheats[SPARTAN_CHEAT_ORBS] = false;
    v.damage_supported = false;
    const float damage = v.damage_dealt.load();
    assert(std::string(text(0xf44)) == "Unavailable" && v.damage_dealt == damage);
    assert(spartanportgpu_native_setting(0xf60) == 0 && v.red_orb_multiplier == 1.0f);
    assert(Read(path).find("red_orb_multiplier=1.000\n") != std::string::npos);
    assert(spartanportgpu_native_setting(0xf08) == 0 && spartanportgpu_native_setting(0xf26) == 0);
    SetEnvironment("SPARTAN_LANGUAGE", "1");
    v.frames_queued = 1;
    assert(std::string(text(0xf70)) == "1");
    assert(std::string(text(0xf90)) == "2" && v.frames_queued == 2);
    assert(std::string(text(0xf90)) == "Unlimited" && v.frames_queued == 0);
    assert(std::string(text(0xf80)) == "2" && v.frames_queued == 2);
    v.async_shaders = false;
    assert(std::string(text(0xf91)) == "On" && v.async_shaders);
    assert(std::string(text(0xf81)) == "Off" && !v.async_shaders);
    v.rcas = true;
    v.rcas_applied = false;
    v.image_width = 2560;
    v.window_width = 1920;
    v.image_height = v.window_height = 1080;
    v.rcas_strength = 75;
    assert(std::string(text(0xf93)) == "-" && v.rcas_strength == 75);
    v.image_width = v.window_width = 1920;
    v.image_height = v.window_height = 1080;
    v.rcas = false;
    assert(std::string(text(0xf92)) == "On" && v.rcas);
    assert(std::string(text(0xf73)) == "75%");  // eligibility does not lag one frame after enabling RCAS
    v.rcas_applied = true;
    assert(std::string(text(0xf83)) == "70%" && v.rcas_strength == 70);
    v.rcas_strength = 100;
    assert(std::string(text(0xf93)) == "100%" && v.rcas_strength == 100);
    v.rcas_strength = 0;
    assert(std::string(text(0xf83)) == "0%" && spartanportgpu_native_setting(0xfa3) == 0);
    v.rcas = false;
    assert(std::string(text(0xf93)) == "-" && v.rcas_strength == 0);
    assert(spartanportgpu_native_setting(0xfc8) == 0);
    // Pause menu, Graphics row 9, Field of View: 0xf79 reads, 0xf89 / 0xf99 step by 5 and stop at 100 and 200.
    v.fov_scale = 100;
    assert(std::string(text(0xf79)) == "100%" && v.fov_scale == 100);
    assert(std::string(text(0xf99)) == "105%" && v.fov_scale == 105);
    assert(std::string(text(0xf99)) == "110%" && std::string(text(0xf89)) == "105%" && v.fov_scale == 105);
    assert(Read(path).find("fov_scale=105\n") != std::string::npos);
    v.fov_scale = 198;
    assert(std::string(text(0xf99)) == "200%" && std::string(text(0xf99)) == "200%" && v.fov_scale == 200);
    v.fov_scale = 102;
    assert(std::string(text(0xf89)) == "100%" && std::string(text(0xf89)) == "100%" && v.fov_scale == 100);
    // Row 10, HUD Scale: 0xf7a reads, 0xf8a / 0xf9a step by 10 and stop at 50 and 150; Apply and Restart
    // asks for it (the launcher places the HUD at start).
    v.hud_scale = 100;
    v.startup_hud_scale = 100;
    assert(std::string(text(0xf7a)) == "100%" && v.hud_scale == 100 && !SpartanSettings::GraphicsNeedRestart());
    assert(std::string(text(0xf9a)) == "110%" && v.hud_scale == 110 && SpartanSettings::GraphicsNeedRestart());
    assert(Read(path).find("hud_scale=110\n") != std::string::npos);
    assert(std::string(text(0xf8a)) == "100%" && std::string(text(0xf8a)) == "90%" && v.hud_scale == 90);
    v.hud_scale = 145;
    assert(std::string(text(0xf9a)) == "150%" && std::string(text(0xf9a)) == "150%" && v.hud_scale == 150);
    v.hud_scale = 55;
    assert(std::string(text(0xf8a)) == "50%" && std::string(text(0xf8a)) == "50%" && v.hud_scale == 50);
    v.hud_scale = 130;
    v.fov_scale = 130;
    v.fps_limit = 144;
    v.engine_fps = 180;
    v.render_resolution = 4;
    v.vsync = false;
    v.anisotropy = 8;
    v.cheats[0] = true;
    v.damage_dealt = 2.0f;
    assert(spartanportgpu_native_setting(0xfb0) == 0);
    assert(v.frames_queued == 1 && v.async_shaders && v.rcas && v.rcas_strength == 75);
    assert(v.fps_limit == 144 && v.engine_fps == 180 && v.render_resolution == 4 && !v.vsync);
    assert(v.anisotropy == 0 && v.cheats[0] && v.damage_dealt == 2.0f);
    assert(v.fov_scale == 100 && v.hud_scale == 100);
    v.rcas_strength = 0;
    SpartanSettings::Load();
    assert(v.rcas_strength == 75 && v.async_shaders && v.frames_queued == 1 && v.rcas);
    SetEnvironment("SPARTAN_LANGUAGE", "17");
    v.async_shaders = false;
    assert(std::string(text(0xf71)) == "Desligada");
    assert(std::string(text(0xf91)) == "Ligada");
    assert(std::string(text(0xf74)) == "Padrão do jogo");
    SetEnvironment("SPARTAN_LANGUAGE", "");
    v.render_resolution = 0;
    const auto initial_aspect = std::string(text(0xfc1));
    assert(initial_aspect.find("16:9") != std::string::npos);
    spartanportgpu_native_setting(0xfe1);
    assert(std::string(text(0xfc1)).find("16:10") != std::string::npos);
    assert(v.render_resolution != 0);
    spartanportgpu_native_setting(0xfe0);
    assert(std::string(text(0xfc1)).find("16:10") != std::string::npos);
    v.monitors = {0, 2};
    v.monitor = -1;
    spartanportgpu_native_setting(0xfe4);
    assert(v.monitor == 0);
    spartanportgpu_native_setting(0xfe4);
    assert(v.monitor == 2);
    spartanportgpu_native_setting(0xfe4);
    assert(v.monitor == -1);
    v.hdr = false;
    spartanportgpu_native_setting(0xfe7);
    assert(v.hdr);
    SpartanSettings::Save();
    v.monitor = 2;
    v.hdr = false;
    SpartanSettings::Load();
    assert(v.monitor == -1 && v.hdr);
    v.hdr = !v.startup_hdr;
    assert(SpartanSettings::GraphicsNeedRestart());
    SetEnvironment("SPARTAN_RESTART_COMMAND", "");
    assert(spartanportgpu_native_setting(0xfcb) == 0);
    SetEnvironment("SPARTAN_RESTART_COMMAND", "test-only");
    assert(spartanportgpu_native_setting(0xfcb) == 1 && v.restart_unconfirmed);
    SetEnvironment("SPARTAN_RESTART_COMMAND", "");
    v.render_resolution = v.startup_render_resolution;
    v.monitor = v.startup_monitor;
    v.hdr = v.startup_hdr;
    v.restart_unconfirmed = false;
    v.fps_limit = 0;
    spartanportgpu_native_setting(0xfe2);
    assert(v.fps_limit == 30);
    spartanportgpu_native_setting(0xfd2);
    assert(v.fps_limit == 0);
    for (const char* language : {"1", "17"}) {
        SetEnvironment("SPARTAN_LANGUAGE", language);
        const char* english[] = {"Windowed", "Borderless", "Fullscreen"};
        const char* portuguese[] = {"Janela", "Sem bordas", "Tela cheia"};
        for (int mode = -1; mode <= G::DisplayModeCount; ++mode) {
            v.display_mode = mode;
            const int expected = std::clamp(mode, 0, G::DisplayModeCount - 1);
            const char* label = language[0] == '1' && language[1] == '7' ? portuguese[expected] : english[expected];
            assert(std::string(text(0xfc5)) == std::string("[ArrowSpacer]") + label + "[ArrowSpacer]");
        }
    }
    SetEnvironment("SPARTAN_LANGUAGE", "");
    v.display_mode = G::Windowed;
    spartanportgpu_native_setting(0xfe5);
    assert(v.display_mode == G::Borderless);
    spartanportgpu_native_setting(0xfd5);
    assert(v.display_mode == G::Windowed);
    v.vsync = true;
    spartanportgpu_native_setting(0xfe6);
    assert(!v.vsync);
    v.engine_fps_global = nullptr;
    v.engine_fps = 240;
    spartanportgpu_native_setting(0xfd3);
    assert(v.engine_fps == 240 && std::string(text(0xfc3)).find('-') != std::string::npos);
    float live_fps = 240;
    int32_t live_fps_integer = 240;
    v.engine_fps_global = &live_fps;
    v.engine_fps_int_global = &live_fps_integer;
    v.applied_engine_fps = 240;
    spartanportgpu_native_setting(0xfd3);
    assert(v.engine_fps == 235);
    SpartanSettings::SyncEngineFps();
    assert(live_fps == 235 && live_fps_integer == 235);
    spartanportgpu_native_setting(0xfe3);  // the top stops: no wrap to the lowest
    spartanportgpu_native_setting(0xfe3);
    assert(v.engine_fps == 240 && std::string(text(0xfc3)) == "[ArrowSpacer]240[ArrowSpacer]");
    v.engine_fps = 142;  // a slider value off the grid: the next stop each way
    spartanportgpu_native_setting(0xfe3);
    assert(v.engine_fps == 144);
    v.engine_fps = 31;
    spartanportgpu_native_setting(0xfd3);
    spartanportgpu_native_setting(0xfd3);
    assert(v.engine_fps == 30 && Read(path).find("engine_fps=30\n") != std::string::npos);
    SpartanSettings::SyncEngineFps();
    assert(live_fps == 30 && live_fps_integer == 30);
    // Unlimited: the picked rate replaces the player's, only with the 240 patch; saved in the ini.
    v.engine_fps_unlimited = true;
    v.engine_fps_auto = 0;
    assert(!SpartanSettings::EngineFpsUnlimited()); // ticked during this launch: applied on restart
    v.startup_engine_fps_unlimited = true;
    assert(SpartanSettings::EngineFpsUnlimited() && SpartanSettings::EngineFpsChosen() == 240);
    v.engine_fps_auto = 476;
    SpartanSettings::SyncEngineFps();
    assert(live_fps == 476 && live_fps_integer == 476);
    v.applied_engine_fps = 120;
    assert(!SpartanSettings::EngineFpsUnlimited() && SpartanSettings::EngineFpsChosen() == 30);
    v.applied_engine_fps = 240;
    SpartanSettings::Save();
    assert(Read(path).find("engine_fps_unlimited=1\n") != std::string::npos);
    // Locked while unlimited: the Display menu's frame rate limit and engine rate rows and the
    // shortcut change nothing and read "Unlimited"; the change asks for Apply and restart.
    {
        const int saved_limit = v.fps_limit;
        v.fps_limit = 60; // a saved limit: the locked row must still read "Unlimited"
        const int engine = v.engine_fps, limit = v.fps_limit;
        spartanportgpu_native_setting(0xfd3);
        spartanportgpu_native_setting(0xfe2);
        assert(v.engine_fps == engine && v.fps_limit == limit);
        assert(std::string(text(0xfc3)).find("Unlimited") != std::string::npos);
        assert(std::string(text(0xfc2)).find("Unlimited") != std::string::npos);
        assert(SpartanSettings::StepEngineFps(1) == 0 && v.engine_fps == engine);
        v.engine_fps_unlimited = false; // unticked: this launch stays unlimited until Apply and restart
        assert(SpartanSettings::EngineFpsUnlimited() && SpartanSettings::GraphicsNeedRestart());
        v.fps_limit = saved_limit;
    }
    v.engine_fps_unlimited = false;
    v.startup_engine_fps_unlimited = false;
    v.engine_fps_auto = 0;
    SpartanSettings::SyncEngineFps();
    assert(live_fps == 30);
    assert(!SpartanSettings::GraphicsNeedRestart());
    v.engine_fps_global = nullptr;
    v.engine_fps_int_global = nullptr;
    v.glyph_style = v.startup_glyph_style;
    assert(!SpartanSettings::GraphicsNeedRestart());
    for (int style = 1; style <= 4; ++style) {
        spartanportgpu_native_setting(0xfb1);
        assert(v.glyph_style == style % 4);
    }
    spartanportgpu_native_setting(0xfb1);
    assert(v.glyph_style == 1 && SpartanSettings::GraphicsNeedRestart());
    assert(Read(path).find("glyph_style=xbox\n") != std::string::npos);
    v.glyph_style = 0;
    SpartanSettings::Load();
    assert(v.glyph_style == 1 && !SpartanSettings::GraphicsNeedRestart());
    assert(std::string(text(0xfa4)).find("Xbox") != std::string::npos);

    // Options > Graphics: f75+i query, f85+i toggle/next, f95 (and f8d) prev; "Unavailable" until the hook reports in.
    // Rows: 0 Texture Quality (f75, f85 next, f95/f8d prev), 1 Shadows (f76, f86), 2 Motion Blur (f77, f87), 3 Bloom (f78, f88).
    assert(std::string(text(0xf78)) == "Unavailable" && std::string(text(0xf87)) == "Unavailable");
    assert(v.bloom && v.motion_blur);
    spartanport_graphics_status(SPARTAN_GRAPHICS_BLOOM);
    spartanport_graphics_status(SPARTAN_GRAPHICS_MOTION_BLUR);
    spartanport_graphics_status(SPARTAN_GRAPHICS_TEXTURE_QUALITY);  // no toggle (no hook): ignored
    spartanport_graphics_status(7);  // no such toggle: ignored
    assert(v.graphics_supported == ((1u << SPARTAN_GRAPHICS_BLOOM) | (1u << SPARTAN_GRAPHICS_MOTION_BLUR)));
    assert(spartanport_graphics_flag(SPARTAN_GRAPHICS_BLOOM) == reinterpret_cast<uintptr_t>(&v.bloom) &&
           spartanport_graphics_flag(SPARTAN_GRAPHICS_TEXTURE_QUALITY) == 0);
    assert(std::string(text(0xf78)) == "On" && std::string(text(0xf88)) == "Off" && !v.bloom);
    assert(std::string(text(0xf87)) == "Off" && !v.motion_blur && std::string(text(0xf77)) == "Off");
    assert(Read(path).find("bloom=0\n") != std::string::npos && Read(path).find("motion_blur=0\n") != std::string::npos);
    assert(std::string(text(0xf88)) == "On" && v.bloom);
    assert(std::string(text(0xf76)) == "Unavailable");  // Shadows not reported
    // Texture Quality: no hook, always available. f85 steps toward Very Low, f95 (and f8d) toward High;
    // both stop at the ends.
    assert(std::string(text(0xf75)) == "High" && SpartanSettings::TextureLodBias(v.texture_quality) == 0.0f);
    assert(std::string(text(0xf95)) == "High" && v.texture_quality == 0);
    assert(std::string(text(0xf85)) == "Medium" && SpartanSettings::TextureLodBias(v.texture_quality) == 1.0f);
    assert(std::string(text(0xf85)) == "Low" && std::string(text(0xf85)) == "Very Low");
    assert(std::string(text(0xf85)) == "Very Low" && SpartanSettings::TextureLodBias(v.texture_quality) == 3.0f);
    assert(Read(path).find("texture_quality=3\n") != std::string::npos);
    assert(std::string(text(0xf95)) == "Low" && std::string(text(0xf95)) == "Medium");
    assert(std::string(text(0xf95)) == "High" && v.texture_quality == 0);
    assert(std::string(text(0xf85)) == "Medium");
    assert(std::string(text(0xf8d)) == "High" && v.texture_quality == 0);
    const bool blur_before = v.motion_blur;
    assert(std::string(text(0xf97)) == "On" && v.motion_blur != blur_before);  // toggles toggle with f90 too
    assert(SpartanSettings::TextureLodBias(-1) == 0.0f && SpartanSettings::TextureLodBias(9) == 0.0f);
    // The size the game draws at: the one of the start, not the one just picked in the menu.
    SetEnvironment("SPARTAN_RENDER_RES", "");
    v.startup_render_resolution = G::ParseResolution("1080x1920");
    v.render_resolution = 0;
    assert(SpartanSettings::PictureSize() == std::pair(1080, 1920));
    TestEngineFpsCap(path);
    TestSaveKeepsTheOldFile(path);
    std::remove(path);
    std::puts("PASS: graphics settings");
}
