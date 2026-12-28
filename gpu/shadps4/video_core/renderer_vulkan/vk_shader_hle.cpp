// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdio>
#include "core/memory.h"
#include "shader_recompiler/info.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/host_shaders/buffer_multi_copy_comp.h"
#include "spartanport_native_queue.h"
#include "spartanport_toggles.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"

extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

namespace Vulkan {

static constexpr u64 COPY_SHADER_HASH = 0xfefebf9f;

// spartanport: the copy shader runs ~57 times per frame with ~1024 small ranges each. As one
// vkCmdCopyBuffer with that many regions it cost ~37 ns of GPU time per range (~2.1 ms per
// frame) plus the recording; buffer_multi_copy.comp copies all ranges in one dispatch.
static bool MultiCopy(Rasterizer& rasterizer, const VideoCore::Buffer* src,
                      const VideoCore::Buffer* dst, std::span<const vk::BufferCopy> copies) {
    if (copies.size() < 8 || SpartanToggle::Disabled(SpartanToggle::MultiCopyShader)) {
        return false;
    }
    u64 src_min = ~0ull, src_max = 0, dst_min = ~0ull, dst_max = 0;
    for (const auto& copy : copies) {
        if ((copy.srcOffset | copy.dstOffset | copy.size) & 3) {
            return false; // dword copies only
        }
        src_min = std::min(src_min, copy.srcOffset);
        src_max = std::max(src_max, copy.srcOffset + copy.size);
        dst_min = std::min(dst_min, copy.dstOffset);
        dst_max = std::max(dst_max, copy.dstOffset + copy.size);
    }
    auto& runtime = rasterizer.GetRuntime();
    auto& scheduler = runtime.GetScheduler();
    const auto& instance = runtime.GetInstance();
    const u64 align = instance.StorageMinAlignment();
    src_min = Common::AlignDown(src_min, align);
    dst_min = Common::AlignDown(dst_min, align);

    struct Pipeline {
        vk::UniqueDescriptorSetLayout set_layout;
        vk::UniquePipelineLayout layout;
        vk::UniquePipeline pipeline;
    };
    static Pipeline pipe = [&] {
        const auto device = instance.GetDevice();
        Pipeline p;
        std::array<vk::DescriptorSetLayoutBinding, 3> bindings{};
        for (u32 i = 0; i < 3; ++i) {
            bindings[i] = {.binding = i,
                           .descriptorType = vk::DescriptorType::eStorageBuffer,
                           .descriptorCount = 1,
                           .stageFlags = vk::ShaderStageFlagBits::eCompute};
        }
        p.set_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = static_cast<u32>(bindings.size()),
            .pBindings = bindings.data(),
        }));
        const vk::PushConstantRange range{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                          .offset = 0,
                                          .size = sizeof(u32)};
        p.layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*p.set_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &range,
        }));
        const auto module = CompileSPV(BUFFER_MULTI_COPY_COMP, device);
        p.pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                              .module = module,
                              .pName = "main"},
                    .layout = *p.layout,
                }));
        device.destroyShaderModule(module);
        return p;
    }();

    // The region table goes into the stream buffer (host writes, visible at submission).
    thread_local std::vector<u32> regions;
    regions.resize(copies.size() * 4);
    for (size_t i = 0; i < copies.size(); ++i) {
        regions[i * 4 + 0] = static_cast<u32>((copies[i].srcOffset - src_min) / 4);
        regions[i * 4 + 1] = static_cast<u32>((copies[i].dstOffset - dst_min) / 4);
        regions[i * 4 + 2] = static_cast<u32>(copies[i].size / 4);
        regions[i * 4 + 3] = 0;
    }
    auto& stream = rasterizer.GetBufferCache().GetStreamBuffer();
    const u64 table_size = regions.size() * sizeof(u32);
    const u64 table_offset = stream.Copy(regions.data(), table_size, align);

    if (auto* profiler = GpuProfiler::Get()) {
        profiler->Mark(0xC0B1ull, [] { return std::string{"copy shader HLE: barrier + dispatch"}; });
    }
    scheduler.EndRendering();
    const u64 src_size = src_max - src_min, dst_size = dst_max - dst_min;
    if (runtime.IsBufferAccessed(src, src_min, src_size) ||
        runtime.IsBufferAccessed(dst, dst_min, dst_size, true)) {
        runtime.FlushBarriers();
    }
    const u32 count = static_cast<u32>(copies.size());
    scheduler.Record([src = src->Handle(), dst = dst->Handle(), table = stream.Handle(), src_min,
                      src_size, dst_min, dst_size, table_offset, table_size,
                      count](vk::CommandBuffer cmdbuf) {
        if (Vulkan::Scheduler::FullBarriers()) { // spartanport: SPARTAN_FULL_BARRIERS=1
            Vulkan::Scheduler::RecordFullBarrier(cmdbuf);
        }
        const std::array<vk::DescriptorBufferInfo, 3> infos{{
            {src, src_min, src_size},
            {dst, dst_min, dst_size},
            {table, table_offset, table_size},
        }};
        std::array<vk::WriteDescriptorSet, 3> writes{};
        for (u32 i = 0; i < 3; ++i) {
            writes[i] = {.dstBinding = i,
                         .descriptorCount = 1,
                         .descriptorType = vk::DescriptorType::eStorageBuffer,
                         .pBufferInfo = &infos[i]};
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe.pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *pipe.layout, 0, writes);
        cmdbuf.pushConstants(*pipe.layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(count),
                             &count);
        cmdbuf.dispatch(count, 1, 1);
        if (Vulkan::Scheduler::FullBarriers()) {
            Vulkan::Scheduler::RecordFullBarrier(cmdbuf);
        }
    });
    runtime.AccessBuffer(src, src_min, src_size, vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
    runtime.AccessBuffer(dst, dst_min, dst_size, vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);
    return true;
}

static bool ExecuteCopyShaderHLE(const Shader::Info& info, const AmdGpu::ComputeProgram& cs_program,
                                 Rasterizer& rasterizer) {
    auto& runtime = rasterizer.GetRuntime();
    auto& buffer_cache = rasterizer.GetBufferCache();

    // Copy shader defines three formatted buffers as inputs: control, source, and destination.
    const auto ctl_buf_sharp = info.buffers[0].GetSharp(info);
    const auto src_buf_sharp = info.buffers[1].GetSharp(info);
    const auto dst_buf_sharp = info.buffers[2].GetSharp(info);
    const auto buf_stride = src_buf_sharp.GetStride();
    ASSERT(buf_stride == dst_buf_sharp.GetStride());

    struct CopyShaderControl {
        u32 dst_idx;
        u32 src_idx;
        u32 end;
    };
    static_assert(sizeof(CopyShaderControl) == 12);
    ASSERT(ctl_buf_sharp.GetStride() == sizeof(CopyShaderControl));
    const auto ctl_buf = reinterpret_cast<const CopyShaderControl*>(ctl_buf_sharp.base_address);

    static std::vector<vk::BufferCopy> copies;
    copies.clear();
    copies.reserve(cs_program.dim_x);

    for (u32 i = 0; i < cs_program.dim_x; i++) {
        const auto& [dst_idx, src_idx, end] = ctl_buf[i];
        const u32 local_dst_offset = dst_idx * buf_stride;
        const u32 local_src_offset = src_idx * buf_stride;
        const u32 local_size = (end + 1) * buf_stride;
        copies.emplace_back(local_src_offset, local_dst_offset, local_size);
    }

    // spartanport: 64 KiB instead of 64 MiB. The copies are a few KiB spread over up to 57 MiB, and
    // each batch synchronizes (uploads, marks GPU-modified) its whole range: GPU time of the copy
    // shader 1.5 -> 0.6 ms/frame, GPU busy 85% -> 77%, frame rate no lower.
    // SPARTAN_COPY_MERGE_KB overrides it.
    static const vk::DeviceSize MaxDistanceForMerge = [] {
        const char* env = std::getenv("SPARTAN_COPY_MERGE_KB");
        return env ? vk::DeviceSize(std::strtoull(env, nullptr, 10)) * 1024 : vk::DeviceSize(64_KB);
    }();
    u32 batch_start = 0;
    u32 batch_end = 0;

    while (batch_end < copies.size()) {
        // Place first copy into the current batch
        const auto& copy = copies[batch_start];
        auto src_offset_min = copy.srcOffset;
        auto src_offset_max = copy.srcOffset + copy.size;
        auto dst_offset_min = copy.dstOffset;
        auto dst_offset_max = copy.dstOffset + copy.size;

        for (++batch_end; batch_end < copies.size(); batch_end++) {
            // Compute new src and dst bounds if we were to batch this copy
            const auto& [src_offset, dst_offset, size] = copies[batch_end];
            auto new_src_offset_min = std::min(src_offset_min, src_offset);
            auto new_src_offset_max = std::max(src_offset_max, src_offset + size);
            if (new_src_offset_max - new_src_offset_min > MaxDistanceForMerge) {
                break;
            }

            auto new_dst_offset_min = std::min(dst_offset_min, dst_offset);
            auto new_dst_offset_max = std::max(dst_offset_max, dst_offset + size);
            if (new_dst_offset_max - new_dst_offset_min > MaxDistanceForMerge) {
                break;
            }

            // We can batch this copy
            src_offset_min = new_src_offset_min;
            src_offset_max = new_src_offset_max;
            dst_offset_min = new_dst_offset_min;
            dst_offset_max = new_dst_offset_max;
        }

        // Obtain buffers for the total source and destination ranges.
        const auto [src_buf, src_buf_offset] = buffer_cache.ObtainBuffer(
            src_buf_sharp.base_address + src_offset_min, src_offset_max - src_offset_min, false);
        const auto [dst_buf, dst_buf_offset] = buffer_cache.ObtainBuffer(
            dst_buf_sharp.base_address + dst_offset_min, dst_offset_max - dst_offset_min, true);

        // Apply found buffer base.
        const auto vk_copies = std::span{copies}.subspan(batch_start, batch_end - batch_start);
        for (auto& copy : vk_copies) {
            copy.srcOffset = copy.srcOffset - src_offset_min + src_buf_offset;
            copy.dstOffset = copy.dstOffset - dst_offset_min + dst_buf_offset;
        }

        // Execute buffer copies.
        LOG_TRACE(Render_Vulkan, "HLE buffer copy: src_size = {}, dst_size = {}",
                  src_offset_max - src_offset_min, dst_offset_max - dst_offset_min);
        if (!MultiCopy(rasterizer, src_buf, dst_buf, vk_copies)) {
            runtime.CopyBuffer(src_buf, dst_buf, vk_copies);
        }
        batch_start = batch_end;
    }

    return true;
}

// spartanport: cs 2bde139b09d577bc moves texels in the game's texture pool. In 8x8 thread groups,
// thread (x, y) of a width x height rectangle (buffer 0: dst x, dst y, src x, src y, width,
// height) fetches texel (src x + x, src y + y) of the read image as integers and stores it, bits
// unchanged, at (dst x + x, dst y + y) of the written one. With linear images the emulation read
// the written one back to memory. SPARTAN_NATIVE_COMPUTE=2 copies the rows in the buffer cache
// instead, as a guest DMA copy is: images over the destination then upload from it again. With
// tiled images (our layout, not the guest's) it copies the rectangle between the cached images.
static constexpr u64 POOL_COPY_HASH = 0x2bde139b09d577bcull;

static bool PoolCopyAsBufferCopy() {
    static const bool on = [] {
        const char* v = spartanport_native_switch("SPARTAN_NATIVE_COMPUTE", "2");
        return v && v[0] == '2';
    }();
    return on;
}

// Why the kernel would not copy this T#'s texels byte for byte, or nullptr (`out` then set).
static const char* PoolImageRefusal(const AmdGpu::Image& tsharp, const Shader::ImageResource& desc,
                                    VideoCore::ImageInfo& out) {
    if (!tsharp) {
        return "null image";
    }
    if (tsharp.GetTileMode() == AmdGpu::TileMode::DisplayLinearGeneral) {
        return "image linear general"; // ImageInfo does not lay it out
    }
    if (static_cast<AmdGpu::ImageType>(tsharp.type) != AmdGpu::ImageType::Color2D ||
        tsharp.base_level != 0 || tsharp.base_array != 0) {
        return "image not a plain 2D level 0";
    }
    const auto format = tsharp.GetDataFmt();
    const auto number = tsharp.GetNumberFmt();
    if (number != AmdGpu::NumberFormat::Uint && number != AmdGpu::NumberFormat::Sint) {
        return "image not integer";
    }
    if (AmdGpu::IsBlockCoded(format)) {
        return "image block coded";
    }
    const auto select = tsharp.DstSelect();
    for (u32 c = 0; c < AmdGpu::NumComponents(format); ++c) {
        if (static_cast<u32>(select.array[c]) != static_cast<u32>(AmdGpu::CompSwizzle::Red) + c) {
            return "image swizzled";
        }
    }
    out = VideoCore::ImageInfo{tsharp, desc};
    if (out.num_bits == 0 || out.num_bits % 8 != 0) {
        return "texel not whole bytes";
    }
    return nullptr;
}

// Tiled images: the rectangle copied between the images the emulation would bind (FindImage, as
// BindTextures looks them up), updated and marked as FindTexture does for a texture and a
// storage image.
static const char* PoolCopyImages(Rasterizer& rasterizer, const AmdGpu::Image& read_tsharp,
                                  const Shader::ImageResource& read_desc,
                                  const AmdGpu::Image& write_tsharp,
                                  const Shader::ImageResource& write_desc, vk::Offset3D src_offset,
                                  vk::Offset3D dst_offset, vk::Extent3D extent) {
    auto& texture_cache = rasterizer.GetTextureCache();
    VideoCore::TextureCache::ImageDesc src_desc{read_tsharp, read_desc};
    VideoCore::TextureCache::ImageDesc dst_desc{write_tsharp, write_desc};
    if (dst_desc.info.size.width <= 8) {
        return "small tiled image"; // FindTexture reads its storage writes back
    }
    const VideoCore::ImageId src_id = texture_cache.FindImage(src_desc);
    const VideoCore::ImageId dst_id = texture_cache.FindImage(dst_desc);
    if (src_id == dst_id) {
        return "one image read and written";
    }
    if (src_desc.view_info.range.base.level != 0 || src_desc.view_info.range.base.layer != 0 ||
        dst_desc.view_info.range.base.level != 0 || dst_desc.view_info.range.base.layer != 0) {
        return "image a subresource of a cached one";
    }
    // The second lookup may have resolved an overlap by freeing the first image.
    auto* src_found = texture_cache.TryGetImage(src_id, 0);
    if (!src_found || False(src_found->flags & VideoCore::ImageFlagBits::Registered)) {
        return "source image replaced";
    }
    const auto fits = [](const VideoCore::Image& image, u32 bits, vk::Offset3D offset,
                         vk::Extent3D size) {
        return image.info.num_bits == bits && !image.info.props.is_depth &&
               !image.info.props.is_block && image.info.num_samples == 1 &&
               u64(offset.x) + size.width <= image.info.size.width &&
               u64(offset.y) + size.height <= image.info.size.height;
    };
    if (!fits(*src_found, src_desc.info.num_bits, src_offset, extent) ||
        !fits(texture_cache.GetImage(dst_id), dst_desc.info.num_bits, dst_offset, extent)) {
        return "cached image of another texel size or smaller";
    }
    if (texture_cache.GetAssociatedDepth(*src_found) ||
        texture_cache.GetAssociatedDepth(texture_cache.GetImage(dst_id))) {
        return "stencil image"; // bindings redirect it to the depth image
    }
    texture_cache.GetImage(dst_id).flags |= VideoCore::ImageFlagBits::GpuModified;
    texture_cache.UpdateImage(src_id);
    texture_cache.UpdateImage(dst_id);
    auto& src_image = texture_cache.GetImage(src_id);
    auto& dst_image = texture_cache.GetImage(dst_id);
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->Mark(POOL_COPY_HASH ^ 0xB0Eull, [] {
            return std::string{"pool copy kernel as an image copy"};
        });
    }
    SpartanStats::copy_origin = "guest compute copy (pool copy kernel, tiled images)";
    rasterizer.GetRuntime().CopyAliasImage(&src_image, &dst_image, extent, src_offset, dst_offset);
    texture_cache.PublishAliasWrite(dst_id);
    return nullptr;
}

// Records the copy, or returns why the dispatch stays emulated (nothing changed then).
static const char* PoolCopy(const Shader::Info& info, const AmdGpu::ComputeProgram& cs,
                            Rasterizer& rasterizer) {
    const Shader::BufferResource* constants = nullptr;
    u32 guest_buffers = 0;
    for (const auto& desc : info.buffers) {
        if (!desc.IsSpecial()) {
            constants = &desc;
            ++guest_buffers;
        }
    }
    if (guest_buffers != 1 || constants->is_written || info.images.size() != 2 ||
        info.images[0].is_written == info.images[1].is_written) {
        return "resources not the kernel's";
    }
    if (cs.start_x != 0 || cs.start_y != 0 || cs.start_z != 0) {
        return "dispatch offset";
    }
    auto* memory = Core::Memory::Instance();
    auto& buffer_cache = rasterizer.GetBufferCache();
    auto& texture_cache = rasterizer.GetTextureCache();
    const auto vsharp = constants->GetSharp(info);
    std::array<u32, 6> c{};
    if (vsharp.base_address == 0 || vsharp.GetSize() < sizeof(c) ||
        memory->ClampRangeSize(vsharp.base_address, sizeof(c)) != sizeof(c)) {
        return "constants unmapped";
    }
    if (buffer_cache.IsRegionGpuModified(vsharp.base_address, sizeof(c))) {
        return "constants written by the GPU";
    }
    std::memcpy(c.data(), reinterpret_cast<const void*>(vsharp.base_address), sizeof(c));
    const u64 dst_x = c[0], dst_y = c[1], src_x = c[2], src_y = c[3];

    const bool first_written = info.images[0].is_written;
    const auto& read_desc = info.images[first_written ? 1 : 0];
    const auto& write_desc = info.images[first_written ? 0 : 1];
    const auto read_tsharp = read_desc.GetSharp(info);
    const auto write_tsharp = write_desc.GetSharp(info);
    VideoCore::ImageInfo src{}, dst{};
    if (const char* why = PoolImageRefusal(read_tsharp, read_desc, src)) {
        return why;
    }
    if (const char* why = PoolImageRefusal(write_tsharp, write_desc, dst)) {
        return why;
    }
    if (src.pixel_format != dst.pixel_format || src.num_bits != dst.num_bits) {
        return "formats differ";
    }
    // Threads past the rectangle do nothing; a dispatch smaller than it copies only its part.
    const u64 width = cs.dim_z == 0 ? 0 : std::min<u64>(c[4], u64(cs.dim_x) * cs.num_thread_x.full);
    const u64 height = std::min<u64>(c[5], u64(cs.dim_y) * cs.num_thread_y.full);
    if (width == 0 || height == 0) {
        return nullptr;
    }
    if (src_x + width > src.size.width || src_y + height > src.size.height ||
        dst_x + width > dst.size.width || dst_y + height > dst.size.height) {
        return "rectangle outside an image";
    }
    if (src.props.is_tiled != dst.props.is_tiled) {
        return "linear and tiled images";
    }
    if (src.props.is_tiled) {
        return PoolCopyImages(rasterizer, read_tsharp, read_desc, write_tsharp, write_desc,
                              {s32(src_x), s32(src_y), 0}, {s32(dst_x), s32(dst_y), 0},
                              {u32(width), u32(height), 1});
    }
    const u64 bytes = src.num_bits / 8;
    const u64 row = width * bytes;
    const u64 src_pitch = u64(src.mips_layout[0].pitch) * bytes;
    const u64 dst_pitch = u64(dst.mips_layout[0].pitch) * bytes;
    const VAddr src_begin = src.guest_address + src_y * src_pitch + src_x * bytes;
    const VAddr dst_begin = dst.guest_address + dst_y * dst_pitch + dst_x * bytes;
    const u64 src_span = (height - 1) * src_pitch + row;
    const u64 dst_span = (height - 1) * dst_pitch + row;
    if (src_span > 64_MB || dst_span > 64_MB) {
        return "rectangle too large";
    }
    if (src_begin < dst_begin + dst_span && dst_begin < src_begin + src_span) {
        return "source and destination overlap";
    }
    if (memory->ClampRangeSize(src_begin, src_span) != src_span ||
        memory->ClampRangeSize(dst_begin, dst_span) != dst_span) {
        return "image unmapped";
    }
    // Texels only an image holds would be missed (source) or lost when the images over the
    // destination upload from the buffer cache.
    if (texture_cache.HasGpuOnlyTexels(src_begin, src_span)) {
        return "source texels only in a GPU-written image";
    }
    if (texture_cache.HasGpuOnlyTexels(dst_begin, dst_span)) {
        return "destination over a GPU-written image";
    }

    texture_cache.InvalidateOverlapsFromGPU(dst_begin, dst_span);
    const auto [src_buffer, src_offset] = buffer_cache.ObtainBuffer(src_begin, u32(src_span), false);
    const auto [dst_buffer, dst_offset] = buffer_cache.ObtainBuffer(dst_begin, u32(dst_span), true);
    static std::vector<vk::BufferCopy> copies;
    copies.clear();
    if (src_pitch == row && dst_pitch == row) {
        copies.push_back({src_offset, dst_offset, row * height});
    } else {
        for (u64 y = 0; y < height; ++y) {
            copies.push_back({src_offset + y * src_pitch, dst_offset + y * dst_pitch, row});
        }
    }
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->Mark(POOL_COPY_HASH ^ 0xB0Full, [] {
            return std::string{"pool copy kernel as buffer copies"};
        });
    }
    rasterizer.GetRuntime().CopyBuffer(src_buffer, dst_buffer, copies);
    return nullptr;
}

static bool ExecutePoolCopyHLE(const Shader::Info& info, const AmdGpu::ComputeProgram& cs_program,
                               Rasterizer& rasterizer) {
    static u64 copied = 0, emulated = 0;
    const char* refusal = PoolCopy(info, cs_program, rasterizer);
    if (refusal) {
        ++emulated;
        static std::array<const char*, 16> said{};
        if (std::ranges::find(said, refusal) == said.end()) {
            const auto slot = std::ranges::find(said, static_cast<const char*>(nullptr));
            if (slot != said.end()) {
                *slot = refusal;
            }
            std::printf("Native renderer: pool copy kernel emulated: %s\n", refusal);
        }
    } else {
        ++copied;
        SpartanStats::Count(SpartanStats::coverage.dispatches_native);
    }
    if (((copied + emulated) & 0x3ff) == 1) {
        std::printf("Native renderer: pool copy kernel %llu dispatches as buffer copies, %llu emulated\n",
                    static_cast<unsigned long long>(copied), static_cast<unsigned long long>(emulated));
    }
    return refusal == nullptr;
}

bool ExecuteShaderHLE(const Shader::Info& info, const AmdGpu::Regs& regs,
                      const AmdGpu::ComputeProgram& cs_program, Rasterizer& rasterizer) {
    switch (info.pgm_hash) {
    case COPY_SHADER_HASH:
        return ExecuteCopyShaderHLE(info, cs_program, rasterizer);
    case POOL_COPY_HASH:
        return PoolCopyAsBufferCopy() && ExecutePoolCopyHLE(info, cs_program, rasterizer);
    default:
        return false;
    }
}

} // namespace Vulkan
