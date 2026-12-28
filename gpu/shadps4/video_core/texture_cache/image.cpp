// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "spartanport_toggles.h"
#include <array>
#include <atomic>
#include <cstdio>
#include <ranges>
#include <string>
#include <fmt/format.h>
#include "common/assert.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

using namespace Vulkan;

Common::IncrementalIdProvider<u64> Image::global_image_uid{};

// spartanport: " N: VMA used/budget MiB, driver used MiB (size S)" for every heap, for the log.
static std::string VmaHeapText(VmaAllocator allocator) {
    const VkPhysicalDeviceMemoryProperties* props{};
    vmaGetMemoryProperties(allocator, &props);
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator, budgets.data());
    std::string text;
    for (u32 i = 0; i < props->memoryHeapCount; ++i) {
        text += fmt::format(" {}: {}/{} MiB, driver {} MiB (size {})", i,
                            budgets[i].statistics.allocationBytes >> 20, budgets[i].budget >> 20,
                            budgets[i].usage >> 20, props->memoryHeaps[i].size >> 20);
    }
    return text;
}

// spartanport: VMA takes the first memory type with the lowest cost and never looks at heap sizes
// (vk_mem_alloc.h, FindMemoryTypeIndex: "if(currCost < minCost)"). On an AMD APU the device-local
// heaps are the BIOS carve-out (here two of 256 MiB) and the shared heap with the rest of the RAM
// (7.5 GiB) is *not* device-local, so every image was crammed into the carve-out: 937 MiB alive in
// a 243 MiB heap, with the driver paging it into system memory until it refused an allocation and
// the game aborted (image.cpp:120, issue #181). When device-local memory is a small carve-out next
// to a much larger shared heap, images belong in the shared heap: on an integrated GPU that is the
// same physical memory the iGPU uses for everything else, and it is measured in GiB, not in MiB.
// Returns 0 to leave the choice to VMA (dedicated GPUs, one heap, or a carve-out that is big).
static u32 SharedHeapMemoryTypes(VmaAllocator allocator) {
    static const u32 types = [allocator] {
        // Integrated GPUs only: a dedicated GPU can have the same layout (a small VRAM heap next
        // to a large host heap), and there the host heap is slower memory across the bus.
        const VkPhysicalDeviceProperties* device_props{};
        vmaGetPhysicalDeviceProperties(allocator, &device_props);
        if (device_props->deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            return 0u;
        }
        const VkPhysicalDeviceMemoryProperties* props{};
        vmaGetMemoryProperties(allocator, &props);
        u32 shared = VK_MAX_MEMORY_HEAPS;
        VkDeviceSize shared_size = 0;
        VkDeviceSize local_size = 0;
        std::string text;
        for (u32 i = 0; i < props->memoryHeapCount; ++i) {
            const bool device_local =
                (props->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
            text += fmt::format(" {}: {} MiB{}", i, props->memoryHeaps[i].size >> 20,
                                device_local ? " device-local" : "");
            if (device_local) {
                local_size += props->memoryHeaps[i].size;
                continue;
            }
            if (props->memoryHeaps[i].size > shared_size) {
                shared_size = props->memoryHeaps[i].size;
                shared = i;
            }
        }
        // Only intervene when device-local memory is a small carve-out and the shared heap is
        // several times larger (single-heap systems and big carve-outs keep VMA's own choice).
        if (shared == VK_MAX_MEMORY_HEAPS || local_size == 0 || shared_size < (2ull << 30) ||
            shared_size < 4 * local_size) {
            return 0u;
        }
        u32 types = 0;
        for (u32 i = 0; i < props->memoryTypeCount; ++i) {
            if (props->memoryTypes[i].heapIndex == shared) {
                types |= 1u << i;
            }
        }
        if (types == 0) {
            return 0u;
        }
        std::printf("GPU: memory heaps:%s; images use the %llu MiB shared heap, device-local is a "
                    "%llu MiB carve-out VMA was filling first\n",
                    text.c_str(), (unsigned long long)(shared_size >> 20),
                    (unsigned long long)(local_size >> 20));
        std::fflush(stdout);
        return types;
    }();
    return types;
}

// spartanport: every device-local memory type, for the last-resort retry of an image (the
// carve-out is small but it is still memory the driver can honour when the shared heap is
// exhausted).
static u32 DeviceLocalMemoryTypes(VmaAllocator allocator) {
    static const u32 types = [allocator] {
        const VkPhysicalDeviceMemoryProperties* props{};
        vmaGetMemoryProperties(allocator, &props);
        u32 types = 0;
        for (u32 i = 0; i < props->memoryTypeCount; ++i) {
            const u32 heap = props->memoryTypes[i].heapIndex;
            if ((props->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                types |= 1u << i;
            }
        }
        return types;
    }();
    return types;
}

static vk::ImageUsageFlags ImageUsageFlags(const Vulkan::Instance& instance,
                                           const ImageInfo& info) {
    vk::ImageUsageFlags usage = vk::ImageUsageFlagBits::eTransferSrc |
                                vk::ImageUsageFlagBits::eTransferDst |
                                vk::ImageUsageFlagBits::eSampled;
    if (!info.props.is_block) {
        if (info.props.is_depth) {
            usage |= vk::ImageUsageFlagBits::eDepthStencilAttachment;
        } else {
            usage |= vk::ImageUsageFlagBits::eColorAttachment;
            if (instance.IsAttachmentFeedbackLoopLayoutSupported()) {
                usage |= vk::ImageUsageFlagBits::eAttachmentFeedbackLoopEXT;
            }
            // Always create images with storage flag to avoid needing re-creation in case of e.g
            // compute clears This sacrifices a bit of performance but is less work. ExtendedUsage
            // flag is also used.
            usage |= vk::ImageUsageFlagBits::eStorage;
        }
    } else {
        // Similarly to above, we specify storage usage. This is typically not supported by
        // compressed formats, but may be used for uncompressed views. In order to satisfy this,
        // we will also specify the extended usage bit.
        usage |= vk::ImageUsageFlagBits::eStorage;
    }

    return usage;
}

static vk::ImageType ConvertImageType(AmdGpu::ImageType type) noexcept {
    switch (type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
        return vk::ImageType::e1D;
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DArray:
        return vk::ImageType::e2D;
    case AmdGpu::ImageType::Color3D:
        return vk::ImageType::e3D;
    default:
        UNREACHABLE();
    }
}

static vk::FormatFeatureFlags2 FormatFeatureFlags(const vk::ImageUsageFlags usage_flags) {
    vk::FormatFeatureFlags2 feature_flags{};
    if (usage_flags & vk::ImageUsageFlagBits::eTransferSrc) {
        feature_flags |= vk::FormatFeatureFlagBits2::eTransferSrc;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eTransferDst) {
        feature_flags |= vk::FormatFeatureFlagBits2::eTransferDst;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eSampled) {
        feature_flags |= vk::FormatFeatureFlagBits2::eSampledImage;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eColorAttachment) {
        feature_flags |= vk::FormatFeatureFlagBits2::eColorAttachment;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eDepthStencilAttachment) {
        feature_flags |= vk::FormatFeatureFlagBits2::eDepthStencilAttachment;
    }
    // Note: StorageImage is intentionally ignored for now since it is always set, and can mess up
    // compatibility checks.
    return feature_flags;
}

UniqueImage::~UniqueImage() {
    if (image) {
        vmaDestroyImage(allocator, image, allocation);
    }
}

void UniqueImage::Destroy() {
    if (image) {
        vmaDestroyImage(allocator, image, allocation);
        image = vk::Image{};
        allocation = {};
    }
}

VkResult CreateImageWithFallback(VmaAllocator allocator, const vk::ImageCreateInfo& image_ci,
                                 VkImage* out_image, VmaAllocation* out_allocation,
                                 VmaAllocationInfo* out_alloc_info) {
    VmaAllocationCreateInfo alloc_ci = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    const VkImageCreateInfo image_ci_unsafe = static_cast<VkImageCreateInfo>(image_ci);
    VkResult result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, out_image,
                                     out_allocation, out_alloc_info);
    // spartanport: a budget refusal may still fit; retry without the budget limit first.
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        static std::atomic_flag noted_budget = ATOMIC_FLAG_INIT;
        if (!noted_budget.test_and_set(std::memory_order_relaxed)) {
            std::printf("GPU memory: image allocation failed within budget; retrying without "
                        "the budget limit.\n");
            std::fflush(stdout);
        }
        alloc_ci.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, out_image, out_allocation,
                                out_alloc_info);
    }
    // spartanport: if device-local memory is still exhausted (e.g. small iGPU VRAM carve-out),
    // fall back to host-preferred (shared system) memory instead of crashing.
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        static std::atomic_flag noted_host = ATOMIC_FLAG_INIT;
        if (!noted_host.test_and_set(std::memory_order_relaxed)) {
            std::printf("GPU memory: image allocation failed in device-local memory; falling back "
                        "to shared system memory.\n");
            std::fflush(stdout);
        }
        alloc_ci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, out_image, out_allocation,
                                out_alloc_info);
    }
    return result;
}

void UniqueImage::Create(const vk::ImageCreateInfo& image_ci) {
    this->image_ci = image_ci;
    ASSERT(!image);
    VmaAllocationCreateInfo alloc_ci = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .memoryTypeBits = SharedHeapMemoryTypes(allocator),
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    const VkImageCreateInfo image_ci_unsafe = static_cast<VkImageCreateInfo>(image_ci);
    VkImage unsafe_image{};
    VmaAllocationInfo alloc_info{};
    VkResult result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, &unsafe_image,
                                     &allocation, &alloc_info);
    if (result != VK_SUCCESS && alloc_ci.memoryTypeBits != 0) {
        // spartanport: this image does not support the shared heap (format or usage
        // restrictions), or that heap is at its budget while the others are not. Fall back to
        // VMA's own choice before treating the failure as memory pressure.
        const VkResult shared_result = result;
        VmaAllocationCreateInfo relaxed_ci = alloc_ci;
        relaxed_ci.memoryTypeBits = 0;
        result = vmaCreateImage(allocator, &image_ci_unsafe, &relaxed_ci, &unsafe_image,
                                &allocation, &alloc_info);
        // The retries below keep VMA's choice only when the shared heap cannot hold this image at
        // all; a budget refusal retries in the shared heap, so the carve-out is not overcommitted.
        if (shared_result != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
            alloc_ci.memoryTypeBits = 0;
        }
    }
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        // spartanport: WITHIN_BUDGET made VMA refuse once every allowed heap was at its budget. On
        // integrated GPUs (Vega 8: a 256 MiB carve-out, the rest shared with a busy system)
        // the budget shrinks with system memory use and ended the game mid-session. Log the
        // heaps and ask the driver itself, which can page beyond the budget.
        static std::atomic<u64> failures{0};
        const u64 failure = ++failures;
        if (failure <= 5 || failure % 100 == 0) {
            std::printf("GPU: image %ux%ux%u, %u mips, %u layers, format %s over the memory "
                        "budget (failure %llu); allocating beyond it; VMA heaps:%s\n",
                        image_ci.extent.width, image_ci.extent.height, image_ci.extent.depth,
                        image_ci.mipLevels, image_ci.arrayLayers,
                        vk::to_string(image_ci.format).c_str(), (unsigned long long)failure,
                        VmaHeapText(allocator).c_str());
            std::fflush(stdout);
        }
        VmaAllocationCreateInfo retry_ci = alloc_ci;
        retry_ci.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        result = vmaCreateImage(allocator, &image_ci_unsafe, &retry_ci, &unsafe_image,
                                &allocation, &alloc_info);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
            // spartanport: the driver also refuses past some point (Vega 8: the 256 MiB carve-out
            // at 1858 MiB) while the system-memory heap still had GBs free. Place the image
            // outside the device-local heaps: slower to sample, but the game keeps running.
            const VkPhysicalDeviceMemoryProperties* props{};
            vmaGetMemoryProperties(allocator, &props);
            u32 host_types = 0;
            for (u32 i = 0; i < props->memoryTypeCount; ++i) {
                const u32 heap = props->memoryTypes[i].heapIndex;
                if (!(props->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) {
                    host_types |= 1u << i;
                }
            }
            if (host_types != 0) {
                static std::atomic<u64> host_fallbacks{0};
                const u64 fallback = ++host_fallbacks;
                if (fallback <= 5 || fallback % 100 == 0) {
                    std::printf("GPU: image %ux%ux%u %s refused by the driver; placing it in "
                                "system memory (fallback %llu)\n",
                                image_ci.extent.width, image_ci.extent.height,
                                image_ci.extent.depth, vk::to_string(image_ci.format).c_str(),
                                (unsigned long long)fallback);
                    std::fflush(stdout);
                }
                retry_ci.memoryTypeBits = host_types;
                result = vmaCreateImage(allocator, &image_ci_unsafe, &retry_ci, &unsafe_image,
                                        &allocation, &alloc_info);
            }
        }
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
            // spartanport: the images already live in the shared (host) heap, so the retry
            // above asked for the same memory types again. The last memory the driver can still
            // honour is the small carve-out the policy avoids for images: slower than the shared
            // heap is not a thing on an integrated GPU, and a texture is better than an abort.
            const u32 local_types = DeviceLocalMemoryTypes(allocator);
            if (local_types != 0 && local_types != retry_ci.memoryTypeBits) {
                retry_ci.memoryTypeBits = local_types;
                result = vmaCreateImage(allocator, &image_ci_unsafe, &retry_ci, &unsafe_image,
                                        &allocation, &alloc_info);
            }
        }
    }
    ASSERT_MSG(result == VK_SUCCESS,
               "Failed allocating image {}x{}x{} {} with error {}; VMA heaps:{}",
               image_ci.extent.width, image_ci.extent.height, image_ci.extent.depth,
               vk::to_string(image_ci.format), vk::to_string(vk::Result{result}),
               VmaHeapText(allocator));
    image = vk::Image{unsafe_image};
    size_bytes = alloc_info.size;
}

Image::Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime_,
             Common::SlotVector<ImageView>& slot_image_views_, const ImageInfo& info_)
    : guest_begin{info_.guest_address}, guest_end{info_.guest_address + info_.guest_size},
      info{info_}, runtime{&runtime_}, slot_image_views{&slot_image_views_} {
    SpartanStats::Timer timer{SpartanStats::t_image_create};
    if (info.pixel_format == vk::Format::eUndefined) {
        return;
    }

    image_uid = global_image_uid.Next();
    mip_hashes.resize(info.resources.levels);
    vk::ImageCreateFlags flags{vk::ImageCreateFlagBits::eMutableFormat |
                               vk::ImageCreateFlagBits::eExtendedUsage};
    if (info.props.is_volume) {
        flags |= vk::ImageCreateFlagBits::e2DArrayCompatible;
        if (instance.Is2dViewOf3dSupported()) {
            flags |= vk::ImageCreateFlagBits::e2DViewCompatibleEXT;
        }
    }
    if (info.props.is_block && instance.IsBlockTexelViewSupported()) {
        flags |= vk::ImageCreateFlagBits::eBlockTexelViewCompatible;
    }

    usage_flags = ImageUsageFlags(instance, info);
    format_features = FormatFeatureFlags(usage_flags);
    if (info.props.is_depth) {
        aspect_mask = vk::ImageAspectFlagBits::eDepth;
        if (info.props.has_stencil) {
            aspect_mask |= vk::ImageAspectFlagBits::eStencil;
        }
    }

    constexpr auto tiling = vk::ImageTiling::eOptimal;
    const auto supported_format = instance.GetSupportedFormat(info.pixel_format, format_features);
    vk::PhysicalDeviceImageFormatInfo2 format_info{
        .format = supported_format,
        .type = ConvertImageType(info.type),
        .tiling = tiling,
        .usage = usage_flags,
        .flags = flags,
    };
    auto image_format_properties =
        instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
    // spartanport: storage usage is speculative (see ImageUsageFlags). Drivers that refuse it for a
    // format (AMD's Windows driver for BC6H) get the image without it: creating the unsupported
    // combination anyway loses the device a few frames later.
    if (image_format_properties.result == vk::Result::eErrorFormatNotSupported &&
        (usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        format_info.usage = usage_flags & ~vk::ImageUsageFlagBits::eStorage;
        image_format_properties = instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
        if (image_format_properties.result == vk::Result::eSuccess) {
            usage_flags = format_info.usage;
            format_features = FormatFeatureFlags(usage_flags);
        } else {
            format_info.usage = usage_flags;
        }
    }
    if (image_format_properties.result == vk::Result::eErrorFormatNotSupported) {
        LOG_ERROR(Render_Vulkan, "image format {} type {} is not supported (flags {}, usage {})",
                  vk::to_string(supported_format), vk::to_string(format_info.type),
                  vk::to_string(format_info.flags), vk::to_string(format_info.usage));
    }
    supported_samples = image_format_properties.result == vk::Result::eSuccess
                            ? image_format_properties.value.imageFormatProperties.sampleCounts
                            : vk::SampleCountFlagBits::e1;

    const vk::ImageCreateInfo image_ci = {
        .flags = flags,
        .imageType = ConvertImageType(info.type),
        .format = supported_format,
        .extent{
            .width = info.size.width,
            .height = info.size.height,
            .depth = info.size.depth,
        },
        .mipLevels = static_cast<u32>(info.resources.levels),
        .arrayLayers = static_cast<u32>(info.resources.layers),
        .samples = LiverpoolToVK::NumSamples(info.num_samples, supported_samples),
        .tiling = tiling,
        .usage = usage_flags,
        .initialLayout = vk::ImageLayout::eUndefined,
    };

    backing = &backing_images.emplace_back();
    backing->num_samples = info.num_samples;
    backing->image = UniqueImage{instance.GetDevice(), instance.GetAllocator()};
    backing->image.Create(image_ci);

    Vulkan::SetObjectName(instance.GetDevice(), GetImage(),
                          "Image {}x{}x{} {} {} {:#x}:{:#x} L:{} M:{} S:{}", info.size.width,
                          info.size.height, info.size.depth, AmdGpu::NameOf(info.tile_mode),
                          vk::to_string(info.pixel_format), info.guest_address, info.guest_size,
                          info.resources.layers, info.resources.levels, info.num_samples);
}

Image::~Image() = default;

ImageView& Image::FindView(const ImageViewInfo& view_info, bool ensure_guest_samples) {
    if (ensure_guest_samples && backing->num_samples > 1 != info.num_samples > 1) {
        runtime->SetBackingSamples(this, info.num_samples);
    }
    const auto& view_infos = backing->image_view_infos;
    if (backing->last_view < view_infos.size() && view_infos[backing->last_view] == view_info) {
        return (*slot_image_views)[backing->image_view_ids[backing->last_view]];
    }
    const auto it = std::ranges::find(view_infos, view_info);
    if (it != view_infos.end()) {
        backing->last_view = static_cast<u32>(std::distance(view_infos.begin(), it));
        const auto view_id = backing->image_view_ids[backing->last_view];
        return (*slot_image_views)[view_id];
    }
    const auto view_id = slot_image_views->insert(runtime->GetInstance(), view_info, *this);
    backing->image_view_infos.emplace_back(view_info);
    backing->image_view_ids.emplace_back(view_id);
    return (*slot_image_views)[view_id];
}

void Image::GetBarriers(Barriers& barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                        vk::PipelineStageFlags2 dst_stage,
                        std::optional<SubresourceRange> subres_range) {
    auto& last_state = backing->state;
    auto& subresource_states = backing->subresource_states;
    const size_t num_barriers = barriers.size();

    const bool needs_partial_transition =
        subres_range &&
        (subres_range->base != SubresourceBase{} || subres_range->extent != info.resources);
    const bool partially_transited = !subresource_states.empty();

    if (needs_partial_transition || partially_transited) {
        if (!partially_transited) {
            subresource_states.resize(info.resources.levels * info.resources.layers);
            std::fill(subresource_states.begin(), subresource_states.end(), last_state);
        }

        // In case of partial transition, we need to change the specified subresources only.
        // Otherwise all subresources need to be set to the same state so we can use a full
        // resource transition for the next time.
        const auto mips =
            needs_partial_transition
                ? std::ranges::views::iota(subres_range->base.level,
                                           subres_range->base.level + subres_range->extent.levels)
                : std::views::iota(0u, info.resources.levels);
        const auto layers =
            needs_partial_transition
                ? std::ranges::views::iota(subres_range->base.layer,
                                           subres_range->base.layer + subres_range->extent.layers)
                : std::views::iota(0u, info.resources.layers);

        for (u32 mip : mips) {
            for (u32 layer : layers) {
                // NOTE: these loops may produce a lot of small barriers.
                // If this becomes a problem, we can optimize it by merging adjacent barriers.
                const auto subres_idx = mip * info.resources.layers + layer;
                ASSERT(subres_idx < subresource_states.size());
                auto& state = subresource_states[subres_idx];

                constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                             vk::AccessFlagBits2::eShaderWrite |
                                             vk::AccessFlagBits2::eMemoryWrite;
                const bool is_write = static_cast<bool>(state.access_mask & write_flags);
                if (state.layout != dst_layout || state.access_mask != dst_mask || is_write) {
                    barriers.emplace_back(vk::ImageMemoryBarrier2{
                        .srcStageMask = state.pl_stage,
                        .srcAccessMask = state.access_mask,
                        .dstStageMask = dst_stage,
                        .dstAccessMask = dst_mask,
                        .oldLayout = state.layout,
                        .newLayout = dst_layout,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = GetImage(),
                        .subresourceRange{
                            .aspectMask = aspect_mask,
                            .baseMipLevel = mip,
                            .levelCount = 1,
                            .baseArrayLayer = layer,
                            .layerCount = 1,
                        },
                    });
                    state.layout = dst_layout;
                    state.access_mask = dst_mask;
                    state.pl_stage = dst_stage;
                }
            }
        }

        if (!needs_partial_transition) {
            subresource_states.clear();
        }
    } else { // Full resource transition
        constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                     vk::AccessFlagBits2::eShaderWrite |
                                     vk::AccessFlagBits2::eMemoryWrite;
        const bool is_write = static_cast<bool>(last_state.access_mask & write_flags);
        if (last_state.layout == dst_layout && last_state.access_mask == dst_mask && !is_write) {
            return;
        }

        barriers.emplace_back(vk::ImageMemoryBarrier2{
            .srcStageMask = last_state.pl_stage,
            .srcAccessMask = last_state.access_mask,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_mask,
            .oldLayout = last_state.layout,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = GetImage(),
            .subresourceRange{
                .aspectMask = aspect_mask,
                .baseMipLevel = 0,
                .levelCount = VK_REMAINING_MIP_LEVELS,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        });
    }

    last_state.layout = dst_layout;
    last_state.access_mask = dst_mask;
    last_state.pl_stage = dst_stage;
    if (barriers.size() != num_barriers) {
        Unsteady();
    }
}

void Image::GetBlockBarriers(BlockShadow& shadow, Barriers& out_barriers,
                             vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                             vk::PipelineStageFlags2 dst_stage,
                             std::optional<SubresourceRange> subres_range) {
    const u32 layers = info.resources.layers;
    const u32 count = info.resources.levels * layers;
    if (shadow.states.size() != count) {
        shadow.states.assign(count, {});
        shadow.needs.assign(count, {});
        shadow.touched.assign(count, 0);
    }
    const u32 base_level = subres_range ? subres_range->base.level : 0;
    const u32 levels = subres_range ? subres_range->extent.levels : info.resources.levels;
    const u32 base_layer = subres_range ? subres_range->base.layer : 0;
    const u32 num_layers = subres_range ? subres_range->extent.layers : layers;
    constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                 vk::AccessFlagBits2::eShaderWrite |
                                 vk::AccessFlagBits2::eMemoryWrite;
    const State dst{dst_stage, dst_mask, dst_layout};
    for (u32 mip = base_level; mip < base_level + levels; ++mip) {
        for (u32 layer = base_layer; layer < base_layer + num_layers; ++layer) {
            const u32 index = mip * layers + layer;
            ASSERT(index < count);
            auto& state = shadow.states[index];
            if (!shadow.touched[index]) {
                shadow.touched[index] = 1;
                shadow.needs[index] = dst;
                state = dst;
                continue;
            }
            const bool is_write = static_cast<bool>(state.access_mask & write_flags);
            if (state.layout != dst_layout || state.access_mask != dst_mask || is_write) {
                out_barriers.emplace_back(vk::ImageMemoryBarrier2{
                    .srcStageMask = state.pl_stage,
                    .srcAccessMask = state.access_mask,
                    .dstStageMask = dst_stage,
                    .dstAccessMask = dst_mask,
                    .oldLayout = state.layout,
                    .newLayout = dst_layout,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = GetImage(),
                    .subresourceRange{
                        .aspectMask = aspect_mask,
                        .baseMipLevel = mip,
                        .levelCount = 1,
                        .baseArrayLayer = layer,
                        .layerCount = 1,
                    },
                });
            }
            state = dst;
        }
    }
}

void Image::StitchBlock(const BlockShadow& shadow, Barriers& out_barriers) {
    auto& real = *backing;
    ASSERT(shadow.backing == &real);
    const u32 layers = info.resources.layers;
    const u32 count = static_cast<u32>(shadow.states.size());
    if (real.subresource_states.empty()) {
        real.subresource_states.assign(count, real.state);
    }
    constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                 vk::AccessFlagBits2::eShaderWrite |
                                 vk::AccessFlagBits2::eMemoryWrite;
    bool uniform = true;
    for (u32 index = 0; index < count; ++index) {
        auto& state = real.subresource_states[index];
        if (shadow.touched[index]) {
            const auto& need = shadow.needs[index];
            const bool is_write = static_cast<bool>(state.access_mask & write_flags);
            if (state.layout != need.layout || state.access_mask != need.access_mask || is_write) {
                out_barriers.emplace_back(vk::ImageMemoryBarrier2{
                    .srcStageMask = state.pl_stage,
                    .srcAccessMask = state.access_mask,
                    .dstStageMask = need.pl_stage,
                    .dstAccessMask = need.access_mask,
                    .oldLayout = state.layout,
                    .newLayout = need.layout,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = GetImage(),
                    .subresourceRange{
                        .aspectMask = aspect_mask,
                        .baseMipLevel = index / layers,
                        .levelCount = 1,
                        .baseArrayLayer = index % layers,
                        .layerCount = 1,
                    },
                });
            }
            state = shadow.states[index];
        }
        const auto& first = real.subresource_states[0];
        uniform &= state.layout == first.layout && state.access_mask == first.access_mask &&
                   state.pl_stage == first.pl_stage;
    }
    // One state for the whole image again, as a full transition leaves it serially.
    real.state = real.subresource_states.back();
    if (uniform) {
        real.state = real.subresource_states[0];
        real.subresource_states.clear();
    }
    Unsteady();
}

vk::ImageLayout Image::BlockLayout(const BlockShadow& shadow) const {
    if (!shadow.touched.empty() && shadow.touched[0]) {
        return shadow.states[0].layout;
    }
    return backing->state.layout;
}

} // namespace VideoCore
