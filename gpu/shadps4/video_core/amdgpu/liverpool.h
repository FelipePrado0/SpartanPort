// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdlib>

#include <condition_variable>
#include <deque>
#include <coroutine>
#include <exception>
#include <mutex>
#include <semaphore>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>
#include <queue>

#include "common/assert.h"
#include "common/slot_vector.h"
#include "common/types.h"
#include "common/unique_function.h"
#include "video_core/amdgpu/cb_db_extent.h"
#include "video_core/amdgpu/regs.h"

namespace Vulkan {
class Rasterizer;
}

namespace Libraries::VideoOut {
struct VideoOutPort;
}

namespace AmdGpu {
struct PM4CmdEventWriteEop;
struct Liverpool;
}
namespace Native {
void RetireSubmissions(AmdGpu::Liverpool& gpu);
}
namespace AmdGpu {

union PM4Header;

struct Liverpool {
    static constexpr u32 GfxQueueId = 0u;
    static constexpr u32 NumGfxRings = 1u;     // actually 2, but HP is reserved by system software
    static constexpr u32 NumComputePipes = 7u; // actually 8, but #7 is reserved by system software
    static constexpr u32 NumQueuesPerPipe = 8u;
    static constexpr u32 NumComputeRings = NumComputePipes * NumQueuesPerPipe;
    static constexpr u32 NumTotalQueues = NumGfxRings + NumComputeRings;
    static_assert(NumTotalQueues < 64u); // need to fit into u64 bitmap for ffs

    enum ContextRegs : u32 {
        DbZInfo = 0xA010,
        CbColor0Base = 0xA318,
        CbColor1Base = 0xA327,
        CbColor2Base = 0xA336,
        CbColor3Base = 0xA345,
        CbColor4Base = 0xA354,
        CbColor5Base = 0xA363,
        CbColor6Base = 0xA372,
        CbColor7Base = 0xA381,
        CbColor0Cmask = 0xA31F,
        CbColor1Cmask = 0xA32E,
        CbColor2Cmask = 0xA33D,
        CbColor3Cmask = 0xA34C,
        CbColor4Cmask = 0xA35B,
        CbColor5Cmask = 0xA36A,
        CbColor6Cmask = 0xA379,
        CbColor7Cmask = 0xA388,
    };

    Regs regs{};
    std::array<CbDbExtent, NUM_COLOR_BUFFERS> last_cb_extent{};
    CbDbExtent last_db_extent{};
    /// spartanport: register blocks written since the last draw handed to the draw recording thread
    /// (Rasterizer::PostDraw sends them along).
    RegDirty pipe_dirty;
    /// spartanport: fence writes handed to the draw recording thread and not yet done there: a
    /// WaitRegMem on one of them is met in stream order without waiting for that thread.
    struct PendingFence {
        VAddr address;
        u64 data;
        u32 num_bytes;
        u64 position;
    };
    std::deque<PendingFence> pending_fences;
    void NotePendingFences(const auto& event);
    bool PendingFenceValue(VAddr address, u32& value);
    void NotePendingWrite(const struct PM4CmdWriteData& write_data, u32 num_bytes);
    /// spartanport: running checksum of graphics-register packets (see ApplyGraphicsRegisterPacket).
    u64 gfx_reg_checksum{};
    /// spartanport: identifies the registers at the start of the current submission. With an equal
    /// `gfx_reg_checksum`, which starts over with each submission, the registers are equal.
    u64 gfx_state{};
    static u64 NextState(u64 state, u64 reg_checksum) {
        const u32 words[] = {u32(reg_checksum), u32(reg_checksum >> 32)};
        return HashRegisterPacket(state, words, 2);
    }
    /// spartanport: moves on wherever guest memory a draw reads may change under the graphics queue:
    /// a new submission, a wait, or a packet that writes memory. Between two draws of one epoch
    /// nothing orders a write, so both read the same bytes. GPU command thread only.
    u64 memory_epoch{1};
    /// Top-level graphics submissions, numbered for the draw preparation workers.
    static constexpr u64 NoSeq = ~0ull;
    u64 gfx_submit_seq{};
    static u64 HashRegisterPacket(u64 checksum, const u32* words, u32 count);
    /// `dirty` (draw-preparation scanner) records the register blocks written.
    static void ApplyGraphicsRegisterPacket(Regs& regs, const PM4Header* header, u64& checksum,
                                            RegDirty* dirty = nullptr);
    /// spartanport: SPARTAN_ENGINE_DRAW_CHECK=apply (stage 2 of the phase 4 and 5b spec,
    /// prototype): inside an engine mesh range the register packets are held back and each draw
    /// takes its registers from the engine record. One walk per packet walker (the GPU thread, the
    /// draw-preparation scanner and workers), so they all reach the same registers and checksum.
    struct EngineRecordWalk {
        bool in_mesh = false;
        bool recorded = false; ///< a record was applied since the last draw
        bool in_rect = false;  ///< a rectangle record opened the range, its draw closes it
        std::vector<const PM4Header*> tail;
        u64 applied = 0, held = 0, unrecorded = 0, open_ends = 0;
        u32 skip = 0; ///< the last record's dword distance to its draw (0: none); the reader clears it
        u64 skipped = 0, skip_refused = 0, skip_unsafe = 0, dumps = 0;
        std::unordered_map<u32, u64>* audit = nullptr; ///< registers the record leaves different
    };
    static void ApplyGraphicsPacket(EngineRecordWalk& walk, Regs& regs, const PM4Header* header,
                                    u64& checksum, RegDirty* dirty = nullptr);
    /// The end of a submission ends an open range too (the engine can submit mid-range).
    /// spartanport: what a packet asks of the GPU thread, for PacketSteps.
    enum class PacketUse {
        Registers, ///< nothing beyond ApplyGraphicsPacket
        Carry,     ///< handled, without a look at the registers
        Act,       ///< handled, with the registers up to date
        Decode,    ///< writes registers in a way a list of steps cannot hold
    };
    static PacketUse UseOf(const PM4Header* header);
    /// spartanport: words from an engine record to its draw when the packets between them can be
    /// jumped over, else 0. `left`: the buffer from the record on.
    static u32 RecordJump(std::span<const u32> left, u32 skip);
    static void EndGraphicsWalk(EngineRecordWalk& walk, Regs& regs, u64& checksum,
                                RegDirty* dirty = nullptr);

public:
    explicit Liverpool();
    ~Liverpool();

    void SubmitGfx(std::span<const u32> dcb, std::span<const u32> ccb);
    void SubmitAsc(u32 gnm_vqid, std::span<const u32> acb);

    void SubmitDone() noexcept;

    void WaitGpuIdle() noexcept {
        std::unique_lock lk{submit_mutex};
        submit_cv.wait(lk, [this] { return num_submits == 0; });
    }

    /// spartanport: also the draw recording thread and the fences it deferred are done (see
    /// work_retired). sceGnmSubmitDone does not block the guest when this is true.
    bool IsGpuIdle() const {
        static const bool use_retired = [] {
            const char* env = std::getenv("SPARTAN_WORK_RETIRED");
            return !(env && env[0] == '0');
        }();
        return num_submits == 0 && (work_retired || !use_retired);
    }

    // spartanport: record the submission count so an older idle cannot release a newer lock.
    u64 SubmissionsTotal() {
        std::scoped_lock lk{submit_mutex};
        return submissions_total;
    }

    // spartanport: read the completed count so idle handlers can reject stale interrupts.
    u64 IdleGeneration() const {
        return idle_generation.load(std::memory_order_acquire);
    }

    /// spartanport: frames the guest ended (sceGnmSubmitDone), and those of them recorded whole.
    std::atomic<u64> frames_done{};
    std::atomic<u64> frames_closed{};

    /// spartanport: submissions the GPU thread has decoded, their draws maybe still being recorded:
    /// the next frame may be queued (the guest still waits for the idle before it goes on).
    u64 DecodedGeneration() const {
        return decoded_generation.load(std::memory_order_acquire);
    }

    void SetVoPort(Libraries::VideoOut::VideoOutPort* port) {
        vo_port = port;
    }

    void BindRasterizer(Vulkan::Rasterizer* rasterizer_) {
        rasterizer = rasterizer_;
    }

    template <bool wait_done = false>
    void SendCommand(auto&& func) {
        if constexpr (wait_done) {
            std::binary_semaphore sem{0};
            {
                std::scoped_lock lk{submit_mutex};
                command_queue.emplace([&sem, &func] {
                    func();
                    sem.release();
                }, false);
                ++num_commands;
                submit_cv.notify_one();
            }
            sem.acquire();
        } else {
            std::scoped_lock lk{submit_mutex};
            command_queue.emplace(std::move(func), false);
            ++num_commands;
            submit_cv.notify_one();
        }
    }

    /// spartanport: a command that touches nothing but the draw pipe (Rasterizer::RunInOrder): the
    /// GPU thread does not wait for the draw recording thread before it.
    void SendOrderedCommand(auto&& func) {
        std::scoped_lock lk{submit_mutex};
        command_queue.emplace(std::move(func), true);
        ++num_commands;
        submit_cv.notify_one();
    }

    void ReserveCopyBufferSpace() {
        GpuQueue& gfx_queue = mapped_queues[GfxQueueId];
        std::scoped_lock lk(gfx_queue.m_access);
        constexpr size_t GfxReservedSize = 2_MB >> 2;
        gfx_queue.ccb_buffer.reserve(GfxReservedSize);
        gfx_queue.dcb_buffer.reserve(GfxReservedSize);
    }

    inline ComputeProgram& GetCsRegs() {
        return mapped_queues[curr_qid].cs_state;
    }

    struct AscQueueInfo {
        static constexpr size_t Pm4BufferSize = 1024;
        VAddr map_addr;
        u32* read_addr;
        u32 ring_size_dw;
        u32 pipe_id;
        std::array<u32, Pm4BufferSize> tmp_packet;
        u32 tmp_dwords;
    };
    Common::SlotVector<AscQueueInfo> asc_queues{};

    std::thread::id GetGpuCommandProcessorThread() {
        return gpu_id;
    }

#if defined(__linux__) || defined(_WIN32)
    u32 GetGpuCommandProcessorThreadId() {
        return gpu_tid;
    }
#endif

private:
    friend void Native::RetireSubmissions(Liverpool& gpu);
    struct Task {
        struct promise_type {
            auto get_return_object() {
                Task task{};
                task.handle = std::coroutine_handle<promise_type>::from_promise(*this);
                return task;
            }
            static constexpr std::suspend_always initial_suspend() noexcept {
                // We want the task to be suspended at start
                return {};
            }
            static constexpr std::suspend_always final_suspend() noexcept {
                return {};
            }
            void unhandled_exception() {
                try {
                    std::rethrow_exception(std::current_exception());
                } catch (const std::exception& e) {
                    UNREACHABLE_MSG("Unhandled exception: {}", e.what());
                }
            }
            void return_void() {}
            struct empty {};
            std::suspend_always yield_value(empty&&) {
                return {};
            }
        };

        using Handle = std::coroutine_handle<promise_type>;
        Handle handle;
    };

    using CmdBuffer = std::pair<std::span<const u32>, std::span<const u32>>;
    CmdBuffer CopyCmdBuffers(std::span<const u32> dcb, std::span<const u32> ccb);
    Task ProcessGraphics(std::span<const u32> dcb, std::span<const u32> ccb, u64 seq = NoSeq,
                         std::shared_ptr<void> prep = {});
    Task ProcessCeUpdate(std::span<const u32> ccb);
    template <bool is_indirect = false>
    Task ProcessCompute(std::span<const u32> acb, u32 vqid);

    void ProcessCommands();
    void Process(std::stop_token stoken);

    struct GpuQueue {
        std::mutex m_access{};
        std::atomic<u32> dcb_buffer_offset;
        std::atomic<u32> ccb_buffer_offset;
        std::vector<u32> dcb_buffer;
        std::vector<u32> ccb_buffer;
        std::queue<Task::Handle> submits{};
        ComputeProgram cs_state{};
    };
    std::array<GpuQueue, NumTotalQueues> mapped_queues{};
    u32 num_mapped_queues{1u}; // GFX is always available

    VAddr indirect_args_addr{};
    u32 num_counter_pairs{};
    u64 pixel_counter{};
    /// The occlusion dumps an engine record stands for, as its EventWrite packets would write them.
    u32 WriteRecordDumps(const u32* record);
    /// An occlusion dump (EventWrite PixelPipeStatDump): a growing fake pixel count per pair.
    void DumpOcclusionCounters(u64* results) {
        static constexpr u64 OcclusionCounterValidMask = 0x8000000000000000ULL;
        static constexpr u64 OcclusionCounterStep = 0x2FFFFFFULL;
        for (u32 i = 0; i < num_counter_pairs; ++i, results += 2) {
            *results = pixel_counter | OcclusionCounterValidMask;
        }
        pixel_counter += OcclusionCounterStep;
    }

    struct ConstantEngine {
        void Reset() {
            ce_count = 0;
            de_count = 0;
            ce_compare_count = 0;
        }

        [[nodiscard]] u32 Diff() const {
            ASSERT_MSG(ce_count >= de_count, "DE counter is ahead of CE");
            return ce_count - de_count;
        }

        u32 ce_compare_count{};
        u32 ce_count{};
        u32 de_count{};
        static std::array<u8, 48_KB> constants_heap;
    } cblock{};

    Vulkan::Rasterizer* rasterizer{};
    Libraries::VideoOut::VideoOutPort* vo_port{};
    const bool guest_markers_enabled;
    std::jthread process_thread{};
    std::atomic<u32> num_submits{};
    /// spartanport: false from a submission until its draws and deferred fences are done (stage A
    /// decrements num_submits once it has decoded a submission, before that). Under
    /// submit_mutex with num_submits.
    std::atomic<bool> work_retired{true};
    // spartanport: distinguish submitted work from the generation covered by the idle interrupt.
    std::atomic<u64> submissions_total{};
    std::atomic<u64> idle_generation{};
    std::atomic<u64> decoded_generation{};
    std::atomic<u32> num_commands{};
    std::atomic<bool> submit_done{};
    std::mutex submit_mutex;
    std::condition_variable_any submit_cv;
    /// The command, and whether it only hands work to the draw pipe (SendOrderedCommand).
    std::queue<std::pair<Common::UniqueFunction<void>, bool>> command_queue{};
    std::thread::id gpu_id;
#if defined(__linux__) || defined(_WIN32)
    u32 gpu_tid{};
#endif
    s32 curr_qid{-1};
};

} // namespace AmdGpu

// spartanport: fence writes of end-of-pipe/-shader events (renderer/native_sync.cpp).
namespace Native {
void SignalEop(const AmdGpu::PM4CmdEventWriteEop& eop);
void RunEventWriteEop(Vulkan::Rasterizer& rasterizer, const u8* data);
void RunEventWriteEos(Vulkan::Rasterizer& rasterizer, const u8* data);
// End of a batch of submissions: flush, labels written, then GPU idle (sceGnmSubmitDone).
void RetireSubmissions(AmdGpu::Liverpool& gpu);
} // namespace Native
