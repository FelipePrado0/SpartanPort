// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: fence writes of end-of-pipe and end-of-shader events (spec
// 2026-12-15 stage 6), moved out of liverpool.cpp. The PM4 path and the engine's sync NOPs
// (SPARTAN_ENGINE_SYNC) both call these. Behavior unchanged.

#include <cstdlib>
#include <cstring>
#include <mutex>

#include "core/memory.h"
#include "core/platform.h"
#include "video_core/renderdoc.h"
#include "spartanport_copy.h"
#include "spartanport_toggles.h"
#include "spartanport_write_log.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

namespace Native {
using namespace AmdGpu;

void SignalEop(const PM4CmdEventWriteEop& eop) {
    eop.SignalFence(
        [](void* address, u64 data, u32 num_bytes) {
            auto* memory = Core::Memory::Instance();
            SpartanWriteLog::Note(reinterpret_cast<u64>(address), &data, num_bytes, SpartanWriteLog::Fence);
            if (!memory->TryWriteBacking(address, &data, num_bytes)) {
                memcpy(address, &data, num_bytes);
            }
        },
        [] { Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxEop); });
}

// spartanport: end-of-pipe/-shader events run in order with the draws (Rasterizer::RunInOrder: on
// the draw recording thread when the draw pipeline is in use).
void RunEventWriteEop(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto eop = *reinterpret_cast<const PM4CmdEventWriteEop*>(data);
    rasterizer.ProcessDownloadImages();
    // Guest memory copies on the copy threads precede the fence the guest sees.
    // SPARTAN_ASYNC_FENCES=1 writes it once they are done instead of waiting for them; measured
    // slower (79 vs 83 FPS): the guest waits on these fences, and later fences stall it more
    // than the wait costs.
    static const bool async_fences = [] {
        const char* env = std::getenv("SPARTAN_ASYNC_FENCES");
        return env && env[0] == '1';
    }();
    if (async_fences && !SpartanToggle::Disabled(SpartanToggle::AsyncFences)) {
        SpartanCopy::AfterCopies([eop] { SignalEop(eop); });
    } else if (Vulkan::DrawPipe::OnStageB() && !SpartanToggle::Disabled(SpartanToggle::RecorderFences)) {
        // The draw recording thread does not wait: the Vulkan recording thread signals the
        // fence after the copies queued before it.
        rasterizer.SignalAfterHostCopies([eop] { SignalEop(eop); });
    } else {
        // Labels are written in order: not before the ones deferred to the recording thread.
        rasterizer.WaitHostCopies();
        rasterizer.WaitDeferredSignals();
        SignalEop(eop);
    }
}

void RunEventWriteEos(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto& event_eos = *reinterpret_cast<const PM4CmdEventWriteEos*>(data);
    // Copies deferred to the recording thread precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    rasterizer.ProcessDownloadImages();
    event_eos.SignalFence([](void* address, u64 value, u32 num_bytes) {
        auto* memory = Core::Memory::Instance();
        SpartanWriteLog::Note(reinterpret_cast<u64>(address), &value, num_bytes, SpartanWriteLog::Fence);
        if (!memory->TryWriteBacking(address, &value, num_bytes)) {
            memcpy(address, &value, num_bytes);
        }
    });
    if (event_eos.command == PM4CmdEventWriteEos::Command::GdsStore) {
        ASSERT(event_eos.size == 1);
        rasterizer.Finish();
        const u32 value = rasterizer.ReadDataFromGds(event_eos.gds_index);
        *event_eos.Address() = value;
    }
}

// spartanport: end of a batch of submissions on the GPU command thread, moved out of
// liverpool.cpp (spec 2026-12-15 stage 7).
void RetireSubmissions(Liverpool& gpu) {
    // End of a frame: the draw recording thread closes it in order with its draws, and this thread
    // takes the next frame meanwhile (the guest queues it, then waits for this one's idle).
    if (gpu.submit_done && gpu.rasterizer) {
        gpu.submit_done = false;
        struct FrameEnd {
            Liverpool* gpu;
            u64 generation;
            u64 frames;
            bool idle;
        } end{&gpu, 0, 0, false};
        {
            std::scoped_lock lk{gpu.submit_mutex};
            end.idle = gpu.num_submits == 0;
            end.generation = gpu.submissions_total;
            end.frames = gpu.frames_done;
        }
        gpu.rasterizer->RunInOrder(
            [](Vulkan::Rasterizer& rasterizer, const u8* data) {
                const auto end = *reinterpret_cast<const FrameEnd*>(data);
                VideoCore::EndCapture();
                rasterizer.OnSubmit();
                rasterizer.Flush();
                end.gpu->frames_closed.store(end.frames, std::memory_order_release);
                rasterizer.WaitDeferredSignals();
                if (end.idle) {
                    {
                        std::scoped_lock lk{end.gpu->submit_mutex};
                        if (end.gpu->submissions_total == end.generation) {
                            end.gpu->work_retired = true;
                        }
                    }
                    end.gpu->idle_generation.store(end.generation, std::memory_order_release);
                    Platform::IrqC::Instance()->Signal(Platform::InterruptId::GpuIdle);
                }
            },
            &end, sizeof(end));
        if (end.idle) {
            gpu.decoded_generation.store(end.generation, std::memory_order_release);
            Platform::IrqC::Instance()->Signal(Platform::InterruptId::GpuIdle);
        }
        return;
    }
    if (gpu.submit_done) {
        VideoCore::EndCapture();
        gpu.submit_done = false;
    }

    // spartanport: the guest takes GPU idle (sceGnmSubmitDone) as its work being done and frees
    // the objects that hold its fence labels. The labels must be written before: the draw
    // recording thread and the fences it deferred to the Vulkan recording thread
    // (RecorderFences). Else a late fence write lands in freed memory (a corrupted guest
    // heap free list after minutes of play).
    // The same holds when sceGnmSubmitDone finds the GPU idle and does not block at all:
    // decoded (num_submits 0) is not done until then (work_retired).
    if (gpu.rasterizer) {
        gpu.rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonSubmissionEnd);
        gpu.rasterizer->WaitDeferredSignals();
    }
    // spartanport: new submissions during the drain must finish before idle releases their
    // command buffers; the generation also protects against a later submission lock.
    bool idle;
    u64 generation;
    {
        std::scoped_lock lk{gpu.submit_mutex};
        idle = gpu.num_submits == 0;
        generation = gpu.submissions_total;
        if (idle) {
            gpu.work_retired = true;
        }
    }
    if (idle) {
        gpu.idle_generation.store(generation, std::memory_order_release);
        Platform::IrqC::Instance()->Signal(Platform::InterruptId::GpuIdle);
    }
}

} // namespace Native
