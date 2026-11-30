// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <memory>
#include <optional>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include "video_core/renderer_vulkan/scene_resolution.h"
#include "video_core/texture_cache/image.h"

namespace VideoCore { class TextureCache; }
namespace Vulkan {
class Instance;
class Runtime;
class Scheduler;

// Reduced raster targets, with native-size images retained for unmodified guest compute,
// integer texture loads, copies and CPU readbacks. All native access passes Runtime::Transit.
class SceneTargets {
public:
    SceneTargets(const Instance&, Scheduler&, Runtime&, VideoCore::TextureCache&);
    using Lookup = std::function<VideoCore::Image*(VideoCore::ImageId, u64)>;
    SceneTargets(const Instance&, Scheduler&, Runtime&, Lookup);
    ~SceneTargets();
    bool SetSize(SceneResolution::Size);
    SceneResolution::Size Size() const { return size; }
    bool Reduced() const { return size != SceneResolution::Size{}; }
    /// A reduced proxy can stand in for the image: a 1920x1080 scene target or, scaled by
    /// the same factor, a half-resolution (960x540) one (toggle SceneHalfRes).
    bool Eligible(const VideoCore::Image&) const;
    /// Eligible at the full scene size (1920x1080): the upscaler's inputs, the scene start.
    bool EligibleScene(const VideoCore::Image&) const;
    /// The proxy size of an eligible image: the scene size divided like the native size.
    SceneResolution::Size ProxySize(const VideoCore::Image&, u32 level = 0) const;
    struct Target {
        vk::Image image;
        vk::ImageView view;
        vk::ImageLayout layout;
        vk::ImageUsageFlags usage;
    };
    Target Attachment(VideoCore::ImageId, const VideoCore::ImageViewInfo&);
    Target Read(VideoCore::ImageId, const VideoCore::ImageViewInfo&,
                vk::PipelineStageFlags2 = vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlags2 = vk::AccessFlagBits2::eShaderRead);
    void NativeAccess(VideoCore::Image&, vk::AccessFlags2);
    /// The proxy of `image` for sampling when it holds the current content (else nullopt: the
    /// native image is current). Transitions only after other use (attachment, copy).
    /// Mipmapped targets have one proxy per level: views of one level only. A float target is read
    /// only through UNORM views (the encoded values it stores; `ps_hash` names the shader in the log).
    std::optional<Target> SampleProxy(const VideoCore::Image& image,
                                      const VideoCore::ImageViewInfo& info, u64 ps_hash = 0);

    // spartanport: native-HDR float scene targets (spartanport_hdr_targets.h). An RGBA16F proxy at the
    // image's own size, holding what the 8-bit image holds (sRGB-encoded, byte order: proxy channel k is
    // byte k) without its clip at 1.0. Same coherence as the reduced proxies; the copies between the two
    // go through an R8G8B8A8_UNORM view of the image (HdrCopy), never a converting blit.

    /// A full-screen RGBA8 colour image without mips, layers or samples (and no reduced proxy).
    [[nodiscard]] bool HdrEligible(const VideoCore::Image& image) const;
    /// The float proxy as this draw's colour attachment (made and filled on first use).
    Target HdrAttachment(VideoCore::ImageId id);
    /// The float proxy for sampling while the same draw renders into it: a copy made now.
    std::optional<Target> HdrSnapshot(VideoCore::ImageId id, const VideoCore::ImageViewInfo& info,
                                      u64 ps_hash);
    /// God of War III's colour-grading LUT pass (SpartanHdr::GradeLutProgram) on a float target
    /// (hdr_lut_grade.comp): HdrSnapshot keeps the unclipped scene and clamps the copy the game's draw
    /// samples; after that draw, HdrLutGrade moves the LUT's grade onto the unclipped scene, as RenoDX's
    /// ComputeUntonemappedGraded does. False when there was nothing to grade (no snapshot this draw).
    bool HdrLutGrade(VideoCore::ImageId id);
    /// The presenter: the float proxy of a display buffer, in any view format (it decodes itself).
    std::optional<Target> SampleHdr(const VideoCore::Image& image, const VideoCore::ImageViewInfo& info);
    [[nodiscard]] bool HasHdr() const noexcept {
        return hdr_entries != 0;
    }
    [[nodiscard]] bool IsHdr(const VideoCore::Image& image) const;
    /// Float proxies written back into their 8-bit images (a pass read or changed one natively).
    [[nodiscard]] u64 HdrResolves() const noexcept {
        return hdr_resolves;
    }
    /// Of those, the ones followed by an 8-bit write: the float proxy is dropped and its highlights clip.
    /// The rest only served a reader of the 8-bit image (no loss: the proxy stays).
    [[nodiscard]] u64 HdrClips() const noexcept {
        return hdr_clips;
    }
    /// The sRGB encoding (extended above 1.0), as the hardware applies it to an sRGB attachment.
    static float EncodeSrgb(float linear);
    /// Whether SampleProxy would return the proxy of `image` for these levels.
    [[nodiscard]] bool ProxyCurrent(const VideoCore::Image& image, u32 level = 0,
                                    u32 levels = 1) const;
    /// SampleProxy for a view obtained before (valid while Generation() is unchanged): the
    /// layout to sample it in.
    vk::ImageLayout PrepareSample(const VideoCore::Image& image, u32 level = 0);
    /// Changes when proxies and their views are destroyed (SetSize).
    [[nodiscard]] u64 Generation() const noexcept {
        return generation;
    }
    /// Whether NativeAccess has work for this image (a reduced-size proxy exists).
    [[nodiscard]] bool Tracks(u64 image_uid) const {
        return !copying && tracked.contains(image_uid);
    }
    void ResolveAll();
    bool debug = false; ///< SPARTAN_SCENE_DEBUG frame: print resolves and fills
private:
    struct Entry {
        VideoCore::ImageId source{};
        u64 uid = 0;
        u32 level = 0; ///< mip level of the native image this proxy stands for
        VideoCore::UniqueImage image;
        std::vector<std::pair<VideoCore::ImageViewInfo, vk::UniqueImageView>> views;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
        SceneResolution::Coherence state;
        bool hdr = false; ///< a native-HDR float target (RGBA16F, native size)
        vk::UniqueImageView hdr_attachment;
        VideoCore::UniqueImage snapshot; ///< HdrSnapshot's copy
        std::vector<std::pair<VideoCore::ImageViewInfo, vk::UniqueImageView>> snapshot_views;
        vk::ImageLayout snapshot_layout = vk::ImageLayout::eUndefined;
        VideoCore::UniqueImage lut_scene; ///< HdrLutPrepare's unclipped scene (general layout)
        vk::UniqueImageView lut_scene_view, snapshot_storage;
        bool lut_scene_ready = false; ///< HdrLutPrepare ran for the draw being recorded
    };
    static constexpr u64 Key(u64 uid, u32 level) {
        return uid << 4 | level;
    }
    Entry& Get(VideoCore::ImageId, u32 level = 0);
    vk::ImageView View(Entry&, const VideoCore::Image&, const VideoCore::ImageViewInfo&);
    void Copy(Entry&, VideoCore::Image&, bool to_native);
    Entry& GetHdr(VideoCore::ImageId);
    Entry* FindHdr(const VideoCore::Image&) const;
    /// A sampling view of a float proxy (or its snapshot) as the guest view `info` reads the bytes.
    vk::ImageView HdrView(vk::Image image, std::vector<std::pair<VideoCore::ImageViewInfo, vk::UniqueImageView>>& views,
                          const VideoCore::ImageViewInfo& info);
    void HdrCopy(Entry&, VideoCore::Image&, bool to_native);
    void HdrLutPrepare(Entry&);
    void HdrLutDispatch(vk::ImageView target, vk::ImageView scene, vk::Extent2D size, u32 mode, u32 bgr);
    vk::Pipeline HdrCopyPipeline(vk::Format format);
    // Depth/stencil formats without blit support (D32S8 on RADV) are resampled by a
    // fullscreen draw writing gl_FragDepth and, with stencil export, the stencil value.
    vk::FormatFeatureFlags Features(vk::Format) const;
    bool Blittable(vk::Format) const;
    bool ShaderResampled(const VideoCore::Image&) const;
    void Resample(vk::Image src, vk::Image dst, const VideoCore::Image& original,
                  vk::Extent2D dst_size);
    vk::Pipeline ResamplePipeline(vk::Format, bool stencil);
    void CreateResampleResources();
    void Transition(Entry&, vk::ImageAspectFlags, vk::ImageLayout,
                    vk::PipelineStageFlags2, vk::AccessFlags2);
    const Instance& instance;
    Scheduler& scheduler;
    Runtime& runtime;
    Lookup lookup;
    SceneResolution::Size size;
    std::unordered_map<u64, std::unique_ptr<Entry>> entries; ///< by Key(uid, level)
    std::unordered_set<u64> tracked; ///< uids with proxies
    bool copying = false;
    bool force_stencil_bits = false; ///< test the portable resampler on any driver
    u64 generation = 0;
    mutable std::unordered_map<vk::Format, vk::FormatFeatureFlags> format_features;
    mutable std::array<vk::FormatFeatureFlags, 256> format_table{};
    mutable std::array<bool, 256> format_known{};
    std::array<std::pair<u64, Entry*>, 8> recent{}; ///< last entries by Key
    u32 recent_next = 0;
    vk::UniqueShaderModule fs_tri_vert, depth_frag, depth_stencil_frag, stencil_bits_frag;
    vk::UniqueShaderModule hdr_copy_frag;
    std::vector<std::pair<vk::Format, vk::UniquePipeline>> hdr_copy_pipelines;
    vk::UniqueDescriptorSetLayout lut_set_layout; ///< hdr_lut_grade.comp (made on first use)
    vk::UniquePipelineLayout lut_layout;
    vk::UniquePipeline lut_pipeline;
    u32 hdr_entries = 0;
    u64 hdr_resolves = 0;
    u64 hdr_clips = 0;
    vk::UniqueDescriptorSetLayout resample_set_layout;
    vk::UniquePipelineLayout resample_layout;
    std::vector<std::pair<std::pair<vk::Format, bool>, vk::UniquePipeline>> resample_pipelines;
};
} // namespace Vulkan
