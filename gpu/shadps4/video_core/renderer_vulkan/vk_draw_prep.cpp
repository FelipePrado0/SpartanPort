// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: speculative draw preparation on worker threads (see vk_draw_prep.h).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "spartanport_guest_memory.h"
#include "spartanport_native_queue.h"
#include "spartanport_threads.h"
#include "spartanport_toggles.h"
#include "common/thread.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderer_vulkan/vk_draw_prep.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include <xxhash.h>

namespace Vulkan {

namespace {

bool IsDirectDraw(AmdGpu::PM4ItOpcode opcode) {
    using AmdGpu::PM4ItOpcode;
    return opcode == PM4ItOpcode::DrawIndex2 || opcode == PM4ItOpcode::DrawIndexOffset2 ||
           opcode == PM4ItOpcode::DrawIndexAuto;
}

/// Walks the type-3 packets of a command buffer (type-2 padding skipped).
template <typename Func>
size_t ForEachPacket(std::span<const u32> commands, Func&& func) {
    size_t at = 0;
    while (at < commands.size()) {
        const auto* header = reinterpret_cast<const AmdGpu::PM4Header*>(commands.data() + at);
        if (header->type == 2) {
            ++at;
            continue;
        }
        if (header->type != 3) {
            break;
        }
        const size_t words = header->type3.NumWords() + 1;
        if (at + words > commands.size()) {
            break;
        }
        func(header);
        at += words;
    }
    return at;
}

u32 DefaultWorkerCount() {
    if (const char* env = std::getenv("SPARTAN_PREP_WORKERS")) {
        return static_cast<u32>(std::clamp(std::atoi(env), 0, 16));
    }
    // A quarter of the hardware threads: idle priority does not make them free, they share
    // cores and caches with the game and GPU threads. On 12 threads, 3 beat 6 by 3.2% FPS.
    return std::clamp<u32>(SpartanThreads::Available() / 4, 1, 8);
}

/// The depth or velocity kind of a draw's shader pair (Rasterizer::NativeDepthKind makes the final
/// choice), or 0. A kind with bones has the pair of the one without.
u32 NativePairKind(const AmdGpu::Regs& regs) {
    const auto written = [&](u32 cb) {
        return regs.color_buffers[cb] && regs.color_target_mask.GetMask(cb);
    };
    for (u32 cb = 1; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        if (written(cb)) {
            return 0;
        }
    }
    const auto* ps = regs.ProgramForStage(0);
    const auto* vs = regs.ProgramForStage(1);
    if (!ps || !vs || !ps->Address<u32*>() || !vs->Address<u32*>()) {
        return 0;
    }
    const u64 ps_hash = AmdGpu::SearchBinaryInfo(ps->Address<u32*>()).shader_hash;
    const u64 vs_hash = AmdGpu::SearchBinaryInfo(vs->Address<u32*>()).shader_hash;
    if (written(0)) {
        return spartanport_native_velocity_pair(ps_hash, vs_hash) ? u32(SPARTAN_NATIVE_VELOCITY) : 0u;
    }
    return spartanport_native_depth_kind(ps_hash, vs_hash);
}

/// Flattened user data of one submission: chunks never move, so the GPU thread can read a
/// prepared draw's data while the worker keeps appending.
struct FlatArena {
    static constexpr size_t ChunkWords = 16 * 1024;
    std::vector<std::unique_ptr<u32[]>> chunks;
    size_t used = ChunkWords;

    const u32* Append(const std::vector<u32>& data) {
        return AppendArray(data.data(), data.size());
    }

    /// Trivially copyable elements, 8-byte aligned (sharps hold u64 bit fields).
    template <typename T>
    const T* AppendArray(const T* data, size_t count) {
        static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= 8);
        const size_t words = (count * sizeof(T) + sizeof(u32) - 1) / sizeof(u32);
        used = (used + 1) & ~size_t(1);
        if (chunks.empty() || words > ChunkWords - std::min(used, ChunkWords)) {
            chunks.push_back(std::make_unique<u32[]>(std::max(ChunkWords, words)));
            used = 0;
        }
        u32* dst = chunks.back().get() + used;
        if (count) {
            std::memcpy(dst, data, count * sizeof(T));
        }
        used += words;
        return reinterpret_cast<const T*>(dst);
    }
};

/// The GPU thread copies the small constant buffers into its ring a little later; the game wrote
/// them on another core. Prefetching them here (a prefetch never faults) moves them into the shared
/// cache, so that copy reads from it.
void PrefetchConstants(const AmdGpu::Buffer& sharp) {
    if (!sharp.base_address || sharp.GetSize() > 65536) {
        return;
    }
    const auto* line = reinterpret_cast<const char*>(sharp.base_address & ~VAddr{63});
    const auto* end = reinterpret_cast<const char*>(sharp.base_address + sharp.GetSize());
    for (; line < end; line += 64) {
        __builtin_prefetch(line, 0, 1);
    }
}

/// Reads the stage's resource sharps from the worker's flattened user data, so the GPU thread
/// only binds them (the sharp fetches and texture-description hashing were ~7% of it).
void PrepareResources(const Shader::Info& info, PreparedStage& stage, FlatArena& arena) {
    thread_local std::vector<AmdGpu::Image> images;
    thread_local std::vector<u64> hashes;
    thread_local std::vector<AmdGpu::Sampler> samplers;
    thread_local std::vector<AmdGpu::Buffer> buffers;
    images.clear();
    hashes.clear();
    samplers.clear();
    buffers.clear();
    for (const auto& res : info.images) {
        images.push_back(res.GetSharp(info));
        hashes.push_back(ImageDescHash(images.back(), res));
    }
    for (const auto& res : info.samplers) {
        samplers.push_back(res.GetSharp(info));
    }
    for (const auto& res : info.buffers) {
        buffers.push_back(res.IsSpecial() ? AmdGpu::Buffer::Null() : res.GetSharp(info));
        if (!res.IsSpecial() && !res.is_written) {
            PrefetchConstants(buffers.back());
        }
    }
    stage.image_sharps = arena.AppendArray(images.data(), images.size());
    stage.image_hashes = arena.AppendArray(hashes.data(), hashes.size());
    stage.sampler_sharps = arena.AppendArray(samplers.data(), samplers.size());
    stage.buffer_sharps = arena.AppendArray(buffers.data(), buffers.size());
    stage.num_images = static_cast<u32>(images.size());
    stage.num_samplers = static_cast<u32>(samplers.size());
    stage.num_buffers = static_cast<u32>(buffers.size());
    stage.images_hash = SharpsHash(images.data(), stage.num_images);
    stage.samplers_hash = SharpsHash(samplers.data(), stage.num_samplers);
}

/// Rasterizer::BindVertexBuffers' pure part (GraphicsPipeline::GetVertexInputs for the dynamic
/// vertex input path, and the merge of the stream memory into ranges).
void PrepareVertexInputs(const Shader::Info& vs, const Shader::Gcn::FetchShaderData& fetch,
                         const AmdGpu::Regs& regs, PreparedVertexInputs& out, FlatArena& arena) {
    using InstanceIdType = Shader::Gcn::VertexAttribute::InstanceIdType;
    thread_local std::vector<vk::VertexInputAttributeDescription2EXT> attributes;
    thread_local std::vector<vk::VertexInputBindingDescription2EXT> bindings;
    thread_local std::vector<AmdGpu::Buffer> buffers;
    thread_local std::vector<PreparedVertexInputs::Range> ranges, merged;
    thread_local std::vector<u8> range_index;
    attributes.clear();
    bindings.clear();
    buffers.clear();
    ranges.clear();
    merged.clear();
    range_index.clear();
    for (const auto& attrib : fetch.attributes) {
        const auto step_rate = attrib.GetStepRate();
        const auto buffer = attrib.GetSharp(vs);
        // The V# may come from user data the guest is still writing: an unknown format leaves
        // the inputs to the GPU thread, which reads them once the draw is submitted (the
        // assertion in SurfaceFormat stopped the process here).
        const vk::Format format =
            LiverpoolToVK::TrySurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
        if (format == vk::Format::eUndefined &&
            buffer.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid) {
            out.valid = false;
            return;
        }
        attributes.push_back({
            .location = attrib.semantic,
            .binding = attrib.semantic,
            .format = format,
            .offset = 0,
        });
        bindings.push_back({
            .binding = attrib.semantic,
            .stride = buffer.GetStride(),
            .inputRate = step_rate == InstanceIdType::None ? vk::VertexInputRate::eVertex
                                                           : vk::VertexInputRate::eInstance,
            .divisor = step_rate == InstanceIdType::OverStepRate0 ? regs.vgt_instance_step_rate_0
                       : step_rate == InstanceIdType::OverStepRate1
                           ? regs.vgt_instance_step_rate_1
                           : 1u,
        });
        buffers.push_back(buffer);
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            ranges.push_back({buffer.base_address, buffer.base_address + buffer.GetSize()});
        }
    }
    std::ranges::sort(ranges, {}, &PreparedVertexInputs::Range::base);
    for (const auto& range : ranges) {
        if (merged.empty() || merged.back().end < range.base) {
            merged.push_back(range);
        } else {
            merged.back().end = std::max(merged.back().end, range.end);
        }
    }
    for (const auto& buffer : buffers) {
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            const auto it = std::ranges::find_if(merged, [&](const auto& range) {
                return buffer.base_address >= range.base && buffer.base_address < range.end;
            });
            range_index.push_back(static_cast<u8>(it - merged.begin()));
        }
    }
    out.attributes = arena.AppendArray(attributes.data(), attributes.size());
    out.bindings = arena.AppendArray(bindings.data(), bindings.size());
    out.buffers = arena.AppendArray(buffers.data(), buffers.size());
    out.range_index = arena.AppendArray(range_index.data(), range_index.size());
    out.ranges = arena.AppendArray(merged.data(), merged.size());
    out.count = static_cast<u32>(attributes.size());
    out.num_ranges = static_cast<u32>(merged.size());
    out.buffers_hash =
        buffers.empty() ? 0 : XXH3_64bits(buffers.data(), buffers.size() * sizeof(AmdGpu::Buffer));
    out.valid = true;
}

} // namespace

DrawPreparation::DrawPreparation(PipelineCache& pipeline_cache_)
    : pipeline_cache{pipeline_cache_} {
    worker_count = DefaultWorkerCount();
    if (worker_count) {
        scanner = std::jthread([this](std::stop_token stop) { ScannerLoop(stop); });
    }
    for (u32 i = 0; i < worker_count; ++i) {
        workers.emplace_back([this, i](std::stop_token stop) { WorkerLoop(stop, i); });
    }
    std::printf("GPU: draw preparation workers: %u (+1 scanner, %u hardware threads)\n",
                worker_count, SpartanThreads::Available());
}

DrawPreparation::~DrawPreparation() {
    for (auto& worker : workers) {
        worker.request_stop();
    }
    if (scanner.joinable()) {
        scanner.request_stop();
    }
    WakeScanner();
    cv.notify_all();
    workers.clear();
    scanner = {};
    TakeIncoming(); // breaks the self references of what was never taken
}

std::shared_ptr<DrawPreparation::Submission> DrawPreparation::Build(
    std::span<const u32> commands) {
    if (!Enabled()) {
        return {};
    }
    auto submission = std::make_shared<Submission>();
    submission->guest = commands;
    return submission;
}

void DrawPreparation::Submission::KeepCopy() {
    if (copy_state.load(std::memory_order_acquire) == Copied) {
        return;
    }
    late_copy = std::make_unique_for_overwrite<u32[]>(guest.size());
    std::memcpy(late_copy.get(), guest.data(), guest.size_bytes());
    // The scanner takes this one unless its own was whole in time.
    copy_state.store(Copied, std::memory_order_release);
}

void DrawPreparation::Submission::TakeCopy() {
    u32 state = Waiting;
    if (copy_state.compare_exchange_strong(state, Copying, std::memory_order_acq_rel)) {
        copy = std::make_unique_for_overwrite<u32[]>(guest.size());
        // Guarded: the game may free the buffer when the GPU thread made its own copy meanwhile.
        const bool read = SpartanGuest::Read(copy.get(), reinterpret_cast<std::uintptr_t>(guest.data()),
                                             guest.size_bytes());
        state = Copying;
        if (copy_state.compare_exchange_strong(state, Copied, std::memory_order_acq_rel)) {
            commands = {copy.get(), read ? guest.size() : 0};
            return;
        }
    }
    commands = {late_copy.get(), guest.size()};
}

void DrawPreparation::WakeScanner() {
    scan_signal.fetch_add(1, std::memory_order_release);
    scan_signal.notify_one();
}

void DrawPreparation::Flush() {
    if (std::exchange(unsignaled, 0)) {
        WakeScanner();
    }
}

// Under `mutex`: moves the sent submissions to the queue, in the order they were sent.
void DrawPreparation::TakeIncoming() {
    Submission* newest = incoming.exchange(nullptr, std::memory_order_acquire);
    const size_t first = submissions.size();
    while (newest) {
        Submission* const older = newest->next;
        submissions.push_back(std::move(newest->self));
        newest = older;
    }
    std::reverse(submissions.begin() + first, submissions.end());
}

void DrawPreparation::Enqueue(u64 seq, std::shared_ptr<Submission> submission) {
    if (!submission) {
        return;
    }
    submission->seq = seq;
    Submission* const sent = submission.get();
    sent->next = incoming.load(std::memory_order_relaxed);
    sent->self = std::move(submission);
    while (!incoming.compare_exchange_weak(sent->next, sent, std::memory_order_release,
                                           std::memory_order_relaxed)) {
    }
    // Only the scanner acts on it: waking the workers too made them fight for the lock. A wake
    // is a system call on the game's thread and a frame sends ~80 buffers: one wake for a few.
    constexpr u32 SubmissionsPerWake = 4;
    if (++unsignaled >= SubmissionsPerWake) {
        Flush();
    }
}

void DrawPreparation::BeginSubmission(std::shared_ptr<void> submission, u64 seq,
                                      const AmdGpu::Regs& regs, u64 state) {
    current_draw = 0;
    current = std::static_pointer_cast<Submission>(std::move(submission));
    if (!current) {
        return;
    }
    gpu_seq.store(seq, std::memory_order_release);
    current->KeepCopy();
    std::unique_lock lk{mutex, std::defer_lock};
    if (!baseline_ready) { // written by this thread only
        lk.lock();
    } else if (!lk.try_lock()) {
        return; // the next submission looks at the helpers' state again
    }
    // Idle helpers can starve on a busy CPU. Rather than queueing without bound, restart them
    // from the GPU thread's own state (one register copy) once the scans lag. Also when a buffer
    // left other registers than its scan told (Liverpool::PacketUse::Decode, a compute queue).
    constexpr u64 MaxScanLag = 64;
    const bool lagging = !submissions.empty() && seq > tail_seq + MaxScanLag &&
                         submissions.front()->seq < seq && !submissions.front()->scanned.load();
    if (!baseline_ready || lagging || (seq == tail_seq && state != tail_state)) {
        if (!baseline_ready) {
            tail_regs = std::make_unique<AmdGpu::Regs>(regs);
            baseline_seq = seq;
            baseline_ready = true;
        } else {
            *tail_regs = regs;
            ++rebases;
        }
        tail_seq = seq;
        tail_state = state;
        ++tail_epoch;
        while (!submissions.empty() && submissions.front()->seq < seq) {
            submissions.pop_front();
        }
        cv.notify_all();
    }
}

void DrawPreparation::EndSubmission() {
    if (current) {
        current->gpu_done.store(true, std::memory_order_release);
        Discard(std::move(current)); // a worker frees it
    }
}

const AmdGpu::PacketSteps* DrawPreparation::Steps(size_t size) const {
    const bool usable = current && current->scanned.load(std::memory_order_acquire) &&
                        !current->steps.steps.empty() && current->commands.size() == size;
    return usable ? &current->steps : nullptr;
}

const PreparedDraw* DrawPreparation::NextDraw(u64 state) {
    // Counted even before a worker has made room for the draws: it can do so halfway through.
    const u32 index = current_draw++;
    if (!current || !current->draws_ready.load(std::memory_order_acquire) ||
        index >= current->num_draws || current->start_state != state) {
        return nullptr;
    }
    const PreparedDraw* draw = &current->draws[index];
    if (SpartanToggle::Disabled(SpartanToggle::DrawPreparation)) {
        return nullptr;
    }
    return draw;
}

// Under `mutex`: takes the submissions the GPU thread is done with off the queue, for the caller to
// free without the lock.
std::vector<std::shared_ptr<const void>> DrawPreparation::Collect() {
    std::vector<std::shared_ptr<const void>> done;
    while (!submissions.empty()) {
        const auto& front = submissions.front();
        if (!baseline_ready || !front->gpu_done.load(std::memory_order_acquire)) {
            break;
        }
        if (front->seq >= baseline_seq) {
            // Its delta moves the restart state to the start of the next buffer.
            if (!front->scanned.load(std::memory_order_acquire)) {
                break;
            }
            front->delta.Apply(*tail_regs);
            tail_seq = front->seq + 1;
            tail_state = AmdGpu::Liverpool::NextState(tail_state, front->end_checksum);
        }
        done.push_back(std::move(submissions.front()));
        submissions.pop_front();
    }
    return done;
}

/// What a thread keeps from one scan to the next.
struct DrawPreparation::ScanRoom {
    AmdGpu::Regs regs{}; ///< only what the buffer has written so far is meaningful
    AmdGpu::RegWrites all, since_step;
    AmdGpu::PacketSteps steps;
};

// Reduces a buffer to its steps and its delta. It uses nothing from the buffers before it, so the
// helpers scan several at once: a frame's buffers arrive together, and one thread alone was
// hardly faster than the GPU thread right behind it.
void DrawPreparation::Scan(Submission& submission, ScanRoom& room) {
    using AmdGpu::Liverpool;
    submission.TakeCopy();
    const auto commands = submission.commands;
    auto& [regs, all, since_step, steps] = room;
    all.Clear();
    since_step.Clear();
    steps.Clear();
    u64 checksum = 0;
    u32 draws = 0;
    bool stepped = true;
    size_t jump_to = 0; ///< the GPU thread jumps from an engine record to its draw
    Liverpool::EngineRecordWalk walk;
    const size_t end = ForEachPacket(commands, [&](const AmdGpu::PM4Header* header) {
        const size_t at = reinterpret_cast<const u32*>(header) - commands.data();
        if (at < jump_to) {
            return;
        }
        Liverpool::ApplyGraphicsPacket(walk, regs, header, checksum, &since_step);
        const u32 jump =
            Liverpool::RecordJump(commands.subspan(at), std::exchange(walk.skip, 0));
        jump_to = at + jump;
        draws += IsDirectDraw(header->type3.opcode);
        const auto use = Liverpool::UseOf(header);
        stepped &= use != Liverpool::PacketUse::Decode;
        if (use == Liverpool::PacketUse::Registers) {
            return;
        }
        const bool act = use != Liverpool::PacketUse::Carry;
        const auto* words = reinterpret_cast<const u32*>(header + 1);
        const bool mesh = header->type3.opcode == AmdGpu::PM4ItOpcode::Nop &&
                          header->type3.NumWords() >= 3 && words[0] == SPARTAN_NMESH_BEGIN_MAGIC;
        steps.Add(at, checksum, regs, act ? &since_step : nullptr, jump != 0,
                  mesh ? words[1] | u64(words[2]) << 32 : 0);
        if (act) {
            all.Add(since_step);
            since_step.Clear();
        }
    });
    Liverpool::EndGraphicsWalk(walk, regs, checksum, &since_step);
    steps.Add(end, checksum, regs, &since_step, false);
    all.Add(since_step);
    if (stepped && end == commands.size()) {
        submission.steps.Assign(steps);
    }
    submission.num_draws = draws;
    submission.delta.Capture(regs, all);
    submission.end_checksum = checksum;
}

// Under `mutex`: the oldest buffer nobody has scanned, for the caller to scan.
std::shared_ptr<DrawPreparation::Submission> DrawPreparation::ClaimScan() {
    for (const auto& submission : submissions) {
        if (!submission->scan_claimed) {
            submission->scan_claimed = true;
            return submission;
        }
    }
    return {};
}

void DrawPreparation::ScannerLoop(std::stop_token stop) {
    Common::SetCurrentThreadName("spartanport:DrawScan");
    SpartanThreads::MakeBackground();
    const auto room = std::make_unique<ScanRoom>();
    while (!stop.stop_requested()) {
        // Read before the look: a wake after it makes the wait return at once.
        const u32 seen = scan_signal.load(std::memory_order_acquire);
        std::shared_ptr<Submission> submission;
        std::vector<std::shared_ptr<const void>> done;
        bool wake = false;
        {
            std::scoped_lock lk{mutex};
            TakeIncoming();
            done = Collect();
            submission = ClaimScan();
            wake = submission && idle_workers;
        }
        done.clear();
        if (!submission) {
            scan_signal.wait(seen, std::memory_order_acquire);
            continue;
        }
        if (wake) {
            cv.notify_one(); // there may be more to scan
        }
        Scan(*submission, *room);
        {
            std::scoped_lock lk{mutex};
            submission->scanned.store(true, std::memory_order_release);
            wake = idle_workers;
        }
        if (wake) {
            cv.notify_one(); // one more to claim; a busy worker looks again before it waits
        }
    }
}

namespace {
thread_local bool on_worker_thread = false;
} // namespace

bool DrawPreparation::OnWorkerThread() noexcept {
    return on_worker_thread;
}

void DrawPreparation::WorkerLoop(std::stop_token stop, u32 index) {
    on_worker_thread = true;
    Common::SetCurrentThreadName(("spartanport:DrawPrep" + std::to_string(index)).c_str());
    SpartanThreads::MakeBackground();
    auto regs = std::make_unique<AmdGpu::Regs>();
    constexpr u64 NoPosition = ~0ull;
    u64 position = NoPosition; ///< `regs` holds the state at the start of this buffer
    PipelineSelection sel{};
    sel.regs = regs.get();
    PrepWorker prep_worker{};
    sel.worker = &prep_worker;
    FlatArena arena;
    std::vector<std::shared_ptr<Submission>> path;

    const auto room = std::make_unique<ScanRoom>();
    u64 epoch = 0; ///< `tail_epoch` that `regs` goes back to
    u64 state = 0; ///< Liverpool::gfx_state at `position`

    // The nearest buffer the GPU thread has not passed and no worker has claimed, when the ones
    // before it are scanned too: its registers follow from theirs.
    const auto claimable = [&]() -> std::shared_ptr<Submission> {
        const u64 gpu = gpu_seq.load(std::memory_order_acquire);
        for (const auto& submission : submissions) {
            if (submission->seq < tail_seq) {
                continue;
            }
            if (!submission->scanned.load(std::memory_order_acquire)) {
                break;
            }
            if (submission->seq >= gpu && !submission->claimed.load(std::memory_order_relaxed)) {
                return submission;
            }
        }
        return {};
    };

    std::vector<std::shared_ptr<const void>> discards;
    while (!stop.stop_requested()) {
        {
            std::scoped_lock lk{discarded_mutex};
            discards.swap(discarded);
        }
        discards.clear(); // no lock held
        std::shared_ptr<Submission> target, unscanned;
        {
            std::unique_lock lk{mutex};
            // gpu_seq moves without the lock: keep the candidate the predicate found.
            ++idle_workers;
            cv.wait(lk, stop, [&] {
                TakeIncoming();
                target = baseline_ready ? claimable() : nullptr;
                if (!target) {
                    unscanned = ClaimScan();
                }
                return target || unscanned;
            });
            --idle_workers;
            if (stop.stop_requested()) {
                return;
            }
            if (!target) {
                lk.unlock();
                Scan(*unscanned, *room);
                lk.lock();
                unscanned->scanned.store(true, std::memory_order_release);
                continue;
            }
            target->claimed.store(true, std::memory_order_relaxed);
            // Buffers between this worker's state and the target: their deltas. A position
            // already collected (or past the target) restarts from the queue's tail state.
            if (position == NoPosition || epoch != tail_epoch || position < tail_seq ||
                position > target->seq) {
                *regs = *tail_regs;
                position = tail_seq;
                state = tail_state;
                epoch = tail_epoch;
            }
            const u64 front = submissions.front()->seq;
            path.clear();
            for (u64 seq = position; seq < target->seq; ++seq) {
                path.push_back(submissions[seq - front]);
            }
        }
        for (const auto& step : path) {
            step->delta.Apply(*regs);
            state = AmdGpu::Liverpool::NextState(state, step->end_checksum);
        }
        path.clear();
        u64 checksum = 0;
        target->start_state = state;
        u32 ordinal = 0;
        target->draws = std::make_unique<PreparedDraw[]>(target->num_draws);
        target->draws_ready.store(true, std::memory_order_release);
        arena = FlatArena{};
        AmdGpu::Liverpool::EngineRecordWalk walk;
        const auto prepare = [&] {
            // Past the GPU thread the draws are no longer worth preparing.
            if (ordinal < target->num_draws &&
                target->seq >= gpu_seq.load(std::memory_order_acquire)) {
                auto& draw = target->draws[ordinal];
                const u32 native = native_kinds.load(std::memory_order_relaxed);
                if (native && (native >> NativePairKind(*regs) & 1)) {
                    // Its bones and constants (the native vertex shaders' V#s in the user data).
                    for (const u32 at : {8u, 12u}) {
                        AmdGpu::Buffer sharp;
                        std::memcpy(&sharp, &regs->vs_program.user_data[at], sizeof(sharp));
                        PrefetchConstants(sharp);
                    }
                    draw.state.store(PreparedDraw::Native, std::memory_order_release);
                    ++ordinal;
                    return;
                }
                prep_worker.stages.clear();
                prep_worker.failed = false;
                sel.draw_indirect_params = {};
                if (pipeline_cache.PrepareGraphicsPipeline(sel)) {
                    draw.reg_checksum = checksum;
                    draw.key = sel.graphics_key;
                    draw.key_hash = std::hash<GraphicsPipelineKey>{}(draw.key);
                    draw.num_stages = static_cast<u32>(prep_worker.stages.size());
                    for (u32 i = 0; i < draw.num_stages; ++i) {
                        const auto& stage = prep_worker.stages[i];
                        draw.stages[i] = {
                            .program = stage.program,
                            .hash = stage.hash,
                            .hw_stage = stage.hw_stage,
                            .pgm_base = stage.pgm_base,
                            .flat = arena.Append(*stage.flat),
                            .flat_size = static_cast<u32>(stage.flat->size()),
                        };
                        PrepareResources(prep_worker.infos.at(stage.program), draw.stages[i],
                                         arena);
                    }
                    draw.vertex.valid = false;
                    const auto* vs = sel.infos[static_cast<u32>(Shader::SwStage::Vertex)];
                    if (vs && sel.fetch_shader) {
                        PrepareVertexInputs(*vs, *sel.fetch_shader, *regs, draw.vertex, arena);
                    }
                    draw.state.store(PreparedDraw::Ready, std::memory_order_release);
                } else {
                    draw.state.store(PreparedDraw::Unavailable, std::memory_order_release);
                }
            }
            ++ordinal;
        };
        if (!target->steps.steps.empty()) {
            AmdGpu::PacketSteps::Reader reader{&target->steps};
            while (true) {
                const auto& step = reader.Next(*regs, checksum, nullptr);
                if (step.offset == target->commands.size()) {
                    break;
                }
                const auto* header =
                    reinterpret_cast<const AmdGpu::PM4Header*>(&target->commands[step.offset]);
                if (IsDirectDraw(header->type3.opcode)) {
                    prepare();
                }
            }
        } else {
            ForEachPacket(target->commands, [&](const AmdGpu::PM4Header* header) {
                AmdGpu::Liverpool::ApplyGraphicsPacket(walk, *regs, header, checksum);
                if (IsDirectDraw(header->type3.opcode)) {
                    prepare();
                }
            });
            AmdGpu::Liverpool::EndGraphicsWalk(walk, *regs, checksum);
        }
        // The arena's chunks live as long as the submission.
        target->flat_chunks = std::move(arena.chunks);
        position = target->seq + 1;
        state = AmdGpu::Liverpool::NextState(state, target->end_checksum);
    }
}

void DrawPreparation::Count(bool was_used) {
    ++(was_used ? used : unused);
    static const bool stats = std::getenv("SPARTAN_FRAME_STATS") != nullptr;
    // The clock is read every 1024 draws: per draw it was 8% of the GPU thread.
    if (!stats || ((used + unused) & 1023) != 0) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    std::printf("Draw preparation: %llu prepared pipelines used, %llu not (%u workers, "
                "%llu restarts)\n",
                static_cast<unsigned long long>(used), static_cast<unsigned long long>(unused),
                worker_count, static_cast<unsigned long long>(rebases));
    used = unused = 0;
}

} // namespace Vulkan
