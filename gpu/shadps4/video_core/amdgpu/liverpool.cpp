// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>
#include <x86intrin.h>
#include <pthread.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include <time.h>
#include "spartanport_arena.h"
#include "spartanport_copy.h"
#include "spartanport_mesh_ranges.h"
#include "spartanport_overlay.h"
#include "spartanport_threads.h"
#include "spartanport_toggles.h"
#include <cstdio>
#include <boost/preprocessor/stringize.hpp>

#include "common/assert.h"
#include "common/debug.h"
#include "common/polyfill_thread.h"
#include "common/scope_exit.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/videoout/driver.h"
#include "core/memory.h"
#include "core/platform.h"
#include "video_core/amdgpu/liverpool.h"
#include "spartanport_write_log.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

using Native::SignalEop;
using Native::RunEventWriteEop;
using Native::RunEventWriteEos;

namespace AmdGpu {

static const char* dcb_task_name{"DCB_TASK"};
static const char* ccb_task_name{"CCB_TASK"};

#define MAX_NAMES 56
static_assert(Liverpool::NumComputeRings <= MAX_NAMES);

#define NAME_NUM(z, n, name) BOOST_PP_STRINGIZE(name) BOOST_PP_STRINGIZE(n),
#define NAME_ARRAY(name, num) {BOOST_PP_REPEAT(num, NAME_NUM, name)}

static const char* acb_task_name[] = NAME_ARRAY(ACB_TASK, MAX_NAMES);

#define YIELD(name)                                                                                \
    FIBER_EXIT;                                                                                    \
    co_yield {};                                                                                   \
    FIBER_ENTER(name);

#define YIELD_CE() YIELD(ccb_task_name)
#define YIELD_GFX() YIELD(dcb_task_name)
#define YIELD_ASC(id) YIELD(acb_task_name[id])

#define RESUME(task, name)                                                                         \
    FIBER_EXIT;                                                                                    \
    task.handle.resume();                                                                          \
    FIBER_ENTER(name);

#define RESUME_CE(task) RESUME(task, ccb_task_name)
#define RESUME_GFX(task) RESUME(task, dcb_task_name)
#define RESUME_ASC(task, id) RESUME(task, acb_task_name[id])

std::array<u8, 48_KB> Liverpool::ConstantEngine::constants_heap;

static std::span<const u32> NextPacket(std::span<const u32> span, size_t offset) {
    if (offset > span.size()) {
        LOG_ERROR(
            Lib_GnmDriver,
            ": packet length exceeds remaining submission size. Packet dword count={}, remaining "
            "submission dwords={}",
            offset, span.size());
        // Return empty subspan so check for next packet bails out
        return {};
    }

    return span.subspan(offset);
}

Liverpool::Liverpool() : guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()} {
    num_counter_pairs = Libraries::Kernel::sceKernelIsNeoMode() ? 16 : 8;
    process_thread = std::jthread{std::bind_front(&Liverpool::Process, this)};
}

Liverpool::~Liverpool() {
    process_thread.request_stop();
    process_thread.join();
}

void Liverpool::ProcessCommands() {
    if (num_commands == 0) {
        return;
    }
    // spartanport: commands touch the caches and the scheduler. No command may run before the
    // drain: one queued by a guest thread after a check that saw none would run beside the draw
    // recording thread (both recording into the scheduler: null record chunk). Only an ordered
    // command goes without: it does no more than queue behind that thread's draws.
    ++memory_epoch;
    // Process incoming commands with high priority
    while (num_commands) {
        std::pair<Common::UniqueFunction<void>, bool> command{};
        {
            std::scoped_lock lk{submit_mutex};
            command = std::move(command_queue.front());
            command_queue.pop();
            --num_commands;
        }
        if (rasterizer && !command.second) {
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCommands);
        }
        command.first();
    }
}

void Liverpool::Process(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuCommandProcessor");
    SpartanThreads::TakeSeat(SpartanThreads::Seat::Commands);
#ifndef _WIN32
    if (clockid_t clock; pthread_getcpuclockid(pthread_self(), &clock) == 0) {
        SpartanStats::gpu_thread_clock.store(static_cast<int>(clock));
    }
#else
    SpartanStats::gpu_thread_id.store(GetCurrentThreadId());
#endif
    gpu_id = std::this_thread::get_id();
#if defined(__linux__) || defined(_WIN32)
    gpu_tid = gettid();
#endif

    while (!stoken.stop_requested()) {
        {
            const auto idle_start = std::chrono::steady_clock::now();
            std::unique_lock lk{submit_mutex};
            Common::CondvarWait(submit_cv, lk, stoken,
                                [this] { return num_commands || num_submits || submit_done; });
            SpartanStats::gpu_idle_ns.fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - idle_start).count(),
                std::memory_order_relaxed);
        }
        if (stoken.stop_requested()) {
            break;
        }

        VideoCore::StartCapture();

        curr_qid = -1;

        while (num_submits || num_commands) {
            ProcessCommands();

            curr_qid = (curr_qid + 1) % num_mapped_queues;

            auto& queue = mapped_queues[curr_qid];

            Task::Handle task{};
            {
                std::scoped_lock lock{queue.m_access};
                if (queue.submits.empty()) {
                    continue;
                }
                task = queue.submits.front();
            }
            ++memory_epoch; // the queues before it may have written memory
            task.resume();

            if (!task.done() && SpartanOverlay::GamePaused()) {
                // spartanport: while the menu pauses the game, a submission waiting on a label the
                // stopped game would write spun this thread at 100% of a core (#1168).
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (task.done()) {
                task.destroy();

                std::scoped_lock lock{queue.m_access};
                queue.submits.pop();

                // spartanport: retire the task count under the publication lock, queue then submit.
                std::scoped_lock lock2{submit_mutex};
                --num_submits;
                submit_cv.notify_all();
            }
        }

        Native::RetireSubmissions(*this);
    }
}

namespace {
/// Packets that neither write guest memory a draw may read nor wait (Liverpool::memory_epoch).
bool KeepsMemoryEpoch(PM4ItOpcode opcode, const u32* payload) {
    switch (opcode) {
    case PM4ItOpcode::Nop:
        return payload[0] != SPARTAN_SYNC_MAGIC;
    case PM4ItOpcode::ContextControl:
    case PM4ItOpcode::ClearState:
    case PM4ItOpcode::SetConfigReg:
    case PM4ItOpcode::SetContextReg:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::IndexType:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexBase:
    case PM4ItOpcode::IndexBufferSize:
    case PM4ItOpcode::SetBase:
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::PfpSyncMe:
    case PM4ItOpcode::EventWrite:
    case PM4ItOpcode::SetPredication:
        return true;
    default:
        return false;
    }
}

/// spartanport: packets the GPU command thread handles while the draw recording thread may still
/// work on earlier draws (register state, draws it hands over, nested buffers). Every other
/// packet first waits for that thread to run dry (Rasterizer::DrainDrawPipe).
bool PipelinedOpcode(PM4ItOpcode opcode) {
    switch (opcode) {
    case PM4ItOpcode::Nop:
    case PM4ItOpcode::ContextControl:
    case PM4ItOpcode::ClearState:
    case PM4ItOpcode::SetConfigReg:
    case PM4ItOpcode::SetContextReg:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::IndexType:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexBase:
    case PM4ItOpcode::IndexBufferSize:
    case PM4ItOpcode::SetBase:
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::IndirectBuffer:
    case PM4ItOpcode::AcquireMem:
    case PM4ItOpcode::PfpSyncMe:
    case PM4ItOpcode::IncrementDeCounter:
    case PM4ItOpcode::WaitOnCeCounter:
    case PM4ItOpcode::EventWrite:     // occlusion results only, no rasterizer state
    case PM4ItOpcode::EventWriteEop:  // runs in order on the recording thread (RunInOrder)
    case PM4ItOpcode::EventWriteEos:
    case PM4ItOpcode::WaitRegMem:     // waits for the recording thread only while unmet
    case PM4ItOpcode::DispatchDirect: // handed over like draws (PipelinedDispatch)
    case PM4ItOpcode::DrawIndirect:   // likewise (PipelinedIndirectDraws; else drains itself)
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
    case PM4ItOpcode::DispatchIndirect:
    case PM4ItOpcode::WriteData:     // run in order on the recording thread (RunInOrder)
    case PM4ItOpcode::DmaData:
    case PM4ItOpcode::SetPredication: // not implemented (ignored): nothing to wait for. God of
                                      // War III sets it around most draws; draining for it was
                                      // ~60% of the GPU thread's time (15-30k drains/s).
        return true;
    default:
        return false;
    }
}
} // namespace

namespace {
void RunDmaData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto* dma_data = reinterpret_cast<const PM4DmaData*>(data);
    ASSERT(dma_data->command.das == 0);
    if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer.FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(),
                               dma_data->data, true);
    } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
               dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer.CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                               dma_data->NumBytes(), true, false);
    } else if (dma_data->src_sel == DmaDataSrc::Data &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(),
                               dma_data->data, false);
    } else if (dma_data->src_sel == DmaDataSrc::Gds &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                               dma_data->NumBytes(), false, true);
    } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.CopyBuffer(dma_data->DstAddress<VAddr>(),
                               dma_data->SrcAddress<VAddr>(), dma_data->NumBytes(),
                               false, false);
    } else {
        UNREACHABLE_MSG("WriteData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                        u32(dma_data->dst_sel));
    }
}

void SignalFlip(Vulkan::Rasterizer& rasterizer, const u8*) {
    rasterizer.WaitDeferredSignals();
    Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
}

void RunWriteData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto* header = reinterpret_cast<const PM4Header*>(data);
    const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(data);
    // Copies deferred to the recording thread, and fences deferred to it (RecorderFences),
    // precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    SpartanWriteLog::Note(write_data->Address<u64>(), write_data->data,
                     (header->type3.count.Value() - 2) * sizeof(u32), SpartanWriteLog::WriteData);
    std::memcpy(write_data->Address<u64*>(), write_data->data,
                (header->type3.count.Value() - 2) * sizeof(u32));
}

} // namespace

void Liverpool::NotePendingFences(const auto& event) {
    const u64 position = rasterizer->DrawPipeHead();
    while (!pending_fences.empty() && rasterizer->DrawPipeReached(pending_fences.front().position)) {
        pending_fences.pop_front();
    }
    constexpr bool is_eop = requires { event.SignalFence([](void*, u64, u32) {}, [] {}); };
    const auto note = [&](void* address, u64 data, u32 num_bytes) {
        SpartanWriteLog::NoteIntent(reinterpret_cast<u64>(address), &data, num_bytes,
                               is_eop ? SpartanWriteLog::FenceIntent : SpartanWriteLog::EosIntent);
        pending_fences.push_back({reinterpret_cast<VAddr>(address), data, num_bytes, position});
        rasterizer->NotePendingGpuWrite(reinterpret_cast<VAddr>(address), num_bytes);
    };
    if constexpr (requires { event.SignalFence(note, [] {}); }) {
        event.SignalFence(note, [] {});
    } else {
        event.SignalFence(note);
    }
}

void Liverpool::NotePendingWrite(const PM4CmdWriteData& write_data, u32 num_bytes) {
    if (num_bytes > sizeof(u64)) {
        return; // labels are small; larger writes are not waited on
    }
    u64 data = 0;
    std::memcpy(&data, write_data.data, num_bytes);
    pending_fences.push_back(
        {write_data.Address<VAddr>(), data, num_bytes, rasterizer->DrawPipeHead()});
}

bool Liverpool::PendingFenceValue(VAddr address, u32& value) {
    for (auto it = pending_fences.rbegin(); it != pending_fences.rend(); ++it) {
        if (rasterizer->DrawPipeReached(it->position)) {
            break; // written already: memory holds it (or a later write)
        }
        if (address >= it->address && address + sizeof(u32) <= it->address + it->num_bytes) {
            u64 data = it->data;
            value = static_cast<u32>(data >> ((address - it->address) * 8));
            return true;
        }
    }
    return false;
}

Liverpool::Task Liverpool::ProcessCeUpdate(std::span<const u32> ccb) {
    FIBER_ENTER(ccb_task_name);

    while (!ccb.empty()) {
        ProcessCommands();

        const auto* header = reinterpret_cast<const PM4Header*>(ccb.data());
        const u32 type = header->type;
        if (type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type {}", type);
        }

        const PM4ItOpcode opcode = header->type3.opcode;
        // spartanport: save the size before execution can let the guest reuse this buffer.
        const u32 packet_words = header->type3.NumWords() + 1;
        const auto* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            // const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::WriteConstRam: {
            const auto* write_const = reinterpret_cast<const PM4WriteConstRam*>(header);
            memcpy(cblock.constants_heap.data() + write_const->Offset(), &write_const->data,
                   write_const->Size());
            break;
        }
        case PM4ItOpcode::DumpConstRam: {
            // spartanport: earlier draws on the recording thread may still read constants here.
            if (rasterizer) {
                rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonConstRam);
            }
            const auto* dump_const = reinterpret_cast<const PM4DumpConstRam*>(header);
            ++memory_epoch;
            memcpy(dump_const->Address<void*>(),
                   cblock.constants_heap.data() + dump_const->Offset(), dump_const->Size());
            break;
        }
        case PM4ItOpcode::IncrementCeCounter: {
            ++cblock.ce_count;
            break;
        }
        case PM4ItOpcode::WaitOnDeCounterDiff: {
            const auto diff = it_body[0];
            // spartanport: compare ce_count - de_count, which cannot wrap below zero (#5406).
            while (cblock.ce_count >= cblock.de_count &&
                   (cblock.ce_count - cblock.de_count) >= diff) {
                YIELD_CE();
            }
            break;
        }
        case PM4ItOpcode::IndirectBufferConst: {
            const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            auto task =
                ProcessCeUpdate({indirect_buffer->Address<const u32>(), indirect_buffer->ib_size});
            // spartanport: free the nested task's frame when this packet ends (#5446).
            SCOPE_EXIT {
                task.handle.destroy();
            };
            RESUME_CE(task);

            while (!task.handle.done()) {
                YIELD_CE();
                RESUME_CE(task);
            }
            break;
        }
        default:
            const u32 count = header->type3.NumWords();
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                            static_cast<u32>(opcode), count);
        }
        // spartanport: advance by the saved size because execution may invalidate the header.
        ccb = NextPacket(ccb, packet_words);
    }

    FIBER_EXIT;
}

// spartanport: graphics-register effects of a type-3 packet. The GPU thread and the draw-preparation
// workers both go through this function, and both fold every register-writing packet into a
// running checksum: equal checksums at a draw mean equal register files.
u64 Liverpool::HashRegisterPacket(u64 checksum, const u32* words, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        checksum = (checksum ^ words[i]) * 0x9E3779B97F4A7C15ull;
        checksum ^= checksum >> 29;
    }
    return checksum;
}

void Liverpool::ApplyGraphicsRegisterPacket(Regs& regs, const PM4Header* header, u64& checksum,
                                             RegDirty* dirty) {
    const u32 count = header->type3.NumWords();
    const auto* payload = reinterpret_cast<const u32*>(header + 2);
    const auto mark = [&](u32 word, u32 words) {
        if (dirty) {
            dirty->Mark(word, words);
        }
    };
    const auto mark_field = [&](const auto& field) {
        if (dirty) {
            dirty->MarkField(regs, field);
        }
    };
    switch (header->type3.opcode) {
    case PM4ItOpcode::ClearState:
        regs.SetDefaults();
        if (dirty) {
            dirty->Clear();
            dirty->reset = true;
        }
        break;
    case PM4ItOpcode::SetConfigReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::ConfigRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::ConfigRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::SetContextReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::ContextRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::ContextRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::SetShReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        // The compute program range goes to the queue's cs_state, not to regs.
        if (!(set_data->reg_offset >= 0x200 &&
              set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4))) {
            std::memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset], payload,
                        (count - 1) * sizeof(u32));
            mark(Regs::ShRegWordOffset + set_data->reg_offset, count - 1);
        }
        break;
    }
    case PM4ItOpcode::SetUconfigReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::UconfigRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::UconfigRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::IndexType:
        regs.index_buffer_type.raw = reinterpret_cast<const PM4CmdDrawIndexType*>(header)->raw;
        mark_field(regs.index_buffer_type);
        break;
    case PM4ItOpcode::DrawIndex2: {
        const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndex2*>(header);
        regs.max_index_size = draw_index->max_size;
        regs.index_base_address.base_addr_lo = draw_index->index_base_lo;
        regs.index_base_address.base_addr_hi = draw_index->index_base_hi;
        regs.num_indices = draw_index->index_count;
        mark_field(regs.max_index_size);
        mark_field(regs.index_base_address);
        mark_field(regs.num_indices);
        regs.draw_initiator = draw_index->draw_initiator;
        mark_field(regs.draw_initiator);
        break;
    }
    case PM4ItOpcode::DrawIndexOffset2: {
        const auto* draw_index_off = reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
        regs.max_index_size = draw_index_off->max_size;
        regs.num_indices = draw_index_off->index_count;
        regs.draw_initiator = draw_index_off->draw_initiator;
        mark_field(regs.max_index_size);
        mark_field(regs.num_indices);
        mark_field(regs.draw_initiator);
        break;
    }
    case PM4ItOpcode::DrawIndexAuto: {
        const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
        mark_field(regs.num_indices);
        mark_field(regs.draw_initiator);
        regs.num_indices = draw_index->index_count;
        regs.draw_initiator = draw_index->draw_initiator;
        break;
    }
    case PM4ItOpcode::NumInstances:
        regs.num_instances.num_instances =
            reinterpret_cast<const PM4CmdDrawNumInstances*>(header)->num_instances;
        mark_field(regs.num_instances);
        break;
    case PM4ItOpcode::IndexBase: {
        const auto* index_base = reinterpret_cast<const PM4CmdDrawIndexBase*>(header);
        regs.index_base_address.base_addr_lo = index_base->addr_lo;
        regs.index_base_address.base_addr_hi = index_base->addr_hi;
        mark_field(regs.index_base_address);
        break;
    }
    case PM4ItOpcode::IndexBufferSize:
        regs.num_indices = reinterpret_cast<const PM4CmdDrawIndexBufferSize*>(header)->num_indices;
        mark_field(regs.num_indices);
        break;
    case PM4ItOpcode::EventWrite: {
        const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
        if (event->event_type.Value() != EventType::SoVgtStreamoutFlush) {
            return;
        }
        // TODO: handle proper synchronization, for now signal that update is done immediately
        regs.cp_strmout_cntl.offset_update_done = 1;
        mark_field(regs.cp_strmout_cntl);
        break;
    }
    case PM4ItOpcode::Nop: {
        // A Gnm writer's state NOP (stage 4): the registers its SetContextReg packets would write.
        const auto* words = reinterpret_cast<const u32*>(header + 1);
        // The compute program's registers go to cs_state (ProcessGraphics), not to regs.
        const auto compute = [](u32 reg) {
            return reg >= Regs::ShRegWordOffset + 0x200 &&
                   reg < Regs::ShRegWordOffset + 0x200 + sizeof(ComputeProgram) / 4;
        };
        if (count >= 2 && words[0] == SPARTAN_ESTATE_RANGE_MAGIC) {
            if (compute(words[1])) {
                break;
            }
            for (u32 i = 2; i < count && words[1] + i - 2 < Regs::NumRegs; ++i) {
                regs.reg_array[words[1] + i - 2] = words[i];
            }
            if (words[1] < Regs::NumRegs) {
                mark(words[1], std::min<u32>(count - 2, Regs::NumRegs - words[1]));
            }
            break;
        }
        if (count < 1 || words[0] != SPARTAN_ESTATE_MAGIC) {
            return;
        }
        for (u32 i = 1; i + 1 < count; i += 2) {
            if (words[i] < Regs::NumRegs && !compute(words[i])) {
                regs.reg_array[words[i]] = words[i + 1];
                mark(words[i], 1);
            }
        }
        break;
    }
    default:
        return;
    }
    checksum = HashRegisterPacket(checksum, reinterpret_cast<const u32*>(header), count + 1);
}

// spartanport: SPARTAN_DCB_STATS=1 — structure of graphics command buffers (read-only scan, printed every
// 5 s): how many buffers, draws per buffer, state set before the first draw. Input for
// processing command buffers on several threads.
namespace {
struct DcbStats {
    u64 buffers[2]{}, with_draws[2]{}, draws[2]{}, dispatches[2]{}, max_draws[2]{};
    u64 clear_first[2]{}, ctx_before[2]{}, sh_before[2]{}, ibs[2]{}, dwords[2]{};
    u64 hist[2][6]{}; // draws per buffer: 0, 1-9, 10-99, 100-499, 500-1999, 2000+
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};
DcbStats g_dcb_stats;
int g_dcb_depth;

bool IsDrawOpcode(PM4ItOpcode op) {
    switch (op) {
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::DrawIndirect:
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
        return true;
    default:
        return false;
    }
}

void ScanDcb(std::span<const u32> dcb, int depth) {
    auto& st = g_dcb_stats;
    const int d = depth > 0 ? 1 : 0;
    u64 draws = 0, dispatches = 0, ctx = 0, sh = 0, ibs = 0;
    bool clear_first = false;
    st.dwords[d] += dcb.size();
    for (size_t at = 0; at < dcb.size();) {
        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data() + at);
        if (header->type == 2) {
            ++at;
            continue;
        }
        if (header->type != 3) {
            break;
        }
        const PM4ItOpcode op = header->type3.opcode;
        if (IsDrawOpcode(op)) {
            ++draws;
        } else if (op == PM4ItOpcode::DispatchDirect || op == PM4ItOpcode::DispatchIndirect) {
            ++dispatches;
        } else if (op == PM4ItOpcode::IndirectBuffer) {
            ++ibs;
        } else if (draws == 0) {
            if (op == PM4ItOpcode::ClearState) {
                clear_first = true;
            } else if (op == PM4ItOpcode::SetContextReg) {
                ctx += header->type3.NumWords() - 1;
            } else if (op == PM4ItOpcode::SetShReg) {
                sh += header->type3.NumWords() - 1;
            }
        }
        at += header->type3.NumWords() + 1;
    }
    ++st.buffers[d];
    st.draws[d] += draws;
    st.dispatches[d] += dispatches;
    st.ibs[d] += ibs;
    st.max_draws[d] = std::max(st.max_draws[d], draws);
    if (draws) {
        ++st.with_draws[d];
        st.clear_first[d] += clear_first;
        st.ctx_before[d] += ctx;
        st.sh_before[d] += sh;
    }
    const int bucket = draws == 0 ? 0 : draws < 10 ? 1 : draws < 100 ? 2 : draws < 500 ? 3
                     : draws < 2000 ? 4 : 5;
    ++st.hist[d][bucket];

    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - st.window).count();
    if (depth == 0 && secs >= 5.0) {
        for (int k = 0; k < 2; ++k) {
            const double with = std::max<u64>(st.with_draws[k], 1);
            std::printf("DCB stats %s: %.0f buffers/s (%.0f with draws), %.0f draws/s, %.0f "
                        "dispatches/s, max %llu draws in one buffer, %.0f IBs/s, %.0f kdw/s; "
                        "draw buffers: %.0f%% start with ClearState, %.0f ctx + %.0f sh reg "
                        "writes before first draw; draws/buffer hist 0:%llu 1-9:%llu 10-99:%llu "
                        "100-499:%llu 500-1999:%llu 2000+:%llu\n",
                        k ? "indirect" : "submitted", st.buffers[k] / secs, st.with_draws[k] / secs,
                        st.draws[k] / secs, st.dispatches[k] / secs,
                        static_cast<unsigned long long>(st.max_draws[k]), st.ibs[k] / secs,
                        st.dwords[k] / secs / 1000.0, 100.0 * st.clear_first[k] / with,
                        st.ctx_before[k] / with, st.sh_before[k] / with,
                        static_cast<unsigned long long>(st.hist[k][0]),
                        static_cast<unsigned long long>(st.hist[k][1]),
                        static_cast<unsigned long long>(st.hist[k][2]),
                        static_cast<unsigned long long>(st.hist[k][3]),
                        static_cast<unsigned long long>(st.hist[k][4]),
                        static_cast<unsigned long long>(st.hist[k][5]));
        }
        st = DcbStats{};
    }
}
} // namespace

// spartanport: SPARTAN_PM4_COUNT=1, stage 0 of the phase 4 and 5b spec:
// type-3 packets the emulation decodes, per opcode, every
// 5 s, split into graphics outside a native range, graphics inside one (between the begin and end
// NOPs of an engine mesh or a native rectangle) and compute. The goal of the spec is 0 in gameplay.
namespace {
struct Pm4Count {
    std::array<u64, 256> packets[3]{};
    std::vector<u64> registers = std::vector<u64>(0x10000); // writes per register inside native ranges
    std::vector<u64> registers_out = std::vector<u64>(0x10000); // and outside them (stage 4 survey)
    u64 nop_markers = 0, nop_reserved = 0; // outside: SpartanPort marker NOPs, unfilled record slots
    bool in_native = false;
    // Stage 4 ceiling: TSC ticks from a graphics packet's start to the next one's, per side and
    // opcode, against the window's ticks (share of the walker thread's wall time).
    std::array<u64, 256> ticks[2]{};
    u64 tsc_window = __rdtsc(), tsc_start = 0;
    int tsc_side = -1;
    u32 tsc_op = 0;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};
Pm4Count g_pm4_count;
enum : int { Pm4Outside = 0, Pm4Inside = 1, Pm4Compute = 2 };

bool Pm4CountOn() {
    static const bool on = EmulatorSettingsImpl::Flag("SPARTAN_PM4_COUNT", false);
    return on;
}

// The registers a context, shader or uconfig register packet writes, by register word offset.
void Pm4CountRegisters(PM4ItOpcode opcode, const PM4Header* header, u32 count,
                       std::vector<u64>& registers = g_pm4_count.registers) {
    u32 base;
    switch (opcode) {
    case PM4ItOpcode::SetContextReg:
        base = Regs::ContextRegWordOffset;
        break;
    case PM4ItOpcode::SetShReg:
        base = Regs::ShRegWordOffset;
        break;
    case PM4ItOpcode::SetUconfigReg:
        base = Regs::UconfigRegWordOffset;
        break;
    default:
        return;
    }
    const u32 first = base + reinterpret_cast<const PM4CmdSetData*>(header)->reg_offset;
    for (u32 i = 0; i + 1 < count && first + i < registers.size(); ++i) {
        ++registers[first + i];
    }
}

void Pm4CountReport() {
    auto& c = g_pm4_count;
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - c.window).count();
    if (secs < 5.0) {
        return;
    }
    for (int side = 0; side < 2; ++side) {
        auto& registers = side ? c.registers_out : c.registers;
        std::vector<std::pair<u64, u32>> top;
        for (u32 r = 0; r < registers.size(); ++r) {
            if (registers[r]) {
                top.emplace_back(registers[r], r);
            }
        }
        std::sort(top.begin(), top.end(), std::greater<>());
        std::string list;
        for (const auto& [n, r] : top) {
            char item[40];
            std::snprintf(item, sizeof(item), " 0x%04x %.0f/s,", r, n / secs);
            list += item;
        }
        std::printf("PM4 count registers %s native ranges (%zu):%s\n", side ? "outside" : "inside", top.size(),
                    list.c_str());
        std::fill(registers.begin(), registers.end(), 0);
    }
    std::printf("PM4 count NOPs outside native ranges: %.0f/s SpartanPort markers, %.0f/s unfilled record slots\n",
                c.nop_markers / secs, c.nop_reserved / secs);
    c.nop_markers = c.nop_reserved = 0;
    static constexpr const char* names[3] = {"graphics outside native ranges", "graphics inside native ranges",
                                             "compute"};
    for (int g = 0; g < 3; ++g) {
        u64 total = 0;
        std::string list;
        for (int op = 0; op < 256; ++op) {
            const u64 n = c.packets[g][op];
            if (!n) {
                continue;
            }
            total += n;
            const auto name = magic_enum::enum_name(static_cast<PM4ItOpcode>(op));
            char item[96];
            if (name.empty()) {
                std::snprintf(item, sizeof(item), " 0x%02x %.0f/s,", op, n / secs);
            } else {
                std::snprintf(item, sizeof(item), " %.*s %.0f/s,", static_cast<int>(name.size()), name.data(),
                              n / secs);
            }
            list += item;
        }
        std::printf("PM4 count %s: %.0f packets/s;%s\n", names[g], total / secs, list.c_str());
    }
    const u64 tsc_now = __rdtsc();
    const double wall = static_cast<double>(tsc_now - c.tsc_window);
    for (int side = 0; side < 2; ++side) {
        u64 total = 0;
        std::vector<std::pair<u64, int>> top;
        for (int op = 0; op < 256; ++op) {
            total += c.ticks[side][op];
            if (c.ticks[side][op]) {
                top.emplace_back(c.ticks[side][op], op);
            }
        }
        std::sort(top.begin(), top.end(), std::greater<>());
        std::string list;
        for (const auto& [t, op] : top) {
            const auto name = magic_enum::enum_name(static_cast<PM4ItOpcode>(op));
            char item[96];
            std::snprintf(item, sizeof(item), " %.*s %.2f%%,", static_cast<int>(name.size()), name.data(),
                          100.0 * t / wall);
            list += item;
        }
        std::printf("PM4 time graphics %s native ranges: %.2f%% of the walker's wall time;%s\n",
                    side ? "inside" : "outside", 100.0 * total / wall, list.c_str());
        c.ticks[side].fill(0);
    }
    c.tsc_window = tsc_now;
    std::fflush(stdout);
    for (auto& group : c.packets) {
        group.fill(0);
    }
    c.window = now;
}
} // namespace

// spartanport: SPARTAN_ENGINE_DRAW_CHECK=1, stage 2 of the phase 4 and 5b spec, check mode: the
// engine state a SPARTAN_EDRAW_MAGIC NOP carries (src/native_mesh_hook.h) against what was decoded
// for the next DrawIndex2, per field, every 5 s. A DrawIndex2 without that NOP was not written by
// the Gnm drawIndex the engine calls (0x23a110).
namespace {
struct EngineDrawCheck {
    std::array<u32, SPARTAN_EDRAW_WORDS> words{};
    bool active = false;
    bool pending = false;
    u64 checked = 0;
    u64 without = 0;
    u64 tables = 0; // draws whose two stages both have a resource table slot
    std::unordered_map<u64, std::array<u32, 11>> pairs; // shader pair -> its SDK-derived registers
    u64 pair_differ = 0;
    std::array<u64, SPARTAN_EDRAW_WORDS> differ{};
    std::array<u64, 32> ud_differ{}; // per user data slot: vertex 0-15, pixel 16-31
    std::array<u64, 32> ud_known{};
    std::array<u64, 32> ud_uncovered{}; // read by the shader with no engine value
    std::array<u64, 32> ud_stale_differ{}; // of those, not the slot's last engine value
    std::array<u32, 32> ud_last{};
    u64 blend_constant_draws = 0;
    u64 inputs_checked = 0;
    u64 inputs_differ = 0;
    // SPARTAN_ENGINE_DRAW_CHECK=apply (prototype): inside an engine mesh range the register
    // packets are held back and each draw takes its registers from the engine record instead;
    // the held packets after the range's last draw are applied at its end.
    Liverpool::EngineRecordWalk walk; // the GPU thread's
    std::unordered_map<u32, u64> audit; // register -> draws where the held packets' value differs
    unsigned shown = 0;
    u32 calls = 0;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};
EngineDrawCheck g_edraw;
constexpr int kEdrawFields = 51; // the fixed fields; the pixel inputs (51-83), then the user data follow
constexpr int kEdrawUserData = 84;

template <typename T>
u32 RawReg(const T& reg) {
    static_assert(sizeof(T) >= sizeof(u32));
    u32 raw;
    std::memcpy(&raw, &reg, sizeof(raw));
    return raw;
}

// The user data dword `half` of the pair at `slot`, or `engine` when the stage has no such slot.
u32 UserDataPair(const UserData& data, u32 slot, u32 engine, u32 half) {
    return slot + 1 < data.size() ? data[slot + half] : engine;
}

bool EngineDrawApplyOn();

void EngineDrawCompare(const Regs& regs, const PM4CmdDrawIndex2& draw) {
    auto& c = g_edraw;
    if (!c.active && !EngineDrawApplyOn()) {
        return;
    }
    if (!c.active) {
        // Apply mode: nothing to compare, the window below still reports.
    } else if (!c.pending) {
        ++c.without;
    } else {
        c.pending = false;
        ++c.checked;
        c.tables += c.words[14] < 15 && c.words[17] < 15;
        u32 decoded[kEdrawFields] = {
            SPARTAN_EDRAW_MAGIC,
            RawReg(regs.polygon_control) & 0x393fffu,
            RawReg(regs.depth_control) & 0xc07007ffu,
            RawReg(regs.stencil_ref_front),
            RawReg(regs.stencil_control) & 0xffffffu,
            RawReg(regs.color_target_mask),
            static_cast<u32>(regs.primitive_type) & 0x3f,
            regs.index_buffer_type.raw,
            static_cast<u32>(regs.ps_program.address),
            static_cast<u32>(regs.ps_program.address >> 32),
            static_cast<u32>(regs.vs_program.address),
            static_cast<u32>(regs.vs_program.address >> 32),
            draw.index_base_lo & ~1u,
            draw.index_base_hi,
            c.words[14], // the slots themselves are the engine's; their user data is compared
            UserDataPair(regs.ps_program.user_data, c.words[14], c.words[15], 0),
            UserDataPair(regs.ps_program.user_data, c.words[14], c.words[16], 1),
            c.words[17],
            UserDataPair(regs.vs_program.user_data, c.words[17], c.words[18], 0),
            UserDataPair(regs.vs_program.user_data, c.words[17], c.words[19], 1),
        };
        // The stencil registers matter only with the stencil on (depth control bit 0).
        const bool stencil = c.words[2] & 1;
        for (int i = 0; i < 12; ++i) {
            decoded[20 + i] = regs.reg_array[spartanport_edraw_ps_regs[i]];
        }
        for (int i = 0; i < 7; ++i) {
            decoded[32 + i] = regs.reg_array[spartanport_edraw_vs_regs[i]];
        }
        // Target 0's blend is written only with some target on.
        decoded[39] = c.words[5] ? regs.reg_array[0xa1e0] & 0xffff1fffu : c.words[39];
        decoded[40] = regs.reg_array[0xa102];
        // Occlusion count control and blend constants: the engine's copy holds a value only after
        // its writer ran on this thread (word 46: bit 0 occlusion, bit 1 blend constants).
        const u32 late = c.words[46];
        decoded[41] = late & 1 ? regs.reg_array[0xa001] : c.words[41];
        // The constants matter only when target 0 blends (bit 30) with a constant factor (13-16).
        const u32 blend = c.words[39];
        bool constant = false;
        for (int shift : {0, 8, 16, 24}) {
            const u32 factor = blend >> shift & 0x1f;
            constant |= factor >= 13 && factor <= 16;
        }
        constant &= (blend >> 30 & 1) != 0;
        c.blend_constant_draws += constant;
        for (int i = 0; i < 4; ++i) {
            decoded[42 + i] = late & 2 && constant ? regs.reg_array[0xa105 + i] : c.words[42 + i];
        }
        decoded[46] = late;
        // Target 1's blend is written only when the target mask reaches target 1.
        decoded[47] = c.words[5] >> 4 ? regs.reg_array[0xa1e1] & 0xffff1fffu : c.words[47];
        decoded[48] = regs.reg_array[0xa10d];
        decoded[49] = late & 4 ? regs.num_instances.num_instances : c.words[49];
        decoded[50] = late & 8 ? regs.reg_array[0xa204] : c.words[50];
        // The pixel shader's input controls, as many as the engine last wrote on this thread.
        if (late & 16) {
            // Only the inputs the pixel shader interpolates (SPI_PS_IN_CONTROL bits 0-5).
            const u32 n = std::min<u32>(c.words[51], regs.reg_array[0xa1b6] & 0x3f);
            ++c.inputs_checked;
            for (u32 i = 0; i < n; ++i) {
                if (regs.reg_array[0xa191 + i] != c.words[52 + i]) {
                    ++c.inputs_differ;
                    break;
                }
            }
        }
        // Registers the SDK derives from the shader pair (clip control, the pixel shader's inputs):
        // kept from the pair's first draw, compared on the next ones.
        static constexpr u32 pair_regs[] = {0xa204, 0xa191, 0xa192, 0xa193, 0xa194, 0xa195,
                                            0xa196, 0xa197, 0xa198, 0xa199, 0xa19a};
        // Only the pixel shader's interpolated inputs count (SPI_PS_IN_CONTROL bits 0-5); the
        // registers past them keep an earlier shader's values.
        const u32 inputs = regs.reg_array[0xa1b6] & 0x3f;
        std::array<u32, std::size(pair_regs)> now{};
        for (size_t i = 0; i < now.size(); ++i) {
            now[i] = i == 0 || i - 1 < inputs ? regs.reg_array[pair_regs[i]] : 0;
        }
        const u64 pair = (u64(c.words[8]) | u64(c.words[9]) << 32) * 0x9e3779b97f4a7c15ull ^
                         (u64(c.words[10]) | u64(c.words[11]) << 32);
        const auto [it, first] = c.pairs.try_emplace(pair, now);
        if (!first && it->second != now) {
            ++c.pair_differ;
            if (c.shown < 16) {
                ++c.shown;
                for (size_t i = 0; i < now.size(); ++i) {
                    if (it->second[i] != now[i]) {
                        std::printf("Engine draw check: pair register 0x%04x first 0x%08x now 0x%08x\n",
                                    pair_regs[i], it->second[i], now[i]);
                    }
                }
            }
        }
        // User data the engine context still holds (words 84-117: 16 vertex values and their mask,
        // then 16 pixel values and their mask).
        for (int s = 0; s < 2; ++s) {
            const u32* expect = c.words.data() + kEdrawUserData + 17 * s;
            const auto& data = s ? regs.ps_program.user_data : regs.vs_program.user_data;
            // Only the user data the shader reads (RSRC2 bits 1-5, USER_SGPR); the rest keeps
            // whatever an earlier draw left.
            const u32 used = regs.reg_array[s ? 0x2c0b : 0x2c4b] >> 1 & 0x1f;
            for (u32 i = 0; i < std::min<u32>(used, 16); ++i) {
                if (!(expect[16] >> i & 1)) {
                    ++c.ud_uncovered[16 * s + i];
                    // The register keeps the last value written: an earlier engine value, if any.
                    c.ud_stale_differ[16 * s + i] += data[i] != c.ud_last[16 * s + i];
                    continue;
                }
                ++c.ud_known[16 * s + i];
                if (data[i] != expect[i]) {
                    ++c.ud_differ[16 * s + i];
                    if (c.shown < 24) {
                        ++c.shown;
                        std::printf("Engine draw check: %s user data %u engine 0x%08x decoded 0x%08x\n",
                                    s ? "ps" : "vs", i, expect[i], data[i]);
                    }
                }
            }
            for (u32 i = 0; i < 16; ++i) {
                if (expect[16] >> i & 1) {
                    c.ud_last[16 * s + i] = expect[i];
                }
            }
        }
        for (int i = 1; i < kEdrawFields; ++i) {
            if (decoded[i] == c.words[i] || (!stencil && (i == 3 || i == 4 || i == 48))) {
                continue;
            }
            ++c.differ[i];
            if (c.shown < 16) {
                ++c.shown;
                std::printf("Engine draw check: field %d engine 0x%08x decoded 0x%08x\n", i, c.words[i], decoded[i]);
            }
        }
    }
    // The clock is read every 1024 draws: per draw it was 2 % of this thread.
    if ((++c.calls & 1023) != 0) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - c.window).count();
    if (secs < 5.0) {
        return;
    }
    static constexpr const char* names[kEdrawFields] = {
        "", "polygon", "depth", "stencil ref", "stencil", "target mask", "primitive", "index type",
        "ps lo", "ps hi", "vs lo", "vs hi", "indices lo", "indices hi", "ps slot", "ps table lo",
        "ps table hi", "vs slot", "vs table lo", "vs table hi", "ps pgm lo", "ps pgm hi", "ps rsrc1",
        "ps rsrc2", "z format", "color format", "ps input ena", "ps input addr", "ps in control",
        "baryc", "db shader control", "cb shader mask", "vs pgm lo", "vs pgm hi", "vs rsrc1", "vs rsrc2",
        "vs out config", "pos format", "vs out control", "blend 0", "index offset", "occlusion",
        "blend red", "blend green", "blend blue", "blend alpha", "late known", "blend 1", "stencil back", "instances", "clip"};
    std::string list;
    for (int i = 1; i < kEdrawFields; ++i) {
        char item[48];
        std::snprintf(item, sizeof(item), " %s %llu,", names[i], static_cast<unsigned long long>(c.differ[i]));
        list += item;
    }
    std::printf("Engine draw check: %.0f draws/s compared (%.0f/s with both tables), %.0f/s without engine "
                "state; %zu shader pairs, %llu draws whose pair registers changed; differ:%s\n",
                c.checked / secs, c.tables / secs, c.without / secs, c.pairs.size(),
                static_cast<unsigned long long>(c.pair_differ), list.c_str());
    std::string ud;
    for (int i = 0; i < 32; ++i) {
        if (!c.ud_known[i] && !c.ud_uncovered[i]) {
            continue;
        }
        char item[64];
        std::snprintf(item, sizeof(item), " %s%d %llu/%llu/%llu/%llu,", i < 16 ? "vs" : "ps", i & 15,
                      static_cast<unsigned long long>(c.ud_differ[i]),
                      static_cast<unsigned long long>(c.ud_known[i]),
                      static_cast<unsigned long long>(c.ud_uncovered[i]),
                      static_cast<unsigned long long>(c.ud_stale_differ[i]));
        ud += item;
    }
    std::printf("Engine draw check: user data differ/known/uncovered/uncovered not the last engine value:%s\n",
                ud.c_str());
    std::printf("Engine draw check: %llu draws blend with a constant factor; pixel inputs differ in %llu of %llu\n",
                static_cast<unsigned long long>(c.blend_constant_draws),
                static_cast<unsigned long long>(c.inputs_differ),
                static_cast<unsigned long long>(c.inputs_checked));
    c.blend_constant_draws = c.inputs_differ = c.inputs_checked = 0;
    std::printf("Engine draw apply: %.0f records/s applied, %.0f packets/s held, %.0f draws/s without a record, "
                "%.0f submissions/s ending inside a range; %.0f/s jumped to their draw, %.0f/s refused, "
                "%llu packets a jump would lose, %.0f/s occlusion dumps written for jumps\n",
                c.walk.applied / secs, c.walk.held / secs, c.walk.unrecorded / secs, c.walk.open_ends / secs,
                c.walk.skipped / secs, c.walk.skip_refused / secs,
                static_cast<unsigned long long>(c.walk.skip_unsafe), c.walk.dumps / secs);
    c.walk.applied = c.walk.held = c.walk.unrecorded = c.walk.open_ends = 0;
    c.walk.skipped = c.walk.skip_refused = c.walk.skip_unsafe = c.walk.dumps = 0;
    std::vector<std::pair<u64, u32>> top;
    for (const auto& [reg, n] : c.audit) {
        top.emplace_back(n, reg);
    }
    std::sort(top.begin(), top.end(), std::greater<>());
    std::string audit;
    for (size_t i = 0; i < std::min<size_t>(top.size(), 24); ++i) {
        char item[40];
        std::snprintf(item, sizeof(item), " 0x%04x %llu,", top[i].second, static_cast<unsigned long long>(top[i].first));
        audit += item;
    }
    std::printf("Engine draw apply: registers whose held value differs at a draw (%zu):%s\n", top.size(), audit.c_str());
    c.audit.clear();
    std::fflush(stdout);
    c.checked = c.without = c.tables = c.pair_differ = 0;
    c.differ.fill(0);
    c.ud_differ.fill(0);
    c.ud_known.fill(0);
    c.ud_uncovered.fill(0);
    c.ud_stale_differ.fill(0);
    c.window = now;
}

// SPARTAN_ENGINE_DRAW_CHECK=apply applies the record; =audit also audits it (costly).
const char* EngineDrawMode() {
    static const char* value = std::getenv("SPARTAN_ENGINE_DRAW_CHECK");
    return value ? value : "";
}
bool EngineDrawApplyOn() {
    static const bool on = !std::strcmp(EngineDrawMode(), "apply") || !std::strcmp(EngineDrawMode(), "audit");
    return on;
}
bool EngineDrawAuditOn() {
    static const bool on = !std::strcmp(EngineDrawMode(), "audit");
    return on;
}

// The register packets the engine record replaces inside a mesh range.
bool EngineDrawHeld(PM4ItOpcode opcode) {
    switch (opcode) {
    case PM4ItOpcode::SetContextReg:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexType:
        return true;
    default:
        return false;
    }
}
bool EngineStateNop(const PM4Header* header) {
    if (header->type3.opcode != PM4ItOpcode::Nop || header->type3.NumWords() < 2) {
        return false;
    }
    const u32 magic = *reinterpret_cast<const u32*>(header + 1);
    return magic == SPARTAN_ESTATE_MAGIC || magic == SPARTAN_ESTATE_RANGE_MAGIC;
}
bool EngineStateCheckOn() {
    static const bool on = [] {
        const char* value = std::getenv("SPARTAN_ENGINE_DRAW_STATE");
        return value && !std::strcmp(value, "check");
    }();
    return on;
}
// Check mode: the writer's own SetContextReg packets follow its state NOP; counts the pairs they
// disagree with or do not write (main walker only; dcb starts at the NOP).
void EngineStateCheck(std::span<const u32> dcb) {
    static u64 nops, pairs, wrong, missing;
    static auto window = std::chrono::steady_clock::now();
    const auto* header = reinterpret_cast<const PM4Header*>(dcb.data());
    const u32* w = dcb.data() + 1;
    if (w[0] != SPARTAN_ESTATE_MAGIC) {
        return;
    }
    const u32 n = std::min<u32>((header->type3.NumWords() - 1) / 2, 32);
    bool found[32] = {};
    u32 at = header->type3.NumWords() + 1;
    for (int k = 0; k < 8 && at < dcb.size(); ++k) {
        const auto* next = reinterpret_cast<const PM4Header*>(dcb.data() + at);
        if (next->type != 3 || (next->type3.opcode != PM4ItOpcode::SetContextReg &&
                                next->type3.opcode != PM4ItOpcode::SetShReg)) {
            break;
        }
        const u32 c = next->type3.NumWords();
        const u32* p = dcb.data() + at + 1;
        const u32 base = next->type3.opcode == PM4ItOpcode::SetShReg ? Regs::ShRegWordOffset
                                                                      : Regs::ContextRegWordOffset;
        for (u32 j = 0; j + 1 < c; ++j) {
            const u32 reg = base + (p[0] & 0xffff) + j;
            for (u32 i = 0; i < n; ++i) {
                if (w[1 + 2 * i] == reg) {
                    found[i] = true;
                    wrong += w[2 + 2 * i] != p[1 + j];
                }
            }
        }
        at += c + 1;
    }
    ++nops;
    pairs += n;
    for (u32 i = 0; i < n; ++i) {
        missing += !found[i] && w[1 + 2 * i] < Regs::NumRegs; // extent pseudo registers have no packet
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - window >= std::chrono::seconds(5)) {
        std::printf("Engine state check: %llu NOPs, %llu pairs, %llu wrong, %llu not written by the writer\n",
                    (unsigned long long)nops, (unsigned long long)pairs, (unsigned long long)wrong,
                    (unsigned long long)missing);
        std::fflush(stdout);
        window = now;
    }
}

// Stage 6: SPARTAN_ENGINE_SYNC=1 signals the engine's end-of-pipe events from its sync NOP (the
// packet is skipped); "check" keeps the packet after the NOP and counts the fields that differ.
int EngineSyncMode() {
    static const int mode = [] {
        const char* value = std::getenv("SPARTAN_ENGINE_SYNC");
        return !value ? 0 : !std::strcmp(value, "1") ? 1 : !std::strcmp(value, "check") ? 2 : 0;
    }();
    return mode;
}
// The packets the sync NOP stands for: EOP (type 3 header 0xc0044700, event index 5) and EOS (header
// 0xc0034800 plus the shader type bit, event index 6).
std::array<u32, 6> EngineSyncEop(const u32* w) {
    return {0xc0044700u, ((w[7] >> 8) & 0x3fu) | 0x500u, w[2],
            (w[3] & 0xffffu) | (w[7] & 3u) << 24 | (w[4] & 7u) << 29, w[5], w[6]};
}
std::array<u32, 5> EngineSyncEos(const u32* w) {
    return {0xc0034800u | ((w[7] >> 16) & 2u), ((w[7] >> 8) & 0x3fu) | 0x600u, w[2],
            (w[3] & 0xffffu) | (w[4] & 7u) << 29, w[5]};
}
// WAIT_REG_MEM (header 0xc0053c00, poll interval 10, as the engine writes it).
std::array<u32, 7> EngineSyncWait(const u32* w) {
    return {0xc0053c00u, w[4], w[2], w[3], w[5], w[6], 10u};
}
void EngineSyncCheck(std::span<const u32> dcb) {
    static u64 nops[2], wrong[2], missing[2];
    static auto window = std::chrono::steady_clock::now();
    const auto* header = reinterpret_cast<const PM4Header*>(dcb.data());
    const u32* w = dcb.data() + 1;
    const u32 at = header->type3.NumWords() + 1;
    if (w[1] == SPARTAN_SYNC_WAIT) {
        static u64 waits, waits_wrong;
        ++waits;
        const auto mine = EngineSyncWait(w);
        waits_wrong += at + 7 > dcb.size() || !std::equal(mine.begin(), mine.end(), dcb.data() + at);
        static auto shown = std::chrono::steady_clock::now();
        if (const auto now = std::chrono::steady_clock::now(); now - shown >= std::chrono::seconds(5)) {
            std::printf("Engine sync check: WAIT %llu NOPs, %llu wrong or without their packet\n",
                        (unsigned long long)waits, (unsigned long long)waits_wrong);
            shown = now;
        }
        return;
    }
    const bool eos = w[1] == SPARTAN_SYNC_EOS;
    const u32 words = eos ? 5 : 6;
    ++nops[eos];
    if (at + words > dcb.size()) {
        ++missing[eos];
    } else {
        // The engine's packet follows the NOP word for word (EOS: its header carries the shader type).
        const u32* real = dcb.data() + at;
        if (eos) {
            const auto mine = EngineSyncEos(w);
            missing[eos] += (real[0] & ~2u) != 0xc0034800u;
            wrong[eos] += (real[0] & ~2u) == 0xc0034800u && !std::equal(mine.begin(), mine.end(), real);
        } else {
            const auto mine = EngineSyncEop(w);
            missing[eos] += real[0] != 0xc0044700u;
            // the cache action bits (event control above bit 11, bit 16 of the data control) are not carried
            wrong[eos] += real[0] == 0xc0044700u &&
                          ((real[1] & 0xfffu) != mine[1] || real[2] != mine[2] || (real[3] & ~0x10000u) != mine[3] ||
                           real[4] != mine[4] || real[5] != mine[5]);
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - window >= std::chrono::seconds(5)) {
        std::printf("Engine sync check: EOP %llu NOPs, %llu wrong, %llu without their packet; "
                    "EOS %llu NOPs, %llu wrong, %llu without their packet\n",
                    (unsigned long long)nops[0], (unsigned long long)wrong[0], (unsigned long long)missing[0],
                    (unsigned long long)nops[1], (unsigned long long)wrong[1], (unsigned long long)missing[1]);
        std::fflush(stdout);
        window = now;
    }
}

// Writes the engine record's registers into regs, as the Gnm writers the record mirrors would,
// with their dirty marks; the checksum folds the record once (every walker does the same).
void EngineDrawApplyRecord(const u32* w, u32 size, Regs& regs, u64& checksum, RegDirty* dirty) {
    // Only changed registers are written and marked: the blocks handed to the recording thread
    // stay those the engine actually changed. A scan of the buffer alone does not know the old
    // values: it takes every write, and what it changes is seen when it is applied.
    const bool every_write = dirty && dirty->masks;
    const auto context = [&](u32 reg, std::initializer_list<u32> values) {
        for (const u32 value : values) {
            if (every_write || regs.reg_array[reg] != value) {
                regs.reg_array[reg] = value;
                if (dirty) {
                    dirty->Mark(reg, 1);
                }
            }
            ++reg;
        }
    };
    const auto& sh = context; // register numbers are word offsets in every range
    const u32 late = w[46];
    if (late & SPARTAN_EDRAW_PAIRS_ONLY) {
        // The depth funnel's record: the registers its Gnm writers wrote, in order.
        const u32 room = size > SPARTAN_EDRAW_WORDS ? (size - SPARTAN_EDRAW_WORDS - 1) / 2 : 0;
        const u32 n = std::min<u32>({w[SPARTAN_EDRAW_WORDS], SPARTAN_EDRAW_PAIRS_MAX, room});
        const u32* pair = w + SPARTAN_EDRAW_WORDS + 1;
        for (u32 i = 0; i < n; ++i, pair += 2) {
            if (pair[0] < Regs::NumRegs) {
                context(pair[0], {pair[1]});
            }
            checksum = (checksum ^ (u64(pair[0]) << 32 | pair[1])) * 0x9E3779B97F4A7C15ull;
            checksum ^= checksum >> 29;
        }
        return;
    }
    context(0xa205, {w[1]});
    context(0xa200, {w[2]});
    context(0xa10b, {w[4]});
    context(0xa10c, {w[3], w[48]});
    context(0xa08e, {w[5]});
    if (w[5] || late & 32) {
        context(0xa1e0, {w[39]});
    }
    if (w[5] >> 4 || late & 64) {
        context(0xa1e1, {w[47]});
    }
    context(0xa102, {w[40]});
    if (late & 1) {
        context(0xa001, {w[41]});
    }
    if (late & 2) {
        context(0xa105, {w[42], w[43], w[44], w[45]});
    }
    if (late & 128) {
        context(0xa000, {w[SPARTAN_EDRAW_RENDER_WORD]});
    }
    if (late & 8) {
        context(0xa204, {w[50]});
    }
    if (late & 16) {
        for (u32 i = 0; i < std::min<u32>(w[51], 32); ++i) {
            context(0xa191 + i, {w[52 + i]});
        }
    }
    // The shader stage blocks, as sceGnmSetPsShader and sceGnmSetVsShader write them.
    if (late & SPARTAN_EDRAW_NULL_PS) {
        sh(0x2c08, {0, 0});
        context(0xa203, {0});
    } else {
        sh(0x2c08, {w[20], 0});
        sh(0x2c0a, {w[22], w[23]});
        context(0xa1c4, {w[24], w[25]});
        context(0xa1b3, {w[26], w[27]});
        context(0xa1b6, {w[28]});
        context(0xa1b8, {w[29]});
        context(0xa203, {w[30]});
        context(0xa08f, {w[31]});
    }
    sh(0x2c48, {w[32], 0});
    sh(0x2c4a, {w[34], w[35]});
    context(0xa1b1, {w[36]});
    context(0xa1c3, {w[37]});
    context(0xa207, {w[38]});
    context(0xc242, {w[6]});
    if (every_write || regs.index_buffer_type.raw != w[7]) {
        regs.index_buffer_type.raw = w[7];
        if (dirty) {
            dirty->MarkField(regs, regs.index_buffer_type);
        }
    }
    if (late & 4 && (every_write || regs.num_instances.num_instances != w[49])) {
        regs.num_instances.num_instances = w[49];
        if (dirty) {
            dirty->MarkField(regs, regs.num_instances);
        }
    }
    // User data: vertex (0x2c4c) then pixel (0x2c0c), the slots the engine knows.
    for (int s = 0; s < 2; ++s) {
        const u32* expect = w + kEdrawUserData + 17 * s;
        for (u32 i = 0; i < 16; ++i) {
            if (expect[16] >> i & 1) {
                sh((s ? 0x2c0c : 0x2c4c) + i, {expect[i]});
            }
        }
    }
    // Four independent lanes over 64-bit pairs: the plain per-word hash is a ~600-cycle serial
    // multiply chain per draw on stage A (sampler 2026-12-16). Every walker calls this function.
    // The skip distance is left out: it depends on where the record sits, not on the state.
    static_assert(SPARTAN_EDRAW_STATE_WORDS % 2 == 0 && SPARTAN_EDRAW_STATE_WORDS % 8 <= 6);
    u64 lane[4] = {checksum, checksum ^ 1, checksum ^ 2, checksum ^ 3};
    u32 i = 0;
    for (; i + 8 <= SPARTAN_EDRAW_STATE_WORDS; i += 8) {
        for (u32 l = 0; l < 4; ++l) {
            u64 v;
            std::memcpy(&v, w + i + 2 * l, sizeof(v));
            lane[l] = (lane[l] ^ v) * 0x9E3779B97F4A7C15ull;
            lane[l] ^= lane[l] >> 29;
        }
    }
    for (u32 l = 0; i < SPARTAN_EDRAW_STATE_WORDS; i += 2, ++l) {
        u64 v;
        std::memcpy(&v, w + i, sizeof(v));
        lane[l] = (lane[l] ^ v) * 0x9E3779B97F4A7C15ull;
        lane[l] ^= lane[l] >> 29;
    }
    checksum = lane[0] ^ lane[1] * 3 ^ lane[2] * 5 ^ lane[3] * 7;
}

// The last value each held packet wrote, against regs after the record: what decoding would have
// left at this draw and the record did not (diagnostic of the apply prototype).
void EngineDrawAudit(const Liverpool::EngineRecordWalk& walk, const Regs& regs) {
    std::unordered_map<u32, u32> last;
    for (const auto* header : walk.tail) {
        const auto opcode = header->type3.opcode.Value();
        const auto* payload = reinterpret_cast<const u32*>(header + 1);
        if (opcode == PM4ItOpcode::NumInstances) {
            last[0x10000] = payload[0];
            continue;
        }
        if (opcode == PM4ItOpcode::IndexType) {
            last[0x10001] = payload[0];
            continue;
        }
        if (EngineStateNop(header)) {
            if (payload[0] == SPARTAN_ESTATE_RANGE_MAGIC) {
                for (u32 i = 2; i < header->type3.NumWords(); ++i) {
                    last[payload[1] + i - 2] = payload[i];
                }
                continue;
            }
            for (u32 i = 1; i + 1 < header->type3.NumWords(); i += 2) {
                last[payload[i]] = payload[i + 1];
            }
            continue;
        }
        const u32 base = opcode == PM4ItOpcode::SetContextReg ? Regs::ContextRegWordOffset
                         : opcode == PM4ItOpcode::SetShReg    ? Regs::ShRegWordOffset
                                                              : Regs::UconfigRegWordOffset;
        const u32 count = header->type3.NumWords();
        for (u32 i = 0; i + 1 < count; ++i) {
            last[base + (payload[0] & 0xffff) + i] = payload[1 + i];
        }
    }
    for (const auto& [reg, value] : last) {
        const u32 now = reg == 0x10000   ? regs.num_instances.num_instances
                        : reg == 0x10001 ? regs.index_buffer_type.raw
                        : reg < Regs::NumRegs ? regs.reg_array[reg]
                                              : value;
        if (now != value) {
            ++(*walk.audit)[reg];
        }
    }
}
} // namespace

void Liverpool::EndGraphicsWalk(EngineRecordWalk& walk, Regs& regs, u64& checksum, RegDirty* dirty) {
    walk.open_ends += walk.in_mesh;
    for (const auto* held : walk.tail) {
        ApplyGraphicsRegisterPacket(regs, held, checksum, dirty);
    }
    walk.tail.clear();
    walk.in_mesh = walk.in_rect = false;
    walk.recorded = false;
}

void Liverpool::ApplyGraphicsPacket(EngineRecordWalk& walk, Regs& regs, const PM4Header* header,
                                    u64& checksum, RegDirty* dirty) {
    if (!EngineDrawApplyOn()) [[likely]] {
        ApplyGraphicsRegisterPacket(regs, header, checksum, dirty);
        return;
    }
    const PM4ItOpcode opcode = header->type3.opcode;
    if (walk.in_mesh && (EngineDrawHeld(opcode) || EngineStateNop(header))) {
        walk.tail.push_back(header);
        ++walk.held;
        return;
    }
    const auto flush = [&] {
        for (const auto* held : walk.tail) {
            ApplyGraphicsRegisterPacket(regs, held, checksum, dirty);
        }
        walk.tail.clear();
    };
    if (opcode == PM4ItOpcode::Nop && header->type3.NumWords() >= 1) {
        const auto* words = reinterpret_cast<const u32*>(header + 1);
        switch (words[0]) {
        case SPARTAN_NMESH_BEGIN_MAGIC:
            walk.in_mesh = true;
            walk.recorded = false;
            walk.tail.clear();
            break;
        case SPARTAN_NMESH_END_MAGIC:
            // The held packets after the range's last draw: the state the range leaves.
            flush();
            walk.in_mesh = false;
            break;
        case SPARTAN_EDRAW_MAGIC:
            // The record may sit before the engine's flush: the held packets up to the draw are
            // dropped (and audited) there.
            // Outside a range only a reserved record counts (the rectangle funnel's): it holds the
            // packets up to its draw like a range does.
            if (!walk.in_mesh && header->type3.NumWords() >= SPARTAN_EDRAW_WORDS &&
                words[SPARTAN_EDRAW_SKIP_WORD]) {
                walk.in_mesh = walk.in_rect = true;
                walk.tail.clear();
            }
            if (walk.in_mesh && header->type3.NumWords() >= SPARTAN_EDRAW_WORDS) {
                EngineDrawApplyRecord(words, header->type3.NumWords(), regs, checksum, dirty);
                walk.recorded = true;
                walk.skip = words[SPARTAN_EDRAW_SKIP_WORD];
                ++walk.applied;
            }
            break;
        default:
            break;
        }
    } else if (walk.in_mesh && IsDrawOpcode(opcode)) {
        // A draw without an engine record takes the held packets first.
        if (walk.recorded) {
            if (walk.audit) {
                EngineDrawAudit(walk, regs);
            }
            walk.tail.clear();
        } else if (!walk.tail.empty()) {
            ++walk.unrecorded;
            flush();
        }
        walk.recorded = false;
        if (walk.in_rect) {
            walk.in_mesh = walk.in_rect = false;
        }
    }
    ApplyGraphicsRegisterPacket(regs, header, checksum, dirty);
}

u32 Liverpool::WriteRecordDumps(const u32* record) {
    const u32 dumps = std::min<u32>(record[SPARTAN_EDRAW_DUMP_WORD], SPARTAN_EDRAW_MAX_DUMPS);
    for (u32 d = 0; d < dumps; ++d) {
        const u32* address = record + SPARTAN_EDRAW_DUMP_WORD + 1 + 2 * d;
        DumpOcclusionCounters(reinterpret_cast<u64*>((u64(address[1]) << 32u) | u64(address[0])));
    }
    return dumps;
}

u32 Liverpool::RecordJump(std::span<const u32> left, u32 skip) {
    if (skip == 0 || skip >= left.size()) {
        return 0;
    }
    const auto* target = reinterpret_cast<const PM4Header*>(left.data() + skip);
    const bool draw = target->type == 3 && (target->type3.opcode == PM4ItOpcode::DrawIndex2 ||
                                            target->type3.opcode == PM4ItOpcode::DrawIndexAuto);
    return draw ? skip : 0;
}

// Keep in step with ProcessGraphics: Registers only for what its switch ignores.
Liverpool::PacketUse Liverpool::UseOf(const PM4Header* header) {
    const u32 count = header->type3.NumWords();
    const auto* payload = reinterpret_cast<const u32*>(header + 1);
    switch (header->type3.opcode) {
    case PM4ItOpcode::Nop: {
        // The game's own padding and labels, except a flip; SpartanPort's NOPs start with 0x5350.
        if (count < 1 || header->type3.count.Value() == 0 ||
            (payload[0] != static_cast<u32>(PM4CmdNop::PayloadType::PatchedFlip) &&
             (payload[0] >> 16) != 0x5350)) {
            return PacketUse::Registers;
        }
        switch (payload[0]) {
        case SPARTAN_EDRAW_MAGIC:
        case SPARTAN_RECT_BEGIN_MAGIC:
        case SPARTAN_NMESH_BEGIN_MAGIC:
        case SPARTAN_NMESH_END_MAGIC:
        case SPARTAN_MESH_BEGIN_MAGIC:
        case SPARTAN_MESH_END_MAGIC:
        case SPARTAN_ESTATE_MAGIC:
        case SPARTAN_ESTATE_RANGE_MAGIC:
            return PacketUse::Carry;
        default:
            return PacketUse::Act;
        }
    }
    case PM4ItOpcode::ContextControl:
    case PM4ItOpcode::ClearState:
    case PM4ItOpcode::SetConfigReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::SetPredication:
    case PM4ItOpcode::IndexType:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexBase:
    case PM4ItOpcode::IndexBufferSize:
        return PacketUse::Registers;
    case PM4ItOpcode::SetContextReg: {
        // The targets' sizes come in a NOP behind some of these.
        const u32 reg = Regs::ContextRegWordOffset + (payload[0] & 0xffff);
        constexpr u32 stride = ContextRegs::CbColor1Base - ContextRegs::CbColor0Base;
        const auto of_target = [reg](u32 first) {
            return reg >= first && reg < first + stride * NUM_COLOR_BUFFERS && (reg - first) % stride == 0;
        };
        return of_target(ContextRegs::CbColor0Base) || of_target(ContextRegs::CbColor0Cmask) ||
                       reg == ContextRegs::DbZInfo
                   ? PacketUse::Carry
                   : PacketUse::Registers;
    }
    case PM4ItOpcode::SetShReg:
        return (payload[0] & 0xffff) >= 0x200 ? PacketUse::Carry : PacketUse::Registers;
    case PM4ItOpcode::EventWrite: {
        const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
        return event->event_index.Value() == EventIndex::ZpassDone &&
                       event->event_type.Value() == EventType::PixelPipeStatDump
                   ? PacketUse::Carry
                   : PacketUse::Registers;
    }
    case PM4ItOpcode::IndirectBuffer: // decoded here only, register writes included
    case PM4ItOpcode::CondExec:
        return PacketUse::Decode;
    default:
        return PacketUse::Act;
    }
}

Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, std::span<const u32> ccb,
                                           u64 seq, std::shared_ptr<void> prep) {
    FIBER_ENTER(dcb_task_name);
    // Top-level buffers enqueued for the draw preparation workers (nested IBs are not).
    Vulkan::DrawPreparation* draw_prep =
        seq != NoSeq && rasterizer ? &rasterizer->GetDrawPreparation() : nullptr;
    if (draw_prep) {
        gfx_reg_checksum = 0; // of this buffer alone, so that it can be computed ahead
        draw_prep->BeginSubmission(std::move(prep), seq, regs, gfx_state);
    }
    if (seq != NoSeq && rasterizer) {
        rasterizer->SetArenaCopy(SpartanArena::For(seq)); // spartanport: arena mirror
    }
    static const bool dcb_stats = EmulatorSettingsImpl::Flag("SPARTAN_DCB_STATS", false);
    const int dcb_depth = g_dcb_depth;
    if (dcb_stats) {
        ScanDcb(dcb, dcb_depth);
    }

    cblock.Reset();

    // TODO: potentially, ASCs also can depend on CE and in this case the
    // CE task should be moved into more global scope
    Task ce_task{};

    if (!ccb.empty()) {
        // In case of CCB provided kick off CE asap to have the constant heap ready to use
        ce_task = ProcessCeUpdate(ccb);
        RESUME_GFX(ce_task);
    }

    ++memory_epoch;
    const auto base_addr = reinterpret_cast<uintptr_t>(dcb.data());
    std::array<u32, 7> sync_wait{}; // stage 6: a wait from a sync NOP (lives across yields)
    // spartanport: the diagnostics below look at every packet.
    static const bool every_packet = guest_markers_enabled || EngineDrawAuditOn() || Pm4CountOn() ||
                                     EngineStateCheckOn() || EngineSyncMode() == 2;
    PacketSteps::Reader steps{draw_prep && !every_packet ? draw_prep->Steps(dcb.size())
                                                         : nullptr};
    const auto buffer = dcb;
    while (steps.list || !dcb.empty()) {
        if (steps.list) {
            const auto& step = steps.Next(regs, gfx_reg_checksum, &pipe_dirty);
            if (step.offset == buffer.size()) {
                break;
            }
            // The game wrote these on other cores: waiting for them was a tenth of this thread.
            if (constexpr size_t Ahead = 6; steps.step + Ahead < steps.list->steps.size()) {
                const auto& later = steps.list->steps[steps.step + Ahead];
                __builtin_prefetch(buffer.data() + later.offset);
                if (later.record) {
                    __builtin_prefetch(buffer.data() + later.offset + 1 + SPARTAN_EDRAW_DUMP_WORD);
                }
                if (later.entry) {
                    const auto* entry = reinterpret_cast<const u8*>(
                        &spartanport_native_queue.entries[(later.entry - 1) % SPARTAN_NATIVE_QUEUE_SIZE]);
                    for (size_t at = 0; at < sizeof(SpartanNativeRect); at += 64) {
                        __builtin_prefetch(entry + at);
                    }
                }
            }
            dcb = buffer.subspan(step.offset);
            if (step.record) {
                WriteRecordDumps(reinterpret_cast<const u32*>(dcb.data() + 1));
                continue;
            }
        }
        if (g_pm4_count.tsc_side >= 0) [[unlikely]] {
            g_pm4_count.ticks[g_pm4_count.tsc_side][g_pm4_count.tsc_op] += __rdtsc() - g_pm4_count.tsc_start;
            g_pm4_count.tsc_side = -1;
        }
        ProcessCommands();

        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data());
        const u32 type = header->type;

        switch (type) {
        default:
            UNREACHABLE_MSG("Wrong PM4 type {}", type);
            break;
        case 0:
            UNREACHABLE_MSG("Unimplemented PM4 type 0, base reg: {}, size: {}",
                            header->type0.base.Value(), header->type0.NumWords());
            break;
        case 2:
            // Type-2 packet are used for padding purposes
            dcb = NextPacket(dcb, 1);
            continue;
        case 3:
            const u32 count = header->type3.NumWords();
            const PM4ItOpcode opcode = header->type3.opcode;
            if (Pm4CountOn()) [[unlikely]] {
                ++g_pm4_count.packets[g_pm4_count.in_native ? Pm4Inside : Pm4Outside][static_cast<u32>(opcode) & 0xff];
                if (g_pm4_count.in_native) {
                    Pm4CountRegisters(opcode, header, count);
                } else if (opcode == PM4ItOpcode::Nop && count >= 1) {
                    const u32 first = *reinterpret_cast<const u32*>(header + 1);
                    g_pm4_count.nop_markers += (first >> 16) == 0x5350;
                    g_pm4_count.nop_reserved += first == 0 && count >= SPARTAN_EDRAW_WORDS;
                } else {
                    Pm4CountRegisters(opcode, header, count, g_pm4_count.registers_out);
                }
                Pm4CountReport();
                g_pm4_count.tsc_side = g_pm4_count.in_native ? Pm4Inside : Pm4Outside;
                g_pm4_count.tsc_op = static_cast<u32>(opcode) & 0xff;
                g_pm4_count.tsc_start = __rdtsc();
            }
            if (opcode == PM4ItOpcode::Nop && EngineStateCheckOn() && EngineStateNop(header)) [[unlikely]] {
                EngineStateCheck(dcb);
            }
            if (opcode == PM4ItOpcode::Nop && EngineSyncMode() == 2 && header->type3.NumWords() >= SPARTAN_SYNC_WORDS &&
                dcb[1] == SPARTAN_SYNC_MAGIC) [[unlikely]] {
                EngineSyncCheck(dcb);
            }
            if (!KeepsMemoryEpoch(opcode, reinterpret_cast<const u32*>(header + 1))) {
                ++memory_epoch;
            }
            if (!steps.list) {
                g_edraw.walk.audit = EngineDrawAuditOn() ? &g_edraw.audit : nullptr;
                ApplyGraphicsPacket(g_edraw.walk, regs, header, gfx_reg_checksum, &pipe_dirty);
            }
            if (const u32 skip = std::exchange(g_edraw.walk.skip, 0)) {
                // The record was reserved before the engine's flush: only held packets lie between
                // it and its draw, so they are jumped over (audit mode decodes them and counts any
                // packet a jump would lose).
                auto& walk = g_edraw.walk;
                if (!RecordJump(dcb, skip)) {
                    ++walk.skip_refused;
                } else if (walk.audit) {
                    u32 at = count + 1;
                    while (at < skip) {
                        const auto* held = reinterpret_cast<const PM4Header*>(dcb.data() + at);
                        if (held->type != 3) {
                            walk.skip_unsafe += held->type != 2;
                            ++at;
                            continue;
                        }
                        const auto op = held->type3.opcode.Value();
                        const auto* payload = reinterpret_cast<const u32*>(held + 1);
                        const bool marker = op == PM4ItOpcode::Nop && held->type3.NumWords() >= 1 &&
                                            (payload[0] >> 16) == 0x5350; // SpartanPort NOP magics
                        // 0x2c (the depth funnel's metadata flush): decoding ignores it too.
                        const bool occlusion = op == PM4ItOpcode::EventWrite &&
                                               (payload[0] == 0x138 || payload[0] == 0x139 ||
                                                (held->type3.NumWords() == 1 && (payload[0] & 0x3f) == 0x2c));
                        walk.skip_unsafe += marker || (op != PM4ItOpcode::Nop && op != PM4ItOpcode::SetPredication &&
                                                       !occlusion && !EngineDrawHeld(op));
                        at += held->type3.NumWords() + 1;
                    }
                    walk.skip_unsafe += at != skip;
                } else {
                    walk.dumps += WriteRecordDumps(reinterpret_cast<const u32*>(header + 1));
                    ++walk.skipped;
                    dcb = dcb.subspan(skip);
                    continue;
                }
            }
            // DmaData to 0x3022C does nothing here (skipped below): no need to wait.
            if (rasterizer && !PipelinedOpcode(opcode) &&
                !(opcode == PM4ItOpcode::DmaData &&
                  reinterpret_cast<const PM4DmaData*>(header)->dst_addr_lo == 0x3022C)) {
                rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                // They may write guest memory: not before fences deferred earlier.
                rasterizer->WaitDeferredSignals();
            }
            switch (opcode) {
            case PM4ItOpcode::Nop: {
                const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
                if (nop->header.count.Value() == 0) {
                    break;
                }

                switch (nop->data_block[0]) {
                case PM4CmdNop::PayloadType::PatchedFlip: {
                    // There is no evidence that GPU CP drives flip events by parsing
                    // special NOP packets. For convenience lets assume that it does.
                    // spartanport: after the writes before it (the buffer label: WriteData, which
                    // may still be queued on the draw recording thread).
                    if (rasterizer) {
                        rasterizer->RunInOrder(&SignalFlip, header, sizeof(u32),
                                               SpartanToggle::PipelinedMemoryWrites);
                    } else {
                        Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPush: {
                    if (guest_markers_enabled) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        rasterizer->ScopeMarkerBegin(label, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugColorMarkerPush: {
                    if (guest_markers_enabled) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        const u32 color = *reinterpret_cast<const u32*>(
                            reinterpret_cast<const u8*>(&nop->data_block[1]) + marker_sz);
                        rasterizer->ScopedMarkerInsertColor(label, color, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPop: {
                    if (guest_markers_enabled) {
                        rasterizer->ScopeMarkerEnd(true);
                    }
                    break;
                }
                case SPARTAN_RECT_BEGIN_MAGIC: {
                    // spartanport: a native rectangle draw (spartanport_native_queue.h); an
                    // entry that was overwritten leaves the draw to the emulation.
                    SpartanNativeRect entry;
                    const u64 seq = nop->data_block[1] | u64(nop->data_block[2]) << 32;
                    if (rasterizer && nop->header.count.Value() >= 2 && seq &&
                        spartanport_native_take(&spartanport_native_queue, seq - 1, &entry)) {
                        rasterizer->BeginNativeDraw(entry);
                    }
                    g_pm4_count.in_native = true;
                    break;
                }
                case SPARTAN_ESTATE_MAGIC:
                case SPARTAN_ESTATE_RANGE_MAGIC: {
                    // The compute program's registers go to cs_state, as SetShReg does with them.
                    const u32 n = header->type3.NumWords();
                    const u32* w = nop->data_block;
                    auto* cs = reinterpret_cast<u32*>(&mapped_queues[GfxQueueId].cs_state);
                    constexpr u32 cs_first = Regs::ShRegWordOffset + 0x200;
                    constexpr u32 cs_words = sizeof(ComputeProgram) / 4;
                    const auto put = [&](u32 reg, u32 value) {
                        if (reg >= cs_first && reg < cs_first + cs_words) {
                            cs[reg - cs_first] = value;
                        } else if (reg - SPARTAN_ESTATE_CB_EXTENT < NUM_COLOR_BUFFERS) {
                            last_cb_extent[reg - SPARTAN_ESTATE_CB_EXTENT].raw = value;
                        } else if (reg == SPARTAN_ESTATE_DB_EXTENT) {
                            last_db_extent.raw = value;
                        }
                    };
                    if (w[0] == SPARTAN_ESTATE_RANGE_MAGIC) {
                        for (u32 i = 2; i < n; ++i) {
                            put(w[1] + i - 2, w[i]);
                        }
                    } else {
                        for (u32 i = 1; i + 1 < n; i += 2) {
                            put(w[i], w[i + 1]);
                        }
                    }
                    break;
                }
                case SPARTAN_SYNC_MAGIC: {
                    if (EngineSyncMode() != 1 || header->type3.NumWords() < SPARTAN_SYNC_WORDS) {
                        break;
                    }
                    if (nop->data_block[1] == SPARTAN_SYNC_EOP) {
                        const auto words = EngineSyncEop(nop->data_block);
                        const auto& eop = *reinterpret_cast<const PM4CmdEventWriteEop*>(words.data());
                        if (rasterizer) {
                            if (rasterizer->RunInOrder(&RunEventWriteEop, &eop, sizeof(eop))) {
                                NotePendingFences(eop);
                            }
                        } else {
                            SignalEop(eop);
                        }
                    } else if (nop->data_block[1] == SPARTAN_SYNC_WAIT) {
                        // The wait runs as the engine's packet would (it yields across submits).
                        sync_wait = EngineSyncWait(nop->data_block);
                        header = reinterpret_cast<const PM4Header*>(sync_wait.data());
                        goto wait_reg_mem;
                    } else if (nop->data_block[1] == SPARTAN_SYNC_EOS && rasterizer) {
                        const auto words = EngineSyncEos(nop->data_block);
                        const auto& eos = *reinterpret_cast<const PM4CmdEventWriteEos*>(words.data());
                        if (rasterizer->RunInOrder(&RunEventWriteEos, &eos, sizeof(eos))) {
                            NotePendingFences(eos);
                        }
                    }
                    break;
                }
                case SPARTAN_RECT_END_MAGIC:
                    g_pm4_count.in_native = false;
                    if (rasterizer) {
                        rasterizer->EndNativeDraw();
                    }
                    break;
                case SPARTAN_NMESH_BEGIN_MAGIC: {
                    // spartanport: a native mesh call (path B); an overwritten entry leaves its
                    // draws to the register path.
                    SpartanNativeRect entry;
                    const u64 seq = nop->data_block[1] | u64(nop->data_block[2]) << 32;
                    if (rasterizer) {
                        const bool taken = nop->header.count.Value() >= 2 && seq &&
                                           spartanport_native_take(&spartanport_native_queue, seq - 1, &entry);
                        rasterizer->BeginEngineMesh(taken ? std::optional(entry) : std::nullopt);
                    }
                    g_pm4_count.in_native = true;
                    break;
                }
                case SPARTAN_NMESH_END_MAGIC:
                    g_pm4_count.in_native = false;
                    if (rasterizer) {
                        rasterizer->EndEngineMesh();
                    }
                    break;
                case SPARTAN_EDRAW_MAGIC:
                    // Compared in check mode only: in apply mode the record is the registers.
                    if (!EngineDrawApplyOn() && nop->header.count.Value() + 1 >= SPARTAN_EDRAW_WORDS &&
                        !(nop->data_block[46] & SPARTAN_EDRAW_PAIRS_ONLY)) {
                        std::memcpy(g_edraw.words.data(), &nop->data_block[0], sizeof(g_edraw.words));
                        g_edraw.active = true;
                        g_edraw.pending = true;
                    }
                    break;
                case SPARTAN_MESH_BEGIN_MAGIC:
                case SPARTAN_MESH_END_MAGIC: {
                    // spartanport: marked mesh range (src/native_mesh_hook.h); only measured now.
                    if (nop->header.count.Value() < 2) {
                        break;
                    }
                    const u64 key = nop->data_block[1] | u64(nop->data_block[2]) << 32;
                    const auto* words = reinterpret_cast<const u32*>(header);
                    const auto* base = reinterpret_cast<const u32*>(base_addr);
                    if (nop->data_block[0] == SPARTAN_MESH_BEGIN_MAGIC) {
                        SpartanMeshRanges::Instance().Begin(words + count + 1, base, key);
                    } else {
                        SpartanMeshRanges::Instance().End(words, base, key);
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::ContextControl: {
                break;
            }
            case PM4ItOpcode::ClearState:
            case PM4ItOpcode::SetConfigReg: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetContextReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto reg_addr = Regs::ContextRegWordOffset + set_data->reg_offset;
                const auto* payload = reinterpret_cast<const u32*>(header + 2);

                // In the case of HW, render target memory has alignment as color block operates on
                // tiles. There is no information of actual resource extents stored in CB context
                // regs, so any deduction of it from slices/pitch will lead to a larger surface
                // created. The same applies to the depth targets. Fortunately, the guest always
                // sends a trailing NOP packet right after the context regs setup, so we can use the
                // heuristic below and extract the hint to determine actual resource dims.

                switch (reg_addr) {
                case ContextRegs::CbColor0Base:
                case ContextRegs::CbColor1Base:
                case ContextRegs::CbColor2Base:
                case ContextRegs::CbColor3Base:
                case ContextRegs::CbColor4Base:
                case ContextRegs::CbColor5Base:
                case ContextRegs::CbColor6Base:
                case ContextRegs::CbColor7Base: {
                    const auto col_buf_id = (reg_addr - ContextRegs::CbColor0Base) /
                                            (ContextRegs::CbColor1Base - ContextRegs::CbColor0Base);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const auto nop_offset = header->type3.count;
                    if (nop_offset == 0x0e || nop_offset == 0x0d || nop_offset == 0x0b) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    } else {
                        last_cb_extent[col_buf_id].raw = 0;
                    }
                    break;
                }
                case ContextRegs::CbColor0Cmask:
                case ContextRegs::CbColor1Cmask:
                case ContextRegs::CbColor2Cmask:
                case ContextRegs::CbColor3Cmask:
                case ContextRegs::CbColor4Cmask:
                case ContextRegs::CbColor5Cmask:
                case ContextRegs::CbColor6Cmask:
                case ContextRegs::CbColor7Cmask: {
                    const auto col_buf_id =
                        (reg_addr - ContextRegs::CbColor0Cmask) /
                        (ContextRegs::CbColor1Cmask - ContextRegs::CbColor0Cmask);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const auto nop_offset = header->type3.count;
                    if (nop_offset == 0x04) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    }
                    break;
                }
                case ContextRegs::DbZInfo: {
                    if (header->type3.count == 8) {
                        ASSERT_MSG(payload[20] == 0xc0001000,
                                   "NOP hint is missing in DB setup sequence");
                        last_db_extent.raw = payload[21];
                    } else {
                        last_db_extent.raw = 0;
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::SetShReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto set_size = (count - 1) * sizeof(u32);

                if (set_data->reg_offset >= 0x200 &&
                    set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                    ASSERT(set_size <= sizeof(ComputeProgram));
                    auto* addr = reinterpret_cast<u32*>(&mapped_queues[GfxQueueId].cs_state) +
                                 (set_data->reg_offset - 0x200);
                    std::memcpy(addr, header + 2, set_size);
                } // other SH registers: ApplyGraphicsRegisterPacket
                break;
            }
            case PM4ItOpcode::SetUconfigReg: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetPredication: {
                // spartanport: once; SpartanPort sets it around most draws (~1000 lines a frame).
                static std::once_flag predication_logged;
                std::call_once(predication_logged,
                               [] { LOG_WARNING(Render, "Unimplemented IT_SET_PREDICATION"); });
                break;
            }
            case PM4ItOpcode::IndexType: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::DrawIndex2: {
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                EngineDrawCompare(regs, *reinterpret_cast<const PM4CmdDrawIndex2*>(header));
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw(gfx_state) : nullptr;
                rasterizer->ScopeMarker("gfx:{}:DrawIndex2", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->Draw(true, 0, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndexOffset2: {
                const auto* draw_index_off =
                    reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw(gfx_state) : nullptr;
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexOffset2", fmt::make_format_args(cmd_address),
                    [&] { rasterizer->Draw(true, draw_index_off->index_offset, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndexAuto: {
                const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw(gfx_state) : nullptr;
                rasterizer->ScopeMarker("gfx:{}:DrawIndexAuto", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->Draw(false, 0, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndirect: {
                const auto* draw_indirect = reinterpret_cast<const PM4CmdDrawIndirect*>(header);
                const auto offset = draw_indirect->data_offset;
                const auto stride = sizeof(DrawIndirectArgs);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndirect", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(false, indirect_args_addr, offset, stride, 1, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndirectMulti: {
                const auto* draw_indirect =
                    reinterpret_cast<const PM4CmdDrawIndirectMulti*>(header);
                const auto offset = draw_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndirectMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(false, indirect_args_addr, offset,
                                                 draw_indirect->stride, draw_indirect->count, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirect: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirect*>(header);
                const auto offset = draw_index_indirect->data_offset;
                const auto stride = sizeof(DrawIndexedIndirectArgs);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirect", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(true, indirect_args_addr, offset, stride, 1, 0,
                                                 draw_index_indirect->base_vtx_loc,
                                                 draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectMulti: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectMulti*>(header);
                const auto offset = draw_index_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirectMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(
                            true, indirect_args_addr, offset, draw_index_indirect->stride,
                            draw_index_indirect->count, 0, draw_index_indirect->base_vtx_loc,
                            draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectCountMulti: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectCountMulti*>(header);
                const auto offset = draw_index_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirectCountMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(
                            true, indirect_args_addr, offset, draw_index_indirect->stride,
                            draw_index_indirect->count,
                            draw_index_indirect->count_indirect_enable.Value()
                                ? draw_index_indirect->count_addr
                                : 0,
                            draw_index_indirect->base_vtx_loc, draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DispatchDirect: {
                const auto* dispatch_direct = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
                auto& cs_program = GetCsRegs();
                cs_program.dim_x = dispatch_direct->dim_x;
                cs_program.dim_y = dispatch_direct->dim_y;
                cs_program.dim_z = dispatch_direct->dim_z;
                cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                                   cs_program);
                }
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker("gfx:{}:DispatchDirect", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->DispatchDirect(); });
                break;
            }
            case PM4ItOpcode::DispatchIndirect: {
                const auto* dispatch_indirect =
                    reinterpret_cast<const PM4CmdDispatchIndirect*>(header);
                auto& cs_program = GetCsRegs();
                const auto offset = dispatch_indirect->data_offset;
                const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                                   cs_program);
                }
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DispatchIndirect", fmt::make_format_args(cmd_address),
                    [&] { rasterizer->DispatchIndirect(indirect_args_addr, offset, size); });
                break;
            }
            case PM4ItOpcode::NumInstances:
            case PM4ItOpcode::IndexBase:
            case PM4ItOpcode::IndexBufferSize: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetBase: {
                const auto* set_base = reinterpret_cast<const PM4CmdSetBase*>(header);
                ASSERT(set_base->base_index == PM4CmdSetBase::BaseIndex::DrawIndexIndirPatchTable);
                indirect_args_addr = set_base->Address<u64>();
                break;
            }
            case PM4ItOpcode::EventWrite: {
                const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
                LOG_DEBUG(Render, "Encountered EventWrite: event_type = {}, event_index = {}",
                          magic_enum::enum_name(event->event_type.Value()),
                          magic_enum::enum_name(event->event_index.Value()));
                if (event->event_type.Value() == EventType::SoVgtStreamoutFlush) {
                    // registers: ApplyGraphicsRegisterPacket
                } else if (event->event_index.Value() == EventIndex::ZpassDone) {
                    if (event->event_type.Value() == EventType::PixelPipeStatDump) {
                        DumpOcclusionCounters(event->Address<u64*>());
                    }
                }
                break;
            }
            case PM4ItOpcode::EventWriteEos: {
                const auto* event_eos = reinterpret_cast<const PM4CmdEventWriteEos*>(header);
                if (rasterizer &&
                    rasterizer->RunInOrder(&RunEventWriteEos, event_eos, sizeof(*event_eos))) {
                    NotePendingFences(*event_eos);
                }
                break;
            }
            case PM4ItOpcode::EventWriteEop: {
                const auto* event_eop = reinterpret_cast<const PM4CmdEventWriteEop*>(header);
                if (rasterizer) {
                    if (rasterizer->RunInOrder(&RunEventWriteEop, event_eop, sizeof(*event_eop))) {
                        NotePendingFences(*event_eop);
                    }
                } else {
                    SignalEop(*event_eop);
                }
                break;
            }
            case PM4ItOpcode::DmaData: {
                const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
                if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                    break;
                }
                if (rasterizer->RunInOrder(&RunDmaData, dma_data, sizeof(PM4DmaData),
                                           SpartanToggle::PipelinedMemoryWrites) &&
                    (dma_data->dst_sel == DmaDataDst::Memory ||
                     dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                    rasterizer->NotePendingGpuWrite(dma_data->DstAddress<VAddr>(),
                                                    dma_data->NumBytes());
                }
                break;
            }
            case PM4ItOpcode::WriteData: {
                const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
                ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
                ASSERT(!write_data->wr_one_addr.Value());
                if (rasterizer) {
                    // In order with the draws (on the draw recording thread when in use).
                    SpartanWriteLog::NoteIntent(write_data->Address<u64>(), write_data->data,
                                           (count - 2) * sizeof(u32),
                                           SpartanWriteLog::WriteDataIntent);
                    if (rasterizer->RunInOrder(&RunWriteData, header, (count + 1) * sizeof(u32),
                                               SpartanToggle::PipelinedMemoryWrites)) {
                        NotePendingWrite(*write_data, (count - 2) * sizeof(u32));
                        rasterizer->NotePendingGpuWrite(write_data->Address<VAddr>(),
                                                        (count - 2) * sizeof(u32));
                    }
                } else {
                    std::memcpy(write_data->Address<u64*>(), write_data->data, (count - 2) * 4);
                }
                break;
            }
            case PM4ItOpcode::CopyData: {
                const auto* copy_data = reinterpret_cast<const PM4CmdCopyData*>(header);
                LOG_WARNING(Render,
                            "unhandled IT_COPY_DATA src_sel = {}, dst_sel = {}, "
                            "count_sel = {}, wr_confirm = {}, engine_sel = {}",
                            u32(copy_data->src_sel.Value()), u32(copy_data->dst_sel.Value()),
                            copy_data->count_sel.Value(), copy_data->wr_confirm.Value(),
                            u32(copy_data->engine_sel.Value()));
                break;
            }
            case PM4ItOpcode::MemSemaphore: {
                const auto* mem_semaphore = reinterpret_cast<const PM4CmdMemSemaphore*>(header);
                if (mem_semaphore->IsSignaling()) {
                    mem_semaphore->Signal();
                } else {
                    while (!mem_semaphore->Signaled()) {
                        YIELD_GFX();
                    }
                    mem_semaphore->Decrement();
                }
                break;
            }
            case PM4ItOpcode::AcquireMem: {
                // const auto* acquire_mem = reinterpret_cast<PM4CmdAcquireMem*>(header);
                break;
            }
            case PM4ItOpcode::Rewind: {
                if (!rasterizer) {
                    break;
                }
                const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
                while (!rewind->Valid()) {
                    YIELD_GFX();
                }
                break;
            }
            case PM4ItOpcode::WaitRegMem: {
            wait_reg_mem:
                const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
                // ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
                // Optimization: VO label waits are special because the emulator
                // will write to the label when presentation is finished. So if
                // there are no other submits to yield to we can sleep the thread
                // instead and allow other tasks to run.
                const u64* wait_addr = wait_reg_mem->Address<u64*>();
                if (vo_port->IsVoLabel(wait_addr) &&
                    num_submits == mapped_queues[GfxQueueId].submits.size()) {
                    if (rasterizer) {
                        rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                    }
                    vo_port->WaitVoLabel([&] { return wait_reg_mem->Test(regs.reg_array); });
                    break;
                }
                // spartanport: a fence handed to the draw recording thread counts as written: that
                // thread runs everything in stream order.
                if (u32 value; wait_reg_mem->mem_space.Value() ==
                                   PM4CmdWaitRegMem::MemSpace::Memory &&
                               !SpartanToggle::Disabled(SpartanToggle::PendingFenceWaits) &&
                               PendingFenceValue(wait_reg_mem->Address<VAddr>(), value) &&
                               wait_reg_mem->TestValue(value)) {
                    break;
                }
                // Else the value may come from a fence that thread has yet to write: wait for it
                // before yielding to other queues.
                while (!wait_reg_mem->Test(regs.reg_array)) {
                    if (rasterizer && !rasterizer->DrawPipeIdle()) {
                        // Only until the value is there: the Vulkan recording thread may be about
                        // to write a fence the draw recording thread is already past.
                        std::this_thread::yield();
                        continue;
                    }
                    YIELD_GFX();
                }
                break;
            }
            case PM4ItOpcode::IndirectBuffer: {
                const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
                auto task = ProcessGraphics(
                    {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, {});
                // spartanport: free the nested task's frame when this packet ends (#5446).
                SCOPE_EXIT {
                    task.handle.destroy();
                };
                // Tasks start suspended: the nested body (and its scan) runs on this resume.
                g_dcb_depth = dcb_depth + 1;
                RESUME_GFX(task);
                g_dcb_depth = dcb_depth;

                while (!task.handle.done()) {
                    YIELD_GFX();
                    RESUME_GFX(task);
                }
                break;
            }
            case PM4ItOpcode::IncrementDeCounter: {
                ++cblock.de_count;
                break;
            }
            case PM4ItOpcode::WaitOnCeCounter: {
                // spartanport: with no constant-engine task, skip the wait (#5406).
                while (cblock.ce_count <= cblock.de_count && ce_task.handle &&
                       !ce_task.handle.done()) {
                    RESUME_GFX(ce_task);
                }
                break;
            }
            case PM4ItOpcode::PfpSyncMe: {
                break;
            }
            case PM4ItOpcode::StrmoutBufferUpdate: {
                const auto* strmout = reinterpret_cast<const PM4CmdStrmoutBufferUpdate*>(header);
                LOG_WARNING(Render_Vulkan,
                            "Unimplemented IT_STRMOUT_BUFFER_UPDATE, update_memory = {}, "
                            "source_select = {}, buffer_select = {}",
                            strmout->update_memory.Value(),
                            magic_enum::enum_name(strmout->source_select.Value()),
                            strmout->buffer_select.Value());
                break;
            }
            case PM4ItOpcode::GetLodStats: {
                LOG_WARNING(Render_Vulkan, "Unimplemented IT_GET_LOD_STATS");
                break;
            }
            case PM4ItOpcode::CondExec: {
                const auto* cond_exec = reinterpret_cast<const PM4CmdCondExec*>(header);
                if (cond_exec->command.Value() != 0) {
                    LOG_WARNING(Render, "IT_COND_EXEC used a reserved command");
                }
                const auto skip = *cond_exec->Address() == false;
                if (skip) {
                    // spartanport: use the size saved before execution when skipping packets too.
                    dcb = NextPacket(dcb, count + 1 + cond_exec->exec_count.Value());
                    continue;
                }
                break;
            }
            default:
                UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                                static_cast<u32>(opcode), count);
            }
            // spartanport: use the saved size; flip or EOP signals let the guest reuse this buffer.
            dcb = NextPacket(dcb, count + 1);
            break;
        }
    }
    if (g_pm4_count.tsc_side >= 0) [[unlikely]] {
        g_pm4_count.ticks[g_pm4_count.tsc_side][g_pm4_count.tsc_op] += __rdtsc() - g_pm4_count.tsc_start;
        g_pm4_count.tsc_side = -1;
    }

    if (ce_task.handle) {
        while (!ce_task.handle.done()) {
            RESUME_GFX(ce_task);
        }
        ce_task.handle.destroy();
    }

    if (seq != NoSeq) {
        EndGraphicsWalk(g_edraw.walk, regs, gfx_reg_checksum, &pipe_dirty);
        gfx_state = NextState(gfx_state, gfx_reg_checksum);
    }
    if (rasterizer && seq != NoSeq) {
        rasterizer->RetireSubmission(); // prepared draws live until the recording thread is past
    }
    if (draw_prep) {
        draw_prep->EndSubmission();
    }
    if (seq != NoSeq && SpartanStats::enabled) {
        SpartanStats::submissions.fetch_add(1, std::memory_order_relaxed);
#ifndef _WIN32 // spartanport: per-thread rusage statistics are Linux-only
        if (rusage usage{}; getrusage(RUSAGE_THREAD, &usage) == 0) {
            SpartanStats::gpu_user_us.store(u64(usage.ru_utime.tv_sec) * 1000000 + usage.ru_utime.tv_usec,
                                       std::memory_order_relaxed);
            SpartanStats::gpu_sys_us.store(u64(usage.ru_stime.tv_sec) * 1000000 + usage.ru_stime.tv_usec,
                                      std::memory_order_relaxed);
            SpartanStats::gpu_invol_switches.store(usage.ru_nivcsw, std::memory_order_relaxed);
            SpartanStats::gpu_vol_switches.store(usage.ru_nvcsw, std::memory_order_relaxed);
            SpartanStats::gpu_minor_faults.store(usage.ru_minflt, std::memory_order_relaxed);
        }
#endif
    }

    FIBER_EXIT;
}

template <bool is_indirect>
Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u32 vqid) {
    FIBER_ENTER(acb_task_name[vqid]);
    auto& queue = asc_queues[{vqid}];

    struct IndirectPatch {
        const PM4Header* header;
        VAddr indirect_addr;
    };
    boost::container::small_vector<IndirectPatch, 4> indirect_patches;

    auto base_addr = reinterpret_cast<VAddr>(acb.data());
    size_t acb_size = acb.size_bytes();
    while (!acb.empty()) {
        ProcessCommands();
        ++memory_epoch;
        if (rasterizer) {
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCompute); // spartanport: compute work uses the caches
        }

        auto* header = reinterpret_cast<const PM4Header*>(acb.data());
        u32 next_dw_off = header->type3.NumWords() + 1;
        if (Pm4CountOn() && header->type == 3) [[unlikely]] {
            ++g_pm4_count.packets[Pm4Compute][static_cast<u32>(header->type3.opcode.Value()) & 0xff];
        }

        // If we have a buffered packet, use it.
        if (queue.tmp_dwords > 0) [[unlikely]] {
            header = reinterpret_cast<const PM4Header*>(queue.tmp_packet.data());
            next_dw_off = header->type3.NumWords() + 1 - queue.tmp_dwords;
            std::memcpy(queue.tmp_packet.data() + queue.tmp_dwords, acb.data(),
                        next_dw_off * sizeof(u32));
            queue.tmp_dwords = 0;
        }

        // If the packet is split across ring boundary, buffer until next submission
        if (next_dw_off > acb.size()) [[unlikely]] {
            std::memcpy(queue.tmp_packet.data(), acb.data(), acb.size_bytes());
            queue.tmp_dwords = acb.size();
            if constexpr (!is_indirect) {
                *queue.read_addr += acb.size();
                *queue.read_addr %= queue.ring_size_dw;
            }
            break;
        }

        if (header->type == 2) {
            // Type-2 packet are used for padding purposes
            next_dw_off = 1;
            acb = NextPacket(acb, next_dw_off);
            if constexpr (!is_indirect) {
                *queue.read_addr += next_dw_off;
                *queue.read_addr %= queue.ring_size_dw;
            }
            continue;
        }

        if (header->type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type {}", header->type.Value());
        }

        const PM4ItOpcode opcode = header->type3.opcode;

        const auto* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::IndirectBuffer: {
            const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            auto task = ProcessCompute<true>(
                {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, vqid);
            // spartanport: free the nested task's frame when this packet ends (#5446).
            SCOPE_EXIT {
                task.handle.destroy();
            };
            RESUME_ASC(task, vqid);

            while (!task.handle.done()) {
                YIELD_ASC(vqid);
                RESUME_ASC(task, vqid);
            }
            break;
        }
        case PM4ItOpcode::DmaData: {
            const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
            if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                break;
            }
            ASSERT(dma_data->command.das == 0);
            if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
                rasterizer->FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(), dma_data->data,
                                       true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       dma_data->dst_sel == DmaDataDst::Gds) {
                rasterizer->CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                                       dma_data->NumBytes(), true, false);
            } else if (dma_data->src_sel == DmaDataSrc::Data &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                rasterizer->FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(),
                                       dma_data->data, false);
            } else if (dma_data->src_sel == DmaDataSrc::Gds &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                rasterizer->CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                                       dma_data->NumBytes(), false, true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                const u32 num_bytes = dma_data->NumBytes();
                const VAddr src_addr = dma_data->SrcAddress<VAddr>();
                const VAddr dst_addr = dma_data->DstAddress<VAddr>();
                const PM4Header* header =
                    reinterpret_cast<const PM4Header*>(dst_addr - sizeof(PM4Header));
                if (dst_addr >= base_addr && dst_addr < base_addr + acb_size &&
                    num_bytes == sizeof(PM4CmdDispatchIndirect::GroupDimensions) &&
                    header->type == 3 && header->type3.opcode == PM4ItOpcode::DispatchDirect) {
                    indirect_patches.emplace_back(header, src_addr);
                } else {
                    rasterizer->CopyBuffer(dst_addr, src_addr, num_bytes, false, false);
                }
            } else {
                UNREACHABLE_MSG("WriteData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                                u32(dma_data->dst_sel));
            }
            break;
        }
        case PM4ItOpcode::AcquireMem: {
            break;
        }
        case PM4ItOpcode::Rewind: {
            if (!rasterizer) {
                break;
            }
            const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
            while (!rewind->Valid()) {
                YIELD_ASC(vqid);
            }
            break;
        }
        case PM4ItOpcode::SetShReg: {
            const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
            const auto set_size = (header->type3.NumWords() - 1) * sizeof(u32);

            if (set_data->reg_offset >= 0x200 &&
                set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                ASSERT(set_size <= sizeof(ComputeProgram));
                auto* addr = reinterpret_cast<u32*>(&mapped_queues[vqid + 1].cs_state) +
                             (set_data->reg_offset - 0x200);
                std::memcpy(addr, header + 2, set_size);
            } else {
                std::memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset],
                            header + 2, set_size);
                // spartanport: interleaves with the graphics stream at an unpredictable point, so
                // draw-preparation workers cannot reproduce it: make their checksums differ.
                gfx_state = HashRegisterPacket(gfx_state ^ 0xA5C0A5C0A5C0ull,
                                               reinterpret_cast<const u32*>(header),
                                               header->type3.NumWords() + 1);
            }
            break;
        }
        case PM4ItOpcode::SetQueueReg: {
            const auto* set_data = reinterpret_cast<const PM4CmdSetQueueReg*>(header);
            LOG_WARNING(Render, "Encountered compute SetQueueReg: vqid = {}, reg_offset = {:#x}",
                        set_data->vqid.Value(), set_data->reg_offset.Value());
            break;
        }
        case PM4ItOpcode::DispatchDirect: {
            const auto* dispatch_direct = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
            if (auto it = std::ranges::find(indirect_patches, header, &IndirectPatch::header);
                it != indirect_patches.end()) {
                const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                rasterizer->DispatchIndirect(it->indirect_addr, 0, size);
                break;
            }
            auto& cs_program = GetCsRegs();
            cs_program.dim_x = dispatch_direct->dim_x;
            cs_program.dim_y = dispatch_direct->dim_y;
            cs_program.dim_z = dispatch_direct->dim_z;
            cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
            if (DebugState.DumpingCurrentReg()) {
                DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                               cs_program);
            }
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const auto cmd_address = reinterpret_cast<const void*>(header);
            rasterizer->ScopeMarker("asc[{}]:{}:DispatchDirect",
                                    fmt::make_format_args(vqid, cmd_address),
                                    [&] { rasterizer->DispatchDirect(); });
            break;
        }
        case PM4ItOpcode::DispatchIndirect: {
            const auto* dispatch_indirect =
                reinterpret_cast<const PM4CmdDispatchIndirectMec*>(header);
            auto& cs_program = GetCsRegs();
            const auto ib_address = dispatch_indirect->Address<VAddr>();
            const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
            if (DebugState.DumpingCurrentReg()) {
                DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                               cs_program);
            }
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const auto cmd_address = reinterpret_cast<const void*>(header);
            rasterizer->ScopeMarker("asc[{}]:{}:DispatchIndirect",
                                    fmt::make_format_args(vqid, cmd_address),
                                    [&] { rasterizer->DispatchIndirect(ib_address, 0, size); });
            break;
        }
        case PM4ItOpcode::WriteData: {
            // spartanport: copies deferred to the recording thread precede writes the guest sees, and
            // so do graphics fences deferred to it (the pipe was drained before this packet).
            if (rasterizer) {
                rasterizer->WaitHostCopies();
                rasterizer->WaitDeferredSignals();
            }
            const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
            ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
            const u32 data_size = (header->type3.count.Value() - 2) * 4;
            if (!write_data->wr_one_addr.Value()) {
                std::memcpy(write_data->Address<void*>(), write_data->data, data_size);
            } else {
                UNREACHABLE();
            }
            break;
        }
        case PM4ItOpcode::MemSemaphore: {
            const auto* mem_semaphore = reinterpret_cast<const PM4CmdMemSemaphore*>(header);
            if (mem_semaphore->IsSignaling()) {
                mem_semaphore->Signal();
            } else {
                while (!mem_semaphore->Signaled()) {
                    YIELD_ASC(vqid);
                }
                mem_semaphore->Decrement();
            }
            break;
        }
        case PM4ItOpcode::WaitRegMem: {
            const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
            ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
            while (!wait_reg_mem->Test(regs.reg_array)) {
                YIELD_ASC(vqid);
            }
            break;
        }
        case PM4ItOpcode::ReleaseMem: {
            // spartanport: copies deferred to the recording thread precede writes the guest sees, and
            // so do graphics fences deferred to it (the pipe was drained before this packet).
            if (rasterizer) {
                rasterizer->WaitHostCopies();
                rasterizer->WaitDeferredSignals();
            }
            const auto* release_mem = reinterpret_cast<const PM4CmdReleaseMem*>(header);
            if (rasterizer) {
                rasterizer->ProcessDownloadImages();
            }
            release_mem->SignalFence(
                [pipe_id = queue.pipe_id] {
                    Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
                },
                [this](VAddr dst, u16 gds_index, u16 num_dwords) {
                    rasterizer->CopyBuffer(dst, gds_index, num_dwords * sizeof(u32), false, true);
                });
            break;
        }
        case PM4ItOpcode::EventWrite: {
            // const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
            break;
        }
        default:
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                            static_cast<u32>(opcode), header->type3.NumWords());
        }

        acb = NextPacket(acb, next_dw_off);

        if constexpr (!is_indirect) {
            *queue.read_addr += next_dw_off;
            *queue.read_addr %= queue.ring_size_dw;
        }
    }

    FIBER_EXIT;
}

Liverpool::CmdBuffer Liverpool::CopyCmdBuffers(std::span<const u32> dcb, std::span<const u32> ccb) {
    auto& queue = mapped_queues[GfxQueueId];
    ASSERT_MSG(queue.dcb_buffer.capacity() >= queue.dcb_buffer_offset + dcb.size(),
               "dcb copy buffer out of reserved space");
    ASSERT_MSG(queue.ccb_buffer.capacity() >= queue.ccb_buffer_offset + ccb.size(),
               "ccb copy buffer out of reserved space");

    queue.dcb_buffer.resize(
        std::max(queue.dcb_buffer.size(), queue.dcb_buffer_offset + dcb.size()));
    queue.ccb_buffer.resize(
        std::max(queue.ccb_buffer.size(), queue.ccb_buffer_offset + ccb.size()));

    const u32 prev_dcb_buffer_offset = queue.dcb_buffer_offset;
    const u32 prev_ccb_buffer_offset = queue.ccb_buffer_offset;
    if (!dcb.empty()) {
        std::memcpy(queue.dcb_buffer.data() + queue.dcb_buffer_offset, dcb.data(),
                    dcb.size_bytes());
        queue.dcb_buffer_offset += dcb.size();
        dcb = std::span<const u32>{queue.dcb_buffer.begin() + prev_dcb_buffer_offset,
                                   queue.dcb_buffer.begin() + queue.dcb_buffer_offset};
    }

    if (!ccb.empty()) {
        std::memcpy(queue.ccb_buffer.data() + queue.ccb_buffer_offset, ccb.data(),
                    ccb.size_bytes());
        queue.ccb_buffer_offset += ccb.size();
        ccb = std::span<const u32>{queue.ccb_buffer.begin() + prev_ccb_buffer_offset,
                                   queue.ccb_buffer.begin() + queue.ccb_buffer_offset};
    }

    return std::make_pair(dcb, ccb);
}

extern "C" uint64_t runtime_wait_begin(void);
extern "C" void runtime_wait_end(const char* what, uint64_t start, const char* detail, long long arg);

void Liverpool::SubmitGfx(std::span<const u32> dcb, std::span<const u32> ccb) {
    auto& queue = mapped_queues[GfxQueueId];

    if (EmulatorSettings.IsCopyGpuBuffers()) {
        std::tie(dcb, ccb) = CopyCmdBuffers(dcb, ccb);
    }

    // The copy for the draw preparation workers is made before taking the queue lock, which
    // the GPU thread needs to pick up work.
    auto* draw_prep = rasterizer ? &rasterizer->GetDrawPreparation() : nullptr;
    const u64 build_start = runtime_wait_begin(); // spartanport: wait log (SPARTAN_WAIT_SUMS)
    auto prep_submission = draw_prep ? draw_prep->Build(dcb) : nullptr;
    runtime_wait_end("submit prep build", build_start, "gfx", 0);
    {
        // Numbering, enqueueing and queueing under one lock keep the three orders identical.
        const u64 lock_start = runtime_wait_begin();
        std::scoped_lock lock{queue.m_access};
        runtime_wait_end("submit queue lock", lock_start, "gfx", 0);
        u64 seq = NoSeq;
        if (draw_prep) {
            seq = gfx_submit_seq++;
            SpartanArena::NoteSubmit(seq); // spartanport: the arena copy of the pass being sent
            draw_prep->Enqueue(seq, prep_submission);
        }
        auto task = ProcessGraphics(dcb, ccb, seq, std::move(prep_submission));
        queue.submits.emplace(task.handle);
        // spartanport: publish the task and its counts together, locking queue then submit.
        std::scoped_lock lk{submit_mutex};
        ++num_submits;
        ++submissions_total;
        work_retired = false;
    }
    submit_cv.notify_one();
}

void Liverpool::SubmitDone() noexcept {
    if (rasterizer) {
        rasterizer->GetDrawPreparation().Flush();
    }
    std::scoped_lock lk{submit_mutex};
    mapped_queues[GfxQueueId].ccb_buffer_offset = 0;
    mapped_queues[GfxQueueId].dcb_buffer_offset = 0;
    ++frames_done;
    submit_done = true;
    submit_cv.notify_one();
}

void Liverpool::SubmitAsc(u32 gnm_vqid, std::span<const u32> acb) {
    ASSERT_MSG(gnm_vqid > 0 && gnm_vqid < NumTotalQueues, "Invalid virtual ASC queue index");
    auto& queue = mapped_queues[gnm_vqid];

    const auto vqid = gnm_vqid - 1;
    const auto& task = ProcessCompute(acb, vqid);
    {
        std::scoped_lock lock{queue.m_access};
        queue.submits.emplace(task.handle);
        // spartanport: publish compute work and its counts together, locking queue then submit.
        std::scoped_lock lk{submit_mutex};
        num_mapped_queues = std::max(num_mapped_queues, gnm_vqid + 1);
        ++num_submits;
        ++submissions_total;
        work_retired = false;
    }
    submit_cv.notify_one();
}

} // namespace AmdGpu
