// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cmath>
#include <cstdio>
#include <chrono>
#include "gpu/shadps4/video_core/renderer_vulkan/frame_generation_policy.h"

int main() {
    using namespace Vulkan::FrameGenerationPolicy;
    const Input happy{.enabled = true, .has_image = true, .reset = false,
                      .frame_ms = 16.6f, .failed = false};
    assert(Decide(happy) == Skip::None);

    Input in = happy;
    in.enabled = false;
    assert(Decide(in) == Skip::Off);
    // No 8-bit frame to interpolate (native HDR float buffer).
    in = happy;
    in.has_image = false;
    assert(Decide(in) == Skip::NoImage);
    in = happy;
    in.reset = true;
    assert(Decide(in) == Skip::Reset);
    in = happy;
    in.frame_ms = 25.1f;
    assert(Decide(in) == Skip::None);
    in.frame_ms = 100.0f;
    assert(Decide(in) == Skip::None);
    in.frame_ms = 25.0f;
    assert(Decide(in) == Skip::None);
    in = happy;
    in.failed = true;
    assert(Decide(in) == Skip::Failed);
    // A failure wins over everything but off.
    in.reset = true;
    assert(Decide(in) == Skip::Failed);

    // 2x, 3x and 4x; anything else is the nearest of them, and off generates nothing.
    for (int frames = 1; frames <= MaxGeneratedFrames; ++frames) {
        assert(GeneratedFrames(FgFsr, frames) == frames);
    }
    assert(GeneratedFrames(FgFsr, 0) == 1 && GeneratedFrames(FgFsr, 9) == MaxGeneratedFrames);
    assert(GeneratedFrames(2, 3) == 0);
    assert(GeneratedFrames(FgOff, 3) == 0);
    assert(GeneratedFrames(-1, 1) == 0);
    // 2x stays exactly on the midpoint; 3x and 4x are evenly spaced and never touch a real frame.
    assert(InterpolationTime(0, 1) == 0.5f);
    assert(std::abs(InterpolationTime(0, 2) - 1.0f / 3) < 1e-6f &&
           std::abs(InterpolationTime(1, 2) - 2.0f / 3) < 1e-6f);
    assert(InterpolationTime(0, 3) == 0.25f && InterpolationTime(1, 3) == 0.5f &&
           InterpolationTime(2, 3) == 0.75f);
    // Off and 2x use the presenter frames they always did. 4x holds four at once, so the smallest
    // swapchain (three images) must still leave room for a group made while the last one is shown.
    for (const int base : {3, 5}) {
        assert(FramePoolSize(base, 0) == base && FramePoolSize(base, 1) == base);
        assert(FramePoolSize(base, 2) >= 2 * 3 - 1 && FramePoolSize(base, 3) >= 2 * 4 - 1);
    }
    using namespace std::chrono;
    using Clock = Pacing::Clock;
    // Complete real-frame cycles, including rates whose half-cycle is below 4 ms.
    for (const int fps : {30, 60, 120, 200, 240, 500}) {
        Pacing pacing;
        auto ready = Clock::time_point{};
        const auto period = duration_cast<Clock::duration>(nanoseconds(1000000000 / fps));
        assert(pacing.RealDeadline(ready) == ready);
        for (int i = 0; i < 60; ++i) {
            ready += period;
            const auto deadline = pacing.RealDeadline(ready);
            assert(deadline == ready + period / 2);
            // A generated present taking longer than half a cycle leaves no future wait.
            assert(deadline < ready + period * 3 / 4);
        }
    }
    // Every member of a 3x and 4x group is evenly spaced and the real one leaves room before the next.
    for (const int generated : {1, 2, 3}) {
        Pacing pacing;
        const auto period = milliseconds(24);
        auto ready = Clock::time_point{};
        pacing.RealDeadline(ready);
        for (int i = 0; i < 10; ++i) {
            ready += period;
            pacing.RealDeadline(ready);
            for (int index = 0; index <= generated; ++index) {
                assert(pacing.Deadline(index, generated) == ready + period * index / (generated + 1));
            }
            assert(pacing.Deadline(generated, generated) < ready + period);
        }
    }
    Pacing pacing;
    auto ready = Clock::time_point{};
    assert(pacing.RealDeadline(ready) == ready);
    ready += milliseconds(20);
    assert(pacing.RealDeadline(ready) == ready + milliseconds(10));
    // A faster producer must not inherit the old long wait.
    ready += milliseconds(4);
    assert(pacing.RealDeadline(ready) == ready + milliseconds(2));
    // A slower producer may smooth its new interval but never exceed half its cycle.
    ready += milliseconds(20);
    const auto slower = pacing.RealDeadline(ready);
    assert(slower > ready + milliseconds(2) && slower <= ready + milliseconds(10));
    // A pause or an invalid clock sample discards the old estimate, not the generated frame.
    ready += seconds(1);
    assert(pacing.RealDeadline(ready) == ready);
    ready += milliseconds(4);
    assert(pacing.RealDeadline(ready) == ready + milliseconds(2));
    assert(pacing.RealDeadline(ready) == ready);
    ready -= milliseconds(1);
    assert(pacing.RealDeadline(ready) == ready);
    std::puts("Frame generation: decisions, frame counts and pacing PASS");
    return 0;
}
