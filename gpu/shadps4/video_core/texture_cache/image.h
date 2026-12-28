// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/incremental_id.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"

#include <atomic>
#include <deque>
#include <optional>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

namespace Vulkan {
class Instance;
class Runtime;
} // namespace Vulkan

VK_DEFINE_HANDLE(VmaAllocation)
VK_DEFINE_HANDLE(VmaAllocator)
struct VmaAllocationInfo;

namespace VideoCore {

/// Creates an image via VMA, retrying without the soft budget limit and then in host-preferred
/// (shared system) memory if device-local memory is exhausted.
VkResult CreateImageWithFallback(VmaAllocator allocator, const vk::ImageCreateInfo& image_ci,
                                 VkImage* out_image, VmaAllocation* out_allocation,
                                 VmaAllocationInfo* out_alloc_info = nullptr);

enum ImageFlagBits : u32 {
    Empty = 0,
    MaybeCpuDirty = 1 << 0, ///< The page this image is in was touched before the image address
    CpuDirty = 1 << 1,      ///< Contents have been modified from the CPU
    GpuDirty = 1 << 2, ///< Contents have been modified from the GPU (valid data in buffer cache)
    Dirty = MaybeCpuDirty | CpuDirty | GpuDirty,
    GpuModified = 1 << 3, ///< Contents have been modified from the GPU
    Registered = 1 << 6,  ///< True when the image is registered
    Picked = 1 << 7,      ///< Temporary flag to mark the image as picked
    Aliased = 1 << 8,     ///< spartanport: another image has the same guest address (alias_states)
};
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)

struct UniqueImage {
    explicit UniqueImage() = default;
    explicit UniqueImage(vk::Device device, VmaAllocator allocator)
        : device{device}, allocator{allocator} {}
    ~UniqueImage();

    UniqueImage(const UniqueImage&) = delete;
    UniqueImage& operator=(const UniqueImage&) = delete;

    UniqueImage(UniqueImage&& other)
        : allocator{std::exchange(other.allocator, VK_NULL_HANDLE)},
          allocation{std::exchange(other.allocation, VK_NULL_HANDLE)},
          image{std::exchange(other.image, VK_NULL_HANDLE)}, image_ci{std::move(other.image_ci)} {}
    UniqueImage& operator=(UniqueImage&& other) {
        if (this == &other) return *this;
        Destroy();
        device = other.device;
        image = std::exchange(other.image, VK_NULL_HANDLE);
        allocator = std::exchange(other.allocator, VK_NULL_HANDLE);
        allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
        image_ci = std::move(other.image_ci);
        return *this;
    }

    void Create(const vk::ImageCreateInfo& image_ci);

    void Destroy();

    operator vk::Image() const {
        return image;
    }

    operator bool() const {
        return image;
    }

public:
    vk::Device device{};
    VmaAllocator allocator{};
    VmaAllocation allocation{};
    vk::Image image{};
    vk::ImageCreateInfo image_ci{};
    vk::DeviceSize size_bytes{};
};

struct Image {
    explicit Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime,
                   Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info);
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = default;
    Image& operator=(Image&&) = default;

    bool Overlaps(VAddr overlap_cpu_addr, size_t overlap_size) const noexcept {
        const VAddr overlap_end = overlap_cpu_addr + overlap_size;
        const auto image_addr = info.guest_address;
        const auto image_end = info.guest_address + info.guest_size;
        return image_addr < overlap_end && overlap_cpu_addr < image_end;
    }

    vk::Image GetImage() const {
        return backing->image.image;
    }

    vk::DeviceSize GetHostImageSize() const {
        return backing->image.size_bytes;
    }

    bool IsTracked() {
        return track_addr != 0 && track_addr_end != 0;
    }

    bool SafeToDownload() const {
        return True(flags & ImageFlagBits::GpuModified) && False(flags & (ImageFlagBits::Dirty));
    }

    void AssociateDepth(ImageId depth_image_id, u64 depth_image_uid) {
        depth_id = depth_image_id;
        depth_uid = depth_image_uid;
        Unsteady();
    }

    void DisassociateDepth() {
        depth_id = {};
        depth_uid = {};
    }

    /// spartanport: a texture set that will skip this image's checks holds it (Rasterizer::
    /// BindMaterial). Called before the checks that settle the set: a change that comes after them
    /// then finds the mark.
    void HoldSteady() noexcept {
        std::atomic_ref<bool> mark{steady};
        if (!mark.load()) {
            mark.exchange(true); // a full barrier: the checks after it are not read before it
        }
    }
    /// After any change a texture binding looks at (dirty, tracking, layout, backing, depth link,
    /// proxy): the sets settled before it check their images again.
    void Unsteady() noexcept {
        if (std::atomic_ref<bool>{steady}.exchange(false)) {
            steady_generation.fetch_add(1, std::memory_order_acq_rel);
        }
    }
    static inline std::atomic<u64> steady_generation{0};

    ImageView& FindView(const ImageViewInfo& view_info, bool ensure_guest_samples = true);

    using Barriers = boost::container::small_vector<vk::ImageMemoryBarrier2, 32>;
    void GetBarriers(Barriers& out_barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                     vk::PipelineStageFlags2 dst_stage,
                     std::optional<SubresourceRange> subres_range = {});

public:
    struct BackingImage;
    // spartanport: fields every binding of the image reads, together ahead of the large ImageInfo
    // (they were spread over several cache lines: one miss each per texture per draw).
    ImageFlagBits flags = ImageFlagBits::Dirty;
    struct {
        u32 is_bound : 1;
        u32 is_target : 1;
        u32 needs_rebind : 1;
        u32 force_general : 1;
    } binding{};
    struct {
        u32 texture : 1;
        u32 storage : 1;
        u32 render_target : 1;
        u32 depth_target : 1;
        u32 vo_surface : 1;
    } usage{};
    bool scene_proxy = false; ///< spartanport: SceneTargets holds a reduced-size proxy of it
    bool steady = false; ///< spartanport: HoldSteady, until the next Unsteady
    /// spartanport: draws that hold `binding` now (resolvers in parallel each add theirs); the
    /// flags are cleared when the last one is done (Rasterizer::ResetBindings).
    u16 binding_users = 0;
    VAddr track_addr = 0;
    VAddr track_addr_end = 0;
    VAddr guest_begin = 0; ///< info.guest_address
    VAddr guest_end = 0;   ///< info.guest_address + info.guest_size
    BackingImage* backing{};
    /// spartanport: gc tick of the last LRU touch; skips the LRU list (a cache miss) when current.
    mutable u64 lru_touched_tick = ~0ULL;
    u64 tick_accessed_last{};
    ImageId depth_id{};
    u64 depth_uid{};
    u64 image_uid{};
    /// spartanport: order of the last GPU write, to sync images sharing memory (texture_cache.h).
    u64 alias_generation{};

    ImageInfo info;
    Vulkan::Runtime* runtime;
    Common::SlotVector<ImageView>* slot_image_views;
    vk::ImageAspectFlags aspect_mask = vk::ImageAspectFlagBits::eColor;
    vk::SampleCountFlags supported_samples = vk::SampleCountFlagBits::e1;

    vk::ImageUsageFlags usage_flags;
    vk::FormatFeatureFlags2 format_features;
    struct State {
        vk::PipelineStageFlags2 pl_stage = vk::PipelineStageFlagBits2::eAllCommands;
        vk::AccessFlags2 access_mask = vk::AccessFlagBits2::eNone;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    };
    struct BackingImage {
        UniqueImage image;
        State state;
        std::vector<State> subresource_states;
        boost::container::small_vector<ImageViewInfo, 4> image_view_infos;
        boost::container::small_vector<ImageViewId, 4> image_view_ids;
        u32 last_view = 0; ///< spartanport: index of the view FindView returned last
        u32 num_samples;
    };
    std::deque<BackingImage> backing_images;

    /// spartanport: one block of draws' view of the current backing's state (parallel recording,
    /// docs/plans/2026-11-parallel-recording-spec.md). Per subresource (level-major).
    struct BlockShadow {
        const BackingImage* backing = nullptr;
        std::vector<State> states; ///< valid where touched
        std::vector<State> needs;  ///< what the block's first access of each subresource needs
        std::vector<u8> touched;
    };
    /// GetBarriers on `shadow`: a subresource the block has not touched yet emits nothing and
    /// records what the block needs from it; the stitch emits that barrier.
    void GetBlockBarriers(BlockShadow& shadow, Barriers& out_barriers, vk::ImageLayout dst_layout,
                          vk::AccessFlags2 dst_mask, vk::PipelineStageFlags2 dst_stage,
                          std::optional<SubresourceRange> subres_range);
    /// The stitch (serial, block order): barriers from the real state to the block's needs, then
    /// the block's end state becomes the real one.
    void StitchBlock(const BlockShadow& shadow, Barriers& out_barriers);
    /// The layout a block sees for the whole image (what backing->state.layout reads serially).
    [[nodiscard]] vk::ImageLayout BlockLayout(const BlockShadow& shadow) const;
    boost::container::static_vector<u64, 16> mip_hashes{};
    u64 lru_id{};
    u64 hash{};

private:
    static Common::IncrementalIdProvider<u64> global_image_uid;
};

} // namespace VideoCore
