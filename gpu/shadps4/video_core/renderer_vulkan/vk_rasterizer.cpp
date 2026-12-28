// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <map>
#include <unordered_set>
#include <xxhash.h>
#include "video_core/renderer_vulkan/ui_composition.h"
#include "spartanport_depth_of_field.h"
#include "spartanport_hdr_targets.h"
#include "spartanport_renderer_state.h"
#include "spartanport_settings.h"
#include "spartanport_toggles.h"
#include "spartanport_vertex_table.h"
#include "spartanport_cpu_sampler.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "video_core/renderer_vulkan/vk_lighting_test.h"
#include "video_core/renderer_vulkan/vk_pass_census.h"
#include "common/debug.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_depth_stencil_state.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "spartanport_copy.h"
#include "spartanport_arena.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "spartanport_stage_profile.h"
#include "spartanport_threads.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/texture_cache.h"
#include "native_renderer.h"
#include "spartanport_guest_memory.h"

#include <vulkan/vulkan_format_traits.hpp>

namespace Vulkan {

static u32 UiColorMask(const GraphicsPipeline* pipeline, bool upscale) {
    const auto& key = pipeline->GetGraphicsKey();
    return upscale && key.mrt_mask == 3
        ? UiComposition::ColorMask(pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash,
                                    key.mrt_mask, key.blend_controls[1])
        : key.mrt_mask;
}

// spartanport: SPARTAN_STAGE_PROFILE section marks, on the draw recording thread only (stage A also
// runs DrawRecord while the pipe is drained; those draws are not marked).
static SpartanStageProfile::Totals stage_profile;
static SpartanStageProfile::Laps stage_laps{stage_profile};
// Stage A's own totals: marked in Draw and PostDraw, which run there only with the draw pipe.
static SpartanStageProfile::Totals stage_a_profile;
static SpartanStageProfile::Laps stage_a_laps{stage_a_profile};

static void StageLap(SpartanStageProfile::Section section) {
    if (SpartanStageProfile::Enabled() && DrawPipe::OnStageB()) {
        stage_laps.Lap(section, __rdtsc());
    }
}

// The same sections for the unmarked native draws and for the emulated ones (DrawRecord, also a
// native draw given back to it) apart: their work per draw compared in one run.
static SpartanStageProfile::Totals stage_unmarked_profile;
static SpartanStageProfile::Totals stage_emulated_profile;

static void ChargeDraw(SpartanStageProfile::Totals& path,
                       const std::array<uint64_t, SpartanStageProfile::Count>& before) {
    for (u32 i = 0; i < SpartanStageProfile::Count; ++i) {
        path.cycles[i] += stage_profile.cycles[i] - before[i];
    }
    ++path.draws;
}

// spartanport: the arena mirror's ring buffer (spartanport_arena.h), one for the process: ~24 passes
// of ~4 MB.
static constexpr u64 ArenaMirrorCapacity = 96ull << 20;
static std::unique_ptr<VideoCore::Buffer> arena_mirror_buffer;
static u64 arena_mirror_hits = 0, arena_mirror_misaligned = 0; // stage A; SPARTAN_FRAME_STATS

// spartanport: SPARTAN_NATIVE_KEEP_PIPELINE=1 (off by default): a native material draw does not
// bind its pipeline again when the draw before it in the same open pass left it bound.
static bool KeepPipeline() {
    static const bool on = [] {
        const char* value = std::getenv("SPARTAN_NATIVE_KEEP_PIPELINE");
        return value && *value == '1';
    }();
    return on;
}
// The pipeline binds its material draws recorded and skipped: added by stage B, printed and
// reset by stage A (SPARTAN_FRAME_STATS).
static std::atomic<u64> material_binds_recorded{0}, material_binds_skipped{0};
/// Material draws that pushed their buffers only, and all their descriptors (SPARTAN_FRAME_STATS).
static std::atomic<u64> material_pushes_short{0}, material_pushes_full{0};
// The texture sets of materials (BindMaterial): reused across passes, within one, checked.
static std::atomic<u64> texture_sets_steady{0}, texture_sets_in_pass{0}, texture_sets_checked{0};
// The mesh range cache's hits and misses (ObtainMeshRange), counted and printed the same way.
static std::atomic<u64> mesh_range_hits{0}, mesh_range_misses{0};


static Shader::PushData MakeUserData(const AmdGpu::Regs& regs) {
    // TODO(roamic): Add support for multiple viewports and geometry shaders when ViewportIndex
    // is encountered and implemented in the recompiler.
    Shader::PushData push_data{};
    push_data.xoffset = regs.viewport_control.xoffset_enable ? regs.viewports[0].xoffset : 0.f;
    push_data.xscale = regs.viewport_control.xscale_enable ? regs.viewports[0].xscale : 1.f;
    push_data.yoffset = regs.viewport_control.yoffset_enable ? regs.viewports[0].yoffset : 0.f;
    push_data.yscale = regs.viewport_control.yscale_enable ? regs.viewports[0].yscale : 1.f;
    return push_data;
}

struct Rasterizer::Owned {
    Owned(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
          AmdGpu::Liverpool* liverpool, Rasterizer* rasterizer)
        : page_manager{rasterizer},
          buffer_cache{instance, scheduler, runtime, liverpool, texture_cache, page_manager},
          texture_cache{instance, scheduler, runtime, liverpool, buffer_cache, page_manager},
          pipeline_cache{instance, scheduler, liverpool, buffer_cache.GetSparsePageShift()} {}

    VideoCore::PageManager page_manager;
    VideoCore::BufferCache buffer_cache;
    VideoCore::TextureCache texture_cache;
    PipelineCache pipeline_cache;
    VAddr last_display_buffer = 0;
    boost::icl::interval_set<VAddr> mapped_ranges;
    Common::SharedFirstMutex mapped_ranges_mutex;
    std::unique_ptr<DrawPreparation> draw_prep;
    std::unique_ptr<CameraMotion> camera_motion;
    std::unique_ptr<SceneTargets> scene_targets;
    bool scene_started = false;
    VAddr read_scene_color = 0;
    u32 display_skip_draws = 0;
    u32 prepass_start_buffers = 0;
    std::unique_ptr<ObjectMotion> object_motion;
    bool in_display_pass = false;
    alignas(64) SpartanMotionBlur::Rule motion_blur_rule; ///< stage A's, between stage B's
    alignas(64) std::unique_ptr<TemporalUpscaler> upscaler;
    bool fault_process_pending = false;
    bool pipe_synced = false;
    std::vector<PendingWrite> pending_writes;
    VAddr pending_min = ~VAddr{0};
    VAddr pending_max = 0;
    u32 pending_checks = 0;
    bool scene_debug_frame = false;
    std::unique_ptr<ConstantRing> constant_ring;
    std::deque<std::pair<u64, std::shared_ptr<const void>>> pipe_keepalive;
    std::unique_ptr<DrawPipe> draw_pipe;
};

struct Rasterizer::BlockWorker {
    explicit BlockWorker(Rasterizer& owner) : resolver{owner, ResolverTag{}} {
        resolver.pipe_regs = owner.pipe_regs;
        resolver.lock_resolve = true;
        thread = std::jthread([this] { Run(); });
    }
    ~BlockWorker() {
        state.store(Quit, std::memory_order_release);
        state.notify_one();
    }
    [[nodiscard]] bool Busy() const {
        return state.load(std::memory_order_acquire) != Idle;
    }
    void Start() {
        state.store(Work, std::memory_order_release);
        state.notify_one();
    }
    void Join() {
        for (u32 spins = 0; state.load(std::memory_order_acquire) == Work; ++spins) {
            if (spins < 4096) {
                __builtin_ia32_pause();
            } else {
                state.wait(Work, std::memory_order_acquire);
            }
        }
        state.store(Idle, std::memory_order_release);
    }

    enum : u32 { Idle, Work, Done, Quit };
    /// The worker running on this thread, if any.
    static inline thread_local BlockWorker* current = nullptr;
    Rasterizer resolver;
    RecordStream stream;
    BlockBarriers barriers;
    std::vector<std::pair<const u8*, u32>> packets;
    std::atomic<u32> state{Idle};
    std::jthread thread;

private:
    void Run() {
        Common::SetCurrentThreadName("spartanport:DrawRec2");
        current = this;
        FrameCapture::muted = true;
        while (true) {
            for (u32 spins = 0;; ++spins) {
                const u32 now = state.load(std::memory_order_acquire);
                if (now == Work || now == Quit) {
                    break;
                }
                if (spins < 4096) {
                    __builtin_ia32_pause();
                } else {
                    state.wait(now, std::memory_order_acquire);
                }
            }
            if (state.load(std::memory_order_acquire) == Quit) {
                return;
            }
            ResolveBlock(resolver, packets, stream, barriers);
            state.store(Done, std::memory_order_release);
            state.notify_one();
        }
    }
};

Rasterizer::Rasterizer(const Instance& instance_, Scheduler& scheduler_, Runtime& runtime_,
                       AmdGpu::Liverpool* liverpool_)
    : owned{std::make_unique<Owned>(instance_, scheduler_, runtime_, liverpool_, this)},
      last_display_buffer{owned->last_display_buffer},
      instance{instance_},
      scheduler{scheduler_},
      runtime{runtime_},
      page_manager{owned->page_manager},
      buffer_cache{owned->buffer_cache},
      texture_cache{owned->texture_cache},
      liverpool{liverpool_},
      memory{Core::Memory::Instance()},
      mapped_ranges{owned->mapped_ranges},
      mapped_ranges_mutex{owned->mapped_ranges_mutex},
      pipeline_cache{owned->pipeline_cache},
      draw_prep{owned->draw_prep},
      camera_motion{owned->camera_motion},
      scene_targets{owned->scene_targets},
      scene_started{owned->scene_started},
      read_scene_color{owned->read_scene_color},
      display_skip_draws{owned->display_skip_draws},
      prepass_start_buffers{owned->prepass_start_buffers},
      object_motion{owned->object_motion},
      in_display_pass{owned->in_display_pass},
      motion_blur_rule{owned->motion_blur_rule},
      upscaler{owned->upscaler},
      host_markers_enabled{EmulatorSettings.IsVkHostMarkersEnabled()},
      guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()},
      fault_process_pending{owned->fault_process_pending},
      pipe_synced{owned->pipe_synced},
      pending_writes{owned->pending_writes},
      pending_min{owned->pending_min},
      pending_max{owned->pending_max},
      pending_checks{owned->pending_checks},
      scene_debug_frame{owned->scene_debug_frame},
      constant_ring{owned->constant_ring},
      pipe_keepalive{owned->pipe_keepalive},
      draw_pipe{owned->draw_pipe} {
    // spartanport: SPARTAN_CPU_SAMPLER (spartanport_cpu_sampler.h).
    SpartanCpuSampler::StartFromEnv();
    // Before the rasterizer is bound: Liverpool enqueues buffers only once it sees it.
    draw_prep = std::make_unique<DrawPreparation>(pipeline_cache);
    scene_targets = std::make_unique<SceneTargets>(instance, scheduler, runtime, texture_cache);
    // Object motion first: it fixes the buffer addresses the motion shader variants embed.
    object_motion = std::make_unique<ObjectMotion>(instance, scheduler);
    camera_motion = std::make_unique<CameraMotion>(instance, scheduler, texture_cache, runtime);
    camera_motion->SetObjectMotion(object_motion.get());
    upscaler = std::make_unique<TemporalUpscaler>(instance, scheduler, texture_cache, runtime,
                                                  *camera_motion, *scene_targets);
    if (!EmulatorSettings.IsNullGPU()) {
        liverpool->BindRasterizer(this);
    }
    memory->SetRasterizer(this);

    GpuProfiler::Init(instance, scheduler);
    if (DrawPipeWanted()) {
        constant_ring = std::make_unique<ConstantRing>(instance, scheduler);
        draw_pipe = std::make_unique<DrawPipe>(&RunDrawPacket, &FlushBlock, this);
    }
    // spartanport: the arena mirror's ring (src/arena_hook.h, SPARTAN_ARENA_MIRROR=1): the pass
    // submit copies the engine's frame arenas into it; native draws bind from it.
    if (const char* mirror = std::getenv("SPARTAN_ARENA_MIRROR"); mirror && std::strcmp(mirror, "1") == 0 && !arena_mirror_buffer) {
        arena_mirror_buffer = std::make_unique<VideoCore::Buffer>(instance, 0, ArenaMirrorCapacity,
                                                                  VideoCore::MemoryType::Stream,
                                                                  "spartanport arena mirror");
        if (!arena_mirror_buffer->mapped_data.empty()) {
            SpartanArena::flush = [](void* owner, uint64_t offset, uint64_t size) {
                static_cast<VideoCore::Buffer*>(owner)->Flush(offset, size);
            };
            SpartanArena::flush_owner = arena_mirror_buffer.get();
            SpartanArena::ring_capacity = ArenaMirrorCapacity;
            SpartanArena::ring.store(arena_mirror_buffer->mapped_data.data(), std::memory_order_release);
            std::printf("Arena mirror: %llu MB ring\n", (unsigned long long)(ArenaMirrorCapacity >> 20));
        }
    }
    if (KeepPipeline()) {
        std::printf("Native renderer: material draws keep the pipeline already bound "
                    "(SPARTAN_NATIVE_KEEP_PIPELINE)\n");
    }
    // spartanport: a block stream ended early is stitched right before its commands.
    scheduler.SetBreakHook(&OnStreamBreak, this);
    // spartanport: this thread joins the texture binding helper before it changes image state.
    runtime.SetImageAccessHook(&JoinBindHelper, this);
    scheduler.SetSubmitCallback([this](Vulkan::SubmitInfo& info) {
        runtime.FlushBarriers();
        buffer_cache.SubmitPendingArenaBinds(info);
    });
}

Rasterizer::Rasterizer(Rasterizer& owner, ResolverTag)
    : owned{},
      last_display_buffer{owner.owned->last_display_buffer},
      instance{owner.instance},
      scheduler{owner.scheduler},
      runtime{owner.runtime},
      page_manager{owner.owned->page_manager},
      buffer_cache{owner.owned->buffer_cache},
      texture_cache{owner.owned->texture_cache},
      liverpool{owner.liverpool},
      memory{owner.memory},
      mapped_ranges{owner.owned->mapped_ranges},
      mapped_ranges_mutex{owner.owned->mapped_ranges_mutex},
      pipeline_cache{owner.owned->pipeline_cache},
      draw_prep{owner.owned->draw_prep},
      camera_motion{owner.owned->camera_motion},
      scene_targets{owner.owned->scene_targets},
      scene_started{owner.owned->scene_started},
      read_scene_color{owner.owned->read_scene_color},
      display_skip_draws{owner.owned->display_skip_draws},
      prepass_start_buffers{owner.owned->prepass_start_buffers},
      object_motion{owner.owned->object_motion},
      in_display_pass{owner.owned->in_display_pass},
      motion_blur_rule{owner.owned->motion_blur_rule},
      upscaler{owner.owned->upscaler},
      host_markers_enabled{owner.host_markers_enabled},
      guest_markers_enabled{owner.guest_markers_enabled},
      fault_process_pending{owner.owned->fault_process_pending},
      pipe_synced{owner.owned->pipe_synced},
      pending_writes{owner.owned->pending_writes},
      pending_min{owner.owned->pending_min},
      pending_max{owner.owned->pending_max},
      pending_checks{owner.owned->pending_checks},
      scene_debug_frame{owner.owned->scene_debug_frame},
      constant_ring{owner.owned->constant_ring},
      pipe_keepalive{owner.owned->pipe_keepalive},
      draw_pipe{owner.owned->draw_pipe} {}

Rasterizer::~Rasterizer() {
    // The draw recording thread uses this object's own members: it stops before they go.
    if (owned) {
        owned->draw_pipe.reset();
        // The arena mirror's ring goes with the device, not at static teardown, and only once no
        // pass submit is still copying into it.
        SpartanArena::Release();
        arena_mirror_buffer.reset();
    }
}


inline const AmdGpu::Regs& Rasterizer::Regs() const {
    return stage_regs ? *stage_regs : liverpool->regs;
}

inline AmdGpu::CbDbExtent Rasterizer::CbExtent(u32 index) const {
    return stage_regs ? pipe_cb_extent[index] : liverpool->last_cb_extent[index];
}

inline const AmdGpu::ComputeProgram& Rasterizer::CsRegs() const {
    return stage_cs ? *stage_cs : liverpool->GetCsRegs();
}

inline AmdGpu::CbDbExtent Rasterizer::DbExtent() const {
    return stage_regs ? pipe_db_extent : liverpool->last_db_extent;
}

namespace {
/// magic_enum::enum_contains, from a table: it scans every enumerator (per texture per draw).
bool IsKnownFormat(AmdGpu::DataFormat data_fmt, AmdGpu::NumberFormat num_fmt) {
    static const auto tables = [] {
        std::pair<std::array<bool, 256>, std::array<bool, 256>> t{};
        for (const auto value : magic_enum::enum_values<AmdGpu::DataFormat>()) {
            if (static_cast<u32>(value) < 256) {
                t.first[static_cast<u32>(value)] = true;
            }
        }
        for (const auto value : magic_enum::enum_values<AmdGpu::NumberFormat>()) {
            if (static_cast<u32>(value) < 256) {
                t.second[static_cast<u32>(value)] = true;
            }
        }
        return t;
    }();
    const u32 d = static_cast<u32>(data_fmt), n = static_cast<u32>(num_fmt);
    // spartanport: the pair must have a texture format too. A stale T# (Polaris reports: 9/7,
    // 10/7, 6/5) has two known values that no real texture combines; it reads as a null texture
    // here instead of stopping the game in SurfaceFormat when its image is created.
    return d < 256 && n < 256 && tables.first[d] && tables.second[n] &&
           LiverpoolToVK::TrySurfaceFormat(data_fmt, num_fmt) != vk::Format::eUndefined;
}
} // namespace

bool Rasterizer::FilterDraw() {
    const auto& regs = Regs();
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::EliminateFastClear) {
        // Clears the render target if FCE is launched before any draws
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::FmaskDecompress) {
        // TODO: check for a valid MRT1 to promote the draw to the resolve pass.
        LOG_TRACE(Render_Vulkan, "FMask decompression pass skipped");
        ScopedMarkerInsert("FmaskDecompress");
        // spartanport: skipping decompression must still apply a pending colour clear.
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Resolve) {
        LOG_TRACE(Render_Vulkan, "Resolve pass");
        Resolve();
        return false;
    }
    if (regs.primitive_type == AmdGpu::PrimitiveType::None) {
        LOG_TRACE(Render_Vulkan, "Primitive type 'None' skipped");
        ScopedMarkerInsert("PrimitiveTypeNone");
        return false;
    }

    const bool cb_disabled =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    const auto depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const auto stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    if (cb_disabled && (depth_copy || stencil_copy)) {
        // Games may disable color buffer and enable force depth/stencil dirty and valid to
        // do a copy from one depth-stencil surface to another, without a pixel shader.
        // We need to detect this case and perform the copy, otherwise it will have no effect.
        LOG_TRACE(Render_Vulkan, "Performing depth-stencil override copy");
        DepthStencilCopy(depth_copy, stencil_copy);
        return false;
    }

    return true;
}

template <typename... Parts>
VideoCore::ImageId Rasterizer::FindTargetMemoized(VideoCore::TextureCache::ImageDesc& desc,
                                                  LastTarget& last, auto&& make_desc,
                                                  const Parts&... parts) {
    static_assert((sizeof(Parts) + ...) <= 256, "target memo key too large");
    std::array<u8, 256> key{};
    u32 key_size = 0;
    const auto append = [&](const auto& part) {
        std::memcpy(key.data() + key_size, &part, sizeof(part));
        key_size += sizeof(part);
    };
    (append(parts), ...);
    const u64 generation = texture_cache.RegistryGeneration();
    const bool memo_enabled = !SpartanToggle::Disabled(SpartanToggle::TextureBindingMemo);
    if (memo_enabled && last.generation == generation && last.key_size == key_size &&
        std::memcmp(last.key.data(), key.data(), key_size) == 0) {
        texture_cache.MarkFound(last.image_id);
        return last.image_id;
    }
    const auto remember = [&](VideoCore::ImageId image_id) {
        last.key = key;
        last.key_size = key_size;
        last.generation = generation;
        last.image_id = image_id;
    };
    u64 hash = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < key_size; i += 8) {
        u64 word;
        std::memcpy(&word, key.data() + i, 8);
        hash = (hash ^ word) * 0x100000001B3ull;
        hash ^= hash >> 29;
    }
    auto& memo = target_memo[hash % target_memo.size()];
    if (memo.generation == generation && memo.key_size == key_size &&
        std::memcmp(memo.key.data(), key.data(), key_size) == 0 && memo_enabled) {
        desc = memo.desc;
        texture_cache.MarkFound(memo.image_id);
        remember(memo.image_id);
        return memo.image_id;
    }
    make_desc();
    const VideoCore::ImageId image_id = texture_cache.FindImage(desc);
    if (generation == texture_cache.RegistryGeneration()) {
        memo.key = key;
        memo.key_size = key_size;
        memo.generation = generation;
        memo.image_id = image_id;
        memo.desc = desc;
        remember(image_id);
    } else {
        last.generation = ~0ULL;
    }
    return image_id;
}

void Rasterizer::PrepareRenderState(const GraphicsPipeline* pipeline) {
    // Prefetch render targets to handle overlaps with bound textures (e.g. mipgen)
    const auto& key = pipeline->GetGraphicsKey();
    const u32 color_mask = UiColorMask(pipeline, upscaler->Enabled());
    const auto& regs = Regs();
    if (regs.color_control.degamma_enable) {
        LOG_WARNING(Render_Vulkan, "Color buffers require gamma correction");
    }

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    for (s32 cb = 0; cb < std::bit_width(key.mrt_mask); ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        const auto& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (skip_cb_binding || !col_buf || !target_mask || (color_mask & (1 << cb)) == 0) {
            image_id = {};
            continue;
        }
        const auto& hint = CbExtent(cb);
        const u32 tag = 1;
        image_id = BindImage(FindTargetMemoized(
            desc, last_targets[cb], [&] { std::construct_at(&desc, col_buf, hint); }, tag,
            col_buf, hint));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    }

    if (GetEffectiveDepthStencilState(regs).needs_attachment) {
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& hint = DbExtent();
        auto& [image_id, desc] = db_desc;
        const u32 tag = 2;
        image_id = BindImage(FindTargetMemoized(
            desc, last_targets[AmdGpu::NUM_COLOR_BUFFERS],
            [&] {
                std::construct_at(&desc, regs.depth_buffer, regs.depth_view, regs.depth_control,
                                  htile_address, hint);
            },
            tag, regs.depth_buffer, regs.depth_view, regs.depth_control, htile_address, hint));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    } else {
        db_desc.first = {};
    }
    if (upscaler->Enabled()) {
        upscaler->FillSceneEdge(db_desc.first);
    }
    // spartanport: the G-buffer pass (5+ color targets) holds the scene depth, and its constants the
    // main camera (shadow passes bind the same layout with the light's camera).
    gbuffer_draw = camera_motion->Enabled() && std::popcount(key.mrt_mask) >= 5 && db_desc.first;
    if (gbuffer_draw) {
        camera_motion->OnGBufferPass(db_desc.first);
    }
    scan_camera = false;
    prepass_depth = {};
    if (upscaler->SceneTaa()) {
        // spartanport (God of War III): the depth pre-pass: no colour target and a screen-sized depth
        // (not the square shadow maps). Its depth is the scene depth, its vertex constants hold the
        // main camera as a view-projection matrix (BindBuffers looks for it by content).
        if (camera_motion->Enabled() && db_desc.first) {
            bool no_color = true;
            for (s32 cb = 0; cb < std::bit_width(key.mrt_mask); ++cb) {
                no_color &= !cb_descs[cb].first;
            }
            const auto& depth = texture_cache.GetImage(db_desc.first);
            const u32 depth_w = depth.info.size.width, depth_h = depth.info.size.height;
            static u32 logged = 0;
            if (no_color && depth_w >= 1000 && logged < 12 && regs.num_indices > 6) {
                ++logged; // once: what the depth-only draws look like (last_run.log)
                std::printf("Camera motion: depth-only draw %u: depth %ux%u indices %u mrt %x\n",
                            logged, depth_w, depth_h, u32(regs.num_indices), u32(key.mrt_mask));
            }
            if (no_color && CameraVp::SceneSized(depth_w, depth_h, SpartanSettings::PictureSize())) {
                const auto& vp = regs.viewports[0];
                const auto& vp_ctl = regs.viewport_control;
                static u32 depth_range_logs = 0;
                if (depth_range_logs < 3 && depth_range_logs++ >= 0) {
                    std::printf("Camera motion: depth range scale %g offset %g (scale enable %u)\n",
                                vp.zscale, vp.zoffset, u32(vp_ctl.zscale_enable));
                }
                scan_camera = camera_motion->OnScenePrepass(
                    db_desc.first, {vp_ctl.xscale_enable ? vp.xscale : 1.0f,
                                    vp_ctl.yscale_enable ? vp.yscale : 1.0f,
                                    vp_ctl.xoffset_enable ? vp.xoffset : 0.0f,
                                    vp_ctl.yoffset_enable ? vp.yoffset : 0.0f},
                    {vp_ctl.zscale_enable ? vp.zscale : 1.0f,
                     vp_ctl.zoffset_enable ? vp.zoffset : 0.0f});
                scan_size = {depth_w, depth_h};
                scene_depth_address = regs.depth_buffer.DepthAddress();
                if (camera_motion->TakeSceneStart() && upscaler->Enabled()) {
                    // One jitter per scene, for its draws, the motion shader and the TAA pass alike.
                    upscaler->OnSceneStart();
                    camera_motion->SetJitter(upscaler->Jitter());
                }
            }
        }
    } else {
        // SpartanPort has no G-buffer: its depth pre-pass (no color target bound, its color slot may be
        // declared; depth written at the render size; shadow cascades are square) binds the
        // camera's view-projection in vertex slot 1.
        bool color_bound = false;
        for (s32 cb = 0; cb < std::bit_width(key.mrt_mask); ++cb) {
            color_bound |= bool(cb_descs[cb].first);
        }
        if (camera_motion->Enabled() && !color_bound && db_desc.first &&
            regs.depth_control.depth_write_enable) {
            const auto& depth = texture_cache.GetImage(db_desc.first);
            if (depth.info.size.width > depth.info.size.height ||
                CameraVp::SceneSized(depth.info.size.width, depth.info.size.height,
                                     SpartanSettings::PictureSize())) { // a portrait picture
                if (upscaler->StartsAtPrepass() && !upscaler->SceneOpen()) {
                    StartFrame({});
                    prepass_start_buffers = 0;
                }
                prepass_depth = db_desc.first;
                // the material pass draws with this depth (FSR 3.1 native HUD's texture detail)
                scene_depth_address = regs.depth_buffer.DepthAddress();
            }
        }
    }
    if (upscaler->Enabled() && cb_descs[0].first) {
        upscaler->OnColorTarget(cb_descs[0].first);
    }
    // spartanport: scene color: a full-size RGBA16F target drawn with the scene depth.
    if (upscaler->Enabled() && JitteredDepth(db_desc.first) &&
        cb_descs[0].first && std::popcount(key.mrt_mask) <= 2) {
        const auto& color = texture_cache.GetImage(cb_descs[0].first);
        const auto& depth = texture_cache.GetImage(db_desc.first);
        if (color.info.pixel_format == vk::Format::eR16G16B16A16Sfloat &&
            color.info.size.width == depth.info.size.width &&
            color.info.size.height == depth.info.size.height) {
            upscaler->OnSceneColor(cb_descs[0].first);
            // Blended geometry without depth writes, including single quads: transparents and
            // effects start. Blended layers writing depth (decals, wet/blood ground) are
            // surfaces and stay in the history.
            if (regs.blend_control[0].enable && !regs.color_buffers[0].info.blend_bypass &&
                !regs.depth_control.depth_write_enable) {
                upscaler->OnBlendedSceneDraw();
            }
        }
    }
}

bool Rasterizer::JitteredDepth(VideoCore::ImageId depth) {
    if (upscaler->SceneTaa()) {
        return depth && upscaler->JitterDepth(depth); // the scene TAA's own rule
    }
    const auto scene = camera_motion->Depth();
    if (!depth || !scene) {
        return false;
    }
    if (depth == scene) {
        return true;
    }
    // SpartanPort draws its characters and effects with a second scene-size depth target (passes
    // #41-#43 of frame_20261024-233122_3.txt): unjittered, FSR would shift them every frame.
    if (!camera_motion->PrepassCamera() || !upscaler->SceneOpen()) {
        return false;
    }
    const auto& a = texture_cache.GetImage(depth);
    const auto& b = texture_cache.GetImage(scene);
    return a.info.size.width == b.info.size.width && a.info.size.height == b.info.size.height &&
           a.info.pixel_format == b.info.pixel_format;
}

static std::pair<u32, u32> GetDrawOffsets(
    const AmdGpu::Regs& regs, const Shader::Info& info,
    const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader) {
    u32 vertex_offset = regs.index_offset;
    u32 instance_offset = 0;
    if (fetch_shader) {
        if (vertex_offset == 0 && fetch_shader->vertex_offset_sgpr != -1) {
            vertex_offset = info.UserData()[fetch_shader->vertex_offset_sgpr];
        }
        if (fetch_shader->instance_offset_sgpr != -1) {
            instance_offset = info.UserData()[fetch_shader->instance_offset_sgpr];
        }
    }
    return {vertex_offset, instance_offset};
}

void Rasterizer::EliminateFastClear() {
    auto& col_buf = Regs().color_buffers[0];
    if (!col_buf || !col_buf.info.fast_clear) {
        return;
    }
    VideoCore::TextureCache::ImageDesc desc(col_buf, CbExtent(0));
    const auto image_id = texture_cache.FindImage(desc);
    const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
    if (!texture_cache.IsMetaCleared(col_buf.CmaskAddress(), col_buf.view.slice_start)) {
        return;
    }
    for (u32 slice = col_buf.view.slice_start; slice <= col_buf.view.slice_max; ++slice) {
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);
    }
    auto& image = texture_cache.GetImage(image_id);
    const auto clear_value = LiverpoolToVK::ColorBufferClearValue(col_buf);

    ScopeMarkerBegin(fmt::format("EliminateFastClear:MRT={:#x}:M={:#x}", col_buf.Address(),
                                 col_buf.CmaskAddress()));
    runtime.ClearImage(&image, desc.view_info.range, clear_value);
    ScopeMarkerEnd();
}

// spartanport: two-stage draw pipeline (vk_draw_pipe.h). Packet layout, 8-byte aligned parts:
// DrawPacket, u16 block indices, u32 block words (RegDirty::BlockWords each), then per stage a
// PacketStage with its user data and flattened user data, then (verification) the full file.
namespace {
enum class PacketKind : u32 { Draw, Task, Dispatch, Special, Indirect, IndirectDispatch, Native };
static std::array<u64, 9> block_cuts{}; ///< DIAG
struct TaskPacket {
    PacketKind kind;
    u32 size;
    Rasterizer::OrderedTask task;
};
struct DrawPacket {
    PacketKind kind;
    const Pipeline* pipeline;
    const PreparedDraw* prepared;
    u32 index_offset;
    u8 is_indexed;
    u8 regs_reset;
    u16 num_blocks;
    u32 num_stages;
    u32 verify;
    std::array<AmdGpu::CbDbExtent, AmdGpu::NUM_COLOR_BUFFERS> cb_extent;
    AmdGpu::CbDbExtent db_extent;
    u64 ring_end; ///< constant ring position after this packet's copies
    u8 sharps_final; ///< Rasterizer::VertexTableSettled held when the packet was built
    const char* where; ///< an emulated draw: why it is (Rasterizer::post_where, post_why)
    const char* why;
};
struct PacketStage {
    const Shader::Info* info;
    VAddr pgm_base;
    u32 ud_size;
    u32 flat_size;
    u32 num_ring;
    u32 pad;
};
constexpr u32 AlignPacket(u32 size) {
    return (size + 7) & ~7u;
}
u32 VerifyInterval() {
    static const u32 interval = [] {
        const char* env = std::getenv("SPARTAN_PIPE_VERIFY");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 0u;
    }();
    return interval;
}
} // namespace

bool Rasterizer::DrawPipeWanted() {
    const char* env = std::getenv("SPARTAN_DRAW_PIPE");
    if (env && env[0]) {
        return env[0] == '1';
    }
    // Stage B spins while draws flow. Measured ahead with 16 threads (+19%) and with 4 cores /
    // 8 threads (taskset, Steam Deck-like: +18%).
    // The native renderer draws on stage B only: with it, on for every processor.
    return SpartanRenderer::Wanted() || SpartanThreads::Available() >= 8;
}

bool Rasterizer::UseDrawPipe() const {
    return draw_pipe && !host_markers_enabled && !SpartanToggle::Disabled(SpartanToggle::DrawPipeline);
}

bool Rasterizer::OnStageA() const {
#ifdef _WIN32
    // spartanport (Windows): libc++ compares std::thread::id through winpthreads' pthread_equal,
    // which asks the kernel (GetThreadId) for both threads: two system calls per check, many
    // per draw. The numeric thread id comes from the TEB.
    return static_cast<u32>(gettid()) == liverpool->GetGpuCommandProcessorThreadId();
#else
    return std::this_thread::get_id() == liverpool->GetGpuCommandProcessorThread();
#endif
}

namespace {
/// Stage A: cycles waited per drain site (SPARTAN_FRAME_STATS), keyed by function name and line.
std::unordered_map<const char*, std::unordered_map<u32, u64>> drain_sites;
} // namespace

void Rasterizer::DrainDrawPipe(u32 reason, u32 line, const char* function) {
    if (!draw_pipe || !OnStageA()) {
        return;
    }
    static const bool stats = std::getenv("SPARTAN_FRAME_STATS") != nullptr;
    if (!stats) {
        draw_pipe->Drain(reason);
        return;
    }
    const u64 before = draw_pipe->drain_cycles;
    draw_pipe->Drain(reason);
    if (const u64 waited = draw_pipe->drain_cycles - before) {
        drain_sites[function][line] += waited;
    }
}

bool Rasterizer::DeferFrameWait(u64 tick) {
    if (!DrawPipe::OnStageB() && !(UseDrawPipe() && OnStageA() && draw_pipe->Idle())) {
        return false;
    }
    frame_wait_tick = tick;
    return true;
}

bool Rasterizer::IsGpuSideThread() const {
    return OnStageA() || DrawPipe::OnStageB();
}

bool Rasterizer::IsGpuSideThreadId(u32 tid) const {
    // The userfaultfd thread handles the fault while the faulting thread waits: without locks
    // only if that thread owns the caches. The GPU command thread does not while the draw
    // recording thread may be running, so its faults take the locked path of guest threads.
    if (draw_pipe) {
        return tid == draw_pipe->StageBThreadId();
    }
    return tid == liverpool->GetGpuCommandProcessorThreadId();
}

void Rasterizer::NotePendingGpuWrite(VAddr address, u64 size) {
    if (!draw_pipe || !size) {
        return;
    }
    // Draws write the same buffers over and over: an entry for the range only moves on.
    const u64 position = draw_pipe->Head();
    const VAddr end = address + size;
    for (auto& write : pending_writes) {
        if (address <= write.end && write.begin <= end) {
            write.begin = std::min(write.begin, address);
            write.end = std::max(write.end, end);
            write.position = position;
            pending_min = std::min(pending_min, address);
            pending_max = std::max(pending_max, end);
            return;
        }
    }
    pending_writes.push_back({address, end, position});
    pending_min = std::min(pending_min, address);
    pending_max = std::max(pending_max, end);
}

bool Rasterizer::PendingWriteOverlaps(VAddr address, u64 size) {
    if (pending_writes.empty() || address >= pending_max || address + size <= pending_min) {
        return false;
    }
    // Now and then drop entries whose writes the recording thread has done: the bounds shrink.
    if ((++pending_checks & 63) == 0) {
        std::erase_if(pending_writes, [&](const PendingWrite& write) {
            return draw_pipe->Reached(write.position);
        });
        pending_min = ~VAddr{0};
        pending_max = 0;
        for (const auto& write : pending_writes) {
            pending_min = std::min(pending_min, write.begin);
            pending_max = std::max(pending_max, write.end);
        }
    }
    const VAddr end = address + size;
    for (const auto& write : pending_writes) {
        if (address < write.end && write.begin < end && !draw_pipe->Reached(write.position)) {
            return true;
        }
    }
    return false;
}

bool Rasterizer::VertexTableSettled(const GraphicsPipeline& pipeline, const PreparedDraw& prepared) {
    // The same conditions as the V# check in TryPreparedPipeline: without it nothing was checked.
    const auto& fetch = pipeline.GetFetchShader();
    if (!fetch || !prepared.vertex.valid || fetch->attributes.size() != prepared.vertex.count) {
        return false;
    }
    const auto ud = pipeline.GetStage(Shader::SwStage::Vertex).UserData();
    SpartanVertexTable::Span span;
    for (const auto& attribute : fetch->attributes) {
        const u32 ptr = attribute.sgpr_base;
        // V#s in user data itself travel in the packet; a short pair reads as empty.
        if (ptr == Shader::IR::NumScalarRegs || ptr >= ud.size() || ud.size() - ptr < 2) {
            continue;
        }
        u64 pointer;
        std::memcpy(&pointer, &ud[ptr], sizeof(pointer));
        span.Add(pointer, attribute.dword_offset);
    }
    return span.Empty() || !PendingWriteOverlaps(span.begin, span.end - span.begin);
}

// spartanport: the game's depth of field is switched off in the settings; the composite's constants
// are then changed on their way to the GPU (spartanport_depth_of_field.h).
static bool DepthOfFieldOff() {
    return !SpartanSettings::Get().depth_of_field.load(std::memory_order_relaxed);
}

/// `constants`: the composite's constant buffer, 80 bytes, a copy that is safe to change.
static bool DisableDepthOfField(void* constants) {
    float words[SpartanDepthOfField::ConstantWords];
    std::memcpy(words, constants, sizeof(words));
    if (!SpartanDepthOfField::Disable(words)) {
        return false;
    }
    std::memcpy(constants, words, sizeof(words));
    static bool logged = false;
    if (!std::exchange(logged, true)) {
        std::printf("Depth of field: off, the composite's constants set to in focus\n");
    }
    return true;
}

void Rasterizer::CollectRingBindings(const Shader::Info& stage, const PreparedDraw* prepared,
                           boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>& out,
                           bool large, RingMiss* misses) {
    const PreparedStage* prepared_stage = nullptr;
    if (prepared && !SpartanToggle::Disabled(SpartanToggle::PreparedResources)) {
        for (u32 i = 0; i < prepared->num_stages; ++i) {
            const auto& candidate = prepared->stages[i];
            if (&candidate.program->info == &stage &&
                candidate.num_buffers == stage.buffers.size()) {
                prepared_stage = &candidate;
                break;
            }
        }
    }
    const u64 alignment = std::max<u64>(instance.StorageMinAlignment(),
                                        instance.UniformMinAlignment());
    const auto miss = [misses](u32 index, const char* why, VAddr address, u64 size, bool null_sharp = false) {
        if (misses && index < Shader::NUM_BUFFERS) {
            misses[index] = {why, address, size, null_sharp};
        }
    };
    // Draws of one memory epoch that bind the same buffer (most of the bytes repeat) share one
    // copy; an epoch's bytes cannot change, so nothing is read again.
    struct SharedCopy {
        VAddr address;
        u64 size, epoch, readbacks, end;
        u32 offset;
    };
    static std::array<SharedCopy, 256> shared{}; // stage A only
    const auto copy = [&](u32 index, const void* source, VAddr address, u64 size) {
        SharedCopy* reuse = nullptr;
        if (!source && !SpartanDepthOfField::IsComposite(stage.pgm_hash, index, size)) {
            reuse = &shared[(address >> 4 ^ size) * 0x9e3779b97f4a7c15ull >> 56];
            if (reuse->address == address && reuse->size == size &&
                reuse->epoch == liverpool->memory_epoch &&
                reuse->readbacks == texture_cache.ReadbackGeneration() &&
                constant_ring->Position() - reuse->end < ConstantRing::Capacity / 32) {
                out.push_back({index, static_cast<u32>(size), reuse->offset, address});
                return;
            }
        }
        const auto offset = constant_ring->Allocate(size, alignment);
        if (!offset) {
            miss(index, "ring full", address, size);
            return;
        }
        u8* dst = constant_ring->Data(*offset);
        if (source) {
            std::memcpy(dst, source, size);
        } else {
            if (SpartanStats::enabled) {
                texture_cache.NoteReadbackTouch(address, size, "constant buffer copied into the ring",
                                                "CollectRingBindings");
            }
            // spartanport: the backing view does not fault on pages a pending image readback
            // protects, so wait here as the fault did. Stage B is drained first: the wait can
            // flush the command buffer it records into. Stage B can also publish a readback (and
            // retire it) while the copy runs, which the fault caught; a new readback generation
            // after the copy means that may have happened, so stage B is drained and the copy
            // made again. Readbacks are published once per end-of-pipe or release event (stage B,
            // compute queues), far apart next to a copy of a few KiB, so a retry ends the loop.
            for (bool drain = false;; drain = true) {
                const u64 generation = texture_cache.ReadbackGeneration();
                if (drain || texture_cache.ReadbackBlocksRead(address, size)) {
                    DrainDrawPipe();
                    texture_cache.ResolveReadbacks(address, size, true,
                                                   VideoCore::ReadbackSource::CpuRead);
                }
                memory->CopySparseMemory(address, dst, size);
                if (texture_cache.ReadbackGeneration() == generation) {
                    break;
                }
            }
        }
        if (SpartanDepthOfField::IsComposite(stage.pgm_hash, index, size) && DepthOfFieldOff()) {
            DisableDepthOfField(dst);
        }
        constant_ring->Flush(*offset, size);
        if (reuse) {
            *reuse = {address, size, liverpool->memory_epoch, texture_cache.ReadbackGeneration(),
                      constant_ring->Position(), static_cast<u32>(*offset)};
        }
        out.push_back({index, static_cast<u32>(size), *offset, address});
    };
    for (u32 index = 0; index < stage.buffers.size(); ++index) {
        const auto& desc = stage.buffers[index];
        miss(index, nullptr, 0, 0);
        if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::Flatbuf &&
                !stage.flattened_ud_buf.empty()) {
                copy(index, stage.flattened_ud_buf.data(), 0,
                     stage.flattened_ud_buf.size() * sizeof(u32));
            }
            continue;
        }
        const auto vsharp = prepared_stage ? prepared_stage->buffer_sharps[index]
                                           : desc.GetSharp(stage);
        const VAddr address = vsharp.base_address;
        if (address == 0 || vsharp.GetSize() == 0) {
            miss(index, "null V#", address, vsharp.GetSize(), true);
            continue;
        }
        const u64 size = memory->ClampRangeSize(address, vsharp.GetSize());
        if (desc.is_written) {
            NotePendingGpuWrite(address, size);
            miss(index, "written by the shader", address, size);
            continue;
        }
        // The stream path of BufferCache::ObtainBuffer, taken here: small, read-only, not
        // written by the GPU (now or by work still queued for the recording thread). `large`:
        // up to 1 MiB, the bytes the CPU left there for this draw.
        const char* why = size == 0 ? "unmapped"
                          : size > (large ? 1_MB : VideoCore::BufferCache::STREAM_THRESHOLD) ? "large"
                          : buffer_cache.IsRegionGpuModified(address, size) ? "written by the GPU"
                          : PendingWriteOverlaps(address, size) ? "a GPU write queued for stage B"
                                                                : nullptr;
        if (why) {
            miss(index, why, address, size);
            continue;
        }
        copy(index, nullptr, address, size);
    }
}

namespace {
// NativeMesh::kind, over SPARTAN_NATIVE_MATERIAL: a draw outside the engine's mesh calls
// (SPARTAN_NATIVE_FULLSCREEN, SPARTAN_NATIVE_INDEXED): DrawRecord's order of targets and upscaler
// hooks, no pass continuation, optional depth target.
constexpr u32 NativeUnmarkedBit = 0x400;
// Over NativeUnmarkedBit: a non-indexed draw (cmd.draw, no index buffer).
constexpr u32 NativeNoIndexBit = 0x800;
// NativeMesh::kind: a checked draw, which the emulation draws again right after (SPARTAN_NATIVE_VERIFY).
constexpr u32 NativeVerifyBit = 0x100;

// An engine material whose buffers the CPU wrote but that are too large for the ring's stream
// threshold (its bones) is copied into the ring on stage A, as they are at the draw, and drawn
// natively. SPARTAN_NATIVE_BONES=0 turns it off: such a material stays emulated.
bool NativeBones() {
    static const bool on = [] {
        const char* v = std::getenv("SPARTAN_NATIVE_BONES");
        return !(v && v[0] == '0');
    }();
    return on;
}

// An engine material after this frame's upscale draws natively, as an unmarked draw does.
// SPARTAN_NATIVE_AFTER_UPSCALE=0: it stays emulated.
bool NativeAfterUpscale() {
    static const bool on = [] {
        const char* v = std::getenv("SPARTAN_NATIVE_AFTER_UPSCALE");
        return !(v && v[0] == '0');
    }();
    return on;
}

bool FirstSeen(u64 key);
} // namespace

bool Rasterizer::PostDraw(const Pipeline* pipeline, const PreparedDraw* used_prepared,
                          bool is_indexed, u32 index_offset, const AmdGpu::ComputeProgram* cs,
                          const IndirectDraw* indirect, const NativeMesh* native) {
    const bool profile_a = SpartanStageProfile::Enabled();
    if (profile_a) {
        // A native draw comes from Draw, whose lap is running: its work there is charged, not dropped.
        if (native) {
            stage_a_laps.Lap(SpartanStageProfile::ANative, __rdtsc());
        } else {
            stage_a_laps.Start(__rdtsc());
        }
    }
    auto& dirty = liverpool->pipe_dirty;
    if (!pipe_synced) {
        // Stage B has not run yet: its register copy starts as this one.
        pipe_regs = liverpool->regs;
        pipe_regs_written.Mark(0, AmdGpu::Regs::NumRegs);
        dirty.Clear();
        pipe_synced = true;
    }
    std::array<u16, AmdGpu::RegDirty::NumBlocks> blocks;
    u32 num_blocks = 0;
    // spartanport: sparse word iteration also works on libc++ without private bitset APIs.
    dirty.ForEach([&](u32 block) { blocks[num_blocks++] = static_cast<u16>(block); });
    const bool material = native && (native->kind & 0xff) == SPARTAN_NATIVE_MATERIAL;
    const auto stages = pipeline && (!native || material) ? pipeline->GetStages()
                                                          : std::span<const Shader::Info* const>{};
    // Constants: copied here into the ring, the recording thread only binds them.
    thread_local std::array<boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>,
                            Shader::MaxStageTypes>
        rings;
    // An engine material (not an unmarked draw): why each buffer stayed out of the ring.
    const bool engine_material = material && !(native->kind & NativeUnmarkedBit);
    const bool bones = engine_material && NativeBones();
    thread_local std::array<std::array<RingMiss, Shader::NUM_BUFFERS>, Shader::MaxStageTypes> ring_misses;
    u32 num_stages = 0;
    u32 size = sizeof(DrawPacket) + AlignPacket(num_blocks * sizeof(u16)) +
               num_blocks * AmdGpu::RegDirty::BlockWords * sizeof(u32);
    for (const auto* stage : stages) {
        if (stage) {
            auto& ring = rings[num_stages];
            ring.clear();
            if (constant_ring && !SpartanToggle::Disabled(SpartanToggle::ConstantRing)) {
                CollectRingBindings(*stage, used_prepared, ring, bones, // sets every buffer's miss
                                    engine_material ? ring_misses[num_stages].data() : nullptr);
            } else if (engine_material) {
                std::fill_n(ring_misses[num_stages].begin(), stage->buffers.size(),
                            RingMiss{"constant ring off", 0, 0, false});
            }
            ++num_stages;
            size += sizeof(PacketStage) +
                    AlignPacket(u32(stage->user_data.size() + stage->flattened_ud_buf.size()) *
                                sizeof(u32)) +
                    u32(ring.size() * sizeof(RingBinding));
        }
    }
    if (profile_a) {
        stage_a_laps.Lap(SpartanStageProfile::ARing, __rdtsc());
    }
    // An unmarked draw binds what is not in the ring from the buffer cache, as the emulation does.
    // An engine material stays emulated: bound on stage B, a buffer not copied here (large,
    // written by the GPU, a write pending) would be read later than the draw. A null V# has no
    // bytes to be late: BindMaterial binds a null descriptor, as BindBuffers does.
    // A CPU-written one is copied here, as large as 1 MiB (SPARTAN_NATIVE_BONES=0: not)
    // (CollectRingBindings); any other reason keeps the draw emulated.
    const char* where = std::exchange(post_where, nullptr);
    const char* why = std::exchange(post_why, nullptr);
    if (engine_material) {
        u32 index = 0;
        for (const auto* stage : stages) {
            if (!stage) {
                continue;
            }
            const auto& misses = ring_misses[index];
            const auto& ring = rings[index++];
            for (u32 b = 0; b < stage->buffers.size() && native; ++b) {
                if (stage->buffers[b].IsSpecial() ||
                    std::ranges::any_of(ring, [b](const RingBinding& r) { return r.index == b; })) {
                    continue;
                }
                const RingMiss& miss = misses[b];
                if (miss.null_sharp) {
                    continue;
                }
                native = nullptr; // the emulation binds it from the buffer cache
                where = "engine material";
                why = "buffer not in the constant ring";
                // Once per shader, buffer and reason: what kept it out, its size, and who wrote it
                // last (the buffer cache's page state: GPU-modified, or modified by the CPU since
                // its last upload).
                if (FirstSeen(((stage->pgm_hash ^ u64(b) << 56) * 0x9e3779b97f4a7c15ull ^
                               reinterpret_cast<uintptr_t>(miss.why)) | 1)) {
                    const bool mapped = miss.address != 0 && miss.size != 0;
                    std::printf("Native renderer: an engine material stays emulated: shader %016llx "
                                "buffer %u %#llx, %llu bytes: %s (GPU-modified %s, CPU-modified %s, "
                                "GPU write queued %s)%s\n",
                                (unsigned long long)stage->pgm_hash, b, (unsigned long long)miss.address,
                                (unsigned long long)miss.size, miss.why ? miss.why : "unknown",
                                mapped && buffer_cache.IsRegionGpuModified(miss.address, miss.size) ? "yes" : "no",
                                mapped && buffer_cache.IsRegionCpuModified(miss.address, miss.size) ? "yes" : "no",
                                mapped && PendingWriteOverlaps(miss.address, miss.size) ? "yes" : "no",
                                bones ? "" : "; SPARTAN_NATIVE_BONES=0 keeps it emulated");
                }
            }
        }
    }
    if (cs) {
        size += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    if (indirect) {
        size += AlignPacket(sizeof(IndirectDraw));
    }
    if (native) {
        size += AlignPacket(sizeof(NativeMesh));
    }
    const u32 interval = VerifyInterval();
    const bool verify = interval && (draw_pipe->packets % interval) == 0;
    if (verify) {
        size += sizeof(AmdGpu::Regs);
    }

    u8* out = draw_pipe->Begin(size);
    u8* const start = out;
    auto& packet = *reinterpret_cast<DrawPacket*>(out);
    packet.kind = cs         ? (indirect ? PacketKind::IndirectDispatch : PacketKind::Dispatch)
                  : indirect ? PacketKind::Indirect
                  : native   ? PacketKind::Native
                  : pipeline ? PacketKind::Draw
                             : PacketKind::Special;
    packet.pipeline = pipeline;
    packet.prepared = used_prepared;
    packet.index_offset = index_offset;
    packet.is_indexed = is_indexed;
    packet.regs_reset = dirty.reset;
    packet.num_blocks = static_cast<u16>(num_blocks);
    packet.num_stages = num_stages;
    packet.verify = verify;
    packet.cb_extent = liverpool->last_cb_extent;
    packet.db_extent = liverpool->last_db_extent;
    packet.ring_end = constant_ring ? constant_ring->Position() : 0;
    packet.where = where;
    packet.why = why;
    // Bit set: on (off by default, as the TAA techniques).
    packet.sharps_final = packet.kind == PacketKind::Draw && used_prepared &&
                          SpartanToggle::Disabled(SpartanToggle::SharpsCheckedOnce) &&
                          VertexTableSettled(*static_cast<const GraphicsPipeline*>(pipeline),
                                             *used_prepared);
    out += sizeof(DrawPacket);
    std::memcpy(out, blocks.data(), num_blocks * sizeof(u16));
    out += AlignPacket(num_blocks * sizeof(u16));
    for (u32 i = 0; i < num_blocks; ++i) {
        std::memcpy(out,
                    liverpool->regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords,
                    AmdGpu::RegDirty::BlockWords * sizeof(u32));
        out += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
    u32 stage_index = 0;
    for (const auto* stage : stages) {
        if (!stage) {
            continue;
        }
        const auto& ring = rings[stage_index++];
        auto& header = *reinterpret_cast<PacketStage*>(out);
        header = {stage,
                  stage->pgm_base,
                  static_cast<u32>(stage->user_data.size()),
                  static_cast<u32>(stage->flattened_ud_buf.size()),
                  static_cast<u32>(ring.size()),
                  0};
        out += sizeof(PacketStage);
        std::memcpy(out, ring.data(), ring.size() * sizeof(RingBinding));
        out += ring.size() * sizeof(RingBinding);
        std::memcpy(out, stage->user_data.data(), stage->user_data.size_bytes());
        std::memcpy(out + stage->user_data.size_bytes(), stage->flattened_ud_buf.data(),
                    stage->flattened_ud_buf.size() * sizeof(u32));
        out += AlignPacket(u32(stage->user_data.size() + stage->flattened_ud_buf.size()) *
                           sizeof(u32));
    }
    if (cs) {
        std::memcpy(out, cs, sizeof(AmdGpu::ComputeProgram));
        out += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    if (indirect) {
        std::memcpy(out, indirect, sizeof(IndirectDraw));
        out += AlignPacket(sizeof(IndirectDraw));
    }
    if (native) {
        static_assert(offsetof(NativeMesh, inputs) + sizeof(NativeMesh::inputs) == sizeof(NativeMesh));
        std::memcpy(out, native, offsetof(NativeMesh, inputs) + native->num_inputs * sizeof(AmdGpu::Buffer));
        out += AlignPacket(sizeof(NativeMesh));
    }
    if (verify) {
        std::memcpy(out, &liverpool->regs, sizeof(AmdGpu::Regs));
        out += sizeof(AmdGpu::Regs);
    }
    dirty.Clear();
    draw_pipe->Commit(static_cast<u32>(out - start));
    if (profile_a) {
        stage_a_laps.Lap(SpartanStageProfile::APacket, __rdtsc());
        ++stage_a_profile.draws;
    }
    PrintPipeStats();
    return native != nullptr;
}

void Rasterizer::RetireSubmission() {
    if (!draw_pipe || !OnStageA()) {
        return;
    }
    // A few at a time: each hand-over takes a lock the idle-priority workers share.
    constexpr size_t KeptBatch = 32;
    while (pipe_keepalive.size() > KeptBatch && draw_pipe->Reached(pipe_keepalive.front().first)) {
        draw_prep->Discard(std::move(pipe_keepalive.front().second));
        pipe_keepalive.pop_front();
    }
    if (!draw_pipe->Idle()) {
        pipe_keepalive.emplace_back(draw_pipe->Head(), draw_prep->KeepCurrent());
    }
}

bool Rasterizer::RunInOrder(OrderedTask task, const void* data, u32 size, u64 toggle) {
    if (!UseDrawPipe() || SpartanToggle::Disabled(toggle)) {
        DrainDrawPipe(DrawPipe::ReasonRasterizer);
        task(*this, static_cast<const u8*>(data));
        return false;
    }
    const u32 total = sizeof(TaskPacket) + AlignPacket(size);
    u8* out = draw_pipe->Begin(total);
    *reinterpret_cast<TaskPacket*>(out) = {PacketKind::Task, size, task};
    std::memcpy(out + sizeof(TaskPacket), data, size);
    draw_pipe->Commit(total);
    return true;
}

void Rasterizer::QueueFlip(std::function<void()> flip) {
    u64 id;
    {
        std::scoped_lock lock{flips_mutex};
        id = ++last_flip;
        flips.push_back({id, liverpool->frames_done, std::move(flip)});
        ++num_flips;
    }
    liverpool->SendOrderedCommand([this, id] {
        RunInOrder([](Rasterizer& self,
                      const u8* data) { self.RunFlips(*reinterpret_cast<const u64*>(data)); },
                   &id, sizeof(id));
    });
}

void Rasterizer::RunFlips(u64 id) {
    while (true) {
        std::function<void()> run;
        {
            std::scoped_lock lock{flips_mutex};
            if (flips.empty() || (flips.front().id > id &&
                                  flips.front().frame > liverpool->frames_closed.load(std::memory_order_acquire))) {
                return;
            }
            run = std::move(flips.front().run);
            flips.pop_front();
            --num_flips;
        }
        run();
    }
}

// The registers UpdateDynamicState reads, word by word: `viewport`, UpdateViewportScissorState's, and
// `rest`, the other functions'. Without primitive_type, which DynamicInputs compares itself. A
// register the Update*State functions start to read has to be added here (SPARTAN_PIPE_VERIFY
// reports one left out).
struct DynamicStateWords {
    AmdGpu::RegWrites viewport, rest;
    explicit DynamicStateWords(const AmdGpu::Regs& regs) {
        const auto mark = [&](AmdGpu::RegWrites& words, const auto&... fields) {
            (words.MarkField(regs, fields), ...);
        };
        mark(viewport, regs.screen_scissor, regs.window_offset, regs.window_scissor, regs.generic_scissor,
             regs.viewport_scissors, regs.viewport_depths, regs.viewports, regs.viewport_control,
             regs.mode_control, regs.clipper_control, regs.polygon_control);
        mark(rest, regs.mode_control, regs.clipper_control, regs.polygon_control, regs.depth_render_control, regs.depth_render_override, regs.depth_bounds_min,
             regs.depth_bounds_max, regs.depth_buffer, regs.depth_control, regs.stencil_control,
             regs.stencil_ref_front, regs.stencil_ref_back, regs.poly_offset);
        mark(rest, regs.primitive_restart_index, regs.enable_primitive_restart, regs.line_control,
             regs.blend_constants);
    }
};

const u8* Rasterizer::ParsePacket(Rasterizer& target, const u8* data) {
    const auto& packet = *reinterpret_cast<const DrawPacket*>(data);
    const u8* in = data + sizeof(DrawPacket);
    const auto* blocks = reinterpret_cast<const u16*>(in);
    in += AlignPacket(packet.num_blocks * sizeof(u16));
    auto& regs = target.pipe_regs;
    if (packet.regs_reset) {
        if (target.owned) {
            AmdGpu::SetDefaults(regs, target.pipe_regs_written);
        } else {
            regs.SetDefaults();
        }
        target.dynamic_regs_changed = target.viewport_regs_changed = true;
    }
    static const DynamicStateWords dynamic{regs};
    for (u32 i = 0; i < packet.num_blocks; ++i) {
        target.pipe_regs_written.bits[blocks[i] / 64] |= u64{1} << (blocks[i] % 64);
        u32* const now = regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords;
        const u32 viewport = dynamic.viewport.words[blocks[i]], rest = dynamic.rest.words[blocks[i]];
        if ((viewport && !target.viewport_regs_changed) || (rest && !target.dynamic_regs_changed)) {
            const u32 changed = AmdGpu::ChangedWords(now, reinterpret_cast<const u32*>(in));
            target.viewport_regs_changed |= (changed & viewport) != 0;
            target.dynamic_regs_changed |= (changed & rest) != 0;
        }
        std::memcpy(now, in, AmdGpu::RegDirty::BlockWords * sizeof(u32));
        in += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
    ASSERT(packet.num_stages <= Shader::Info::MaxUdSnapshots);
    for (u32 i = 0; i < packet.num_stages; ++i) {
        const auto& stage = *reinterpret_cast<const PacketStage*>(in);
        in += sizeof(PacketStage);
        target.ring_stages[i] = {stage.info, reinterpret_cast<const RingBinding*>(in),
                                 stage.num_ring};
        in += stage.num_ring * sizeof(RingBinding);
        const auto* words = reinterpret_cast<const u32*>(in);
        Shader::Info::ud_snapshots[i] = {stage.info, words, stage.ud_size, words + stage.ud_size,
                                         stage.flat_size, stage.pgm_base};
        in += AlignPacket((stage.ud_size + stage.flat_size) * sizeof(u32));
    }
    Shader::Info::num_ud_snapshots = packet.num_stages;
    target.num_ring_stages = packet.num_stages;
    target.pipe_cb_extent = packet.cb_extent;
    target.pipe_db_extent = packet.db_extent;
    return in;
}

void Rasterizer::OnStreamBreak(void* context) {
    auto& self = *static_cast<Rasterizer*>(context);
    if (!self.runtime.InBlock()) {
        return;
    }
    // Only the earliest block still recording may splice early (P2 limit, not seen in the
    // measured scenes).
    auto* worker = BlockWorker::current;
    ASSERT_MSG(worker ? !self.block_group.empty() && self.block_group.front() == worker
                      : self.block_group.empty(),
               "A parallel block recorded directly while an earlier block was still recording");
    self.runtime.EndBlock();
    self.runtime.StitchBlock(worker ? worker->barriers : self.block_barriers);
}

void Rasterizer::ApplyRegBlocks(const u8* data, AmdGpu::Regs& regs) {
    const auto& packet = *reinterpret_cast<const DrawPacket*>(data);
    const u8* in = data + sizeof(DrawPacket);
    const auto* blocks = reinterpret_cast<const u16*>(in);
    in += AlignPacket(packet.num_blocks * sizeof(u16));
    if (packet.regs_reset) {
        regs.SetDefaults();
    }
    for (u32 i = 0; i < packet.num_blocks; ++i) {
        std::memcpy(regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords, in,
                    AmdGpu::RegDirty::BlockWords * sizeof(u32));
        in += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
}

void Rasterizer::ResolveBlock(Rasterizer& r, std::span<const std::pair<const u8*, u32>> packets,
                              RecordStream& stream, BlockBarriers& barriers) {
    r.runtime.BeginBlock(barriers);
    r.scheduler.BeginStream(stream);
    for (const auto& [data, size] : packets) {
        const auto& packet = *reinterpret_cast<const DrawPacket*>(data);
        ParsePacket(r, data);
        stage_regs = &r.pipe_regs;
        r.sharps_final = packet.sharps_final;
        r.record_where = packet.where;
        r.record_why = packet.why;
        // A direct recording may end the stream early (Scheduler::BreakStream): the rest of the
        // block is then recorded directly, still in order.
        r.DrawRecord(static_cast<const GraphicsPipeline*>(packet.pipeline), packet.prepared,
                     packet.is_indexed, packet.index_offset);
        r.sharps_final = false;
    }
    if (Scheduler::InStream()) {
        r.runtime.FlushBarriers();
        r.scheduler.EndStream();
        r.runtime.EndBlock();
    }
    // Else ended early by a direct recording: OnStreamBreak stitched and spliced it then.
    // Guest copies this block queued (SmallGuestCopy: uploads under 1 MiB, texture chunks) sit
    // in this thread's batch, which submission does not wait for (SpartanCopy::WaitAsync runs
    // only the submitting thread's): hand them to the copy threads, or the GPU reads the staging
    // before the guest bytes are in it (textures left wrong for good at scene load, 2026-11-25).
    SpartanCopy::FlushBatch();
    Shader::Info::num_ud_snapshots = 0;
    r.num_ring_stages = 0;
    stage_regs = nullptr;
}

bool Rasterizer::BlockEligible() const {
    const auto& regs = pipe_regs;
    const bool display =
        regs.color_buffers[0] && FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address());
    // The upscaler's per-draw hooks run under the resolve lock, in lock order: fine while TAA
    // and FSR are off (nothing temporal reads them), not when they run.
    const bool eligible = !display && !upscaler->Running() && !FrameCapture::Active() &&
                          !GpuProfiler::Get() && !bind_helper.Available();
    static bool reported = false;
    if (!eligible && !std::exchange(reported, true)) {
        std::printf("Parallel blocks: first draw kept out (display %d, upscaler %d, motion %d, "
                    "capture %d, profiler %d, texture helper %d)\n",
                    display, upscaler->Running(), camera_motion->Enabled(), FrameCapture::Active(),
                    GpuProfiler::Get() != nullptr, bind_helper.Available());
    }
    return eligible;
}

void Rasterizer::ApplyRegBlocks(std::span<const std::pair<const u8*, u32>> packets,
                                AmdGpu::Regs& regs) {
    for (const auto& packet : packets) {
        ApplyRegBlocks(packet.first, regs);
    }
}

void Rasterizer::FlushBlock(void* context) {
    auto& self = *static_cast<Rasterizer*>(context);
    auto& group = self.block_group;
    if (self.block_packets.empty() && group.empty()) {
        return;
    }
    auto& r = *self.resolver;
    const auto& last = self.block_packets.empty() ? group.back()->packets.back()
                                                  : self.block_packets.back();
    const u64 ring_end = reinterpret_cast<const DrawPacket*>(last.first)->ring_end;
    const bool own = !self.block_packets.empty();
    if (own) {
        // This resolver's registers start after the workers' blocks.
        for (auto* worker : group) {
            ApplyRegBlocks(worker->packets, r.pipe_regs);
        }
        if (!group.empty()) {
            std::scoped_lock poll{resolve_lock};
            FrameCapture::Poll();
            self.scheduler.PopPendingOperations();
        }
        r.lock_resolve = !group.empty();
        ResolveBlock(r, self.block_packets, self.block_commands, self.block_barriers);
        r.lock_resolve = false;
    } else {
        for (auto* worker : group) {
            ApplyRegBlocks(worker->packets, r.pipe_regs);
        }
    }
    stage_regs = &self.pipe_regs;
    for (auto* worker : group) {
        worker->Join();
        if (!worker->stream.chunks.empty() || !worker->barriers.images.empty()) {
            self.runtime.StitchBlock(worker->barriers);
            self.scheduler.SpliceStream(worker->stream);
        }
        self.block_draws += worker->packets.size();
        ++self.blocks_parallel;
    }
    if (own) {
        if (!self.block_commands.chunks.empty() || !self.block_barriers.images.empty()) {
            self.runtime.StitchBlock(self.block_barriers);
            self.scheduler.SpliceStream(self.block_commands);
        }
        self.block_draws += self.block_packets.size();
        ++self.blocks_serial;
    }
    // Every worker catches up with the blocks after its own (or all of them).
    for (auto& worker : self.workers) {
        const auto it = std::ranges::find(group, worker.get());
        for (auto next = it == group.end() ? group.begin() : it + 1; next != group.end(); ++next) {
            ApplyRegBlocks((*next)->packets, worker->resolver.pipe_regs);
        }
        ApplyRegBlocks(self.block_packets, worker->resolver.pipe_regs);
    }
    for (auto* worker : group) {
        worker->packets.clear();
    }
    group.clear();
    // What follows the blocks did not see their buffer writes in the shared tracker.
    if (self.runtime.TakeBlocksWrote()) {
        self.scheduler.Record([](vk::CommandBuffer cmdbuf) { Scheduler::RecordFullBarrier(cmdbuf); });
    }
    if (self.constant_ring) {
        self.constant_ring->Stamp(ring_end);
    }
    self.block_packets.clear();
    // The blocks recorded in between: a native run of this thread does not continue past them.
    self.native_run = false;
    self.scheduler.KickRecording();
}

bool Rasterizer::RunDrawPacket(void* context, const u8* data, u32 size) {
    auto& self = *static_cast<Rasterizer*>(context);
    const bool profile = SpartanStageProfile::Enabled();
    if (profile) {
        stage_laps.Start(__rdtsc());
    }
    // Bit set: on (off by default, as the TAA techniques). The resolver starts from this
    // register copy before the packet changes it, and is dropped while the bit is off (its
    // copy would go stale).
    const bool blocks_on = SpartanToggle::Disabled(SpartanToggle::ParallelBlocks);
    // Not on a task: the first draw's PostDraw fills this copy whole (pipe_synced) without
    // marking blocks dirty, and tasks come before it at boot. Resolvers copied before kept zeros
    // in registers the game never writes (viewport depth range, some shader resources).
    if (blocks_on && !self.resolver &&
        *reinterpret_cast<const PacketKind*>(data) != PacketKind::Task) {
        self.resolver = std::make_unique<Rasterizer>(self, ResolverTag{});
        self.resolver->pipe_regs = self.pipe_regs;
        static const u32 count = [] {
            const char* env = std::getenv("SPARTAN_BLOCK_WORKERS");
            return env ? std::clamp(std::atoi(env), 1, 6) : 2;
        }();
        for (u32 i = 0; i < count; ++i) {
            self.workers.push_back(std::make_unique<BlockWorker>(self));
        }
        self.buffer_cache.obtain_lock = &resolve_lock;
    } else if (!blocks_on && self.resolver) {
        FlushBlock(&self);
        self.workers.clear();
        self.resolver.reset();
        self.buffer_cache.obtain_lock = nullptr;
    }
    const auto kind = *reinterpret_cast<const PacketKind*>(data);
    if (self.num_flips.load(std::memory_order_relaxed) && self.block_packets.empty() &&
        self.block_group.empty()) {
        self.RunFlips(0);
    }
    if (self.frame_wait_tick && kind != PacketKind::Task) {
        self.scheduler.Wait(std::exchange(self.frame_wait_tick, 0));
    }
    if (blocks_on && kind == PacketKind::Draw && self.scheduler.IsRecordingDeferred()) {
        // The resolvers apply its registers when they record or pass the packet.
        ParsePacket(self, data);
        Shader::Info::num_ud_snapshots = 0;
        self.num_ring_stages = 0;
        if (self.BlockEligible()) {
            self.block_packets.emplace_back(data, size);
            stage_profile.draws += profile;
            StageLap(SpartanStageProfile::Packet);
            if (self.block_packets.size() < BlockDraws()) {
                return true;
            }
            for (auto& worker : self.workers) {
                if (std::ranges::find(self.block_group, worker.get()) != self.block_group.end()) {
                    continue;
                }
                // A free worker records this block while the next ones are collected; all stay
                // held in the ring until they are spliced. Its registers start after the blocks
                // handed out before this one.
                for (auto* earlier : self.block_group) {
                    ApplyRegBlocks(earlier->packets, worker->resolver.pipe_regs);
                }
                worker->packets.swap(self.block_packets);
                self.block_packets.clear();
                self.block_group.push_back(worker.get());
                worker->Start();
                return true;
            }
            FlushBlock(&self);
            StageLap(SpartanStageProfile::Record);
            return false;
        }
    }
    if (!self.block_packets.empty() || !self.block_group.empty()) {
        // What ends blocks (frame stats): the packet kinds, then draws kept out of blocks.
        ++block_cuts[kind == PacketKind::Draw     ? (self.scheduler.IsRecordingDeferred() ? 6 : 7)
                     : kind == PacketKind::Native ? 8
                                                  : u32(kind)];
        FlushBlock(&self);
        StageLap(SpartanStageProfile::Record);
    }
    if (kind == PacketKind::Task) {
        const auto& task = *reinterpret_cast<const TaskPacket*>(data);
        task.task(self, data + sizeof(TaskPacket));
        StageLap(SpartanStageProfile::Task);
        return false;
    }
    const auto& packet = *reinterpret_cast<const DrawPacket*>(data);
    auto& regs = self.pipe_regs;
    const u8* in = ParsePacket(self, data);
    if (self.resolver) {
        // The resolver's copy follows the packets it does not record.
        const u8* blocks_in = data + sizeof(DrawPacket);
        const auto* blocks = reinterpret_cast<const u16*>(blocks_in);
        blocks_in += AlignPacket(packet.num_blocks * sizeof(u16));
        (void)blocks;
        (void)blocks_in;
        ApplyRegBlocks(data, self.resolver->pipe_regs);
        for (auto& worker : self.workers) {
            ApplyRegBlocks(data, worker->resolver.pipe_regs);
        }
    }
    const AmdGpu::ComputeProgram* cs = nullptr;
    if (packet.kind == PacketKind::Dispatch || packet.kind == PacketKind::IndirectDispatch) {
        cs = reinterpret_cast<const AmdGpu::ComputeProgram*>(in);
        in += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    const IndirectDraw* indirect = nullptr;
    if (packet.kind == PacketKind::Indirect || packet.kind == PacketKind::IndirectDispatch) {
        indirect = reinterpret_cast<const IndirectDraw*>(in);
        in += AlignPacket(sizeof(IndirectDraw));
    }
    const NativeMesh* native_mesh = nullptr;
    if (packet.kind == PacketKind::Native) {
        native_mesh = reinterpret_cast<const NativeMesh*>(in);
        in += AlignPacket(sizeof(NativeMesh));
    }
    if (packet.verify) {
        // The resource tables the GPU thread walked must read the same now: else a write
        // still queued here (WriteData, DMA) changed them after that thread read them.
        static u32 flat_reports = 0;
        for (u32 i = 0; i < packet.num_stages && flat_reports < 32; ++i) {
            const auto& snapshot = Shader::Info::ud_snapshots[i];
            const auto& srt = snapshot.info->srt_info;
            // Stages the pipeline selection did not refresh (no user data) keep their tables.
            if (!srt.walker_func || snapshot.flat_size == 0 || snapshot.user_data_size == 0) {
                continue;
            }
            std::vector<u32> flat(snapshot.flat_size);
            std::memcpy(flat.data(), snapshot.user_data,
                        std::min(snapshot.user_data_size, snapshot.flat_size) * sizeof(u32));
            // Pointers in the tables may be stale by now: a fault only skips the check.
            sigjmp_buf recover;
            if (sigsetjmp(recover, 0)) {
                runtime_fault_recover = nullptr;
                continue;
            }
            runtime_fault_recover = &recover;
            srt.walker_func(snapshot.user_data, flat.data());
            runtime_fault_recover = nullptr;
            if (std::memcmp(flat.data(), snapshot.flat, snapshot.flat_size * sizeof(u32)) != 0) {
                u32 first = 0, count = 0;
                for (u32 w = 0; w < snapshot.flat_size; ++w) {
                    if (flat[w] != snapshot.flat[w]) {
                        first = count++ ? first : w;
                    }
                }
                std::printf("Draw pipe: resource tables of shader %016llx changed after the GPU "
                            "thread read them (%u of %u words, first %u: %#x -> %#x, user data "
                            "%u words)\n",
                            static_cast<unsigned long long>(snapshot.info->pgm_hash), count,
                            snapshot.flat_size, first, snapshot.flat[first], flat[first],
                            snapshot.user_data_size);
                ++flat_reports;
            }
        }
        const auto* live = reinterpret_cast<const AmdGpu::Regs*>(in);
        in += sizeof(AmdGpu::Regs);
        static u32 reports = 0;
        for (u32 block = 0; block < AmdGpu::RegDirty::NumBlocks && reports < 32; ++block) {
            const u32 at = block * AmdGpu::RegDirty::BlockWords;
            if (std::memcmp(regs.reg_array.data() + at, live->reg_array.data() + at,
                            AmdGpu::RegDirty::BlockWords * sizeof(u32)) != 0) {
                for (u32 w = at; w < at + AmdGpu::RegDirty::BlockWords; ++w) {
                    if (regs.reg_array[w] != live->reg_array[w]) {
                        std::printf("Draw pipe: register copy differs at word %#x (%#x vs %#x)\n",
                                    w, regs.reg_array[w], live->reg_array[w]);
                        ++reports;
                        break;
                    }
                }
            }
        }
    }
    ASSERT(static_cast<u32>(in - data) == size);
    stage_regs = &regs;
    StageLap(SpartanStageProfile::Packet);
    self.native_continues = std::exchange(self.native_run, false);
    if (self.depth_verify) {
        if (self.depth_verify_armed) {
            self.DepthVerifyFinish();
        } else {
            self.depth_verify_armed = true;
        }
    }
    if (packet.kind == PacketKind::Special) {
        // A draw FilterDraw handles (fast clear elimination, resolve, depth copy, skip).
        FrameCapture::Poll();
        self.scheduler.PopPendingOperations();
        self.FilterDraw();
        StageLap(SpartanStageProfile::Special);
    } else if (cs) {
        stage_cs = cs;
        const auto* pipeline = static_cast<const ComputePipeline*>(packet.pipeline);
        if (indirect) {
            self.DispatchIndirectRecord(pipeline, indirect->args, indirect->stride);
        } else {
            self.DispatchRecord(pipeline);
        }
        stage_cs = nullptr;
        StageLap(SpartanStageProfile::Dispatch);
    } else if (indirect) {
        // Indirect draws carry no inner marks: the whole draw counts as record.
        self.DrawIndirectRecord(static_cast<const GraphicsPipeline*>(packet.pipeline),
                                packet.is_indexed, *indirect);
        StageLap(SpartanStageProfile::Record);
        stage_profile.draws += profile;
    } else if (packet.kind == PacketKind::Native) {
        std::array<uint64_t, SpartanStageProfile::Count> before{};
        if (profile) {
            StageLap(SpartanStageProfile::Packet);
            before = stage_profile.cycles;
            self.draw_recorded = false;
        }
        self.DrawNativeMesh(static_cast<const GraphicsPipeline*>(packet.pipeline),
                            packet.index_offset, *native_mesh, packet.prepared);
        // Hands full chunks to the Vulkan recording thread as DrawRecord does: without it a run
        // of native draws reached that thread only at the next emulated draw or fence, and the
        // fences and submissions waited for the whole backlog (stage A "host copies" 0.5 -> 3.6 %).
        self.scheduler.KickRecording();
        StageLap(SpartanStageProfile::Record);
        stage_profile.draws += profile;
        if (profile && (self.draw_recorded || (native_mesh->kind & NativeUnmarkedBit))) {
            ChargeDraw(self.draw_recorded ? stage_emulated_profile : stage_unmarked_profile, before);
        }
    } else {
        std::array<uint64_t, SpartanStageProfile::Count> before{};
        if (profile) {
            StageLap(SpartanStageProfile::Packet);
            before = stage_profile.cycles;
        }
        self.sharps_final = packet.sharps_final;
        self.record_where = packet.where;
        self.record_why = packet.why;
        self.DrawRecord(static_cast<const GraphicsPipeline*>(packet.pipeline), packet.prepared,
                        packet.is_indexed, packet.index_offset);
        self.sharps_final = false;
        StageLap(SpartanStageProfile::Record);
        stage_profile.draws += profile;
        if (profile) {
            ChargeDraw(stage_emulated_profile, before);
        }
    }
    Shader::Info::num_ud_snapshots = 0;
    self.num_ring_stages = 0;
    if (self.constant_ring) {
        self.constant_ring->Stamp(packet.ring_end);
    }
    StageLap(SpartanStageProfile::Packet);
    return false;
}

void Rasterizer::PrintPipeStats() {
    static const bool stats = std::getenv("SPARTAN_FRAME_STATS") != nullptr;
    if (!stats || (draw_pipe->packets & 1023) != 0) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    static u64 last_packets = 0, last_drains = 0, last_drain_cycles = 0, last_idle = 0;
    static u64 last_tsc = __rdtsc();
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - window).count();
    if (seconds < 5.0) {
        return;
    }
    const u64 tsc = __rdtsc();
    const double cycles = double(tsc - last_tsc);
    const u64 idle = draw_pipe->idle_cycles.load(std::memory_order_relaxed);
    std::printf("Draw pipe: %.0f draws/s pipelined, %.0f drains/s that waited, stage A waited "
                "%.1f%%, stage B busy %.1f%%\n",
                (draw_pipe->packets - last_packets) / seconds,
                (draw_pipe->drains - last_drains) / seconds,
                100.0 * (draw_pipe->drain_cycles - last_drain_cycles) / cycles,
                std::max(0.0, 100.0 - 100.0 * (idle - last_idle) / cycles)); // a wait may span windows
    std::printf("  drains by reason/s:");
    for (u32 r = 0; r < DrawPipe::NumReasons; ++r) {
        if (const u64 n = draw_pipe->drains_by_reason[r]) {
            static constexpr const char* names[] = {"ConstRam", "commands", "compute",
                                                    "submission end", "draw", "rasterizer"};
            const double share = 100.0 * draw_pipe->cycles_by_reason[r] / cycles;
            draw_pipe->cycles_by_reason[r] = 0;
            if (r < 256) {
                std::printf(" %s=%.0f (%.1f%%)",
                            magic_enum::enum_name(AmdGpu::PM4ItOpcode(r)).data(), n / seconds,
                            share);
            } else {
                std::printf(" %s=%.0f (%.1f%%)", names[r - 256], n / seconds, share);
            }
        }
    }
    if (SpartanToggle::Disabled(SpartanToggle::ParallelBlocks)) {
        static u64 last_breaks = 0;
        const u64 breaks = Scheduler::stream_breaks.load(std::memory_order_relaxed);
        static u64 last_parallel = 0, last_serial = 0, last_draws = 0;
        const u64 blocks = blocks_parallel + blocks_serial - last_parallel - last_serial;
        std::printf("\n  block streams: %.0f ended early by direct recording/s; blocks/s %.0f in "
                    "parallel, %.0f alone, %.1f draws each",
                    (breaks - last_breaks) / seconds, (blocks_parallel - last_parallel) / seconds,
                    (blocks_serial - last_serial) / seconds,
                    blocks ? double(block_draws - last_draws) / blocks : 0.0);
        static std::array<u64, 9> last_cuts{};
        static constexpr const char* cut_names[] = {"-", "task", "dispatch", "special", "indirect",
                                                    "indirect dispatch", "kept-out draw",
                                                    "direct-mode draw", "native draw"};
        std::printf("; cuts/s:");
        for (u32 i = 1; i < 9; ++i) {
            std::printf(" %s %.0f", cut_names[i], (block_cuts[i] - last_cuts[i]) / seconds);
        }
        last_cuts = block_cuts;
        last_breaks = breaks;
        last_parallel = blocks_parallel;
        last_serial = blocks_serial;
        last_draws = block_draws;
    }
    std::printf("\n  stage A waits over 0.5%%:");
    for (const auto& [function, lines] : drain_sites) {
        for (const auto& [line, waited] : lines) {
            if (waited * 200 > cycles) {
                std::printf(" %s:%u %.1f%%", function, line, 100.0 * waited / cycles);
            }
        }
    }
    std::printf("\n");
    if (SpartanStageProfile::Enabled()) {
        static SpartanStageProfile::Totals last_profile;
        SpartanStageProfile::Totals delta;
        for (u32 i = 0; i < SpartanStageProfile::Count; ++i) {
            delta.cycles[i] = stage_profile.cycles[i] - last_profile.cycles[i];
        }
        delta.draws = stage_profile.draws - last_profile.draws;
        last_profile = stage_profile;
        std::printf("%s\n", SpartanStageProfile::Format(delta, cycles, seconds).c_str());
        // Stage A: the window not in these sections nor in the drain wait above is PM4 decoding,
        // register writes and the packets that are not draws.
        static SpartanStageProfile::Totals last_a;
        SpartanStageProfile::Totals delta_a;
        for (u32 i = 0; i < SpartanStageProfile::Count; ++i) {
            delta_a.cycles[i] = stage_a_profile.cycles[i] - last_a.cycles[i];
        }
        delta_a.draws = stage_a_profile.draws - last_a.draws;
        last_a = stage_a_profile;
        std::printf("%s\n",
                    SpartanStageProfile::Format(delta_a, cycles, seconds, "Stage A profile:").c_str());
        // Shares are of the whole window, microseconds per draw of that path's draws.
        const auto print_path = [&](const SpartanStageProfile::Totals& now, SpartanStageProfile::Totals& last,
                                    const char* label) {
            SpartanStageProfile::Totals delta_path;
            for (u32 i = 0; i < SpartanStageProfile::Count; ++i) {
                delta_path.cycles[i] = now.cycles[i] - last.cycles[i];
            }
            delta_path.draws = now.draws - last.draws;
            last = now;
            std::printf("%s\n", SpartanStageProfile::Format(delta_path, cycles, seconds, label).c_str());
        };
        static SpartanStageProfile::Totals last_unmarked, last_emulated;
        print_path(stage_unmarked_profile, last_unmarked, "Stage B profile, unmarked native draws:");
        print_path(stage_emulated_profile, last_emulated, "Stage B profile, emulated draws:");
    }
    if (arena_mirror_buffer && SpartanArena::table.load(std::memory_order_relaxed)) {
        std::printf("Arena mirror: %.0f native bindings/s from the mirror, %.0f/s misaligned\n",
                    arena_mirror_hits / seconds, arena_mirror_misaligned / seconds);
        arena_mirror_hits = arena_mirror_misaligned = 0;
    }
    if (KeepPipeline()) {
        std::printf("Material pipeline binds: %.0f/s recorded, %.0f/s skipped\n",
                    material_binds_recorded.exchange(0, std::memory_order_relaxed) / seconds,
                    material_binds_skipped.exchange(0, std::memory_order_relaxed) / seconds);
    }
    std::printf("Material descriptors: %.0f/s pushed without the images, %.0f/s whole\n",
                material_pushes_short.exchange(0, std::memory_order_relaxed) / seconds,
                material_pushes_full.exchange(0, std::memory_order_relaxed) / seconds);
    std::printf("Material texture sets: %.0f/s reused across passes, %.0f/s within a pass, %.0f/s checked\n",
                texture_sets_steady.exchange(0, std::memory_order_relaxed) / seconds,
                texture_sets_in_pass.exchange(0, std::memory_order_relaxed) / seconds,
                texture_sets_checked.exchange(0, std::memory_order_relaxed) / seconds);
    const u64 range_hits = mesh_range_hits.exchange(0, std::memory_order_relaxed);
    const u64 range_misses = mesh_range_misses.exchange(0, std::memory_order_relaxed);
    if (range_hits + range_misses) {
        std::printf("Mesh ranges: %.0f/s reused, %.0f/s from the buffer cache\n", range_hits / seconds,
                    range_misses / seconds);
    }
    drain_sites.clear();
    draw_pipe->drains_by_reason = {};
    window = now;
    last_tsc = tsc;
    last_packets = draw_pipe->packets;
    last_drains = draw_pipe->drains;
    last_drain_cycles = draw_pipe->drain_cycles;
    last_idle = idle;
}

bool Rasterizer::FilterDrawPasses() const {
    // FilterDraw's checks without its side effects: false when it would skip the draw or run
    // a pass of its own (fast clear elimination, resolve, depth/stencil copy).
    const auto& regs = Regs();
    using Mode = AmdGpu::ColorControl::OperationMode;
    const auto mode = regs.color_control.mode;
    if (mode == Mode::EliminateFastClear || mode == Mode::FmaskDecompress ||
        mode == Mode::Resolve || regs.primitive_type == AmdGpu::PrimitiveType::None) {
        return false;
    }
    const bool depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const bool stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    return !(mode == Mode::Disable && (depth_copy || stencil_copy));
}

bool Rasterizer::MotionBlurSkipped(const GraphicsPipeline& pipeline) {
    const auto* ps = pipeline.GetStages()[u32(Shader::SwStage::Fragment)];
    if (!ps) {
        return false;
    }
    const auto& blend = Regs().blend_control[0];
    const auto& settings = SpartanSettings::Get();
    const bool skip = !settings.motion_blur.load(std::memory_order_relaxed) ||
                      settings.shoulder_picture.load(std::memory_order_relaxed);
    using Action = SpartanMotionBlur::Action;
    const Action action = motion_blur_rule.Next(ps->pgm_hash, blend.enable, skip);
    if (action == Action::Draw) {
        return false;
    }
    static bool logged_blur = false, logged_composite = false;
    bool& logged = action == Action::SkipBlur ? logged_blur : logged_composite;
    if (!std::exchange(logged, true)) {
        std::printf("Motion blur: off, skipping the %s draw (ps %016llx)\n",
                    action == Action::SkipBlur ? "blur" : "composite",
                    static_cast<unsigned long long>(ps->pgm_hash));
    }
    return true;
}

// spartanport: a native rectangle draw (renderer/native_renderer.h) in place of the emulated one.
// While frames are hybrid, the images come from the texture cache and the T#, S#, the matrix's V#,
// the target and the blend state from the registers the engine wrote; no pipeline is selected
// and nothing goes through the draw pipe. Any missing piece leaves the draw to the emulation.
namespace {
/// Rule 2 of the native roadmap: the log says which native draw went back to the emulation and why
/// (once per reason), and when the first native draw was made.
bool NativeFallback(const char* why) {
    static std::mutex lock;
    static std::vector<const char*> said;
    std::scoped_lock guard{lock};
    if (std::find(said.begin(), said.end(), why) == said.end()) {
        said.push_back(why);
        std::printf("Native renderer: bloom upsample through the emulation (%s)\n", why);
    }
    return false;
}
} // namespace

bool Rasterizer::DrawNativeRect() {
    if (native_entry.pass != SPARTAN_NATIVE_BLOOM_UPSAMPLE || native_entry.vertex_bytes != 60) {
        return NativeFallback("unknown pass or vertex layout");
    }
    const auto& regs = liverpool->regs;
    const auto* ps = regs.ProgramForStage(0);
    const auto& col_buf = regs.color_buffers[0];
    if (!ps || !ps->Address<u32*>() || AmdGpu::GetParams(*ps).hash != native_entry.ps_hash ||
        !col_buf || regs.color_target_mask.GetMask(0) == 0) {
        return NativeFallback("pixel shader or target does not match the marked draw");
    }
    if (col_buf.GetNumberConversion() != AmdGpu::NumberConversion::None) {
        return NativeFallback("target needs a number conversion on write");
    }
    const auto number = col_buf.GetFixedNumberFormat();
    if (regs.blend_control[0].enable &&
        (number == AmdGpu::NumberFormat::Uint || number == AmdGpu::NumberFormat::Sint)) {
        return NativeFallback("blending into an integer target");
    }
    // The pass draws a triangle list in clip space with the standard viewport transform.
    const auto& vte = regs.viewport_control;
    if (native_entry.primitive != 4 || regs.IsClipDisabled() || !vte.xscale_enable ||
        !vte.xoffset_enable || !vte.yscale_enable || !vte.yoffset_enable || vte.xy_transformed) {
        return NativeFallback("primitive type or viewport transform not the standard one");
    }
    if (instance.MaxPushDescriptors() == 0) {
        return NativeFallback("no push descriptors");
    }
    // The bloom upsample's interface: T# in pixel user data 4-11, S# in 12-15, the vertex
    // shader's matrix behind the V# in vertex user data 8-11 (docs/plans, section 9.2).
    AmdGpu::Image tsharp;
    AmdGpu::Sampler ssharp;
    AmdGpu::Buffer vsharp;
    std::memcpy(&tsharp, &regs.ps_program.user_data[4], sizeof(tsharp));
    std::memcpy(&ssharp, &regs.ps_program.user_data[12], sizeof(ssharp));
    std::memcpy(&vsharp, &regs.vs_program.user_data[8], sizeof(vsharp));
    Native::RectDraw draw;
    if (tsharp.GetDataFmt() == AmdGpu::DataFormat::FormatInvalid || vsharp.GetSize() < 64 ||
        !SpartanGuest::Read(draw.constants.data(), vsharp.base_address, 64)) {
        return NativeFallback("texture or matrix not readable");
    }
    // x, y, z, u of each vertex, then the three v (20-byte vertices: position, texel coordinate).
    for (u32 v = 0; v < 3; ++v) {
        std::memcpy(&draw.constants[16 + v * 4], native_entry.vertices + v * 20, 16);
        std::memcpy(&draw.constants[28 + v], native_entry.vertices + v * 20 + 16, 4);
    }
    DrainDrawPipe(DrawPipe::ReasonDraw);
    VideoCore::TextureCache::ImageDesc target_desc(col_buf, CbExtent(0));
    const Shader::ImageResource resource{};
    VideoCore::TextureCache::ImageDesc source_desc(tsharp, resource);
    const auto target_id = texture_cache.FindImage(target_desc);
    const auto source_id = texture_cache.FindImage(source_desc);
    if (!target_id || !source_id || target_id == source_id) {
        return NativeFallback("target or source image missing");
    }
    auto& target = texture_cache.GetImage(target_id);
    auto& source = texture_cache.GetImage(source_id);
    if (target.scene_proxy || source.scene_proxy ||
        (upscaler->Enabled() &&
         (upscaler->RedirectsSampled(source_id) || upscaler->RedirectsSampled(target_id)))) {
        return NativeFallback("reduced scene image or upscaler redirect");
    }
    BindImage(target_id);
    BindImage(source_id);
    texture_cache.UpdateImage(target_id);
    texture_cache.UpdateImage(source_id);
    const auto& target_view = texture_cache.FindRenderTarget(target_id, target_desc);
    const auto& source_view = texture_cache.FindTexture(source_id, source_desc);
    // SPARTAN_NATIVE_VERIFY: the native draw goes to a copy of the target, the emulation draws the
    // target (renderer/native_renderer.h).
    const bool verify = Native::Renderer::VerifyEnabled();
    if (verify && vk::blockSize(target_view.info.format) != 4) {
        ResetBindings(false);
        return NativeFallback("verification compares 4-byte formats only");
    }
    scheduler.EndRendering();
    runtime.Transit(&source, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eFragmentShader,
                    vk::AccessFlagBits2::eShaderSampledRead, source_desc.view_info.range);
    if (verify) {
        runtime.Transit(&target, vk::ImageLayout::eTransferSrcOptimal,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
                        target_desc.view_info.range);
    } else {
        runtime.Transit(&target, vk::ImageLayout::eColorAttachmentOptimal,
                        vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                        vk::AccessFlagBits2::eColorAttachmentWrite |
                            vk::AccessFlagBits2::eColorAttachmentRead,
                        target_desc.view_info.range);
    }
    runtime.FlushBarriers();
    if (!native_renderer) {
        native_renderer = std::make_unique<Native::Renderer>(instance, scheduler);
    }
    const u32 mip = target_view.info.range.base.level;
    draw.target = *target_view.image_view;
    draw.target_layout = vk::ImageLayout::eColorAttachmentOptimal;
    draw.target_format = target_view.info.format;
    draw.extent = vk::Extent2D{std::max(target.info.size.width >> mip, 1u),
                   std::max(target.info.size.height >> mip, 1u)};
    draw.source = *source_view.image_view;
    draw.source_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    draw.sampler = texture_cache.GetSampler(ssharp, regs.ta_bc_base, false);
    // GCN: screen = ndc * scale + offset; a Vulkan viewport with a negative height flips the same.
    const auto& vp = regs.viewports[0];
    draw.viewport = vk::Viewport{vp.xoffset - vp.xscale, vp.yoffset - vp.yscale, 2.f * vp.xscale,
                                 2.f * vp.yscale, 0.f, 1.f};
    const auto& blend = regs.blend_control[0];
    const u32 mask = regs.color_target_mask.GetMask(0);
    draw.blend_state = vk::PipelineColorBlendAttachmentState{
        .blendEnable = blend.enable != 0,
        .srcColorBlendFactor = LiverpoolToVK::BlendFactor(blend.color_src_factor),
        .dstColorBlendFactor = LiverpoolToVK::BlendFactor(blend.color_dst_factor),
        .colorBlendOp = LiverpoolToVK::BlendOp(blend.color_func),
        .srcAlphaBlendFactor = LiverpoolToVK::BlendFactor(
            blend.separate_alpha_blend ? blend.alpha_src_factor : blend.color_src_factor),
        .dstAlphaBlendFactor = LiverpoolToVK::BlendFactor(
            blend.separate_alpha_blend ? blend.alpha_dst_factor : blend.color_dst_factor),
        .alphaBlendOp = LiverpoolToVK::BlendOp(
            blend.separate_alpha_blend ? blend.alpha_func : blend.color_func),
        .colorWriteMask = vk::ColorComponentFlags(mask),
    };
    draw.blend_constants = regs.blend_constants;
    const auto swizzle = col_buf.Swizzle();
    for (u32 c = 0; c < 4; ++c) {
        draw.swizzle[c] = swizzle.Map(c);
    }
    if (verify) {
        draw.target = native_renderer->VerifyScratch(vk::Image(target.backing->image), mip,
                                                     target_view.info.range.base.layer,
                                                     draw.target_format, draw.extent);
        draw.target_layout = vk::ImageLayout::eColorAttachmentOptimal;
    }
    native_renderer->DrawBloomUpsample(draw);
    if (verify) {
        native_verify = NativeVerify{target_id, target.image_uid, target_view.info.range};
        ResetBindings(false);
        return false; // the emulation draws the target
    }
    static bool first = true;
    if (std::exchange(first, false)) {
        std::printf("Native renderer: bloom upsample drawn natively (%ux%u, %s)\n", draw.extent.width,
                    draw.extent.height, vk::to_string(draw.target_format).c_str());
    }
    target.usage.render_target = 1u;
    source.usage.texture = 1u;
    ResetBindings(false);
    return true;
}

namespace {
// The switches below are on with the launcher's native renderer switch unless their variable says
// otherwise (spartanport_native_switch).
// SPARTAN_NATIVE_MSAA=1: native draws also in multisampled passes (the game's MSAA, kept by default
// on NVIDIA, RADV and other drivers: spartanport_msaa_default.h), at the pass's raster samples.
bool NativeMsaa() {
    static const bool on = [] {
        const char* v = spartanport_native_switch("SPARTAN_NATIVE_MSAA", "1");
        return v && v[0] == '1';
    }();
    return on;
}

// SPARTAN_NATIVE_FULLSCREEN=1: non-indexed draws (the post-processing chain's full-screen
// triangles) drawn natively the way the materials are, with no index buffer and an optional depth
// target; =2 also those into a display buffer (HUD, text, the final composition).
u32 NativeFullscreen() {
    static const u32 level = [] {
        const char* v = spartanport_native_switch("SPARTAN_NATIVE_FULLSCREEN", "2");
        return v && (v[0] == '1' || v[0] == '2') ? u32(v[0] - '0') : 0u;
    }();
    return level;
}

// SPARTAN_NATIVE_INDEXED=1: indexed draws outside the engine's mesh calls (no SPARTAN_NMESH
// marker) drawn natively the same way.
bool NativeIndexed() {
    static const bool on = [] {
        const char* v = spartanport_native_switch("SPARTAN_NATIVE_INDEXED", "1");
        return v && v[0] == '1';
    }();
    return on;
}

// SPARTAN_NATIVE_COMPUTE=1: guest dispatches recorded with the emulation's compute pipeline (its
// shader translated once) and resources bound directly (Rasterizer::BindNativeCompute).
// SPARTAN_NATIVE_COMPUTE=2 adds the texture pool copy kernel as buffer copies (vk_shader_hle.cpp).
bool NativeCompute() {
    static const bool on = [] {
        const char* v = spartanport_native_switch("SPARTAN_NATIVE_COMPUTE", "2");
        return v && (v[0] == '1' || v[0] == '2');
    }();
    return on;
}

// An unmarked draw's primitive: nullptr when the emulation's pipeline draws it as it is (RectList
// and QuadList through the pipeline's own tessellation stages), else the refusal by type.
const char* PrimitiveRefusal(AmdGpu::PrimitiveType prim) {
    switch (prim) {
    case AmdGpu::PrimitiveType::TriangleList:
    case AmdGpu::PrimitiveType::TriangleStrip:
    case AmdGpu::PrimitiveType::RectList:
    case AmdGpu::PrimitiveType::QuadList:
        return nullptr;
    case AmdGpu::PrimitiveType::PointList:
        return "primitive PointList";
    case AmdGpu::PrimitiveType::LineList:
        return "primitive LineList";
    case AmdGpu::PrimitiveType::LineStrip:
        return "primitive LineStrip";
    case AmdGpu::PrimitiveType::TriangleFan:
        return "primitive TriangleFan";
    case AmdGpu::PrimitiveType::Polygon:
        return "primitive Polygon";
    case AmdGpu::PrimitiveType::QuadStrip:
        return "primitive QuadStrip";
    default:
        return "primitive other";
    }
}

// True the first time a key (never 0) comes, roughly: a slot is claimed once, so a key that shares
// a claimed slot is never reported (replacing it let two alternating keys print). Any thread.
bool FirstSeen(u64 key) {
    static std::array<std::atomic<u64>, 4096> seen{};
    auto& slot = seen[(key * 0x9e3779b97f4a7c15ull) >> 52];
    // Read first: a claimed slot leaves the line shared between threads.
    u64 expected = 0;
    return slot.load(std::memory_order_relaxed) == 0 &&
           slot.compare_exchange_strong(expected, key, std::memory_order_relaxed);
}

// True the first time an unmarked draw binds this buffer of this shader from the buffer cache.
bool FirstCacheBuffer(u64 shader, u32 index, u64 size) {
    return FirstSeen(((shader ^ u64(index) << 48 ^ size << 20) * 0xbf58476d1ce4e5b9ull) | 1);
}

// SPARTAN_FRAME_STATS: emulated draws by reason (static strings, told apart by address), for the
// native coverage line's breakdown. Slots are claimed once; past the last one a reason is lost.
struct EmulatedReason {
    std::atomic<const char*> where{};
    std::atomic<const char*> why{};
    std::atomic<u64> count{};
};
std::array<EmulatedReason, 64> emulated_reasons{};
std::mutex emulated_reasons_mutex;

// An emulated draw recorded: counted by reason, and logged once per reason and shader pair.
void NoteEmulated(const char* where, const char* why, const GraphicsPipeline& pipeline, bool indexed) {
    if (!SpartanStats::enabled) {
        return;
    }
    bool counted = false;
    for (auto& slot : emulated_reasons) {
        const char* slot_where = slot.where.load(std::memory_order_acquire);
        if (!slot_where) {
            std::scoped_lock lock{emulated_reasons_mutex};
            if (!slot.where.load(std::memory_order_relaxed)) {
                slot.why.store(why, std::memory_order_relaxed);
                slot.where.store(where, std::memory_order_release);
            }
            slot_where = slot.where.load(std::memory_order_relaxed);
        }
        if (slot_where == where && slot.why.load(std::memory_order_relaxed) == why) {
            slot.count.fetch_add(1, std::memory_order_relaxed);
            counted = true;
            break;
        }
    }
    const auto* vs = pipeline.GetStages()[u32(Shader::SwStage::Vertex)];
    const auto* fs = pipeline.GetStages()[u32(Shader::SwStage::Fragment)];
    const u64 vs_hash = vs ? vs->pgm_hash : 0, ps_hash = fs ? fs->pgm_hash : 0;
    const auto& key = pipeline.GetGraphicsKey();
    // A set, not FirstSeen: two pipelines whose keys share a FirstSeen slot printed every draw.
    static std::unordered_set<u64> said;
    const u64 said_key = (vs_hash * 0x94d049bb133111ebull ^ ps_hash) * 31 ^ reinterpret_cast<uintptr_t>(where) ^
                         reinterpret_cast<uintptr_t>(why) << 1;
    bool first;
    {
        std::scoped_lock lock{emulated_reasons_mutex};
        first = said.size() < 256 && said.insert(said_key).second;
    }
    if (first) {
        std::printf("Native coverage: emulated draw (%s: %s%s): vs %016llx ps %016llx, %s, primitive %u, "
                    "color targets %u, samples %u\n",
                    where, why, counted ? "" : ", not counted", (unsigned long long)vs_hash,
                    (unsigned long long)ps_hash, indexed ? "indexed" : "auto", u32(key.prim_type),
                    u32(key.num_color_attachments), u32(key.num_samples));
    }
}

// Unmarked native draws that fell back on stage B because they sample one of their own targets
// or a stencil image (through its depth image), by SampledKey: stage A keeps the same draws
// emulated, with their prepared resources. A slot holds the whole key, so a collision only
// replaces an entry (one more fallback), never refuses another draw. Written by stage B threads,
// read by stage A.
std::array<std::atomic<u64>, 4096> unmarked_fallbacks{};
std::atomic<u64>& UnmarkedFallback(u64 key) {
    return unmarked_fallbacks[key >> 52];
}

// The pipelines with such fallbacks: stage A computes a draw's key only for them. A pipeline that
// lost its slot to another one costs one more fallback, which marks it again.
std::array<std::atomic<const void*>, 1024> fallback_pipelines{};
std::atomic<const void*>& FallbackPipeline(const void* pipeline) {
    return fallback_pipelines[(reinterpret_cast<uintptr_t>(pipeline) >> 4) * 0x9e3779b97f4a7c15ull >> 54];
}

// What decides a fallback for a sampled target (or a stencil image read through its depth): the
// pipeline, its textures' addresses and the draw's targets (never 0). Stage A and stage B read the
// same registers and user data for a draw, so they find the same key.
u64 SampledKey(const GraphicsPipeline& pipeline, const AmdGpu::Regs& r) {
    u64 key = reinterpret_cast<uintptr_t>(&pipeline) * 0x9e3779b97f4a7c15ull;
    for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        key = (key ^ (r.color_buffers[cb] ? r.color_buffers[cb].Address() : 0)) * 0xbf58476d1ce4e5b9ull;
    }
    key = (key ^ r.depth_buffer.DepthAddress()) * 0xbf58476d1ce4e5b9ull;
    for (const auto* stage : pipeline.GetStages()) {
        for (u32 i = 0; stage && i < stage->images.size(); ++i) {
            key = (key ^ stage->images[i].GetSharp(*stage).Address()) * 0x94d049bb133111ebull;
        }
    }
    return key | 1;
}

// Why native draws stay emulated, by reason, per table: each reason is printed the first time,
// the counts by reason every 4096 refusals of the table. Stage A and stage B both count, with
// atomics; a lock only claims a new reason or prints.
enum NativeRefusalTable : u32 {
    RefusedFullscreenA,
    RefusedIndexedA,
    RefusedFullscreenB,
    RefusedIndexedB,
    RefusedDispatch,
};
void NativeRefused(NativeRefusalTable table, const char* reason) {
    static constexpr const char* names[] = {"fullscreen draw (stage A)", "indexed draw (stage A)",
                                            "fullscreen draw (stage B)", "indexed draw (stage B)",
                                            "dispatch"};
    struct Reason {
        std::atomic<const char*> name{};
        std::atomic<u64> count{};
    };
    static std::array<std::array<Reason, 32>, 5> reasons{};
    static std::array<std::atomic<u64>, 5> totals{};
    static std::mutex mutex; // only to claim a reason's slot and to print the counts
    for (auto& slot : reasons[table]) {
        const char* name = slot.name.load(std::memory_order_acquire);
        if (!name) {
            std::scoped_lock lock{mutex};
            name = slot.name.load(std::memory_order_relaxed);
            if (!name) {
                slot.name.store(reason, std::memory_order_release);
                name = reason;
                std::printf("Native renderer: a %s stays emulated (%s)\n", names[table], reason);
            }
        }
        if (name == reason || std::strcmp(name, reason) == 0) {
            slot.count.fetch_add(1, std::memory_order_relaxed);
            break;
        }
    }
    const u64 total = totals[table].fetch_add(1, std::memory_order_relaxed) + 1;
    if ((total & 0xfff) == 0) {
        std::scoped_lock lock{mutex};
        std::printf("Native renderer: %s refusals %llu:", names[table], (unsigned long long)total);
        for (const auto& slot : reasons[table]) {
            if (const char* name = slot.name.load(std::memory_order_acquire)) {
                std::printf(" %s %llu,", name, (unsigned long long)slot.count.load(std::memory_order_relaxed));
            }
        }
        std::printf("\n");
    }
}

// One native draw in this many is also drawn by the emulation and compared (SPARTAN_NATIVE_VERIFY).
// SPARTAN_NATIVE_VERIFY_EVERY lowers it: a race test checks nearly every draw of a pass.
u32 NativeVerifyEvery() {
    static const u32 every = [] {
        const char* value = std::getenv("SPARTAN_NATIVE_VERIFY_EVERY");
        const unsigned long n = value ? std::strtoul(value, nullptr, 10) : 0;
        return n >= 1 && n <= 4096 ? u32(n) : 256u;
    }();
    return every;
}

// The offset alignment of bytes a native draw binds from the constant ring or the arena mirror.
u64 NativeAlignment(const Instance& instance) {
    return std::max<u64>(instance.StorageMinAlignment(), instance.UniformMinAlignment());
}
} // namespace

std::pair<const VideoCore::Buffer*, u64> Rasterizer::ObtainMeshRange(VAddr address, u32 size) {
    // Native meshes draw the same vertex and index ranges every frame (100 % repeats measured):
    // the resident arena and offset of a range stay valid (arenas are never moved or released) as
    // long as the CPU did not change its pages, which ObtainBuffer would upload.
    // SPARTAN_DIAG_MESH_VERIFY=1 (diagnosis, off by default): the captured frame checks its ranges.
    static const bool verify = [] {
        const char* env = std::getenv("SPARTAN_DIAG_MESH_VERIFY");
        return env && env[0] == '1';
    }();
    const auto verified = [&](std::pair<const VideoCore::Buffer*, u64> range) {
        if (verify && FrameCapture::IsRecording()) {
            VerifyMeshRange(range.first, range.second, address, size);
        }
        return range;
    };
    // SPARTAN_NATIVE_MESH_CACHE=0: this cache off with the arena mirror on, to tell the two apart.
    static const bool cache_off = [] {
        const char* env = std::getenv("SPARTAN_NATIVE_MESH_CACHE");
        return env && env[0] == '0';
    }();
    // The cache is on only with the arena mirror, which it was measured with. The ring alone is not
    // the mirror: the probe sets the table only when its hook is installed.
    if (cache_off || !arena_mirror_buffer || !SpartanArena::table.load(std::memory_order_relaxed)) {
        return verified(buffer_cache.ObtainBuffer(address, size, false, false, true));
    }
    const u64 key = address ^ (u64(size) << 44);
    if (const auto it = mesh_ranges.find(key);
        it != mesh_ranges.end() && it->second.address == address && it->second.size == size &&
        !buffer_cache.IsRegionCpuModified(address, size)) {
        mesh_range_hits.fetch_add(1, std::memory_order_relaxed);
        return verified({it->second.buffer, it->second.offset});
    }
    const auto [buffer, offset] = buffer_cache.ObtainBuffer(address, size, false, false, true);
    mesh_ranges[key] = {address, size, buffer, offset};
    mesh_range_misses.fetch_add(1, std::memory_order_relaxed);
    return verified({buffer, offset});
}

// SPARTAN_DIAG_MESH_VERIFY=1 with SPARTAN_CAPTURE_TRIGGER: a native mesh's vertex or index range
// as the GPU will read it (the arena) against the guest's bytes, once per range in the captured
// frame. Called before the draw's pass begins (the copy ends the open one). Ranges the CPU or the
// GPU changed since are skipped: the next obtain uploads them, or the guest's copy is stale.
void Rasterizer::VerifyMeshRange(const VideoCore::Buffer* buffer, u64 offset, VAddr address, u32 size) {
    static std::unordered_set<u64> checked;
    static u32 ranges = 0, mismatched = 0;
    if (size == 0 || !checked.insert(address ^ (u64(size) << 40)).second ||
        !memory->IsValidGpuMapping(address, size) || buffer_cache.IsRegionCpuModified(address, size) ||
        buffer_cache.IsRegionGpuModified(address, size) || texture_cache.ReadbackBlocksRead(address, size)) {
        return;
    }
    const auto staging = runtime.GetStagingPool().Request(size, VideoCore::MemoryType::HostCached, 16);
    const vk::BufferCopy copy{.srcOffset = offset, .dstOffset = staging.offset, .size = size};
    runtime.CopyBuffer(buffer, staging.buffer, std::span{&copy, 1});
    scheduler.Finish();
    staging.Invalidate();
    const auto* guest = reinterpret_cast<const u8*>(address);
    u32 differ = 0, first_diff = 0;
    for (u32 i = 0; i < size; ++i) {
        if (staging.mapped[i] != guest[i] && differ++ == 0) {
            first_diff = i;
        }
    }
    ++ranges;
    if (differ != 0 && ++mismatched <= 64) {
        std::printf("Mesh verify: %#llx + %u: %u bytes differ, first at +%u (arena %02x%02x%02x%02x, guest "
                    "%02x%02x%02x%02x)\n",
                    (unsigned long long)address, size, differ, first_diff, staging.mapped[first_diff],
                    staging.mapped[std::min(first_diff + 1, size - 1)],
                    staging.mapped[std::min(first_diff + 2, size - 1)],
                    staging.mapped[std::min(first_diff + 3, size - 1)], guest[first_diff],
                    guest[std::min(first_diff + 1, size - 1)], guest[std::min(first_diff + 2, size - 1)],
                    guest[std::min(first_diff + 3, size - 1)]);
    }
    if (ranges % 256 == 0) {
        std::printf("Mesh verify: %u ranges checked, %u differ\n", ranges, mismatched);
    }
}

bool Rasterizer::ArenaMirror(VAddr address, u64 bytes, vk::Buffer& buffer, u32& offset) const {
    u64 at;
    if (!arena_copy || !arena_mirror_buffer || !SpartanArena::Lookup(*arena_copy, address, bytes, at)) {
        return false;
    }
    if (at % NativeAlignment(instance) != 0) {
        ++arena_mirror_misaligned;
        return false;
    }
    ++arena_mirror_hits;
    buffer = arena_mirror_buffer->Handle();
    offset = u32(at);
    return true;
}

const u8* Rasterizer::MirrorBytes(vk::Buffer buffer, u32 offset) const {
    return arena_mirror_buffer && buffer == arena_mirror_buffer->Handle()
               ? arena_mirror_buffer->mapped_data.data() + offset
               : nullptr;
}

// Stage A: `sharp`'s bytes into the constant ring (the stream path of CollectRingBindings: small,
// read-only, not written by the GPU now or by work queued for stage B, no pending readback).
bool Rasterizer::CopyNativeConstants(const AmdGpu::Buffer& sharp, u32& offset, u32& size, vk::Buffer& buffer,
                                     bool bones) {
    const VAddr address = sharp.base_address;
    return address != 0 &&
           CopyNativeConstants(address, memory->ClampRangeSize(address, sharp.GetSize()), offset, size, buffer, bones);
}

bool Rasterizer::CopyNativeConstants(VAddr address, u64 bytes, u32& offset, u32& size, vk::Buffer& buffer,
                                     bool bones, const char* what) {
    if (!constant_ring || SpartanToggle::Disabled(SpartanToggle::ConstantRing)) {
        return false;
    }
    // The depth kinds' bones up to 1 MiB too, as the materials' (22 to 24 KB in some levels);
    // SPARTAN_NATIVE_BONES=0: 16 KB.
    if (bytes == 0 || bytes > (NativeBones() ? 1_MB : VideoCore::BufferCache::STREAM_THRESHOLD) ||
        buffer_cache.IsRegionGpuModified(address, bytes) || PendingWriteOverlaps(address, bytes) ||
        texture_cache.ReadbackBlocksRead(address, bytes)) {
        return false;
    }
    // In the engine's frame arenas: the pass submit already copied them (arena mirror).
    if (ArenaMirror(address, bytes, buffer, offset)) {
        size = u32(bytes);
        return true;
    }
    buffer = vk::Buffer{};
    // Submeshes of one model share their bones: reuse a recent copy of the same bytes. Recent: the
    // ring overwrites a region only after its whole capacity is allocated again.
    struct RecentCopy {
        VAddr address;
        u64 bytes, end;
        u32 offset;
        u64 epoch;
    };
    const u64 epoch = liverpool->memory_epoch;
    // Two lists: constants change on almost every draw and would push the bones out of a shared one.
    static std::array<RecentCopy, 16> recents[2]{};
    static u32 recent_nexts[2]{};
    auto& recent = recents[bones];
    u32& recent_next = recent_nexts[bones];
    for (u32 i = 0; i < recent.size(); ++i) {
        RecentCopy r = recent[i];
        if (r.address == address && r.bytes == bytes &&
            constant_ring->Position() - r.end < ConstantRing::Capacity / 32 &&
            (r.epoch == epoch ||
             std::memcmp(constant_ring->Data(r.offset), reinterpret_cast<const void*>(address), bytes) == 0)) {
            recent[i].epoch = r.epoch = epoch;
            // A hit in the older half is listed again: a long run of draws with one bone palette
            // would lose its copy after 16 others and copy the palette once more.
            if ((recent_next - 1 - i) % recent.size() >= recent.size() / 2) {
                recent[recent_next++ % recent.size()] = r;
            }
            offset = r.offset;
            size = u32(bytes);
            return true;
        }
    }
    const auto at = constant_ring->Allocate(bytes, NativeAlignment(instance));
    if (!at) {
        return false;
    }
    if (SpartanStats::enabled) {
        texture_cache.NoteReadbackTouch(address, bytes, what, "CopyNativeConstants");
    }
    memory->CopySparseMemory(address, constant_ring->Data(*at), bytes);
    constant_ring->Flush(*at, bytes);
    recent[recent_next++ % recent.size()] = {address, bytes, constant_ring->Position(), u32(*at), epoch};
    offset = u32(*at);
    size = u32(bytes);
    return true;
}

namespace {
// A native pass's vertex inputs, read from this draw's fetch shader (each model points to its own).
// `bone_semantic`: the bone indices' semantic (signed integers or integer bits in floats; the other
// inputs are floats). `velocity`: the velocity pass (position, then optionally the two normals and
// the bones, semantics 1-2 and 3-4, each pair whole); otherwise the semantics must be 0, 1, ... in
// fetch order. False when any input is not what the native shader reads.
// `known`: the fetch shader and V#s a draw-preparation worker read for this draw, which the
// emulation's pipeline lookup checked against guest memory just before (materials): no parse and no
// guest reads here. Without V#s (`sharps` null) only the parse is saved: they are read here.
// `any_format`: a material's inputs, which have no bone semantic (`bone_semantic` is not read).
struct KnownInputs {
    const Shader::Gcn::FetchShaderData* fetch;
    const AmdGpu::Buffer* sharps;
};
// Why the last ReadVelocityInputs on this thread returned false (the coverage log's detail line).
thread_local const char* input_refusal = nullptr;
bool ReadVelocityInputs(const Shader::Info& vs, std::span<const u32> ud, Core::MemoryManager* memory,
                        std::array<AmdGpu::Buffer, 16>& inputs, std::array<u8, 16>& locations, u8& count,
                        s8& vertex_offset_sgpr, u32 bone_semantic = 4, bool velocity = true,
                        const KnownInputs* known = nullptr, bool any_format = false) {
    const auto refuse = [](const char* why) {
        input_refusal = why;
        return false;
    };
    const Shader::Gcn::FetchShaderData* parsed = nullptr;
    if (!known) {
        // The reference pipeline's Info reads this draw's user data while the fetch shader is parsed.
        auto& n = Shader::Info::num_ud_snapshots;
        if (n >= Shader::Info::MaxUdSnapshots) {
            return refuse("user data snapshots full");
        }
        Shader::Info::ud_snapshots[n++] = {&vs, ud.data(), u32(ud.size()), nullptr, 0, vs.pgm_base};
        parsed = Shader::Gcn::FindFetchShader(vs);
        --n;
    }
    const Shader::Gcn::FetchShaderData* fetch = known ? known->fetch : parsed;
    if (!fetch || fetch->attributes.empty() || fetch->attributes.size() > inputs.size()) {
        return refuse(!fetch ? "no fetch shader" : fetch->attributes.empty() ? "no attributes" : "too many attributes");
    }
    u32 semantics = 0;
    u64 stream_bytes = 0;
    for (u32 i = 0; i < fetch->attributes.size(); ++i) {
        const auto& a = fetch->attributes[i];
        if (a.semantic >= (velocity ? 5u : 16u) || (semantics & (1u << a.semantic)) || a.instance_data != 0 ||
            (velocity && a.inst_offset != 0) || a.data_format != 0 || u32(a.sgpr_base) + 1 >= ud.size()) {
            return refuse(a.instance_data != 0 ? "instance data"
                          : a.data_format != 0 ? "fetch data format"
                          : (semantics & (1u << a.semantic)) ? "repeated semantic"
                                                              : "semantic or user data");
        }
        semantics |= 1u << a.semantic;
        const VAddr table = VAddr(ud[a.sgpr_base]) | (VAddr(ud[a.sgpr_base + 1]) << 32);
        auto& v = inputs[i];
        if (known && known->sharps) {
            v = known->sharps[i];
        } else if (table == 0 || !SpartanGuest::Read(&v, table + a.dword_offset * 4u, sizeof(v))) {
            return refuse("V# table not readable");
        }
        if (v.GetSize() == 0 ||
            LiverpoolToVK::SurfaceFormat(v.GetDataFmt(), v.GetNumberFmt()) == vk::Format::eUndefined ||
            !IsKnownFormat(v.GetDataFmt(), v.GetNumberFmt())) { // a stale V# reads as an unknown format
            return refuse(v.GetSize() == 0 ? "empty V#" : "V# format");
        }
        // An interleaved attribute's place in the vertex (the fetch instruction's offset).
        v.base_address = v.base_address + a.inst_offset;
        // Bone indices as signed integers or as integer bits in floats; the other inputs as floats.
        const auto number = v.GetNumberFmt();
        const bool float_input = number == AmdGpu::NumberFormat::Float ||
                                 number == AmdGpu::NumberFormat::Unorm ||
                                 number == AmdGpu::NumberFormat::Snorm;
        // Materials (no bone semantic) read every input through the emulation's translated vertex
        // shader, with the V#'s own format: any format it maps is fine there.
        if (!any_format && (a.semantic == bone_semantic
                                ? number != AmdGpu::NumberFormat::Sint && number != AmdGpu::NumberFormat::Float
                                : !float_input)) {
            return refuse("number format");
        }
        if (!velocity && a.semantic != i) {
            return refuse("semantics out of order");
        }
        locations[i] = a.semantic;
        stream_bytes += v.GetSize();
    }
    // DrawNativeMesh binds one buffer per group of interleaved or adjacent streams.
    if (!(semantics & 1u) ||
        (velocity && ((semantics & 6u) == 2u || (semantics & 6u) == 4u || (semantics & 24u) == 8u ||
                      (semantics & 24u) == 16u)) ||
        stream_bytes > (64ull << 20) ||
        std::ranges::any_of(std::span{inputs.data(), fetch->attributes.size()}, [memory](const AmdGpu::Buffer& v) {
            return memory->ClampRangeSize(v.base_address, v.GetSize()) != v.GetSize();
        })) {
        return refuse(!(semantics & 1u) ? "no position"
                      : stream_bytes > (64ull << 20) ? "streams over 64 MiB"
                      : velocity && ((semantics & 6u) == 2u || (semantics & 6u) == 4u ||
                                     (semantics & 24u) == 8u || (semantics & 24u) == 16u)
                          ? "velocity semantics"
                          : "streams not mapped");
    }
    count = u8(fetch->attributes.size());
    vertex_offset_sgpr = fetch->vertex_offset_sgpr;
    return true;
}
} // namespace

void Rasterizer::ReportEmulatedDraws(u32 frames) {
    static std::array<u64, 64> reported{};
    if (!frames) {
        return;
    }
    std::printf("Native coverage, emulated draws per frame:");
    for (u32 i = 0; i < emulated_reasons.size(); ++i) {
        const char* where = emulated_reasons[i].where.load(std::memory_order_acquire);
        if (!where) {
            break;
        }
        const u64 count = emulated_reasons[i].count.load(std::memory_order_relaxed);
        if (count != reported[i]) {
            std::printf(" %s: %s %.1f,", where, emulated_reasons[i].why.load(std::memory_order_relaxed),
                        double(count - reported[i]) / frames);
            reported[i] = count;
        }
    }
    std::printf("\n");
    Runtime::ReportImageCopies(frames);
}

bool Rasterizer::MaterialEligible(const GraphicsPipeline& pipeline, bool depth_only, const char** reason) {
    const auto& key = pipeline.GetGraphicsKey();
    const char* refused = nullptr;
    if (key.num_color_attachments < 1 && !depth_only) {
        refused = "pipeline: no color target";
    } else {
        // Per pipeline: why it cannot draw natively, or nullptr. Stage A only; one slot per
        // pipeline address (a pipeline that lost its slot is checked again).
        struct Known {
            const GraphicsPipeline* pipeline;
            const char* refused;
        };
        static std::array<Known, 4096> known{};
        auto& slot = known[(reinterpret_cast<uintptr_t>(&pipeline) >> 4) * 0x9e3779b97f4a7c15ull >> 52];
        if (slot.pipeline == &pipeline) {
            refused = slot.refused;
        } else {
            refused = key.num_samples != 1 && !NativeMsaa()         ? "pipeline: multisampled"
                      : key.motion_vectors                          ? "pipeline: motion vectors"
                                                                    : nullptr;
            for (u32 i = 0; !refused && i < Shader::MaxStageTypes - 1; ++i) {
                const auto* stage = pipeline.GetStages()[i];
                if (!stage) {
                    continue;
                }
                if (i != u32(Shader::SwStage::Fragment) && i != u32(Shader::SwStage::Vertex)) {
                    refused = "pipeline: geometry or tessellation stage";
                } else if (stage->uses_dma) {
                    refused = "pipeline: DMA";
                } else if (stage->images.size() > 16) { // BindMaterial's per-stage sets hold 16
                    refused = "pipeline: more than 16 images";
                } else if (stage->samplers.size() > 16) {
                    refused = "pipeline: more than 16 samplers";
                }
                for (const auto& b : stage->buffers) {
                    refused = refused             ? refused
                              : b.is_written      ? "pipeline: written buffer"
                              : b.IsSpecial() && b.buffer_type != Shader::BufferType::ClipPlanes
                                  ? "pipeline: special buffer"
                                  : nullptr;
                }
                for (const auto& image : stage->images) {
                    refused = refused          ? refused
                              : image.is_written ? "pipeline: written image"
                              : image.mip_fallback_mode != Shader::MipStorageFallbackMode::None
                                  ? "pipeline: mip fallback"
                                  : nullptr;
                }
            }
            slot = {&pipeline, refused};
        }
    }
    if (reason) {
        *reason = refused;
    }
    return !refused;
}

void Rasterizer::BindCachedBuffer(const Shader::BufferResource& desc, VAddr address, u64 size, u32 slot) {
    const auto [buffer, offset] = buffer_cache.ObtainBuffer(address, size, desc.is_written, desc.is_formatted);
    const u64 offset_aligned = Common::AlignDown(offset, instance.StorageMinAlignment());
    const u64 adjust = offset - offset_aligned;
    push_data.AddOffset(slot, adjust);
    buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
    bound_buffers.emplace_back(buffer, offset, size, desc.is_written);
    if (desc.is_written) {
        // Raw storage-buffer writes can also make an aliased cached image stale.
        texture_cache.InvalidateMemoryFromGPU(address, size);
    }
    needs_barrier |= runtime.IsBufferAccessed(buffer, offset, size, desc.is_written);
}

VideoCore::ImageId Rasterizer::FindImageMemoized(ImageDescCacheEntry& entry, u64 generation) {
    if (entry.found_generation == generation) {
        if (entry.found_id) {
            texture_cache.MarkFound(entry.found_id); // the access tick FindImage sets
        }
        return entry.found_id;
    }
    VideoCore::TextureCache::ImageDesc found = entry.desc;
    const VideoCore::ImageId image_id = texture_cache.FindImage(found);
    if (generation == texture_cache.RegistryGeneration()) {
        entry.found_generation = generation;
        entry.found_id = image_id;
        entry.found_desc = found;
        entry.view_memo = {};
    }
    return image_id;
}

namespace {
// The color targets' addresses (0 for an unbound slot).
std::array<VAddr, 8> ColorAddresses(const AmdGpu::Regs& regs) {
    std::array<VAddr, 8> out{};
    for (u32 cb = 0; cb < out.size() && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        out[cb] = regs.color_buffers[cb] ? regs.color_buffers[cb].Address() : 0;
    }
    return out;
}

// SPARTAN_NATIVE_STEADY: 0 checks a material's textures again in every pass, 2 checks them on every
// reuse across passes too and reports a reuse that was wrong.
int NativeSteady() {
    static const int mode = [] {
        const char* v = std::getenv("SPARTAN_NATIVE_STEADY");
        return v && *v ? std::atoi(v) : 1;
    }();
    return mode;
}

/// The sharps of two sets with the same SharpsHash: read and compared only while checking
/// (SPARTAN_NATIVE_STEADY=2).
template <typename Sharp>
bool SameSharps(const Sharp* kept, const Sharp* sharps, u32 count) {
    if (NativeSteady() != 2 || std::memcmp(kept, sharps, count * sizeof(Sharp)) == 0) [[likely]] {
        return true;
    }
    std::printf("Native renderer: two texture or sampler sets share a key\n");
    return false;
}
} // namespace

u64 Rasterizer::MaterialTargetsId(const std::array<VAddr, 8>& colors, VAddr depth) {
    std::array<VAddr, 9> at;
    std::ranges::copy(colors, at.begin());
    at[8] = depth;
    if (const auto& last = material_targets[last_material_targets]; last.id && last.at == at) {
        return last.id;
    }
    u64 hash = 0;
    for (const VAddr address : at) {
        hash = (hash ^ address) * 0x9e3779b97f4a7c15ull;
    }
    last_material_targets = u32(hash >> 58);
    auto& slot = material_targets[last_material_targets];
    if (!slot.id || slot.at != at) {
        slot.at = at;
        slot.id = ++material_target_ids;
    }
    return slot.id;
}

bool Rasterizer::BindMaterial(const GraphicsPipeline& pipeline, bool unmarked, const PreparedDraw* prepared) {
    // The open pass this draw goes into, when the draw before it left one with the same targets:
    // within it, a set of textures found settled needs no look at its images again.
    const auto colors_at = ColorAddresses(Regs());
    const VAddr depth_at = Regs().depth_buffer.DepthAddress();
    const u64 open_pass = !unmarked && native_continues &&
                                  scheduler.IsRenderingPass(native_run_pass) &&
                                  depth_at == native_run_depth && colors_at == native_run_colors_at
                              ? native_run_pass + 1
                              : 0;
    // Across passes: a set whose images were never written by the GPU stays settled while none of
    // them changes (SteadyGeneration) and the draw has the targets it was checked against. In a
    // block of parallel recording the layouts go to the block's shadow, which moves no generation.
    const u64 targets = !unmarked && NativeSteady() && !runtime.InBlock() ? MaterialTargetsId(colors_at, depth_at) : 0;
    const u64 first_generation = texture_cache.RegistryGeneration();
    bool reused = false; // some set's images are not in `bound`
    bind_refused_sampled = false;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    push_data = MakeUserData(Regs());
    // This call's lookups in the T# description cache start a new epoch, as BindTextures does.
    // Without it, when BindTextures rarely runs, the entries it pinned send this call's misses to
    // the overflow list, which only BindTextures clears, and the 65th lookup throws bad_alloc.
    image_desc_overflow.clear();
    ++bind_epoch;
    // The samplers' bias, as the emulation's binder sets it: the scene mip bias for G-buffer
    // passes, or the temporal upscaler's texture detail on scene-depth draws that add color.
    float bias = 0.0f;
    if (!SpartanToggle::Disabled(SpartanToggle::SceneMipBias) &&
        std::popcount(pipeline.GetGraphicsKey().mrt_mask & 0xff) >= 5) {
        bias = upscaler->SceneMipBias();
    }
    const bool fsr_textures = upscaler->FsrSceneTextures();
    if (bias == 0.0f && upscaler->Enabled() &&
        ((camera_motion->ViewProjectionCamera() && camera_motion->SceneOpen()) || fsr_textures) &&
        scene_depth_address != 0) {
        const auto& r = Regs();
        if (r.depth_buffer.DepthAddress() == scene_depth_address && !r.depth_control.depth_write_enable &&
            r.num_indices > 4 && r.color_buffers[0]) {
            const int lod = fsr_textures ? SpartanSettings::Get().fsr_lod.load()
                                         : SpartanSettings::Get().taa_lod.load();
            bias = -float(lod) / 100.0f;
        }
    }
    const u64 sampler_epoch = texture_cache.SamplerEpoch(); // read once: the sampler sets compare it
    Shader::Backend::Bindings binding{};
    boost::container::static_vector<VideoCore::Image*, Shader::NUM_IMAGES> bound;
    // PrepareRenderState's G-buffer test (it runs after this on the native path).
    const bool gbuffer = camera_motion->Enabled() && std::popcount(pipeline.GetGraphicsKey().mrt_mask) >= 5 &&
                         Regs().depth_buffer.DepthValid();
    // An unmarked depth pre-pass draw: the main camera in its vertex constants, as BindBuffers
    // gives them to camera motion and the upscaler (PrepareRenderState set what to look for).
    const auto scan_constants = [&](const Shader::Info& stage, u32 index, const float* data, u64 size,
                                    u32 source) {
        if (!unmarked || stage.sw_stage != Shader::SwStage::Vertex || size < 64) {
            return;
        }
        if (scan_camera) {
            camera_motion->OnCameraCandidate(data, u32(size), scan_size[0], scan_size[1], source);
        }
        if (prepass_depth && index == 1) {
            camera_motion->OnViewProjection(data, prepass_depth);
        }
    };
    for (const auto* stage : pipeline.GetStages()) {
        if (!stage) {
            continue;
        }
        stage->PushUd(binding, push_data);
        // The stage's flattened user data, looked up once: GetSharp reads it per T# and S#.
        const struct {
            std::span<const u32> flat;
            std::span<const u32> FlatUserData() const noexcept {
                return flat;
            }
        } ud{stage->FlatUserData()};
        for (u32 b = 0; b < stage->buffers.size(); ++b) {
            const auto& desc = stage->buffers[b];
            const RingBinding* ring = desc.IsSpecial() ? nullptr : FindRingBinding(*stage, b);
            if (desc.IsSpecial()) {
                // Clip planes: none enabled (checked on stage A), so a null descriptor.
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else if (ring) {
                // The main camera of the G-buffer pass, as BindBuffers gives it to camera motion.
                if (ring->size == 864 && gbuffer) { // the ring's copy: the guest's bytes may be newer
                    camera_motion->OnConstants(reinterpret_cast<const float*>(constant_ring->Data(ring->offset)));
                }
                scan_constants(*stage, b, reinterpret_cast<const float*>(constant_ring->Data(ring->offset)),
                               ring->size, 0);
                push_data.AddOffset(binding.buffer, 0);
                buffer_infos.emplace_back(constant_ring->Handle(), ring->offset, ring->size);
            } else {
                // Not copied on stage A (large, written by the GPU, a write pending, the ring
                // full): the buffer cache, as BindBuffers binds it.
                const auto vsharp = desc.GetSharp(*stage);
                if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else if (!unmarked) {
                    // An engine material binds only what stage A copied (PostDraw): read here, its
                    // bones would be later than the draw.
                    bind_refusal = "buffer not in the ring";
                    return false;
                } else if (SpartanDepthOfField::IsComposite(stage->pgm_hash, b, vsharp.GetSize()) &&
                           DepthOfFieldOff()) {
                    // BindBuffers binds a changed copy of these; only the ring copy is changed here.
                    bind_refusal = "depth of field constants not in the ring";
                    return false;
                } else {
                    const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
                    // OnConstants reads 768 bytes: only when that many are mapped.
                    if (vsharp.GetSize() == 864 && gbuffer && size >= 768 &&
                        memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                        camera_motion->OnConstants(reinterpret_cast<const float*>(vsharp.base_address));
                    }
                    if (memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                        // The scan reads up to 1072 bytes: only as many as are mapped.
                        scan_constants(*stage, b, reinterpret_cast<const float*>(vsharp.base_address),
                                       std::min<u64>(size, 1072), 1);
                    }
                    BindCachedBuffer(desc, vsharp.base_address, size, binding.buffer);
                    if (FirstCacheBuffer(stage->pgm_hash, b, size)) {
                        std::printf("Native renderer: an unmarked draw binds buffer %u of shader %016llx "
                                    "(%llu bytes, %s) from the buffer cache\n",
                                    b, (unsigned long long)stage->pgm_hash, (unsigned long long)size,
                                    size > VideoCore::BufferCache::STREAM_THRESHOLD ? "large"
                                    : buffer_cache.IsRegionGpuModified(vsharp.base_address, size)
                                        ? "written by the GPU"
                                        : "a write pending or the ring full");
                    }
                }
            }
            set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                                  .descriptorType = vk::DescriptorType::eStorageBuffer,
                                  .pBufferInfo = &buffer_infos.back()});
            ++binding.buffer;
        }
        // The stage's textures: a material draws with the same T#s again and again, so the found
        // images and views are kept per T# set while the image registry stays the same.
        struct StageTextures {
            const Shader::Info* stage = nullptr;
            u64 generation = ~0ull;
            u32 count = 0;
            u64 key = 0; ///< SharpsHash of `tsharps`: a hit compares it, not their bytes
            u32 depth_reads = 0; ///< bit per T#: a depth image an unmarked draw reads (looked up per draw)
            u32 depth_samplers = 0; ///< bit per S# of the stage: it compares depth
            /// The `open_pass` and TextureCache::InvalidationGeneration all its images were last
            /// found up to date and in their layout in.
            u64 settled_pass = 0, settled_writes = 0;
            /// The same across passes: MaterialTargetsId (0: not settled) and TextureCache::
            /// SteadyGeneration of the last check, and when it touched the images.
            u64 steady_targets = 0, steady_generation = 0, steady_tick = 0, steady_gc_tick = 0;
            // A reuse reads what is above and the views only.
            std::array<vk::ImageView, 16> views{};
            std::array<VideoCore::ImageId, 16> ids{};
            std::array<VideoCore::SubresourceRange, 16> ranges{};
            std::array<const void*, 16> backings{}; ///< the image's backing each view belongs to
            std::array<AmdGpu::Image, 16> tsharps{};
        };
        // 4096 sets: with 1024 about 17% of a city scene's lookups missed (more sets than slots),
        // and each miss looked up every texture again.
        thread_local auto texture_sets_owned = std::make_unique<std::array<StageTextures, 4096>>();
        auto& texture_sets = *texture_sets_owned;
        const u32 num_images = u32(stage->images.size());
        ASSERT(num_images <= 16); // MaterialEligible keeps wider stages emulated
        const u32 num_samplers = u32(stage->samplers.size());
        ASSERT(num_samplers <= 16); // as the images
        if (num_images == 0 && num_samplers == 0) {
            continue; // most vertex stages: no set to look up
        }
        // The T#s and S#s a draw-preparation worker read from the same flattened user data.
        const PreparedStage* known = nullptr;
        for (u32 i = 0; prepared && i < prepared->num_stages; ++i) {
            const auto& candidate = prepared->stages[i];
            if (&candidate.program->info == stage && candidate.num_images == num_images &&
                candidate.num_samplers == num_samplers) {
                known = &candidate;
                break;
            }
        }
        std::array<AmdGpu::Image, 16> read_tsharps;
        for (u32 i = 0; !known && i < num_images; ++i) {
            read_tsharps[i] = stage->images[i].GetSharp(ud);
        }
        const AmdGpu::Image* tsharps = known ? known->image_sharps : read_tsharps.data();
        const u64 stage_key = reinterpret_cast<uintptr_t>(stage) * 0x9e3779b97f4a7c15ull;
        const u64 images_key = known ? known->images_hash : SharpsHash(tsharps, num_images);
        const u64 hash = (stage_key ^ images_key) *
                         0xbf58476d1ce4e5b9ull;
        const u64 generation = texture_cache.RegistryGeneration();
        auto& set = texture_sets[(hash >> 32) % texture_sets.size()];
        const bool hit = set.stage == stage && set.generation == generation && set.count == num_images &&
                         set.key == images_key && SameSharps(set.tsharps.data(), tsharps, num_images);
        if (!hit) {
            set = {.stage = stage, .generation = generation, .count = num_images, .key = images_key};
            std::copy_n(tsharps, num_images, set.tsharps.begin());
            for (u32 i = 0; i < num_samplers; ++i) {
                set.depth_samplers |= u32(stage->samplers[i].is_depth) << i;
            }
        }
        // Read before the images: a write that comes while they are looked at unsettles the set.
        const u64 writes = texture_cache.InvalidationGeneration();
        const u64 steady = texture_cache.SteadyGeneration();
        const u64 tick = scheduler.CurrentTick(), gc_tick = texture_cache.GcTick();
        const bool in_pass = hit && open_pass && set.settled_pass == open_pass && set.settled_writes == writes;
        // Checked again before ResolveOverlap takes an image as unused (32 ticks) and the garbage
        // collector as old (SteadyTicks), not all sets in the same frame.
        const bool across = hit && targets && set.steady_targets == targets && set.steady_generation == steady &&
                            tick - set.steady_tick < 16 + (hash >> 32) % 8 &&
                            gc_tick - set.steady_gc_tick < VideoCore::TextureCache::SteadyTicks;
        const bool verify_steady = across && NativeSteady() == 2;
        const bool settled = (in_pass || across) && !verify_steady;
        reused |= settled && num_images != 0;
        if (SpartanStats::enabled && num_images != 0) {
            (!settled ? texture_sets_checked : across ? texture_sets_steady : texture_sets_in_pass)
                .fetch_add(1, std::memory_order_relaxed);
        }
        bool plain = open_pass && !needs_barrier; // only up-to-date images in their layout so far
        bool held = targets != 0; // only up-to-date images held steady so far
        const auto& r = Regs();
        for (u32 i = 0; settled && i < num_images; ++i) {
            image_infos.emplace_back(VK_NULL_HANDLE, set.views[i], vk::ImageLayout::eShaderReadOnlyOptimal);
            set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                                  .descriptorType = vk::DescriptorType::eSampledImage,
                                  .pImageInfo = &image_infos.back()});
        }
        for (u32 i = 0; !settled && i < num_images; ++i) {
            const auto& image_desc = stage->images[i];
            const auto& tsharp = tsharps[i];
            vk::ImageView view{};
            vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal;
            const bool valid =
                tsharp.Address() != 0 && tsharp.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid &&
                memory->IsValidGpuMapping(tsharp.Address(), 0) &&
                IsKnownFormat(tsharp.GetDataFmt(), tsharp.GetNumberFmt());
            bool target = tsharp.Address() == r.depth_buffer.DepthAddress();
            for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
                target |= r.color_buffers[cb] && tsharp.Address() == r.color_buffers[cb].Address();
            }
            if (valid) {
                VideoCore::ImageId image_id = set.ids[i];
                // A depth image read is looked up on every draw (its view follows the image's
                // backing through the view memo); the set's other images are remembered. So is
                // a T# over a target's memory: FindTexture brings another image there up to date.
                // The image's backing changes without a registry change: its view is found again.
                const bool image_hit = hit && !(set.depth_reads >> i & 1) && !target &&
                                       (!image_id || texture_cache.GetImage(image_id).backing == set.backings[i]);
                if (!image_hit) {
                    // The emulation's memo of this T#: FindImage only after the registry changed.
                    auto& entry = CachedImageDescEntry(tsharp, image_desc);
                    image_id = FindImageMemoized(entry, generation);
                    const bool memo = entry.found_generation == generation && entry.found_id == image_id;
                    const VideoCore::TextureCache::ImageDesc desc = memo ? entry.found_desc : entry.desc;
                    if (image_id) {
                        texture_cache.UpdateImage(image_id);
                        set.views[i] =
                            *texture_cache.FindTexture(image_id, desc, memo ? &entry.view_memo : nullptr).image_view;
                        set.ranges[i] = desc.view_info.range;
                        set.backings[i] = texture_cache.GetImage(image_id).backing;
                    }
                    set.ids[i] = image_id;
                    if (generation != texture_cache.RegistryGeneration()) {
                        set.stage = nullptr; // FindImage moved the registry: do not keep this set
                    }
                }
                auto* image = image_id ? &texture_cache.GetImage(image_id) : nullptr;
                if (image_hit && image) {
                    texture_cache.MarkFound(image_id); // a set hit skips the lookup and its access tick
                }
                // An unmarked draw that samples a stencil image reads it as BindTextures does:
                // through its depth image (the stencil view), when that is none of its targets;
                // looked up per draw (depth_reads below).
                if (unmarked && image && !target) {
                    if (const auto depth_id = texture_cache.GetAssociatedDepth(*image);
                        depth_id && !texture_cache.GetImage(depth_id).binding.is_target) {
                        const auto& entry = CachedImageDescEntry(tsharp, image_desc);
                        const VideoCore::TextureCache::ImageDesc desc =
                            entry.found_generation == generation && entry.found_id == image_id ? entry.found_desc
                                                                                                : entry.desc;
                        image_id = depth_id;
                        image = &texture_cache.GetImage(depth_id);
                        texture_cache.UpdateImage(depth_id);
                        set.views[i] = *texture_cache.FindTexture(depth_id, desc, nullptr).image_view;
                        set.ranges[i] = desc.view_info.range;
                    }
                }
                // An unmarked draw samples a depth image that is none of its targets as BindTextures
                // does: in the read-only depth layout.
                const bool depth_read = unmarked && image && image->info.props.is_depth && !target &&
                                        !image->binding.is_target;
                // An unmarked draw that samples one of its own color targets (a feedback loop), as
                // BindTextures binds it: in the attachment feedback loop layout (else general).
                // BeginRendering then sees the target bound (is_bound) and gives the attachment
                // the same layout, and the dynamic feedback loop state goes on.
                const bool feedback = unmarked && image && image->binding.is_target && image->info.num_samples == 1 &&
                                      !image->info.props.is_depth && !texture_cache.GetAssociatedDepth(*image);
                // An unmarked draw that samples another image over a target's memory (another
                // format, or a copy of the depth as color) binds it as BindTextures does: the
                // texture cache copied what the target holds into it (FindTexture above, before
                // the pass begins).
                const bool other_image = unmarked && image && target && !image->binding.is_target;
                if (!image || (target && !feedback && !other_image) || (image->info.props.is_depth && !depth_read) ||
                    texture_cache.GetAssociatedDepth(*image) ||
                    image->scene_proxy || (image->binding.is_target && !feedback) ||
                    (upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
                    set.stage = nullptr;
                    bind_refusal = !image ? "no image"
                                   : image->binding.is_target && !feedback ? "sampled target"
                                   : target && !feedback && !other_image ? "sampled target memory (another image)"
                                   : image->info.props.is_depth || texture_cache.GetAssociatedDepth(*image)
                                       ? "depth sampled"
                                   : image->scene_proxy ? "scene proxy"
                                                        : "redirected sampled";
                    // A sampled target or depth image: the pipeline may bind with other targets.
                    bind_refused_sampled =
                        image && ((image->binding.is_target && !feedback) || (target && !feedback && !other_image) ||
                                  image->info.props.is_depth || texture_cache.GetAssociatedDepth(*image));
                    // Once per shader, T# and reason: which image, and how it meets the targets.
                    if (image && FirstSeen(((stage->pgm_hash * 0x9e3779b97f4a7c15ull ^ i) * 31 ^
                                            reinterpret_cast<uintptr_t>(bind_refusal)) | 1)) {
                        std::printf("Native renderer: %s draw shader %016llx T# %u %#llx (%s): image %ux%u %s "
                                    "x%u%s%s%s%s; targets: depth %#llx, color 0 %#llx\n",
                                    unmarked ? "an unmarked" : "a material", (unsigned long long)stage->pgm_hash,
                                    i, (unsigned long long)tsharp.Address(), bind_refusal, image->info.size.width,
                                    image->info.size.height, vk::to_string(image->info.pixel_format).c_str(),
                                    image->info.num_samples, image->info.props.is_depth ? " depth" : "",
                                    texture_cache.GetAssociatedDepth(*image) ? " stencil of a depth image" : "",
                                    image->binding.is_target ? " bound as a target" : "",
                                    target ? " at a target's address" : "",
                                    (unsigned long long)r.depth_buffer.DepthAddress(),
                                    (unsigned long long)(r.color_buffers[0] ? r.color_buffers[0].Address() : 0));
                    }
                    return false;
                }
                // The prerendered video frame: BindTextures binds a filtered copy made for the draw.
                if (unmarked && SpartanHdr::IsVideoFrame(image->info.guest_address)) {
                    set.stage = nullptr; // the set is half filled: an engine material must not hit it
                    bind_refusal = "video frame";
                    return false;
                }
                if (other_image) {
                    set.stage = nullptr; // whether it is over a target depends on the draw's targets
                }
                BindImage(image_id);
                held = held && texture_cache.HoldSteady(image_id); // before the check below
                const bool up_to_date = texture_cache.IsUpToDate(image_id);
                plain &= up_to_date;
                held &= up_to_date;
                // SPARTAN_FRAME_STATS, once per shader, T# and address: a texture over memory other
                // images share (an alias copy may have filled it), and how the shader reads it.
                if (SpartanStats::enabled && True(image->flags & VideoCore::ImageFlagBits::Aliased) &&
                    FirstSeen(((stage->pgm_hash * 0x9e3779b97f4a7c15ull ^ i) * 31 ^ image->info.guest_address) | 1)) {
                    std::printf("Native renderer: shader %016llx T# %u reads aliased memory %#llx as %ux%u %s "
                                "(T# %ux%u): %s\n",
                                (unsigned long long)stage->pgm_hash, i, (unsigned long long)image->info.guest_address,
                                image->info.size.width, image->info.size.height,
                                vk::to_string(image->info.pixel_format).c_str(), tsharp.width + 1u, tsharp.height + 1u,
                                image_desc.needs_native ? "texel loads, size queries or offsets"
                                                        : "normalized sampling only");
                }
                image->binding.is_bound = 1u;
                bound.push_back(image);
                if (image_hit) {
                    texture_cache.UpdateImage(image_id); // its fast path when nothing changed
                }
                view = set.views[i];
                if (depth_read) {
                    layout = vk::ImageLayout::eDepthStencilReadOnlyOptimal;
                    // The set stays remembered (each unmarked draw sampling depth resolved all
                    // its textures again), this image looked up per draw.
                    set.depth_reads |= 1u << i;
                }
                if (feedback) {
                    set.stage = nullptr; // the layout depends on the draw's targets
                    if (instance.IsAttachmentFeedbackLoopLayoutSupported()) {
                        layout = vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT;
                        needs_barrier |= runtime.Transit(image, layout, vk::PipelineStageFlagBits2::eAllGraphics,
                                                         vk::AccessFlagBits2::eShaderRead);
                    } else {
                        layout = vk::ImageLayout::eGeneral;
                        needs_barrier |= runtime.Transit(image, layout, vk::PipelineStageFlagBits2::eAllCommands,
                                                         vk::AccessFlagBits2::eShaderRead |
                                                             vk::AccessFlagBits2::eShaderWrite);
                    }
                } else {
                    needs_barrier |= runtime.Transit(image, layout, vk::PipelineStageFlagBits2::eAllCommands,
                                                     vk::AccessFlagBits2::eShaderRead, set.ranges[i]);
                }
                image->usage.texture = 1u;
            } else {
                set.views[i] = vk::ImageView{};
                held &= tsharp.Address() == 0; // else its memory may be mapped later
            }
            image_infos.emplace_back(VK_NULL_HANDLE, view, layout);
            set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                                  .descriptorType = vk::DescriptorType::eSampledImage,
                                  .pImageInfo = &image_infos.back()});
        }
        if (!settled) {
            set.settled_pass = plain && !needs_barrier && set.depth_reads == 0 ? open_pass : 0;
            set.settled_writes = writes;
            // A transition above moved the generation: the next draw settles the set.
            held = held && set.depth_reads == 0 && !(steady & 1);
            if (verify_steady && (!held || steady != texture_cache.SteadyGeneration())) {
                static u64 wrong = 0; // a write by the game's threads during the check counts too
                if (++wrong <= 32 || wrong % 4096 == 0) {
                    std::printf("Native renderer: %llu texture sets reused across passes had changed "
                                "(shader %016llx)\n",
                                (unsigned long long)wrong, (unsigned long long)stage->pgm_hash);
                }
            }
            set.steady_targets = held ? targets : 0;
            set.steady_generation = steady;
            set.steady_tick = tick;
            set.steady_gc_tick = gc_tick;
        }
        // The stage's samplers, kept the same way per S# set, bias and border color table. Shaders
        // share the sets (a game has few): a lookup finds its set in the cache, not in memory.
        struct StageSamplers {
            u32 depth_samplers = 0;
            float bias = 0.0f;
            u64 border_base = ~0ull;
            u64 epoch = ~0ull; ///< TextureCache::SamplerEpoch of the handles (a hit skips the sampler LRU touch)
            u32 count = 0;
            u64 key = 0; ///< SharpsHash of `ssharps`: a hit compares it, not their bytes
            std::array<vk::Sampler, 16> samplers{};
            std::array<AmdGpu::Sampler, 16> ssharps{};
        };
        thread_local auto sampler_sets_owned = std::make_unique<std::array<StageSamplers, 1024>>();
        auto& sampler_sets = *sampler_sets_owned;
        std::array<AmdGpu::Sampler, 16> read_ssharps;
        for (u32 i = 0; !known && i < num_samplers; ++i) {
            read_ssharps[i] = stage->samplers[i].GetSharp(ud);
        }
        const AmdGpu::Sampler* ssharps = known ? known->sampler_sharps : read_ssharps.data();
        const u64 samplers_key = known ? known->samplers_hash : SharpsHash(ssharps, num_samplers);
        const u64 sampler_hash = (u64(set.depth_samplers) << 32 ^ std::bit_cast<u32>(bias) ^
                                  samplers_key) *
                                 0xbf58476d1ce4e5b9ull;
        const u64 border_base = u64(r.ta_bc_base.Address());
        auto& samplers = sampler_sets[(sampler_hash >> 32) % sampler_sets.size()];
        if (samplers.depth_samplers != set.depth_samplers || samplers.bias != bias || samplers.border_base != border_base ||
            samplers.epoch != sampler_epoch || samplers.count != num_samplers ||
            samplers.key != samplers_key || !SameSharps(samplers.ssharps.data(), ssharps, num_samplers)) {
            samplers = {set.depth_samplers, bias, border_base, sampler_epoch, num_samplers, samplers_key, {}, {}};
            std::copy_n(ssharps, num_samplers, samplers.ssharps.begin());
            for (u32 i = 0; i < num_samplers; ++i) {
                const auto& sampler_desc = stage->samplers[i];
                samplers.samplers[i] = texture_cache.GetSampler(ssharps[i], r.ta_bc_base, sampler_desc.is_depth,
                                                                sampler_desc.is_depth ? 0.0f : bias);
            }
        }
        for (u32 i = 0; i < num_samplers; ++i) {
            image_infos.emplace_back(samplers.samplers[i], VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
            set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                                  .descriptorType = vk::DescriptorType::eSampler,
                                  .pImageInfo = &image_infos.back()});
        }
    }
    if (std::ranges::any_of(bound, [](const VideoCore::Image* image) { return image->binding.needs_rebind; })) {
        bind_refusal = "needs rebind";
        return false;
    }
    // A lookup of a later stage may have replaced an image of a reused set.
    if (reused && texture_cache.RegistryGeneration() != first_generation) {
        bind_refusal = "needs rebind";
        return false;
    }
    return true;
}

void Rasterizer::LogDispatch(const ComputePipeline& pipeline, bool indirect) {
    const auto& cs = pipeline.GetStage(Shader::SwStage::Compute);
    const auto& program = CsRegs();
    const u64 groups = indirect ? 0 : u64(program.dim_x) | u64(program.dim_y) << 21 | u64(program.dim_z) << 42;
    if (!FirstSeen(((cs.pgm_hash * 0x9e3779b97f4a7c15ull) ^ groups ^ u64(indirect) << 63) | 1)) {
        return;
    }
    std::printf("Native compute: dispatch cs %016llx, ", (unsigned long long)cs.pgm_hash);
    if (indirect) {
        std::printf("indirect");
    } else {
        std::printf("%ux%ux%u groups", u32(program.dim_x), u32(program.dim_y), u32(program.dim_z));
    }
    std::printf(" of %ux%ux%u, shared memory %u bytes, DMA %u;", u32(program.num_thread_x.full),
                u32(program.num_thread_y.full), u32(program.num_thread_z.full), u32(program.SharedMemSize()),
                u32(cs.uses_dma));
    for (u32 b = 0; b < cs.buffers.size(); ++b) {
        const auto& desc = cs.buffers[b];
        const bool ring = num_ring_stages && FindRingBinding(cs, b);
        if (desc.IsSpecial()) {
            std::printf(" buffer %u special type %u%s,", b, u32(desc.buffer_type), ring ? " (ring)" : "");
            continue;
        }
        const auto vsharp = desc.GetSharp(cs);
        std::printf(" buffer %u %#llx %u bytes %s%s%s%s,", b, (unsigned long long)vsharp.base_address,
                    u32(vsharp.GetSize()), desc.is_written ? "written" : "read",
                    desc.is_formatted ? " formatted" : "", ring ? " (ring)" : "",
                    !ring && vsharp.base_address && vsharp.GetSize() &&
                            buffer_cache.IsRegionGpuModified(vsharp.base_address, vsharp.GetSize())
                        ? " (GPU-written)"
                        : "");
    }
    for (u32 i = 0; i < cs.images.size(); ++i) {
        const auto& desc = cs.images[i];
        const auto tsharp = desc.GetSharp(cs);
        // Linear images written by the GPU are read back to memory (TextureCache, linear readback).
        std::printf(" image %u %#llx %ux%u format %u/%u tile %u%s %s%s,", i, (unsigned long long)tsharp.Address(),
                    u32(tsharp.width) + 1, u32(tsharp.height) + 1, u32(tsharp.GetDataFmt()),
                    u32(tsharp.GetNumberFmt()), u32(tsharp.tiling_index), tsharp.IsTiled() ? "" : " linear",
                    desc.is_written ? "written" : "sampled", desc.is_depth ? " depth" : "");
    }
    std::printf(" %zu samplers\n", cs.samplers.size());
}

bool Rasterizer::BindNativeCompute(const ComputePipeline& pipeline) {
    const auto& stage = pipeline.GetStage(Shader::SwStage::Compute);
    if (stage.uses_dma) {
        bind_refusal = "DMA";
        return false;
    }
    if (stage.images.size() + stage.samplers.size() > image_infos.capacity()) {
        bind_refusal = "too many resources";
        return false;
    }
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    push_data = MakeUserData(Regs());
    // A new epoch for the T# description cache, as in BindMaterial: else the overflow list fills.
    image_desc_overflow.clear();
    ++bind_epoch;
    Shader::Backend::Bindings binding{};
    stage.PushUd(binding, push_data);
    auto shared = SharedScope();
    // Buffers as BindBuffers binds them: the ring copy, else the buffer cache.
    for (u32 b = 0; b < stage.buffers.size(); ++b) {
        const auto& desc = stage.buffers[b];
        if (const RingBinding* ring = num_ring_stages ? FindRingBinding(stage, b) : nullptr) {
            if (!desc.IsSpecial()) {
                push_data.AddOffset(binding.buffer, 0);
            }
            buffer_infos.emplace_back(constant_ring->Handle(), ring->offset, ring->size);
        } else if (desc.IsSpecial()) {
            bind_refusal = "special buffer";
            return false;
        } else {
            const auto vsharp = desc.GetSharp(stage);
            if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else if (!desc.is_written && SpartanDepthOfField::IsComposite(stage.pgm_hash, b, vsharp.GetSize()) &&
                       DepthOfFieldOff()) {
                bind_refusal = "depth of field constants"; // BindBuffers binds a changed copy
                return false;
            } else {
                BindCachedBuffer(desc, vsharp.base_address,
                                 memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()), binding.buffer);
            }
        }
        set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                              .descriptorType = vk::DescriptorType::eStorageBuffer,
                              .pBufferInfo = &buffer_infos.back()});
        ++binding.buffer;
    }
    // Images as BindTextures finds them (its T# memo), one descriptor each: sampled, or written
    // in the general layout.
    for (u32 i = 0; i < stage.images.size(); ++i) {
        const auto& image_desc = stage.images[i];
        if (image_desc.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
            bind_refusal = "mip fallback";
            return false;
        }
        const auto tsharp = image_desc.GetSharp(stage);
        const bool storage = image_desc.is_written;
        vk::ImageView view{};
        vk::ImageLayout layout = storage ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal;
        if (tsharp.Address() != 0 && tsharp.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid &&
            memory->IsValidGpuMapping(tsharp.Address(), 0) &&
            IsKnownFormat(tsharp.GetDataFmt(), tsharp.GetNumberFmt())) {
            auto& entry = CachedImageDescEntry(tsharp, image_desc);
            const u64 generation = texture_cache.RegistryGeneration();
            const VideoCore::ImageId image_id = FindImageMemoized(entry, generation);
            auto* image = image_id ? &texture_cache.GetImage(image_id) : nullptr;
            if (!image || texture_cache.GetAssociatedDepth(*image) || image->scene_proxy ||
                image->binding.is_bound || image->binding.needs_rebind || (storage && image->info.props.is_depth) ||
                (!storage && upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
                bind_refusal = !image                                   ? "no image"
                               : texture_cache.GetAssociatedDepth(*image) ? "stencil image"
                               : image->scene_proxy                       ? "scene proxy"
                               : image->binding.is_bound                  ? "image bound twice"
                               : image->binding.needs_rebind              ? "needs rebind"
                               : storage                                  ? "written depth image"
                                                                          : "redirected sampled";
                return false;
            }
            BindImage(image_id);
            image->binding.is_bound = 1u;
            const bool memo = entry.found_generation == generation && entry.found_id == image_id;
            const auto& desc = memo ? entry.found_desc : entry.desc;
            // Storage: marks the image written by the GPU (and queues a linear one's readback).
            view = *texture_cache.FindTexture(image_id, desc, memo ? &entry.view_memo : nullptr).image_view;
            if (storage) {
                needs_barrier |= runtime.Transit(image, vk::ImageLayout::eGeneral,
                                                 vk::PipelineStageFlagBits2::eAllCommands,
                                                 vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                                                 desc.view_info.range);
                image->usage.storage = 1u;
            } else {
                layout = image->info.props.is_depth ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                                    : vk::ImageLayout::eShaderReadOnlyOptimal;
                needs_barrier |= runtime.Transit(image, layout, vk::PipelineStageFlagBits2::eAllCommands,
                                                 vk::AccessFlagBits2::eShaderRead, desc.view_info.range);
                image->usage.texture = 1u;
            }
        }
        image_infos.emplace_back(VK_NULL_HANDLE, view, layout);
        set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                              .descriptorType = storage ? vk::DescriptorType::eStorageImage
                                                        : vk::DescriptorType::eSampledImage,
                              .pImageInfo = &image_infos.back()});
    }
    for (const auto& sampler : stage.samplers) {
        image_infos.emplace_back(texture_cache.GetSampler(sampler.GetSharp(stage), Regs().ta_bc_base, sampler.is_depth, 0.0f),
                                 VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        set_writes.push_back({.dstBinding = binding.unified++, .descriptorCount = 1,
                              .descriptorType = vk::DescriptorType::eSampler,
                              .pImageInfo = &image_infos.back()});
    }
    return true;
}

u64 Rasterizer::ProgramHash(const AmdGpu::ShaderProgram& program) {
    // Read every time: a shader streamed in at the same address must not keep an old hash.
    return AmdGpu::GetParams(program).hash;
}

// The pre-pass pair A (docs/plans, 9.2, N2): its shaders, one instance of 16-bit indices, no color
// target (depth and stencil only, their state set dynamically as for the emulation's pipelines),
// and what DrawNativeMesh needs from the device.
u32 Rasterizer::NativeDepthKind(u32 engine_kind) {
    const auto& regs = liverpool->regs;
    const auto* ps = regs.ProgramForStage(0);
    const auto* vs = regs.ProgramForStage(1);
    if (!ps || !vs || !ps->Address<u32*>() || !vs->Address<u32*>() ||
        regs.num_instances.NumInstances() != 1 ||
        regs.index_buffer_type.index_type != AmdGpu::IndexType::Index16 ||
        regs.polygon_control.enable_polygon_mode || !instance.IsVertexInputDynamicState() ||
        instance.MaxPushDescriptors() == 0 ||
        // The native shaders do not convert -W..W depth as the translated ones do without the extension.
        (!instance.IsDepthClipControlSupported() &&
         regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW)) {
        return 0;
    }
    // The engine's kind must match the bound shaders: a mesh call may bind another variant.
    const u64 ps_hash = ProgramHash(*ps), vs_hash = ProgramHash(*vs);
    const bool velocity = spartanport_native_velocity_pair(ps_hash, vs_hash);
    const u32 depth_kind = velocity ? 0 : spartanport_native_depth_kind(ps_hash, vs_hash);
    if (engine_kind && engine_kind != (velocity ? u32(SPARTAN_NATIVE_VELOCITY) : depth_kind)) {
        return 0;
    }
    // The velocity pass writes color target 0 only; the depth kinds write no color.
    for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        const bool written = regs.color_buffers[cb] && regs.color_target_mask.GetMask(cb);
        if (written != (velocity && cb == 0)) {
            return 0;
        }
    }
    return velocity ? SPARTAN_NATIVE_VELOCITY : depth_kind;
}

void Rasterizer::UpscalerDrawHooks(const GraphicsPipeline* pipeline) {
    if (!upscaler->Enabled()) {
        return;
    }
    if (pipeline->GetGraphicsKey().mrt_mask) {
        upscaler->OnGraphicsDraw(pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash,
                                 cb_descs[0].first);
    }
    if (std::popcount(UiColorMask(pipeline, true)) == 1) {
        const auto& viewport = Regs().viewports[0];
        upscaler->OnDraw(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                         cb_descs[0].first, db_desc.first,
                         UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2));
        if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
            upscaler->OnPixelShader(ps->pgm_hash, cb_descs[0].first);
        }
    }
}

// spartanport: jitter geometry drawn with the scene depth, not full-screen passes (a shifted
// full-screen quad leaves an edge column unwritten). The game's screen passes are a
// triangle (3 indices) or a strip quad (4); its sky and sun glow are quads of 6 indices that
// belong to the world and must move with the jitter like the rest of the scene.
void Rasterizer::SetDrawJitter() {
    const auto& regs = Regs();
    draw_jitter = {};
    if (upscaler->Enabled() && JitteredDepth(db_desc.first)) {
        if (upscaler->SceneTaa()) {
            if (regs.num_indices > (camera_motion->ViewProjectionCamera() ? 4u : 6u) ||
                regs.num_instances.NumInstances() > 1) {
                draw_jitter = upscaler->Jitter();
                upscaler->NoteJitterDraw(regs.IsClipDisabled() ? 2u
                                         : (draw_jitter[0] != 0.0f || draw_jitter[1] != 0.0f) ? 0u : 3u);
            } else {
                upscaler->NoteJitterDraw(1);
            }
        } else if (regs.num_indices > 6 || regs.num_instances.NumInstances() > 1) {
            draw_jitter = upscaler->Jitter();
        }
        if (draw_jitter[0] != 0.0f || draw_jitter[1] != 0.0f) {
            upscaler->NoteJitteredTarget(cb_descs[0].first, db_desc.first);
        }
    }
}

// Stage B: the pre-pass draw with the native pipeline. The render pass, the dynamic state (with
// the upscaler's jitter) and the index buffer are the emulation's, as for its own draws; the
// vertex, bone and constant buffers come from the buffer cache.
// Unlike DrawRecord, no frame capture poll or pending operations here: the emulated draws around
// these run them.
void Rasterizer::DrawNativeMesh(const GraphicsPipeline* render_state, u32 index_offset,
                                const NativeMesh& rings, const PreparedDraw* prepared) {
    const auto& regs = Regs();
    const auto& ud = regs.vs_program.user_data;
    const u32 kind = rings.kind & 0xff;
    const bool verify = (rings.kind & NativeVerifyBit) != 0;
    // An engine material after this frame's upscale (FSR 3 upscales before the post chain) draws
    // into a target the upscaler redirects. It draws as an unmarked draw does, in DrawRecord's
    // order: the hooks (which may run the upscale and redirect the targets) before its targets
    // and its bind, no pass continued. A checked one stays emulated: the check copies the guest
    // target, not the redirected one. SPARTAN_NATIVE_AFTER_UPSCALE=0: emulated too.
    const bool after_upscale = kind == SPARTAN_NATIVE_MATERIAL && (rings.kind & NativeUnmarkedBit) == 0 &&
                               !upscaler->SceneOpen() && upscaler->Running();
    const bool after_upscale_native = after_upscale && !verify && NativeAfterUpscale();
    // SPARTAN_NATIVE_FULLSCREEN, SPARTAN_NATIVE_INDEXED: a material draw outside the engine's mesh
    // calls; `indexed` false: without index buffer (cmd.draw).
    const bool unmarked = (rings.kind & NativeUnmarkedBit) != 0 || after_upscale_native;
    const bool indexed = (rings.kind & NativeNoIndexBit) == 0;
    const NativeRefusalTable refusals = indexed ? RefusedIndexedB : RefusedFullscreenB;
    // Where a draw given back to DrawRecord comes from (the coverage breakdown).
    const char* fallback_where = !unmarked ? "engine material (stage B)"
                                 : indexed ? "indexed (stage B)"
                                           : "fullscreen (stage B)";
    if (regs.num_indices == 0) {
        return; // nothing to draw (and a zero-size index request trips the buffer cache)
    }
    const bool alpha = kind == SPARTAN_DEPTH_SHADOW_ALPHA || kind == SPARTAN_DEPTH_SHADOW_ALPHA_BONES;
    const bool rigid = kind == SPARTAN_DEPTH_SHADOW || kind == SPARTAN_DEPTH_SHADOW_BONES || alpha;
    const bool skinned = kind == SPARTAN_DEPTH_SHADOW_BONES || kind == SPARTAN_DEPTH_SHADOW_ALPHA_BONES;
    const bool prepass_alpha = kind == SPARTAN_DEPTH_PREPASS_ALPHA;
    const bool velocity = kind == SPARTAN_NATIVE_VELOCITY;
    // The velocity pass has position, then optionally the two normals and the bones (semantics 1-2
    // and 3-4, each pair whole); the depth kinds have their inputs in semantic order.
    const u32 inputs = velocity || kind == SPARTAN_NATIVE_MATERIAL ? rings.num_inputs
                       : prepass_alpha ? 5u
                       : alpha         ? (skinned ? 4u : 2u)
                       : rigid && !skinned ? 1u : 3u;
    // The bone indices' input (the alpha-tested passes have texture coordinates before the bones).
    const u32 bone_input = prepass_alpha ? 4u : alpha ? 3u : 2u;
    std::array<AmdGpu::Buffer, 16> attributes{};
    std::array<u32, 16> locations{};
    u32 semantics = 0;
    bool ok = true;
    // Inputs read on stage A from the draw's own fetch shader (velocity and alpha-tested passes).
    const bool material = kind == SPARTAN_NATIVE_MATERIAL;
    // The velocity pass and the materials write a color target (compared in color by the check).
    const bool color_pass = velocity || material;
    const bool stage_a_inputs = velocity || alpha || prepass_alpha || material;
    if (stage_a_inputs) {
        ok = rings.num_inputs == inputs;
        for (u32 i = 0; ok && i < inputs; ++i) {
            attributes[i] = rings.inputs[i];
            locations[i] = rings.locations[i];
            semantics |= 1u << locations[i];
        }
    }
    // The other depth kinds: the vertex inputs as this draw's own fetch shader reads them (each
    // model points to its own): per attribute, the V# behind a user data pointer (same shader as
    // the native one, so the same layout). Parsed as in ReadVelocityInputs.
    const Shader::Gcn::FetchShaderData* fetch = nullptr;
    if (!stage_a_inputs) {
        const auto* vs = render_state->GetStages()[u32(Shader::SwStage::Vertex)];
        auto& n = Shader::Info::num_ud_snapshots;
        if (vs && n < Shader::Info::MaxUdSnapshots) {
            Shader::Info::ud_snapshots[n++] = {vs, ud.data(), u32(ud.size()), nullptr, 0, vs->pgm_base};
            fetch = Shader::Gcn::FindFetchShader(*vs);
            --n;
        }
        ok = fetch && fetch->attributes.size() >= inputs;
    }
    const s8 offset_sgpr = stage_a_inputs ? rings.vertex_offset_sgpr : fetch ? fetch->vertex_offset_sgpr : s8(-1);
    // The V#s of inputs in one table (nearly always all of them) are read in one guarded copy. It is
    // at most 1 KB, so it touches no page that holds none of them.
    std::array<u32, 0xff + sizeof(AmdGpu::Buffer) / sizeof(u32)> table_words; // indexed by dword_offset
    s32 table_sgpr = -1;
    for (u32 i = 0; !stage_a_inputs && ok && i < inputs; ++i) {
        const auto& a = fetch->attributes[i];
        ok = u32(a.sgpr_base) + 1 < ud.size() && a.semantic == i && a.instance_data == 0 &&
             a.inst_offset == 0 && a.data_format == 0;
        if (!ok) {
            break;
        }
        if (a.sgpr_base != table_sgpr) {
            table_sgpr = a.sgpr_base;
            const VAddr table = VAddr(ud[a.sgpr_base]) | (VAddr(ud[a.sgpr_base + 1]) << 32);
            u32 first = a.dword_offset, last = first;
            for (u32 j = i + 1; j < inputs && fetch->attributes[j].sgpr_base == a.sgpr_base; ++j) {
                first = std::min<u32>(first, fetch->attributes[j].dword_offset);
                last = std::max<u32>(last, fetch->attributes[j].dword_offset);
            }
            ok = table != 0 && SpartanGuest::Read(&table_words[first], table + first * 4u,
                                                  (last - first) * 4u + sizeof(AmdGpu::Buffer));
        }
        locations[i] = i;
        if (ok) {
            std::memcpy(&attributes[i], &table_words[a.dword_offset], sizeof(AmdGpu::Buffer));
            ok = attributes[i].GetSize() != 0;
        }
    }
    const bool has_normals = (semantics & 6u) == 6u, has_bones = (semantics & 24u) == 24u;
    if (!velocity) {
        // Bone indices: integer bits in float components, or signed integers (two shader variants).
        const auto bone_format = attributes[bone_input].GetNumberFmt();
        ok = ok && (material || (rigid && !skinned) || bone_format == AmdGpu::NumberFormat::Float ||
                    bone_format == AmdGpu::NumberFormat::Sint);
    }
    // Kept between draws (this thread's alone): making its ~1.5 KB anew cost 1 % of the frame. Every
    // field is set again below, the arrays up to the inputs and targets in use; an input's
    // descriptions only when they differ from what its slot holds (input_keys).
    static Native::MeshDraw draw;
    static std::array<u64, 16> input_keys{};
    draw.alpha_map = vk::DescriptorImageInfo{};
    draw.rigid = rigid;
    draw.alpha = alpha;
    draw.prepass_alpha = prepass_alpha;
    draw.alpha_ref = rings.alpha_ref;
    draw.skinned = skinned;
    draw.velocity = velocity;
    draw.has_normals = has_normals;
    draw.has_bones = has_bones;
    draw.inputs = inputs;
    for (u32 i = 0; ok && i < inputs; ++i) {
        // All the two descriptions depend on besides the slot; the top bit: the slot is filled.
        const auto& sharp = attributes[i];
        const u64 input_key = u64{1} << 63 | u64(sharp.stride) << 40 | u64(locations[i]) << 8 |
                              u64(sharp.data_format) << 3 | u64(sharp.num_format);
        if (input_keys[i] == input_key) {
            continue;
        }
        const auto format = LiverpoolToVK::SurfaceFormat(attributes[i].GetDataFmt(),
                                                         attributes[i].GetNumberFmt());
        ok = format != vk::Format::eUndefined;
        draw.layout[i] = Native::VertexInputKey(format, attributes[i].GetStride(), locations[i]);
        input_keys[i] = ok ? input_key : 0;
    }
    if (!ok) {
        static bool said = false;
        if (!std::exchange(said, true)) {
            std::printf("Native renderer: a native mesh draw (kind %u) had unreadable inputs and was "
                        "dropped\n", kind);
        }
        return;
    }
    upscaler->RunPending();
    // One buffer per group of interleaved or adjacent streams, as ResolveVertexBuffers merges its
    // ranges: separate overlapping requests (an interleaved vertex buffer) make the buffer cache join
    // buffers that earlier draws still point to, and one range over separate allocations would cover
    // (and upload) the gap between them.
    std::array<u8, 16> order{};
    for (u32 i = 0; i < inputs; ++i) { // an insertion sort: few inputs, mostly in order (std::sort showed in the profile)
        u32 at = i;
        for (; at != 0 && attributes[i].base_address < attributes[order[at - 1]].base_address; --at) {
            order[at] = order[at - 1];
        }
        order[at] = u8(i);
    }
    for (u32 g = 0; g < inputs;) {
        VAddr first = attributes[order[g]].base_address;
        VAddr last = first + attributes[order[g]].GetSize();
        u32 end = g + 1;
        for (; end < inputs && attributes[order[end]].base_address <= last; ++end) {
            last = std::max<VAddr>(last, attributes[order[end]].base_address + attributes[order[end]].GetSize());
        }
        if (memory->ClampRangeSize(first, last - first) != last - first) {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native renderer: a native mesh draw with an unmapped vertex stream was dropped\n");
            }
            return;
        }
        const u32 span = u32(last - first);
        // An unmarked draw's vertices change per draw (HUD, copies): the emulation's path, which
        // copies small ranges as they are now, not the resident copy meshes keep.
        const auto [vertex_buffer, vertex_offset_in_buffer] =
            unmarked ? buffer_cache.ObtainBuffer(first, span, false) : ObtainMeshRange(first, span);
        needs_barrier |= runtime.IsBufferAccessed(vertex_buffer, vertex_offset_in_buffer, span);
        bound_buffers.emplace_back(vertex_buffer, vertex_offset_in_buffer, span, false);
        for (; g < end; ++g) {
            const u32 i = order[g];
            draw.vertex_buffers[i] = vertex_buffer->Handle();
            draw.vertex_offsets[i] = vertex_offset_in_buffer + (attributes[i].base_address - first);
        }
    }
    draw.bone_indices_float = attributes[bone_input].GetNumberFmt() == AmdGpu::NumberFormat::Float;
    if (velocity) {
        draw.bone_indices_float = false;
        for (u32 i = 0; i < inputs; ++i) {
            draw.bone_indices_float |= locations[i] == 4 && attributes[i].GetNumberFmt() == AmdGpu::NumberFormat::Float;
        }
    }
    // Bones and constants: the ring copies stage A made.
    const auto ring_or = [&](vk::Buffer buffer) { return buffer ? buffer : constant_ring->Handle(); };
    draw.bones = vk::DescriptorBufferInfo{ring_or(rings.bones_buffer), rings.bones_offset, rings.bones_size};
    draw.constants =
        vk::DescriptorBufferInfo{ring_or(rings.constants_buffer), rings.constants_offset, rings.constants_size};
    draw.prev_bones = velocity ? vk::DescriptorBufferInfo{ring_or(rings.prev_bones_buffer),
                                                          rings.prev_bones_offset, rings.prev_bones_size}
                               : draw.bones;
    StageLap(SpartanStageProfile::Inputs); // the vertex inputs above
    if (unmarked) {
        // In DrawRecord's order: the display pass and frame start, the targets, then the hooks,
        // before the resources are bound and the pass begins (in the post chain and the display
        // pass the hooks may run the upscale or move targets). A fallback after the hooks tells
        // DrawRecord not to run them again (draw_hooks_ran).
        NoteDisplayDraw();
        PrepareRenderState(render_state);
        StageLap(SpartanStageProfile::RenderState);
        // A depth pre-pass draw: BindMaterial gives its constants to camera motion.
        UpscalerDrawHooks(render_state);
        StageLap(SpartanStageProfile::Frame);
    }
    // Only with an upscaler running: the scene ends every frame without one too, and nothing is
    // redirected then. Drawn natively in the pass already begun, the button glyph lost its plate
    // and letter (18/12).
    const bool after_upscale_emulated = after_upscale && !after_upscale_native;
    const bool material_bound = !material || (!after_upscale_emulated && BindMaterial(*render_state, unmarked, prepared));
    if (after_upscale_emulated) {
        bind_refusal = "after the upscale";
    }
    StageLap(SpartanStageProfile::Bind);
    if (!material_bound) {
        // The packet carries the emulation's stage data: it records this draw instead.
        if (unmarked) {
            NativeRefused(refusals, bind_refusal);
            if (bind_refused_sampled) {
                const u64 key = SampledKey(*render_state, regs);
                UnmarkedFallback(key).store(key, std::memory_order_relaxed);
                FallbackPipeline(render_state).store(render_state, std::memory_order_relaxed);
            }
        } else {
            static u64 fallbacks = 0;
            if ((++fallbacks & 0xffff) == 1) {
                std::printf("Native renderer: %llu material draws went to the emulation (resources)\n",
                            (unsigned long long)fallbacks);
            }
        }
        if (needs_barrier) {
            runtime.FlushBarriers(); // the emulation's bind would not queue these transitions again
        }
        ResetBindings(false);
        if (!verify) {
            draw_hooks_ran = unmarked;
            record_where = fallback_where;
            record_why = bind_refusal;
            DrawRecord(render_state, prepared, indexed, index_offset);
        }
        return;
    }
    if (alpha || prepass_alpha) {
        // The alpha map: the texture cache's image and view for the pixel shader's T#, as the
        // emulation binds it (no mip bias: the pass has no color target).
        const auto* fs = render_state->GetStages()[u32(Shader::SwStage::Fragment)];
        VideoCore::TextureCache::ImageDesc desc(rings.alpha_tsharp, fs->images[0]);
        const auto image_id = texture_cache.FindImage(desc);
        auto* image = image_id ? &texture_cache.GetImage(image_id) : nullptr;
        if (!image || image->info.props.is_depth || texture_cache.GetAssociatedDepth(*image) ||
            image->scene_proxy || (upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native renderer: an alpha-tested draw had no plain texture and was dropped\n");
            }
            if (needs_barrier) {
                runtime.FlushBarriers(); // the vertex buffer's, which a later draw would not queue again
            }
            ResetBindings(false);
            return;
        }
        BindImage(image_id);
        texture_cache.UpdateImage(image_id);
        const auto& view = texture_cache.FindTexture(image_id, desc);
        needs_barrier |= runtime.Transit(image, vk::ImageLayout::eShaderReadOnlyOptimal,
                                         vk::PipelineStageFlagBits2::eAllCommands,
                                         vk::AccessFlagBits2::eShaderRead, desc.view_info.range);
        image->usage.texture = 1u;
        draw.alpha_map = vk::DescriptorImageInfo{
            texture_cache.GetSampler(rings.alpha_ssharp, regs.ta_bc_base, fs->samplers[0].is_depth, 0.0f),
            *view.image_view, vk::ImageLayout::eShaderReadOnlyOptimal};
    }
    if (indexed) {
        ResolveIndexBuffer(index_offset, !unmarked); // unmarked: the emulation's path, as the vertices
    }
    StageLap(SpartanStageProfile::Inputs);
    if (needs_barrier) {
        runtime.FlushBarriers();
    }
    StageLap(SpartanStageProfile::Barriers);
    // A native draw right after another one in the same open pass, with the same pipeline and
    // depth target, keeps the pass: no target preparation, no begin. An unmarked draw (maybe
    // without depth target) never continues a pass nor leaves one to continue (native_run).
    const bool continues = !verify && !unmarked && native_continues && render_state == native_run_pipeline &&
                           regs.depth_buffer.DepthAddress() == native_run_depth &&
                           (!color_pass || regs.color_buffers[0].Address() == native_run_color) &&
                           (!material || std::ranges::equal(ColorAddresses(regs), native_run_colors_at)) &&
                           !regs.depth_render_control.depth_clear_enable &&
                           !regs.depth_render_control.stencil_clear_enable &&
                           scheduler.IsRenderingPass(native_run_pass);
    RenderState& state = native_run_state; // in place: stale unless native_run is set at the end
    if (!continues) {
        if (!unmarked) { // an unmarked draw prepared its targets before its hooks
            PrepareRenderState(render_state);
        }
        StageLap(SpartanStageProfile::RenderState);
        state = BeginRendering(render_state);
        if (needs_barrier) {
            runtime.FlushBarriers(); // the targets' transitions, queued just above
        }
        StageLap(SpartanStageProfile::Begin);
        // A material draw without depth target draws as an unmarked one does (no pass to
        // continue after it, native_run). The depth kinds write nothing without it, and the
        // check draws into a copy of the depth.
        if (!db_desc.first && !unmarked && (!material || verify)) {
            ResetBindings(false);
            return;
        }
    }
    // The camera motion and the upscaler find the main camera in the pre-pass vertex constants, as
    // BindBuffers does on the emulated path; without it camera motion goes stale and the upscaler
    // smears the scene while the camera moves.
    if (!material && !color_pass && (scan_camera || prepass_depth) && rings.constants_size >= 64) {
        // Mirrored constants are not in the ring: the pass's copy.
        const u8* mirrored = MirrorBytes(rings.constants_buffer, rings.constants_offset);
        const auto* constants =
            mirrored ? reinterpret_cast<const float*>(mirrored)
                     : reinterpret_cast<const float*>(constant_ring->Data(rings.constants_offset));
        if (scan_camera) {
            camera_motion->OnCameraCandidate(constants, rings.constants_size, scan_size[0], scan_size[1], 0);
        }
        if (prepass_depth) {
            camera_motion->OnViewProjection(constants, prepass_depth);
        }
    }
    if (!unmarked && scene_started && upscaler->RasterScaling()) {
        static bool said = false;
        if (!std::exchange(said, true)) {
            std::printf("Native renderer: a pre-pass draw came after the scene started (reduced "
                        "targets)\n");
        }
    }
    // The upscaler's jitter, as DrawRecord sets it for the scene's geometry.
    SetDrawJitter();
    if (unmarked) {
        // The targets BeginRendering found, as DrawRecord draws into them (also color slot 0 empty
        // and others bound). With none (no color target bound, depth and stencil without effect)
        // the draw writes nothing, and its shaders write no memory (MaterialEligible): nothing to
        // record.
        bool target = bool(db_desc.first);
        for (u32 i = 0; i < state.num_color_attachments; ++i) {
            target |= bool(state.color_attachments[i].image_view);
        }
        if (!target) {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native renderer: an unmarked draw without any target drew nothing\n");
            }
            SpartanStats::CountNativeDraw();
            ResetBindings(false);
            return;
        }
    }
    // The emulation's pipeline declares an empty color slot. The native pipeline declares it too,
    // so the pass stays the same as the emulated draws' around it (no restart, memo kept).
    // A material whose color slot 0 has no target (PrepareRenderState left it out: color writes
    // off or masked) draws as the emulation does: BeginRendering left the slot empty and the
    // pipeline still declares it, so its writes there are discarded. Not when checked (verify).
    const bool empty_color0 = material && !continues && !unmarked && !verify && !cb_descs[0].first &&
                              !state.color_attachments[0].image_view && state.num_color_attachments >= 1;
    if (color_pass && !continues && !unmarked && !empty_color0 &&
        ((state.num_color_attachments != 1 && !material) || !state.color_attachments[0].image_view ||
         !cb_descs[0].first)) {
        static u64 skipped = 0;
        if ((++skipped & 0xffff) == 1) {
            std::printf("Native renderer: %llu %s draws had no single color target (attachments %u)\n",
                        (unsigned long long)skipped, material ? "material" : "velocity", state.num_color_attachments);
        }
        ResetBindings(false);
        if (material && !verify) {
            record_where = fallback_where;
            record_why = "no single color target";
            DrawRecord(render_state, prepared, indexed, index_offset); // the packet carries its stage data
        }
        return;
    }
    for (u32 i = 0; !color_pass && !continues && i < state.num_color_attachments; ++i) {
        if (state.color_attachments[i].image_view) {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native renderer: a pre-pass draw had a color target and was dropped\n");
            }
            ResetBindings(false);
            return;
        }
    }
    const auto& key = render_state->GetGraphicsKey();
    if (continues) {
        draw.color_count = native_run_colors;
        draw.color_formats = native_run_formats;
        draw.depth_format = native_run_depth_format;
        draw.samples = native_run_samples;
    } else {
        draw.color_count = key.num_color_attachments;
        draw.samples = u32(key.num_samples);
        draw.color_formats = {};
        for (u32 i = 0; i < draw.color_count; ++i) {
            const auto& color = key.color_buffers[i];
            draw.color_formats[i] = instance.GetSupportedFormat(
                LiverpoolToVK::SurfaceFormat(color.data_format, color.num_format),
                vk::FormatFeatureFlagBits2::eColorAttachment);
        }
        draw.depth_format = db_desc.first ? texture_cache.GetImage(db_desc.first).info.pixel_format
                                          : vk::Format::eUndefined; // a full-screen draw without depth
    }
    if (verify && draw.samples != 1) {
        // The check's scratch images and its readback are single-sampled.
        static bool said = false;
        if (!std::exchange(said, true)) {
            std::printf("Native verify: multisampled pass not compared\n");
        }
        ResetBindings(false);
        return; // the emulated twin draws the target
    }
    if (verify && color_pass) {
        // Draw into a scratch copy of the color target; the emulated draw that follows writes the
        // target itself, and DepthVerifyFinish compares the two (4-byte formats).
        auto& color = texture_cache.GetImage(cb_descs[0].first);
        if (vk::blockSize(color.info.pixel_format) != 4) {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native verify: velocity %s not compared (4-byte color only)\n",
                            vk::to_string(color.info.pixel_format).c_str());
            }
            ResetBindings(false);
            return; // the emulated twin draws the target
        }
        scheduler.EndRendering();
        const auto& range = cb_descs[0].second.view_info.range;
        runtime.Transit(&color, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferRead, range);
        // The native draw also tests and writes a copy of the depth, so the emulated twin finds the
        // depth as it was.
        auto& depth = texture_cache.GetImage(db_desc.first);
        const auto& depth_base = db_desc.second.view_info.range.base;
        runtime.Transit(&depth, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferRead, db_desc.second.view_info.range);
        runtime.FlushBarriers();
        state.depth_stencil_attachment.image_view = native_renderer->DepthVerifyScratch(
            vk::Image(depth.backing->image), depth_base.level, depth_base.layer, draw.depth_format,
            vk::Extent2D{std::max(depth.info.size.width >> depth_base.level, 1u),
                         std::max(depth.info.size.height >> depth_base.level, 1u)});
        state.depth_stencil_attachment.image_layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        // In the format of the pass's view, not the image's: the game writes sRGB images through
        // UNORM views, and a scratch view in sRGB would encode what the emulated twin stores as it is.
        state.color_attachments[0].image_view = native_renderer->VerifyScratch(
            vk::Image(color.backing->image), range.base.level, range.base.layer,
            cb_descs[0].second.view_info.format,
            vk::Extent2D{std::max(color.info.size.width >> range.base.level, 1u),
                         std::max(color.info.size.height >> range.base.level, 1u)});
        state.color_attachments[0].image_layout = vk::ImageLayout::eColorAttachmentOptimal;
        depth_verify = NativeVerify{cb_descs[0].first, color.image_uid, range};
        depth_verify_kind = kind;
        const auto stages = render_state->GetStages();
        const auto* vs = stages[u32(Shader::SwStage::Vertex)];
        const auto* ps = stages[u32(Shader::SwStage::Fragment)];
        depth_verify_shaders = {vs ? vs->pgm_hash : 0, ps ? ps->pgm_hash : 0};
        depth_verify_armed = false;
    } else if (verify && draw.depth_format != vk::Format::eD32Sfloat &&
        draw.depth_format != vk::Format::eD32SfloatS8Uint) {
        static bool said = false;
        if (!std::exchange(said, true)) {
            std::printf("Native verify: depth %s not compared (32-bit depth only)\n",
                        vk::to_string(draw.depth_format).c_str());
        }
        ResetBindings(false);
        return; // the emulated twin draws the target
    }
    if (verify && !color_pass) {
        // Draw into a scratch copy of the depth target; the emulated draw that follows writes the
        // target itself, and DepthVerifyFinish compares the two.
        scheduler.EndRendering();
        auto& depth = texture_cache.GetImage(db_desc.first);
        const auto& base = db_desc.second.view_info.range.base;
        runtime.Transit(&depth, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferRead, db_desc.second.view_info.range);
        runtime.FlushBarriers();
        state.depth_stencil_attachment.image_view = native_renderer->DepthVerifyScratch(
            vk::Image(depth.backing->image), base.level, base.layer, draw.depth_format,
            vk::Extent2D{std::max(depth.info.size.width >> base.level, 1u),
                         std::max(depth.info.size.height >> base.level, 1u)});
        state.depth_stencil_attachment.image_layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        depth_verify = NativeVerify{db_desc.first, depth.image_uid, db_desc.second.view_info.range};
        depth_verify_kind = kind;
        depth_verify_armed = false;
    }
    if (material && !unmarked) {
        UpscalerDrawHooks(render_state);
    }
    UpdateDynamicState(render_state, indexed);
    StageLap(SpartanStageProfile::Frame);
    // SPARTAN_NATIVE_KEEP_PIPELINE=1 acts on the materials of the series path only: in parallel
    // blocks the commands may land in another command buffer, and the check draws an emulated twin
    // in between. `same_pass`: the packet before this one was a native draw with this pipeline
    // and the pass it left open still is (read here, before that pass may be begun again).
    const bool keep_pipeline = material && KeepPipeline() && !verify && !Native::Renderer::VerifyEnabled() &&
                               !SpartanToggle::Disabled(SpartanToggle::ParallelBlocks);
    const bool same_pass = keep_pipeline && continues && scheduler.IsRenderingPass(native_run_pass);
    // The same for a material after a material in the series path: the vertex input layout and the
    // pushed descriptors that draw left are still set.
    const bool material_run = material && continues && native_run_material &&
                              !SpartanToggle::Disabled(SpartanToggle::ParallelBlocks) &&
                              scheduler.IsRenderingPass(native_run_pass);
    if (verify) {
        scheduler.BeginRendering(state);
    } else if (!continues || !scheduler.IsRenderingPass(native_run_pass)) {
        MarkPass(render_state, state);
        scheduler.BeginRendering(state);
    }
    if (indexed) {
        draw.index_buffer = index_bind.handle;
        draw.index_offset = index_bind.offset;
        draw.index_type = index_bind.type;
    }
    StageLap(SpartanStageProfile::Begin);
    draw.clip_negative = key.clip_space == AmdGpu::ClipSpace::MinusWToW;
    draw.depth_clamp = key.depth_clamp_enable;
    draw.depth_clip = key.depth_clip_enable;
    draw.index_count = regs.num_indices;
    u32 vertex_offset = regs.index_offset;
    // The register number comes from the guest's fetch shader: one outside the user data is not read.
    if (vertex_offset == 0 && offset_sgpr != -1 && u32(offset_sgpr) < ud.size()) {
        vertex_offset = ud[offset_sgpr];
    }
    draw.vertex_offset = s32(vertex_offset);
    if (FrameCapture::IsRecording()) {
        // SPARTAN_CAPTURE_TRIGGER: the native draw's inputs, to compare one mesh across two runs.
        // Guest bytes are hashed only where the GPU wrote none (the CPU's copy is then current).
        const auto guest_hash = [&](VAddr address, u64 bytes) -> unsigned long long {
            if (bytes == 0 || !memory->IsValidGpuMapping(address, bytes)) {
                return 0;
            }
            if (buffer_cache.IsRegionGpuModified(address, bytes) || texture_cache.ReadbackBlocksRead(address, bytes)) {
                return 1; // the GPU's copy may differ from the guest's
            }
            return XXH3_64bits(reinterpret_cast<const void*>(address), bytes);
        };
        const bool index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
        const VAddr index_address = regs.index_base_address.Address<VAddr>() + index_offset * (index16 ? 2u : 4u);
        const u64 index_bytes = indexed ? u64(regs.num_indices) * (index16 ? 2u : 4u) : 0;
        char note[768];
        int n = std::snprintf(note, sizeof(note),
                              "\n  native k%u vs %016llx idx %#llx n %u voff %d h %016llx verts %#llx+%llu h %016llx in",
                              kind, (unsigned long long)render_state->GetStage(Shader::SwStage::Vertex).pgm_hash,
                              (unsigned long long)(indexed ? index_address : 0), draw.index_count,
                              draw.vertex_offset, guest_hash(index_address, index_bytes),
                              (unsigned long long)(inputs ? attributes[0].base_address : 0),
                              (unsigned long long)(inputs ? attributes[0].GetSize() : 0),
                              inputs ? guest_hash(attributes[0].base_address, attributes[0].GetSize()) : 0ull);
        for (u32 i = 0; i < inputs && n > 0 && n < int(sizeof(note)) - 48; ++i) {
            n += std::snprintf(note + n, sizeof(note) - n, " %u:%+lld/%u/%u.%u", locations[i],
                               (long long)(attributes[i].base_address - attributes[0].base_address),
                               attributes[i].GetStride(),
                               u32(attributes[i].GetDataFmt()), u32(attributes[i].GetNumberFmt()));
        }
        if (!material && n > 0 && n < int(sizeof(note)) - 160) {
            // Where the depth kinds' constants and bones come from, and the bytes the GPU reads:
            // largest magnitude and non-finite floats (a broken transform shows there).
            const auto source = [&](vk::Buffer buffer, u32 offset) -> std::pair<char, const u8*> {
                if (const u8* mirrored = MirrorBytes(buffer, offset)) return {'m', mirrored};
                return {'r', constant_ring->Data(offset)};
            };
            const auto scan = [](const u8* bytes, u32 size, float& top, u32& bad) {
                for (u32 at = 0; bytes && at + 4 <= size; at += 4) {
                    float f;
                    std::memcpy(&f, bytes + at, 4);
                    if (!std::isfinite(f)) ++bad; else top = std::max(top, std::fabs(f));
                }
            };
            const auto [cs, cb] = source(rings.constants_buffer, rings.constants_offset);
            const auto [bs, bb] = source(rings.bones_buffer, rings.bones_offset);
            float ctop = 0, btop = 0;
            u32 cbad = 0, bbad = 0;
            scan(cb, rings.constants_size, ctop, cbad);
            scan(bb, rings.bones_size, btop, bbad);
            n += std::snprintf(note + n, sizeof(note) - n, " | c %c%u top %.3g nf %u b %c%u%s top %.3g nf %u",
                               cs, rings.constants_size, ctop, cbad, bs, rings.bones_size,
                               rings.bones_buffer == rings.constants_buffer && rings.bones_offset == rings.constants_offset
                                   ? "=c" : "",
                               btop, bbad);
        }
        FrameCapture::Note(note);
    }
    if (unmarked && regs.color_buffers[0] && FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address())) {
        // SPARTAN_NATIVE_FULLSCREEN=2: once per distinct display draw drawn natively (its shaders
        // and color target), what it reads and writes and how its pass is scaled.
        static std::unordered_set<u64> seen;
        const auto* vs_info = render_state->GetStages()[u32(Shader::SwStage::Vertex)];
        const auto* fs_info = render_state->GetStages()[u32(Shader::SwStage::Fragment)];
        const u64 vs_hash = vs_info ? vs_info->pgm_hash : 0, ps_hash = fs_info ? fs_info->pgm_hash : 0;
        if (seen.insert((vs_hash * 0x9e3779b97f4a7c15ull ^ ps_hash) * 31 + regs.color_buffers[0].Address()).second) {
            const auto& vp = regs.viewports[0];
            std::printf("Native renderer: display draw vs %016llx ps %016llx, %u vertices %s, %u inputs, clip %s, "
                        "viewport scale %g %g offset %g %g, pass %ux%u, target scale %g %g, scene size %#x, "
                        "view %s;",
                        (unsigned long long)vs_hash, (unsigned long long)ps_hash, u32(regs.num_indices),
                        indexed ? "indexed" : "auto", inputs, regs.IsClipDisabled() ? "off" : "on", vp.xscale,
                        vp.yscale, vp.xoffset, vp.yoffset, u32(state.width), u32(state.height), target_scale[0],
                        target_scale[1], push_data.scene_size,
                        cb_descs[0].first ? vk::to_string(cb_descs[0].second.view_info.format).c_str() : "-");
            for (const auto image_id : bound_images) {
                const auto& image = texture_cache.GetImage(image_id);
                std::printf(" %s %#llx %ux%u %s x%u,", image.binding.is_target ? "target" : "sampled",
                            (unsigned long long)image.info.guest_address, image.info.size.width,
                            image.info.size.height, vk::to_string(image.info.pixel_format).c_str(),
                            u32(image.info.num_samples));
            }
            std::printf("\n");
        }
    }
    if (material) {
        if (continues) {
            push_data.scene_size = native_run_scene_size; // set by BeginRendering at the run's start
        }
        push_data.xscale *= target_scale[0];
        push_data.xoffset *= target_scale[0];
        push_data.yscale *= target_scale[1];
        push_data.yoffset *= target_scale[1];
        // The buffers change with every draw, the images and samplers seldom within a run: then
        // only the buffers are pushed, and the last material's images stay in their bindings.
        static decltype(image_infos) last_images;
        const bool same_images = material_run && render_state->PushesDescriptors() &&
                                 std::ranges::equal(image_infos, last_images);
        if (same_images) {
            std::erase_if(set_writes, [](const vk::WriteDescriptorSet& write) { return write.pImageInfo; });
        } else {
            last_images = image_infos;
        }
        if (SpartanStats::enabled) {
            (same_images ? material_pushes_short : material_pushes_full).fetch_add(1, std::memory_order_relaxed);
        }
        render_state->BindResources(set_writes, push_data);
        const vk::Pipeline handle = render_state->Handle();
        // A scaled MIN/MAX blend draws again with the pipeline that squares it, as DrawRecord does.
        const vk::Pipeline square = SquarePass(*render_state);
        // Skipped only when the command buffer is known to have this very pipeline bound: the
        // previous material draw of this pass left it there, and nothing that binds another
        // one came since (each of those clears `bound`, see DynamicState::bound_pipeline).
        auto& bound = scheduler.GetDynamicState().bound_pipeline;
        const bool bind = !(same_pass && bound == handle);
        bound = keep_pipeline && !square ? handle : vk::Pipeline{};
        if (keep_pipeline) {
            (bind ? material_binds_recorded : material_binds_skipped).fetch_add(1, std::memory_order_relaxed);
        }
        // The command keeps only the draw's vertex inputs: a whole MeshDraw (~1.5 KB) was copied
        // into the command stream per draw, and most unmarked draws have no inputs.
        // `Layout`: with the inputs' formats and strides, unless the material before this one in
        // the same open pass left the same ones set.
        static std::array<u64, 16> last_layout{};
        static u32 last_inputs = ~0u;
        bool same_layout = material_run && last_inputs == draw.inputs;
        for (u32 i = 0; i < draw.inputs; ++i) {
            same_layout &= last_layout[i] == draw.layout[i];
            last_layout[i] = draw.layout[i];
        }
        last_inputs = draw.inputs;
        const auto record_draw = [&]<u32 N, bool Layout>() {
            struct Inputs {
                std::array<u64, Layout ? N : 0> layout;
                std::array<vk::Buffer, N> buffers;
                std::array<vk::DeviceSize, N> offsets;
                u32 count;
            } in{};
            in.count = draw.inputs;
            if constexpr (N != 0) {
                if constexpr (Layout) {
                    std::copy_n(draw.layout.begin(), draw.inputs, in.layout.begin());
                }
                std::copy_n(draw.vertex_buffers.begin(), draw.inputs, in.buffers.begin());
                std::copy_n(draw.vertex_offsets.begin(), draw.inputs, in.offsets.begin());
            }
            const u32 index_count = draw.index_count;
            const s32 vertex_offset = draw.vertex_offset;
            scheduler.Record([handle, square, in, index_count, vertex_offset, bind, indexed,
                              index = index_bind](vk::CommandBuffer cmd) {
                if (bind) {
                    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
                }
                // Zero inputs (a full-screen draw from the vertex index) still set the dynamic
                // vertex input, empty, as EmitVertexBuffers does; binding zero buffers is not allowed.
                if constexpr (Layout) {
                    Native::SetVertexInput(cmd, {in.layout.data(), in.count});
                }
                if (in.count != 0) {
                    cmd.bindVertexBuffers(0, in.count, in.buffers.data(), in.offsets.data());
                }
                if (indexed) {
                    cmd.bindIndexBuffer(index.handle, index.offset, index.type);
                }
                const auto draw = [&] {
                    if (indexed) {
                        cmd.drawIndexed(index_count, 1, 0, vertex_offset, 0);
                    } else {
                        cmd.draw(index_count, 1, u32(vertex_offset), 0); // index_count: the vertex count
                    }
                };
                draw();
                if (square) [[unlikely]] {
                    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, square);
                    draw();
                }
            });
        };
        if (draw.inputs == 0) {
            record_draw.template operator()<0, true>();
        } else if (same_layout && draw.inputs <= 8) {
            record_draw.template operator()<8, false>();
        } else if (draw.inputs <= 4) {
            record_draw.template operator()<4, true>();
        } else if (draw.inputs <= 8) { // most materials: 6 or 7
            record_draw.template operator()<8, true>();
        } else {
            record_draw.template operator()<16, true>();
        }
    } else {
        scheduler.GetDynamicState().bound_pipeline = nullptr; // the depth kinds bind their own
        // With parallel blocks the commands may land in another command buffer: set everything.
        // After a material too: it left its own pipeline, inputs and descriptors bound.
        native_renderer->DrawPrepassA(draw, continues && !native_run_material &&
                                                !SpartanToggle::Disabled(SpartanToggle::ParallelBlocks));
    }
    if (verify) {
        scheduler.EndRendering();
        ResetBindings(false);
        return;
    }
    SpartanStats::CountNativeDraw(); // a checked draw is counted by its emulated twin
    // A material with an empty color slot 0 leaves no pass to continue: the next draw with the
    // same pipeline may enable that target again.
    native_run = !unmarked && db_desc.first && !empty_color0;
    native_run_pass = scheduler.RenderingId();
    if (!continues) { // a draw that continues the run found all of these equal
        native_run_pipeline = render_state;
        native_run_depth = regs.depth_buffer.DepthAddress();
        native_run_color = color_pass ? regs.color_buffers[0].Address() : 0;
        native_run_colors_at = ColorAddresses(regs);
        native_run_scene_size = push_data.scene_size;
        native_run_colors = draw.color_count;
        native_run_formats = draw.color_formats;
        native_run_depth_format = draw.depth_format;
        native_run_samples = draw.samples;
    }
    native_run_material = material;
    static bool first_draw = true;
    if (std::exchange(first_draw, false)) {
        std::printf("Native renderer: first native draw (kind %u, depth %s)\n", kind,
                    vk::to_string(draw.depth_format).c_str());
    }
    ResetBindings(false);
}

void Rasterizer::DepthVerifyFinish() {
    scheduler.EndRendering();
    if (auto* found = texture_cache.TryGetImage(depth_verify->image, depth_verify->uid)) {
        runtime.Transit(found, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferRead, depth_verify->range);
        runtime.FlushBarriers();
        if (depth_verify_kind == SPARTAN_NATIVE_VELOCITY || depth_verify_kind == SPARTAN_NATIVE_MATERIAL) {
            native_renderer->VerifyCompare(vk::Image(found->backing->image), depth_verify->range.base.level,
                                           depth_verify->range.base.layer, depth_verify_kind, false,
                                           depth_verify_shaders);
        } else {
            native_renderer->DepthVerifyCompare(vk::Image(found->backing->image),
                                                depth_verify->range.base.level,
                                                depth_verify->range.base.layer, depth_verify_kind);
        }
    }
    depth_verify.reset();
    depth_verify_armed = false;
    native_renderer->VerifyPoll();
}

void Rasterizer::EndNativeDraw() {
    native_active = false;
    if (native_verify) {
        // The emulated draw was queued before this marker: copy its result next to the native one.
        DrainDrawPipe(DrawPipe::ReasonDraw);
        scheduler.EndRendering();
        auto* found = texture_cache.TryGetImage(native_verify->image, native_verify->uid);
        if (!found) {
            native_verify.reset();
            return;
        }
        auto& image = *found;
        runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
                        native_verify->range);
        runtime.FlushBarriers();
        native_renderer->VerifyCompare(vk::Image(image.backing->image), native_verify->range.base.level,
                                       native_verify->range.base.layer);
        native_verify.reset();
        native_renderer->VerifyPoll(); // stage B is drained: DepthVerifyFinish polls there too
    }
}

void Rasterizer::Draw(bool is_indexed, u32 index_offset, const PreparedDraw* prepared) {
    RENDERER_TRACE;
    SpartanStats::draws.Step();

    // spartanport: with the draw pipeline this thread only selects the pipeline and hands the draw
    // to the recording thread (DrawRecord there); draws FilterDraw handles itself run here.
    const bool pipelined = UseDrawPipe();
    const bool profile_a = pipelined && SpartanStageProfile::Enabled();
    if (profile_a) {
        stage_a_laps.Start(__rdtsc());
    }
    if (pipelined && !FilterDrawPasses() &&
        !SpartanToggle::Disabled(SpartanToggle::PipelinedMemoryWrites)) {
        PostDraw(nullptr, nullptr, false, 0);
        return;
    }
    if (!pipelined || !FilterDrawPasses()) {
        DrainDrawPipe(DrawPipe::ReasonDraw);
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
        if (!FilterDraw()) {
            return;
        }
    }
    // spartanport: toggle bit 31 (on when set): native draws of the marked passes.
    if (native_active) {
        native_active = false; // one draw per marked range; a lost end marker leaves no stale entry
        if (SpartanToggle::Disabled(SpartanToggle::NativeMesh) && DrawNativeRect()) {
            SpartanStats::CountNativeDraw();
            return;
        }
    }
    // SPARTAN_NATIVE_SURVEY=1 (measurement): the depth-only draws by shader pair, every ~10 s.
    static const bool survey = std::getenv("SPARTAN_NATIVE_SURVEY") != nullptr;
    if (survey && pipelined) {
        const auto& r = liverpool->regs;
        bool color = false;
        for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            color |= r.color_buffers[cb] && r.color_target_mask.GetMask(cb);
        }
        const auto* ps = r.ProgramForStage(0);
        const auto* vs = r.ProgramForStage(1);
        // SPARTAN_NATIVE_SURVEY=all: every draw, with how many pairs cover 50/80/95% of them.
        static const bool survey_all = std::string_view{std::getenv("SPARTAN_NATIVE_SURVEY")} == "all";
        if ((survey_all || (!color && r.depth_buffer.DepthValid())) && vs && vs->Address<u32*>()) {
            static std::map<std::pair<u64, u64>, u64> pairs; // (vs, ps) -> draws
            static u64 total = 0;
            const u64 vh = ProgramHash(*vs);
            const u64 ph = ps && ps->Address<u32*>() ? ProgramHash(*ps) : 0;
            ++pairs[{vh, ph}];
            if ((++total & 0x3ffff) == 0) {
                std::vector<std::pair<u64, std::pair<u64, u64>>> top;
                for (const auto& [k, v] : pairs) top.emplace_back(v, k);
                std::ranges::sort(top, std::greater{});
                std::array<size_t, 3> cover{};
                u64 sum = 0;
                for (size_t i = 0; i < top.size(); ++i) {
                    sum += top[i].first;
                    for (int c = 0; c < 3; ++c) {
                        if (!cover[c] && sum * 100 >= total * u64(c == 0 ? 50 : c == 1 ? 80 : 95)) {
                            cover[c] = i + 1;
                        }
                    }
                }
                std::printf("Native survey: %llu %s draws, %zu shader pairs (50%% in %zu, 80%% in %zu, "
                            "95%% in %zu):",
                            (unsigned long long)total, survey_all ? "all" : "depth-only", top.size(),
                            cover[0], cover[1], cover[2]);
                for (size_t i = 0; i < std::min<size_t>(top.size(), 12); ++i) {
                    std::printf(" vs %016llx ps %016llx x%llu%s", (unsigned long long)top[i].second.first,
                                (unsigned long long)top[i].second.second, (unsigned long long)top[i].first,
                                i + 1 < 12 ? "," : "");
                }
                std::printf("\n");
            }
        }
    }
    // Every native mesh path below needs the draw pipeline; the engine hook marks its calls anyway.
    if (!pipelined && engine_mesh) {
        static bool said = false;
        if (!std::exchange(said, true)) {
            std::printf("Native renderer: mesh draws off, the draw pipeline is not in use\n");
        }
    }
    u32 native_kind = pipelined && is_indexed && SpartanToggle::Disabled(SpartanToggle::NativeMesh)
                          ? NativeDepthKind(engine_mesh && engine_mesh->mesh_kind != SPARTAN_NATIVE_MATERIAL
                                                ? engine_mesh->mesh_kind : 0)
                          : 0;
    if (native_kind == SPARTAN_DEPTH_SHADOW || native_kind == SPARTAN_DEPTH_SHADOW_ALPHA) {
        // The shadow passes with bones ("has bones" != 0: constant 36, 60 in the alpha-tested one)
        // are their own kinds: other fetch shader.
        const u32 flag = native_kind == SPARTAN_DEPTH_SHADOW ? 36 : 60;
        AmdGpu::Buffer constants;
        std::memcpy(&constants, &liverpool->regs.vs_program.user_data[12], sizeof(constants));
        u32 has_bones = 0;
        if (constants.GetSize() >= (flag + 1) * 4 &&
            SpartanGuest::Read(&has_bones, constants.base_address + flag * 4, 4) && has_bones != 0) {
            native_kind = native_kind == SPARTAN_DEPTH_SHADOW ? u32(SPARTAN_DEPTH_SHADOW_BONES)
                                                               : u32(SPARTAN_DEPTH_SHADOW_ALPHA_BONES);
        }
    }
    const bool native_mesh = native_kind != 0;
    const GraphicsPipeline* native_ref_pipeline = native_mesh ? native_ref[native_kind - 1] : nullptr;
    if (native_ref_pipeline) {
        // The native draw uses the reference pipeline's key: samples, depth clamp, clip and clip
        // space must be this draw's too.
        const auto& key = native_ref_pipeline->GetGraphicsKey();
        const auto& r = liverpool->regs;
        if (r.depth_buffer.NumSamples() != u32(key.num_samples) || (key.num_samples != 1 && !NativeMsaa()) ||
            key.depth_clamp_enable != !r.depth_render_override.disable_viewport_clamp ||
            key.depth_clip_enable != r.clipper_control.ZclipEnable() ||
            key.clip_space != r.clipper_control.clip_space) {
            native_ref_pipeline = nullptr;
        }
        // The velocity pass: a depth target, and the reference's color state (its target format,
        // no blending, the write mask): the native pipeline is built from them.
        if (native_ref_pipeline && native_kind == SPARTAN_NATIVE_VELOCITY) {
            const auto& cb = r.color_buffers[0];
            if (!r.depth_buffer.DepthValid() || key.color_buffers[0].data_format != cb.GetDataFmt() ||
                key.color_buffers[0].num_format != cb.GetNumberFmt() || key.blend_controls[0].enable ||
                r.blend_control[0].enable ||
                key.write_masks[0] != vk::ColorComponentFlags(r.color_target_mask.GetMask(0)) ||
                r.color_target_mask.GetMask(0) != 0xf) { // the native pipeline writes RGBA
                native_ref_pipeline = nullptr;
            }
        }
    }
    // Per kind: native draws, and those left to the emulation (no reference pass yet, constants
    // not copyable, or the rigid pass with bones), every 2^18 depth draws.
    static std::array<u64, 8> native_drawn{}, native_left{};
    const auto native_count = [&](bool drawn) {
        ++(drawn ? native_drawn : native_left)[native_kind];
        if (drawn) {
            draw_prep->NativeDrawn(native_kind == SPARTAN_DEPTH_SHADOW_BONES ? u32(SPARTAN_DEPTH_SHADOW)
                                   : native_kind == SPARTAN_DEPTH_SHADOW_ALPHA_BONES
                                       ? u32(SPARTAN_DEPTH_SHADOW_ALPHA)
                                       : native_kind);
        }
        u64 all = 0;
        for (u32 k = 1; k < native_drawn.size(); ++k) all += native_drawn[k] + native_left[k];
        if ((all & 0x3ffff) == 0) {
            std::printf("Native renderer: pre-pass A %llu native, %llu emulated; shadow %llu native, "
                        "%llu emulated; shadow with bones %llu native, %llu emulated; velocity %llu "
                        "native, %llu emulated; alpha shadow %llu native, %llu emulated; alpha shadow "
                        "with bones %llu native, %llu emulated; alpha pre-pass %llu native, %llu "
                        "emulated\n",
                        (unsigned long long)native_drawn[1], (unsigned long long)native_left[1],
                        (unsigned long long)native_drawn[2], (unsigned long long)native_left[2],
                        (unsigned long long)native_drawn[3], (unsigned long long)native_left[3],
                        (unsigned long long)native_drawn[4], (unsigned long long)native_left[4],
                        (unsigned long long)native_drawn[5], (unsigned long long)native_left[5],
                        (unsigned long long)native_drawn[6], (unsigned long long)native_left[6],
                        (unsigned long long)native_drawn[7], (unsigned long long)native_left[7]);
        }
    };
    std::optional<NativeMesh> verify_rings; // posted right before the emulated draw (below)
    const char* depth_refused = nullptr; // why a depth kind's draw with a reference pass stays emulated
    if (native_ref_pipeline) {
        // Bones and constants into the constant ring, as the emulated draws get them.
        const auto& ud = liverpool->regs.vs_program.user_data;
        const bool velocity = native_kind == SPARTAN_NATIVE_VELOCITY;
        AmdGpu::Buffer bones, constants, prev_bones;
        std::memcpy(&bones, &ud[8], sizeof(bones));
        std::memcpy(&constants, &ud[12], sizeof(constants));
        bool sharps_ok = true;
        input_refusal = nullptr;
        std::array<AmdGpu::Buffer, 16> rings_inputs{};
        std::array<u8, 16> rings_locations{};
        u8 rings_count = 0;
        s8 rings_offset_sgpr = -1;
        if (velocity) {
            // The velocity shader's buffers (current bones, constants, previous bones) are V#s in
            // its flattened user data: the SGPRs, then what its SRT walker reads behind them (the
            // constants live past the 16 SGPRs), as the emulation's pipeline builds it.
            const auto* info = native_ref_pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
            std::array<u32, 64> flat{};
            sharps_ok = info && info->buffers.size() >= 3 && info->srt_info.flattened_bufsize_dw <= flat.size() &&
                        ud.size() <= flat.size();
            for (u32 i = 0; sharps_ok && i < 3; ++i) {
                sharps_ok = !info->buffers[i].IsSpecial() &&
                            info->buffers[i].post_op == Shader::SharpFetchPostOp::None;
            }
            sharps_ok = sharps_ok && ReadVelocityInputs(*info, ud, memory, rings_inputs, rings_locations,
                                                        rings_count, rings_offset_sgpr);
            if (sharps_ok) {
                std::memcpy(flat.data(), ud.data(), ud.size() * sizeof(u32));
                if (info->srt_info.walker_func) {
                    info->srt_info.walker_func(ud.data(), flat.data());
                }
                sharps_ok = info->buffers[0].sharp_fetch.Fetch(flat.data(), &bones) &&
                            info->buffers[1].sharp_fetch.Fetch(flat.data(), &constants) &&
                            info->buffers[2].sharp_fetch.Fetch(flat.data(), &prev_bones);
            }
        }
        NativeMesh rings{.kind = native_kind};
        const bool prepass_alpha = native_kind == SPARTAN_DEPTH_PREPASS_ALPHA;
        if (native_kind >= SPARTAN_DEPTH_SHADOW_ALPHA && native_kind <= SPARTAN_DEPTH_PREPASS_ALPHA) {
            // The inputs the native shader reads, from this draw's own fetch shader. The rigid
            // alpha-tested shadow reads the first two (its fetch may also have the bone inputs).
            const u8 expected = native_kind == SPARTAN_DEPTH_SHADOW_ALPHA ? 2 : prepass_alpha ? 5 : 4;
            const auto* info = native_ref_pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
            sharps_ok = info && ReadVelocityInputs(*info, ud, memory, rings_inputs, rings_locations, rings_count,
                                                   rings_offset_sgpr, prepass_alpha ? 4u : 3u, false) &&
                        (rings_count == expected ||
                         (native_kind == SPARTAN_DEPTH_SHADOW_ALPHA && rings_count == 4));
            rings_count = std::min(rings_count, expected);
        }
        if (native_kind == SPARTAN_DEPTH_SHADOW_ALPHA || native_kind == SPARTAN_DEPTH_SHADOW_ALPHA_BONES ||
            prepass_alpha) {
            // T# and S# from the pixel shader's flattened user data, as its emulated pipeline reads them.
            const auto* fs = native_ref_pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
            const auto& pud = liverpool->regs.ps_program.user_data;
            std::array<u32, 64> flat{};
            auto& n = Shader::Info::num_ud_snapshots;
            // The alpha-tested pre-pass also reads its reference from one buffer.
            sharps_ok = sharps_ok && fs && fs->images.size() == 1 && fs->samplers.size() == 1 &&
                        fs->buffers.size() == (prepass_alpha ? 1u : 0u) &&
                        fs->srt_info.flattened_bufsize_dw <= flat.size() && pud.size() <= flat.size() &&
                        n < Shader::Info::MaxUdSnapshots;
            if (sharps_ok) {
                std::memcpy(flat.data(), pud.data(), pud.size() * sizeof(u32));
                if (fs->srt_info.walker_func) {
                    fs->srt_info.walker_func(pud.data(), flat.data());
                }
                Shader::Info::ud_snapshots[n++] = {fs, pud.data(), u32(pud.size()), flat.data(),
                                                   u32(flat.size()), fs->pgm_base};
                rings.alpha_tsharp = fs->images[0].GetSharp(*fs);
                rings.alpha_ssharp = fs->samplers[0].GetSharp(*fs);
                --n;
                AmdGpu::Buffer ref{};
                sharps_ok = !prepass_alpha ||
                            (!fs->buffers[0].IsSpecial() &&
                             fs->buffers[0].post_op == Shader::SharpFetchPostOp::None &&
                             fs->buffers[0].sharp_fetch.Fetch(flat.data(), &ref) && ref.GetSize() >= 4 &&
                             SpartanGuest::Read(&rings.alpha_ref, ref.base_address, 4));
                const auto& t = rings.alpha_tsharp;
                sharps_ok = sharps_ok && t.Address() != 0 && t.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid &&
                            memory->IsValidGpuMapping(t.Address(), 0) &&
                            IsKnownFormat(t.GetDataFmt(), t.GetNumberFmt());
            }
        }
        rings.inputs = rings_inputs;
        rings.locations = rings_locations;
        rings.num_inputs = rings_count;
        rings.vertex_offset_sgpr = rings_offset_sgpr;
        const auto rigid_ok = [&](u32 flag) {
            // The rigid shader draws only "has bones" == 0 (constant 36, 60 in the alpha-tested pass;
            // with bones the game's shader reads past its bone data).
            if (rings.constants_size < (flag + 1) * 4) return false;
            u32 has_bones = 1;
            if (const u8* mirrored = MirrorBytes(rings.constants_buffer, rings.constants_offset)) {
                std::memcpy(&has_bones, mirrored + flag * 4, 4); // the pass's copy, not the arena now
                return has_bones == 0;
            }
            std::memcpy(&has_bones, constant_ring->Data(rings.constants_offset) + flag * 4, 4);
            return has_bones == 0;
        };
        // Path B: the engine's palette holds the previous frame's bones, then this frame's; the
        // draws of one palette bind one copy of it while its bytes stay the same.
        bool palette_used = false, bones_from_palette = false;
        const u64 half = engine_mesh ? u64(engine_mesh->bone_count) * 64 : 0;
        const VAddr palette = engine_mesh ? engine_mesh->bones : 0;
        // Where the palette is bound: the arena mirror, or the constant ring (null buffer).
        vk::Buffer palette_buffer{};
        u32 palette_offset = 0;
        const auto palette_copy = [&]() -> bool {
            const u64 bytes = 2 * half;
            u32 copied = 0;
            // Each half is bound at its own offset, and the palette must be mapped whole.
            return sharps_ok && half && half % NativeAlignment(instance) == 0 &&
                   memory->ClampRangeSize(palette, bytes) == bytes &&
                   CopyNativeConstants(palette, bytes, palette_offset, copied, palette_buffer, true,
                                       "bone palette copied into the ring");
        };
        if (!velocity && native_kind != SPARTAN_DEPTH_SHADOW && native_kind != SPARTAN_DEPTH_SHADOW_ALPHA && half &&
            bones.GetSize() == half &&
            (bones.base_address == palette || bones.base_address == palette + half) && palette_copy()) {
            // The depth kinds bind one half of the palette as their bones.
            rings.bones_offset = palette_offset + (bones.base_address == palette ? 0u : u32(half));
            rings.bones_size = u32(half);
            rings.bones_buffer = palette_buffer;
            bones_from_palette = true;
        }
        if (velocity && half && prev_bones.base_address == palette && bones.base_address == palette + half &&
            prev_bones.GetSize() == half && bones.GetSize() == half && palette_copy()) {
            rings.prev_bones_offset = palette_offset;
            rings.prev_bones_size = u32(half);
            rings.bones_offset = palette_offset + u32(half);
            rings.bones_size = u32(half);
            rings.prev_bones_buffer = palette_buffer;
            rings.bones_buffer = palette_buffer;
            palette_used = true;
        }
        // The constants each kind's shader reads, in words (a rigid kind: up to its "has bones").
        const bool rigid_kind = native_kind == SPARTAN_DEPTH_SHADOW || native_kind == SPARTAN_DEPTH_SHADOW_ALPHA;
        const u32 constant_words =
            velocity ? 69u
            : native_kind == SPARTAN_DEPTH_SHADOW || native_kind == SPARTAN_DEPTH_SHADOW_BONES ? 37u
            : native_kind == SPARTAN_DEPTH_SHADOW_ALPHA || native_kind == SPARTAN_DEPTH_SHADOW_ALPHA_BONES ? 61u
            : native_kind == SPARTAN_DEPTH_PREPASS_ALPHA ? 73u
                                                         : 33u;
        // The ring copies, each only after the one before it succeeded: constants, bones, then the
        // velocity pass's previous bones.
        if (!sharps_ok) {
            depth_refused = "inputs not readable";
            if (FirstSeen((u64(native_kind) << 48 ^ reinterpret_cast<uintptr_t>(input_refusal)) | 1)) {
                std::printf("Native renderer: depth kind %u inputs not readable: %s\n", u32(native_kind),
                            input_refusal ? input_refusal : "buffers, bones or sampler");
            }
            input_refusal = nullptr;
        } else if (!CopyNativeConstants(constants, rings.constants_offset, rings.constants_size,
                                        rings.constants_buffer)) {
            depth_refused = "constants not copied";
        } else if (rings.constants_size < constant_words * 4) {
            depth_refused = "constants too short";
        } else if (rigid_kind && !rigid_ok(native_kind == SPARTAN_DEPTH_SHADOW ? 36 : 60)) {
            depth_refused = "rigid pass with bones";
        } else if (rigid_kind || ((native_kind == SPARTAN_DEPTH_PREPASS_A ||
                                   native_kind == SPARTAN_DEPTH_PREPASS_ALPHA) && bones.GetSize() == 0)) {
            rings.bones_offset = rings.constants_offset;
            rings.bones_size = rings.constants_size;
            rings.bones_buffer = rings.constants_buffer;
        } else if (!palette_used && !bones_from_palette &&
                   !CopyNativeConstants(bones, rings.bones_offset, rings.bones_size, rings.bones_buffer, true)) {
            depth_refused = "bones not copied";
        }
        if (!depth_refused && velocity && !palette_used &&
            !CopyNativeConstants(prev_bones, rings.prev_bones_offset, rings.prev_bones_size,
                                 rings.prev_bones_buffer, true)) {
            depth_refused = "previous bones not copied";
        }
        if (!depth_refused) {
            if (!native_renderer) {
                native_renderer = std::make_unique<Native::Renderer>(instance, scheduler);
            }
            static u32 verify_every = 0;
            const bool verify = Native::Renderer::VerifyEnabled() && ++verify_every % NativeVerifyEvery() == 0;
            if (verify) {
                rings.kind |= NativeVerifyBit; // also drawn by the emulation right after (DepthVerifyFinish)
                verify_rings = rings;
            } else {
                PostDraw(native_ref_pipeline, nullptr, true, index_offset, nullptr, nullptr, &rings);
                native_count(true);
                return;
            }
        } else {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native renderer: pre-pass through the emulation (%s; bones %u bytes, constants "
                            "%u bytes)\n",
                            depth_refused, bones.GetSize(), constants.GetSize());
            }
        }
    }
    if (native_mesh && !verify_rings) {
        native_count(false);
    }
    if (prepared) {
        draw_prep->Translated(*prepared);
    }
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline({}, prepared);
    const PreparedDraw* used_prepared = pipeline_cache.UsedPrepared();
    if (native_mesh && pipeline && !verify_rings) {
        // The first draw of each native kind goes through the emulation; its pipeline then sets up the
        // render pass of the native ones (single sample, no motion vectors; its color slot has no
        // target: NativeDepthKind).
        const auto& key = pipeline->GetGraphicsKey();
        const auto& fetch = pipeline->GetFetchShader();
        if ((key.num_samples == 1 || NativeMsaa()) && !key.motion_vectors && fetch &&
            fetch->attributes.size() >= (native_kind == SPARTAN_DEPTH_SHADOW || native_kind == SPARTAN_NATIVE_VELOCITY ? 1u
                                         : native_kind == SPARTAN_DEPTH_SHADOW_ALPHA ? 2u
                                         : native_kind == SPARTAN_DEPTH_SHADOW_ALPHA_BONES ? 4u
                                         : native_kind == SPARTAN_DEPTH_PREPASS_ALPHA ? 5u : 3u)) {
            native_ref[native_kind - 1] = pipeline;
        } else {
            static bool said = false;
            if (!std::exchange(said, true)) {
                std::printf("Native renderer: pre-pass through the emulation (samples %u, motion "
                            "vectors %u, clip space %u, fetch attributes %zu)\n",
                            u32(key.num_samples), u32(key.motion_vectors), u32(key.clip_space),
                            fetch ? fetch->attributes.size() : size_t(0));
            }
        }
    }
    if (prepared) {
        draw_prep->Count(pipeline != nullptr &&
                         prepared->state.load(std::memory_order_acquire) == PreparedDraw::Ready &&
                         prepared->reg_checksum == liverpool->gfx_reg_checksum);
    }
    if (profile_a) {
        stage_a_laps.Lap(SpartanStageProfile::APipeline, __rdtsc());
    }
    if (!pipeline) {
        return;
    }
    // spartanport: the game's motion blur is switched off in the settings.
    if (MotionBlurSkipped(*pipeline)) {
        return;
    }
    if (pipelined && FilterDrawPasses()) {
        if (verify_rings) {
            PostDraw(native_ref_pipeline, nullptr, true, index_offset, nullptr, nullptr, &*verify_rings);
        }
        // A material of the engine's mesh call drawn natively with its translated shaders (the
        // pipeline selected above); its vertex inputs come from this draw's fetch shader.
        const auto* material_fs = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        const auto* material_vs = pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
        const bool engine_material = engine_mesh && engine_mesh->mesh_kind == SPARTAN_NATIVE_MATERIAL;
        // Why an engine material stays emulated (nullptr: it goes native).
        const char* material_refused = nullptr;
        if (engine_material) {
            const auto& lr = liverpool->regs;
            const char* ineligible = nullptr;
            material_refused =
                !material_fs || !material_vs ? "stages"
                : !is_indexed ? "not indexed"
                : !SpartanToggle::Disabled(SpartanToggle::NativeMesh) ? "switch off"
                : lr.clipper_control.user_clip_plane_enable != 0 ? "clip planes"
                : lr.num_instances.NumInstances() != 1 ? "instances"
                : lr.num_indices == 0 ? "no vertices"
                : !lr.depth_buffer.DepthValid() ? "no depth"
                : lr.index_buffer_type.index_type != AmdGpu::IndexType::Index16 ? "32-bit indices"
                : lr.polygon_control.enable_polygon_mode ? "polygon mode"
                : !instance.IsVertexInputDynamicState() || instance.MaxPushDescriptors() == 0 ? "device"
                : !MaterialEligible(*pipeline, false, &ineligible) ? ineligible
                : nullptr;
        }
        if (engine_material && !material_refused) {
            NativeMesh rings{.kind = SPARTAN_NATIVE_MATERIAL};
            const auto* vs = pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
            const auto& pipeline_fetch = pipeline->GetFetchShader();
            const KnownInputs known{pipeline_fetch ? &*pipeline_fetch : nullptr,
                                    used_prepared ? used_prepared->vertex.buffers : nullptr};
            const bool use_known = known.fetch && known.sharps && used_prepared->vertex.valid &&
                                   used_prepared->vertex.count == known.fetch->attributes.size();
            input_refusal = nullptr;
            if (vs && ReadVelocityInputs(*vs, liverpool->regs.vs_program.user_data, memory, rings.inputs,
                                         rings.locations, rings.num_inputs, rings.vertex_offset_sgpr, 0u,
                                         false, use_known ? &known : nullptr, true)) {
                if (!native_renderer) {
                    native_renderer = std::make_unique<Native::Renderer>(instance, scheduler);
                }
                static u32 verify_every = 0;
                // The check copies color target 0; with more targets the emulated twin writes the others
                // again, which only matches without blending.
                const auto& material_key = pipeline->GetGraphicsKey();
                const bool checkable =
                    material_key.num_color_attachments == 1 ||
                    std::ranges::none_of(std::span{material_key.blend_controls.data(), material_key.num_color_attachments},
                                         [](const auto& blend) { return blend.enable; });
                if (Native::Renderer::VerifyEnabled() && checkable && ++verify_every % NativeVerifyEvery() == 0) {
                    rings.kind |= NativeVerifyBit; // also drawn by the emulation right after
                    // With its prepared resources, as the unmarked draws below: PostDraw may send it emulated.
                    if (!PostDraw(pipeline, used_prepared, true, index_offset, nullptr, nullptr, &rings)) {
                        return; // it went to the emulation as it is: no twin
                    }
                    material_refused = "checked twin";
                } else {
                    if (PostDraw(pipeline, used_prepared, true, index_offset, nullptr, nullptr, &rings)) {
                        static u64 drawn = 0;
                        if ((++drawn & 0xffff) == 1) {
                            std::printf("Native renderer: material %llu draws\n", (unsigned long long)drawn);
                        }
                    }
                    return;
                }
            } else {
                material_refused = "vertex inputs";
                if (vs && FirstSeen((vs->pgm_hash * 0x9e3779b97f4a7c15ull ^
                                     reinterpret_cast<uintptr_t>(input_refusal)) | 1)) {
                    std::printf("Native renderer: an engine material stays emulated: vs %016llx vertex "
                                "inputs: %s\n", (unsigned long long)vs->pgm_hash,
                                input_refusal ? input_refusal : "no vertex shader");
                }
            }
        }
        // SPARTAN_NATIVE_FULLSCREEN (non-indexed draws: the post chain's full-screen triangles)
        // and SPARTAN_NATIVE_INDEXED=1 (indexed draws outside the engine's mesh calls): drawn
        // natively as materials, with or without depth target, vertex inputs or color target 0, and
        // without color target at all (stage B records nothing when no target is left). They may
        // sample depth images that are not their targets. Into a display buffer only at
        // SPARTAN_NATIVE_FULLSCREEN=2. RectList and QuadList draw with the emulation's pipeline,
        // whose own tessellation stages expand them. The native depth kinds' draws and the
        // emulated twin of a checked one stay emulated.
        const bool unmarked_indexed = is_indexed && !engine_mesh && !native_mesh && !verify_rings && NativeIndexed();
        const bool unmarked_tried = (!is_indexed && NativeFullscreen()) || unmarked_indexed;
        const char* unmarked_refused = nullptr;
        if (unmarked_tried) {
            const NativeRefusalTable table = is_indexed ? RefusedIndexedA : RefusedFullscreenA;
            const auto& r = liverpool->regs;
            const auto& key = pipeline->GetGraphicsKey();
            const auto prim = key.prim_type;
            const auto& pipeline_fetch = pipeline->GetFetchShader();
            // No color target: a depth or stencil draw, with or without pixel shader (stage B draws
            // nothing when it has no depth or stencil attachment either).
            const bool depth_only = key.num_color_attachments == 0;
            const bool stages = material_vs && (material_fs || depth_only);
            const char* ineligible = nullptr;
            const char* refused =
                !stages ? "stages"
                : r.num_indices == 0 ? "no vertices"
                : r.num_instances.NumInstances() != 1 ? "instances"
                : r.clipper_control.user_clip_plane_enable != 0 ? "clip planes"
                : r.polygon_control.enable_polygon_mode ? "polygon mode"
                : !instance.IsVertexInputDynamicState() || instance.MaxPushDescriptors() == 0 ? "device"
                : PrimitiveRefusal(prim) ? PrimitiveRefusal(prim)
                : r.color_buffers[0] && NativeFullscreen() < 2 &&
                        FrameCapture::IsDisplayBuffer(r.color_buffers[0].Address())
                    ? "display target"
                // The emulation follows these passes with its HDR ones, and tags the video frame.
                : (key.hdr_targets & 1u) && material_fs &&
                        (material_fs->pgm_hash == SpartanHdr::GradeLutProgram ||
                         material_fs->pgm_hash == SpartanHdr::FrameCopyProgram)
                    ? "HDR pass"
                : material_fs && material_fs->pgm_hash == SpartanHdr::VideoConvertProgram ? "video convert"
                : !MaterialEligible(*pipeline, depth_only, &ineligible) ? ineligible
                : nullptr;
            if (ineligible) {
                // Once per case: the shaders and why their pipeline stays emulated.
                const u64 vs_hash = material_vs ? material_vs->pgm_hash : 0;
                const u64 ps_hash = material_fs ? material_fs->pgm_hash : 0;
                if (FirstSeen(((vs_hash * 0x9e3779b97f4a7c15ull ^ ps_hash) * 31 ^
                               reinterpret_cast<uintptr_t>(ineligible)) | 1)) {
                    std::printf("Native renderer: a %s draw stays emulated: vs %016llx ps %016llx, %s "
                                "(color targets %u, samples %u)\n",
                                is_indexed ? "indexed" : "fullscreen", (unsigned long long)vs_hash,
                                (unsigned long long)ps_hash, ineligible, u32(key.num_color_attachments),
                                u32(key.num_samples));
                }
            }
            if (!stages) {
                // Once per shape: the stages the pipeline has, its color targets and depth.
                u32 shape = u32(key.num_color_attachments) << 8 | u32(r.depth_buffer.DepthValid()) << 7 |
                            u32(is_indexed) << 6;
                for (u32 i = 0; i < Shader::MaxStageTypes; ++i) {
                    shape |= pipeline->GetStages()[i] ? 1u << i : 0u;
                }
                if (FirstSeen(u64(shape) << 32 | 0x5eed)) {
                    std::string names;
                    static constexpr const char* stage_names[] = {"FS", "TCS", "TES", "VS", "GS", "CS"};
                    static_assert(std::size(stage_names) == Shader::MaxStageTypes);
                    for (u32 i = 0; i < Shader::MaxStageTypes; ++i) {
                        if (pipeline->GetStages()[i]) {
                            names += names.empty() ? stage_names[i] : std::string{"+"} + stage_names[i];
                        }
                    }
                    std::printf("Native renderer: a %s draw has stages %s (color targets %u, depth %u) and "
                                "stays emulated\n",
                                is_indexed ? "indexed" : "fullscreen", names.empty() ? "none" : names.c_str(),
                                u32(key.num_color_attachments), u32(r.depth_buffer.DepthValid()));
                }
            }
            NativeMesh rings{.kind = u32(SPARTAN_NATIVE_MATERIAL) | NativeUnmarkedBit |
                                     (is_indexed ? 0u : NativeNoIndexBit)};
            if (!refused && FallbackPipeline(pipeline).load(std::memory_order_relaxed) == pipeline) {
                const u64 sampled = SampledKey(*pipeline, r);
                if (UnmarkedFallback(sampled).load(std::memory_order_relaxed) == sampled) {
                    refused = "samples its target or a stencil (seen on stage B)";
                }
            }
            if (!refused && pipeline_fetch && !pipeline_fetch->attributes.empty()) {
                // The pipeline's parsed fetch shader (the emulation binds the draw's vertices by
                // it), with the V#s a preparation worker read when there are; else read here.
                const bool use_sharps = used_prepared && used_prepared->vertex.buffers && used_prepared->vertex.valid &&
                                        used_prepared->vertex.count == pipeline_fetch->attributes.size();
                const KnownInputs known{&*pipeline_fetch, use_sharps ? used_prepared->vertex.buffers : nullptr};
                if (!ReadVelocityInputs(*material_vs, r.vs_program.user_data, memory, rings.inputs,
                                        rings.locations, rings.num_inputs, rings.vertex_offset_sgpr, 0u,
                                        false, &known, true)) {
                    refused = "vertex inputs";
                }
            } else if (!refused) {
                // No vertex inputs: the draw's offset as GetDrawOffsets finds it.
                rings.vertex_offset_sgpr = pipeline_fetch ? pipeline_fetch->vertex_offset_sgpr : s8(-1);
            }
            if (!refused) {
                if (!native_renderer) {
                    native_renderer = std::make_unique<Native::Renderer>(instance, scheduler);
                }
                // With its prepared resources: a draw stage B gives back to DrawRecord keeps the
                // emulation's fast paths. Buffers not in the ring are bound from the buffer cache
                // on stage B (BindMaterial), so PostDraw sends it native.
                PostDraw(pipeline, used_prepared, is_indexed, index_offset, nullptr, nullptr, &rings);
                static std::array<u64, 2> drawn{};
                if ((++drawn[is_indexed] & 0xfff) == 1) {
                    std::printf("Native renderer: %s %llu draws\n", is_indexed ? "indexed" : "fullscreen",
                                (unsigned long long)drawn[is_indexed]);
                }
                return;
            }
            NativeRefused(table, refused);
            unmarked_refused = refused;
        }
        // Why this draw stays emulated (the coverage breakdown, SPARTAN_FRAME_STATS).
        if (SpartanStats::enabled) {
            post_where = native_mesh || (verify_rings && !engine_material) ? "depth kind"
                         : unmarked_tried                                  ? (is_indexed ? "indexed" : "fullscreen")
                         : engine_material                                 ? "engine material"
                         : engine_mesh                                     ? "engine mesh"
                         : is_indexed                                      ? "indexed"
                                                                           : "fullscreen";
            post_why = verify_rings ? "checked twin"
                       : native_mesh ? (native_ref_pipeline ? depth_refused : "no reference pass")
                       : unmarked_tried  ? unmarked_refused
                       : engine_material ? material_refused
                       : engine_mesh     ? "kind without a native path"
                                         : "switch off";
        }
        PostDraw(pipeline, used_prepared, is_indexed, index_offset);
        return;
    }
    DrawRecord(pipeline, used_prepared, is_indexed, index_offset);
}

void Rasterizer::DiagPassBoundary(bool force) {
    static const bool enabled = [] {
        const char* env = std::getenv("SPARTAN_DIAG_IMAGES");
        return env && *env == '1';
    }();
    if (!enabled) {
        return;
    }
    const auto& regs = Regs();
    std::array<VAddr, 8> addresses{};
    for (u32 cb = 0; cb < addresses.size(); ++cb) {
        if (regs.color_buffers[cb]) {
            addresses[cb] = regs.color_buffers[cb].Address();
        }
    }
    if (!force && addresses == diag_addresses) {
        return;
    }
    if (FrameCapture::IsRecording() && !diag_targets.empty()) {
        char tag[16];
        std::snprintf(tag, sizeof(tag), "p%03u", diag_pass++);
        const auto targets = diag_targets;
        for (const auto image_id : targets) {
            texture_cache.DiagDumpImage(image_id, tag);
        }
    }
    diag_targets.clear();
    diag_addresses = force ? std::array<VAddr, 8>{} : addresses;
}

void Rasterizer::StartFrame(VideoCore::ImageId display) {
    scene_started = false;
    const bool upscaler_changed = upscaler->OnFrameStart();
    camera_motion->OnDisplayPass(display);
    if (upscaler_changed) {
        object_motion->InvalidateHistory();
        camera_motion->InvalidateHistory();
    }
    camera_motion->SetJitter(upscaler->Jitter());
    object_motion->OnFrameStart();
    NoteFrameStart();
    static const char* scene_debug = std::getenv("SPARTAN_SCENE_DEBUG");
    scene_debug_frame = scene_debug && std::remove(scene_debug) == 0;
    scene_targets->debug = scene_debug_frame;
}

void Rasterizer::NoteDisplayDraw() {
    // spartanport: the pass copying a finished frame to a display buffer; the previous draw's
    // target is that frame. SpartanPort copies with two draws and draws its HUD there too: the
    // frame starts once per display pass (scene TAA) or per display buffer (everything else), a
    // second start would drop the camera history every frame.
    const auto& regs = Regs();
    const auto display_address = regs.color_buffers[0].Address();
    const bool display_draw = regs.color_buffers[0] && FrameCapture::IsDisplayBuffer(display_address);
    const bool new_display_pass = display_draw && !in_display_pass;
    in_display_pass = display_draw;
    const bool new_display_buffer = display_draw && display_address != last_display_buffer;
    bool start_frame = false;
    if (upscaler->SceneTaa()) {
        // The game repeats a finished frame at 30 fps: a display pass without a scene (no composite
        // since the last one) neither restarts the upscaler nor advances the jitter.
        const bool repeated_frame = new_display_pass && camera_motion->Enabled() &&
                                    camera_motion->ViewProjectionCamera() &&
                                    !upscaler->CompositePassed();
        if (repeated_frame) {
            camera_motion->OnDisplayPass(cb_descs[0].first);
        }
        start_frame = camera_motion->Enabled() && new_display_pass && !repeated_frame;
    } else {
        start_frame = camera_motion->Enabled() && new_display_buffer;
        // Pit of Tartarus draws its scene into the display buffer it presents next, before the
        // composite (18/12): that is not a frame start, or the scene depth is dropped mid-scene and
        // the upscale never runs. Its display copy after the composite starts the frame. A scene that
        // never composites stops the skipping after 2000 draws.
        const bool mid_scene = start_frame && camera_motion->Ready() &&
                               upscaler->Enabled() && upscaler->SceneOpen();
        if (mid_scene && display_skip_draws < 2000) {
            ++display_skip_draws;
            return;
        }
        if (start_frame) display_skip_draws = 0;
        // Frames that start at their pre-pass (StartsAtPrepass); menus and loading screens have none.
        if (start_frame && upscaler->StartsAtPrepass() && ++prepass_start_buffers < 8) {
            start_frame = false;
        }
    }
    if (new_display_buffer) {
        last_display_buffer = display_address;
    }
    if (start_frame) {
        StartFrame(cb_descs[0].first);
    } else if (!camera_motion->Enabled() && new_display_buffer) {
        // Without an upscaler: still count the frame (SPARTAN_GPU_PROFILE, SPARTAN_BUFFER_STATS),
        // once per display buffer since the HUD draws into it as well.
        // ponytail: assumes flips rotate display buffers; a single-buffer game counts one frame.
        NoteFrameStart();
    }
}

void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const PreparedDraw* used_prepared,
                            bool is_indexed, u32 index_offset) {
    const char* emulated_where = std::exchange(record_where, nullptr);
    const char* emulated_why = std::exchange(record_why, nullptr);
    draw_recorded = true;
    std::unique_lock<SpartanSpin::RecursiveLock> resolve_guard{resolve_lock, std::defer_lock};
    if (lock_resolve) {
        resolve_guard.lock();
    }
    // A block recorded next to others polls once before it (FlushBlock), not per draw.
    if (DrawPipe::OnStageB() && !lock_resolve) {
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
        StageLap(SpartanStageProfile::Pending);
    }
    // A native full-screen draw that fell back here already ran the upscaler's pending work and
    // per-draw hooks (DrawNativeMesh): running them again would trigger the upscale twice.
    const bool hooks_ran = std::exchange(draw_hooks_ran, false);
    if (!hooks_ran) {
        upscaler->RunPending();
    }
    DiagPassBoundary(false);
    const auto& regs = Regs();
    if (!hooks_ran) { // else DrawNativeMesh already noted this draw
        NoteDisplayDraw();
    }
    bind_prepared = used_prepared;
    motion_draw = pipeline->GetGraphicsKey().motion_vectors;
    motion_geometry = 0;
    StageLap(SpartanStageProfile::Frame);

    PrepareRenderState(pipeline);
    StageLap(SpartanStageProfile::RenderState);
    if (!hooks_ran) {
        UpscalerDrawHooks(pipeline);
    }
    StageLap(SpartanStageProfile::Frame);
    const PreparedDraw* draw_prepared = bind_prepared;
    // spartanport: vertex and index buffers are resolved while the helper binds textures (their
    // commands are recorded after BeginRendering, as before).
    draw_inputs = {pipeline, draw_prepared, index_offset, is_indexed, true, false};
    // Binding takes the resolve lock itself where it reaches shared state (its start only reads).
    if (resolve_guard.owns_lock()) {
        resolve_guard.unlock();
    }
    const bool bound = BindResources(pipeline);
    if (lock_resolve) {
        resolve_guard.lock();
    }
    StageLap(SpartanStageProfile::Bind);
    bind_prepared = nullptr; // indirect draws and dispatches bind without prepared sharps
    const bool inputs_resolved = draw_inputs.resolved;
    draw_inputs.pending = false;
    if (!bound) {
        return;
    }
    const auto state = BeginRendering(pipeline);
    StageLap(SpartanStageProfile::Begin);
    // spartanport: native-HDR float scene targets: a pipeline with a float attachment the image
    // could not have is not drawn (BeginRenderingFull logged it).
    if (hdr_skip) {
        if (resolve_guard.owns_lock()) {
            resolve_guard.unlock();
        }
        return;
    }
    // Vertex and index inputs only reach the shared caches through ObtainBuffer, which takes
    // the lock itself.
    if (resolve_guard.owns_lock()) {
        resolve_guard.unlock();
    }

    if (!inputs_resolved) {
        ResolveVertexBuffers(pipeline, draw_prepared);
        if (is_indexed) {
            ResolveIndexBuffer(index_offset);
        }
    }
    EmitVertexBuffers();
    if (is_indexed) {
        EmitIndexBuffer();
    }
    StageLap(SpartanStageProfile::Inputs);

    if (needs_barrier) {
        runtime.FlushBarriers();
    }
    StageLap(SpartanStageProfile::Barriers);

    // spartanport: screen-space (clip disabled) draws into the upscaler's output-size images.
    push_data.xscale *= target_scale[0];
    push_data.xoffset *= target_scale[0];
    push_data.yscale *= target_scale[1];
    push_data.yoffset *= target_scale[1];
    if (lock_resolve && motion_draw && motion_geometry) {
        resolve_guard.lock(); // object motion
    }
    if (motion_draw && motion_geometry) {
        const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
        const auto [base_vertex, first_instance] =
            GetDrawOffsets(regs, vs, pipeline->GetFetchShader());
        const u32 index_size =
            regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16 ? 2u : 4u;
        const VAddr index_address = is_indexed
            ? regs.index_base_address.Address<VAddr>() + u64(index_offset) * index_size : 0;
        // Without a character-size skeleton the draw is gated on its bone palette changing
        // since last frame (model constants follow the camera, the palette does not). The
        // check comes first: most gated draws are static world pieces with long index lists.
        static const bool all_motion = [] {
            const char* value = std::getenv("SPARTAN_OBJECT_MOTION_ALL");
            return value && value[0] == '1';
        }();
        bool gated = !all_motion;
        u64 palette = 0;
        for (const auto& resource : vs.buffers) {
            if (resource.IsSpecial()) continue;
            const auto buffer = resource.GetSharp(vs);
            const u32 size = buffer.GetSize();
            if (!buffer.Valid() || buffer.GetStride() != 16) continue;
            const auto role = Motion::ClassifyBuffer(size);
            if (role == Motion::BufferRole::Skeleton) {
                gated = false;
                break;
            }
            const VAddr address = buffer.base_address;
            if (role == Motion::BufferRole::SmallSkeleton &&
                memory->IsValidGpuMapping(address, 0) &&
                memory->ClampRangeSize(address, size) == size) {
                palette = XXH3_64bits_withSeed(reinterpret_cast<const void*>(address), size,
                                               palette);
            }
        }
        push_data.motion_param = 0;
        if (!gated || object_motion->Moving({.shader = vs.pgm_hash,
                                             .geometry = motion_geometry,
                                             .indices = index_address,
                                             .index_count = regs.num_indices,
                                             .instances = regs.num_instances.NumInstances(),
                                             .first_instance = first_instance},
                                            palette)) {
            Motion::VertexRange range{base_vertex, regs.num_indices};
            u64 topology = 0;
            if (is_indexed) {
                range = {};
                const u64 bytes = u64(regs.num_indices) * index_size;
                if (index_address && memory->IsValidGpuMapping(index_address, 0) &&
                    memory->ClampRangeSize(index_address, bytes) == bytes) {
                    const bool restart = regs.enable_primitive_restart != 0;
                    const u32 count = regs.num_indices;
                    const auto scanned = object_motion->IndexRange(
                        {index_address, count, index_size, s32(base_vertex), restart}, [&] {
                            const auto* data = reinterpret_cast<const void*>(index_address);
                            const auto scan_range =
                                index_size == 2
                                    ? Motion::IndexedRange(
                                          std::span(static_cast<const u16*>(data), count),
                                          s32(base_vertex), restart)
                                    : Motion::IndexedRange(
                                          std::span(static_cast<const u32*>(data), count),
                                          s32(base_vertex), restart);
                            return Motion::IndexRangeCache::Result{scan_range,
                                                                   XXH3_64bits(data, bytes)};
                        });
                    range = scanned.range;
                    topology = scanned.topology;
                }
            }
            push_data.motion_param = object_motion->PrepareDraw({
                .shader = vs.pgm_hash,
                .geometry = motion_geometry,
                .indices = index_address,
                .topology = topology,
                .index_count = regs.num_indices,
                .instances = regs.num_instances.NumInstances(),
                .first_instance = first_instance,
                .vertices = range,
            });
        }
    }
    // The descriptors go into this block's stream: no shared state.
    if (resolve_guard.owns_lock()) {
        resolve_guard.unlock();
    }
    pipeline->BindResources(set_writes, push_data);
    if (lock_resolve) {
        resolve_guard.lock(); // the upscaler's jitter
    }
    SetDrawJitter();
    // The rest records this draw's own state into the block's stream.
    if (resolve_guard.owns_lock()) {
        resolve_guard.unlock();
    }
    UpdateDynamicState(pipeline, is_indexed);
    MarkPass(pipeline, state);
    scheduler.BeginRendering(state);

    const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto& fetch_shader = pipeline->GetFetchShader();
    const auto [vertex_offset, instance_offset] = GetDrawOffsets(regs, vs_info, fetch_shader);

    const vk::Pipeline handle = pipeline->Handle();
    const vk::Pipeline square = SquarePass(*pipeline);
    const u32 num_indices = regs.num_indices;
    const u32 num_instances = regs.num_instances.NumInstances();
    const u32 first_vertex = vertex_offset;
    const u32 first_instance = instance_offset;
    // A native material draw after this one, even in the same pass, has to bind its own again.
    scheduler.GetDynamicState().bound_pipeline = nullptr;
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        const auto draw = [&] {
            if (is_indexed) {
                cmdbuf.drawIndexed(num_indices, num_instances, 0, s32(first_vertex),
                                   first_instance);
            } else {
                cmdbuf.draw(num_indices, num_instances, first_vertex, first_instance);
            }
        };
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
        draw();
        if (square) [[unlikely]] {
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, square);
            draw();
        }
    });
    // spartanport: native HDR: the game's colour-grading LUT drew into a float scene target; its grade
    // moves onto the unclipped scene (SceneTargets::HdrLutGrade), so highlights stay above white.
    // The frame copy into a float display buffer: the scene from Game to UI Brightness, before the HUD.
    if (hdr_draw_target) {
        const auto* ps_grade = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        const u64 ps_hash = ps_grade ? ps_grade->pgm_hash : 0;
        if ((ps_hash == SpartanHdr::GradeLutProgram && scene_targets->HdrLutGrade(hdr_draw_target)) ||
            (ps_hash == SpartanHdr::FrameCopyProgram && scene_targets->HdrIntermediate(hdr_draw_target))) {
            begin_memo.valid = false; // the pass ended the rendering: the next draw begins it again
        }
    }
    if (FrameCapture::Active()) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        FrameCapture::Draw(vs_info.pgm_hash, ps ? ps->pgm_hash : 0, num_indices, num_instances);
        if (const auto& bc = regs.blend_control[0]; bc.enable && regs.color_buffers[0]) {
            char note[128];
            std::snprintf(note, sizeof(note), "\n  blend ps %08x idx %u: src %u dst %u func %u z %u%u",
                          u32(ps ? ps->pgm_hash : 0), num_indices, u32(bc.color_src_factor),
                          u32(bc.color_dst_factor), u32(bc.color_func),
                          u32(regs.depth_control.depth_enable),
                          u32(regs.depth_control.depth_write_enable));
            FrameCapture::Note(note);
        }
    }
    DebugState.IncDrawCall();
    SpartanStats::Count(SpartanStats::coverage.draws_emulated);
    NoteEmulated(emulated_where ? emulated_where : DrawPipe::OnStageB() ? "draw pipe" : "not pipelined",
                 emulated_why ? emulated_why : "unlabelled", *pipeline, is_indexed);

    ResetBindings(false);
    scheduler.KickRecording();
}

void Rasterizer::DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 stride,
                              u32 max_count, VAddr count_address, u16 vertex_sgpr_offset,
                              u16 instance_sgpr_offset) {
    RENDERER_TRACE;
    SpartanStats::Count(SpartanStats::indirect_draws);
    // spartanport: like direct draws, handed to the recording thread after the pipeline selection
    // (else the GPU thread waited here for a whole frame of queued draws).
    const bool pipelined = UseDrawPipe() && FilterDrawPasses() &&
                           !SpartanToggle::Disabled(SpartanToggle::PipelinedIndirectDraws);
    if (!pipelined) {
        DrainDrawPipe();
        scheduler.PopPendingOperations();
        if (!FilterDraw()) {
            return;
        }
    }

    const DrawIndirectParams params = {
        .vertex_sgpr_offset = vertex_sgpr_offset,
        .instance_sgpr_offset = instance_sgpr_offset,
    };
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline(params);
    if (!pipeline) {
        return;
    }
    const IndirectDraw indirect = {arg_address + offset, count_address, stride, max_count};
    if (pipelined) {
        PostDraw(pipeline, nullptr, is_indexed, 0, nullptr, &indirect);
        return;
    }
    DrawIndirectRecord(pipeline, is_indexed, indirect);
}

void Rasterizer::DrawIndirectRecord(const GraphicsPipeline* pipeline, bool is_indexed,
                                    const IndirectDraw& indirect) {
    if (DrawPipe::OnStageB()) {
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
    }
    const VAddr count_address = indirect.count;
    const u32 stride = indirect.stride;
    const u32 max_count = indirect.max_count;

    // Indirect arguments may be GPU-written: leave these draws on camera fallback.
    motion_draw = false;
    motion_geometry = 0;
    upscaler->RunPending();
    PrepareRenderState(pipeline);
    if (upscaler->Enabled() && pipeline->GetGraphicsKey().mrt_mask) {
        upscaler->OnGraphicsDraw(pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash,
                                 cb_descs[0].first);
    }
    if (upscaler->Enabled() && std::popcount(UiColorMask(pipeline, true)) == 1) {
        const auto& viewport = Regs().viewports[0];
        upscaler->OnDraw(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                         cb_descs[0].first, db_desc.first,
                         UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2));
    }
    if (!BindResources(pipeline)) {
        return;
    }
    const auto state = BeginRendering(pipeline);
    if (hdr_skip) {
        return;
    }

    BindVertexBuffers(pipeline);
    if (is_indexed) {
        BindIndexBuffer();
    }

    const auto [buffer, base] =
        buffer_cache.ObtainBuffer(indirect.args, stride * max_count, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, stride * max_count);

    const VideoCore::Buffer* count_buffer;
    u64 count_offset;
    if (count_address != 0) {
        std::tie(count_buffer, count_offset) = buffer_cache.ObtainBuffer(count_address, 4, false);
        needs_barrier |= runtime.IsBufferAccessed(count_buffer, count_offset, 4);
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    // spartanport: screen-space (clip disabled) draws into the upscaler's output-size images.
    push_data.xscale *= target_scale[0];
    push_data.xoffset *= target_scale[0];
    push_data.yscale *= target_scale[1];
    push_data.yoffset *= target_scale[1];
    pipeline->BindResources(set_writes, push_data);
    draw_jitter = {};
    if (upscaler->Enabled() && JitteredDepth(db_desc.first)) {
        draw_jitter = upscaler->Jitter();
        upscaler->NoteJitterDraw(Regs().IsClipDisabled() ? 2u
                                 : (draw_jitter[0] != 0.0f || draw_jitter[1] != 0.0f) ? 0u : 3u);
    }
    UpdateDynamicState(pipeline, is_indexed);
    MarkPass(pipeline, state);
    scheduler.BeginRendering(state);

    ASSERT(stride == (is_indexed ? sizeof(VkDrawIndexedIndirectCommand)
                                 : sizeof(VkDrawIndirectCommand)));
    const vk::Pipeline handle = pipeline->Handle();
    const vk::Pipeline square = SquarePass(*pipeline);
    const vk::Buffer args = buffer->Handle();
    const u64 args_offset = base;
    const vk::Buffer counts = count_address != 0 ? count_buffer->Handle() : vk::Buffer{};
    const u64 counts_offset = count_address != 0 ? count_offset : 0;
    scheduler.GetDynamicState().bound_pipeline = nullptr; // as in DrawRecord
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        for (const vk::Pipeline bound : {handle, square}) {
            if (!bound) {
                break;
            }
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, bound);
            if (is_indexed) {
                if (counts) {
                    cmdbuf.drawIndexedIndirectCount(args, args_offset, counts, counts_offset, max_count,
                                                    stride);
                } else {
                    cmdbuf.drawIndexedIndirect(args, args_offset, max_count, stride);
                }
            } else if (counts) {
                cmdbuf.drawIndirectCount(args, args_offset, counts, counts_offset, max_count, stride);
            } else {
                cmdbuf.drawIndirect(args, args_offset, max_count, stride);
            }
        }
    });
    DebugState.IncDrawCall();
    SpartanStats::Count(SpartanStats::coverage.draws_emulated);
    NoteEmulated("indirect", "no native path", *pipeline, is_indexed);

    ResetBindings(false);
    scheduler.KickRecording();
}

void Rasterizer::DispatchDirect() {
    RENDERER_TRACE;
    SpartanStats::dispatches.fetch_add(1, std::memory_order_relaxed);
    // spartanport: like draws, handed to the draw recording thread after the pipeline selection.
    const bool pipelined = UseDrawPipe() && !SpartanToggle::Disabled(SpartanToggle::PipelinedDispatch);
    if (!pipelined) {
        DrainDrawPipe();
    }
    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline) {
        return;
    }
    if (pipelined) {
        PostDraw(pipeline, nullptr, false, 0, &CsRegs());
        return;
    }
    DispatchRecord(pipeline);
}

void Rasterizer::DispatchRecord(const ComputePipeline* pipeline) {
    FrameCapture::Poll();
    gbuffer_draw = false;
    upscaler->RunPending();
    prepass_depth = {};
    scan_camera = false;

    scheduler.PopPendingOperations();
    DiagPassBoundary(true);

    const auto& cs_program = CsRegs();

    const auto& cs = pipeline->GetStage(Shader::SwStage::Compute);
    // After the resource binding: its transfers (image uploads, downloads) mark themselves.
    const auto mark = [&] {
        if (auto* profiler = GpuProfiler::Get()) {
            profiler->Mark(cs.pgm_hash ^ 0xD15Aull, [&] {
                return fmt::format("dispatch cs {:016x} ({}x{}x{} groups)", cs.pgm_hash,
                                   cs_program.dim_x, cs_program.dim_y, cs_program.dim_z);
            });
        }
    };
    if (upscaler->Enabled()) {
        upscaler->OnDispatch(cs.pgm_hash);
    }
    if (ExecuteShaderHLE(cs, Regs(), cs_program, *this)) {
        return;
    }
    if (NativeCompute() || SpartanStats::enabled) {
        LogDispatch(*pipeline, false);
    }
    bool native = false; // bound by BindNativeCompute; the rest is the same for both
    if (NativeCompute()) {
        // The copies and clears the emulation recognizes in a dispatch are done there (or the
        // dispatch skipped), as BindResources does first.
        if (IsComputeImageCopy(pipeline) || IsComputeMetaClear(pipeline) || IsComputeImageClear(pipeline)) {
            return;
        }
        native = BindNativeCompute(*pipeline);
        if (!native) {
            NativeRefused(RefusedDispatch, bind_refusal);
            if (needs_barrier) {
                runtime.FlushBarriers(); // the emulation's bind would not queue these transitions again
            }
            ResetBindings(true);
        }
    }

    if (!native && !BindResources(pipeline)) {
        return;
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    mark();
    pipeline->BindResources(set_writes, push_data);

    const vk::Pipeline handle = pipeline->Handle();
    const u32 dim_x = cs_program.dim_x, dim_y = cs_program.dim_y, dim_z = cs_program.dim_z;
    if (FrameCapture::Active()) {
        FrameCapture::Dispatch(cs.pgm_hash, dim_x, dim_y, dim_z);
    }
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (Scheduler::FullBarriers()) {
            Scheduler::RecordFullBarrier(cmdbuf);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatch(dim_x, dim_y, dim_z);
        if (Scheduler::FullBarriers()) {
            Scheduler::RecordFullBarrier(cmdbuf);
        }
    });
    DebugState.IncDispatch();
    SpartanStats::Count(native ? SpartanStats::coverage.dispatches_native
                               : SpartanStats::coverage.dispatches_recorded);
    if (native) {
        static u64 dispatched = 0;
        if ((++dispatched & 0xfff) == 1) {
            std::printf("Native renderer: compute %llu dispatches\n", (unsigned long long)dispatched);
        }
    }

    // spartanport diagnostics: SPARTAN_DIAG_IMAGES=1 writes the images a dispatch read and wrote, after
    // it, while a frame capture records (SPARTAN_CAPTURE_TRIGGER).
    static const bool diag_images = [] {
        const char* env = std::getenv("SPARTAN_DIAG_IMAGES");
        return env && *env == '1';
    }();
    if (diag_images && FrameCapture::IsRecording()) {
        char tag[32];
        std::snprintf(tag, sizeof(tag), "cs%08x", static_cast<u32>(cs.pgm_hash));
        const auto images = bound_images;
        for (const auto image_id : images) {
            texture_cache.DiagDumpImage(image_id, tag);
        }
    }

    ResetBindings(true);
    scheduler.KickRecording();
}

void Rasterizer::DispatchIndirect(VAddr address, u32 offset, u32 size) {
    RENDERER_TRACE;
    SpartanStats::Count(SpartanStats::indirect_dispatches);
    // spartanport: handed to the recording thread like direct dispatches.
    const bool pipelined = UseDrawPipe() && !SpartanToggle::Disabled(SpartanToggle::PipelinedIndirectDraws);
    if (!pipelined) {
        DrainDrawPipe();
    }
    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline) {
        return;
    }
    if (pipelined) {
        const IndirectDraw indirect = {address + offset, 0, size, 1};
        PostDraw(pipeline, nullptr, false, 0, &CsRegs(), &indirect);
        return;
    }
    DispatchIndirectRecord(pipeline, address + offset, size);
}

void Rasterizer::DispatchIndirectRecord(const ComputePipeline* pipeline, VAddr address,
                                        u32 size) {
    scheduler.PopPendingOperations();
    const u32 offset = 0;
    if (NativeCompute() || SpartanStats::enabled) {
        LogDispatch(*pipeline, true); // stays emulated: its group counts are in GPU memory
    }

    if (!BindResources(pipeline)) {
        return;
    }

    const auto [buffer, base] = buffer_cache.ObtainBuffer(address + offset, size, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    pipeline->BindResources(set_writes, push_data);

    const vk::Pipeline handle = pipeline->Handle();
    const vk::Buffer args = buffer->Handle();
    const u64 args_offset = base;
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (Scheduler::FullBarriers()) {
            Scheduler::RecordFullBarrier(cmdbuf);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatchIndirect(args, args_offset);
        if (Scheduler::FullBarriers()) {
            Scheduler::RecordFullBarrier(cmdbuf);
        }
    });
    DebugState.IncDispatch();
    SpartanStats::Count(SpartanStats::coverage.dispatches_recorded);

    ResetBindings(true);
    scheduler.KickRecording();
}

u64 Rasterizer::Flush() {
    DrainDrawPipe();
    const u64 current_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return current_tick;
}

void Rasterizer::Finish() {
    DrainDrawPipe();
    scheduler.Finish();
}

void Rasterizer::OnSubmit() {
    DrainDrawPipe();
    if (fault_process_pending) {
        fault_process_pending = false;
        buffer_cache.ProcessFaultBuffer();
    }
    texture_cache.ProcessDownloadImages();
    texture_cache.RunGarbageCollector();
    runtime.TickFrame();
}

const PreparedStage* Rasterizer::FindPreparedStage(const Shader::Info& stage) const {
    // Sharps a draw-preparation worker read from the same flattened user data.
    if (!bind_prepared || SpartanToggle::Disabled(SpartanToggle::PreparedResources)) {
        return nullptr;
    }
    for (u32 i = 0; i < bind_prepared->num_stages; ++i) {
        const auto& candidate = bind_prepared->stages[i];
        if (&candidate.program->info == &stage &&
            candidate.num_images == stage.images.size() &&
            candidate.num_samplers == stage.samplers.size() &&
            candidate.num_buffers == stage.buffers.size()) {
            return &candidate;
        }
    }
    return nullptr;
}

bool Rasterizer::BindHelperWanted() {
    // A spinning helper pays off only with cores to spare (the recording thread spins too).
    const char* env = std::getenv("SPARTAN_TEXTURE_HELPER");
    if (env && env[0]) {
        return env[0] == '1';
    }
    // Measured neutral on 16 threads (docs/parallel_gpu.md): opt-in.
    return false;
}

bool Rasterizer::HelperEligible(const Pipeline* pipeline) const {
    if (pipeline->IsCompute() || !bind_helper.Available() || FrameCapture::Active() ||
        SpartanToggle::Disabled(SpartanToggle::TextureBindHelper) ||
        SpartanToggle::Disabled(SpartanToggle::TextureBindingMemo) ||
        SpartanToggle::Disabled(SpartanToggle::UpdateImageFastPath)) {
        return false;
    }
    for (const auto* stage : pipeline->GetStages()) {
        if (!stage) {
            continue;
        }
        // Mip arrays make the descriptor layout depend on the T#s.
        for (const auto& image : stage->images) {
            if (image.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
                return false;
            }
        }
        // Storage writes invalidate cached images from the buffer side.
        for (const auto& buffer : stage->buffers) {
            if (!buffer.IsSpecial() && buffer.is_written) {
                return false;
            }
        }
    }
    return true;
}

bool Rasterizer::TexturesBindableOnHelper(const Shader::Info& stage,
                                          const PreparedStage* prepared) {
    const u64 generation = texture_cache.RegistryGeneration();
    for (u32 image_index = 0; image_index < stage.images.size(); ++image_index) {
        const auto& image_desc = stage.images[image_index];
        if (image_desc.is_written) {
            return false;
        }
        const auto tsharp =
            prepared ? prepared->image_sharps[image_index] : image_desc.GetSharp(stage);
        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid ||
            !memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !IsKnownFormat(data_fmt, num_fmt)) {
            continue; // null descriptor
        }
        const auto& entry =
            prepared ? CachedImageDescEntry(tsharp, image_desc, prepared->image_hashes[image_index])
                     : CachedImageDescEntry(tsharp, image_desc);
        if (entry.found_generation != generation) {
            return false;
        }
        VideoCore::ImageId image_id = entry.found_id;
        auto* image = &texture_cache.GetImage(image_id);
        if (const auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
            image_id = depth_image_id;
            image = &texture_cache.GetImage(image_id);
        }
        if (image->binding.needs_rebind || !texture_cache.IsUpToDate(image_id) ||
            scene_targets->Tracks(image->image_uid) ||
            (upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
            return false;
        }
    }
    return true;
}

void Rasterizer::RunTextureTask(void* context) {
    auto& self = *static_cast<Rasterizer*>(context);
    auto& task = self.texture_task;
    for (u32 i = 0; i < task.count; ++i) {
        auto& stage = task.stages[i];
        if (!self.TexturesBindableOnHelper(*stage.info, stage.prepared)) {
            return;
        }
        auto binding = stage.binding;
        u32 write_index = stage.write_index;
        self.BindTextures(*stage.info, stage.prepared, binding, write_index, task.barrier, true);
        task.completed = i + 1;
    }
}

void Rasterizer::JoinBindHelper(void* context) {
    if (!BindHelper::OnHelper()) {
        static_cast<Rasterizer*>(context)->bind_helper.Join();
    }
}

bool Rasterizer::BindResources(const Pipeline* pipeline) {
    if (IsComputeImageCopy(pipeline) || IsComputeMetaClear(pipeline) ||
        IsComputeImageClear(pipeline)) {
        return false;
    }

    set_write_index = 0;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    // spartanport: native-HDR float scene targets: the image this draw renders into through its float
    // proxy, for a texture of the same image (BindTextures); the shader, for the one-time logs.
    hdr_draw_target = {};
    SpartanHdr::SetCurrentShader(
        pipeline->IsCompute() ? pipeline->GetStage(Shader::SwStage::Compute).pgm_hash
        : static_cast<const GraphicsPipeline*>(pipeline)->GetGraphicsKey().mrt_mask
            ? pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash
            : 0);
    if (!pipeline->IsCompute() &&
        (static_cast<const GraphicsPipeline*>(pipeline)->GetGraphicsKey().hdr_targets & 1u)) {
        hdr_draw_target = cb_descs[0].first;
        // The native-HDR menu's values for the scene passes around the colour grade and the frame copy
        // (hdr_scene.comp), read on this thread before those draws.
        const auto* ps_pass = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        const u64 ps_hash = ps_pass ? ps_pass->pgm_hash : 0;
        if (ps_hash == SpartanHdr::GradeLutProgram || ps_hash == SpartanHdr::FrameCopyProgram) {
            const auto& s = SpartanSettings::Get();
            const auto& hs = s.hdr_values;
            namespace H = SpartanHdrSettings;
            SceneTargets::HdrPassSettings pass{};
            pass.strength = hs.Parsed(H::SceneGradeStrength);
            pass.exposure = hs.Parsed(H::ColorGradeExposure);
            pass.highlights = hs.Parsed(H::ColorGradeHighlights);
            pass.shadows = hs.Parsed(H::ColorGradeShadows);
            pass.contrast = hs.Parsed(H::ColorGradeContrast);
            pass.saturation = hs.Parsed(H::ColorGradeSaturation);
            pass.scaling = float(s.hdr_paper_white.load()) / SpartanSettings::HdrUiNits(s);
            pass.gamma_correction = hs.Parsed(H::ToneMapGammaCorrection);
            scene_targets->SetHdrPassSettings(pass);
        }
    }
    // spartanport: the prerendered videos (docs/HDR.md): the YUV conversion's target is the video frame;
    // a draw that samples it shows the video, at the size of the image it draws into.
    video_target_size = vk::Extent2D{};
    if (!pipeline->IsCompute() && cb_descs[0].first) {
        const auto& target = texture_cache.GetImage(cb_descs[0].first);
        // A depth-only pipeline has no fragment stage (null).
        const auto* ps_video = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        if (ps_video && ps_video->pgm_hash == SpartanHdr::VideoConvertProgram) {
            SpartanHdr::TagVideoFrame(target.info.guest_address);
        }
        video_target_size = vk::Extent2D{target.info.size.width, target.info.size.height};
    }
    // spartanport: G-buffer passes sample material textures for a scene rendered below the output
    // size; the temporal upscaler restores the detail of the output's mip level (FSR guide:
    // log2(render / output)). Shadows, post-processing and UI keep the guest's bias.
    sampler_lod_bias = 0.0f;
    if (!pipeline->IsCompute() && !SpartanToggle::Disabled(SpartanToggle::SceneMipBias) &&
        std::popcount(static_cast<const GraphicsPipeline*>(pipeline)->GetGraphicsKey().mrt_mask &
                      0xff) >= 5) {
        sampler_lod_bias = upscaler->SceneMipBias();
        static float reported = 0.0f;
        if (sampler_lod_bias != reported) {
            reported = sampler_lod_bias;
            std::printf("Upscaler: scene texture LOD bias %.2f\n", sampler_lod_bias);
        }
    }

    // spartanport: God of War III materials (the pass drawing with the scene depth, no depth write):
    // a negative mip bias for the accumulating TAA/FSR, as temporal upscalers recommend.
    // FSR 3.1 with native HUD and text takes the same draws with its own texture detail (fsr_lod).
    const bool fsr_textures = upscaler->FsrSceneTextures();
    const int texture_lod = fsr_textures ? SpartanSettings::Get().fsr_lod.load()
                                         : SpartanSettings::Get().taa_lod.load();
    if (!pipeline->IsCompute() && sampler_lod_bias == 0.0f && upscaler->Enabled() &&
        ((camera_motion->ViewProjectionCamera() && camera_motion->SceneOpen()) || fsr_textures) &&
        scene_depth_address != 0) {
        const auto& r = Regs();
        static u32 same_depth = 0, writes = 0, small = 0, no_color = 0, applied = 0, calls = 0;
        static bool bias_reported = false;
        if (r.depth_buffer.DepthAddress() == scene_depth_address) {
            ++same_depth;
            if (r.depth_control.depth_write_enable) {
                ++writes;
            } else if (r.num_indices <= 4) {
                ++small;
            } else if (!r.color_buffers[0]) {
                ++no_color;
            } else {
                ++applied;
                sampler_lod_bias = -float(texture_lod) / 100.0f;
            }
        }
        // once after a few frames (last_run.log), then rarely
        if (++calls >= (bias_reported ? 4000000u : 20000u)) {
            bias_reported = true;
            std::printf("%s texture bias %.2f: %u of %u scene-depth draws (skipped: %u write, %u small, "
                        "%u no colour; %u other draws)\n",
                        fsr_textures ? "FSR" : "TAA", -float(texture_lod) / 100.0f, applied, same_depth, writes,
                        small, no_color, calls - same_depth);
            same_depth = writes = small = no_color = applied = calls = 0;
        }
    }

    bool uses_dma = false;

    static const bool stats = std::getenv("SPARTAN_FRAME_STATS") != nullptr;
    if (stats && ((helper_full + helper_partial + helper_serial) & 1023) == 0) {
        static auto window = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(5)) {
            window = now;
            const double forks = std::max<double>(1, helper_full + helper_partial);
            std::printf("Texture helper: %llu binds in parallel, %llu partly, %llu serial; "
                        "per fork %.0f cycles helper task, %.0f cycles GPU thread wait\n",
                        static_cast<unsigned long long>(helper_full),
                        static_cast<unsigned long long>(helper_partial),
                        static_cast<unsigned long long>(helper_serial),
                        bind_helper.task_cycles.exchange(0) / forks,
                        bind_helper.wait_cycles / forks);
            bind_helper.wait_cycles = 0;
            helper_full = helper_partial = helper_serial = 0;
        }
    }

    // Bind resource buffers and textures.
    Shader::Backend::Bindings binding{};
    push_data = MakeUserData(Regs());
    if (!HelperEligible(pipeline)) {
        ++helper_serial;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            set_writes.resize(set_writes.size() + stage->buffers.size() + stage->images.size() +
                              stage->samplers.size());
            stage->PushUd(binding, push_data);
            const PreparedStage* prepared = FindPreparedStage(*stage);
            // Buffers and memoized texture sets take the resolve lock only where they reach
            // shared state (DrawRecord calls this without it).
            BindBuffers(*stage, prepared, binding, push_data, set_write_index);
            BindTextures(*stage, prepared, binding, set_write_index, needs_barrier);
            uses_dma |= stage->uses_dma;
        }
    } else {
        // spartanport: textures on the helper, buffers here. Without mip arrays every stage's
        // descriptors are [buffers][images][samplers], one each, so both sides know their
        // binding numbers and descriptor write slots up front.
        struct BufferStage {
            const Shader::Info* info;
            const PreparedStage* prepared;
            Shader::Backend::Bindings binding;
            u32 write_index;
        };
        std::array<BufferStage, Shader::MaxStageTypes> buffer_stages;
        auto& task = texture_task;
        task.count = 0;
        task.completed = 0;
        task.barrier = false;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            const u32 num_buffers = static_cast<u32>(stage->buffers.size());
            const u32 num_descriptors =
                num_buffers + static_cast<u32>(stage->images.size() + stage->samplers.size());
            set_writes.resize(set_writes.size() + num_descriptors);
            stage->PushUd(binding, push_data);
            const PreparedStage* prepared = FindPreparedStage(*stage);
            buffer_stages[task.count] = {stage, prepared, binding, set_write_index};
            auto texture_binding = binding;
            texture_binding.buffer += num_buffers;
            texture_binding.unified += num_buffers;
            task.stages[task.count] = {stage, prepared, texture_binding,
                                       set_write_index + num_buffers};
            ++task.count;
            binding.buffer += num_buffers;
            binding.unified += num_descriptors;
            set_write_index += num_descriptors;
            uses_dma |= stage->uses_dma;
        }
        bind_helper.Fork(&RunTextureTask, this);
        for (u32 i = 0; i < task.count; ++i) {
            auto& stage = buffer_stages[i];
            BindBuffers(*stage.info, stage.prepared, stage.binding, push_data, stage.write_index);
        }
        if (draw_inputs.pending && !SpartanToggle::Disabled(SpartanToggle::EarlyDrawInputs)) {
            ResolveVertexBuffers(draw_inputs.pipeline, draw_inputs.prepared);
            if (draw_inputs.is_indexed) {
                ResolveIndexBuffer(draw_inputs.index_offset);
            }
            draw_inputs.resolved = true;
        }
        bind_helper.Join();
        needs_barrier |= task.barrier;
        ++(task.completed == task.count ? helper_full
                                        : task.completed ? helper_partial : helper_serial);
        // Stages the helper left (an image needing work that records commands).
        for (u32 i = task.completed; i < task.count; ++i) {
            auto& stage = task.stages[i];
            u32 write_index = stage.write_index;
            BindTextures(*stage.info, stage.prepared, stage.binding, write_index, needs_barrier);
        }
    }

    if (uses_dma) {
        auto shared = SharedScope();
        buffer_cache.SynchronizeDmaBuffers();
        fault_process_pending = true;
    }

    return true;
}

void Rasterizer::BindVertexBuffers(const GraphicsPipeline* pipeline, const PreparedDraw* prepared) {
    ResolveVertexBuffers(pipeline, prepared);
    EmitVertexBuffers();
}

void Rasterizer::EmitVertexBuffers() {
    // spartanport: only the used entries go into the recording chunk (the static vectors hold 32 of
    // each: ~3 KiB copied per draw).
    auto& v = vertex_binds;
    const bool dynamic_input = instance.IsVertexInputDynamicState();
    const u32 num_buffers = v.num_buffers;
    scheduler.ReserveRecordData(
        v.bindings.size() * sizeof(v.bindings[0]) + v.attributes.size() * sizeof(v.attributes[0]) +
        num_buffers * (sizeof(vk::Buffer) + 3 * sizeof(vk::DeviceSize)) + 128);
    if (dynamic_input) {
        scheduler.Record([bindings = scheduler.RecordData(std::span<const vk::VertexInputBindingDescription2EXT>{v.bindings.data(), v.bindings.size()}),
                          attributes = scheduler.RecordData(std::span<const vk::VertexInputAttributeDescription2EXT>{
                              v.attributes.data(), v.attributes.size()})](
                             vk::CommandBuffer cmdbuf) {
            cmdbuf.setVertexInputEXT(bindings, attributes);
        });
    }
    if (num_buffers == 0) {
        return;
    }
    const auto buffers = scheduler.RecordData(std::span<const vk::Buffer>{v.host_buffers.data(), num_buffers});
    const auto offsets = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_offsets.data(), num_buffers});
    if (dynamic_input) {
        scheduler.Record([num_buffers, buffers, offsets](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindVertexBuffers(0, num_buffers, buffers.data(), offsets.data());
        });
        return;
    }
    const auto sizes = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_sizes.data(), num_buffers});
    const auto strides = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_strides.data(), num_buffers});
    scheduler.Record([num_buffers, buffers, offsets, sizes, strides](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindVertexBuffers2(0, num_buffers, buffers.data(), offsets.data(), sizes.data(),
                                  strides.data());
    });
}

void Rasterizer::ResolveVertexBuffers(const GraphicsPipeline* pipeline,
                                      const PreparedDraw* prepared) {
    const auto& regs = Regs();
    auto& v = vertex_binds;
    v.num_buffers = 0;
    v.host_buffers.clear();
    v.host_offsets.clear();
    v.host_sizes.clear();
    v.host_strides.clear();
    auto& attributes = v.attributes;
    auto& bindings = v.bindings;
    attributes.clear();
    bindings.clear();
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT> divisors;
    VertexInputs<AmdGpu::Buffer> guest_buffers;
    // Inputs a draw-preparation worker read from the same registers and (verified) user data.
    const auto& fetch = pipeline->GetFetchShader();
    const PreparedVertexInputs* ready =
        prepared && prepared->vertex.valid && instance.IsVertexInputDynamicState() && fetch &&
                fetch->attributes.size() == prepared->vertex.count && !FrameCapture::Active() &&
                !SpartanToggle::Disabled(SpartanToggle::PreparedResources)
            ? &prepared->vertex
            : nullptr;
    // spartanport: TryPreparedPipeline compared the V#s when the pipeline was chosen, but a
    // write queued before this draw (WriteData, DMA) can change the table after that. Stale
    // addresses or strides stretch polygons across the screen: the V#s are read again then,
    // unless stage A found no such write over the table (sharps_final). SPARTAN_PIPE_VERIFY
    // checks those too and reports any that changed all the same.
    if (ready && (!sharps_final || VerifyInterval()) &&
        !fetch->SharpsUnchanged(pipeline->GetStage(Shader::SwStage::Vertex), ready->buffers)) {
        if (sharps_final) {
            static u64 missed = 0;
            std::printf("Draw pipe verify: V#s changed after stage A found them settled (%llu)\n",
                        static_cast<unsigned long long>(++missed));
        }
        NoteStaleVertexInputs();
        ready = nullptr;
    }
    if (ready) {
        attributes.assign(ready->attributes, ready->attributes + ready->count);
        bindings.assign(ready->bindings, ready->bindings + ready->count);
        guest_buffers.assign(ready->buffers, ready->buffers + ready->count);
    } else {
        pipeline->GetVertexInputs(attributes, bindings, divisors, guest_buffers,
                                  regs.vgt_instance_step_rate_0, regs.vgt_instance_step_rate_1);
    }

    if (bindings.empty()) {
        // If there are no bindings, there is nothing further to do.
        return;
    }
    if (motion_draw && !guest_buffers.empty()) {
        // Include every stream: identical position buffers can be paired with different
        // skinning/instance data. Index topology and base offsets are matched separately.
        motion_geometry = ready ? ready->buffers_hash
                                : XXH3_64bits(guest_buffers.data(),
                                              guest_buffers.size() * sizeof(AmdGpu::Buffer));
    }
    // Object motion research: vertex streams of G-buffer draws.
    if (FrameCapture::Active() && gbuffer_draw) {
        for (const auto& vb : guest_buffers) {
            char note[128];
            std::snprintf(note, sizeof(note), "\n  gb vb at %#llx size %u stride %u",
                          (unsigned long long)vb.base_address, u32(vb.GetSize()),
                          u32(vb.GetStride()));
            FrameCapture::Note(note);
        }
    }

    struct BufferRange {
        VAddr base_address;
        VAddr end_address;
        const VideoCore::Buffer* buffer;
        u64 offset;

        [[nodiscard]] size_t GetSize() const {
            return end_address - base_address;
        }
    };

    // Build list of ranges covering the requested buffers
    VertexInputs<BufferRange> ranges{};
    VertexInputs<BufferRange> ranges_merged{};
    if (ready) {
        for (u32 i = 0; i < ready->num_ranges; ++i) {
            ranges_merged.emplace_back(ready->ranges[i].base, ready->ranges[i].end);
        }
    } else {
        for (const auto& buffer : guest_buffers) {
            if (buffer.base_address != 0 && buffer.GetSize() > 0) {
                ranges.emplace_back(buffer.base_address, buffer.base_address + buffer.GetSize());
            }
        }
    }

    // Merge connecting ranges together
    if (!ranges.empty()) {
        std::ranges::sort(ranges, [](const BufferRange& lhv, const BufferRange& rhv) {
            return lhv.base_address < rhv.base_address;
        });
        ranges_merged.emplace_back(ranges[0]);
        for (auto range : ranges) {
            auto& prev_range = ranges_merged.back();
            if (prev_range.end_address < range.base_address) {
                ranges_merged.emplace_back(range);
            } else {
                prev_range.end_address = std::max(prev_range.end_address, range.end_address);
            }
        }
    }

    // Map buffers for merged ranges
    for (auto& range : ranges_merged) {
        const u64 size = memory->ClampRangeSize(range.base_address, range.GetSize());
        std::tie(range.buffer, range.offset) =
            buffer_cache.ObtainBuffer(range.base_address, size, false);
        needs_barrier |= runtime.IsBufferAccessed(range.buffer, range.offset, size);
    }

    // Bind vertex buffers
    auto& host_buffers = v.host_buffers;
    auto& host_offsets = v.host_offsets;
    auto& host_sizes = v.host_sizes;
    auto& host_strides = v.host_strides;
    u32 stream_with_memory = 0;
    for (const auto& buffer : guest_buffers) {
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            const auto host_buffer_info =
                ready ? ranges_merged.begin() + ready->range_index[stream_with_memory++]
                      : std::ranges::find_if(ranges_merged, [&](const BufferRange& range) {
                            return buffer.base_address >= range.base_address &&
                                   buffer.base_address < range.end_address;
                        });
            ASSERT(host_buffer_info != ranges_merged.cend());
            host_buffers.emplace_back(host_buffer_info->buffer->Handle());
            host_offsets.push_back(host_buffer_info->offset + buffer.base_address -
                                   host_buffer_info->base_address);
        } else {
            host_buffers.emplace_back(VK_NULL_HANDLE);
            host_offsets.push_back(0);
        }
        host_sizes.push_back(buffer.GetSize());
        host_strides.push_back(buffer.GetStride());
    }

    v.num_buffers = static_cast<u32>(guest_buffers.size());
}

void Rasterizer::BindIndexBuffer(u32 index_offset) {
    ResolveIndexBuffer(index_offset);
    EmitIndexBuffer();
}

void Rasterizer::EmitIndexBuffer() {
    scheduler.Record([handle = index_bind.handle, offset = index_bind.offset,
                      type = index_bind.type](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindIndexBuffer(handle, offset, type);
    });
}

void Rasterizer::ResolveIndexBuffer(u32 index_offset, bool resident) {
    const auto& regs = Regs();

    // Figure out index type and size.
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const vk::IndexType index_type = is_index16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    const VAddr index_address =
        regs.index_base_address.Address<VAddr>() + index_offset * index_size;

    // Bind index buffer.
    const u32 index_buffer_size = regs.num_indices * index_size;
    const auto [buffer, offset] = resident ? ObtainMeshRange(index_address, index_buffer_size)
                                           : buffer_cache.ObtainBuffer(index_address, index_buffer_size, false,
                                                                       false, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, offset, index_buffer_size);
    index_bind = {buffer->Handle(), offset, index_type};
}

VideoCore::ImageId Rasterizer::BindImage(VideoCore::ImageId image_id) {
    bound_images.emplace_back(image_id);
    ++texture_cache.GetImage(image_id).binding_users;
    return image_id;
}

void Rasterizer::ResetBindings(bool is_compute) {
    {
        auto shared = SharedScope();
        for (auto& image_id : bound_images) {
            auto& image = texture_cache.GetImage(image_id);
            if (image.binding_users == 0 || --image.binding_users == 0) {
                image.binding = {};
            }
        }
    }
    for (const auto [buffer, offset, size, is_written] : bound_buffers) {
        const auto dst_stage = is_compute ? vk::PipelineStageFlagBits2::eComputeShader
                                          : vk::PipelineStageFlagBits2::eAllGraphics;
        const auto write_flag =
            is_written ? vk::AccessFlagBits2::eShaderWrite : vk::AccessFlagBits2::eNone;
        runtime.AccessBuffer(buffer, offset, size, dst_stage,
                             vk::AccessFlagBits2::eShaderRead | write_flag);
    }
    bound_images.clear();
    bound_buffers.clear();
    needs_barrier = false;
}

bool Rasterizer::IsComputeMetaClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Most of the time when a metadata is updated with a shader it gets cleared. It means
    // we can skip the whole dispatch and update the tracked state instead. Also, it is not
    // intended to be consumed and in such rare cases (e.g. HTile introspection, CRAA) we
    // will need its full emulation anyways.
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);

    // Assume if a shader reads metadata, it is a copy shader.
    for (const auto& desc : info.buffers) {
        const VAddr address = desc.GetSharp(info).base_address;
        if (!desc.IsSpecial() && !desc.is_written && texture_cache.IsMeta(address)) {
            return false;
        }
    }

    // Metadata surfaces are tiled and thus need address calculation to be written properly.
    // If a shader wants to encode HTILE, for example, from a depth image it will have to compute
    // proper tile address from dispatch invocation id. This address calculation contains an xor
    // operation so use it as a heuristic for metadata writes that are probably not clears.
    if (!info.has_bitwise_xor) {
        // Assume if a shader writes metadata without address calculation, it is a clear shader.
        for (const auto& desc : info.buffers) {
            const VAddr address = desc.GetSharp(info).base_address;
            if (!desc.IsSpecial() && desc.is_written && texture_cache.ClearMeta(address)) {
                // Assume all slices were updates
                LOG_TRACE(Render_Vulkan, "Metadata update skipped");
                return true;
            }
        }
    }
    return false;
}

bool Rasterizer::IsComputeImageCopy(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffers.size() != 2 || !info.images.empty()) {
        return false;
    }

    // Those 2 buffers must both be formatted. One must be source and another destination.
    const auto& desc0 = info.buffers[0];
    const auto& desc1 = info.buffers[1];
    if (!desc0.is_formatted || !desc1.is_formatted || desc0.is_written == desc1.is_written) {
        return false;
    }

    // Buffers must have the same size and each thread of the dispatch must copy 1 dword of data
    const AmdGpu::Buffer buf0 = desc0.GetSharp(info);
    const AmdGpu::Buffer buf1 = desc1.GetSharp(info);
    if (buf0.GetSize() != buf1.GetSize() || cs_pgm.dim_x != (buf0.GetSize() / 256)) {
        return false;
    }

    // Find images the buffer alias
    const auto image0_id = texture_cache.FindImageFromRange(buf0.base_address, buf0.GetSize());
    if (!image0_id) {
        return false;
    }
    const auto image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image copy must be valid
    VideoCore::Image& image0 = texture_cache.GetImage(image0_id);
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image0.info.guest_size != image1.info.guest_size ||
        image0.info.pitch != image1.info.pitch || image0.info.guest_size != buf0.GetSize() ||
        image0.info.num_bits != image1.info.num_bits) {
        return false;
    }

    // Perform image copy
    VideoCore::Image& src_image = desc0.is_written ? image1 : image0;
    VideoCore::Image& dst_image = desc0.is_written ? image0 : image1;
    SpartanStats::copy_origin = "guest compute copy (a dispatch recognized as one)";
    runtime.CopyColorAndDepth(&src_image, &dst_image);
    return true;
}

bool Rasterizer::IsComputeImageClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffers.size() != 2 || !info.images.empty()) {
        return false;
    }

    // From those 2 buffers, first must hold the clear vector and second the image being cleared
    const auto& desc0 = info.buffers[0];
    const auto& desc1 = info.buffers[1];
    if (desc0.is_formatted || !desc1.is_formatted || desc0.is_written || !desc1.is_written) {
        return false;
    }

    // First buffer must have size of vec4 and second the size of a single layer
    const AmdGpu::Buffer buf0 = desc0.GetSharp(info);
    const AmdGpu::Buffer buf1 = desc1.GetSharp(info);
    const u32 buf1_bpp = AmdGpu::NumBitsPerBlock(buf1.GetDataFmt());
    if (buf0.GetSize() != 16 || (cs_pgm.dim_x * 128ULL * (buf1_bpp / 8)) != buf1.GetSize()) {
        return false;
    }

    // Find image the buffer alias
    const auto image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image clear must be valid and number of component must match
    // spartanport: a cached image of another format with the same size (R32 where the game now
    // writes RGBA8) must not take a clear made for the buffer's format.
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image1.info.guest_size != buf1.GetSize() || image1.info.num_bits != buf1_bpp ||
        image1.info.props.is_depth ||
        AmdGpu::NumComponents(buf1.GetDataFmt()) != vk::componentCount(image1.info.pixel_format)) {
        return false;
    }
    // spartanport: the component count alone lets RGBA8 over RGB10A2, or UNORM over sRGB, through.
    // Take the shortcut only when the buffer's format is exactly the image's format (godlyfast).
    const vk::Format buffer_format =
        LiverpoolToVK::TrySurfaceFormat(buf1.GetDataFmt(), buf1.GetNumberFmt());
    if (buffer_format == vk::Format::eUndefined || buffer_format != image1.info.pixel_format) {
        return false;
    }

    // Perform image clear
    const float* values = reinterpret_cast<float*>(buf0.base_address);
    const vk::ClearValue clear = {
        .color = {.float32 = std::array<float, 4>{values[0], values[1], values[2], values[3]}},
    };
    const VideoCore::SubresourceRange range = {
        .base =
            {
                .level = 0,
                .layer = 0,
            },
        .extent = image1.info.resources,
    };
    runtime.ClearImage(&image1, range, clear);
    return true;
}

void Rasterizer::BindBuffers(const Shader::Info& stage, const PreparedStage* prepared,
                             Shader::Backend::Bindings& binding,
                             Shader::PushData& push_data, u32& write_index) {
    const u64 alignment = instance.StorageMinAlignment();
    for (u32 buffer_index = 0; buffer_index < stage.buffers.size(); ++buffer_index) {
        const auto& desc = stage.buffers[buffer_index];
        const RingBinding* ring = num_ring_stages ? FindRingBinding(stage, buffer_index) : nullptr;
        if (ring) {
            // Copied by the GPU command thread into the constant ring (read-only).
            // spartanport: dump the ring's own copy, not the guest address. A binding whose bytes came
            // from the host keeps `address` as a label only, and it can be zero; IsValidGpuMapping
            // merely range checks against the 40 bit GPU limit, so zero passed through and the
            // dump read address zero (crash on the frame capture key).
            if (FrameCapture::Active()) {
                FrameCapture::Buffer(stage.pgm_hash, buffer_index, ring->address,
                                     constant_ring->Data(ring->offset), ring->size);
            }
            if (!desc.IsSpecial()) {
                auto shared = (gbuffer_draw || scan_camera || prepass_depth) ? SharedScope()
                                                                              : NoScope();
                if (ring->size == 864 && gbuffer_draw &&
                    memory->IsValidGpuMapping(ring->address, 0)) {
                    camera_motion->OnConstants(reinterpret_cast<const float*>(ring->address));
                }
                if (scan_camera && stage.sw_stage == Shader::SwStage::Vertex && ring->size >= 64) {
                    camera_motion->OnCameraCandidate(
                        reinterpret_cast<const float*>(constant_ring->Data(ring->offset)),
                        u32(ring->size), scan_size[0], scan_size[1], 0);
                }
                if (prepass_depth && buffer_index == 1 && ring->size >= 64 &&
                    stage.sw_stage == Shader::SwStage::Vertex) {
                    camera_motion->OnViewProjection(
                        reinterpret_cast<const float*>(constant_ring->Data(ring->offset)), prepass_depth);
                }
                push_data.AddOffset(binding.buffer, 0);
            }
            buffer_infos.emplace_back(constant_ring->Handle(), ring->offset, ring->size);
        } else if (desc.IsSpecial()) {
            auto shared = SharedScope(); // the stream buffer and the camera scan
            if (desc.buffer_type == Shader::BufferType::GdsBuffer) {
                const auto* gds_buf = buffer_cache.GetGdsBuffer();
                buffer_infos.emplace_back(gds_buf->Handle(), 0, gds_buf->SizeBytes());
                needs_barrier |= runtime.IsBufferAccessed(gds_buf, 0, gds_buf->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::Flatbuf) {
                auto& vk_buffer = buffer_cache.GetStreamBuffer();
                const u32 ubo_size = stage.FlatUserData().size() * sizeof(u32);
                if (FrameCapture::Active()) {
                    FrameCapture::Buffer(stage.pgm_hash, binding.buffer, 0,
                                         stage.FlatUserData().data(), ubo_size);
                }
                // The camera may also arrive as user data registers (a vertex shader variant).
                if (scan_camera && stage.sw_stage == Shader::SwStage::Vertex && ubo_size >= 64) {
                    camera_motion->OnCameraCandidate(
                        reinterpret_cast<const float*>(stage.FlatUserData().data()), ubo_size,
                        scan_size[0], scan_size[1], 2);
                }
                const u64 offset =
                    vk_buffer.Copy(stage.FlatUserData().data(), ubo_size, alignment);
                buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
            } else if (desc.buffer_type == Shader::BufferType::ClipPlanes) {
                // Permutations compiled without enabled planes never read the buffer, so the
                // declared binding is satisfied with a null descriptor instead of a copy.
                if (Regs().clipper_control.user_clip_plane_enable == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else {
                    auto& vk_buffer = buffer_cache.GetStreamBuffer();
                    std::array<float, AmdGpu::NUM_CLIP_PLANES * 4> planes{};
                    for (u32 i = 0; i < AmdGpu::NUM_CLIP_PLANES; ++i) {
                        const auto& plane = Regs().clip_user_data[i];
                        planes[i * 4 + 0] = std::bit_cast<float>(plane.data_x);
                        planes[i * 4 + 1] = std::bit_cast<float>(plane.data_y);
                        planes[i * 4 + 2] = std::bit_cast<float>(plane.data_z);
                        planes[i * 4 + 3] = std::bit_cast<float>(plane.data_w);
                    }
                    const u32 ubo_size = static_cast<u32>(sizeof(planes));
                    const u64 offset = vk_buffer.Copy(planes.data(), ubo_size, alignment);
                    buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
                }
            } else if (desc.buffer_type == Shader::BufferType::BdaPagetable) {
                const auto* bda_buffer = buffer_cache.GetBdaPageTableBuffer();
                buffer_infos.emplace_back(bda_buffer->Handle(), 0, bda_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::FaultBuffer) {
                const auto* fault_buffer = buffer_cache.GetFaultBuffer();
                buffer_infos.emplace_back(fault_buffer->Handle(), 0, fault_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::SharedMemory) {
                auto& lds_buffer = buffer_cache.GetStreamBuffer();
                const auto& cs_program = CsRegs();
                const auto lds_size = cs_program.SharedMemSize() * cs_program.NumWorkgroups();
                const auto [data, offset] = lds_buffer.Map(lds_size, alignment);
                std::memset(data, 0, lds_size);
                lds_buffer.Commit();
                buffer_infos.emplace_back(lds_buffer.Handle(), offset, lds_size);
            } else {
                UNREACHABLE_MSG("Unexpected buffer type {}", u32(desc.buffer_type));
            }
        } else {
            const auto vsharp =
                prepared ? prepared->buffer_sharps[buffer_index] : desc.GetSharp(stage);
            auto shared = (gbuffer_draw || scan_camera || prepass_depth) ? SharedScope() : NoScope();
            if (vsharp.GetSize() == 864 && gbuffer_draw &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                camera_motion->OnConstants(reinterpret_cast<const float*>(vsharp.base_address));
            }
            if (scan_camera && stage.sw_stage == Shader::SwStage::Vertex &&
                vsharp.GetSize() >= 64 && vsharp.base_address != 0 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                // The scan reads up to 1072 bytes: only as many as are mapped.
                const u64 mapped = memory->ClampRangeSize(
                    vsharp.base_address, std::min<u64>(vsharp.GetSize(), 1072));
                if (mapped >= 64) {
                    camera_motion->OnCameraCandidate(
                        reinterpret_cast<const float*>(vsharp.base_address), u32(mapped),
                        scan_size[0], scan_size[1], 1);
                }
            }
            if (prepass_depth && buffer_index == 1 && vsharp.GetSize() >= 64 &&
                stage.sw_stage == Shader::SwStage::Vertex &&
                memory->IsValidGpuMapping(vsharp.base_address, 0) &&
                memory->ClampRangeSize(vsharp.base_address, 64) >= 64) {
                camera_motion->OnViewProjection(reinterpret_cast<const float*>(vsharp.base_address),
                                                prepass_depth);
            }
            // Object motion research: the vertex shader buffers of G-buffer draws.
            if (FrameCapture::Active() && gbuffer_draw && stage.sw_stage == Shader::SwStage::Vertex &&
                vsharp.base_address != 0 && memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                const auto* f = reinterpret_cast<const float*>(vsharp.base_address);
                char note[192];
                std::snprintf(note, sizeof(note),
                              "\n  gb vs %08x slot %u at %#llx size %u stride %u: %g %g %g %g",
                              u32(stage.pgm_hash), binding.buffer,
                              (unsigned long long)vsharp.base_address, u32(vsharp.GetSize()),
                              u32(vsharp.GetStride()), f[0], f[1], f[2], f[3]);
                FrameCapture::Note(note);
            }
            if (FrameCapture::Active() && vsharp.base_address != 0 && vsharp.GetSize() != 0 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                FrameCapture::Buffer(stage.pgm_hash, binding.buffer, vsharp.base_address,
                                     reinterpret_cast<const void*>(vsharp.base_address),
                                     memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()));
            }
            // spartanport: the game's depth of field is off: the composite reads a changed copy of
            // its constants from the stream buffer (the draw pipeline does this in its ring copy).
            if (shared.owns_lock()) {
                shared.unlock();
            }
            alignas(16) std::array<float, SpartanDepthOfField::ConstantWords> dof_constants;
            bool dof_off = false;
            if (vsharp.base_address != 0 && !desc.is_written && !desc.is_formatted &&
                SpartanDepthOfField::IsComposite(stage.pgm_hash, buffer_index, vsharp.GetSize()) &&
                DepthOfFieldOff() && memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                std::memcpy(dof_constants.data(), reinterpret_cast<const void*>(vsharp.base_address),
                            sizeof(dof_constants));
                dof_off = DisableDepthOfField(dof_constants.data());
            }
            if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else if (dof_off) {
                auto stream = SharedScope();
                auto& vk_buffer = buffer_cache.GetStreamBuffer();
                const u64 offset = vk_buffer.Copy(dof_constants.data(), sizeof(dof_constants), alignment);
                push_data.AddOffset(binding.buffer, 0);
                buffer_infos.emplace_back(vk_buffer.Handle(), offset, sizeof(dof_constants));
            } else {
                const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
                if (size != vsharp.GetSize()) {
                    LOG_ERROR(Render, "Clamped size from {} to {} for stage {:#x}",
                              vsharp.GetSize(), size, stage.pgm_hash);
                }
                const auto [buffer, offset] = buffer_cache.ObtainBuffer(
                    vsharp.base_address, size, desc.is_written, desc.is_formatted);
                const u64 offset_aligned = Common::AlignDown(offset, alignment);
                const u64 adjust = offset - offset_aligned;
                if (adjust % 4 != 0) {
                    LOG_WARNING(Render_Vulkan, "Buffer binding in shader {:#x} isn't dword aligned",
                                stage.pgm_hash);
                }
                push_data.AddOffset(binding.buffer, adjust);
                buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
                bound_buffers.emplace_back(buffer, offset, size, desc.is_written);
                if (desc.is_written) {
                    // Raw storage-buffer writes can also make an aliased cached image stale.
                    auto invalidate = SharedScope();
                    texture_cache.InvalidateMemoryFromGPU(vsharp.base_address, size);
                }
                needs_barrier |= runtime.IsBufferAccessed(buffer, offset, size, desc.is_written);
            }
        }

        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eStorageBuffer;
        set_write.pBufferInfo = &buffer_infos.back();
        ++binding.buffer;
    }
}

Rasterizer::ImageDescCacheEntry& Rasterizer::CachedImageDescEntry(const AmdGpu::Image& sharp,
                                                                   const Shader::ImageResource& res,
                                                                   u64 hash) {
    std::array<u64, 4> key;
    std::memcpy(key.data(), &sharp, sizeof(key));
    // spartanport: needs_native too, since FindImage resolves partial height views only for it.
    const u32 flags = u32(res.is_written) | u32(res.is_depth) << 1 | u32(res.is_array) << 2 |
                      u32(res.needs_native) << 3;
    // Two-way set associative: a frame binds a few thousand distinct T#s.
    auto* set = &image_desc_cache[(hash % (image_desc_cache.size() / 2)) * 2];
    const auto matches = [&](const ImageDescCacheEntry& e) {
        return e.flags == flags && e.sharp == key;
    };
    const bool disabled = SpartanToggle::Disabled(SpartanToggle::ImageDescCache);
    ImageDescCacheEntry* slot = nullptr;
    if (!disabled && matches(set[0])) {
        slot = &set[0];
    } else if (!disabled && matches(set[1])) {
        slot = &set[1];
    } else {
        // Replace the least recently used way that no binding of this call points at.
        slot = set[0].last_use <= set[1].last_use ? &set[0] : &set[1];
        if (slot->pinned == bind_epoch) {
            slot = slot == &set[0] ? &set[1] : &set[0];
        }
        if (slot->pinned == bind_epoch) {
            slot = &image_desc_overflow.emplace_back();
        }
    }
    slot->last_use = ++desc_use_counter;
    auto& entry = *slot;
    if (entry.flags != flags || entry.sharp != key ||
        SpartanToggle::Disabled(SpartanToggle::ImageDescCache)) {
        entry.desc = VideoCore::TextureCache::ImageDesc{sharp, res};
        entry.sharp = key;
        entry.flags = flags;
        entry.found_generation = ~0ULL;
        entry.view_memo = {};
    }
    return entry;
}

void Rasterizer::BindTextures(const Shader::Info& stage, const PreparedStage* prepared,
                              Shader::Backend::Bindings& binding, u32& write_index,
                              bool& barrier, bool on_helper) {
    const u32 first_image_idx = image_infos.size();
    TextureSet* set_slot = nullptr;
    if (!on_helper && BindTexturesFromSet(stage, prepared, first_image_idx, barrier, set_slot)) {
        auto shared = SharedScope(); // the sampler cache
        // Descriptor writes: one per image (no mip arrays in a memoized set).
        for (u32 i = 0; i < stage.images.size(); ++i) {
            auto& set_write = set_writes[write_index++];
            set_write.dstSet = VK_NULL_HANDLE;
            set_write.dstBinding = binding.unified++;
            set_write.dstArrayElement = 0;
            set_write.descriptorCount = 1;
            set_write.descriptorType = vk::DescriptorType::eSampledImage;
            set_write.pImageInfo = &image_infos[first_image_idx + i];
        }
        BindSamplers(stage, prepared, binding, write_index);
        return;
    }
    // The rest finds and refreshes images and views in the shared texture cache.
    auto shared = SharedScope();
    image_bindings.clear();
    image_binding_entries.clear();
    image_desc_overflow.clear();
    image_desc_storage.clear();
    ++bind_epoch;
    // To emulate storing to explicit mip levels, build a descriptor array with each mip level.
    boost::container::small_vector<u32, 8> image_descriptor_array_sizes;
    // TextureSetMemo: what this call resolves, to remember when the set qualifies.
    std::array<TextureSetEntry, TextureSet::MaxImages> resolved{};
    bool set_ok = set_slot != nullptr;
    // spartanport: the generation the first binding resolved under. A later binding's FindImage
    // may (un)register images, which can change an earlier binding's answer; stamping the set
    // with the generation after that kept replaying the earlier answer (the found_id memo already
    // records only when the generation did not move).
    const u64 set_generation = texture_cache.RegistryGeneration();
    // SampleSceneProxies: bindings that may read a reduced scene proxy instead of the native
    // image (normalized sampling only; see Shader::ImageResource::needs_native).
    boost::container::small_vector<bool, 16> binding_proxy_ok;
    // spartanport: also the native-HDR float scene targets (same size as the image: integer loads are fine).
    const bool sample_proxies = !SpartanToggle::Disabled(SpartanToggle::SampleSceneProxies) &&
                                !on_helper && (scene_targets->Reduced() || scene_targets->HasHdr());

    for (u32 image_index = 0; image_index < stage.images.size(); ++image_index) {
        const auto& image_desc = stage.images[image_index];
        const auto tsharp =
            prepared ? prepared->image_sharps[image_index] : image_desc.GetSharp(stage);
        // spartanport: a hash lookup per texture per draw for a diagnostic only.
        static const bool warn_meta = std::getenv("SPARTAN_WARN_META_TEXTURE") != nullptr;
        if (warn_meta && texture_cache.IsMeta(tsharp.Address())) {
            LOG_WARNING(Render_Vulkan, "Unexpected metadata read by a shader (texture)");
        }

        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        const Shader::MipStorageFallbackMode mip_fallback_mode = image_desc.mip_fallback_mode;
        // Same as image_desc.NumBindings(stage), without fetching the T# again.
        const u32 num_bindings = mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex
                                     ? static_cast<u32>(tsharp.last_level - tsharp.base_level + 1)
                                     : 1u;
        // spartanport: a null binding keeps the shader's descriptor type (a default desc is
        // sampled, and a sampled write to a storage binding is invalid). A rejected T# with an
        // address fills every descriptor the pipeline reserves for it, one per mip with a dynamic
        // mip index: specialization counted them. A null address was skipped there, so it keeps
        // one descriptor, as before.
        const auto bind_null = [&](u32 count) {
            for (u32 i = 0; i < count; ++i) {
                auto& null_desc = image_desc_storage.emplace_back();
                null_desc.type = image_desc.is_written
                                     ? VideoCore::TextureCache::BindingType::Storage
                                     : VideoCore::TextureCache::BindingType::Texture;
                image_bindings.emplace_back(VideoCore::ImageId{}, &null_desc);
                image_binding_entries.push_back(nullptr);
                binding_proxy_ok.push_back(false);
            }
            image_descriptor_array_sizes.push_back(count);
        };
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid) {
            bind_null(1u);
            continue;
        }

        if (!memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !IsKnownFormat(data_fmt, num_fmt)) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid T# address={:#x}, pitch={}, width={}, "
                        "data_format={}, num_format={}",
                        tsharp.Address(), tsharp.pitch, tsharp.width, static_cast<u32>(data_fmt),
                        static_cast<u32>(num_fmt));
            bind_null(num_bindings);
            continue;
        }

        const bool proxy_candidate = sample_proxies && num_bindings == 1 &&
                                     (!image_desc.needs_native || !scene_targets->Reduced()) &&
                                     !image_desc.is_written &&
                                     mip_fallback_mode == Shader::MipStorageFallbackMode::None;

        auto& desc_entry =
            prepared ? CachedImageDescEntry(tsharp, image_desc, prepared->image_hashes[image_index])
                     : CachedImageDescEntry(tsharp, image_desc);
        // SPARTAN_SCENE_DEBUG: proxied scene targets this binding reads at the native size, and why.
        const auto debug_native = [&](const VideoCore::Image& image) {
            if (!scene_debug_frame || proxy_candidate || !image.scene_proxy) return;
            std::printf("Scene native read: %s %016llx %s %ux%u needs_native %d written %d "
                        "bindings %u mip_fallback %d\n",
                        stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                        (unsigned long long)stage.pgm_hash,
                        vk::to_string(image.info.pixel_format).c_str(), image.info.size.width,
                        image.info.size.height, int(image_desc.needs_native),
                        int(image_desc.is_written), num_bindings, int(mip_fallback_mode));
        };
        for (auto i = 0; i < num_bindings; i++) {
            // spartanport: a plain binding (no mip override) of the same T# resolves to the same image
            // while no image was registered or unregistered.
            if (mip_fallback_mode == Shader::MipStorageFallbackMode::None &&
                desc_entry.found_generation == texture_cache.RegistryGeneration() &&
                !SpartanToggle::Disabled(SpartanToggle::TextureBindingMemo)) {
                desc_entry.pinned = bind_epoch;
                auto& [image_id, _] =
                    image_bindings.emplace_back(desc_entry.found_id, &desc_entry.found_desc);
                image_binding_entries.push_back(&desc_entry);
                binding_proxy_ok.push_back(proxy_candidate);
                texture_cache.MarkFound(image_id);
                auto* image = &texture_cache.GetImage(image_id);
                if (auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
                    image_id = depth_image_id;
                    image = &texture_cache.GetImage(image_id);
                }
                debug_native(*image);
                if (image->binding.is_bound) {
                    image->binding.force_general |= image_desc.is_written;
                }
                image->binding.is_bound = 1u;
                continue;
            }
            auto& desc = image_desc_storage.emplace_back(desc_entry.desc);
            auto& [image_id, _] = image_bindings.emplace_back(VideoCore::ImageId{}, &desc);
            image_binding_entries.push_back(nullptr);
            binding_proxy_ok.push_back(proxy_candidate);

            if (mip_fallback_mode == Shader::MipStorageFallbackMode::ConstantIndex) {
                ASSERT(num_bindings == 1);
                desc.view_info.range.base.level += image_desc.constant_mip_index;
                desc.view_info.range.extent.levels = 1;
            } else if (mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex) {
                desc.view_info.range.base.level += i;
                desc.view_info.range.extent.levels = 1;
            }

            const u64 generation = texture_cache.RegistryGeneration();
            image_id = texture_cache.FindImage(desc);
            if (mip_fallback_mode == Shader::MipStorageFallbackMode::None &&
                generation == texture_cache.RegistryGeneration() &&
                desc_entry.pinned != bind_epoch) {
                desc_entry.found_generation = generation;
                desc_entry.found_id = image_id;
                desc_entry.found_desc = desc;
                desc_entry.view_memo = {};
            }
            auto* image = &texture_cache.GetImage(image_id);
            if (auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
                // If this image has an associated depth image, it's a stencil attachment.
                // Redirect the access to the actual depth-stencil buffer.
                image_id = depth_image_id;
                image = &texture_cache.GetImage(image_id);
            }
            debug_native(*image);
            if (image->binding.is_bound) {
                // The image is already bound. In case if it is about to be used as storage we
                // need to force general layout on it.
                image->binding.force_general |= image_desc.is_written;
            }
            image->binding.is_bound = 1u;
        }

        image_descriptor_array_sizes.push_back(num_bindings);
    }

    // Second pass to re-bind images that were updated after binding
    for (u32 binding_index = 0; binding_index < image_bindings.size(); ++binding_index) {
        auto& [image_id, desc_ptr] = image_bindings[binding_index];
        auto* memo_entry = image_binding_entries[binding_index];
        // spartanport: rebind before taking the descriptor. FindImage moves the copy's view to
        // the subresource of the image that replaced the old one, so the view below must use it.
        if (image_id) {
            if (auto& old_image = texture_cache.GetImage(image_id);
                old_image.binding.needs_rebind) {
                old_image.binding = {};
                auto& rebind_desc = image_desc_storage.emplace_back(*desc_ptr);
                desc_ptr = &rebind_desc;
                image_id = texture_cache.FindImage(rebind_desc);
                memo_entry = nullptr;
                set_ok = false;
            }
        }
        const auto& desc = *desc_ptr;
        bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        if (!image_id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        } else {
            BindImage(image_id);

            auto& image = texture_cache.GetImage(image_id);
            auto& image_view = texture_cache.FindTexture(
                image_id, desc, memo_entry ? &memo_entry->view_memo : nullptr, !on_helper);
            const auto binding = image.binding;

            // spartanport: a proxied scene image sampled with normalized coordinates reads the proxy:
            // no resample to the native size (the native image is not touched). Native HDR: the float
            // scene target this draw renders into is read from a snapshot of its proxy.
            // spartanport: the prerendered video frame, filtered and expanded as the video options say.
            if (video_target_size.width && !is_storage && !binding.is_target && !binding.force_general &&
                SpartanHdr::IsVideoFrame(image.info.guest_address)) {
                const auto& hs = SpartanSettings::Get().hdr_values;
                SceneTargets::VideoPassSettings video{};
                video.upscaling = u32(std::lround(hs[SpartanHdrSettings::VideoUpscaling]));
                // AutoHDR only where the result is kept: drawn into a float scene target.
                video.auto_hdr = hs[SpartanHdrSettings::VideoAutoHDR] >= 0.5f && bool(hdr_draw_target);
                video.peak_nits = hs.Parsed(SpartanHdrSettings::ToneMapVideoNits);
                video.diffuse_nits = float(SpartanSettings::Get().hdr_paper_white.load());
                video.gamma_correction = hs.Parsed(SpartanHdrSettings::ToneMapGammaCorrection);
                if (const auto frame =
                        scene_targets->VideoFrame(image_id, desc.view_info, video_target_size, video)) {
                    image.usage.texture = 1u;
                    image_infos.emplace_back(VK_NULL_HANDLE, frame->view, frame->layout);
                    set_ok = false; // made anew for each draw: never memoized
                    continue;
                }
            }
            const bool hdr_feedback = binding.is_target && image_id == hdr_draw_target;
            if (binding_proxy_ok[binding_index] && !is_storage && !binding.force_general &&
                (!binding.is_target || hdr_feedback) &&
                !(upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
                const auto proxy =
                    hdr_feedback ? scene_targets->HdrSnapshot(image_id, desc.view_info, stage.pgm_hash)
                                 : scene_targets->SampleProxy(image, desc.view_info, stage.pgm_hash);
                if (proxy) {
                    if (hdr_feedback) {
                        set_ok = false;
                    }
                    image.usage.texture = 1u;
                    image_infos.emplace_back(VK_NULL_HANDLE, proxy->view, proxy->layout);
                    if (set_ok && binding_index < resolved.size()) {
                        resolved[binding_index] = {image_id, proxy->view, image.backing,
                                                   desc.view_info.range, true};
                    }
                    ++proxy_samples;
                    continue;
                }
            }
            // The image is either bound as storage in a separate descriptor or bound as render
            // target in feedback loop. Depth images are excluded because they can't be bound as
            // storage and feedback loop doesn't make sense for them
            if ((binding.force_general || binding.is_target) && !image.info.props.is_depth) {
                if (instance.IsAttachmentFeedbackLoopLayoutSupported() && image.binding.is_target) {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT,
                        vk::PipelineStageFlagBits2::eAllGraphics, vk::AccessFlagBits2::eShaderRead);
                } else {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
                }
            } else {
                if (is_storage) {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                        desc.view_info.range);
                } else {
                    const auto new_layout = image.info.props.is_depth
                                                ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                                : vk::ImageLayout::eShaderReadOnlyOptimal;
                    barrier |= runtime.Transit(
                        &image, new_layout, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead, desc.view_info.range);
                }
            }
            image.usage.storage |= is_storage;
            image.usage.texture |= !is_storage;
            if (FrameCapture::Active()) {
                FrameCapture::Sampled(image.info, is_storage);
            }

            vk::ImageView view = *image_view.image_view;
            vk::ImageLayout layout = runtime.Layout(image);
            if (upscaler->Enabled()) {
                // spartanport: the display pass reads the upscaled frame (scaled presets).
                upscaler->RedirectSampled(image_id, image_view.info, view, layout);
            }
            image_infos.emplace_back(VK_NULL_HANDLE, view, layout);
            if (set_ok && binding_index < resolved.size()) {
                resolved[binding_index] = {image_id, *image_view.image_view, image.backing,
                                           desc.view_info.range};
                set_ok = !is_storage && !binding.force_general && !binding.is_target;
            }
        }
    }
    if (set_ok && image_bindings.size() == stage.images.size() &&
        texture_cache.RegistryGeneration() == set_generation) {
        // Remember the set: the same T#s resolve the same way while no image is (un)registered.
        set_slot->generation = set_generation;
        set_slot->scene_generation = scene_targets->Generation();
        set_slot->count = static_cast<u32>(stage.images.size());
        std::copy_n(resolved.begin(), set_slot->count, set_slot->entries.begin());
    } else if (set_slot) {
        set_slot->key = 0;
    }

    u32 image_info_idx = first_image_idx;
    u32 image_binding_idx = 0;
    for (u32 array_size : image_descriptor_array_sizes) {
        const auto& desc = *image_bindings[image_binding_idx].second;
        const bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = array_size;
        set_write.descriptorType =
            is_storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eSampledImage;
        set_write.pImageInfo = &image_infos[image_info_idx];

        image_info_idx += array_size;
        image_binding_idx += array_size;
        binding.unified += array_size;
    }

    BindSamplers(stage, prepared, binding, write_index);
}

void Rasterizer::BindSamplers(const Shader::Info& stage, const PreparedStage* prepared,
                              Shader::Backend::Bindings& binding, u32& write_index) {
    for (u32 sampler_index = 0; sampler_index < stage.samplers.size(); ++sampler_index) {
        const auto& sampler = stage.samplers[sampler_index];
        auto ssharp =
            prepared ? prepared->sampler_sharps[sampler_index] : sampler.GetSharp(stage);
        const auto vk_sampler = texture_cache.GetSampler(
            ssharp, Regs().ta_bc_base, sampler.is_depth, sampler.is_depth ? 0.0f : sampler_lod_bias);
        image_infos.emplace_back(vk_sampler, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eSampler;
        set_write.pImageInfo = &image_infos.back();
    }
}

Rasterizer::BeginSignature Rasterizer::MakeBeginSignature(const GraphicsPipeline* pipeline) const {
    const auto& key = pipeline->GetGraphicsKey();
    const auto& regs = Regs();
    BeginSignature sig;
    const u32 num_color = std::bit_width(key.mrt_mask);
    for (u32 cb = 0; cb < num_color && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        sig.ids[cb] = cb_descs[cb].first;
        if (cb_descs[cb].first) {
            sig.views[cb] = cb_descs[cb].second.view_info;
        }
        sig.color_samples[cb] = key.color_samples[cb];
    }
    sig.ids[AmdGpu::NUM_COLOR_BUFFERS] = db_desc.first;
    if (db_desc.first) {
        sig.views[AmdGpu::NUM_COLOR_BUFFERS] = db_desc.second.view_info;
    }
    sig.mrt_mask = key.mrt_mask;
    sig.num_samples = key.num_samples;
    sig.motion = key.motion_vectors;
    sig.scene_started = scene_started;
    sig.raster_scaling = upscaler->RasterScaling();
    sig.upscaler_state = upscaler->RedirectState();
    sig.generation = texture_cache.RegistryGeneration();
    std::memcpy(&sig.depth_control, &regs.depth_control, sizeof(u32));
    sig.depth_valid = regs.depth_buffer.DepthValid();
    sig.stencil_valid = regs.depth_buffer.StencilValid();
    sig.hdr_targets = key.hdr_targets;
    return sig;
}

bool Rasterizer::BindTexturesFromSet(const Shader::Info& stage, const PreparedStage* prepared,
                                     u32 first_image_idx, bool& barrier, TextureSet*& slot) {
    const u32 count = static_cast<u32>(stage.images.size());
    if (!prepared || count == 0 || count > TextureSet::MaxImages ||
        SpartanToggle::Disabled(SpartanToggle::TextureSetMemo) || FrameCapture::Active()) {
        return false;
    }
    for (const auto& image : stage.images) {
        if (image.is_written || image.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
            return false;
        }
    }
    u64 key = XXH3_64bits_withSeed(prepared->image_hashes, count * sizeof(u64),
                                   reinterpret_cast<u64>(&stage));
    key |= 1; // 0 marks an empty slot
    auto& set = texture_sets[key % texture_sets.size()];
    slot = &set;
    // The hash and the memo lookup run without the lock; the images are checked and changed with
    // it (another resolver may unregister one in between).
    auto shared = SharedScope();
    const u64 generation = texture_cache.RegistryGeneration();
    const bool match = set.key == key && set.stage == &stage && set.count == count &&
                       set.generation == generation &&
                       set.scene_generation == scene_targets->Generation() &&
                       std::equal(set.hashes.begin(), set.hashes.begin() + count,
                                  prepared->image_hashes);
    if (!match) {
        ++texture_set_why[set.key != key ? 0 : set.generation != generation ? 1 : 3];
        ++texture_set_misses;
        set.key = key;
        set.stage = &stage;
        set.count = 0;
        set.generation = ~0ull;
        std::copy_n(prepared->image_hashes, count, set.hashes.begin());
        return false;
    }
    // Every image still has the backing its view belongs to and needs no refresh.
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = set.entries[i];
        if (!entry.id) {
            continue;
        }
        const auto& image = texture_cache.GetImage(entry.id);
        // Proxy entries need a current proxy; native entries of a proxied image go through
        // BindTextures, which may sample the proxy instead.
        const bool proxies_on = !SpartanToggle::Disabled(SpartanToggle::SampleSceneProxies);
        if (image.backing != entry.backing || image.binding.needs_rebind ||
            image.binding.is_target || !texture_cache.IsUpToDate(entry.id) ||
            (entry.proxy ? !proxies_on ||
                               !scene_targets->ProxyCurrent(image, entry.range.base.level,
                                                            entry.range.extent.levels)
                         : image.scene_proxy && proxies_on) ||
            (upscaler->Enabled() && upscaler->RedirectsSampled(entry.id))) {
            ++texture_set_why[2];
            ++texture_set_misses;
            set.generation = ~0ull;
            return false;
        }
    }
    ++texture_set_hits;
    slot = nullptr;
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = set.entries[i];
        if (!entry.id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
            continue;
        }
        texture_cache.MarkFound(entry.id);
        auto& image = texture_cache.GetImage(entry.id);
        image.binding.is_bound = 1u;
        BindImage(entry.id);
        image.usage.texture = 1u;
        if (entry.proxy) {
            image_infos.emplace_back(VK_NULL_HANDLE, entry.view,
                                     scene_targets->PrepareSample(image, entry.range.base.level));
            ++proxy_samples;
            continue;
        }
        const auto new_layout = image.info.props.is_depth
                                    ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                    : vk::ImageLayout::eShaderReadOnlyOptimal;
        barrier |= runtime.Transit(&image, new_layout, vk::PipelineStageFlagBits2::eAllCommands,
                                   vk::AccessFlagBits2::eShaderRead, entry.range);
        image_infos.emplace_back(VK_NULL_HANDLE, entry.view, runtime.Layout(image));
    }
    (void)first_image_idx;
    return true;
}

RenderState Rasterizer::BeginRendering(const GraphicsPipeline* pipeline) {
    // spartanport: RenderStateMemo (see BeginMemo).
    // Display composition depends on this draw's sampled source, beyond the attachment memo key.
    const auto& draw_regs = Regs();
    const bool display_draw = upscaler->Enabled() && draw_regs.color_buffers[0] &&
        FrameCapture::IsDisplayBuffer(draw_regs.color_buffers[0].Address());
    const bool memo_on = !SpartanToggle::Disabled(SpartanToggle::RenderStateMemo) &&
                         !FrameCapture::Active() && !display_draw;
    if (SpartanStats::enabled && ((begin_memo_hits + begin_memo_misses) & 0x3FFFF) == 0x3FFFF) {
        std::printf("Render state memo: %llu hits, %llu misses; texture sets: %llu hits, %llu "
                    "misses\n",
                    static_cast<unsigned long long>(begin_memo_hits),
                    static_cast<unsigned long long>(begin_memo_misses),
                    static_cast<unsigned long long>(texture_set_hits),
                    static_cast<unsigned long long>(texture_set_misses));
        std::printf("  texture set misses: other key %llu, generation %llu, image check %llu, "
                    "other %llu\n",
                    (unsigned long long)texture_set_why[0], (unsigned long long)texture_set_why[1],
                    (unsigned long long)texture_set_why[2], (unsigned long long)texture_set_why[3]);
        std::printf("  scene proxies sampled directly: %llu bindings\n",
                    static_cast<unsigned long long>(proxy_samples));
        proxy_samples = 0;
        texture_set_why = {};
        begin_memo_hits = begin_memo_misses = texture_set_hits = texture_set_misses = 0;
    }
    BeginSignature signature;
    if (memo_on) {
        signature = MakeBeginSignature(pipeline);
        const auto& regs = Regs();
        bool usable = begin_memo.valid && scheduler.IsRenderingWith(begin_memo.state) &&
                      !regs.depth_render_control.depth_clear_enable &&
                      !regs.depth_render_control.stencil_clear_enable &&
                      signature == begin_memo.signature;
        for (const auto id : signature.ids) {
            if (usable && id) {
                const auto& image = texture_cache.GetImage(id);
                usable = !image.binding.is_bound && !image.binding.needs_rebind;
            }
        }
        if (usable) {
            ++begin_memo_hits;
            attachment_feedback_loop = false;
            push_data.scene_size = begin_memo.scene_size;
            target_scale = begin_memo.target_scale;
            hdr_skip = false;
            return begin_memo.state;
        }
        ++begin_memo_misses;
    }
    begin_memo.valid = false;
    RenderState state = BeginRenderingFull(pipeline);
    if (memo_on && !attachment_feedback_loop && !hdr_skip) {
        // (is_clear of the depth attachment shares its bytes with has_depth.)
        bool clears = state.depth_stencil_attachment.depth_clear ||
                      state.depth_stencil_attachment.stencil_clear;
        for (u32 i = 0; i < state.num_color_attachments; ++i) {
            clears |= state.color_attachments[i].is_clear != 0;
        }
        if (!clears) {
            // Recomputed after the full path: it may have started the scene (scene_started).
            begin_memo = {true, MakeBeginSignature(pipeline), state, push_data.scene_size,
                          target_scale};
        }
    }
    return state;
}

void Rasterizer::NoteSceneColorRead(u64 ps_hash) {
    // spartanport: the game never clears the image it lights the scene into: its own camera always
    // has scenery behind every pixel. A turned camera sees past the scenery's edge, where the old
    // content blows out to white. Once the resolve has read the image, its next pass (the next
    // frame's first) starts it black. Command order, so no frame boundary to guess.
    const auto& settings = SpartanSettings::Get();
    if (!settings.shoulder_camera.load(std::memory_order_relaxed) &&
        !settings.free_camera.load(std::memory_order_relaxed)) {
        read_scene_color = 0;
        return;
    }
    if (ps_hash != 0x475a4146e3a74097ull && ps_hash != 0x4add57aa5eec8eb1ull) { // the resolve
        return;
    }
    if (!cb_descs[0].first) {
        return;
    }
    const auto& output = texture_cache.GetImage(cb_descs[0].first);
    for (const auto id : bound_images) {
        const auto& image = texture_cache.GetImage(id);
        if (!image.binding.is_target && image.info.pixel_format == vk::Format::eR8G8B8A8Srgb &&
            image.info.size.width == output.info.size.width &&
            image.info.size.height == output.info.size.height) {
            read_scene_color = image.info.guest_address;
        }
    }
}

RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pipeline) {
    attachment_feedback_loop = false;
    hdr_skip = false;
    // spartanport: frame analyzer census of this pass (sample counts and path, stencil, clears).
    const bool census_on = FrameCapture::Active();
    PassCensus::State census;
    using VulkanUpscalerTarget = TemporalUpscaler::Target;
    VulkanUpscalerTarget redirect{};
    bool color_redirected = false, depth_redirected = false;
    std::pair<u32, u32> guest_extent{1, 1};
    std::pair<vk::ImageView, vk::ImageLayout> original_color{};
    const auto& regs = Regs();
    const auto& key = pipeline->GetGraphicsKey();
    if (std::popcount(key.mrt_mask & 0x7f) >= 5 && db_desc.first &&
        scene_targets->EligibleScene(texture_cache.GetImage(db_desc.first))) scene_started = true;
    if (key.mrt_mask) {
        NoteSceneColorRead(pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash);
    }
    // A proxy attachment cannot represent MSAA or a feedback loop that reads the
    // same image through the guest's native descriptor during this draw.
    bool reduced = scene_started && upscaler->RasterScaling() && key.num_samples == 1 &&
                   !key.hdr_targets; // spartanport: native-HDR float targets are native-size proxies
    // SPARTAN_SCENE_DEBUG=<file>: once the file exists, why the passes of one frame keep the
    // native size (see NoteFrameStart).
    const bool debug_pass = scene_debug_frame && scene_started;
    std::string why;
    if (debug_pass) {
        why = fmt::format("pass vs {:08x} ps {:08x} mrt {:#x} samples {} raster_scaling {}:",
                          pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                          key.mrt_mask ? pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash
                                       : 0,
                          key.mrt_mask, u32(key.num_samples), upscaler->RasterScaling());
    }
    // Only this pass's attachments: slots past the mask's width keep earlier passes' targets,
    // often the G-buffer images the lighting passes sample (bound), which kept those native.
    const u32 num_attachments = SpartanToggle::Disabled(SpartanToggle::SceneAttachmentsOnly)
                                    ? u32(cb_descs.size())
                                    : u32(std::bit_width(key.mrt_mask));
    // All attachments of a reduced pass share one proxy size (scene or half resolution).
    std::optional<SceneResolution::Size> pass_size;
    const auto same_size = [&](const VideoCore::Image& image, u32 level) {
        const auto proxy = scene_targets->ProxySize(image, level);
        if (!pass_size) pass_size = proxy;
        return *pass_size == proxy;
    };
    for (u32 cb = 0; cb < num_attachments; ++cb) {
        const auto& [id, desc] = cb_descs[cb];
        if (id) {
            const auto& image = texture_cache.GetImage(id);
            // Mip levels of eligible chains have their own proxies (SceneTargets::Get).
            if (!scene_targets->Eligible(image) || image.binding.is_bound ||
                image.binding.needs_rebind || desc.view_info.range.base.layer ||
                !same_size(image, desc.view_info.range.base.level)) reduced = false;
            if (debug_pass) {
                why += fmt::format(" [{} {}x{} eligible {} bound {} rebind {} level {} layer {}]",
                                   vk::to_string(image.info.pixel_format), image.info.size.width,
                                   image.info.size.height, scene_targets->Eligible(image),
                                   u32(image.binding.is_bound), u32(image.binding.needs_rebind),
                                   desc.view_info.range.base.level,
                                   desc.view_info.range.base.layer);
            }
        }
    }
    if (db_desc.first && (!scene_targets->Eligible(texture_cache.GetImage(db_desc.first)) ||
                          !same_size(texture_cache.GetImage(db_desc.first), 0))) {
        reduced = false;
    }
    if (debug_pass) {
        if (db_desc.first) {
            const auto& depth = texture_cache.GetImage(db_desc.first);
            why += fmt::format(" depth [{} {}x{} eligible {}]",
                               vk::to_string(depth.info.pixel_format), depth.info.size.width,
                               depth.info.size.height, scene_targets->Eligible(depth));
        }
        std::printf("Scene pass: reduced %d %s\n", reduced, why.c_str());
    }
    push_data.scene_size = reduced ? SceneResolution::Pack(scene_targets->Size()) : 0;
    if (SpartanStats::enabled) {
        SpartanStats::reduced_draws.fetch_add(reduced, std::memory_order_relaxed);
        SpartanStats::scene_draws.fetch_add(scene_started, std::memory_order_relaxed);
    }
    RenderState state;
    state.width = instance.GetMaxFramebufferWidth();
    state.height = instance.GetMaxFramebufferHeight();
    state.num_layers = std::numeric_limits<u16>::max();
    state.num_color_attachments = std::bit_width(key.mrt_mask);
    for (auto cb = 0u; cb < state.num_color_attachments; ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        if (!image_id) {
            state.color_attachments[cb] = {};
            continue;
        }
        auto* image = &texture_cache.GetImage(image_id);
        if (image->binding.needs_rebind) {
            last_targets[cb].generation = ~0ULL; // FindImage may rewrite the description
            image_id = BindImage(texture_cache.FindImage(desc));
            image = &texture_cache.GetImage(image_id);
        }
        texture_cache.UpdateImage(image_id);
        runtime.SetBackingSamples(image, key.color_samples[cb]);
        const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
        const auto slice = image_view.info.range.base.layer;
        const auto mip = image_view.info.range.base.level;

        const auto& col_buf = regs.color_buffers[cb];
        const bool meta_clear = texture_cache.IsMetaCleared(col_buf.CmaskAddress(), slice);
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);
        // spartanport: the frame's first pass into the lit scene (see NoteSceneColorRead).
        const bool void_clear = cb == 0 && read_scene_color && slice == 0 && mip == 0 &&
                                image->info.guest_address == read_scene_color;
        if (void_clear) {
            read_scene_color = 0;
        }
        const bool is_clear = meta_clear || void_clear;

        // spartanport: native-HDR float scene targets (spartanport_hdr_targets.h). The pipeline was
        // made for an RGBA16F first attachment exactly when this draw goes to the image's float proxy;
        // the native image is then not touched (no transition: that would resolve and drop the proxy).
        const u64 ps_hash = key.mrt_mask ? pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash : 0;
        bool hdr_attach = false;
        if (cb == 0 && (key.hdr_targets & 1u)) {
            hdr_attach = scene_targets->HdrEligible(*image) && slice == 0 && mip == 0;
            if (!hdr_attach) {
                hdr_skip = true;
                SpartanHdr::LogOnce(1,
                                    "HDR: a draw made for a float scene target found an image that "
                                    "cannot have one (not drawn)",
                                    ps_hash);
            }
        } else if (cb == 0 && SpartanHdr::TargetsActive() && scene_targets->HdrEligible(*image)) {
            // The scene resolve, the frame copy or the motion blur draws into its target: from the next
            // pipeline selection on, such draws take its float proxy. This draw stays 8-bit.
            const auto kind = SpartanHdr::TagsTarget(ps_hash);
            if (kind != SpartanHdr::TargetKind::None) {
                SpartanHdr::TagTarget(image->info.guest_address, image->info.size.width,
                                      image->info.size.height, kind);
            }
        }
        // (The bloom's draws into a motion blur target stay 8-bit by design.)
        if (!hdr_attach && scene_targets->IsHdr(*image) &&
            SpartanHdr::TargetKindOf(image->info.guest_address) == SpartanHdr::TargetKind::Scene) {
            SpartanHdr::LogOnce(
                2, "HDR: a draw into a float scene target stays 8-bit (its proxy is resolved and refilled)",
                ps_hash);
        }

        if (reduced || hdr_attach) {
            // The native image is resolved lazily when a shader/copy actually reads it.
        } else if (image->binding.is_bound) {
            ASSERT_MSG(!image->binding.force_general,
                       "Having image both as storage and render target is unsupported");
            runtime.FlushBarriers();
            needs_barrier |=
                runtime.Transit(image,
                                instance.IsAttachmentFeedbackLoopLayoutSupported()
                                    ? vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT
                                    : vk::ImageLayout::eGeneral,
                                vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                vk::AccessFlagBits2::eColorAttachmentWrite |
                                    vk::AccessFlagBits2::eColorAttachmentRead);
            attachment_feedback_loop = true;
        } else {
            needs_barrier |= runtime.Transit(image, vk::ImageLayout::eColorAttachmentOptimal,
                                             vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                             vk::AccessFlagBits2::eColorAttachmentWrite |
                                                 vk::AccessFlagBits2::eColorAttachmentRead,
                                             desc.view_info.range);
        }

        state.width = std::min<u32>(state.width, std::max(image->info.size.width >> mip, 1u));
        state.height = std::min<u32>(state.height, std::max(image->info.size.height >> mip, 1u));
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        const auto clear_value =
            meta_clear ? LiverpoolToVK::ColorBufferClearValue(col_buf) : vk::ClearValue{};
        auto& attachment = state.color_attachments[cb];
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = runtime.Layout(*image);
        attachment.clear_value = clear_value.color.uint32;
        attachment.is_clear = is_clear;

        if (reduced) {
            const auto target = scene_targets->Attachment(image_id, desc.view_info);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
        } else if (hdr_attach) {
            const auto target = scene_targets->HdrAttachment(image_id);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
            if (key.color_buffers[0].num_format == AmdGpu::NumberFormat::Srgb && is_clear) {
                // The float target holds what the 8-bit image would: an sRGB colour buffer's clear
                // colour stored encoded.
                for (u32 c = 0; c < 3; ++c) {
                    attachment.clear_value[c] = std::bit_cast<u32>(
                        SceneTargets::EncodeSrgb(std::bit_cast<float>(attachment.clear_value[c])));
                }
            }
        }
        image->usage.render_target = 1u;
        if (cb == 0 && upscaler->Enabled() && !hdr_attach) {
            const auto& blend = key.blend_controls[0];
            const bool replaces_color = !blend.enable ||
                (blend.color_src_factor == AmdGpu::BlendControl::BlendFactor::One &&
                 blend.color_dst_factor == AmdGpu::BlendControl::BlendFactor::Zero &&
                 blend.color_func == AmdGpu::BlendControl::BlendFunc::Add);
            color_redirected = upscaler->RedirectColor(image_id, desc.view_info, redirect,
                pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash, replaces_color,
                bool(db_desc.first));
            if (color_redirected) {
                guest_extent = {image->info.size.width, image->info.size.height};
                original_color = {attachment.image_view, attachment.image_layout};
                attachment.image_view = redirect.view;
                attachment.image_layout = redirect.layout;
            }
        }
    }
    for (u32 cb = state.num_color_attachments; cb < state.color_attachments.size(); ++cb) {
        state.color_attachments[cb] = {};
    }

    if (auto image_id = db_desc.first; image_id) {
        auto& desc = db_desc.second;
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& image_view = texture_cache.FindDepthTarget(image_id, desc);
        auto& image = texture_cache.GetImage(image_id);

        const auto slice = image_view.info.range.base.layer;
        const bool is_depth_clear =
            (regs.depth_render_control.depth_clear_enable && regs.depth_control.depth_enable &&
             regs.depth_control.depth_write_enable) ||
            texture_cache.IsMetaCleared(htile_address, slice);
        const bool is_stencil_clear = regs.depth_render_control.stencil_clear_enable;
        texture_cache.TouchMeta(htile_address, slice, false);
        ASSERT(desc.view_info.range.extent.levels == 1 && !image.binding.needs_rebind);

        const bool has_stencil = image.info.props.has_stencil;
        // Stencil writes can be enabled while depth writes are off.
        const bool stencil_write =
            has_stencil && regs.depth_control.stencil_enable && !desc.view_info.is_storage;
        const auto new_layout = desc.view_info.is_storage
                                    ? has_stencil ? vk::ImageLayout::eDepthStencilAttachmentOptimal
                                                  : vk::ImageLayout::eDepthAttachmentOptimal
                                : stencil_write
                                    ? vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal
                                : has_stencil ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                              : vk::ImageLayout::eDepthReadOnlyOptimal;
        if (census_on) {
            census.depth_samples = u8(regs.depth_buffer.NumSamples());
            census.stencil_test = regs.depth_control.stencil_enable;
            census.stencil_write = stencil_write;
            census.stencil_clear = is_stencil_clear;
            census.depth_clear = !is_depth_clear ? PassCensus::DepthClear::None
                                 : texture_cache.IsMetaCleared(htile_address, slice)
                                     ? PassCensus::DepthClear::Htile
                                     : PassCensus::DepthClear::Register;
            census.depth_layout = vk::to_string(new_layout);
            census.depth_size = {image.info.size.width, image.info.size.height};
        }
        if (!reduced) needs_barrier |= runtime.Transit(&image, new_layout,
                                         vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                             vk::PipelineStageFlagBits2::eLateFragmentTests,
                                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                                             vk::AccessFlagBits2::eDepthStencilAttachmentRead,
                                         desc.view_info.range);

        state.width = std::min<u32>(state.width, image.info.size.width);
        state.height = std::min<u32>(state.height, image.info.size.height);
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        auto& attachment = state.depth_stencil_attachment;
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = runtime.Layout(image);
        attachment.clear_value = {};
        attachment.is_clear = 0;

        if (regs.depth_buffer.DepthValid()) {
            attachment.clear_value[0] = is_depth_clear ? std::bit_cast<u32>(regs.depth_clear) : 0u;
            attachment.has_depth = true;
            attachment.depth_clear = is_depth_clear;
        }
        if (regs.depth_buffer.StencilValid()) {
            attachment.clear_value[1] = is_stencil_clear ? regs.stencil_clear : 0u;
            attachment.has_stencil = true;
            attachment.stencil_clear = is_stencil_clear;
        }

        if (reduced) {
            const auto target = scene_targets->Attachment(image_id, desc.view_info);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
        }
        image.usage.depth_target = true;
        if (upscaler->Enabled()) {
            VulkanUpscalerTarget depth_redirect;
            depth_redirected = upscaler->RedirectDepth(image_id, depth_redirect);
            if (depth_redirected) {
                guest_extent = {image.info.size.width, image.info.size.height};
                attachment.image_view = depth_redirect.view;
                attachment.image_layout = depth_redirect.layout;
                redirect = depth_redirect;
            }
        }
    } else {
        state.depth_stencil_attachment = {};
    }

    // spartanport: a pass drawn into the upscaler's output-size images (UI, display pass): every
    // attachment must be redirected, viewports and scissors are scaled.
    target_scale = {1.0f, 1.0f};
    if (color_redirected || depth_redirected) {
        u32 color_targets = 0;
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            color_targets += state.color_attachments[cb].image_view ? 1 : 0;
        }
        const bool has_depth = bool(db_desc.first);
        if ((color_targets > 0 && !color_redirected) || (has_depth && !depth_redirected) ||
            color_targets > 1) {
            static u32 warned = 0;
            if (warned < 8) {
                ++warned;
                const auto describe = [&](VideoCore::ImageId id) {
                    if (!id) {
                        return std::string{"-"};
                    }
                    const auto& info = texture_cache.GetImage(id).info;
                    return fmt::format("{:#x} {}x{} {}", info.guest_address, info.size.width,
                                       info.size.height, vk::to_string(info.pixel_format));
                };
                std::printf("Upscaler: pass not redirected (color %s: %s, depth %s: %s, %u "
                            "targets)\n",
                            color_redirected ? "yes" : "no", describe(cb_descs[0].first).c_str(),
                            depth_redirected ? "yes" : "no", describe(db_desc.first).c_str(),
                            state.num_color_attachments);
            }
            if (color_redirected) {
                state.color_attachments[0].image_view = original_color.first;
                state.color_attachments[0].image_layout = original_color.second;
            }
            if (depth_redirected) {
                auto& depth_image = texture_cache.GetImage(db_desc.first);
                state.depth_stencil_attachment.image_view =
                    *texture_cache.FindDepthTarget(db_desc.first, db_desc.second).image_view;
                state.depth_stencil_attachment.image_layout = runtime.Layout(depth_image);
            }
        } else {
            state.width = redirect.width;
            state.height = redirect.height;
            // The UI movie viewport is now 1920x1080 even when the scene is 960x540.
            // A native viewport (or native window-space UI vertices) must not be doubled
            // again. The final display copy still uses the guest render-size coordinates.
            const auto& viewport = regs.viewports[0];
            const bool native_coordinates = redirect.native_ui &&
                (UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2) ||
                 (regs.IsClipDisabled() && !regs.viewport_control.xscale_enable &&
                  !regs.viewport_control.yscale_enable));
            target_scale = UiComposition::Scale(guest_extent.first, guest_extent.second,
                                                redirect.width, redirect.height,
                                                native_coordinates);
        }
    }

    if (state.num_layers == std::numeric_limits<u16>::max()) {
        state.num_layers = 1;
    }

    if (reduced) {
        // Half-resolution passes keep the scene's factor (proxy / native = scene / 1920).
        const auto size = scene_targets->Size();
        const auto proxy = pass_size.value_or(size);
        state.width = proxy.width;
        state.height = proxy.height;
        target_scale = {float(size.width) / 1920.0f, float(size.height) / 1080.0f};
    } else {
        push_data.scene_size = UiComposition::FragCoordSize(target_scale);
    }
    if (census_on) {
        std::array<const VideoCore::ImageInfo*, AmdGpu::NUM_COLOR_BUFFERS> colors{};
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            if (cb_descs[cb].first) {
                colors[cb] = &texture_cache.GetImage(cb_descs[cb].first).info;
                census.color_samples.push_back(u8(regs.color_buffers[cb].NumSamples()));
            }
        }
        const auto* depth =
            db_desc.first ? &texture_cache.GetImage(db_desc.first).info : nullptr;
        census.raster_samples = u8(key.num_samples);
        census.path = PassCensus::ResolveSamplePath(
            census.color_samples, census.depth_samples, depth != nullptr,
            instance.IsMixedAnySamplesSupported(), instance.IsMixedDepthSamplesSupported());
        census.sample_shading =
            regs.ps_input_addr.persp_sample_ena || regs.ps_input_addr.linear_sample_ena;
        census.feedback_loop = attachment_feedback_loop;
        census.area = {state.width, state.height};
        FrameCapture::BeginPass(colors.data(), state.num_color_attachments, depth,
                                PassCensus::Format(census));
        diag_targets.clear();
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            if (cb_descs[cb].first) {
                diag_targets.push_back(cb_descs[cb].first);
            }
        }
    }
    // spartanport: object motion vector attachment of G-buffer pipelines.
    if (key.motion_vectors) {
        object_motion->Attach(state, state.width, state.height);
    }
    return state;
}

void Rasterizer::Resolve() {
    const auto& mrt0_hint = CbExtent(0);
    const auto& mrt1_hint = CbExtent(1);
    VideoCore::TextureCache::ImageDesc mrt0_desc{Regs().color_buffers[0], mrt0_hint};
    VideoCore::TextureCache::ImageDesc mrt1_desc{Regs().color_buffers[1], mrt1_hint};
    auto& mrt0_image = texture_cache.GetImage(texture_cache.FindImage(mrt0_desc, true));
    auto& mrt1_image = texture_cache.GetImage(texture_cache.FindImage(mrt1_desc, true));

    ScopeMarkerBegin(fmt::format("Resolve:MRT0={:#x}:MRT1={:#x}",
                                 Regs().color_buffers[0].Address(),
                                 Regs().color_buffers[1].Address()));
    SpartanStats::copy_origin = "guest resolve (color buffer resolve mode)";
    runtime.ResolveImage(&mrt0_image, &mrt1_image, mrt0_desc.view_info.range,
                         mrt1_desc.view_info.range);
    ScopeMarkerEnd();
}

void Rasterizer::DepthStencilCopy(bool is_depth, bool is_stencil) {
    auto& regs = Regs();

    auto read_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), false);
    auto write_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), true);

    auto& read_image = texture_cache.GetImage(texture_cache.FindImage(read_desc));
    auto& write_image = texture_cache.GetImage(texture_cache.FindImage(write_desc));

    VideoCore::SubresourceRange sub_range;
    sub_range.base.layer = Regs().depth_view.slice_start;
    sub_range.extent.layers = Regs().depth_view.NumSlices() - sub_range.base.layer;

    ScopeMarkerBegin(fmt::format(
        "DepthStencilCopy:DR={:#x}:SR={:#x}:DW={:#x}:SW={:#x}", regs.depth_buffer.DepthAddress(),
        regs.depth_buffer.StencilAddress(), regs.depth_buffer.DepthWriteAddress(),
        regs.depth_buffer.StencilWriteAddress()));

    SpartanStats::copy_origin = "guest depth/stencil copy (DB copy mode)";
    runtime.CopyDepthStencil(&read_image, &write_image, sub_range);

    ScopeMarkerEnd();
}

void Rasterizer::FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds) {
    DrainDrawPipe();
    ASSERT_MSG(address % 4 == 0 && num_bytes % 4 == 0,
               "FillBuffer address and size must be a multiple of 4 bytes");
    if (!is_gds) {
        texture_cache.ClearMeta(address);
        if (!buffer_cache.IsRegionGpuModified(address, num_bytes)) {
            u32* buffer = std::bit_cast<u32*>(address);
            std::fill(buffer, buffer + (num_bytes / sizeof(u32)), value);
            return;
        }
    }
    const auto [buffer, offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (is_gds) {
            return {buffer_cache.GetGdsBuffer(), address};
        }
        return buffer_cache.ObtainBuffer(address, num_bytes, true);
    }();
    runtime.FillBuffer(buffer, offset, num_bytes, value);
}

void Rasterizer::CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds) {
    DrainDrawPipe();
    if (!dst_gds && !buffer_cache.IsRegionGpuModified(dst, num_bytes)) {
        if (!src_gds && !buffer_cache.IsRegionGpuModified(src, num_bytes) &&
            !texture_cache.FindImageFromRange(src, num_bytes)) {
            // Both buffers were not transferred to GPU yet. Can safely copy in host memory.
            std::memcpy(std::bit_cast<void*>(dst), std::bit_cast<void*>(src), num_bytes);
            return;
        }
    }
    texture_cache.InvalidateMemoryFromGPU(dst, num_bytes);
    const auto* gds_buffer = buffer_cache.GetGdsBuffer();
    const auto [src_buffer, src_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (src_gds) {
            return {gds_buffer, src};
        }
        return buffer_cache.ObtainBuffer(src, num_bytes, false, true);
    }();
    const auto [dst_buffer, dst_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (dst_gds) {
            return {gds_buffer, dst};
        }
        return buffer_cache.ObtainBuffer(dst, num_bytes, true, true);
    }();
    const vk::BufferCopy copy = {
        .srcOffset = src_offset,
        .dstOffset = dst_offset,
        .size = num_bytes,
    };
    runtime.CopyBuffer(src_buffer, dst_buffer, std::span{&copy, 1});
}

u32 Rasterizer::ReadDataFromGds(u32 gds_offset) {
    DrainDrawPipe();
    auto* gds_buf = buffer_cache.GetGdsBuffer();
    u32 value;
    std::memcpy(&value, gds_buf->mapped_data.data() + gds_offset, sizeof(u32));
    return value;
}

bool Rasterizer::InvalidateMemory(VAddr addr, u64 size, bool assume_locks) {
    DrainDrawPipe();
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    texture_cache.ResolveReadbacks(addr, size, assume_locks, VideoCore::ReadbackSource::CpuWrite);
    texture_cache.ReleaseLazyReadbacks(addr, size, assume_locks);
    if (SpartanStats::enabled) {
        texture_cache.NoteReadbackTouch(addr, size, "CPU write (or unmap)", "InvalidateMemory");
    }
    buffer_cache.InvalidateMemory(addr, size, assume_locks);
    texture_cache.InvalidateMemory(addr, size);
    return true;
}

bool Rasterizer::OnWriteFault(VAddr addr, bool assume_locks) {
    DrainDrawPipe();
    if (!InvalidateMemory(addr, 8, assume_locks)) {
        return false;
    }
    buffer_cache.ExtendWriteFault(addr);
    return true;
}

bool Rasterizer::ReadMemory(VAddr addr, u64 size, bool assume_locks) {
    DrainDrawPipe();
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    const bool image_readback =
        texture_cache.ResolveReadbacks(addr, size, assume_locks, VideoCore::ReadbackSource::CpuRead);
    texture_cache.ReleaseLazyReadbacks(addr, size, assume_locks);
    if (SpartanStats::enabled) {
        // Only while a readback is pending, and not with SPARTAN_STALE_READBACK=1 (reads then do
        // not fault).
        texture_cache.NoteReadbackTouch(addr, size, "CPU read (page fault)", "ReadMemory");
    }
    if (!image_readback || buffer_cache.IsRegionGpuModified(addr, size)) {
        buffer_cache.ReadMemory(addr, size, false, assume_locks);
    }
    return true;
}

void Rasterizer::ProcessDownloadImages() {
    DrainDrawPipe();
    texture_cache.ProcessDownloadImages();
}

bool Rasterizer::IsMapped(VAddr addr, u64 size) {
    if (size == 0) {
        // There is no memory, so not mapped.
        return false;
    }
    if (static_cast<u64>(addr) > std::numeric_limits<u64>::max() - size) {
        // Memory range wrapped the address space, cannot be mapped.
        return false;
    }
    const auto range = boost::icl::interval_set<VAddr>::interval_type::right_open(addr, addr + size);

    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    return boost::icl::contains(mapped_ranges, range);
}

void Rasterizer::MapMemory(VAddr addr, u64 size) {
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges += boost::icl::interval_set<VAddr>::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::RegisterMemory(VAddr addr, u64 size) {
    page_manager.OnGpuMap(addr, size);
}

void Rasterizer::UnmapMemory(VAddr addr, u64 size) {
    DrainDrawPipe();
    buffer_cache.InvalidateMemory(addr, size);
    texture_cache.UnmapMemory(addr, size);
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges -= boost::icl::interval_set<VAddr>::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::UpdateDynamicState(const GraphicsPipeline* pipeline, const bool is_indexed) {
    auto& dynamic_state = scheduler.GetDynamicState();
    // Only stage B's own registers have their changes followed (ParsePacket): not the live ones of a
    // draw stage A records itself, nor a block resolver's (ApplyRegBlocks).
    const bool tracked = owned && stage_regs == &pipe_regs;
    const DynamicInputs inputs{Regs().primitive_type, is_indexed, target_scale, draw_jitter};
    const bool settled = tracked && dynamic_state.settled &&
                         inputs.primitive_type == dynamic_inputs.primitive_type;
    const bool viewport_same = settled && !viewport_regs_changed &&
                               inputs.target_scale == dynamic_inputs.target_scale &&
                               inputs.draw_jitter == dynamic_inputs.draw_jitter;
    const bool rest_same = settled && !dynamic_regs_changed &&
                           inputs.is_indexed == dynamic_inputs.is_indexed &&
                           dynamic_state.feedback_loop_enabled == attachment_feedback_loop &&
                           dynamic_state.color_write_masks == pipeline->GetGraphicsKey().write_masks;
    const bool verify = (viewport_same || rest_same) && VerifyInterval();
    if (viewport_same && rest_same && !verify) {
        return;
    }
    const auto update_rest = [&] {
        UpdateDepthStencilState();
        UpdatePrimitiveState(is_indexed);
        UpdateRasterizationState();
        UpdateColorBlendingState(pipeline);
    };
    if (verify) { // what counts as unchanged, made again: nothing of it may differ
        const bool was_dirty = dynamic_state.AnyDirty();
        if (viewport_same) {
            UpdateViewportScissorState();
        }
        if (rest_same) {
            update_rest();
        }
        if (!was_dirty && dynamic_state.AnyDirty()) {
            static u64 missed = 0;
            std::printf("Draw pipe verify: dynamic state changed though its registers did not (%llu)\n",
                        static_cast<unsigned long long>(++missed));
        }
    }
    if (!viewport_same) {
        UpdateViewportScissorState();
    }
    if (!rest_same) {
        update_rest();
    }
    dynamic_state.CommitWith(instance.IsDepthBoundsSupported(),
                             instance.IsDynamicColorWriteMaskSupported(),
                             instance.IsAttachmentFeedbackLoopLayoutSupported(),
                             [&](auto&& command) { scheduler.Record(std::move(command)); });
    dynamic_state.settled = tracked;
    if (tracked) {
        dynamic_regs_changed = viewport_regs_changed = false;
        dynamic_inputs = inputs;
    }
}

void Rasterizer::UpdateViewportScissorState() const {
    const auto& regs = Regs();

    const auto combined_scissor_value_tl = [](s16 scr, s16 win, s16 gen, s16 win_offset) {
        return std::max({scr, s16(win + win_offset), s16(gen + win_offset)});
    };
    const auto combined_scissor_value_br = [](s16 scr, s16 win, s16 gen, s16 win_offset) {
        return std::min({scr, s16(win + win_offset), s16(gen + win_offset)});
    };
    const bool enable_offset = !regs.window_scissor.window_offset_disable;

    AmdGpu::Scissor scsr{};
    scsr.top_left_x = combined_scissor_value_tl(
        regs.screen_scissor.top_left_x, s16(regs.window_scissor.top_left_x),
        s16(regs.generic_scissor.top_left_x),
        enable_offset ? regs.window_offset.window_x_offset : 0);
    scsr.top_left_y = combined_scissor_value_tl(
        regs.screen_scissor.top_left_y, s16(regs.window_scissor.top_left_y),
        s16(regs.generic_scissor.top_left_y),
        enable_offset ? regs.window_offset.window_y_offset : 0);
    scsr.bottom_right_x = combined_scissor_value_br(
        regs.screen_scissor.bottom_right_x, regs.window_scissor.bottom_right_x,
        regs.generic_scissor.bottom_right_x,
        enable_offset ? regs.window_offset.window_x_offset : 0);
    scsr.bottom_right_y = combined_scissor_value_br(
        regs.screen_scissor.bottom_right_y, regs.window_scissor.bottom_right_y,
        regs.generic_scissor.bottom_right_y,
        enable_offset ? regs.window_offset.window_y_offset : 0);

    boost::container::static_vector<vk::Viewport, AmdGpu::NUM_VIEWPORTS> viewports;
    boost::container::static_vector<vk::Rect2D, AmdGpu::NUM_VIEWPORTS> scissors;

    if (regs.polygon_control.enable_window_offset &&
        (regs.window_offset.window_x_offset != 0 || regs.window_offset.window_y_offset != 0)) {
        LOG_ERROR(Render_Vulkan,
                  "PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE support is not yet implemented.");
    }

    const auto& vp_ctl = regs.viewport_control;
    for (u32 i = 0; i < AmdGpu::NUM_VIEWPORTS; i++) {
        const auto& vp = regs.viewports[i];
        const auto& vp_d = regs.viewport_depths[i];
        if (vp.xscale == 0) {
            continue;
        }

        const auto zoffset = vp_ctl.zoffset_enable ? vp.zoffset : 0.f;
        const auto zscale = vp_ctl.zscale_enable ? vp.zscale : 1.f;

        vk::Viewport viewport{};

        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_pipeline_graphics.c#L688-689
        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_cmd_buffer.c#L3103-3109
        // When the clip space is ranged [-1...1], the zoffset is centered.
        // By reversing the above viewport calculations, we get the following:
        if (regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW) {
            viewport.minDepth = zoffset - zscale;
            viewport.maxDepth = zoffset + zscale;
        } else {
            viewport.minDepth = zoffset;
            viewport.maxDepth = zoffset + zscale;
        }

        if (!instance.IsDepthRangeUnrestrictedSupported()) {
            // Unrestricted depth range not supported by device. Restrict to valid range.
            viewport.minDepth = std::max(viewport.minDepth, 0.f);
            viewport.maxDepth = std::min(viewport.maxDepth, 1.f);
        }

        if (regs.IsClipDisabled()) {
            // In case if clipping is disabled we patch the shader to convert vertex position
            // from screen space coordinates to NDC by defining a render space as full hardware
            // window range [0..16383, 0..16383] and setting the viewport to its size.
            viewport.x = 0.f;
            viewport.y = 0.f;
            viewport.width = float(std::min<u32>(instance.GetMaxViewportWidth(), 16_KB));
            viewport.height = float(std::min<u32>(instance.GetMaxViewportHeight(), 16_KB));
        } else {
            const auto xoffset = vp_ctl.xoffset_enable ? vp.xoffset : 0.f;
            const auto xscale = vp_ctl.xscale_enable ? vp.xscale : 1.f;
            const auto yoffset = vp_ctl.yoffset_enable ? vp.yoffset : 0.f;
            const auto yscale = vp_ctl.yscale_enable ? vp.yscale : 1.f;

            // spartanport: sub-pixel jitter of scene geometry for the temporal upscaler; the same
            // shift as jittering the projection.
            viewport.x = (xoffset - xscale) * target_scale[0] + draw_jitter[0];
            viewport.y = (yoffset - yscale) * target_scale[1] + draw_jitter[1];
            viewport.width = xscale * 2.0f * target_scale[0];
            viewport.height = yscale * 2.0f * target_scale[1];
        }

        viewports.push_back(viewport);

        auto vp_scsr = scsr;
        if (regs.mode_control.vport_scissor_enable) {
            vp_scsr.top_left_x =
                std::max(vp_scsr.top_left_x, s16(regs.viewport_scissors[i].top_left_x));
            vp_scsr.top_left_y =
                std::max(vp_scsr.top_left_y, s16(regs.viewport_scissors[i].top_left_y));
            vp_scsr.bottom_right_x = std::min(AmdGpu::Scissor::Clamp(vp_scsr.bottom_right_x),
                                              regs.viewport_scissors[i].bottom_right_x);
            vp_scsr.bottom_right_y = std::min(AmdGpu::Scissor::Clamp(vp_scsr.bottom_right_y),
                                              regs.viewport_scissors[i].bottom_right_y);
        }
        if (target_scale[0] != 1.0f || target_scale[1] != 1.0f) {
            const auto scale = [](s32 v, float f) { return s32(std::lround(float(v) * f)); };
            const s32 x0 = scale(vp_scsr.top_left_x, target_scale[0]);
            const s32 y0 = scale(vp_scsr.top_left_y, target_scale[1]);
            const s32 x1 = scale(vp_scsr.top_left_x + s32(vp_scsr.GetWidth()), target_scale[0]);
            const s32 y1 = scale(vp_scsr.top_left_y + s32(vp_scsr.GetHeight()), target_scale[1]);
            scissors.push_back({
                .offset = {x0, y0},
                .extent = {u32(std::max(x1 - x0, 0)), u32(std::max(y1 - y0, 0))},
            });
        } else {
            scissors.push_back({
                .offset = {vp_scsr.top_left_x, vp_scsr.top_left_y},
                .extent = {vp_scsr.GetWidth(), vp_scsr.GetHeight()},
            });
        }
    }

    if (viewports.empty()) {
        // Vulkan requires providing at least one viewport.
        constexpr vk::Viewport empty_viewport = {
            .x = -1.0f,
            .y = -1.0f,
            .width = 1.0f,
            .height = 1.0f,
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        constexpr vk::Rect2D empty_scissor = {
            .offset = {0, 0},
            .extent = {1, 1},
        };
        viewports.push_back(empty_viewport);
        scissors.push_back(empty_scissor);
    }

    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetViewports(viewports);
    dynamic_state.SetScissors(scissors);
}

vk::Pipeline Rasterizer::SquarePass(const GraphicsPipeline& pipeline) const {
    const vk::Pipeline square = pipeline.SquarePassHandle();
    static const bool enabled = [] {
        const char* env = std::getenv("SPARTAN_SQUARE_PASS");
        return !env || env[0] != '0';
    }();
    if (!square || !enabled) [[likely]] {
        return {};
    }
    // MIN(s * s, d * d) = MIN(s, d)^2: the second draw needs the first one's coverage, which a
    // depth or stencil write would change.
    const auto& regs = Regs();
    const bool depth_write = regs.depth_control.depth_enable &&
                             regs.depth_control.depth_write_enable && regs.depth_buffer.DepthValid();
    if (depth_write || regs.depth_control.stencil_enable) {
        static bool warned = false;
        if (!std::exchange(warned, true)) {
            LOG_WARNING(Render_Vulkan, "Scaled MIN/MAX blend not squared: the draw writes depth "
                                       "or stencil");
        }
        return {};
    }
    return square;
}

void Rasterizer::UpdateDepthStencilState() const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto depth_stencil = GetEffectiveDepthStencilState(regs);
    const bool depth_test_enabled = depth_stencil.depth_test_enable;
    dynamic_state.SetDepthTestEnabled(depth_test_enabled);
    dynamic_state.SetDepthWriteEnabled(depth_stencil.depth_write_enable &&
                                       !regs.depth_render_control.depth_clear_enable);
    if (depth_test_enabled) {
        dynamic_state.SetDepthCompareOp(LiverpoolToVK::CompareOp(regs.depth_control.depth_func));
    }

    const bool depth_bounds_test_enabled = depth_stencil.depth_bounds_enable;
    dynamic_state.SetDepthBoundsTestEnabled(depth_bounds_test_enabled);
    if (depth_bounds_test_enabled) {
        dynamic_state.SetDepthBounds(regs.depth_bounds_min, regs.depth_bounds_max);
    }

    const auto depth_bias_enabled = regs.polygon_control.NeedsBias();
    dynamic_state.SetDepthBiasEnabled(depth_bias_enabled);
    if (depth_bias_enabled) {
        const bool front = regs.polygon_control.enable_polygon_offset_front;
        // spartanport: SPARTAN_LIGHTING_TEST=bias passes the slope scale as the guest gives it.
        const float slope = front ? regs.poly_offset.front_scale : regs.poly_offset.back_scale;
        dynamic_state.SetDepthBias(
            front ? regs.poly_offset.front_offset : regs.poly_offset.back_offset,
            regs.poly_offset.depth_bias, LightingTest::Current().bias ? slope : slope / 16.f);
    }

    const bool stencil_test_enabled = depth_stencil.stencil_test_enable;
    dynamic_state.SetStencilTestEnabled(stencil_test_enabled);
    if (stencil_test_enabled) {
        const StencilOps front_ops{
            .fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_front),
            .pass_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_front),
            .depth_fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_front),
            .compare_op = LiverpoolToVK::CompareOp(regs.depth_control.stencil_ref_func),
        };
        const StencilOps back_ops = regs.depth_control.backface_enable ? StencilOps{
            .fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_back),
            .pass_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_back),
            .depth_fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_back),
            .compare_op = LiverpoolToVK::CompareOp(regs.depth_control.stencil_bf_func),
        } : front_ops;
        dynamic_state.SetStencilOps(front_ops, back_ops);

        const bool stencil_clear = regs.depth_render_control.stencil_clear_enable;
        const auto front = regs.stencil_ref_front;
        const auto back =
            regs.depth_control.backface_enable ? regs.stencil_ref_back : regs.stencil_ref_front;
        // GCN REPLACE_OP writes DB_STENCILREFMASK.STENCILOPVAL, so a face whose stencil ops
        // include ReplaceOp takes its Vulkan reference from op_val.
        const auto& sc = regs.stencil_control;
        const auto uses_op_val = [](AmdGpu::StencilFunc fail, AmdGpu::StencilFunc zpass,
                                    AmdGpu::StencilFunc zfail) {
            return fail == AmdGpu::StencilFunc::ReplaceOp ||
                   zpass == AmdGpu::StencilFunc::ReplaceOp ||
                   zfail == AmdGpu::StencilFunc::ReplaceOp;
        };
        const bool front_op =
            uses_op_val(sc.stencil_fail_front, sc.stencil_zpass_front, sc.stencil_zfail_front);
        const bool back_op =
            regs.depth_control.backface_enable
                ? uses_op_val(sc.stencil_fail_back, sc.stencil_zpass_back, sc.stencil_zfail_back)
                : front_op;
        const auto ref_conflict = [](AmdGpu::CompareFunc func, const AmdGpu::StencilRefMask& ref) {
            return func != AmdGpu::CompareFunc::Always && func != AmdGpu::CompareFunc::Never &&
                   ref.stencil_test_val != ref.stencil_op_val;
        };
        if ((front_op && ref_conflict(regs.depth_control.stencil_ref_func, front)) ||
            (back_op && regs.depth_control.backface_enable &&
             ref_conflict(regs.depth_control.stencil_bf_func, back))) {
            LOG_WARNING(Render_Vulkan, "Stencil test requires test_val while ReplaceOp requires "
                                       "op_val; the stencil test will use op_val");
        }
        dynamic_state.SetStencilReferences(front_op ? front.stencil_op_val : front.stencil_test_val,
                                           back_op ? back.stencil_op_val : back.stencil_test_val);
        dynamic_state.SetStencilWriteMasks(!stencil_clear ? front.stencil_write_mask : 0U,
                                           !stencil_clear ? back.stencil_write_mask : 0U);
        dynamic_state.SetStencilCompareMasks(front.stencil_mask, back.stencil_mask);
    }
}

void Rasterizer::UpdatePrimitiveState(const bool is_indexed) const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto is_list_topology = [](const AmdGpu::PrimitiveType type) {
        const auto topology = LiverpoolToVK::PrimitiveType(type);
        return topology == vk::PrimitiveTopology::ePointList ||
               topology == vk::PrimitiveTopology::eLineList ||
               topology == vk::PrimitiveTopology::eTriangleList ||
               topology == vk::PrimitiveTopology::eLineListWithAdjacency ||
               topology == vk::PrimitiveTopology::eTriangleListWithAdjacency;
    };
    const auto is_patch_list_topology = [](const AmdGpu::PrimitiveType type) {
        // Quad and rect lists are emulated using tessellation.
        return type == AmdGpu::PrimitiveType::PatchPrimitive ||
               type == AmdGpu::PrimitiveType::QuadList || type == AmdGpu::PrimitiveType::RectList;
    };

    const auto prim_restart =
        (regs.enable_primitive_restart & 1) != 0 &&
        (instance.IsListRestartSupported() || !is_list_topology(regs.primitive_type)) &&
        (instance.IsPatchListRestartSupported() || !is_patch_list_topology(regs.primitive_type));
    ASSERT_MSG(!is_indexed || !prim_restart || regs.primitive_restart_index == 0xFFFF ||
                   regs.primitive_restart_index == 0xFFFFFFFF,
               "Primitive restart index other than -1 is not supported yet");

    const auto cull_mode = LiverpoolToVK::IsPrimitiveCulled(regs.primitive_type)
                               ? LiverpoolToVK::CullMode(regs.polygon_control.CullingMode())
                               : vk::CullModeFlagBits::eNone;
    const auto front_face = LiverpoolToVK::FrontFace(regs.polygon_control.front_face);

    dynamic_state.SetPrimitiveRestartEnabled(prim_restart);
    dynamic_state.SetRasterizerDiscardEnabled(regs.clipper_control.dx_rasterization_kill);
    dynamic_state.SetCullMode(cull_mode);
    dynamic_state.SetFrontFace(front_face);
}

void Rasterizer::UpdateRasterizationState() const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetLineWidth(regs.line_control.Width());
}

void Rasterizer::UpdateColorBlendingState(const GraphicsPipeline* pipeline) const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetBlendConstants(regs.blend_constants);
    dynamic_state.SetColorWriteMasks(pipeline->GetGraphicsKey().write_masks);
    dynamic_state.SetAttachmentFeedbackLoopEnabled(attachment_feedback_loop);
}

void Rasterizer::ScopeMarkerBegin(const std::string_view& str, bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopeMarkerEnd(bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.endDebugUtilsLabelEXT();
}

void Rasterizer::ScopedMarkerInsert(const std::string_view& str, bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                         bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
        .color = std::array<f32, 4>(
            {(f32)((color >> 16) & 0xff) / 255.0f, (f32)((color >> 8) & 0xff) / 255.0f,
             (f32)(color & 0xff) / 255.0f, (f32)((color >> 24) & 0xff) / 255.0f})});
}

std::thread::id Rasterizer::GetGpuCommandProcessorThread() {
    return liverpool->GetGpuCommandProcessorThread();
}

#if defined(__linux__) || defined(_WIN32)
u32 Rasterizer::GetGpuCommandProcessorThreadId() {
    return liverpool->GetGpuCommandProcessorThreadId();
}
#endif

} // namespace Vulkan

namespace Vulkan {

void Rasterizer::MarkPass(const GraphicsPipeline* pipeline, const RenderState& state) {
    auto* profiler = GpuProfiler::Get();
    if (!profiler || !scheduler.WillBeginRendering(state)) {
        return;
    }
    const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    std::array<u64, AmdGpu::NUM_COLOR_BUFFERS + 6> parts{};
    parts[0] = state.width | u64(state.height) << 32;
    parts[1] = vs.pgm_hash;
    parts[2] = ps ? ps->pgm_hash : 0;
    parts[3] = db_desc.first ? u64(texture_cache.GetImage(db_desc.first).info.pixel_format) : 0;
    for (u32 cb = 0; cb < state.num_color_attachments && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        parts[4 + cb] = cb_descs[cb].first
                            ? u64(texture_cache.GetImage(cb_descs[cb].first).info.pixel_format) + 1
                            : 0;
    }
    const u64 key = XXH3_64bits(parts.data(), sizeof(parts));
    profiler->Mark(key, [&] {
        std::string targets;
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            targets += cb_descs[cb].first
                           ? vk::to_string(texture_cache.GetImage(cb_descs[cb].first).info.pixel_format)
                           : std::string{"-"};
            targets += ' ';
        }
        return fmt::format("pass {}x{} [{}] depth {} vs {:016x} ps {:016x}", state.width,
                           state.height, targets,
                           db_desc.first ? vk::to_string(
                                               texture_cache.GetImage(db_desc.first).info.pixel_format)
                                         : std::string{"-"},
                           vs.pgm_hash, ps ? ps->pgm_hash : 0);
    });
}

// Every SpartanRenderer::Window frames: which renderer drew them (overlay, F1 menu and log).
static void NoteRenderer(bool pipelined) {
    using namespace SpartanRenderer;
    static u64 seen_draws = 0, seen_native = 0;
    const u64 draws = SpartanStats::draws.load(std::memory_order_relaxed) +
                      SpartanStats::indirect_draws.load(std::memory_order_relaxed);
    const u64 native = SpartanStats::coverage.draws_native.load(std::memory_order_relaxed);
    const State now = state.load(std::memory_order_relaxed);
    const State next = Next(now, draws - seen_draws, native - seen_native);
    seen_draws = draws;
    seen_native = native;
    if (next == now) {
        return;
    }
    refusal = pipelined ? nullptr : "it needs the two-stage GPU pipeline";
    state = next;
    std::printf("Renderer in use: %s%s%s\n", next == State::Native ? "native" : "emulated",
                next == State::Emulated && Wanted() ? ", native asked for but " : "",
                next == State::Emulated && Wanted() ? Refusal() : "");
}

void Rasterizer::NoteFrameStart() {
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->BeginFrame();
    }
    const u64 frame = SpartanStats::gpu_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    if (frame % SpartanRenderer::Window == 0) {
        NoteRenderer(UseDrawPipe());
    }
    // SPARTAN_BUFFER_STATS=1: how many earlier frames the GPU has not finished when the GPU thread
    // starts a frame — the lag that decides whether guest memory can be read in place.
    static const bool stats = [] {
        const char* value = std::getenv("SPARTAN_BUFFER_STATS");
        return value && value[0] == '1';
    }();
    if (!stats) {
        return;
    }
    static std::array<u64, 16> frame_ticks{};
    static std::array<u64, 17> lag_histogram{};
    u32 lag = 0;
    for (u32 back = 1; back < frame_ticks.size() && back < frame; ++back) {
        const u64 tick = frame_ticks[(frame - back) % frame_ticks.size()];
        if (tick && !scheduler.IsFree(tick)) {
            lag = back;
        }
    }
    ++lag_histogram[lag];
    frame_ticks[frame % frame_ticks.size()] = scheduler.CurrentTick();
    if (frame % 600 == 0) {
        std::printf("GPU lag at frame start (frames not finished: count):");
        for (u32 i = 0; i < lag_histogram.size(); ++i) {
            if (lag_histogram[i]) {
                std::printf(" %u:%llu", i, static_cast<unsigned long long>(lag_histogram[i]));
            }
        }
        std::printf("\n");
        lag_histogram = {};
    }
}

} // namespace Vulkan
