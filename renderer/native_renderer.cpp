// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <vulkan/vulkan_format_traits.hpp>

#include "spartanport_toggles.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/image.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/host_shaders/native_bloom_upsample_frag.h"
#include "video_core/host_shaders/native_prepass_a_float_vert.h"
#include "video_core/host_shaders/native_prepass_a_vert.h"
#include "video_core/host_shaders/native_depth_rigid_vert.h"
#include "video_core/host_shaders/native_depth_skinned_float_vert.h"
#include "video_core/host_shaders/native_depth_skinned_vert.h"
#include "video_core/host_shaders/native_rect_vert.h"
#include "video_core/host_shaders/native_velocity_bones_float_vert.h"
#include "video_core/host_shaders/native_velocity_bones_vert.h"
#include "video_core/host_shaders/native_velocity_full_float_vert.h"
#include "video_core/host_shaders/native_velocity_frag.h"
#include "video_core/host_shaders/native_depth_alpha_frag.h"
#include "video_core/host_shaders/native_depth_alpha_vert.h"
#include "video_core/host_shaders/native_depth_alpha_skinned_vert.h"
#include "video_core/host_shaders/native_depth_alpha_skinned_float_vert.h"
#include "video_core/host_shaders/native_prepass_alpha_vert.h"
#include "video_core/host_shaders/native_prepass_alpha_float_vert.h"
#include "video_core/host_shaders/native_prepass_alpha_frag.h"
#include "video_core/host_shaders/native_velocity_full_vert.h"
#include "video_core/host_shaders/native_velocity_normals_vert.h"
#include "video_core/host_shaders/native_velocity_vert.h"

namespace Native {

using Vulkan::Check;

Renderer::Renderer(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {
    const auto device = instance.GetDevice();
    rect_vert = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_RECT_VERT, device), device);
    upsample_frag =
        vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_BLOOM_UPSAMPLE_FRAG, device), device);
    const vk::DescriptorSetLayoutBinding binding{0, vk::DescriptorType::eCombinedImageSampler, 1,
                                                 vk::ShaderStageFlagBits::eFragment};
    set_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = 1,
        .pBindings = &binding,
    }));
    const auto set = *set_layout;
    const vk::PushConstantRange push{vk::ShaderStageFlagBits::eVertex, 0,
                                     sizeof(RectDraw::constants)};
    layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &set,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    }));

    prepass_vert = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_PREPASS_A_VERT, device), device);
    rigid_vert = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_RIGID_VERT, device), device);
    skinned_vert = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_SKINNED_VERT, device), device);
    skinned_float_vert =
        vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_SKINNED_FLOAT_VERT, device), device);
    prepass_float_vert =
        vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_PREPASS_A_FLOAT_VERT, device), device);
    velocity_vert[0] = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_VERT, device), device);
    velocity_vert[1] = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_NORMALS_VERT, device), device);
    velocity_vert[2] = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_BONES_VERT, device), device);
    velocity_vert[3] = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_FULL_VERT, device), device);
    velocity_vert[6] = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_BONES_FLOAT_VERT, device), device);
    velocity_vert[7] = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_FULL_FLOAT_VERT, device), device);
    velocity_frag = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_VELOCITY_FRAG, device), device);
    alpha_vert = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_ALPHA_VERT, device), device);
    alpha_skinned_vert =
        vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_ALPHA_SKINNED_VERT, device), device);
    alpha_skinned_float_vert =
        vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_ALPHA_SKINNED_FLOAT_VERT, device), device);
    alpha_frag = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_DEPTH_ALPHA_FRAG, device), device);
    prepass_alpha_vert = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_PREPASS_ALPHA_VERT, device), device);
    prepass_alpha_float_vert =
        vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_PREPASS_ALPHA_FLOAT_VERT, device), device);
    prepass_alpha_frag = vk::UniqueShaderModule(Vulkan::CompileSPV(NATIVE_PREPASS_ALPHA_FRAG, device), device);
    // Bones, constants, (velocity pass) the previous frame's bones and (alpha-tested shadow) the
    // alpha map.
    const std::array prepass_bindings{
        vk::DescriptorSetLayoutBinding{0, vk::DescriptorType::eStorageBuffer, 1,
                                       vk::ShaderStageFlagBits::eVertex},
        vk::DescriptorSetLayoutBinding{1, vk::DescriptorType::eStorageBuffer, 1,
                                       vk::ShaderStageFlagBits::eVertex},
        vk::DescriptorSetLayoutBinding{2, vk::DescriptorType::eStorageBuffer, 1,
                                       vk::ShaderStageFlagBits::eVertex},
        vk::DescriptorSetLayoutBinding{3, vk::DescriptorType::eCombinedImageSampler, 1,
                                       vk::ShaderStageFlagBits::eFragment},
    };
    prepass_set_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(prepass_bindings.size()),
        .pBindings = prepass_bindings.data(),
    }));
    const auto prepass_set = *prepass_set_layout;
    // The alpha-tested pre-pass's reference, in the fragment stage.
    const vk::PushConstantRange prepass_push{vk::ShaderStageFlagBits::eFragment, 0,
                                             sizeof(MeshDraw::alpha_ref)};
    prepass_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &prepass_set,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &prepass_push,
    }));
}

Renderer::~Renderer() = default;

vk::Pipeline Renderer::PrepassPipeline(const MeshDraw& draw) {
    const auto depth_format = draw.depth_format;
    const u32 flags = u32(draw.bone_indices_float) | u32(draw.rigid) << 4 | u32(draw.skinned) << 5 | u32(draw.clip_negative) << 1 |
                      u32(draw.depth_clamp) << 2 | u32(draw.depth_clip) << 3 | u32(draw.velocity) << 6 |
                      u32(draw.has_normals) << 7 | u32(draw.has_bones) << 8 | u32(draw.alpha) << 9 |
                      u32(draw.prepass_alpha) << 10 | draw.samples << 11;
    for (const auto& cached : prepass_pipelines) {
        if (cached.depth_format == depth_format && cached.flags == flags &&
            cached.color_count == draw.color_count && cached.color_formats == draw.color_formats) {
            return *cached.pipeline;
        }
    }
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eVertex,
            .module = draw.velocity  ? *velocity_vert[u32(draw.has_normals) | u32(draw.has_bones) << 1 |
                                                      u32(draw.has_bones && draw.bone_indices_float) << 2]
                      : draw.prepass_alpha ? (draw.bone_indices_float ? *prepass_alpha_float_vert
                                                                      : *prepass_alpha_vert)
                      : draw.alpha   ? (!draw.skinned            ? *alpha_vert
                                        : draw.bone_indices_float ? *alpha_skinned_float_vert
                                                                  : *alpha_skinned_vert)
                      : draw.skinned ? (draw.bone_indices_float ? *skinned_float_vert : *skinned_vert)
                      : draw.rigid   ? *rigid_vert
                      : draw.bone_indices_float ? *prepass_float_vert : *prepass_vert,
            .pName = "main",
        },
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eFragment,
            .module = draw.prepass_alpha ? *prepass_alpha_frag : draw.alpha ? *alpha_frag : *velocity_frag,
            .pName = "main",
        },
    };
    const vk::PipelineVertexInputStateCreateInfo vertex_input{}; // dynamic (VK_EXT_vertex_input_dynamic_state)
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    // Depth conventions as the emulation's pipeline for this pass sets them.
    const vk::PipelineViewportDepthClipControlCreateInfoEXT clip_control{
        .negativeOneToOne = draw.clip_negative,
    };
    const vk::PipelineViewportStateCreateInfo viewport_state{
        .pNext = instance.IsDepthClipControlSupported() ? &clip_control : nullptr,
    };
    const vk::PipelineRasterizationDepthClipStateCreateInfoEXT depth_clip{
        .depthClipEnable = draw.depth_clip,
    };
    const vk::PipelineRasterizationStateCreateInfo raster{
        .pNext = instance.IsDepthClipEnableSupported() ? &depth_clip : nullptr,
        .depthClampEnable = draw.depth_clamp && (!draw.depth_clip || instance.IsDepthClipEnableSupported()),
        .lineWidth = 1.f,
    };
    const vk::PipelineMultisampleStateCreateInfo multisample{
        .rasterizationSamples = vk::SampleCountFlagBits(draw.samples),
    };
    const vk::PipelineDepthStencilStateCreateInfo depth{};
    // The velocity pass writes color target 0 without blending (its emulated pipeline's state);
    // the other passes' color slots are empty.
    std::array<vk::PipelineColorBlendAttachmentState, 8> blend_attachments{};
    if (draw.velocity) {
        blend_attachments[0].colorWriteMask =
            vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
            vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
    }
    const vk::PipelineColorBlendStateCreateInfo blend{
        .attachmentCount = draw.color_count,
        .pAttachments = blend_attachments.data(),
    };
    // The same dynamic state as the emulation's pipelines: the rasterizer's tracker sets it.
    std::vector<vk::DynamicState> dynamic_states{
        vk::DynamicState::eViewportWithCount,  vk::DynamicState::eScissorWithCount,
        vk::DynamicState::eBlendConstants,     vk::DynamicState::eDepthTestEnable,
        vk::DynamicState::eDepthWriteEnable,   vk::DynamicState::eDepthCompareOp,
        vk::DynamicState::eDepthBiasEnable,    vk::DynamicState::eDepthBias,
        vk::DynamicState::eStencilTestEnable,  vk::DynamicState::eStencilReference,
        vk::DynamicState::eStencilCompareMask, vk::DynamicState::eStencilWriteMask,
        vk::DynamicState::eStencilOp,          vk::DynamicState::eCullMode,
        vk::DynamicState::eFrontFace,          vk::DynamicState::eRasterizerDiscardEnable,
        vk::DynamicState::eLineWidth,          vk::DynamicState::ePrimitiveRestartEnable,
        vk::DynamicState::eVertexInputEXT,
    };
    if (instance.IsDepthBoundsSupported()) {
        dynamic_states.push_back(vk::DynamicState::eDepthBoundsTestEnable);
        dynamic_states.push_back(vk::DynamicState::eDepthBounds);
    }
    // A state left static here would invalidate the value the tracker believes is set.
    if (instance.IsDynamicColorWriteMaskSupported()) {
        dynamic_states.push_back(vk::DynamicState::eColorWriteMaskEXT);
    }
    const vk::PipelineDynamicStateCreateInfo dynamic{
        .dynamicStateCount = u32(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = draw.color_count,
        .pColorAttachmentFormats = draw.color_formats.data(),
        .depthAttachmentFormat = depth_format,
        .stencilAttachmentFormat = vk::componentCount(depth_format) > 1 ? depth_format
                                                                          : vk::Format::eUndefined,
    };
    auto pipeline = Check(instance.GetDevice().createGraphicsPipelineUnique(VK_NULL_HANDLE, {
        .pNext = &rendering,
        .stageCount = draw.velocity || draw.alpha || draw.prepass_alpha ? 2u : 1u,
        .pStages = stages.data(),
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport_state,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = *prepass_layout,
    }));
    const auto result = *pipeline;
    prepass_pipelines.push_back(
        {depth_format, flags, draw.color_count, draw.color_formats, std::move(pipeline)});
    return result;
}

void Renderer::DrawPrepassA(const MeshDraw& draw, bool continues) {
    const auto pipeline = PrepassPipeline(draw);
    const auto pipeline_layout = *prepass_layout;
    const u32 inputs = draw.inputs;
    // What the previous native draw in this pass already set (compared field by field).
    LastMesh& last = last_mesh;
    const auto same = [inputs](const auto& a, const auto& b) {
        return std::equal(a.begin(), a.begin() + inputs, b.begin());
    };
    const bool same_pipeline = continues && last.pipeline == pipeline;
    const bool same_input = same_pipeline && last.inputs == inputs &&
                            same(last.layout, draw.layout);
    const bool same_buffers = same_input && same(last.vertex_buffers, draw.vertex_buffers) &&
                              same(last.vertex_offsets, draw.vertex_offsets);
    const bool same_descriptors = same_pipeline && last.bones == draw.bones &&
                                  last.constants == draw.constants &&
                                  last.prev_bones == draw.prev_bones &&
                                  last.alpha_map == draw.alpha_map;
    const bool same_alpha_ref = same_pipeline && last.alpha_ref == draw.alpha_ref;
    last.pipeline = pipeline;
    last.inputs = inputs;
    std::copy_n(draw.layout.begin(), inputs, last.layout.begin());
    std::copy_n(draw.vertex_buffers.begin(), inputs, last.vertex_buffers.begin());
    std::copy_n(draw.vertex_offsets.begin(), inputs, last.vertex_offsets.begin());
    last.bones = draw.bones;
    last.constants = draw.constants;
    last.prev_bones = draw.prev_bones;
    last.alpha_map = draw.alpha_map;
    last.alpha_ref = draw.alpha_ref;
    // The command keeps only the inputs in use: a whole MeshDraw is ~1.5 KB per draw. `Layout`:
    // their formats and strides too, which most draws leave as the one before set them.
    const auto record_draw = [&]<u32 N, bool Layout>() {
        struct Inputs {
            std::array<u64, Layout ? N : 0> layout;
            std::array<vk::Buffer, N> buffers;
            std::array<vk::DeviceSize, N> offsets;
        } in{};
        if constexpr (Layout) {
            std::copy_n(draw.layout.begin(), inputs, in.layout.begin());
        }
        std::copy_n(draw.vertex_buffers.begin(), inputs, in.buffers.begin());
        std::copy_n(draw.vertex_offsets.begin(), inputs, in.offsets.begin());
        scheduler.Record([pipeline, pipeline_layout, inputs, in, same_pipeline, same_buffers,
                          same_descriptors, bones = draw.bones, constants = draw.constants,
                          prev_bones = draw.prev_bones, alpha_map = draw.alpha_map,
                          has_alpha_map = draw.alpha || draw.prepass_alpha,
                          write_count = draw.velocity || draw.alpha || draw.prepass_alpha ? 3u : 2u,
                          push_alpha_ref = draw.prepass_alpha && !same_alpha_ref,
                          alpha_ref = draw.alpha_ref, index_buffer = draw.index_buffer,
                          index_offset = draw.index_offset, index_type = draw.index_type,
                          index_count = draw.index_count,
                          vertex_offset = draw.vertex_offset](vk::CommandBuffer cmd) {
            if (!same_pipeline) {
                cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
            }
            if constexpr (Layout) {
                SetVertexInput(cmd, {in.layout.data(), inputs});
            }
            if (!same_buffers) {
                cmd.bindVertexBuffers(0, inputs, in.buffers.data(), in.offsets.data());
            }
            const std::array writes{
                vk::WriteDescriptorSet{.dstBinding = 0, .descriptorCount = 1,
                                       .descriptorType = vk::DescriptorType::eStorageBuffer,
                                       .pBufferInfo = &bones},
                vk::WriteDescriptorSet{.dstBinding = 1, .descriptorCount = 1,
                                       .descriptorType = vk::DescriptorType::eStorageBuffer,
                                       .pBufferInfo = &constants},
                // The third write is the velocity pass's previous bones or the alpha map.
                has_alpha_map
                    ? vk::WriteDescriptorSet{.dstBinding = 3, .descriptorCount = 1,
                                             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                             .pImageInfo = &alpha_map}
                    : vk::WriteDescriptorSet{.dstBinding = 2, .descriptorCount = 1,
                                             .descriptorType = vk::DescriptorType::eStorageBuffer,
                                             .pBufferInfo = &prev_bones},
            };
            if (!same_descriptors) {
                cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, pipeline_layout, 0,
                                         vk::ArrayProxy<const vk::WriteDescriptorSet>(write_count,
                                                                                      writes.data()));
            }
            if (push_alpha_ref) {
                cmd.pushConstants(pipeline_layout, vk::ShaderStageFlagBits::eFragment, 0,
                                  sizeof(alpha_ref), &alpha_ref);
            }
            cmd.bindIndexBuffer(index_buffer, index_offset, index_type);
            cmd.drawIndexed(index_count, 1, 0, vertex_offset, 0);
        });
    };
    if (inputs > 5) { // the depth kinds have at most five inputs
        record_draw.template operator()<16, true>();
    } else if (same_input) {
        record_draw.template operator()<5, false>();
    } else {
        record_draw.template operator()<5, true>();
    }
}

bool Renderer::VerifyEnabled() {
    // "1": always; "toggle": while toggle bit 26 is set, so a scenario reaches its place at full
    // speed first (the check slows the game down, and the game's logic follows the frame rate).
    // The toggle word has no free bit: 26 is also the sign of the jitter the temporal upscaler
    // hands its resolve, so "toggle" is for runs with the upscaler off.
    static const int mode = [] {
        const char* value = std::getenv("SPARTAN_NATIVE_VERIFY");
        return !value ? 0 : value[0] == '1' ? 1 : std::strcmp(value, "toggle") == 0 ? 2 : 0;
    }();
    return mode == 1 || (mode == 2 && SpartanToggle::Disabled(1u << 26));
}

namespace {
// Color, or depth with the stencil the format has.
vk::ImageAspectFlags Aspects(vk::Format format, bool depth) {
    if (!depth) {
        return vk::ImageAspectFlagBits::eColor;
    }
    return vk::ImageAspectFlagBits::eDepth |
           (vk::componentCount(format) > 1 ? vk::ImageAspectFlagBits::eStencil : vk::ImageAspectFlags{});
}
vk::ImageMemoryBarrier2 Barrier(vk::Image image, vk::ImageAspectFlags aspects, vk::ImageLayout from,
                                vk::ImageLayout to, vk::PipelineStageFlags2 src_stage,
                                vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst_stage,
                                vk::AccessFlags2 dst_access) {
    return {.srcStageMask = src_stage,
            .srcAccessMask = src_access,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = from,
            .newLayout = to,
            .image = image,
            .subresourceRange = {aspects, 0, 1, 0, 1}};
}
} // namespace

vk::ImageView Renderer::VerifyScratch(vk::Image target, u32 mip, u32 layer, vk::Format format,
                                      vk::Extent2D extent, bool depth) {
    const vk::ImageAspectFlags aspects = Aspects(format, depth);
    auto scratch = std::ranges::find_if(scratches, [&](const Scratch& made) {
        return made.format == format && made.extent == extent;
    });
    if (scratch == scratches.end()) {
        const auto device = instance.GetDevice();
        Scratch made{std::make_unique<VideoCore::UniqueImage>(device, instance.GetAllocator()), {},
                     format, extent};
        made.image->Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = (depth ? vk::ImageUsageFlagBits::eDepthStencilAttachment
                            : vk::ImageUsageFlagBits::eColorAttachment) |
                     vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        });
        made.view = Check(device.createImageViewUnique({
            .image = *made.image,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {aspects, 0, 1, 0, 1},
        }));
        scratches.push_back(std::move(made));
        scratch = scratches.end() - 1;
    }
    last_scratch[depth] = u32(scratch - scratches.begin());
    const vk::Image image = *scratch->image;
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const auto to_dst = Barrier(image, aspects, vk::ImageLayout::eUndefined,
                                    vk::ImageLayout::eTransferDstOptimal,
                                    vk::PipelineStageFlagBits2::eAllCommands, {},
                                    vk::PipelineStageFlagBits2::eTransfer,
                                    vk::AccessFlagBits2::eTransferWrite);
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_dst});
        const vk::ImageCopy copy{.srcSubresource = {aspects, mip, layer, 1},
                                 .dstSubresource = {aspects, 0, 0, 1},
                                 .extent = {extent.width, extent.height, 1}};
        cmd.copyImage(target, vk::ImageLayout::eTransferSrcOptimal, image,
                      vk::ImageLayout::eTransferDstOptimal, copy);
        const auto to_attachment =
            depth ? Barrier(image, aspects, vk::ImageLayout::eTransferDstOptimal,
                            vk::ImageLayout::eDepthStencilAttachmentOptimal,
                            vk::PipelineStageFlagBits2::eTransfer,
                            vk::AccessFlagBits2::eTransferWrite,
                            vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                vk::PipelineStageFlagBits2::eLateFragmentTests,
                            vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                                vk::AccessFlagBits2::eDepthStencilAttachmentWrite)
                  : Barrier(image, aspects, vk::ImageLayout::eTransferDstOptimal,
                            vk::ImageLayout::eColorAttachmentOptimal,
                            vk::PipelineStageFlagBits2::eTransfer,
                            vk::AccessFlagBits2::eTransferWrite,
                            vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                            vk::AccessFlagBits2::eColorAttachmentRead |
                                vk::AccessFlagBits2::eColorAttachmentWrite);
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_attachment});
    });
    return *scratch->view;
}

void Renderer::VerifyCompare(vk::Image target, u32 mip, u32 layer, u32 kind, bool depth,
                             std::array<u64, 2> shaders) {
    const Scratch& scratch = scratches[last_scratch[depth]];
    const auto extent = scratch.extent;
    const u64 bytes = u64(extent.width) * extent.height * 4;
    Pending entry{std::make_unique<VideoCore::Buffer>(instance, 0, bytes,
                                                      VideoCore::MemoryType::HostCached,
                                                      depth ? "native depth verify emulated"
                                                            : "native verify emulated"),
                  std::make_unique<VideoCore::Buffer>(instance, 0, bytes,
                                                      VideoCore::MemoryType::HostCached,
                                                      depth ? "native depth verify native"
                                                            : "native verify native"),
                  0, extent, kind, depth, scratch.format, shaders};
    const vk::Buffer emulated = entry.emulated->Handle();
    const vk::Buffer native = entry.native->Handle();
    const vk::Image image = *scratch.image;
    const vk::ImageAspectFlags aspects = Aspects(scratch.format, depth);
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const auto to_src =
            depth ? Barrier(image, aspects, vk::ImageLayout::eDepthStencilAttachmentOptimal,
                            vk::ImageLayout::eTransferSrcOptimal,
                            vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                vk::PipelineStageFlagBits2::eLateFragmentTests,
                            vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
                            vk::PipelineStageFlagBits2::eTransfer,
                            vk::AccessFlagBits2::eTransferRead)
                  : Barrier(image, aspects, vk::ImageLayout::eColorAttachmentOptimal,
                            vk::ImageLayout::eTransferSrcOptimal,
                            vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                            vk::AccessFlagBits2::eColorAttachmentWrite,
                            vk::PipelineStageFlagBits2::eTransfer,
                            vk::AccessFlagBits2::eTransferRead);
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_src});
        // Of a depth image, the depth only.
        const auto aspect = depth ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
        vk::BufferImageCopy copy{.imageSubresource = {aspect, mip, layer, 1},
                                 .imageExtent = {extent.width, extent.height, 1}};
        cmd.copyImageToBuffer(target, vk::ImageLayout::eTransferSrcOptimal, emulated, copy);
        copy.imageSubresource = {aspect, 0, 0, 1};
        cmd.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, native, copy);
        const vk::MemoryBarrier2 to_host{.srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                         .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                         .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                         .dstAccessMask = vk::AccessFlagBits2::eHostRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
    });
    entry.tick = scheduler.CurrentTick();
    pending.push_back(std::move(entry));
}

void Renderer::VerifyPoll() {
    while (!pending.empty() && scheduler.IsFree(pending.front().tick)) {
        auto& p = pending.front();
        p.emulated->Invalidate(0, p.emulated->size_bytes);
        p.native->Invalidate(0, p.native->size_bytes);
        if (p.kind) {
            // A mesh kind: the two copies differ only where this one draw wrote; any differing bit counts.
            const auto* a = reinterpret_cast<const float*>(p.emulated->mapped_data.data());
            const auto* b = reinterpret_cast<const float*>(p.native->mapped_data.data());
            const u64 pixels = u64(p.extent.width) * p.extent.height;
            u64 differing = 0;
            u64 first = 0;
            float largest = 0.f;
            u32 largest_byte = 0;
            for (u64 i = 0; i < pixels; ++i) {
                if (std::memcmp(&a[i], &b[i], 4) != 0) {
                    if (!differing++) {
                        first = i;
                    }
                    if (p.depth) { // color texels are not floats
                        largest = std::max(largest, std::abs(a[i] - b[i]));
                        continue;
                    }
                    const u8* x = p.emulated->mapped_data.data() + i * 4;
                    const u8* y = p.native->mapped_data.data() + i * 4;
                    for (u32 c = 0; c < 4; ++c) {
                        largest_byte = std::max<u32>(largest_byte, u32(std::abs(int(x[c]) - int(y[c]))));
                    }
                }
            }
            static constexpr const char* names[] = {"", "pre-pass A depth", "shadow depth",
                                                    "shadow with bones depth", "velocity color",
                                                    "alpha shadow depth", "alpha shadow with bones depth",
                                                    "alpha pre-pass depth", "material color"};
            if (depth_compared < 12 || depth_compared % 100 == 0 || differing) {
                char largest_text[224] = "";
                if (p.depth) {
                    std::snprintf(largest_text, sizeof(largest_text), ", largest %g", largest);
                } else if (differing) {
                    // The first texel as its bytes in memory order, to read whatever the format is.
                    const u8* x = p.emulated->mapped_data.data() + first * 4;
                    const u8* y = p.native->mapped_data.data() + first * 4;
                    std::snprintf(largest_text, sizeof(largest_text),
                                  ", largest byte difference %u, first at %llu,%llu: %02x%02x%02x%02x "
                                  "emulated, %02x%02x%02x%02x native, %s, shaders %llx %llx",
                                  largest_byte, (unsigned long long)(first % p.extent.width),
                                  (unsigned long long)(first / p.extent.width), x[0], x[1], x[2], x[3], y[0],
                                  y[1], y[2], y[3], vk::to_string(p.format).c_str(),
                                  (unsigned long long)p.shaders[0], (unsigned long long)p.shaders[1]);
                }
                std::printf("Native verify: %s %ux%u, %llu pixels differ%s (check "
                            "%llu)\n",
                            names[std::min<u32>(p.kind, std::size(names) - 1)], p.extent.width, p.extent.height,
                            (unsigned long long)differing, largest_text,
                            (unsigned long long)depth_compared);
            }
            ++depth_compared;
            pending.pop_front();
            continue;
        }
        const auto* a = p.emulated->mapped_data.data();
        const auto* b = p.native->mapped_data.data();
        const u64 pixels = u64(p.extent.width) * p.extent.height;
        u32 max_diff = 0;
        u64 over1 = 0, over8 = 0;
        for (u64 i = 0; i < pixels; ++i) {
            u32 pixel = 0;
            for (u32 c = 0; c < 4; ++c) {
                const int d = int(a[i * 4 + c]) - int(b[i * 4 + c]);
                pixel = std::max<u32>(pixel, u32(d < 0 ? -d : d));
            }
            max_diff = std::max(max_diff, pixel);
            over1 += pixel > 1;
            over8 += pixel > 8;
        }
        if (compared < 6 || compared % 300 == 0) {
            std::printf("Native verify: bloom upsample %ux%u, largest difference %u, %.3f%% of "
                        "pixels over 1, %.3f%% over 8 (check %llu)\n",
                        p.extent.width, p.extent.height, max_diff, 100.0 * double(over1) / pixels,
                        100.0 * double(over8) / pixels, (unsigned long long)compared);
        }
        ++compared;
        pending.pop_front();
    }
}

vk::Pipeline Renderer::Pipeline(const RectDraw& draw) {
    for (const auto& cached : pipelines) {
        if (cached.format == draw.target_format && cached.blend == draw.blend_state &&
            cached.swizzle == draw.swizzle) {
            return *cached.pipeline;
        }
    }
    const std::array entries{
        vk::SpecializationMapEntry{0, 0, 4}, vk::SpecializationMapEntry{1, 4, 4},
        vk::SpecializationMapEntry{2, 8, 4}, vk::SpecializationMapEntry{3, 12, 4},
    };
    const vk::SpecializationInfo specialization{
        .mapEntryCount = u32(entries.size()), .pMapEntries = entries.data(),
        .dataSize = sizeof(draw.swizzle), .pData = draw.swizzle.data(),
    };
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eVertex,
                                          .module = *rect_vert, .pName = "main"},
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eFragment,
                                          .module = *upsample_frag, .pName = "main",
                                          .pSpecializationInfo = &specialization},
    };
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    const vk::PipelineViewportStateCreateInfo viewport_state{};
    const vk::PipelineRasterizationStateCreateInfo raster{
        .cullMode = vk::CullModeFlagBits::eNone,
        .lineWidth = 1.f,
    };
    const vk::PipelineMultisampleStateCreateInfo multisample{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };
    const vk::PipelineDepthStencilStateCreateInfo depth{};
    const vk::PipelineColorBlendStateCreateInfo blend{
        .attachmentCount = 1,
        .pAttachments = &draw.blend_state,
    };
    const std::array dynamic_states{vk::DynamicState::eViewportWithCount,
                                    vk::DynamicState::eScissorWithCount,
                                    vk::DynamicState::eBlendConstants};
    const vk::PipelineDynamicStateCreateInfo dynamic{
        .dynamicStateCount = u32(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &draw.target_format,
    };
    auto pipeline = Check(instance.GetDevice().createGraphicsPipelineUnique(VK_NULL_HANDLE, {
        .pNext = &rendering,
        .stageCount = u32(stages.size()),
        .pStages = stages.data(),
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport_state,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = *layout,
    }));
    const auto result = *pipeline;
    pipelines.push_back({draw.target_format, draw.blend_state, draw.swizzle, std::move(pipeline)});
    return result;
}

void Renderer::DrawBloomUpsample(const RectDraw& draw) {
    const auto pipeline = Pipeline(draw);
    const auto pipeline_layout = *layout;
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const vk::RenderingAttachmentInfo attachment{
            .imageView = draw.target,
            .imageLayout = draw.target_layout,
            .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
        };
        cmd.beginRendering({
            .renderArea = {{0, 0}, draw.extent},
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &attachment,
        });
        const vk::DescriptorImageInfo image{draw.sampler, draw.source, draw.source_layout};
        const vk::WriteDescriptorSet write{
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .pImageInfo = &image,
        };
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, pipeline_layout, 0, write);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        cmd.pushConstants(pipeline_layout, vk::ShaderStageFlagBits::eVertex, 0,
                          sizeof(draw.constants), draw.constants.data());
        cmd.setViewportWithCount(draw.viewport);
        cmd.setScissorWithCount(vk::Rect2D{{0, 0}, draw.extent});
        cmd.setBlendConstants(draw.blend_constants.data());
        cmd.draw(3, 1, 0, 0);
        cmd.endRendering();
    });
    // The emulated pipelines' dynamic state must be emitted again after this pipeline.
    scheduler.GetDynamicState().Invalidate();
}

} // namespace Native
