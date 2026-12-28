#include "spartanport_frame_stats.h"
#include "spartanport_write_log.h"
// spartanport: glue between the C loader and the vendored shadPS4 video core.
#include "spartanport_overlay.h"
#include "spartanport_arena.h"
#include "spartanport_png.h"
#include "spartanport_save_photo.h"
#include "spartanport_settings.h"
#include "spartanport_copy.h"
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include "spartanport_toggles.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <boost/asio/io_context.hpp>
#include "common/polyfill_thread.h"
#include "video_core/renderdoc.h"
#include "video_core/cache_storage.h"
#include <cstring>
#include <mutex>
#include <string>
#include <chrono>
#include <thread>
#include <vector>
#include <SDL3/SDL.h>
#include "../spartanportgpu.h"
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/libs.h"
#include "core/memory.h"
#include "core/signals.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/movie_bars.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

extern "C" {
// runtime_memory.c
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
int runtime_memory_write_backing(uintptr_t address, const void* data, uint64_t size);
void runtime_memory_read_backing(uintptr_t address, void* data, uint64_t size);
uint64_t runtime_memory_clamp(uintptr_t address, uint64_t size);
int runtime_memory_region(uintptr_t address, uintptr_t* start, uintptr_t* end, int* mapped);
void runtime_memory_gpu_protect(uintptr_t address, uint64_t size, int read, int write);
typedef void (*RuntimeGpuRange)(uintptr_t address, uint64_t size);
// runtime_kernel.c: one clock for guest and GPU timestamps
uint64_t runtime_process_time_us(void);
uint64_t runtime_process_time_counter(void);
uint64_t runtime_tsc_frequency(void);
uint64_t runtime_read_tsc(void);
int32_t* runtime_errno(void);
void runtime_memory_set_gpu_hooks(RuntimeGpuRange map, RuntimeGpuRange unmap, RuntimeGpuRange invalidate);
// runtime.c: exit counters (and the ISA site report), as on the guest's own exit
void runtime_report(void);
}

Frontend::WindowSDL* g_window = nullptr;

namespace Libraries::GnmDriver { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::AvPlayer { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::VideoOut { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Kernel { void RegisterEventQueue(Core::Loader::SymbolsResolver* sym); }

namespace {
struct Symbol {
    std::string nid, library, module;
    u64 address;
};
std::vector<Symbol> g_symbols;
u32 g_sdk_version;
} // namespace

namespace Core::Loader {
void SymbolsResolver::AddSymbol(const char* nid, const char* library, const char* module, SymbolType,
                                u64 address) {
    g_symbols.push_back({nid, library, module, address});
}
} // namespace Core::Loader

// ElfInfo's fields are private to Core::Emulator; the port fills them here.
namespace Core {
class Emulator {
public:
    static void FillElfInfo(const SpartanGpuConfig& config) {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = config.serial ? config.serial : "UNKNOWN";
        info.title = config.title ? config.title : "";
        info.sdk_ver = config.sdk_version;
        info.psf_attributes.raw = config.psf_attributes;
        info.game_folder = config.game_dir ? config.game_dir : "";
    }
};

void MemoryManager::SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
    rasterizer = rasterizer_;
    // Existing guest mappings are replayed by the runtime when hooks are installed.
    runtime_memory_set_gpu_hooks(
        [](uintptr_t address, uint64_t size) {
            auto* r = Memory::Instance()->GetRasterizer();
            r->RegisterMemory(address, size);
            r->MapMemory(address, size);
        },
        [](uintptr_t address, uint64_t size) { Memory::Instance()->GetRasterizer()->UnmapMemory(address, size); },
        [](uintptr_t address, uint64_t size) {
            Memory::Instance()->GetRasterizer()->InvalidateMemory(address, size);
        });
}
void MemoryManager::InvalidateMemory(VAddr address, u64 size) {
    if (rasterizer) rasterizer->InvalidateMemory(address, size);
}
u64 MemoryManager::ClampRangeSize(VAddr virtual_addr, u64 size) {
    return runtime_memory_clamp(virtual_addr, size);
}
// Through the backing view: with SPARTAN_READBACKS=2 (precise) GPU-written pages are also
// read-protected, and a copy thread faulting there would wait for the GPU thread waiting for it.
static void CopySparseSerial(VAddr source, u8* dest, u64 size) {
    runtime_memory_read_backing(source, dest, size);
}
void MemoryManager::CopySparseMemory(VAddr source, u8* dest, u64 size) {
    // spartanport: large uploads (streaming) are split across the copy threads.
    constexpr u64 Chunk = 512 * 1024;
    if (size < 4 * Chunk || !SpartanCopy::Enabled()) {
        return CopySparseSerial(source, dest, size);
    }
    SpartanCopy::ParallelFor((size + Chunk - 1) / Chunk, [&](std::size_t i) {
        const u64 offset = i * Chunk;
        CopySparseSerial(source + offset, dest + offset, std::min(Chunk, size - offset));
    });
}
bool MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    SpartanWriteLog::Note(reinterpret_cast<uintptr_t>(address), data, size, SpartanWriteLog::Backing);
    const bool written = runtime_memory_write_backing(reinterpret_cast<uintptr_t>(address), data, size) != 0;
    // The write skipped page tracking: textures over it must reload (#138).
    // ponytail: fence and label writes (<= 8 bytes) never hold texels, so they are left out;
    // every one would send all texture bindings through the locked path.
    if (written && rasterizer && size > 8) {
        rasterizer->GetTextureCache().NoteBackingWrite(reinterpret_cast<VAddr>(address), size);
    }
    return written;
}
void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermission perms) {
    SpartanStats::Timer timer{SpartanStats::t_protect};
    const u64 pages = (size + 4095) / 4096;
    SpartanStats::protect_calls.fetch_add(1, std::memory_order_relaxed);
    SpartanStats::protect_pages.fetch_add(pages, std::memory_order_relaxed);
    if (!True(perms & MemoryPermission::Write)) {
        SpartanStats::protect_revoke_calls.fetch_add(1, std::memory_order_relaxed);
        SpartanStats::protect_revoke_pages.fetch_add(pages, std::memory_order_relaxed);
    }
    runtime_memory_gpu_protect(virtual_addr, size, True(perms & MemoryPermission::Read),
                               True(perms & MemoryPermission::Write));
}
boost::icl::interval_set<VAddr> AddressSpace::GetUsableRegions() {
    boost::icl::interval_set<VAddr> set;
    set += boost::icl::interval<VAddr>::right_open(0x10'0000'0000ULL, 0xfc'0000'0000ULL);
    return set;
}
} // namespace Core

// Kernel services the vendored libraries call directly.
namespace Libraries::Kernel {
u64 PS4_SYSV_ABI sceKernelGetTscFrequency() { return runtime_tsc_frequency(); }
u64 PS4_SYSV_ABI sceKernelReadTsc() { return runtime_read_tsc(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTime() { return runtime_process_time_us(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounter() { return runtime_process_time_counter(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency() { return 1'000'000'000; }
s32 PS4_SYSV_ABI sceKernelIsNeoMode() { return 0; } // base PS4
s32 PS4_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver) {
    if (!ver) return ORBIS_KERNEL_ERROR_EINVAL;
    *ver = s32(g_sdk_version);
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return ORBIS_OK;
}
} // namespace Libraries::Kernel

namespace {
// SDL video must be driven from one thread: the window lives on its own host thread.
std::thread g_window_thread;
std::mutex g_window_mutex;
std::condition_variable g_window_cv;
bool g_window_ready;
} // namespace

bool SpartanEngineFpsUnlimited() {
    return SpartanSettings::EngineFpsUnlimited();
}

u32 SpartanDisplayRefreshHz() {
    static const u32 hz = [] {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
        const u32 rate = mode && mode->refresh_rate > 0 ? u32(mode->refresh_rate + 0.5f) : 60;
        std::printf("GPU: vblank follows the display refresh rate, %u Hz\n", rate);
        return std::max<u32>(rate, 60);
    }();
    return hz;
}

#ifdef SPARTAN_PGO_GENERATE
#ifdef __clang__
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_reset_counters(void);
// The file name carries %m: each write merges into the file, as gcov does.
static void __gcov_dump() { __llvm_profile_write_file(); }
static void __gcov_reset() { __llvm_profile_reset_counters(); }
#else
extern "C" void __gcov_dump(void);
extern "C" void __gcov_reset(void);
#endif
// Instrumented build (SPARTAN_PGO=generate): the game often ends through _exit (watchdog, guest
// exit), which skips the profile write at exit. Write every 30 s and reset: the files sum the
// intervals.
static void StartProfileWriter() {
    std::thread([] {
        Common::SetCurrentThreadName("spartanport:pgo");
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            __gcov_dump();
            __gcov_reset();
            std::printf("PGO: profile written\n");
        }
    }).detach();
}
#endif

extern "C" void spartanportgpu_flush_cache(void) {
    SpartanFrameStats::PrintRun(); // every way out of the game passes here
    const char* env = std::getenv("SPARTAN_CACHE_FLUSH_ON_EXIT");
    static const bool enabled = !(env && env[0] == '0');
    auto& cache = Storage::DataBase::Instance();
    if (!enabled || !cache.IsOpened()) {
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const bool done = cache.Flush(std::chrono::seconds(2));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    std::printf("Shader cache: %s at exit in %lld ms\n",
                done ? "queue drained" : "queued writes NOT finished",
                static_cast<long long>(ms));
}

extern "C" int spartanportgpu_init(const SpartanGpuConfig* config) {
    SpartanSettings::Load();
#ifdef SPARTAN_PGO_GENERATE
    StartProfileWriter();
#endif
    g_sdk_version = config->sdk_version;
#ifdef _WIN32
    if (config->user_dir && !std::getenv("SPARTAN_GPU_USER_DIR")) _putenv_s("SPARTAN_GPU_USER_DIR", config->user_dir);
#else
    if (config->user_dir) setenv("SPARTAN_GPU_USER_DIR", config->user_dir, 0);
#endif
    Core::Emulator::FillElfInfo(*config);
    // The window carries the project name; the dump's own title stays in ElfInfo (above).
    const std::string title = "SpartanPort";
    const s32 width = config->width, height = config->height;
    g_window_thread = std::thread([title, width, height] {
        Common::SetCurrentThreadName("spartanport:window");
        auto* window = new Frontend::WindowSDL(width, height, title.c_str());
        {
            std::scoped_lock lock{g_window_mutex};
            g_window = window;
            g_window_ready = true;
        }
        g_window_cv.notify_all();
        while (window->PollEvents()) {
            SDL_Delay(2);
        }
        LOG_INFO(Frontend, "Window closed by user");
        runtime_report();
        spartanportgpu_flush_cache();
        std::fflush(stdout);
        std::_Exit(0);
    });
    g_window_thread.detach();
    {
        std::unique_lock lock{g_window_mutex};
        g_window_cv.wait(lock, [] { return g_window_ready; });
    }
    Core::Loader::SymbolsResolver resolver;
    // GnmDriver creates the presenter that the VideoOut present thread uses.
    Libraries::GnmDriver::RegisterLib(&resolver);
    Libraries::VideoOut::RegisterLib(&resolver);
    return 0;
}

namespace Libraries::Kernel { void StartKernelService(); }
extern "C" void spartanportgpu_register_kernel(void) {
    Libraries::Kernel::StartKernelService();
    Core::Loader::SymbolsResolver resolver;
    Libraries::Kernel::RegisterEventQueue(&resolver);
    Libraries::AvPlayer::RegisterLib(&resolver);
}

extern "C" uintptr_t spartanportgpu_resolve(const char* scoped_nid) {
    const char* hash = std::strchr(scoped_nid, '#');
    const size_t length = hash ? size_t(hash - scoped_nid) : std::strlen(scoped_nid);
    for (const auto& symbol : g_symbols) {
        if (symbol.nid.size() == length && !std::memcmp(symbol.nid.data(), scoped_nid, length)) {
            return uintptr_t(symbol.address);
        }
    }
    return 0;
}

extern "C" int spartanportgpu_handle_fault(void* ucontext, void* address) {
    return Core::Signals::Instance()->DispatchAccessViolation(ucontext, address) ? 1 : 0;
}

extern "C" unsigned spartanportgpu_symbol_count(void) {
    return unsigned(g_symbols.size());
}

extern "C" unsigned long long spartanportgpu_copy_yields(void) {
    return SpartanCopy::Yields();
}

// Kernel service thread: runs boost::asio timers for equeue timer events.
namespace Libraries::Kernel {
boost::asio::io_context io_context;
static std::mutex m_asio_req;
static std::condition_variable_any cv_asio_req;
static std::atomic<u32> asio_requests;
static std::jthread service_thread;

void KernelSignalRequest() {
    std::unique_lock lock{m_asio_req};
    ++asio_requests;
    cv_asio_req.notify_one();
}

static void KernelServiceThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("spartanport:kernel_service");
    while (!stoken.stop_requested()) {
        {
            std::unique_lock lock{m_asio_req};
            cv_asio_req.wait(lock, stoken, [] { return asio_requests != 0; });
        }
        if (stoken.stop_requested()) break;
        io_context.run();
        io_context.restart();
        asio_requests = 0;
    }
}

void StartKernelService() {
    service_thread = std::jthread{KernelServiceThread};
}

int* PS4_SYSV_ABI __Error() {
    return runtime_errno();
}
} // namespace Libraries::Kernel

// RenderDoc capture hooks: not used by the port. Screenshots (F12) are taken by the presenter:
// the game's frame without the overlay.
namespace VideoCore {
namespace {
std::atomic<u32> screenshot_requests{0};
}
void LoadRenderDoc() {}
void StartCapture() {}
void EndCapture() {}
void TriggerCapture() {}
void SetOutputDir(const std::filesystem::path&, const std::string&) {}
bool IsRenderDocLoaded() { return false; }
void RequestScreenshot(ScreenshotRequest request) {
    if (request != ScreenshotRequest::None) {
        screenshot_requests.fetch_add(1, std::memory_order_relaxed);
    }
}
u32 ConsumeGameOnlyScreenshotRequests() {
    return screenshot_requests.exchange(0, std::memory_order_acq_rel);
}
u32 ConsumeWithOverlaysScreenshotRequests() { return 0; }
ScreenshotRequests ConsumeScreenshotRequests() {
    return {.game_only_count = ConsumeGameOnlyScreenshotRequests(), .with_overlays_count = 0};
}
} // namespace VideoCore

extern "C" int spartanportgpu_vibration_percent(void) {
    return SpartanSettings::Get().vibration.load(std::memory_order_relaxed);
}

extern "C" int spartanportgpu_audio_volume_percent(void) {
    return SpartanSettings::Get().master_volume.load(std::memory_order_relaxed);
}

extern "C" int spartanportgpu_audio_channels(void) {
    return SpartanSettings::Get().audio_channels.load(std::memory_order_relaxed);
}

extern "C" int spartanportgpu_audio_init(void) {
    static std::mutex init_lock;
    std::scoped_lock lock{init_lock};
    return SDL_InitSubSystem(SDL_INIT_AUDIO);
}

extern "C" int spartanportgpu_light_bar_percent(void) {
    return SpartanSettings::Get().light_bar_brightness.load(std::memory_order_relaxed);
}

extern "C" unsigned spartanportgpu_dualsense_features(int* speaker_gain) {
    const auto& v = SpartanSettings::Get();
    *speaker_gain = v.dualsense_speaker_gain.load(std::memory_order_relaxed);
    // The bits of src/dualsense.h (DS_TRIGGERS...); gyro aim includes motion.
    return (v.dualsense_triggers ? 1u : 0u) | (v.dualsense_hitflash ? 2u : 0u) |
           (v.dualsense_motion || v.dualsense_gyroaim ? 4u : 0u) | (v.dualsense_gyroaim ? 8u : 0u) |
           (v.dualsense_qte ? 16u : 0u) | (v.dualsense_speaker ? 32u : 0u);
}

extern "C" void spartanportgpu_movie_picture(void) {
    Vulkan::MovieBars::Cutscenes().NotePicture(Vulkan::MovieBars::NowMs());
}

extern "C" int spartanportgpu_mouse_prompt_distance(void) {
    return SpartanSettings::Get().mouse_prompt_distance.load(std::memory_order_relaxed);
}

extern "C" int spartanportgpu_mouse_aim_style(void) {
    return SpartanSettings::Get().mouse_aim_style.load(std::memory_order_relaxed);
}

extern "C" int spartanportgpu_mouse_aim_sensitivity(void) {
    return SpartanSettings::Get().mouse_aim_sensitivity.load(std::memory_order_relaxed);
}

extern "C" int spartanportgpu_free_camera(void) {
    return SpartanSettings::Get().free_camera.load(std::memory_order_relaxed);
}

extern "C" void spartanportgpu_shoulder_picture(int on) {
    SpartanSettings::Get().shoulder_picture.store(on != 0, std::memory_order_relaxed);
}
extern "C" int spartanportgpu_shoulder_camera(void) {
    return SpartanSettings::Get().shoulder_camera.load(std::memory_order_relaxed);
}
extern "C" int spartanportgpu_target_lock(void) {
    return SpartanSettings::Get().target_lock.load(std::memory_order_relaxed);
}
extern "C" void spartanportgpu_target_mark(int on, float right, float up) {
    SpartanOverlay::SetTargetMark(on != 0, right, up);
}

extern "C" void spartanport_camera_status(int supported) {
    SpartanSettings::Get().free_camera_supported = supported != 0;
}

// The menu's Automatic QTE switch, read by the game's code through the QTE stubs (src/qte_hook.h).
extern "C" uintptr_t spartanport_auto_qte_flag(void) {
    static_assert(sizeof(std::atomic<bool>) == 1, "the stubs compare one byte");
    return reinterpret_cast<uintptr_t>(&SpartanSettings::Get().auto_qte);
}

extern "C" void spartanport_qte_status(int supported) {
    SpartanSettings::Get().qte_supported = supported != 0;
}

extern "C" void spartanportgpu_mouse_pause_key(void) {
    Frontend::ToggleMousePause();
}

extern "C" int spartanportgpu_mouse_locked(void) {
    return Frontend::MouseLocked() ? 1 : 0;
}

extern "C" int spartanportgpu_overlay_captures_input(void) {
    return SpartanOverlay::CapturesInput() ? 1 : 0;
}

extern "C" void spartanportgpu_wait_while_paused(void) {
    SpartanOverlay::WaitWhilePaused();
}

extern "C" void spartanportgpu_engine_fps_step(int direction) {
    SpartanOverlay::StepEngineFps(direction);
}

// src/probe.c: the engine's frame arena table and the pass submit (spartanport_arena.h).
extern "C" void spartanport_arena_globals(uintptr_t table) {
    SpartanArena::table.store(reinterpret_cast<const uint64_t*>(table), std::memory_order_release);
}

extern "C" void spartanportgpu_arena_capture(void) {
    SpartanArena::Capture();
}

extern "C" void spartanportgpu_arena_pass_end(void) {
    SpartanArena::EndPass();
}

// src/probe.c: the game's maximum frame rate globals (SpartanSettings::SyncEngineFps writes them).
extern "C" void spartanport_engine_fps_globals(uintptr_t fps, uintptr_t rounded) {
    auto& s = SpartanSettings::Get();
    s.engine_fps_int_global = reinterpret_cast<int32_t*>(rounded);
    s.engine_fps_global = reinterpret_cast<float*>(fps);
}

// src/probe.c: the inPowerUpMenu script global (the Texture Quality bias skips the upgrade menu).
extern "C" void spartanport_power_up_menu_global(uintptr_t flag) {
    SpartanSettings::Get().power_up_menu_global = reinterpret_cast<int32_t*>(flag);
}

extern "C" int spartanportgpu_text_input_begin(const char* initial, const char* prompt) {
    if (!g_window) return 0;
    g_window->BeginTextInput(initial ? initial : "", prompt ? prompt : "Text");
    return 1;
}

extern "C" int spartanportgpu_choice_begin(const char* title, const char* const* names, int count, int focus,
                                           SpartanChoiceRow row, const char* note) {
    if (!g_window || !names || !row || count <= 0) return 0;
    SpartanOverlay::BeginList(title ? title : "", std::vector<std::string>(names, names + count), focus, row, note ? note : "");
    return 1;
}

extern "C" void spartanportgpu_save_photo_take(void) {
    SpartanSavePhoto::Take();
}

extern "C" void spartanportgpu_save_photo_store(const char* path, int fresh) {
    SpartanSavePhoto::Store(path, fresh != 0);
}

extern "C" int spartanportgpu_choice_poll(void) {
    return SpartanOverlay::PollChoice();
}

extern "C" int spartanportgpu_choice_confirm(const char* title, const char* const* items, int count, int focus,
                                           const unsigned char* png, uint64_t size, const char* caption, const char* unavailable) {
    if (!g_window || !items || count <= 0) return 0;
    SpartanPng::Image preview;
    std::string label = caption ? caption : "";
    if (!png || !size || size > 4u * 1024u * 1024u || !SpartanPng::DecodeRgba(png, size, preview)) {
        label += "\n";
        label += unavailable ? unavailable : "";
    }
    SpartanOverlay::BeginChoice(title ? title : "", std::vector<std::string>(items, items + count),
                               std::vector<SpartanPng::Image>(count), focus, label, std::move(preview));
    return 1;
}

extern "C" int spartanportgpu_text_input_poll(char* out, uint64_t size) {
    if (!g_window) return 2;
    std::string text;
    const int state = g_window->PollTextInput(text);
    if (size) {
        const size_t n = std::min<size_t>(text.size(), size - 1);
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return state;
}
