// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_health.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "spartanport_health_names.h"
#include "spartanport_settings.h"
#include "../spartanportgpu.h"

namespace SpartanHealth {
Exchange& Shared() {
    static Exchange exchange;
    return exchange;
}

double Now() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool Logging() {
    static const bool on = [] {
        const char* value = std::getenv("SPARTAN_HEALTH_LOG");
        return value && *value && std::strcmp(value, "0");
    }();
    return on;
}

static float log_picture[16];
static bool log_picture_new = false;
void LogPicture(const float* view_projection) {
    if (!Logging()) return;
    std::copy_n(view_projection, 16, log_picture);
    log_picture_new = true;
}
void LogFlip(uint64_t pinned) {
    if (!Logging()) return;
    static int lags[8], unknown = 0, none = 0; // -2 to 5
    static double printed = Now();
    int lag;
    if (!log_picture_new || !pinned) ++none;
    else if (!PictureLag(Shared(), pinned, log_picture, lag)) ++unknown;
    else ++lags[std::clamp(lag + 2, 0, 7)];
    log_picture_new = false;
    if (Now() - printed < 5000) return;
    std::printf("Health log: frame views newer than the picture: -2 %d, -1 %d, 0 %d, 1 %d, 2 %d, 3 %d, 4 %d, 5 %d; "
                "still or no match %d, no matrix %d\n", lags[0], lags[1], lags[2], lags[3], lags[4], lags[5], lags[6], lags[7],
                unknown, none);
    std::fflush(stdout);
    std::ranges::fill(lags, 0);
    unknown = none = 0;
    printed = Now();
}

bool Wanted() {
    const auto& s = SpartanSettings::Get();
    return Logging() || (s.enemy_health_bar && (s.actor_watch_supported || s.enemy_bars_supported)) ||
           (s.boss_health_bar && s.enemy_bars_supported) ||
           (s.damage_numbers != SpartanSettings::NumbersOff && s.damage_numbers_supported);
}

static std::mutex names_mutex;
static std::string names_path;
static bool names_read = true;
std::string NameOf(const char* object, int boss) {
    static GameNames names;
    std::scoped_lock lock{names_mutex};
    if (!names_read) {
        names = ParseNames(ReadMessages(names_path.c_str()));
        names_read = true;
        std::printf("Health display: %zu enemy names in %s\n", names.kinds.size(), names_path.c_str());
        std::fflush(stdout);
    }
    const char* name = GameName(names, object, boss);
    return name ? name : "";
}
} // namespace SpartanHealth

extern "C" void spartanportgpu_health_language_file(const char* path) {
    std::scoped_lock lock{SpartanHealth::names_mutex};
    if (SpartanHealth::names_path == path) return;
    SpartanHealth::names_path = path;
    SpartanHealth::names_read = false;
}

extern "C" int spartanportgpu_health_wanted(void) {
    return SpartanHealth::Wanted();
}

extern "C" void spartanportgpu_health_status(int numbers) {
    SpartanSettings::Get().damage_numbers_supported = numbers != 0;
}

extern "C" void spartanportgpu_health_bars_status(int bars) {
    SpartanSettings::Get().enemy_bars_supported = bars != 0;
}

extern "C" void spartanportgpu_health_hit(const SpartanHit* hit) {
    SpartanHealth::Shared().Push(*hit);
}

extern "C" void spartanportgpu_health_view(const SpartanHealthView* view) {
    SpartanHealth::Shared().Publish(*view, SpartanHealth::Now());
}
