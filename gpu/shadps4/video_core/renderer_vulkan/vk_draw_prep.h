// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: speculative draw preparation on worker threads (docs/parallel_gpu.md, steps 1-2).
//
// Every submitted graphics command buffer is copied. A scanner thread replays the register
// writes of the whole stream in order (ApplyGraphicsRegisterPacket, the same code the GPU
// thread runs) and records, per buffer, its starting checksum and a delta of the register
// blocks it wrote. Any number of workers (one per spare hardware thread) claim the nearest
// buffers ahead of the GPU thread, reach their starting state by applying deltas, and select
// the graphics pipeline and resource sharps of each direct draw. All helpers run as
// SCHED_IDLE: they only use idle cores. The GPU thread uses a prepared draw only when the
// running register checksums match and the flattened user data it computes itself equals the
// worker's; otherwise it takes the regular path. Workers never create or compile anything.

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "common/types.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"

namespace Vulkan {

struct PreparedStage {
    const Program* program;
    u64 hash;
    Shader::HwStage hw_stage;
    VAddr pgm_base;
    const u32* flat; ///< flattened user data the worker computed, owned by the submission
    u32 flat_size;
    // Resource sharps read from `flat` in the order of the program's resource lists, and the
    // texture description hash of each image (docs/parallel_gpu.md, step 2). Valid for the
    // GPU thread exactly when `flat` matched: sharps depend on nothing else.
    const AmdGpu::Image* image_sharps;
    const u64* image_hashes;
    const AmdGpu::Sampler* sampler_sharps;
    const AmdGpu::Buffer* buffer_sharps;
    u32 num_images, num_samplers, num_buffers;
    u64 images_hash, samplers_hash; ///< SharpsHash of the T#s and of the S#s
};

/// Key of a stage's T#s or S#s, for the sets Rasterizer::BindMaterial keeps per stage. It stands for
/// their bytes there, so every step mixes the high bits back down.
template <typename Sharp>
u64 SharpsHash(const Sharp* sharps, u32 count) {
    u64 hash = 0x9e3779b97f4a7c15ull;
    for (u32 i = 0; i < count; ++i) {
        u64 words[sizeof(Sharp) / sizeof(u64)];
        std::memcpy(words, &sharps[i], sizeof(words));
        for (const u64 word : words) {
            hash = (hash ^ word) * 0xbf58476d1ce4e5b9ull;
            hash ^= hash >> 32;
        }
    }
    return hash;
}

/// Key of Rasterizer's texture description cache for a T# bound through `res`.
inline u64 ImageDescHash(const AmdGpu::Image& sharp, const Shader::ImageResource& res) {
    std::array<u64, 4> key;
    std::memcpy(key.data(), &sharp, sizeof(key));
    const u32 flags = u32(res.is_written) | u32(res.is_depth) << 1 | u32(res.is_array) << 2;
    u64 hash = flags * 0x9E3779B97F4A7C15ull;
    for (const u64 word : key) {
        hash = (hash ^ word) * 0xFF51AFD7ED558CCDull;
        hash ^= hash >> 32;
    }
    return hash;
}

/// Vertex inputs of a draw (the dynamic vertex input path): the attribute and binding
/// descriptions, the V# of each stream, and the stream memory merged into ranges.
struct PreparedVertexInputs {
    struct Range {
        VAddr base, end;
    };
    const vk::VertexInputAttributeDescription2EXT* attributes;
    const vk::VertexInputBindingDescription2EXT* bindings;
    const AmdGpu::Buffer* buffers;
    const u8* range_index; ///< per stream with memory: its entry in `ranges`
    const Range* ranges;
    u32 count, num_ranges;
    u64 buffers_hash; ///< XXH3 of `buffers` (object motion stream identity)
    bool valid;
};

struct PreparedDraw {
    /// Native: not prepared, the native renderer draws it without the translated pipeline.
    enum : u32 { Pending = 0, Ready = 1, Unavailable = 2, Native = 3 };
    std::atomic<u32> state{Pending};
    u64 reg_checksum{};
    GraphicsPipelineKey key{};
    u64 key_hash{};
    u32 num_stages{};
    std::array<PreparedStage, MaxShaderStages> stages{};
    PreparedVertexInputs vertex{};
};

class DrawPreparation {
public:
    explicit DrawPreparation(PipelineCache& pipeline_cache);
    ~DrawPreparation();

    DrawPreparation(const DrawPreparation&) = delete;
    DrawPreparation& operator=(const DrawPreparation&) = delete;

    [[nodiscard]] bool Enabled() const noexcept {
        return worker_count != 0;
    }

    /// spartanport: true on a draw-preparation worker thread (read by the guest fault handler).
    [[nodiscard]] static bool OnWorkerThread() noexcept;

    struct Submission;
    /// Game submit thread, outside the queue lock: a top-level graphics command buffer. Null when
    /// disabled.
    std::shared_ptr<Submission> Build(std::span<const u32> commands);
    /// Game submit thread, under the queue lock: hands it to the workers in submission order.
    void Enqueue(u64 seq, std::shared_ptr<Submission> submission);
    /// Game submit thread, at the end of a frame: wakes the scanner for what Enqueue left waiting.
    void Flush();

    /// GPU thread: brackets the processing of submission `seq`. The first call hands the
    /// workers the exact registers they start replaying from, and Liverpool::gfx_state.
    /// `submission`: what Build returned for it. Never waits for a helper: they run at idle
    /// priority, and one paused with the lock held cost this thread 9 % of the frames.
    void BeginSubmission(std::shared_ptr<void> submission, u64 seq, const AmdGpu::Regs& regs,
                         u64 state);
    /// GPU thread: the current submission reduced to what is left to do, null when it has to be
    /// decoded (not scanned in time).
    const AmdGpu::PacketSteps* Steps(size_t size) const;
    void EndSubmission();

    /// GPU thread: the prepared state for the next direct draw of the current submission.
    /// `state`: Liverpool::gfx_state.
    const PreparedDraw* NextDraw(u64 state);

    /// GPU thread: counts whether a prepared draw was used; prints every 5 s (SPARTAN_FRAME_STATS).
    void Count(bool used);

    /// GPU thread: the native renderer drew this depth or velocity kind (SPARTAN_DEPTH_*,
    /// SPARTAN_NATIVE_VELOCITY) by itself: the workers leave its next draws alone.
    void NativeDrawn(u32 kind) noexcept {
        const u32 kinds = native_kinds.load(std::memory_order_relaxed);
        if (!(kinds & (1u << kind))) {
            native_kinds.store(kinds | (1u << kind), std::memory_order_relaxed);
        }
    }
    /// GPU thread: a draw takes the translated pipeline. One the workers had left alone means that
    /// the native renderer stopped drawing its kind: they prepare all of them again.
    void Translated(const PreparedDraw& draw) noexcept {
        if (draw.state.load(std::memory_order_relaxed) == PreparedDraw::Native) {
            native_kinds.store(0, std::memory_order_relaxed);
        }
    }

    struct Submission {
        u64 seq{};
        std::span<const u32> guest; ///< the game's own buffer, free once the GPU thread is past it
        /// Copied by whoever scans it, or by the GPU thread when it gets there first (TakeCopy):
        /// the game's thread spent 12 % of its time on it.
        enum : u32 { Waiting, Copying, Copied };
        std::atomic<u32> copy_state{Waiting};
        std::unique_ptr<u32[]> copy, late_copy; ///< the scanner's, the GPU thread's
        /// The GPU thread, before it reads the buffer. Does not wait for a scanner that is paused
        /// halfway: makes its own copy.
        void KeepCopy();
        /// The scanner: `commands` from here on.
        void TakeCopy();
        std::span<const u32> commands;
        std::unique_ptr<PreparedDraw[]> draws; ///< from the claiming worker, see `draws_ready`
        u32 num_draws{};                       ///< from the scan, before `scanned`
        std::vector<std::unique_ptr<u32[]>> flat_chunks; ///< from the claiming worker
        u64 end_checksum{};                    ///< from the scan
        AmdGpu::RegDelta delta;                ///< from the scan: registers written
        AmdGpu::PacketSteps steps;             ///< from the scan
        u64 start_state{};                     ///< from the claiming worker, before `draws_ready`
        bool scan_claimed = false;             ///< under `mutex`
        std::atomic<bool> scanned{false};
        std::atomic<bool> claimed{false};
        std::atomic<bool> draws_ready{false};
        std::shared_ptr<Submission> self; ///< keeps it alive on the incoming list
        Submission* next{};               ///< the one sent before it on the incoming list
        std::atomic<bool> gpu_done{false};
    };

private:
    struct ScanRoom;
    static void Scan(Submission& submission, ScanRoom& room);
    std::shared_ptr<Submission> ClaimScan();
    void ScannerLoop(std::stop_token stop);
    void WorkerLoop(std::stop_token stop, u32 index);
    std::vector<std::shared_ptr<const void>> Collect();
    void TakeIncoming();
    void WakeScanner();

    PipelineCache& pipeline_cache;
    u64 baseline_seq{};
    /// State at the start of the oldest queued buffer (`tail_seq`): a worker whose position
    /// was collected restarts from here. Guarded by `mutex`.
    std::unique_ptr<AmdGpu::Regs> tail_regs;
    u64 tail_seq{};
    u64 tail_state{}; ///< Liverpool::gfx_state at `tail_seq`
    u64 tail_epoch{}; ///< moves when the tail is taken from the GPU thread: older positions are void
    u64 rebases = 0;  ///< how often it was (SPARTAN_FRAME_STATS)
    bool baseline_ready{}; ///< guarded by `mutex`
    std::mutex mutex;
    /// Bumped to wake the scanner: submissions queued, the end.
    std::atomic<u32> scan_signal{0};
    /// Sent and not yet in `submissions`, newest first. The game's thread only pushes here: under
    /// `mutex` it waited for helpers of idle priority that were paused holding it.
    std::atomic<Submission*> incoming{nullptr};
    u32 unsignaled = 0; ///< game submit thread: pushed since the scanner was last woken
    std::condition_variable_any cv;      ///< the workers: submissions to scan or scanned, a new tail
    u32 idle_workers = 0;                ///< waiting on `cv`; under `mutex`
    std::deque<std::shared_ptr<Submission>> submissions; ///< ordered by seq
    std::atomic<u64> gpu_seq{0};
    std::atomic<u32> native_kinds{0}; ///< bit per kind the native renderer draws; GPU thread writes
    std::shared_ptr<Submission> current;

public:
    /// spartanport: the current submission (prepared draws), for the draw recording thread to keep
    /// it alive while it still records its draws.
    [[nodiscard]] std::shared_ptr<const void> KeepCurrent() const {
        return current;
    }
    /// spartanport: GPU thread: lets go of a kept submission; a worker frees it.
    void Discard(std::shared_ptr<const void> kept) {
        if (!kept) {
            return; // preparation off: no worker to free anything
        }
        kept_back.push_back(std::move(kept));
        if (std::unique_lock lk{discarded_mutex, std::try_to_lock}; lk) {
            std::ranges::move(kept_back, std::back_inserter(discarded));
            kept_back.clear();
        }
    }

private:
    std::mutex discarded_mutex;
    std::vector<std::shared_ptr<const void>> discarded;
    std::vector<std::shared_ptr<const void>> kept_back; ///< GPU thread: not yet in `discarded`
    u32 current_draw = 0;
    u64 used = 0, unused = 0;
    u32 worker_count = 0; ///< fixed before the worker threads start
    std::jthread scanner;
    std::vector<std::jthread> workers;
};

} // namespace Vulkan
