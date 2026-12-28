// SPDX-License-Identifier: GPL-2.0-or-later
// The draw pipeline's two threads record in turns. Small guest copies wait in the batch of the
// thread that queued them, and a wait runs the caller's batch only: the thread that takes the
// recording over must take the pending copies with it. No Vulkan device.
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "spartanport_copy.h"
#include "spartanport_toggles.h"
#include "video_core/renderer_vulkan/vk_draw_pipe.h"

extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
}

void assert_fail_impl() {
    std::abort();
}
namespace Common {
void SetCurrentThreadName(const char*) {}
std::string GetCurrentThreadName() {
    return {};
}
namespace Log {
bool ShouldLog(Level) {
    return true;
}
void Write(std::string_view, Level, const char*, int, const char*, std::string&& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
}
} // namespace Log
} // namespace Common

namespace {

std::atomic<int> copied{0};
std::atomic<int> copied_at_stage_b_wait{-1};

void Count(const SpartanCopy::Item&) {
    copied.fetch_add(1);
}
constexpr SpartanCopy::Item Copy{Count, nullptr, 0, 0, 1, 0};

enum Packet : u8 { Queue, Wait };

bool Run(void*, const u8* packet, u32) {
    if (*packet == Queue) {
        SpartanCopy::QueueCopy(Copy);
    } else {
        SpartanCopy::WaitAsync();
        copied_at_stage_b_wait.store(copied.load());
    }
    return false;
}

void Flush(void*) {}

void Post(Vulkan::DrawPipe& pipe, Packet packet) {
    *pipe.Begin(1) = packet;
    pipe.Commit(1);
}

} // namespace

int main() {
    if (!SpartanCopy::Enabled()) {
        std::puts("draw pipe copies test skipped: no copy threads, copies run where they are queued");
        return 0;
    }
    Vulkan::DrawPipe pipe{Run, Flush, nullptr};

    // Stage B queues a copy and runs dry; this thread (stage A) takes over and waits.
    Post(pipe, Queue);
    pipe.Drain();
    SpartanCopy::WaitAsync();
    assert(copied.load() == 1);

    // The same when stage B was already dry by the time of the drain.
    Post(pipe, Queue);
    while (!pipe.Idle()) {
    }
    pipe.Drain();
    SpartanCopy::WaitAsync();
    assert(copied.load() == 2);

    // This thread queues a copy and hands a packet over; stage B waits.
    SpartanCopy::QueueCopy(Copy);
    Post(pipe, Wait);
    pipe.Drain();
    assert(copied_at_stage_b_wait.load() == 3);

    std::puts("draw pipe copies test passed");
    return 0;
}
