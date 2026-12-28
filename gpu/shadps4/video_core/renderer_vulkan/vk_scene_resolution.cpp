// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_scene_resolution.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/host_shaders/depth_resample_frag.h"
#include "video_core/host_shaders/depth_stencil_resample_frag.h"
#include "video_core/host_shaders/depth_stencil_bits_frag.h"
#include "video_core/host_shaders/fs_tri_vert.h"
#include "video_core/host_shaders/hdr_scene_comp.h"
#include "video_core/host_shaders/hdr_video_comp.h"
#include "video_core/host_shaders/hdr_target_copy_frag.h"
#include "spartanport_hdr_targets.h"
#include "spartanport_settings.h"
#include "spartanport_toggles.h"
#include <bit>
#include <cmath>
#include <vk_mem_alloc.h>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_set>

namespace Vulkan {
SceneTargets::SceneTargets(const Instance& i, Scheduler& s, Runtime& r,
                           VideoCore::TextureCache& t)
    : SceneTargets(i, s, r, [&t](VideoCore::ImageId id, u64 uid) {
        return t.TryGetImage(id, uid);
    }) {}
SceneTargets::SceneTargets(const Instance& i, Scheduler& s, Runtime& r, Lookup get)
    : instance{i}, scheduler{s}, runtime{r}, lookup{std::move(get)} {
    runtime.scene_targets = this;
    const char* force = std::getenv("SPARTAN_SCENE_STENCIL_BITS");
    force_stencil_bits = force && force[0] == '1';
    CreateResampleResources();
}
SceneTargets::~SceneTargets() {
    scheduler.Finish();
    runtime.scene_targets = nullptr;
}
vk::FormatFeatureFlags SceneTargets::Features(vk::Format format) const {
    // Called for every attachment of every draw: the driver query was ~5% of the GPU thread.
    // Core formats index a flat table; extension formats (large enum values) use the map.
    const auto index = u32(format);
    if (index < format_table.size() && format_known[index]) return format_table[index];
    if (index >= format_table.size()) {
        if (const auto it = format_features.find(format); it != format_features.end()) {
            return it->second;
        }
    }
    const auto features =
        instance.GetPhysicalDevice().getFormatProperties(format).optimalTilingFeatures;
    if (index < format_table.size()) {
        format_table[index] = features;
        format_known[index] = true;
    } else {
        format_features.emplace(format, features);
    }
    return features;
}
bool SceneTargets::Blittable(vk::Format format) const {
    const auto features = Features(format);
    const auto required = vk::FormatFeatureFlagBits::eBlitSrc | vk::FormatFeatureFlagBits::eBlitDst;
    return (features & required) == required;
}
bool SceneTargets::ShaderResampled(const VideoCore::Image& image) const {
    const auto format = image.backing->image.image_ci.format;
    if (!image.info.props.is_depth || (Blittable(format) && !force_stencil_bits)) return false;
    const auto features = Features(format);
    const auto required = vk::FormatFeatureFlagBits::eSampledImage |
                          vk::FormatFeatureFlagBits::eDepthStencilAttachment;
    // Without shader stencil export (e.g. Pascal) depth/stencil stays native: the eight-draw
    // stencil resampler costs too much on such GPUs. SPARTAN_SCENE_STENCIL_BITS=1 forces it (tests).
    return (features & required) == required &&
           (!(image.aspect_mask & vk::ImageAspectFlagBits::eStencil) ||
            instance.IsShaderStencilExportSupported() || force_stencil_bits);
}
// spartanport: native-HDR float targets. Views of the 8-bit image that decode sRGB in hardware, and those
// that read its bytes in B, G, R order (byte 2 is their red).
static bool SrgbView(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8B8A8Srgb:
    case vk::Format::eB8G8R8A8Srgb:
    case vk::Format::eA8B8G8R8SrgbPack32:
        return true;
    default:
        return false;
    }
}
// Native-HDR float targets: the proxy can stand in for the 8-bit image only for a view that reads its bytes as
// normalized values (what the proxy stores). An sRGB view expects the hardware decode; an integer view
// (UINT/SINT, e.g. a compute pass copying the scene's bits) expects the raw bytes. Both read the 8-bit image.
static bool HdrReadable(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eA8B8G8R8UnormPack32:
        return true;
    default:
        return false;
    }
}
static bool BgrView(vk::Format format) {
    switch (format) {
    case vk::Format::eB8G8R8A8Srgb:
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Snorm:
    case vk::Format::eB8G8R8A8Uint:
    case vk::Format::eB8G8R8A8Sint:
        return true;
    default:
        return false;
    }
}
// 1 for the scene size, 2 for half resolution (the game's post-processing chain), else 0.
// Half resolution needs a scene size that halves exactly: the proxy keeps the scene's factor,
// so the shaders' FragCoord conversion (1920 / scene width) stays correct for it.
static u32 SizeDivisor(const VideoCore::ImageInfo& i, SceneResolution::Size scene) {
    if (i.size.width == 1920 && i.size.height == 1080) return 1;
    if (i.size.width == 960 && i.size.height == 540 && scene.width % 2 == 0 &&
        scene.height % 2 == 0 && !SpartanToggle::Disabled(SpartanToggle::SceneHalfRes)) {
        return 2;
    }
    return 0;
}
bool SceneTargets::Eligible(const VideoCore::Image& image) const {
    const auto& i = image.info;
    if (image.scene_proxy && IsHdr(image)) {
        return false; // a native-HDR float target keeps its own (native-size) proxy
    }
    const u32 div = SizeDivisor(i, size);
    if (!div || i.size.depth != 1 || i.resources.layers != 1 || i.num_samples != 1 ||
        i.props.is_block || !image.backing || image.backing->num_samples != 1) {
        return false;
    }
    if (i.resources.levels != 1) {
        // Mip chains (the bloom pyramid at half resolution): one blitted proxy per level.
        return div == 2 && i.resources.levels <= 16 && !i.props.is_depth &&
               Blittable(image.backing->image.image_ci.format);
    }
    return Blittable(image.backing->image.image_ci.format) || ShaderResampled(image);
}
bool SceneTargets::EligibleScene(const VideoCore::Image& image) const {
    return image.info.size.width == 1920 && image.info.size.height == 1080 && Eligible(image);
}
SceneResolution::Size SceneTargets::ProxySize(const VideoCore::Image& image, u32 level) const {
    const u32 div = std::max(1u, SizeDivisor(image.info, size));
    return {std::max(1u, size.width / div >> level), std::max(1u, size.height / div >> level)};
}
bool SceneTargets::SetSize(SceneResolution::Size next) {
    if (next == size) return false;
    ResolveAll();
    scheduler.Finish();
    entries.clear(); // no command buffer can still reference these images/views
    tracked.clear();
    hdr_entries = 0;
    ++generation;
    recent = {};
    size = next;
    std::printf("Scene resolution: raster %ux%u, half-resolution targets %ux%u, UI 1920x1080 "
                "(live)\n", size.width, size.height, size.width / 2, size.height / 2);
    return true;
}
void SceneTargets::ResolveAll() {
    for (auto& [key, entry] : entries) {
        if (entry->state.dirty) {
            if (auto* image = lookup(entry->source, entry->uid)) Copy(*entry, *image, true);
        }
    }
}
void SceneTargets::NativeAccess(VideoCore::Image& image, vk::AccessFlags2 access) {
    if (copying || !image.scene_proxy) return; // most images never had a proxy
    constexpr auto writes = vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite |
        vk::AccessFlagBits2::eColorAttachmentWrite | vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
        vk::AccessFlagBits2::eMemoryWrite;
    const u32 levels = std::min(16u, image.info.resources.levels);
    for (u32 level = 0; level < levels; ++level) {
        const auto it = entries.find(Key(image.image_uid, level));
        if (it == entries.end()) continue;
        auto& entry = *it->second;
        if (entry.hdr && (entry.state.dirty || (access & writes)) &&
            SpartanHdr::TargetKindOf(image.info.guest_address) ==
                SpartanHdr::TargetKind::Scene) {
            // Native-HDR float targets: what made one go back to 8 bits (a write also clips it for good).
            const bool write = bool(access & writes);
            const bool transfer = bool(access & (vk::AccessFlagBits2::eTransferRead |
                                                 vk::AccessFlagBits2::eTransferWrite));
            SpartanHdr::LogOnce(
                write ? (transfer ? 5 : 4) : (transfer ? 7 : 6),
                write ? (transfer ? "HDR: a copy or upload wrote a float scene target's 8-bit image (clips it)"
                                  : "HDR: a pass wrote a float scene target's 8-bit image (clips it; last shader bound)")
                      : (transfer ? "HDR: a copy or readback read a float scene target's 8-bit image"
                                  : "HDR: a pass read a float scene target's 8-bit image (last shader bound)"),
                SpartanHdr::CurrentShader());
        }
        if ((access & writes) && entry.hdr && entry.state.valid &&
            SpartanHdr::TargetKindOf(image.info.guest_address) ==
                SpartanHdr::TargetKind::Scene) {
            ++hdr_clips;
        }
        if (entry.state.dirty) Copy(entry, image, true);
        if (access & writes) entry.state.NativeWrite();
    }
}
void SceneTargets::Transition(Entry& e, vk::ImageAspectFlags aspect, vk::ImageLayout layout,
                               vk::PipelineStageFlags2 stages, vk::AccessFlags2 access) {
    scheduler.EndRendering();
    const vk::ImageMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = stages, .dstAccessMask = access,
        .oldLayout = e.layout, .newLayout = layout,
        .image = e.image, .subresourceRange = {aspect, 0, 1, 0, 1},
    };
    scheduler.Record([barrier](vk::CommandBuffer cmd) {
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    });
    e.layout = layout;
}
void SceneTargets::Copy(Entry& e, VideoCore::Image& original, bool to_native) {
    if (e.hdr) {
        HdrCopy(e, original, to_native);
        return;
    }
    copying = true;
    scheduler.EndRendering();
    const Runtime::TransferMark mark{runtime, to_native ? "scene proxy resolve" : "scene proxy fill",
                                     original};
    if (debug) {
        std::printf("Scene %s: %s %ux%u level %u\n", to_native ? "resolve" : "fill",
                    vk::to_string(original.info.pixel_format).c_str(), original.info.size.width,
                    original.info.size.height, e.level);
    }
    const vk::Image src = to_native ? vk::Image(e.image) : original.GetImage();
    const vk::Image dst = to_native ? original.GetImage() : vk::Image(e.image);
    if (ShaderResampled(original)) {
        constexpr auto read_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
        constexpr auto write_layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        constexpr auto read_stage = vk::PipelineStageFlagBits2::eFragmentShader;
        constexpr auto write_stage = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                     vk::PipelineStageFlagBits2::eLateFragmentTests;
        constexpr auto read_access = vk::AccessFlagBits2::eShaderSampledRead;
        constexpr auto write_access = vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                                      vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        runtime.Transit(&original, to_native ? write_layout : read_layout,
                        to_native ? write_stage : read_stage,
                        to_native ? write_access : read_access);
        runtime.FlushBarriers();
        Transition(e, original.aspect_mask, to_native ? read_layout : write_layout,
                   to_native ? read_stage : write_stage, to_native ? read_access : write_access);
        const auto& proxy = e.image.image_ci.extent;
        Resample(src, dst, original,
                 to_native ? vk::Extent2D{original.info.size.width, original.info.size.height}
                           : vk::Extent2D{proxy.width, proxy.height});
        // (Depth proxies are single-level: Eligible.)
        if (to_native) e.state.Resolved(); else e.state.CopiedToProxy();
        copying = false;
        return;
    }
    const VideoCore::SubresourceRange level_range{.base = {e.level, 0}, .extent = {1, 1}};
    runtime.Transit(&original, to_native ? vk::ImageLayout::eTransferDstOptimal
                                       : vk::ImageLayout::eTransferSrcOptimal,
                    vk::PipelineStageFlagBits2::eTransfer,
                    to_native ? vk::AccessFlagBits2::eTransferWrite : vk::AccessFlagBits2::eTransferRead,
                    level_range);
    runtime.FlushBarriers();
    Transition(e, original.aspect_mask,
               to_native ? vk::ImageLayout::eTransferSrcOptimal : vk::ImageLayout::eTransferDstOptimal,
               vk::PipelineStageFlagBits2::eTransfer,
               to_native ? vk::AccessFlagBits2::eTransferRead : vk::AccessFlagBits2::eTransferWrite);
    const vk::Offset3D native{s32(std::max(1u, original.info.size.width >> e.level)),
                              s32(std::max(1u, original.info.size.height >> e.level)), 1};
    const vk::Offset3D reduced{s32(e.image.image_ci.extent.width),
                               s32(e.image.image_ci.extent.height), 1};
    for (auto aspect : {vk::ImageAspectFlagBits::eColor, vk::ImageAspectFlagBits::eDepth,
                        vk::ImageAspectFlagBits::eStencil}) {
        if (!(original.aspect_mask & aspect)) continue;
        const vk::ImageBlit region{
            .srcSubresource = {aspect, to_native ? 0u : e.level, 0, 1},
            .srcOffsets = std::array{vk::Offset3D{}, to_native ? reduced : native},
            .dstSubresource = {aspect, to_native ? e.level : 0u, 0, 1},
            .dstOffsets = std::array{vk::Offset3D{}, to_native ? native : reduced},
        };
        // Nearest preserves depth/stencil and avoids assuming linear blit support for
        // integer G-buffer formats. FSR reconstructs color at the HDR scene boundary.
        scheduler.Record([src,dst,region](vk::CommandBuffer cmd) {
            cmd.blitImage(src, vk::ImageLayout::eTransferSrcOptimal, dst,
                          vk::ImageLayout::eTransferDstOptimal, region, vk::Filter::eNearest);
        });
    }
    if (to_native) e.state.Resolved(); else e.state.CopiedToProxy();
    copying = false;
}
void SceneTargets::Resample(vk::Image src, vk::Image dst, const VideoCore::Image& original,
                            vk::Extent2D dst_size) {
    const auto device = instance.GetDevice();
    const auto format = original.backing->image.image_ci.format;
    const bool stencil = bool(original.aspect_mask & vk::ImageAspectFlagBits::eStencil);
    const bool stencil_bits = stencil && !depth_stencil_frag;
    const auto make_view = [&](vk::Image image, vk::ImageAspectFlags aspect,
                               vk::ImageUsageFlags usage) {
        const vk::ImageViewUsageCreateInfo usage_ci{.usage = usage};
        return Check(device.createImageView({
            .pNext = &usage_ci, .image = image, .viewType = vk::ImageViewType::e2D,
            .format = format, .subresourceRange = {aspect, 0, 1, 0, 1},
        }));
    };
    const auto depth_view = make_view(src, vk::ImageAspectFlagBits::eDepth,
                                      vk::ImageUsageFlagBits::eSampled);
    const auto stencil_view = stencil ? make_view(src, vk::ImageAspectFlagBits::eStencil,
                                                  vk::ImageUsageFlagBits::eSampled)
                                      : vk::ImageView{};
    const auto target_view = make_view(dst, original.aspect_mask,
                                       vk::ImageUsageFlagBits::eDepthStencilAttachment);
    scheduler.DeferOperation([device, depth_view, stencil_view, target_view] {
        device.destroyImageView(depth_view);
        if (stencil_view) device.destroyImageView(stencil_view);
        device.destroyImageView(target_view);
    });
    const auto pipeline = ResamplePipeline(format, stencil);
    const auto layout = *resample_layout;
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const vk::RenderingAttachmentInfo attachment{
            .imageView = target_view,
            .imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eDontCare,
            .storeOp = vk::AttachmentStoreOp::eStore,
        };
        auto stencil_attachment = attachment;
        if (stencil_bits) {
            stencil_attachment.loadOp = vk::AttachmentLoadOp::eClear;
            stencil_attachment.clearValue.depthStencil = vk::ClearDepthStencilValue{0.f, 0};
        }
        cmd.beginRendering({
            .renderArea = {{0, 0}, dst_size}, .layerCount = 1,
            .pDepthAttachment = &attachment,
            .pStencilAttachment = stencil ? &stencil_attachment : nullptr,
        });
        const std::array infos{
            vk::DescriptorImageInfo{{}, depth_view, vk::ImageLayout::eShaderReadOnlyOptimal},
            vk::DescriptorImageInfo{{}, stencil_view, vk::ImageLayout::eShaderReadOnlyOptimal},
        };
        const std::array writes{
            vk::WriteDescriptorSet{.dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eSampledImage,
                                   .pImageInfo = &infos[0]},
            vk::WriteDescriptorSet{.dstBinding = 1, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eSampledImage,
                                   .pImageInfo = &infos[1]},
        };
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, layout, 0,
                                 vk::ArrayProxy<const vk::WriteDescriptorSet>(
                                     stencil ? 2u : 1u, writes.data()));
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        cmd.setViewportWithCount(vk::Viewport{0.f, 0.f, float(dst_size.width),
                                              float(dst_size.height), 0.f, 1.f});
        cmd.setScissorWithCount(vk::Rect2D{{0, 0}, dst_size});
        if (stencil_bits) {
            // Copy depth first, then reconstruct all eight stencil bits without needing
            // VK_EXT_shader_stencil_export (e.g. Pascal). Discard keeps unset bits clear.
            for (u32 bit : {0u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u}) {
                cmd.pushConstants(layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(bit), &bit);
                cmd.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack, bit);
                cmd.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, bit);
                cmd.draw(3, 1, 0, 0);
            }
        } else {
            cmd.draw(3, 1, 0, 0);
        }
        cmd.endRendering();
    });
    // The guest pipelines' dynamic state must be emitted again after this pipeline.
    scheduler.GetDynamicState().Invalidate();
}
void SceneTargets::CreateResampleResources() {
    const auto device = instance.GetDevice();
    fs_tri_vert = vk::UniqueShaderModule(CompileSPV(FS_TRI_VERT, device), device);
    depth_frag = vk::UniqueShaderModule(CompileSPV(DEPTH_RESAMPLE_FRAG, device), device);
    if (instance.IsShaderStencilExportSupported() && !force_stencil_bits) {
        depth_stencil_frag =
            vk::UniqueShaderModule(CompileSPV(DEPTH_STENCIL_RESAMPLE_FRAG, device), device);
    }
    if (!depth_stencil_frag) {
        stencil_bits_frag =
            vk::UniqueShaderModule(CompileSPV(DEPTH_STENCIL_BITS_FRAG, device), device);
    }
    hdr_copy_frag = vk::UniqueShaderModule(CompileSPV(HDR_TARGET_COPY_FRAG, device), device);
    const std::array bindings{
        vk::DescriptorSetLayoutBinding{0, vk::DescriptorType::eSampledImage, 1,
                                       vk::ShaderStageFlagBits::eFragment},
        vk::DescriptorSetLayoutBinding{1, vk::DescriptorType::eSampledImage, 1,
                                       vk::ShaderStageFlagBits::eFragment},
    };
    resample_set_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()), .pBindings = bindings.data(),
    }));
    const auto set_layout = *resample_set_layout;
    const vk::PushConstantRange push{vk::ShaderStageFlagBits::eFragment, 0, sizeof(u32)};
    resample_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1, .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
    }));
}
vk::Pipeline SceneTargets::ResamplePipeline(vk::Format format, bool stencil) {
    const bool stencil_bits = stencil && !depth_stencil_frag;
    const std::pair key{format, stencil};
    for (const auto& [k, pipeline] : resample_pipelines) if (k == key) return *pipeline;
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    const vk::PipelineMultisampleStateCreateInfo multisampling{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };
    // Reference, compare and write masks are static; the exported value replaces the reference.
    const vk::StencilOpState stencil_op{
        .failOp = vk::StencilOp::eReplace, .passOp = vk::StencilOp::eReplace,
        .depthFailOp = vk::StencilOp::eReplace, .compareOp = vk::CompareOp::eAlways,
        .compareMask = 0xff, .writeMask = 0xff, .reference = 0,
    };
    const vk::PipelineDepthStencilStateCreateInfo depth_state{
        .depthTestEnable = true, .depthWriteEnable = true,
        .depthCompareOp = vk::CompareOp::eAlways,
        .stencilTestEnable = stencil, .front = stencil_op, .back = stencil_op,
    };
    const std::array dynamic_states{vk::DynamicState::eViewportWithCount,
                                    vk::DynamicState::eScissorWithCount,
                                    vk::DynamicState::eStencilWriteMask,
                                    vk::DynamicState::eStencilReference};
    const vk::PipelineDynamicStateCreateInfo dynamic_info{
        .dynamicStateCount = stencil_bits ? 4u : 2u, .pDynamicStates = dynamic_states.data(),
    };
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eVertex,
                                          .module = *fs_tri_vert, .pName = "main"},
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eFragment,
                                          .module = stencil ? (stencil_bits ? *stencil_bits_frag :
                                                             *depth_stencil_frag) : *depth_frag,
                                          .pName = "main"},
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .depthAttachmentFormat = format,
        .stencilAttachmentFormat = stencil ? format : vk::Format::eUndefined,
    };
    const vk::PipelineColorBlendStateCreateInfo color_blending{};
    const vk::PipelineViewportStateCreateInfo viewport_info{};
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineRasterizationStateCreateInfo raster{.lineWidth = 1.f};
    auto pipeline = Check(instance.GetDevice().createGraphicsPipelineUnique(VK_NULL_HANDLE, {
        .pNext = &rendering, .stageCount = u32(stages.size()), .pStages = stages.data(),
        .pVertexInputState = &vertex_input, .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport_info, .pRasterizationState = &raster,
        .pMultisampleState = &multisampling, .pDepthStencilState = &depth_state,
        .pColorBlendState = &color_blending, .pDynamicState = &dynamic_info,
        .layout = *resample_layout,
    }));
    const auto result = *pipeline;
    resample_pipelines.emplace_back(key, std::move(pipeline));
    return result;
}
SceneTargets::Entry& SceneTargets::Get(VideoCore::ImageId id, u32 level) {
    auto& original = *lookup(id, 0);
    const u64 key = Key(original.image_uid, level);
    // A draw has up to six targets, mostly the same as the previous draw's.
    for (const auto& [recent_key, recent_entry] : recent) {
        if (recent_entry && recent_key == key) {
            if (!recent_entry->state.valid) Copy(*recent_entry, original, false);
            return *recent_entry;
        }
    }
    auto& entry = entries[key];
    original.scene_proxy = true;
    original.Unsteady();
    if (!entry) {
        entry = std::make_unique<Entry>();
        entry->source = id;
        entry->uid = original.image_uid;
        entry->level = level;
        entry->image = VideoCore::UniqueImage(instance.GetDevice(), instance.GetAllocator());
        auto ci = original.backing->image.image_ci;
        ci.pNext = nullptr;
        const auto proxy = ProxySize(original, level);
        ci.extent = vk::Extent3D{proxy.width, proxy.height, 1};
        ci.mipLevels = 1;
        entry->image.Create(ci);
        tracked.insert(original.image_uid);
    }
    recent[recent_next++ % recent.size()] = {key, entry.get()};
    if (!entry->state.valid) Copy(*entry, original, false);
    return *entry;
}
vk::ImageView SceneTargets::View(Entry& e, const VideoCore::Image& original,
                                 const VideoCore::ImageViewInfo& info) {
    for (const auto& [key,view] : e.views) if (key == info) return *view;
    const auto aspect = original.info.props.is_depth
        ? (info.is_storage ? original.aspect_mask : vk::ImageAspectFlags(vk::ImageAspectFlagBits::eDepth))
        : vk::ImageAspectFlags(vk::ImageAspectFlagBits::eColor);
    const auto format = original.info.props.is_depth ? original.backing->image.image_ci.format : info.format;
    auto view = Check(instance.GetDevice().createImageViewUnique({
        .image = e.image, .viewType = vk::ImageViewType::e2D, .format = format,
        .components = info.mapping, .subresourceRange = {aspect,0,1,0,1},
    }));
    const auto result = *view;
    e.views.emplace_back(info, std::move(view));
    return result;
}
SceneTargets::Target SceneTargets::Attachment(VideoCore::ImageId id,
                                               const VideoCore::ImageViewInfo& info) {
    auto& original = *lookup(id, 0);
    auto& e = Get(id, info.range.base.level);
    const bool depth = original.info.props.is_depth;
    const auto layout = depth ? vk::ImageLayout::eDepthStencilAttachmentOptimal
                              : vk::ImageLayout::eColorAttachmentOptimal;
    // Consecutive draws can stay in the same render pass.
    if (e.layout != layout) {
        Transition(e, original.aspect_mask, layout,
            depth ? vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests
                  : vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eColorAttachmentOutput),
            depth ? vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite
                  : vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
    }
    e.state.ProxyWrite();
    auto attachment_info = info;
    attachment_info.is_storage = true; // include stencil in attachment views
    return {e.image, View(e, original, attachment_info), e.layout, e.image.image_ci.usage};
}
vk::Image SceneTargets::EditProxy(const VideoCore::Image& image) {
    const auto it = image.scene_proxy ? entries.find(Key(image.image_uid, 0)) : entries.end();
    if (it == entries.end() || it->second->hdr || !it->second->state.dirty) {
        return {};
    }
    auto& e = *it->second;
    Transition(e, image.aspect_mask, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
               vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite);
    e.state.ProxyWrite();
    return e.image;
}
bool SceneTargets::ProxyCurrent(const VideoCore::Image& image, u32 level, u32 levels) const {
    if (copying || !image.scene_proxy || image.info.props.is_depth || levels != 1) {
        return false;
    }
    const auto it = entries.find(Key(image.image_uid, level));
    return it != entries.end() && it->second->state.valid;
}
vk::ImageLayout SceneTargets::PrepareSample(const VideoCore::Image& image, u32 level) {
    auto& e = *entries.find(Key(image.image_uid, level))->second;
    constexpr auto layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    if (e.layout != layout) {
        Transition(e, image.aspect_mask, layout,
                   vk::PipelineStageFlagBits2::eVertexShader |
                       vk::PipelineStageFlagBits2::eFragmentShader |
                       vk::PipelineStageFlagBits2::eComputeShader,
                   vk::AccessFlagBits2::eShaderSampledRead);
    }
    return layout;
}
std::optional<SceneTargets::Target> SceneTargets::SampleProxy(
    const VideoCore::Image& image, const VideoCore::ImageViewInfo& info, u64 ps_hash) {
    const u32 level = info.range.base.level;
    if (!ProxyCurrent(image, level, info.range.extent.levels)) {
        return std::nullopt;
    }
    auto& e = *entries.find(Key(image.image_uid, level))->second;
    if (e.hdr) {
        // The float target stores encoded values as normalized floats: a shader that samples through an
        // sRGB view expects the hardware decode, one with an integer view the raw bytes (the ice room's
        // scene copy, compute 2bde139b09d577bc, reads R8G8B8A8_UINT). Those read the 8-bit image (resolved
        // first), exactly what they read on the console.
        if (!HdrReadable(info.format)) {
            SpartanHdr::LogOnce(
                3, SrgbView(info.format) ? "HDR: a float scene target sampled through an sRGB view is read at 8 bits"
                                         : "HDR: a float scene target read through a non-normalized view is read at 8 bits",
                ps_hash);
            return std::nullopt;
        }
        const auto layout = PrepareSample(image, level);
        return Target{e.image, HdrView(e.image, e.views, info), layout, e.image.image_ci.usage};
    }
    const auto layout = PrepareSample(image, level);
    return Target{e.image, View(e, image, info), layout, e.image.image_ci.usage};
}
float SceneTargets::EncodeSrgb(float linear) {
    // As RenoDX's srgb::EncodeSafe: the sign kept, the curve continued above 1.0.
    const float a = std::abs(linear);
    const float encoded = a <= 0.0031308f ? a * 12.92f : 1.055f * std::pow(a, 1.f / 2.4f) - 0.055f;
    return std::copysign(encoded, linear);
}
bool SceneTargets::HdrEligible(const VideoCore::Image& image) const {
    const auto& i = image.info;
    if (!image.backing || i.props.is_depth || i.props.is_block || i.size.depth != 1 ||
        i.resources.layers != 1 || i.resources.levels != 1 || i.num_samples != 1 ||
        image.backing->num_samples != 1 ||
        ((i.size.width < 1280 || i.size.height < 720) &&
         std::pair(int(i.size.width), int(i.size.height)) != SpartanSettings::PictureSize())) {
        return false;
    }
    if (image.scene_proxy && !IsHdr(image) &&
        entries.contains(Key(image.image_uid, 0))) {
        return false; // it has a reduced proxy
    }
    switch (image.backing->image.image_ci.format) {
    case vk::Format::eR8G8B8A8Srgb:
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
    case vk::Format::eB8G8R8A8Unorm:
        return true;
    default:
        return false;
    }
}
SceneTargets::Entry* SceneTargets::FindHdr(const VideoCore::Image& image) const {
    if (!image.scene_proxy || !hdr_entries) {
        return nullptr;
    }
    const auto it = entries.find(Key(image.image_uid, 0));
    return it != entries.end() && it->second->hdr ? it->second.get() : nullptr;
}
bool SceneTargets::IsHdr(const VideoCore::Image& image) const {
    return FindHdr(image) != nullptr;
}
SceneTargets::Entry& SceneTargets::GetHdr(VideoCore::ImageId id) {
    auto& original = *lookup(id, 0);
    auto& entry = entries[Key(original.image_uid, 0)];
    original.scene_proxy = true;
    original.Unsteady();
    if (!entry) {
        entry = std::make_unique<Entry>();
        entry->source = id;
        entry->uid = original.image_uid;
        entry->level = 0;
        entry->hdr = true;
        entry->image = VideoCore::UniqueImage(instance.GetDevice(), instance.GetAllocator());
        vk::ImageCreateInfo ci{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .extent = {original.info.size.width, original.info.size.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            // Storage: the scene passes (hdr_scene.comp) work on it in place.
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc |
                     vk::ImageUsageFlagBits::eTransferDst,
            .initialLayout = vk::ImageLayout::eUndefined,
        };
        entry->image.Create(ci);
        entry->hdr_attachment = Check(instance.GetDevice().createImageViewUnique({
            .image = entry->image, .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        tracked.insert(original.image_uid);
        ++hdr_entries;
        std::printf("HDR: float proxy for %#llx (%ux%u, %s)\n",
                    static_cast<unsigned long long>(original.info.guest_address), original.info.size.width,
                    original.info.size.height, vk::to_string(original.backing->image.image_ci.format).c_str());
    }
    if (!entry->state.valid) {
        Copy(*entry, original, false);
    }
    return *entry;
}
vk::ImageView SceneTargets::HdrView(vk::Image image,
                                    std::vector<std::pair<VideoCore::ImageViewInfo, vk::UniqueImageView>>& views,
                                    const VideoCore::ImageViewInfo& info) {
    for (const auto& [key, view] : views) {
        if (key == info) return *view;
    }
    // Proxy channel k is byte k of the 8-bit image. A guest view in B, G, R order reads byte 2 as red;
    // its own swizzle then applies on top.
    const bool bgr = BgrView(info.format);
    const auto resolve = [bgr](vk::ComponentSwizzle swizzle, vk::ComponentSwizzle self) {
        if (swizzle == vk::ComponentSwizzle::eIdentity) swizzle = self;
        if (bgr && swizzle == vk::ComponentSwizzle::eR) return vk::ComponentSwizzle::eB;
        if (bgr && swizzle == vk::ComponentSwizzle::eB) return vk::ComponentSwizzle::eR;
        return swizzle;
    };
    const vk::ComponentMapping mapping{
        resolve(info.mapping.r, vk::ComponentSwizzle::eR), resolve(info.mapping.g, vk::ComponentSwizzle::eG),
        resolve(info.mapping.b, vk::ComponentSwizzle::eB), resolve(info.mapping.a, vk::ComponentSwizzle::eA)};
    auto view = Check(instance.GetDevice().createImageViewUnique({
        .image = image, .viewType = vk::ImageViewType::e2D, .format = vk::Format::eR16G16B16A16Sfloat,
        .components = mapping, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    const auto result = *view;
    views.emplace_back(info, std::move(view));
    return result;
}
SceneTargets::Target SceneTargets::HdrAttachment(VideoCore::ImageId id) {
    auto& e = GetHdr(id);
    if (e.layout != vk::ImageLayout::eColorAttachmentOptimal) {
        Transition(e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eColorAttachmentOptimal,
                   vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                   vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
    }
    e.state.ProxyWrite();
    return {e.image, *e.hdr_attachment, e.layout, e.image.image_ci.usage};
}
std::optional<SceneTargets::Target> SceneTargets::SampleHdr(const VideoCore::Image& image,
                                                            const VideoCore::ImageViewInfo& info) {
    auto* e = FindHdr(image);
    if (!e || copying || !e->state.valid) {
        // Why the presenter shows this frame from the 8-bit image (once per display buffer and reason):
        // the game's pause menu does (PROJECT_STATE section 6), and the reason says whether it shows a
        // buffer the float targets never tagged or one whose proxy an 8-bit write replaced.
        if (!copying && SpartanHdr::TargetsActive()) {
            static std::mutex mutex;
            static std::unordered_set<u64> seen;
            const u64 address = image.info.guest_address;
            std::scoped_lock lock{mutex};
            if (seen.insert(address ^ (e ? 1ull << 63 : 0ull)).second) {
                std::printf(e ? "HDR: display buffer %#llx: its float proxy is stale (an 8-bit pass wrote it); "
                                "the presenter shows the 8-bit image\n"
                              : "HDR: display buffer %#llx is not a float target; the presenter shows the "
                                "8-bit image\n",
                            static_cast<unsigned long long>(address));
            }
        }
        return std::nullopt;
    }
    const auto layout = PrepareSample(image, 0);
    return Target{e->image, HdrView(e->image, e->views, info), layout, e->image.image_ci.usage};
}
std::optional<SceneTargets::Target> SceneTargets::HdrSnapshot(VideoCore::ImageId id,
                                                              const VideoCore::ImageViewInfo& info,
                                                              u64 ps_hash) {
    if (copying || info.range.base.level != 0 || info.range.extent.levels != 1) {
        return std::nullopt;
    }
    // The draw renders into this image's proxy (BeginRenderingFull): make and fill it now, before the
    // textures are bound, so that no fill changes the 8-bit image's layout under a bound descriptor.
    auto* e = &GetHdr(id);
    if (!HdrReadable(info.format)) {
        SpartanHdr::LogOnce(
            3, "HDR: a float scene target sampled through an sRGB or integer view is read at 8 bits", ps_hash);
        return std::nullopt;
    }
    if (!e->snapshot) {
        e->snapshot = VideoCore::UniqueImage(instance.GetDevice(), instance.GetAllocator());
        auto ci = e->image.image_ci;
        e->snapshot.Create(ci);
        e->snapshot_layout = vk::ImageLayout::eUndefined;
    }
    // The draw reads what the proxy holds now (the passes before it), and writes the proxy.
    Transition(*e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eTransferSrcOptimal,
               vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
    const vk::Image src = e->image, dst = e->snapshot;
    const auto old_layout = e->snapshot_layout;
    const vk::Extent3D extent = e->image.image_ci.extent;
    scheduler.Record([src, dst, old_layout, extent](vk::CommandBuffer cmd) {
        const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        const vk::ImageMemoryBarrier2 to_dst{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = old_layout, .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = dst, .subresourceRange = range,
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_dst});
        const vk::ImageCopy region{
            .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .extent = extent,
        };
        cmd.copyImage(src, vk::ImageLayout::eTransferSrcOptimal, dst, vk::ImageLayout::eTransferDstOptimal,
                      region);
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader |
                            vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = dst, .subresourceRange = range,
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
    });
    e->snapshot_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    e->lut_scene_ready = false;
    if (ps_hash == SpartanHdr::GradeLutProgram) {
        HdrLutPrepare(*e, BgrOrder(*lookup(id, 0)));
    }
    return Target{e->snapshot, HdrView(e->snapshot, e->snapshot_views, info),
                  vk::ImageLayout::eShaderReadOnlyOptimal, e->snapshot.image_ci.usage};
}
u32 SceneTargets::BgrOrder(const VideoCore::Image& original) {
    const auto format = original.backing ? original.backing->image.image_ci.format : vk::Format::eUndefined;
    return format == vk::Format::eB8G8R8A8Srgb || format == vk::Format::eB8G8R8A8Unorm;
}
void SceneTargets::HdrSceneDispatch(vk::ImageView target, vk::ImageView scene, vk::Extent2D size, u32 mode,
                                    u32 bgr) {
    if (!lut_pipeline) {
        const auto device = instance.GetDevice();
        const std::array bindings{
            vk::DescriptorSetLayoutBinding{0, vk::DescriptorType::eStorageImage, 1,
                                           vk::ShaderStageFlagBits::eCompute},
            vk::DescriptorSetLayoutBinding{1, vk::DescriptorType::eStorageImage, 1,
                                           vk::ShaderStageFlagBits::eCompute},
        };
        lut_set_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = u32(bindings.size()), .pBindings = bindings.data(),
        }));
        const auto set_layout = *lut_set_layout;
        const vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, 10 * sizeof(u32)};
        lut_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1, .pSetLayouts = &set_layout,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
        }));
        const vk::UniqueShaderModule module(CompileSPV(HDR_SCENE_COMP, device), device);
        lut_pipeline = Check(device.createComputePipelineUnique(VK_NULL_HANDLE, {
            .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = *module, .pName = "main"},
            .layout = *lut_layout,
        }));
    }
    const auto pipeline = *lut_pipeline;
    const auto layout = *lut_layout;
    const HdrPassSettings settings = hdr_pass_settings;
    scheduler.EndRendering();
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const vk::DescriptorImageInfo target_info{{}, target, vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo scene_info{{}, scene, vk::ImageLayout::eGeneral};
        const std::array writes{
            vk::WriteDescriptorSet{.dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eStorageImage,
                                   .pImageInfo = &target_info},
            vk::WriteDescriptorSet{.dstBinding = 1, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eStorageImage,
                                   .pImageInfo = &scene_info},
        };
        const auto& h = settings;
        const std::array<u32, 10> push{mode,
                                       bgr,
                                       std::bit_cast<u32>(h.strength),
                                       std::bit_cast<u32>(h.exposure),
                                       std::bit_cast<u32>(h.highlights),
                                       std::bit_cast<u32>(h.shadows),
                                       std::bit_cast<u32>(h.contrast),
                                       std::bit_cast<u32>(h.saturation),
                                       std::bit_cast<u32>(h.scaling),
                                       std::bit_cast<u32>(h.gamma_correction)};
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, writes);
        cmd.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), push.data());
        cmd.dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
    });
}
void SceneTargets::HdrLutPrepare(Entry& e, u32 bgr) {
    const auto device = instance.GetDevice();
    if (!e.lut_scene) {
        e.lut_scene = VideoCore::UniqueImage(device, instance.GetAllocator());
        auto ci = e.image.image_ci;
        ci.usage = vk::ImageUsageFlagBits::eStorage;
        e.lut_scene.Create(ci);
        const vk::ImageViewCreateInfo view{
            .image = e.lut_scene, .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        e.lut_scene_view = Check(device.createImageViewUnique(view));
        auto snapshot_view = view;
        snapshot_view.image = e.snapshot;
        e.snapshot_storage = Check(device.createImageViewUnique(snapshot_view));
    }
    const vk::Image snapshot = e.snapshot, scene = e.lut_scene;
    scheduler.EndRendering();
    scheduler.Record([snapshot, scene](vk::CommandBuffer cmd) {
        const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        const std::array barriers{
            vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite,
                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal, .newLayout = vk::ImageLayout::eGeneral,
                .image = snapshot, .subresourceRange = range},
            // The scene copy's last reader was the previous frame's grade (or nothing): overwritten whole.
            vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .srcAccessMask = vk::AccessFlagBits2::eShaderStorageRead,
                .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                .oldLayout = vk::ImageLayout::eUndefined, .newLayout = vk::ImageLayout::eGeneral,
                .image = scene, .subresourceRange = range},
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = u32(barriers.size()), .pImageMemoryBarriers = barriers.data()});
    });
    const vk::Extent2D size{e.image.image_ci.extent.width, e.image.image_ci.extent.height};
    HdrSceneDispatch(*e.snapshot_storage, *e.lut_scene_view, size, 0, bgr);
    scheduler.Record([snapshot, scene](vk::CommandBuffer cmd) {
        const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        const std::array barriers{
            // The game's draw samples the clamped snapshot.
            vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
                .oldLayout = vk::ImageLayout::eGeneral, .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .image = snapshot, .subresourceRange = range},
            // The grade after the draw reads the unclipped scene.
            vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead,
                .oldLayout = vk::ImageLayout::eGeneral, .newLayout = vk::ImageLayout::eGeneral,
                .image = scene, .subresourceRange = range},
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = u32(barriers.size()), .pImageMemoryBarriers = barriers.data()});
    });
    e.lut_scene_ready = true;
}
bool SceneTargets::HdrLutGrade(VideoCore::ImageId id) {
    auto& original = *lookup(id, 0);
    auto* e = FindHdr(original);
    if (!e || !e->lut_scene_ready) {
        SpartanHdr::LogOnce(4, "HDR: the colour-grading LUT pass drew without its scene snapshot (not graded "
                               "above white)", SpartanHdr::GradeLutProgram);
        return false;
    }
    e->lut_scene_ready = false;
    // The game's draw wrote the LUT's colour into the proxy (colour attachment): graded in place.
    Transition(*e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eGeneral,
               vk::PipelineStageFlagBits2::eComputeShader,
               vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite);
    const vk::Extent2D size{e->image.image_ci.extent.width, e->image.image_ci.extent.height};
    HdrSceneDispatch(*e->hdr_attachment, *e->lut_scene_view, size, 1, BgrOrder(original));
    // Back to what the draws into it expect (BeginRendering may reuse its attachments as they were).
    Transition(*e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eColorAttachmentOptimal,
               vk::PipelineStageFlagBits2::eColorAttachmentOutput,
               vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
    return true;
}
bool SceneTargets::HdrIntermediate(VideoCore::ImageId id) {
    auto& original = *lookup(id, 0);
    auto* e = FindHdr(original);
    if (!e || !e->hdr_attachment) {
        return false;
    }
    const auto& h = hdr_pass_settings;
    if (h.scaling == 1.0f) {
        return false; // UI Brightness = Game Brightness: nothing to scale
    }
    Transition(*e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eGeneral,
               vk::PipelineStageFlagBits2::eComputeShader,
               vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite);
    const vk::Extent2D size{e->image.image_ci.extent.width, e->image.image_ci.extent.height};
    // Binding 1 is not read in this mode; the target stands in so the set is complete.
    HdrSceneDispatch(*e->hdr_attachment, *e->hdr_attachment, size, 2, BgrOrder(original));
    Transition(*e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eColorAttachmentOptimal,
               vk::PipelineStageFlagBits2::eColorAttachmentOutput,
               vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
    return true;
}
std::optional<SceneTargets::Target> SceneTargets::VideoFrame(VideoCore::ImageId id,
                                                             const VideoCore::ImageViewInfo& info,
                                                             vk::Extent2D out_size,
                                                             const VideoPassSettings& settings) {
    auto& original = *lookup(id, 0);
    if (copying || info.range.base.level != 0 || original.info.props.is_depth ||
        (settings.upscaling == 0 && !settings.auto_hdr)) {
        return std::nullopt;
    }
    const vk::Extent2D native{original.info.size.width, original.info.size.height};
    if (settings.upscaling == 0 || out_size.width < native.width || out_size.height < native.height ||
        out_size.width > 4 * native.width || out_size.height > 4 * native.height) {
        out_size = native; // only upscaling, and to a sane size
    }
    const auto device = instance.GetDevice();
    if (!video_pipeline) {
        const std::array bindings{
            vk::DescriptorSetLayoutBinding{0, vk::DescriptorType::eSampledImage, 1,
                                           vk::ShaderStageFlagBits::eCompute},
            vk::DescriptorSetLayoutBinding{1, vk::DescriptorType::eStorageImage, 1,
                                           vk::ShaderStageFlagBits::eCompute},
            vk::DescriptorSetLayoutBinding{2, vk::DescriptorType::eSampler, 1,
                                           vk::ShaderStageFlagBits::eCompute},
        };
        video_set_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = u32(bindings.size()), .pBindings = bindings.data(),
        }));
        const auto set_layout = *video_set_layout;
        const vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, 6 * sizeof(u32)};
        video_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1, .pSetLayouts = &set_layout,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
        }));
        const vk::UniqueShaderModule module(CompileSPV(HDR_VIDEO_COMP, device), device);
        video_pipeline = Check(device.createComputePipelineUnique(VK_NULL_HANDLE, {
            .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = *module, .pName = "main"},
            .layout = *video_layout,
        }));
        video_sampler = Check(device.createSamplerUnique({
            .magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eNearest,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge,
            .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge,
            .maxLod = 0.0f,
        }));
    }
    // Outputs replaced or dropped stay alive until the GPU is past the frames that sample them.
    const auto retire = [this](std::shared_ptr<VideoOutput> old) {
        if (old) scheduler.DeferOperation([old] {});
    };
    std::shared_ptr<VideoOutput>* slot = nullptr;
    for (auto& v : video_outputs) {
        if (v->source == id) slot = &v;
    }
    if (!slot) {
        if (video_outputs.size() >= 4) {
            retire(video_outputs.front());
            video_outputs.erase(video_outputs.begin());
        }
        slot = &video_outputs.emplace_back(std::make_shared<VideoOutput>());
        (*slot)->source = id;
    }
    if ((*slot)->image && (*slot)->size != out_size) {
        retire(*slot);
        *slot = std::make_shared<VideoOutput>();
        (*slot)->source = id;
    }
    VideoOutput* out = slot->get();
    if (!out->image) {
        out->image = VideoCore::UniqueImage(device, instance.GetAllocator());
        out->image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .extent = {out_size.width, out_size.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        out->storage = Check(device.createImageViewUnique({
            .image = out->image, .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        out->size = out_size;
        out->layout = vk::ImageLayout::eUndefined;
        std::printf("HDR: video frame %#llx %ux%u -> %ux%u (%s%s)\n",
                    static_cast<unsigned long long>(original.info.guest_address), native.width, native.height,
                    out_size.width, out_size.height,
                    settings.upscaling == 2 ? "FSR 1" : settings.upscaling == 1 ? "Lanczos" : "original",
                    settings.auto_hdr ? ", AutoHDR" : "");
    }
    // The frame's bytes as they are: an R8G8B8A8_UNORM view (images are made mutable).
    const vk::ImageViewUsageCreateInfo usage_ci{.usage = vk::ImageUsageFlagBits::eSampled};
    const auto raw = Check(device.createImageView({
        .pNext = &usage_ci, .image = original.GetImage(), .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    scheduler.DeferOperation([device, raw] { device.destroyImageView(raw); });
    scheduler.EndRendering();
    runtime.Transit(&original, vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderSampledRead);
    runtime.FlushBarriers();
    const vk::Image image = out->image;
    const vk::ImageView storage = *out->storage;
    const vk::ImageLayout old_layout = out->layout;
    const auto pipeline = *video_pipeline;
    const auto layout = *video_layout;
    const auto sampler = *video_sampler;
    const std::array<u32, 6> push{settings.upscaling,
                                  u32(settings.auto_hdr),
                                  BgrOrder(original),
                                  std::bit_cast<u32>(settings.peak_nits),
                                  std::bit_cast<u32>(settings.diffuse_nits),
                                  std::bit_cast<u32>(settings.gamma_correction)};
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        const vk::ImageMemoryBarrier2 to_write{
            .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
            .oldLayout = old_layout == vk::ImageLayout::eUndefined ? vk::ImageLayout::eUndefined
                                                                   : vk::ImageLayout::eShaderReadOnlyOptimal,
            .newLayout = vk::ImageLayout::eGeneral, .image = image, .subresourceRange = range};
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_write});
        const vk::DescriptorImageInfo frame_info{{}, raw, vk::ImageLayout::eShaderReadOnlyOptimal};
        const vk::DescriptorImageInfo out_info{{}, storage, vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo sampler_info{sampler, {}, {}};
        const std::array writes{
            vk::WriteDescriptorSet{.dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eSampledImage, .pImageInfo = &frame_info},
            vk::WriteDescriptorSet{.dstBinding = 1, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &out_info},
            vk::WriteDescriptorSet{.dstBinding = 2, .descriptorCount = 1,
                                   .descriptorType = vk::DescriptorType::eSampler, .pImageInfo = &sampler_info},
        };
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, writes);
        cmd.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), push.data());
        cmd.dispatch((out_size.width + 7) / 8, (out_size.height + 7) / 8, 1);
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eGeneral, .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = image, .subresourceRange = range};
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
    });
    out->layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    return Target{image, HdrView(image, out->views, info), vk::ImageLayout::eShaderReadOnlyOptimal,
                  out->image.image_ci.usage};
}
vk::Pipeline SceneTargets::HdrCopyPipeline(vk::Format format) {
    for (const auto& [f, pipeline] : hdr_copy_pipelines) {
        if (f == format) return *pipeline;
    }
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    const vk::PipelineMultisampleStateCreateInfo multisampling{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };
    const vk::PipelineColorBlendAttachmentState blend{
        .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                          vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
    };
    const vk::PipelineColorBlendStateCreateInfo color_blending{.attachmentCount = 1, .pAttachments = &blend};
    const std::array dynamic_states{vk::DynamicState::eViewportWithCount,
                                    vk::DynamicState::eScissorWithCount};
    const vk::PipelineDynamicStateCreateInfo dynamic_info{
        .dynamicStateCount = u32(dynamic_states.size()), .pDynamicStates = dynamic_states.data(),
    };
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eVertex,
                                          .module = *fs_tri_vert, .pName = "main"},
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eFragment,
                                          .module = *hdr_copy_frag, .pName = "main"},
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &format,
    };
    const vk::PipelineDepthStencilStateCreateInfo depth_state{};
    const vk::PipelineViewportStateCreateInfo viewport_info{};
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineRasterizationStateCreateInfo raster{.lineWidth = 1.f};
    auto pipeline = Check(instance.GetDevice().createGraphicsPipelineUnique(VK_NULL_HANDLE, {
        .pNext = &rendering, .stageCount = u32(stages.size()), .pStages = stages.data(),
        .pVertexInputState = &vertex_input, .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport_info, .pRasterizationState = &raster,
        .pMultisampleState = &multisampling, .pDepthStencilState = &depth_state,
        .pColorBlendState = &color_blending, .pDynamicState = &dynamic_info,
        .layout = *resample_layout,
    }));
    const auto result = *pipeline;
    hdr_copy_pipelines.emplace_back(format, std::move(pipeline));
    return result;
}
void SceneTargets::HdrCopy(Entry& e, VideoCore::Image& original, bool to_native) {
    copying = true;
    scheduler.EndRendering();
    const Runtime::TransferMark mark{runtime, to_native ? "float target resolve" : "float target fill",
                                     original};
    if (debug) {
        std::printf("Scene float %s: %ux%u\n", to_native ? "resolve" : "fill", original.info.size.width,
                    original.info.size.height);
    }
    // Counted for the log only where it clips something visible: a scene target. The motion blur's
    // targets go back to 8 bits every frame by design (the bloom and the motion vectors use them).
    if (to_native && SpartanHdr::TargetKindOf(original.info.guest_address) ==
                         SpartanHdr::TargetKind::Scene) {
        ++hdr_resolves;
    }
    const auto device = instance.GetDevice();
    // The 8-bit image's bytes as they are: an R8G8B8A8_UNORM view (images are made mutable).
    const vk::ImageViewUsageCreateInfo usage_ci{
        .usage = to_native ? vk::ImageUsageFlagBits::eColorAttachment : vk::ImageUsageFlagBits::eSampled};
    const auto raw = Check(device.createImageView({
        .pNext = &usage_ci, .image = original.GetImage(), .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    scheduler.DeferOperation([device, raw] { device.destroyImageView(raw); });
    vk::ImageView src, dst;
    vk::Format dst_format;
    if (to_native) {
        runtime.Transit(&original, vk::ImageLayout::eColorAttachmentOptimal,
                        vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                        vk::AccessFlagBits2::eColorAttachmentWrite);
        runtime.FlushBarriers();
        Transition(e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eShaderReadOnlyOptimal,
                   vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderSampledRead);
        src = *e.hdr_attachment;
        dst = raw;
        dst_format = vk::Format::eR8G8B8A8Unorm;
    } else {
        runtime.Transit(&original, vk::ImageLayout::eShaderReadOnlyOptimal,
                        vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderSampledRead);
        runtime.FlushBarriers();
        Transition(e, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eColorAttachmentOptimal,
                   vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                   vk::AccessFlagBits2::eColorAttachmentWrite);
        src = raw;
        dst = *e.hdr_attachment;
        dst_format = vk::Format::eR16G16B16A16Sfloat;
    }
    const auto pipeline = HdrCopyPipeline(dst_format);
    const auto layout = *resample_layout;
    const vk::Extent2D size{original.info.size.width, original.info.size.height};
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const vk::RenderingAttachmentInfo attachment{
            .imageView = dst,
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eDontCare,
            .storeOp = vk::AttachmentStoreOp::eStore,
        };
        cmd.beginRendering({
            .renderArea = {{0, 0}, size}, .layerCount = 1,
            .colorAttachmentCount = 1, .pColorAttachments = &attachment,
        });
        const vk::DescriptorImageInfo info{{}, src, vk::ImageLayout::eShaderReadOnlyOptimal};
        const vk::WriteDescriptorSet write{.dstBinding = 0, .descriptorCount = 1,
                                           .descriptorType = vk::DescriptorType::eSampledImage,
                                           .pImageInfo = &info};
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, layout, 0, write);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        cmd.setViewportWithCount(vk::Viewport{0.f, 0.f, float(size.width), float(size.height), 0.f, 1.f});
        cmd.setScissorWithCount(vk::Rect2D{{0, 0}, size});
        cmd.draw(3, 1, 0, 0);
        cmd.endRendering();
    });
    scheduler.GetDynamicState().Invalidate();
    if (to_native) e.state.Resolved(); else e.state.CopiedToProxy();
    copying = false;
}
SceneTargets::Target SceneTargets::Read(VideoCore::ImageId id,
                                       const VideoCore::ImageViewInfo& info,
                                       vk::PipelineStageFlags2 stages, vk::AccessFlags2 access) {
    auto& original = *lookup(id, 0);
    auto& e = Get(id);
    Transition(e, original.aspect_mask, vk::ImageLayout::eGeneral, stages, access);
    return {e.image, View(e, original, info), e.layout, e.image.image_ci.usage};
}
} // namespace Vulkan
