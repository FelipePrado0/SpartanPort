// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/frame_generation_policy.h"

#include <algorithm>

namespace Vulkan::FrameGenerationPolicy {

Skip Decide(const Input& in) {
    if (!in.enabled) return Skip::Off;
    if (in.failed) return Skip::Failed;
    if (!in.has_image) return Skip::NoImage;
    if (in.reset) return Skip::Reset;
    return Skip::None;
}

int GeneratedFrames(int mode, int frames) {
    return mode == FgFsr ? std::clamp(frames, 1, MaxGeneratedFrames) : 0;
}

float InterpolationTime(int index, int generated) {
    return float(index + 1) / float(generated + 1);
}

int FramePoolSize(int base, int generated) {
    return base + 2 * std::clamp(generated - 1, 0, MaxGeneratedFrames - 1);
}

Pacing::Clock::time_point Pacing::RealDeadline(Clock::time_point ready) {
    // Menus, pauses and clock discontinuities must not carry a long wait into gameplay.
    if (!has_previous || ready <= previous || ready - previous > std::chrono::milliseconds(250)) {
        interval = Clock::duration::zero();
        has_previous = true;
    } else {
        const auto sample = ready - previous;
        if (interval == Clock::duration::zero() || sample < interval) {
            interval = sample;
        } else {
            interval += (sample - interval) / 10;
        }
    }
    previous = ready;
    return Deadline(1, 1);
}

Pacing::Clock::time_point Pacing::Deadline(int index, int generated) const {
    return previous + interval * index / (generated + 1);
}

} // namespace Vulkan::FrameGenerationPolicy
