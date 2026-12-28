// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: AMD FSR 3.1 frame generation (FireBurn/FSR-Vulkan, 3.1.6 FI/OF) on the finished
// frame, HUD included (19/12, Felipe: frame generation in the whole game, never off). No game depth
// or motion: FSR's optical flow finds the motion between two presented frames, so it works in
// every scene and menu, with or without an upscaler. The HUD may shimmer when the camera turns fast.
#pragma once

#include <array>
#include <chrono>
#include <deque>
#include <string>
#include <utility>

#include "common/types.h"
#include "video_core/renderer_vulkan/frame_generation_policy.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image.h"

struct FfxVkFsr3_3_1_6FrameGenerationContext;

namespace Vulkan {

class Instance;
class Scheduler;

class FrameGeneration {
public:
    FrameGeneration(const Instance& instance, Scheduler& scheduler);
    ~FrameGeneration();

    /// The display pass is done (Presenter::PrepareFrame). `source` is the frame about to be shown
    /// (8-bit RGBA, shader-read layout, restored on return). Returns how many frames were
    /// generated to show first (same size), 0 to 3. May submit the scheduler's command buffer:
    /// fetch it again.
    u32 Generate(vk::CommandBuffer cmdbuf, vk::Image source, vk::Format format, u32 width,
                       u32 height);

    /// Generated frame `index`, in the order they are shown.
    vk::Image GeneratedImage(u32 index) {
        return vk::Image(outputs[index].image);
    }

    /// A sampled view of generated frame `index` in `format` (an 8-bit RGBA format).
    vk::ImageView GeneratedView(u32 index, vk::Format format);

private:
    bool EnsureContext(u32 width, u32 height, u32 frames);
    void Destroy();
    void Fail(const char* reason);
    void Report();

    const Instance& instance;
    Scheduler& scheduler;

    FfxVkFsr3_3_1_6FrameGenerationContext* context = nullptr;
    u32 width = 0, height = 0;
    u32 frames = 0; ///< generated frames per real frame the context was made for
    VideoCore::UniqueImage color_image, depth_image, motion_image;
    struct Output {
        VideoCore::UniqueImage image;
        std::vector<std::pair<vk::Format, vk::UniqueImageView>> views;
    };
    std::array<Output, FrameGenerationPolicy::MaxGeneratedFrames> outputs;

    u64 frame_id = 0;
    bool failed = false;
    bool prepared_last_frame = false;
    std::chrono::steady_clock::time_point last_frame = std::chrono::steady_clock::now();
    /// Frame ids with the GPU tick that retires their temporary views.
    std::deque<std::pair<u64, u64>> in_flight;

    // Once a second: real and generated frames, skips by reason.
    std::chrono::steady_clock::time_point report_start = std::chrono::steady_clock::now();
    u32 real = 0, generated = 0, skips[u32(FrameGenerationPolicy::Skip::Failed) + 1] = {};
    /// Two buffers: the Insert menu reads one while the other is written.
    std::string status[2];
    u32 status_index = 0;
};

} // namespace Vulkan
