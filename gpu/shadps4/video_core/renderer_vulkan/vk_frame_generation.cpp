// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_frame_generation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "common/scope_exit.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"

#include "ffx_vk_fsr3_3_1_5_bridge.h"
#include "spartanport_settings.h"
#include "video_core/renderer_vulkan/frame_generation_policy.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

namespace {

using Policy = FrameGenerationPolicy::Skip;

bool Rgba8(vk::Format format) {
    return format == vk::Format::eR8G8B8A8Unorm || format == vk::Format::eR8G8B8A8Srgb;
}

void Barrier(vk::CommandBuffer cmdbuf, vk::Image image, vk::ImageLayout old_layout,
             vk::ImageLayout new_layout, vk::PipelineStageFlags2 src_stage,
             vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst_stage,
             vk::AccessFlags2 dst_access) {
    const vk::ImageMemoryBarrier2 b{
        .srcStageMask = src_stage, .srcAccessMask = src_access,
        .dstStageMask = dst_stage, .dstAccessMask = dst_access,
        .oldLayout = old_layout, .newLayout = new_layout, .image = image,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
}

FfxVkFsr3_3_1_6FrameGenerationImage Describe(vk::Image image, vk::Format format, u32 w, u32 h,
                                             vk::ImageLayout layout, vk::ImageUsageFlags usage) {
    return {.image = VkImage(image), .format = VkFormat(format), .width = w, .height = h,
            .layout = VkImageLayout(layout), .usage = VkImageUsageFlags(usage)};
}

} // namespace

FrameGeneration::FrameGeneration(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {}

FrameGeneration::~FrameGeneration() {
    Destroy();
}

void FrameGeneration::Destroy() {
    if (context) {
        ffxVkFsr3_3_1_6FrameGenerationContextDestroy(context);
        context = nullptr;
    }
    in_flight.clear();
    color_image = VideoCore::UniqueImage{};
    depth_image = VideoCore::UniqueImage{};
    motion_image = VideoCore::UniqueImage{};
    for (Output& output : outputs) {
        output.views.clear();
        output.image = VideoCore::UniqueImage{};
    }
    width = height = frames = 0;
    prepared_last_frame = false;
}

void FrameGeneration::Fail(const char* reason) {
    failed = true;
    std::printf("FG: failed (%s), off\n", reason);
    SpartanSettings::Get().fg_problem = reason;
}

/// Side of the depth and motion images: they are flat (the optical flow finds the motion), so their size
/// changes no pixel of the generated frames, only what the passes over them cost: 16 ms at 4K and full size.
static u32 FlatSide(u32 side) {
    return std::max(side / 16, 8u);
}

bool FrameGeneration::EnsureContext(u32 w, u32 h, u32 count) {
    if (context && w == width && h == height && count == frames) {
        return true;
    }
    // Its shaders read and write storage images without a declared format.
    const auto features = instance.GetPhysicalDevice().getFeatures();
    if (!features.shaderStorageImageReadWithoutFormat ||
        !features.shaderStorageImageWriteWithoutFormat) {
        Fail("the graphics card cannot read storage images without a format");
        return false;
    }
    // A size change (a menu at another resolution) or another multiplier waits for the frames using the old context.
    if (context) {
        scheduler.Finish();
    }
    Destroy();
    const auto device = instance.GetDevice();
    const auto allocator = instance.GetAllocator();
    const auto make_image = [&](VideoCore::UniqueImage& image, vk::Format format,
                                vk::ImageUsageFlags usage, bool mutable_format, bool flat = false) {
        image = VideoCore::UniqueImage(device, allocator);
        image.Create(vk::ImageCreateInfo{
            .flags = mutable_format ? vk::ImageCreateFlagBits::eMutableFormat
                                    : vk::ImageCreateFlags{},
            .imageType = vk::ImageType::e2D, .format = format, .extent = {flat ? FlatSide(w) : w, flat ? FlatSide(h) : h, 1},
            .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal, .usage = usage,
            .initialLayout = vk::ImageLayout::eUndefined});
    };
    using Usage = vk::ImageUsageFlagBits;
    make_image(color_image, vk::Format::eR8G8B8A8Unorm,
               Usage::eSampled | Usage::eStorage | Usage::eTransferDst | Usage::eTransferSrc, false);
    make_image(depth_image, vk::Format::eR32Sfloat,
               Usage::eSampled | Usage::eStorage | Usage::eTransferDst, false, true);
    make_image(motion_image, vk::Format::eR16G16Sfloat,
               Usage::eSampled | Usage::eStorage | Usage::eTransferDst, false, true);
    for (u32 i = 0; i < count; ++i) {
        make_image(outputs[i].image, vk::Format::eR8G8B8A8Unorm,
                   Usage::eSampled | Usage::eStorage | Usage::eTransferSrc, true);
    }

    const FfxVkFsr3_3_1_6FrameGenerationCreateInfo create{
        .physicalDevice = VkPhysicalDevice(instance.GetPhysicalDevice()),
        .device = VkDevice(device), .maxRenderWidth = FlatSide(w), .maxRenderHeight = FlatSide(h),
        .displayWidth = w, .displayHeight = h, .colorFormat = VK_FORMAT_R8G8B8A8_UNORM,
        .multiFrame = count > 1 ? VK_TRUE : VK_FALSE};
    if (ffxVkFsr3_3_1_6FrameGenerationContextCreate(&create, &context) !=
        FFX_VK_FSR3_3_1_6_FRAMEGEN_OK) {
        context = nullptr;
        Fail("FSR 3.1 frame generation context creation failed");
        return false;
    }
    width = w;
    height = h;
    frames = count;
    std::printf("FG: FSR 3.1 frame generation %ux on the presented frame, %ux%u\n", count + 1, w, h);
    return true;
}

u32 FrameGeneration::Generate(vk::CommandBuffer cmdbuf, vk::Image source, vk::Format format,
                              u32 w, u32 h) {
    auto& settings = SpartanSettings::Get();
    if (settings.frame_generation != FrameGenerationPolicy::FgFsr) {
        settings.fg_status = nullptr;
        prepared_last_frame = false;
        return 0;
    }
    const u32 count = u32(FrameGenerationPolicy::GeneratedFrames(settings.frame_generation,
                                                                settings.frame_generation_frames));
    const auto now = std::chrono::steady_clock::now();
    float frame_ms = std::chrono::duration<float, std::milli>(now - last_frame).count();
    last_frame = now;
    if (!std::isfinite(frame_ms) || frame_ms <= 0.0f || frame_ms > 200.0f) {
        frame_ms = 16.6f;
    }
    // The first frame after a pause, a skipped frame, a new size or a new multiplier only starts the history.
    const bool reset =
        !prepared_last_frame || (context && (w != width || h != height || count != frames));
    const Policy skip = FrameGenerationPolicy::Decide(
        {.enabled = true, .has_image = source && Rgba8(format) && w && h, .reset = reset,
         .frame_ms = frame_ms, .failed = failed});
    ++real;
    if (skip != Policy::None) {
        ++skips[std::min<u32>(u32(skip), u32(Policy::Failed))];
    }
    if (skip == Policy::NoImage || skip == Policy::Failed || !EnsureContext(w, h, count)) {
        prepared_last_frame = false;
        Report();
        return 0;
    }
    // EnsureContext may have submitted the command buffer.
    cmdbuf = scheduler.CommandBuffer();

    auto* profiler = GpuProfiler::Get();
    if (profiler && !profiler->Records(&scheduler)) profiler = nullptr;
    const u64 resume = profiler ? profiler->Current() : 0;
    SCOPE_EXIT { if (profiler) profiler->Resume(resume); };
    if (profiler) {
        profiler->Mark(0xF6A00001, [] { return std::string{"FG frame copy"}; });
        cmdbuf = scheduler.CommandBuffer();
    }
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto copy = vk::PipelineStageFlagBits2::eCopy;
    const auto clear = vk::PipelineStageFlagBits2::eClear;
    const auto Read = vk::ImageLayout::eShaderReadOnlyOptimal;
    const auto General = vk::ImageLayout::eGeneral;
    const auto Src = vk::ImageLayout::eTransferSrcOptimal;
    const auto Dst = vk::ImageLayout::eTransferDstOptimal;

    // The presented frame, HUD included, into an image FSR may read as storage.
    Barrier(cmdbuf, source, Read, Src, all, vk::AccessFlagBits2::eMemoryWrite, copy,
            vk::AccessFlagBits2::eTransferRead);
    Barrier(cmdbuf, vk::Image(color_image), vk::ImageLayout::eUndefined, Dst, all,
            vk::AccessFlagBits2::eNone, copy, vk::AccessFlagBits2::eTransferWrite);
    const vk::ImageCopy region{.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                               .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                               .extent = {w, h, 1}};
    cmdbuf.copyImage(source, Src, vk::Image(color_image), Dst, region);
    Barrier(cmdbuf, source, Src, Read, copy, vk::AccessFlagBits2::eTransferRead, all,
            vk::AccessFlagBits2::eShaderRead);
    Barrier(cmdbuf, vk::Image(color_image), Dst, Read, copy, vk::AccessFlagBits2::eTransferWrite,
            all, vk::AccessFlagBits2::eShaderRead);
    // No game depth or motion: a flat depth and zero vectors, the optical flow does the rest.
    const vk::ImageSubresourceRange color_range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    for (const vk::Image image : {vk::Image(depth_image), vk::Image(motion_image)}) {
        Barrier(cmdbuf, image, vk::ImageLayout::eUndefined, Dst, all, vk::AccessFlagBits2::eNone,
                clear, vk::AccessFlagBits2::eTransferWrite);
        cmdbuf.clearColorImage(image, Dst, vk::ClearColorValue{std::array{0.0f, 0.0f, 0.0f, 0.0f}},
                               color_range);
        Barrier(cmdbuf, image, Dst, Read, clear, vk::AccessFlagBits2::eTransferWrite, all,
                vk::AccessFlagBits2::eShaderRead);
    }

    if (profiler) {
        profiler->Mark(0xF6A00003, [] { return std::string{"FG prepare and interpolation"}; });
        cmdbuf = scheduler.CommandBuffer();
    }
    ++frame_id;
    using Usage = vk::ImageUsageFlagBits;
    const auto color_usage = Usage::eSampled | Usage::eStorage | Usage::eTransferSrc |
                             Usage::eTransferDst;
    FfxVkFsr3_3_1_6FrameGenerationPrepareInfo prepare{};
    prepare.commandBuffer = VkCommandBuffer(cmdbuf);
    prepare.color = Describe(vk::Image(color_image), vk::Format::eR8G8B8A8Unorm, w, h, Read,
                             color_usage);
    prepare.depth = Describe(vk::Image(depth_image), vk::Format::eR32Sfloat, FlatSide(w), FlatSide(h), Read,
                             Usage::eSampled | Usage::eStorage | Usage::eTransferDst);
    prepare.motionVectors = Describe(vk::Image(motion_image), vk::Format::eR16G16Sfloat, FlatSide(w), FlatSide(h),
                                     Read, Usage::eSampled | Usage::eStorage | Usage::eTransferDst);
    prepare.renderWidth = FlatSide(w);
    prepare.renderHeight = FlatSide(h);
    prepare.motionVectorScaleX = 1.0f;
    prepare.motionVectorScaleY = 1.0f;
    prepare.frameTimeMilliseconds = frame_ms;
    prepare.minLuminance = 0.0f;
    prepare.maxLuminance = 1.0f;
    prepare.transferFunction = FFX_VK_FSR3_3_1_6_FRAMEGEN_TRANSFER_SRGB;
    prepare.cameraNear = 0.1f;
    prepare.cameraFar = 3000.0f;
    prepare.viewSpaceToMeters = 1.0f;
    prepare.cameraVerticalFovRadians = 1.0f;
    prepare.cameraUp[1] = 1.0f;
    prepare.cameraRight[0] = 1.0f;
    prepare.cameraForward[2] = -1.0f;
    prepare.frameId = frame_id;
    prepare.reset = reset ? VK_TRUE : VK_FALSE;
    if (ffxVkFsr3_3_1_6FrameGenerationContextRecordPrepare(context, &prepare) !=
        FFX_VK_FSR3_3_1_6_FRAMEGEN_OK) {
        Fail("FSR 3.1 frame generation prepare failed");
        Report();
        return 0;
    }
    FfxVkFsr3_3_1_6FrameGenerationDispatchInfo dispatch{};
    dispatch.commandBuffer = VkCommandBuffer(cmdbuf);
    dispatch.color = Describe(vk::Image(color_image), vk::Format::eR8G8B8A8Unorm, w, h, Read,
                              color_usage);
    dispatch.displayWidth = w;
    dispatch.displayHeight = h;
    dispatch.frameTimeMilliseconds = frame_ms;
    dispatch.cameraNear = 0.1f;
    dispatch.cameraFar = 3000.0f;
    dispatch.viewSpaceToMeters = 1.0f;
    dispatch.cameraVerticalFovRadians = 1.0f;
    dispatch.minLuminance = 0.0f;
    dispatch.maxLuminance = 1.0f;
    dispatch.transferFunction = FFX_VK_FSR3_3_1_6_FRAMEGEN_TRANSFER_SRGB;
    dispatch.frameId = frame_id;
    dispatch.reset = reset ? VK_TRUE : VK_FALSE;
    for (u32 i = 0; i < count; ++i) {
        const vk::Image output{GeneratedImage(i)};
        Barrier(cmdbuf, output, vk::ImageLayout::eUndefined, General, all,
                vk::AccessFlagBits2::eNone, all,
                vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
        dispatch.output = Describe(output, vk::Format::eR8G8B8A8Unorm, w, h, General,
                                   Usage::eSampled | Usage::eStorage | Usage::eTransferSrc);
        dispatch.interpolationFactor = FrameGenerationPolicy::InterpolationTime(int(i), int(count));
        dispatch.moreDispatchesFollow = i + 1 < count ? VK_TRUE : VK_FALSE;
        if (ffxVkFsr3_3_1_6FrameGenerationContextRecordDispatch(context, &dispatch) !=
            FFX_VK_FSR3_3_1_6_FRAMEGEN_OK) {
            Fail("FSR 3.1 frame generation dispatch failed");
            ++skips[u32(Policy::Failed)];
            Report();
            return 0;
        }
    }
    in_flight.emplace_back(frame_id, scheduler.CurrentTick());
    while (!in_flight.empty() && scheduler.IsFree(in_flight.front().second)) {
        ffxVkFsr3_3_1_6FrameGenerationContextRetireFrame(context, in_flight.front().first);
        in_flight.pop_front();
    }
    prepared_last_frame = true;
    if (skip != Policy::None) {
        Report();
        return 0;
    }
    for (u32 i = 0; i < count; ++i) {
        Barrier(cmdbuf, GeneratedImage(i), General, Read, all, vk::AccessFlagBits2::eShaderWrite,
                all, vk::AccessFlagBits2::eShaderRead);
    }
    generated += count;
    Report();
    return count;
}

vk::ImageView FrameGeneration::GeneratedView(u32 index, vk::Format format) {
    auto& views = outputs[index].views;
    for (const auto& [view_format, view] : views) {
        if (view_format == format) {
            return *view;
        }
    }
    const vk::ImageViewUsageCreateInfo sampled{.usage = vk::ImageUsageFlagBits::eSampled};
    auto view = Check(instance.GetDevice().createImageViewUnique({
        .pNext = &sampled, .image = GeneratedImage(index), .viewType = vk::ImageViewType::e2D,
        .format = format,
        .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                       vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eOne},
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}}));
    const vk::ImageView handle = *view;
    views.emplace_back(format, std::move(view));
    return handle;
}

void FrameGeneration::Report() {
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - report_start).count();
    if (seconds < 1.0) {
        return;
    }
    const int real_fps = int(std::lround(real / seconds));
    SpartanSettings::Get().fg_game_fps = generated ? float(real / seconds) : 0.0f;
    const int shown_fps = int(std::lround((real + generated) / seconds));
    auto& status = this->status[status_index ^= 1];
    const std::string name = "FSR FG " + std::to_string(frames ? frames + 1 : 2) + "x, ";
    status = failed ? std::string("FSR FG off: ") + SpartanSettings::Get().fg_problem.load()
         : generated ? name + std::to_string(real_fps) + " -> " +
                           std::to_string(shown_fps) + " fps"
                     : name + "inactive (" +
                           std::string(skips[u32(Policy::NoImage)] ? "no image" : "starting") + ")";
    SpartanSettings::Get().fg_status = status.c_str();
    // spartanport: why frame generation skipped frames, once a second (SPARTAN_FRAME_STATS).
    static const bool stats = std::getenv("SPARTAN_FRAME_STATS") != nullptr;
    if (stats) {
        std::printf("FG stats: %u real, %u generated; skipped: no image %u, reset %u, failed %u\n",
                    real, generated, skips[u32(Policy::NoImage)], skips[u32(Policy::Reset)],
                    skips[u32(Policy::Failed)]);
    }
    report_start = now;
    real = generated = 0;
    std::fill(std::begin(skips), std::end(skips), 0u);
}

} // namespace Vulkan
