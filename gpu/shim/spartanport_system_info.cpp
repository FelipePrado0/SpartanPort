// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_system_info.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>
#include <SDL3/SDL_video.h>
#include "common/elf_info.h"
#include "spartanport_graphics.h"
#include "spartanport_settings.h"
#include "video_core/renderer_vulkan/vk_instance.h"

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/utsname.h>
#include <unistd.h>
extern char** environ;
#endif

#ifndef SPARTAN_PORT_VERSION
#define SPARTAN_PORT_VERSION ""
#endif
#ifndef SPARTAN_COMMIT
#define SPARTAN_COMMIT ""
#endif

namespace SpartanSystemInfo {

namespace {

Info info;
bool collected = false;

std::string Cpu() {
#if defined(__x86_64__) || defined(__i386__)
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (!__get_cpuid(0x80000000, &a, &b, &c, &d) || a < 0x80000004) {
        return {};
    }
    uint32_t regs[12];
    for (unsigned leaf = 0; leaf < 3; ++leaf) {
        __get_cpuid(0x80000002 + leaf, &regs[leaf * 4], &regs[leaf * 4 + 1], &regs[leaf * 4 + 2],
                    &regs[leaf * 4 + 3]);
    }
    return CpuBrand(regs);
#else
    return {};
#endif
}

#ifdef _WIN32
unsigned PhysicalCores() {
    DWORD size = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
    std::vector<char> buffer(size);
    auto* first = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
    if (!size || !GetLogicalProcessorInformationEx(RelationProcessorCore, first, &size)) {
        return 0;
    }
    unsigned cores = 0;
    for (DWORD at = 0; at < size;) {
        const auto* item = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + at);
        cores += item->Relationship == RelationProcessorCore;
        at += item->Size;
    }
    return cores;
}

std::string Os() {
    // GetVersionEx answers what the manifest allows; RtlGetVersion the real numbers.
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto get = ntdll ? reinterpret_cast<RtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOW version{.dwOSVersionInfoSize = sizeof(OSVERSIONINFOW)};
    if (!get || get(&version) != 0) {
        return {};
    }
    return WindowsName(version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
}

double RamGb() {
    MEMORYSTATUSEX memory{.dwLength = sizeof(MEMORYSTATUSEX)};
    return GlobalMemoryStatusEx(&memory) ? double(memory.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0) : -1.0;
}
#else
unsigned PhysicalCores() {
    return 0;
}

std::string Os() {
    utsname name{};
    return uname(&name) == 0 ? std::string(name.sysname) + " " + name.release : std::string();
}

double RamGb() {
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && page > 0 ? double(pages) * double(page) / (1024.0 * 1024.0 * 1024.0) : -1.0;
}
#endif

std::string Size(int width, int height) {
    return width > 0 && height > 0 ? std::to_string(width) + "x" + std::to_string(height) : std::string();
}

std::string Env(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

// The display the settings pick (SDL order), else the primary one: "name WxH @ N Hz".
std::string Display(std::string& size) {
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    const int monitor = SpartanSettings::Get().monitor;
    SDL_DisplayID id = displays && monitor >= 0 && monitor < count ? displays[monitor] : SDL_GetPrimaryDisplay();
    SDL_free(displays);
    const SDL_DisplayMode* mode = id ? SDL_GetCurrentDisplayMode(id) : nullptr;
    if (!mode) {
        return {};
    }
    size = Size(mode->w, mode->h);
    const char* name = SDL_GetDisplayName(id);
    char text[160];
    std::snprintf(text, sizeof(text), "%s%s%s @ %.0f Hz", name ? name : "", name ? " " : "", size.c_str(),
                  double(mode->refresh_rate));
    return text;
}

std::string Driver(const Vulkan::Instance& instance) {
    const auto& props = instance.GetVk12Properties();
    std::string name = props.driverName.data(), version = props.driverInfo.data();
    return name + (name.empty() || version.empty() ? "" : " ") + version;
}

double VramGb(const Vulkan::Instance& instance) {
    const auto& memory = instance.GetMemoryProperties();
    vk::DeviceSize largest = 0;
    for (u32 i = 0; i < memory.memoryHeapCount; ++i) {
        if (memory.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
            largest = std::max(largest, memory.memoryHeaps[i].size);
        }
    }
    return largest ? double(largest) / (1024.0 * 1024.0 * 1024.0) : -1.0;
}

std::string Settings() {
    const char* path = std::getenv("SPARTAN_CONFIG");
    std::ifstream in(path && path[0] ? path : "spartanport.ini");
    std::stringstream text;
    text << in.rdbuf();
    return IniLine(text.str());
}

// The SPARTAN_* variables of this run, long values cut (the restart command, paths).
std::string Environment() {
    std::string out;
#ifdef _WIN32
    char** env = _environ;
#else
    char** env = environ;
#endif
    for (; env && *env; ++env) {
        std::string_view pair = *env;
        if (pair.substr(0, 8) != "SPARTAN_" || pair.substr(0, 24) == "SPARTAN_RESTART_COMMAND=") {
            continue;
        }
        out += (out.empty() ? "" : " ") + std::string(pair.substr(0, 100)) + (pair.size() > 100 ? "..." : "");
    }
    return out;
}

} // namespace

const Info& Collect(const Vulkan::Instance& instance, bool hdr, const std::string& upscaler) {
    if (collected) {
        return info;
    }
    collected = true;
    const std::time_t now = std::time(nullptr);
    char started[40];
    if (const std::tm* local = std::localtime(&now);
        local && std::strftime(started, sizeof(started), "%Y-%m-%d %H:%M:%S %z", local)) {
        info.started = started;
    }
    info.port = std::string(SPARTAN_PORT_VERSION) + (*SPARTAN_COMMIT ? " (" SPARTAN_COMMIT ")" : "");
    info.cpu = Cpu();
    info.cores = PhysicalCores();
    info.threads = std::thread::hardware_concurrency();
    info.ram_gb = RamGb();
    info.os = Os();
    info.gpu = std::string(instance.GetModelName());
    info.driver = Driver(instance);
    const u32 api = instance.ApiVersion();
    info.vulkan = std::to_string(VK_API_VERSION_MAJOR(api)) + "." + std::to_string(VK_API_VERSION_MINOR(api)) + "." +
                  std::to_string(VK_API_VERSION_PATCH(api));
    info.vram_gb = VramGb(instance);
    std::string display_size;
    info.display = Display(display_size);
    info.output = Env("SPARTAN_OUTPUT_RES");
    if (info.output.empty()) {
        info.output = display_size;
    }
    info.render = Env("SPARTAN_RENDER_RES");
    if (info.render.empty()) {
        const auto names = SpartanGraphics::ResolutionNames();
        const int index = std::clamp(SpartanSettings::Get().startup_render_resolution, 0, int(names.size()) - 1);
        const auto [w, h] = SpartanGraphics::ResolutionSize(names[index]);
        info.render = Size(w, h);
    }
    info.upscaler = upscaler.empty() ? "off" : upscaler;
    // ponytail: release/3.3.0 has only the emulated GPU path; name the native one when it lands.
    info.renderer = "Emulated (Vulkan)";
    info.hdr = hdr ? 1 : 0;
    const auto& elf = Common::ElfInfo::Instance();
    info.game = std::string(elf.GameSerial()) + (elf.AppVer().empty() ? "" : " v" + std::string(elf.AppVer()));
    std::printf("%sSettings: %s\nEnvironment: %s\n", Header(info).c_str(), Settings().c_str(), Environment().c_str());
    std::fflush(stdout);
    return info;
}

const Info& Get() {
    return info;
}

std::string SettingsLine() {
    return Settings();
}

std::string UserName() {
    return ProfileUser(Env("USERPROFILE"), Env("USERNAME").empty() ? Env("USER") : Env("USERNAME"));
}

} // namespace SpartanSystemInfo
