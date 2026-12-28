// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: when frame generation adds a frame. No Vulkan: unit tested
// (tests/test_frame_generation.cpp).
#pragma once

#include <chrono>

namespace Vulkan::FrameGenerationPolicy {

/// spartanport.ini frame_generation: off, fsr.
enum Mode : int { FgOff = 0, FgFsr = 1 };

/// Most generated frames per real frame (4x).
inline constexpr int MaxGeneratedFrames = 3;

enum class Skip { None, Off, NoImage, Reset, Failed };

struct Input {
    bool enabled;      ///< frame generation on and supported
    bool has_image;    ///< the presented frame is an 8-bit RGBA image (not native HDR float)
    bool reset;        ///< upscaler reset, scene cut, preset or menu change
    float frame_ms;    ///< real frame time
    bool failed;       ///< the context or a dispatch failed before
};

Skip Decide(const Input& in);

/// Generated frames per real frame: `frames` is spartanport.ini's frame_generation_frames
/// (1 = 2x, 2 = 3x, 3 = 4x); 0 with frame generation off.
int GeneratedFrames(int mode, int frames);

/// Moment of generated frame `index` (from 0), between the previous (0) and the current (1) real frame.
float InterpolationTime(int index, int generated);

/// Presenter frames in use: `base` covers 2x; every further generated frame needs one being shown
/// and one being made.
int FramePoolSize(int base, int generated);

class Pacing {
public:
    using Clock = std::chrono::steady_clock;
    /// Called once per new real frame, before presenting any member of its group. With one generated
    /// frame, when to show the real one.
    Clock::time_point RealDeadline(Clock::time_point ready);
    /// When to show member `index` of the group the last RealDeadline started: the generated frames
    /// from 0, then the real one at index `generated`.
    Clock::time_point Deadline(int index, int generated) const;

private:
    Clock::time_point previous{};
    Clock::duration interval{};
    bool has_previous = false;
};

} // namespace Vulkan::FrameGenerationPolicy
