// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the vblank and flip loop (spec 2026-12-15 stage 5, spec 2026-12-08
// step 2). Same pace as the emulation's VideoOutDriver::PresentThread: one vblank tick at the
// configured rate, flips on the tick (or between ticks with a frame limit), vblank status, equeue
// events and the vblank wait wake-up. Off by default (SPARTAN_NATIVE_PRESENT=1).

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "common/debug.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "imgui/renderer/imgui_core.h"
#include "spartanport_frame_pacing.h"
#include "spartanport_graphics.h"
#include "spartanport_overlay.h"
#include "spartanport_settings.h"

namespace Native {

using Clock = std::chrono::steady_clock;
using Libraries::VideoOut::OrbisVideoOutInternalEventId;
using Libraries::VideoOut::VideoOutPort;

bool PresentLoopOn() {
    static const bool on = [] {
        const char* value = std::getenv("SPARTAN_NATIVE_PRESENT");
        return value && value[0] == '1';
    }();
    return on;
}

namespace {

/// One vblank: equeue events with the old count, then the new status, then the vblank waiters.
void Vblank(VideoOutPort& port) {
    // sceVideoOutGetVblankStatus reads the status concurrently.
    std::scoped_lock lock{port.vo_mutex};
    auto& status = port.vblank_status;
    for (auto event : port.vblank_events) {
        if (auto* equeue = Libraries::Kernel::GetEqueue(event)) {
            equeue->TriggerEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                 Libraries::Kernel::OrbisKernelEvent::Filter::VideoOut,
                                 reinterpret_cast<void*>(
                                     static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                                     (status.count << 16)));
        }
    }
    status.count++;
    status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
    status.tsc = Libraries::Kernel::sceKernelReadTsc();
    port.vblank_cv.notify_all();
}

} // namespace

bool FlipQueued(VideoOutPort& port, s32 index, bool eop) {
    std::unique_lock lock{port.port_mutex};
    auto& status = port.flip_status;
    if (index != -1 && status.flip_pending_num > 16) {
        LOG_ERROR(Lib_VideoOut, "Flip queue is full");
        return false;
    }
    status.gc_queue_num += eop;
    ++status.flip_pending_num; // flips the GPU and the CPU still owe
    status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
    return true;
}

void FlipDone(VideoOutPort& port, s64 flip_arg, s32 index, bool eop) {
    {
        std::unique_lock lock{port.port_mutex};
        auto& status = port.flip_status;
        // Stage 5 stop rule: the game's flip argument only grows; a smaller one is a flip out of order.
        if (status.count && flip_arg < status.flip_arg) {
            std::printf("Native present: flip out of order (%lld after %lld)\n",
                        static_cast<long long>(flip_arg), static_cast<long long>(status.flip_arg));
        }
        status.count++;
        status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        status.tsc = Libraries::Kernel::sceKernelReadTsc();
        status.flip_arg = flip_arg;
        status.current_buffer = index;
        status.gc_queue_num -= eop;
        --status.flip_pending_num;
    }
    for (auto event : port.flip_events) {
        if (auto* equeue = Libraries::Kernel::GetEqueue(event)) {
            equeue->TriggerEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                 Libraries::Kernel::OrbisKernelEvent::Filter::VideoOut,
                                 reinterpret_cast<void*>(
                                     static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                     (flip_arg << 16)));
        }
    }
    // The previous buffer is free again: its label goes back to 0.
    if (port.prev_index != -1) {
        port.buffer_labels[port.prev_index] = 0;
        port.SignalVoLabel();
    }
    port.prev_index = index;
}

void PresentThread(Libraries::VideoOut::VideoOutDriver& d, std::stop_token token) {
    const u32 vblank_hz = EmulatorSettings.GetVblankFrequency();
    const std::chrono::nanoseconds vblank_period(1000000000 / vblank_hz);
    Common::SetCurrentThreadName("SpartanPort:Present");
    Common::SetCurrentThreadRealtime(vblank_period);
    Common::AccurateTimer timer{vblank_period};

    // The frame limit as the emulation's loop takes it: SPARTAN_FPS_LIMIT as given, else the
    // in-game menu's limit and engine rate, live.
    const bool measured_limit = std::getenv("SPARTAN_FPS_LIMIT") != nullptr;
    const auto current_limit = [&] {
        if (measured_limit) {
            return EmulatorSettings.GetFrameLimit();
        }
        const int limit = SpartanSettings::EngineFpsUnlimited() ? 0
                          : vblank_hz == 480 ? int(EmulatorSettings.GetFrameLimit())
                                             : SpartanSettings::Get().fps_limit.load();
        return u32(SpartanGraphics::PresentLimit(limit, SpartanSettings::EngineFpsNow(), int(vblank_hz)));
    };
    const auto period_of = [](u32 limit) {
        return limit ? std::chrono::nanoseconds(1000000000 / limit) : std::chrono::nanoseconds(0);
    };
    u32 frame_limit = current_limit();
    auto frame_period = period_of(frame_limit);
    auto next_flip = Clock::now();
    auto next_paused_draw = Clock::now();
    std::printf("Native present: vblank %u Hz, frame limit %u FPS\n", vblank_hz, frame_limit);

    auto& port = d.main_port;
    const auto take = [&d] -> Libraries::VideoOut::VideoOutDriver::Request {
        std::scoped_lock lk{d.mutex};
        if (d.requests.empty()) {
            return {};
        }
        const auto request = d.requests.front();
        d.requests.pop();
        return request;
    };
    // The next flip is timed after the dequeue, so lock delays cannot shorten the interval.
    const auto flip = [&](const auto& request) {
        if (frame_limit) {
            next_flip = SpartanFramePacing::NextFlipDeadline(next_flip, Clock::now(), frame_period);
        }
        d.Flip(request);
        FRAME_END;
    };

    while (!token.stop_requested()) {
        SpartanSettings::SyncEngineFps();
        SpartanSettings::SyncFov();
        if (const u32 limit = current_limit(); limit != frame_limit) {
            frame_limit = limit;
            frame_period = period_of(limit);
            next_flip = Clock::now();
            std::printf("Native present: frame limit %u FPS\n", limit);
        }
        timer.Start();
        const auto tick_deadline = Clock::now() + vblank_period;

        if (DebugState.IsGuestThreadsPaused()) {
            d.DrawLastFrame();
            timer.End();
            continue;
        }

        const auto now = Clock::now();
        const bool flip_slot = !frame_limit || now >= next_flip;
        if (flip_slot && port.vblank_status.count % (port.flip_rate + 1) == 0) {
            if (const auto request = take()) {
                flip(request);
            } else if (timer.GetTotalWait().count() < 0) { // not faster than the vblank
                if (!port.is_open) {
                    d.DrawBlankFrame();
                } else if (ImGui::Core::MustKeepDrawing()) {
                    d.DrawLastFrame();
                } else if (SpartanOverlay::GamePaused() && now >= next_paused_draw) {
                    // The paused game's last frame, about 60 times a second, for the overlay.
                    next_paused_draw = now + std::chrono::milliseconds(16);
                    d.DrawLastFrame();
                }
            }
        }

        Vblank(port);

        // With a frame limit a queued flip goes out as soon as its slot allows, between vblanks.
        if (!frame_limit || port.flip_rate != 0) {
            timer.End();
            continue;
        }
        while (!token.stop_requested()) {
            if (!d.WaitForRequest(tick_deadline)) {
                break; // next vblank
            }
            if (Clock::now() < next_flip) {
                if (next_flip >= tick_deadline) {
                    break;
                }
                SpartanFramePacing::SleepUntil(next_flip);
            }
            if (const auto request = take()) {
                flip(request);
            }
        }
        SpartanFramePacing::SleepUntil(tick_deadline);
    }
}

} // namespace Native
