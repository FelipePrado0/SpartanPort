// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include <deque>

#include <condition_variable>

#include "core/libraries/videoout/buffer.h"
#include "spartanport_health.h"
#include "video_core/renderer_vulkan/host_passes/aa_pass.h"
#include "video_core/renderer_vulkan/host_passes/fsr_pass.h"
#include "video_core/renderer_vulkan/host_passes/pp_pass.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/frame_generation_policy.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Frontend {
class WindowSDL;
}

namespace AmdGpu {
struct Liverpool;
}

namespace Vulkan {

struct Frame {
    u32 width;
    u32 height;
    VmaAllocation allocation;
    vk::Image image;
    vk::ImageView image_view;
    vk::Fence present_done;
    vk::Semaphore ready_semaphore;
    u64 ready_tick;
    bool is_hdr{false};
    u8 id{};
    vk::Format format{}; ///< spartanport: of `image` (screenshots)
    /// spartanport: frame generation's frames, shown in order before this one (Present).
    std::vector<Frame*> generated;
    bool is_generated = false; ///< spartanport: a frame generation frame (screenshots say so)
    /// spartanport: the SDR picture expanded to HDR10 (pp.hdr 2): the nits of its white, which
    /// screenshots map back to white; 0 for any other frame.
    float sdr_white_nits = 0.0f;
    /// spartanport: with sdr_white_nits, the peak its highlights were rolled off towards, which
    /// screenshots undo before mapping white back; 0 for any other frame.
    float sdr_peak_nits = 0.0f;
    SpartanHealth::FrameView health; ///< spartanport: the game's camera of this frame (bars over the enemies)
};

enum SchedulerType {
    Draw,
    Present,
    CpuFlip,
};

class Rasterizer;

class Presenter {
public:
    Presenter(Frontend::WindowSDL& window, AmdGpu::Liverpool* liverpool);
    ~Presenter();

    HostPasses::PostProcessingPass::Settings& GetPPSettingsRef() {
        return pp_settings;
    }

    HostPasses::FsrPass::Settings& GetFsrSettingsRef() {
        return fsr_settings;
    }

    Frontend::WindowSDL& GetWindow() const {
        return window;
    }

    Rasterizer& GetRasterizer() const {
        return *rasterizer.get();
    }

    bool IsHDRSupported() const {
        return swapchain.HasHDR();
    }

    /// Called on every flip with whether the game outputs BT.2020 PQ. spartanport: with HDR output
    /// the swapchain is HDR10 from the start (Swapchain constructor) and stays so; the post process
    /// pass passes the game's own PQ through (1) or expands its SDR picture (2). With native HDR (3)
    /// the game's picture, from its float scene targets, goes through the native-HDR display pass.
    void SetHDR(bool enable) {
        if (!IsHDRSupported()) {
            return;
        }
        pp_settings.hdr = enable ? 1 : native_hdr ? 3 : 2;
    }

    VideoCore::Image& RegisterVideoOutSurface(
        const Libraries::VideoOut::BufferAttributeGroup& attribute, VAddr cpu_address) {
        vo_buffers_addr.emplace_back(cpu_address);
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        const auto image_id = texture_cache.FindImage(desc);
        auto& image = texture_cache.GetImage(image_id);
        image.usage.vo_surface = 1u;
        return image;
    }

    bool IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const;

    Frame* PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                        VAddr cpu_address);

    Frame* PrepareBlankFrame(bool present_thread);

    void Present(Frame* frame, bool is_reusing_frame = false, bool is_game_frame = true);
    /// spartanport: a black frame with the loading screen (SpartanOverlay::SetLoading) only.
    void PresentLoadingFrame();
    Frame* PrepareLastFrame();

private:
    Frame* GetRenderFrame();

    void RecreateFrame(Frame* frame, u32 width, u32 height);

    void SetExpectedGameSize(s32 width, s32 height);

private:
    float expected_ratio{1920.0 / 1080.0f};
    u32 expected_frame_width{1920};
    u32 expected_frame_height{1080};

    Frontend::WindowSDL& window;
    Instance instance;
    HostPasses::AaPass aa_pass;
    HostPasses::FsrPass fsr_pass;
    HostPasses::FsrPass::Settings fsr_settings{};
    HostPasses::PostProcessingPass::Settings pp_settings{};
    /// spartanport: native HDR (SpartanSettings::hdr_native at start, HDR10 swapchain; docs/HDR.md).
    bool native_hdr = false;
    HostPasses::PostProcessingPass pp_pass;
    AmdGpu::Liverpool* liverpool;
    Scheduler draw_scheduler;
    std::deque<u64> recent_frame_ticks; ///< spartanport: SPARTAN_FRAMES_AHEAD bound (PrepareFrame)
    Scheduler present_scheduler;
    Scheduler flip_scheduler;
    Swapchain swapchain;
    Runtime runtime;
    std::unique_ptr<Rasterizer> rasterizer;
    VideoCore::TextureCache& texture_cache;
    vk::UniqueCommandPool command_pool;
    std::vector<Frame> present_frames;
    std::queue<Frame*> free_queue;
    /// spartanport: present_frames given to free_queue so far; 3x and 4x frame generation need more.
    u32 frames_in_use = 0;
    Frame* last_submit_frame;
    std::mutex free_mutex;
    std::condition_variable free_cv;
    std::condition_variable_any frame_cv;
    std::vector<VAddr> vo_buffers_addr;
    /// spartanport: frame generation pacing, the generated frames evenly between real ones.
    FrameGenerationPolicy::Pacing frame_pacing;
};

} // namespace Vulkan
