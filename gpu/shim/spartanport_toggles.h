// spartanport: optimizations that can be switched off while the game runs (SPARTAN_TOGGLE_FILE,
// see runtime_memory.c), to find which one changes rendering without restarting.
#pragma once
#include <atomic>
#include <csetjmp>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#ifdef _WIN32
// spartanport (Windows): no signals. The loader's exception handler resumes the faulting thread
// in spartanport_longjmp (src/compat_win.c: no unwinding through the faulting frames).
typedef unsigned long long sigjmp_buf[32];
extern "C" __attribute__((returns_twice)) int spartanport_setjmp(sigjmp_buf buffer);
#define sigsetjmp(buffer, save) spartanport_setjmp(buffer)
#endif

extern "C" std::uint64_t runtime_disabled_optimizations;
/// Recovery point for speculative guest memory reads on this thread (runtime_memory.c).
extern "C" __thread sigjmp_buf* runtime_fault_recover;

namespace SpartanToggle {
enum : std::uint64_t {
    RegionCache = 1,
    FetchShaderCache = 2,
    PageTrackingEarlyExit = 4,
    PendingPollLimit = 8,
    ThreadedRecording = 16,
    ImageDescCache = 32,
    LockFreeUploadCheck = 64,
    FindImageCache = 128,
    DeferredUploads = 256,
    AccessMemo = 512,
    TextureBindingMemo = 1024,
    CoarseReadTracking = 2048,
    PreparedResources = 4096,
    DrawPreparation = 8192,
    DeferredStreamCopies = 16384,
    HotPages = 32768,
    FaultWindow = 65536,
    ParallelCopies = 131072,
    AsyncFences = 262144,
    PoolSmallCopies = 524288,
    RecordPrefetch = 1ull << 32,
    TextureViewMemo = 1ull << 33,
    TextureBindHelper = 1ull << 34,
    EarlyDrawInputs = 1ull << 35,
    ConstantRing = 1ull << 36,
    DrawPipeline = 1ull << 37,
    PipelinedTasks = 1ull << 38,
    PendingFenceWaits = 1ull << 39,
    PipelinedDispatch = 1ull << 40,
    RecorderFences = 1ull << 41,
    PipelinedMemoryWrites = 1ull << 42,
    MultiCopyShader = 1ull << 43,
    RenderStateMemo = 1ull << 44,
    TextureSetMemo = 1ull << 45,
    PipelinedIndirectDraws = 1ull << 46,
    SceneAttachmentsOnly = 1ull << 47,
    SampleSceneProxies = 1ull << 48,
    OrderedGuestWrites = 1ull << 49,
    SceneHalfRes = 1ull << 50, ///< live scaling also reduces the 960x540 post targets
    UpdateImageFastPath = 1u << 30,
    // TAA A/B in one run: optional techniques, off by default (no measured gain, 2026-10-02).
    TaaTonemapBlend = 1ull << 51,
    TaaClip = 1ull << 52,
    TaaVariance = 1ull << 53,
    TaaFilter = 1ull << 54,
    // On by default (bit set: off): history of a thin feature this jitter phase missed is kept
    // when nothing moves. Static-camera flicker of railings/window bars p99.9 -45% (2026-10-03).
    TaaKeepNearerHistory = 1ull << 55,
    /// Off by default (bit set: on): stage B skips its second read of a prepared draw's vertex V#s
    /// when stage A found no queued write over their table (spartanport_vertex_table.h).
    SharpsCheckedOnce = 1ull << 56,
    SceneMipBias = 1ull << 57, ///< negative LOD bias of G-buffer samplers at reduced scene sizes
    /// A texture/storage request for the top rows of a cached image (same address and layout)
    /// uses that image, instead of creating and uploading a new one (texture_cache.cpp).
    PartialHeightViews = 1ull << 58,
    /// With stale readbacks: an image upload or free waits only for pending GPU-to-RAM copies
    /// that share bytes with the image, not just a 4 KB page (texture_cache.cpp).
    ExactReadbackWaits = 1ull << 59,
    /// On-demand pipeline startup reads saved shader permutations from the store instead of
    /// translating them again, and skips rewriting saved pipeline keys (vk_pipeline_cache.cpp).
    DiskShaders = 1ull << 60,
    /// Pipeline binaries are stored once each in pipeline-binaries/shared, the per-pipeline
    /// files hold their keys only; old files are converted at start (vk_pipeline_serialization).
    SharedBinaries = 1ull << 61,
    /// Off by default (bit set: on): stage B records direct draws through a second rasterizer
    /// into block streams spliced in order (parallel recording, P1;
    /// docs/plans/2026-11-parallel-recording-spec.md).
    ParallelBlocks = 1ull << 62,
    /// A readback query outside the span of every pending GPU-to-RAM copy returns without the
    /// readback mutex (spartanport_readback_bounds.h).
    ReadbackBounds = 1ull << 30,
    /// Bit set: on. Native passes: the
    /// engine hooks mark their draws (src/native_mesh_hook.h) and stage A draws them natively.
    NativeMesh = 1ull << 31,
    /// A guest MSAA image counts as up to date despite Dirty (RefreshImage never uploads it), so
    /// texture sets holding it hit their memo (spartanport_image_state.h).
    MsaaDirtyIgnored = 1ull << 63,
    // Bits 20-29 are used as raw debug toggles by the camera/object motion and the upscaler.
};
inline bool Disabled(std::uint64_t bit) {
    return (__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & bit) != 0;
}
} // namespace SpartanToggle

namespace SpartanStats {
/// Guest writes caught by page protection, and pages currently left unprotected as hot.
inline std::atomic<std::uint64_t> tracker_faults{0};
inline std::atomic<std::int64_t> hot_pages{0};
/// Stall diagnostics (SPARTAN_FRAME_STATS): per-frame deltas printed for frames over 40 ms.
inline std::atomic<std::uint64_t> images_registered{0};
inline std::atomic<std::uint64_t> image_upload_bytes{0};
inline std::atomic<std::uint64_t> buffer_upload_bytes{0};
inline std::atomic<int> gpu_thread_clock{-1}; ///< clockid_t of the GPU command thread
inline std::atomic<unsigned long> gpu_thread_id{0}; ///< Windows thread id of the GPU command thread
/// A counter one thread writes on every draw, alone on its cache line: `draws` shared one with
/// `enabled`, which the recording threads read on every draw and fetched from this core each time.
struct alignas(64) DrawCounter : std::atomic<std::uint64_t> {
    using atomic::atomic;
    /// By the only thread that writes it: no locked instruction.
    void Step() {
        store(load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
};
inline DrawCounter draws{0}; ///< written by the GPU command thread only
inline std::atomic<std::uint64_t> dispatches{0}, submissions{0};
/// Native coverage (SPARTAN_FRAME_STATS): guest indirect draws and dispatches (draws and
/// dispatches above count the direct ones), and where the recording thread recorded them. The
/// recording threads' counters sit on their own cache line, away from `draws`, which the GPU
/// command thread counts on every draw.
inline std::atomic<std::uint64_t> indirect_draws{0}, indirect_dispatches{0};
struct alignas(64) Coverage {
    std::atomic<std::uint64_t> draws_native{0}, draws_emulated{0}, dispatches_recorded{0},
        dispatches_native{0}, image_copies{0}, readbacks{0};
};
inline Coverage coverage;
/// Always counted: the renderer shown to the player comes from it (spartanport_renderer_state.h).
/// One thread at a time (the recording thread, or the GPU command thread with nothing queued for
/// it), so without a locked instruction per draw.
inline void CountNativeDraw() {
    coverage.draws_native.store(coverage.draws_native.load(std::memory_order_relaxed) + 1,
                                std::memory_order_relaxed);
}
/// Frames the GPU command thread has started (display pass), for per-frame diagnostics.
inline std::atomic<std::uint64_t> gpu_frames{0};
/// Wall time spent in operations suspected of stalls (ns, all threads).
inline std::atomic<std::uint64_t> t_resident{0}, t_protect{0}, t_image_create{0}, t_refresh{0},
    t_staging{0}, t_host_wait{0}, t_copy{0}, copy_bytes{0}, t_read_faults{0}, read_faults{0},
    t_write_faults{0}, t_copy_cpu{0}, copy_sys_us{0}, copy_minflt{0}, t_gc{0}, t_readback_wait{0};
/// Diagnostics are collected only with SPARTAN_FRAME_STATS=1.
inline const bool enabled = [] {
    const char* env = std::getenv("SPARTAN_FRAME_STATS");
    return env && env[0] == '1';
}();
/// Who asks for the image copy about to be recorded on this thread (a static string, taken by
/// the copy's report): the guest (a resolve, a copy) or the emulation's texture cache.
inline thread_local const char* copy_origin = nullptr;
/// One more, only while diagnostics are collected.
inline void Count(std::atomic<std::uint64_t>& counter) {
    if (enabled) {
        counter.fetch_add(1, std::memory_order_relaxed);
    }
}
struct Timer {
    std::atomic<std::uint64_t>& total;
    std::chrono::steady_clock::time_point start =
        enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    ~Timer() {
        if (!enabled) {
            return;
        }
        total.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count(),
                        std::memory_order_relaxed);
    }
};
/// Wall time the GPU command thread waited for guest submissions (ns).
inline std::atomic<std::uint64_t> gpu_idle_ns{0};
/// Draws recorded into the reduced scene targets, and draws after the scene started.
inline std::atomic<std::uint64_t> reduced_draws{0}, scene_draws{0};
/// Wall time spent blocked in the scheduler (ns): waiting for the recording thread to drain,
/// for host copies before a submission or fence, and for GPU ticks.
inline std::atomic<std::uint64_t> sync_recording_ns{0}, host_copies_wait_ns{0}, tick_wait_ns{0},
    copy_threads_wait_ns{0}, host_copy_waits{0};
struct WaitTimer {
    std::atomic<std::uint64_t>& total;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~WaitTimer() {
        total.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - start).count(),
                        std::memory_order_relaxed);
    }
};
/// GPU thread rusage, refreshed after each graphics submission.
inline std::atomic<std::uint64_t> gpu_sys_us{0}, gpu_user_us{0}, gpu_invol_switches{0},
    gpu_vol_switches{0}, gpu_minor_faults{0};
/// Protection faults (signals) taken by the GPU thread itself.
inline std::atomic<std::uint64_t> gpu_signal_faults{0};
/// Protection changes: calls and pages, those removing write access (TLB shootdowns) apart.
inline std::atomic<std::uint64_t> protect_calls{0}, protect_pages{0}, protect_revoke_calls{0},
    protect_revoke_pages{0};
} // namespace SpartanStats
