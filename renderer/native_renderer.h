// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer. Draws engine
// passes with its own shaders and pipelines; it knows only Vulkan. The emulation's rasterizer
// hands it the images (the texture cache owns them while frames are hybrid, roadmap 4.3).
#pragma once

#include <array>
#include <deque>
#include <memory>
#include <vector>

#include "common/types.h"
#include "vertex_layout.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
class Scheduler;
} // namespace Vulkan
namespace VideoCore {
class Buffer;
struct UniqueImage;
} // namespace VideoCore

namespace Native {

/// One draw of the rectangle funnel (src/native_mesh_hook.h), ready to record.
struct RectDraw {
    /// Push constants of native_rect.vert: the matrix, then x, y, z, u per vertex, then v.
    std::array<float, 32> constants{};
    vk::ImageView target;
    vk::ImageLayout target_layout{};
    vk::Format target_format{};
    vk::Extent2D extent{};
    vk::ImageView source;
    vk::ImageLayout source_layout{};
    vk::Sampler sampler;
    vk::Viewport viewport{};
    vk::PipelineColorBlendAttachmentState blend_state{};
    std::array<float, 4> blend_constants{};
    /// The color component each output channel takes (the target's component swap).
    std::array<u32, 4> swizzle{0, 1, 2, 3};
};

/// One draw of the depth pre-pass, pair A (native_prepass_a.vert), recorded inside the render pass
/// the rasterizer began; the dynamic state (viewport with the upscaler's jitter, depth, cull) is
/// the rasterizer's.
struct MeshDraw {
    std::array<u64, 16> layout{}; ///< VertexInputKey of each input
    std::array<vk::Buffer, 16> vertex_buffers{};
    std::array<vk::DeviceSize, 16> vertex_offsets{};
    u32 inputs = 0; ///< vertex inputs described in the arrays above
    vk::DescriptorBufferInfo bones{}, constants{}, prev_bones{};
    vk::Format depth_format{};
    bool bone_indices_float = false;
    /// The rigid shadow pass (renderer/native_depth_rigid.vert): position only, one attribute.
    bool rigid = false;
    /// The shadow pass with bones (constant 36 != 0): three attributes, bones blended per vertex.
    bool skinned = false;
    /// The alpha-tested shadow pass (pair abe92835): rigid, plus the texture coordinate and the
    /// alpha map (`alpha_map`) native_depth_alpha.frag tests.
    bool alpha = false;
    vk::DescriptorImageInfo alpha_map{};
    /// The alpha-tested pre-pass (pair 71f89d93): pair A's inputs after two texture coordinates,
    /// the same alpha map, and the reference the alpha is tested against.
    bool prepass_alpha = false;
    float alpha_ref = 0.f;
    /// The motion blur's velocity pass (renderer/native_velocity.vert, pair d0b03eeb): writes color
    /// target 0; `has_normals` and `has_bones` say which vertex inputs the pass has.
    bool velocity = false, has_normals = false, has_bones = false;
    /// The pass's depth conventions, as its emulated pipeline has them: clip space from -W
    /// (depth clip control), depth clamp and depth clip.
    bool clip_negative = false, depth_clamp = false, depth_clip = true;
    /// The emulated pipeline's empty color slots (no view, nothing written), declared too so the
    /// native draw renders in the same pass as the emulated draws around it.
    u32 color_count = 0;
    std::array<vk::Format, 8> color_formats{};
    /// The pass's raster samples (the reference pipeline's; above 1 only with SPARTAN_NATIVE_MSAA=1).
    u32 samples = 1;
    /// Bound by the draw's own command: recorded apart it was one more command per draw.
    vk::Buffer index_buffer{};
    vk::DeviceSize index_offset = 0;
    vk::IndexType index_type{};
    u32 index_count = 0;
    s32 vertex_offset = 0;
};

class Renderer {
public:
    Renderer(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler);
    ~Renderer();

    /// Records the bloom upsample into the scheduler's command buffer (no render pass open).
    void DrawBloomUpsample(const RectDraw& draw);

    /// Records one pre-pass draw (pair A) into the open render pass.
    /// `continues`: the previous recorded command was this renderer's draw in the same pass, so
    /// state it already set (pipeline, vertex input, buffers, descriptors) is not set again.
    void DrawPrepassA(const MeshDraw& draw, bool continues = false);

    /// Same-frame check (SPARTAN_NATIVE_VERIFY=1, roadmap 9.2): the native draw goes to a copy of
    /// the target while the emulation draws the target itself; both are then read back and
    /// compared. 4-byte color formats only.
    static bool VerifyEnabled();
    /// Copies `target` (in TransferSrcOptimal) into a scratch image and returns its view, ready
    /// as a color attachment.
    /// `depth`: `target` is a depth target (copied with its stencil); the view is ready as the
    /// depth attachment of the native draw.
    vk::ImageView VerifyScratch(vk::Image target, u32 mip, u32 layer, vk::Format format,
                                vk::Extent2D extent, bool depth = false);
    /// After the emulated draw: copies `target` (in TransferSrcOptimal) and the scratch image to
    /// the CPU; compared once the GPU is done (VerifyPoll).
    /// `kind`: 0 the bloom upsample (difference stats), else a native mesh kind compared exactly.
    /// `depth`: the depth of a depth target and of its scratch image, compared bit for bit.
    /// `shaders`: the draw's vertex and pixel shader hashes, printed when a color mesh kind differs.
    void VerifyCompare(vk::Image target, u32 mip, u32 layer, u32 kind = 0, bool depth = false,
                       std::array<u64, 2> shaders = {});
    /// The two above for a depth target, under the names the rasterizer calls.
    vk::ImageView DepthVerifyScratch(vk::Image target, u32 mip, u32 layer, vk::Format format,
                                     vk::Extent2D extent) {
        return VerifyScratch(target, mip, layer, format, extent, true);
    }
    void DepthVerifyCompare(vk::Image target, u32 mip, u32 layer, u32 kind) {
        VerifyCompare(target, mip, layer, kind, true);
    }
    void VerifyPoll();

private:
    vk::Pipeline Pipeline(const RectDraw& draw);
    vk::Pipeline PrepassPipeline(const MeshDraw& draw);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    vk::UniqueShaderModule rect_vert, upsample_frag;
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    struct Cached {
        vk::Format format;
        vk::PipelineColorBlendAttachmentState blend;
        std::array<u32, 4> swizzle;
        vk::UniquePipeline pipeline;
    };
    std::vector<Cached> pipelines;
    vk::UniqueShaderModule prepass_vert, prepass_float_vert, rigid_vert, skinned_vert, skinned_float_vert;
    /// By has_normals | has_bones << 1 | bone_indices_float << 2 (float only with bones).
    std::array<vk::UniqueShaderModule, 8> velocity_vert;
    vk::UniqueShaderModule velocity_frag, alpha_vert, alpha_skinned_vert, alpha_skinned_float_vert, alpha_frag;
    vk::UniqueShaderModule prepass_alpha_vert, prepass_alpha_float_vert, prepass_alpha_frag;
    /// The state the last native mesh draw recorded (DrawPrepassA `continues`): what is compared.
    struct LastMesh {
        vk::Pipeline pipeline; ///< null: no draw yet
        u32 inputs = 0;        ///< entries of the arrays below that are set
        std::array<u64, 16> layout{};
        std::array<vk::Buffer, 16> vertex_buffers{};
        std::array<vk::DeviceSize, 16> vertex_offsets{};
        vk::DescriptorBufferInfo bones{}, constants{}, prev_bones{};
        vk::DescriptorImageInfo alpha_map{};
        float alpha_ref = 0.f;
    };
    LastMesh last_mesh;
    vk::UniqueDescriptorSetLayout prepass_set_layout;
    vk::UniquePipelineLayout prepass_layout;
    struct CachedPrepass {
        vk::Format depth_format;
        u32 flags; ///< bone indices float, clip negative, depth clamp, depth clip
        u32 color_count;
        std::array<vk::Format, 8> color_formats;
        vk::UniquePipeline pipeline;
    };
    std::vector<CachedPrepass> prepass_pipelines;

    struct Pending {
        std::unique_ptr<VideoCore::Buffer> emulated, native;
        u64 tick;
        vk::Extent2D extent;
        u32 kind = 0;       ///< 0: the bloom color target; else the native mesh kind compared
        bool depth = false; ///< the copies hold 32-bit float depth
        vk::Format format{};
        std::array<u64, 2> shaders{};
    };
    struct Scratch {
        std::unique_ptr<VideoCore::UniqueImage> image;
        vk::UniqueImageView view;
        vk::Format format{};
        vk::Extent2D extent{};
    };
    /// One per checked format and size, kept: freeing one would have to wait for the GPU.
    std::vector<Scratch> scratches;
    /// The scratch VerifyScratch used last, for color and for depth: VerifyCompare reads it.
    std::array<u32, 2> last_scratch{};
    u64 depth_compared = 0;
    std::deque<Pending> pending;
    u64 compared = 0;
};

} // namespace Native
