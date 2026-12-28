// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <mutex>
#include <optional>
#include "common/recursive_lock.h"
#include "common/shared_first_mutex.h"
#include "spartanport_motion_blur.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_bind_helper.h"
#include "video_core/renderer_vulkan/vk_camera_motion.h"
#include "spartanport_native_queue.h"
namespace SpartanArena {
struct Copy;
}
namespace Native {
class Renderer;
}
#include "video_core/renderer_vulkan/vk_constant_ring.h"
#include "video_core/renderer_vulkan/vk_scene_resolution.h"
#include "video_core/renderer_vulkan/vk_object_motion.h"
#include "video_core/renderer_vulkan/vk_draw_pipe.h"
#include "video_core/renderer_vulkan/vk_draw_prep.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {

class GraphicsPipeline;
class Runtime;

class Rasterizer {
    /// spartanport: the parts every draw resolver shares (parallel recording,
    /// docs/plans/2026-11-parallel-recording-spec.md); the members below refer to them.
    struct Owned;
    std::unique_ptr<Owned> owned;

public:
    explicit Rasterizer(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                        AmdGpu::Liverpool* liverpool);
    /// spartanport: a draw resolver sharing `owner`'s caches and state (parallel recording).
    struct ResolverTag {};
    Rasterizer(Rasterizer& owner, ResolverTag);
    ~Rasterizer();

    [[nodiscard]] Runtime& GetRuntime() noexcept {
        return runtime;
    }

    [[nodiscard]] VideoCore::BufferCache& GetBufferCache() noexcept {
        return buffer_cache;
    }

    [[nodiscard]] TemporalUpscaler& GetUpscaler() noexcept {
        return *upscaler;
    }

    /// spartanport: reduced scene proxies and native-HDR float scene targets (the presenter samples them).
    [[nodiscard]] SceneTargets& GetSceneTargets() noexcept {
        return *scene_targets;
    }

    [[nodiscard]] VideoCore::TextureCache& GetTextureCache() noexcept {
        return texture_cache;
    }

    void Draw(bool is_indexed, u32 index_offset = 0, const PreparedDraw* prepared = nullptr);

    /// spartanport: draw preparation workers (vk_draw_prep.h), fed and consumed by Liverpool.
    DrawPreparation& GetDrawPreparation() {
        return *draw_prep;
    }
    /// spartanport: stage A, at a submission's start: the arena copy its native draws bind from
    /// (spartanport_arena.h), null for none.
    void SetArenaCopy(const SpartanArena::Copy* copy) {
        arena_copy = copy;
    }
    void DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 size, u32 max_count,
                      VAddr count_address, u16 vertex_sgpr_offset, u16 instance_sgpr_offset);

    void DispatchDirect();
    void DispatchIndirect(VAddr address, u32 offset, u32 size);

    void ScopeMarker(fmt::string_view fmt, fmt::format_args args, auto&& func) {
        if (host_markers_enabled) {
            ScopeMarkerBegin(fmt::vformat(fmt, args));
            func();
            ScopeMarkerEnd();
        } else {
            func();
        }
    }

    /// spartanport: stage A, a native draw's NOP markers (spartanport_native_queue.h); the draws
    /// between them belong to the native pass of `entry`.
    void BeginNativeDraw(const SpartanNativeRect& entry) {
        native_entry = entry;
        native_active = true;
    }
    void EndNativeDraw();
    /// Path B: an engine mesh call of a native kind (SPARTAN_NMESH markers): its draws take the
    /// kind and the bone palette from the engine instead of from the shader hashes and the V#s.
    void BeginEngineMesh(const std::optional<SpartanNativeRect>& entry) {
        engine_mesh = entry;
    }
    void EndEngineMesh() {
        engine_mesh.reset();
    }

    void ScopeMarkerBegin(const std::string_view& str, bool from_guest = false);
    void ScopeMarkerEnd(bool from_guest = false);
    void ScopedMarkerInsert(const std::string_view& str, bool from_guest = false);
    void ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                 bool from_guest = false);

    void FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds);
    void CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds);
    u32 ReadDataFromGds(u32 gsd_offset);
    bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks = false);
    /// GPU thread, before a write the guest can observe (see Scheduler::WaitHostCopies).
    void WaitHostCopies() {
        DrainDrawPipe();
        scheduler.WaitHostCopies();
    }

    /// spartanport: GPU command thread: waits until the draw recording thread has recorded every
    /// draw handed to it (vk_draw_pipe.h); no-op on other threads.
    /// `line`/`function`: the caller, for the statistics of where stage A waits.
    void DrainDrawPipe(u32 reason = DrawPipe::ReasonRasterizer, u32 line = __builtin_LINE(),
                       const char* function = __builtin_FUNCTION());
    /// Runs `task(rasterizer, copy of data)` in order with the draws: on the draw recording
    /// thread while the draw pipeline is in use (PipelinedTasks), else here after a drain.
    using OrderedTask = void (*)(Rasterizer& rasterizer, const u8* data);
    /// Returns true when the task was handed to the recording thread (not run yet).
    bool RunInOrder(OrderedTask task, const void* data, u32 size,
                    u64 toggle = SpartanToggle::PipelinedTasks);
    /// Any thread: queues the flip of a guest buffer. It runs in order with the draws queued so far,
    /// or as soon as the guest's last ended frame is recorded: behind the next frame's draws its
    /// wait for the GPU would hold them recorded but not submitted.
    void QueueFlip(std::function<void()> flip);
    /// The recording thread waits for the GPU's `tick` before the next draw or dispatch it records
    /// (Presenter::PrepareFrame, on that thread or on the GPU command thread with nothing queued).
    /// False: the caller waits.
    bool DeferFrameWait(u64 tick);
    /// Stage A: the draw pipe position after the last handed-over packet, and whether the
    /// recording thread has run everything before a position.
    [[nodiscard]] u64 DrawPipeHead() const {
        return draw_pipe ? draw_pipe->Head() : 0;
    }
    [[nodiscard]] bool DrawPipeReached(u64 position) const {
        return !draw_pipe || draw_pipe->Reached(position);
    }
    /// Stage A: no draws waiting for the recording thread.
    [[nodiscard]] bool DrawPipeIdle() const {
        return !draw_pipe || draw_pipe->Idle();
    }
    /// Stage A, end of a submission: its prepared draws stay alive until the recording thread
    /// has recorded them (instead of a drain).
    void RetireSubmission();
    /// Stage A: guest memory the recording thread will write for work handed to it (storage
    /// buffers, DMA, WriteData, fences); constants overlapping it are bound there, not copied here.
    void NotePendingGpuWrite(VAddr address, u64 size);
    /// Before a guest-visible write: fences deferred earlier are written first.
    void WaitDeferredSignals() {
        scheduler.WaitDeferredSignals();
    }
    /// Runs `signal` after the guest memory copies issued so far, without waiting here.
    void SignalAfterHostCopies(std::function<void()> signal) {
        scheduler.SignalAfterHostCopies(std::move(signal));
    }
    /// The GPU command thread or the draw recording thread (fault handling runs inline there).
    bool IsGpuSideThread() const;
    bool IsGpuSideThreadId(u32 tid) const;
    /// A guest write hit a protected page.
    bool OnWriteFault(VAddr addr, bool assume_locks);
    bool ReadMemory(VAddr addr, u64 size, bool assume_locks = false);
    void ProcessDownloadImages();
    bool IsMapped(VAddr addr, u64 size);
    void MapMemory(VAddr addr, u64 size);
    void RegisterMemory(VAddr addr, u64 size);
    void UnmapMemory(VAddr addr, u64 size);

    u64 Flush();
    void Finish();
    void OnSubmit();

    PipelineCache& GetPipelineCache() {
        return pipeline_cache;
    }
    /// SPARTAN_FRAME_STATS: the emulated draws of the last `frames` frames by reason (next to the
    /// native coverage line).
    static void ReportEmulatedDraws(u32 frames);

    template <typename Func>
    void ForEachMappedRangeInRange(VAddr addr, u64 size, Func&& func) {
        const auto range = boost::icl::interval_set<VAddr>::interval_type::right_open(addr, addr + size);
        Common::RecursiveSharedLock lock{mapped_ranges_mutex};
        for (const auto& mapped_range : (mapped_ranges & range)) {
            func(mapped_range);
        }
    }

    std::thread::id GetGpuCommandProcessorThread();
#if defined(__linux__) || defined(_WIN32)
    u32 GetGpuCommandProcessorThreadId();
#endif

private:
    bool DrawNativeRect();
    /// spartanport: the depth pre-pass drawn natively (docs/plans, 9.2, N2). Stage A recognizes
    /// it; stage B records it with the pass's render state taken from `render_state`.
    /// 0: not a native depth draw; 1: pre-pass pair A; 2: rigid shadow pass (pair a80c854a).
    /// `engine_kind`: the kind the engine hook found (path B); 0 when the bound shaders differ from it.
    u32 NativeDepthKind(u32 engine_kind = 0);
    /// The two recording stages run at the same time: what stage A writes per draw (this group) or only
    /// reads (`motion_blur_rule`, `pipe_synced`, `pending_writes` and what follows each) is kept on
    /// other cache lines than what stage B writes per draw (alignas(64) in this class).
    alignas(64) std::optional<SpartanNativeRect> engine_mesh;
    /// SPARTAN_FRAME_STATS: why the draw being posted stays emulated (into its packet, static strings).
    const char* post_where = nullptr;
    const char* post_why = nullptr;
    u64 ProgramHash(const AmdGpu::ShaderProgram& program);
    struct NativeMesh;
    /// `bones`: a palette or bone matrices, whose recent copies are kept apart from the constants'.
    bool CopyNativeConstants(const AmdGpu::Buffer& sharp, u32& offset, u32& size, vk::Buffer& buffer,
                             bool bones = false);
    /// `bytes` at `address`, all of them mapped (path B's bone palette); the V# one clamps its size.
    /// `what`: the copy's name in the readback report (SPARTAN_FRAME_STATS).
    bool CopyNativeConstants(VAddr address, u64 bytes, u32& offset, u32& size, vk::Buffer& buffer,
                             bool bones, const char* what = "constant buffer copied into the ring");
    /// spartanport: [address, address + bytes) in the current arena copy: its mirror buffer and
    /// offset (at the GPU's alignment), or false.
    bool ArenaMirror(VAddr address, u64 bytes, vk::Buffer& buffer, u32& offset) const;
    /// spartanport: the CPU bytes behind a native binding: the arena mirror's when `buffer` is it.
    const u8* MirrorBytes(vk::Buffer buffer, u32 offset) const;
    alignas(64) const SpartanArena::Copy* arena_copy = nullptr;
    /// spartanport: a native mesh's vertex or index range from the buffer cache, reused while
    /// its pages stay unchanged by the CPU (no lookup, no sync on a hit).
    std::pair<const VideoCore::Buffer*, u64> ObtainMeshRange(VAddr address, u32 size);
    /// spartanport (frame capture, diagnosis): the arena's copy of a mesh range against the guest's.
    void VerifyMeshRange(const VideoCore::Buffer* buffer, u64 offset, VAddr address, u32 size);
    struct MeshRange {
        VAddr address;
        u32 size;
        const VideoCore::Buffer* buffer;
        u64 offset;
    };
    std::unordered_map<u64, MeshRange> mesh_ranges; // this resolver's own: no lock
    /// `prepared`: an unmarked draw's prepared resources, for its fallback to DrawRecord.
    void DrawNativeMesh(const GraphicsPipeline* render_state, u32 index_offset,
                        const NativeMesh& rings, const PreparedDraw* prepared = nullptr);
    /// Stage A: whether a material pipeline only uses what the native material draw binds
    /// (read-only buffers, sampled images without mip arrays, samplers; vertex and pixel stages).
    /// `depth_only`: a draw without color target is eligible too (SPARTAN_NATIVE_FULLSCREEN/INDEXED).
    bool MaterialEligible(const GraphicsPipeline& pipeline, bool depth_only = false,
                          const char** reason = nullptr);
    /// Stage B: the material draw's descriptors and push constants from the packet's stages.
    /// `unmarked`: buffers not in the constant ring come from the buffer cache (else a refusal).
    /// `prepared`: the draw's prepared resources, whose T#s and S#s need no second read.
    bool BindMaterial(const GraphicsPipeline& pipeline, bool unmarked, const PreparedDraw* prepared);
    /// Stage B, both native binders: `size` bytes at `address` of the stage's buffer `desc` from the
    /// buffer cache, as BindBuffers binds them; `slot`: the buffer's index among the stage's.
    void BindCachedBuffer(const Shader::BufferResource& desc, VAddr address, u64 size, u32 slot);
    /// Why the last BindMaterial or BindNativeCompute returned false (a static string).
    const char* bind_refusal = "";
    /// BindMaterial refused a sampled target or depth image: that depends on the draw's targets.
    bool bind_refused_sampled = false;
    /// SPARTAN_NATIVE_COMPUTE=1, stage B: a dispatch's descriptors and push constants bound
    /// directly (buffers from the ring or the buffer cache, images, samplers); false (with
    /// bind_refusal) leaves it to the emulation's binder.
    bool BindNativeCompute(const ComputePipeline& pipeline);
    /// Once per compute shader and group counts: what the dispatch reads and writes.
    void LogDispatch(const ComputePipeline& pipeline, bool indirect);
    /// Per native mesh kind, an emulated pipeline of that pass that only sets up its render pass.
    std::array<const GraphicsPipeline*, 7> native_ref{};
    /// Stage B: the last packet was a native pre-pass draw that left this pass open (`native_run`),
    /// and whether the packet now running follows it (`native_continues`): then the next native
    /// draw with the same pipeline and depth target skips the render pass setup.
    bool native_run = false, native_continues = false;
    /// Stage B: a native unmarked draw ran the display bookkeeping and the upscaler's hooks and
    /// then fell back to DrawRecord, which must not run them again (SPARTAN_NATIVE_FULLSCREEN,
    /// SPARTAN_NATIVE_INDEXED).
    bool draw_hooks_ran = false;
    /// SPARTAN_FRAME_STATS: why the draw DrawRecord records next is emulated (stage B, static strings).
    /// SPARTAN_STAGE_PROFILE: DrawRecord ran for the packet (the per-path profile).
    bool draw_recorded = false;
    const char* record_where = nullptr;
    const char* record_why = nullptr;
    RenderState native_run_state{};
    u64 native_run_pass = 0; ///< Scheduler::RenderingId of that pass
    const GraphicsPipeline* native_run_pipeline = nullptr;
    VAddr native_run_depth = 0;
    VAddr native_run_color = 0; ///< the velocity pass's color target
    std::array<VAddr, 8> native_run_colors_at{}; ///< a material run's color targets
    /// BindMaterial: an id per set of target addresses (color slots, then depth), so a texture set
    /// remembers the targets it was checked against. Two sets in one slot take turns with new ids.
    struct MaterialTargets {
        std::array<VAddr, 9> at{};
        u64 id = 0;
    };
    std::array<MaterialTargets, 64> material_targets{};
    u32 last_material_targets = 0;
    u64 material_target_ids = 0;
    u64 MaterialTargetsId(const std::array<VAddr, 8>& colors, VAddr depth);
    u32 native_run_scene_size = 0; ///< the reduced scene size the native run's pass began with
    bool native_run_material = false; ///< the native run's last draw was a material
    u32 native_run_colors = 0;
    std::array<vk::Format, 8> native_run_formats{};
    vk::Format native_run_depth_format{};
    u32 native_run_samples = 1;
    SpartanNativeRect native_entry{};
    bool native_active = false;
    /// SPARTAN_NATIVE_VERIFY: the target the emulation draws while the native draw went to a copy.
    struct NativeVerify {
        VideoCore::ImageId image;
        u64 uid;
        VideoCore::SubresourceRange range;
    };
    std::optional<NativeVerify> native_verify;
    /// SPARTAN_NATIVE_VERIFY=1, depth kinds: a native draw drawn into a scratch copy of the depth
    /// target, compared after the emulated draw that follows it (`armed` once that one runs).
    std::optional<NativeVerify> depth_verify;
    u32 depth_verify_kind = 0;
    std::array<u64, 2> depth_verify_shaders{}; ///< vertex and pixel shader of a checked color draw
    bool depth_verify_armed = false;
    void DepthVerifyFinish();
    std::unique_ptr<Native::Renderer> native_renderer;
    void PrepareRenderState(const GraphicsPipeline* pipeline);
    RenderState BeginRendering(const GraphicsPipeline* pipeline);
    RenderState BeginRenderingFull(const GraphicsPipeline* pipeline);
    void NoteSceneColorRead(u64 ps_hash);
    /// spartanport: a draw continuing the open render pass with the same inputs gets the same render
    /// state (RenderStateMemo); nothing can have broken the pass in between (barriers, copies and
    /// dispatches end it).
    struct BeginSignature {
        std::array<VideoCore::ImageId, AmdGpu::NUM_COLOR_BUFFERS + 1> ids{};
        std::array<VideoCore::ImageViewInfo, AmdGpu::NUM_COLOR_BUFFERS + 1> views{};
        u32 mrt_mask = 0;
        u32 num_samples = 0;
        std::array<u8, AmdGpu::NUM_COLOR_BUFFERS> color_samples{};
        bool motion = false;
        bool scene_started = false;
        bool raster_scaling = false;
        u64 upscaler_state = 0;
        u64 generation = 0;
        u32 depth_control = 0;
        bool depth_valid = false;
        bool stencil_valid = false;
        u32 hdr_targets = 0; ///< spartanport: the pipeline's native-HDR float targets (attachment formats)
        bool operator==(const BeginSignature&) const = default;
    };
    BeginSignature MakeBeginSignature(const GraphicsPipeline* pipeline) const;
    struct BeginMemo {
        bool valid = false;
        BeginSignature signature;
        RenderState state;
        u32 scene_size = 0;
        std::array<float, 2> target_scale{};
    } begin_memo;
    /// spartanport: native-HDR float scene targets (spartanport_hdr_targets.h, SceneTargets).
    /// hdr_draw_target is the image this draw renders into through its float proxy (sampled while
    /// drawn: a snapshot of the proxy); hdr_skip: the pipeline has a float attachment the image cannot
    /// have (the draw is dropped, logged).
    bool hdr_skip = false;
    VideoCore::ImageId hdr_draw_target{};
    /// spartanport: the size of the image this graphics draw renders into (the prerendered videos'
    /// upscaling, SceneTargets::VideoFrame); zero for compute and draws without a colour target.
    vk::Extent2D video_target_size{};
    u64 begin_memo_hits = 0, begin_memo_misses = 0;
    void Resolve();
    void DepthStencilCopy(bool is_depth, bool is_stencil);
    void EliminateFastClear();

    void UpdateDynamicState(const GraphicsPipeline* pipeline, bool is_indexed);
    void UpdateViewportScissorState() const;
    void UpdateDepthStencilState() const;
    /// spartanport: the squaring pipeline of a scaled MIN/MAX blend when this draw can use it.
    vk::Pipeline SquarePass(const GraphicsPipeline& pipeline) const;
    void UpdatePrimitiveState(bool is_indexed) const;
    void UpdateRasterizationState() const;
    void UpdateColorBlendingState(const GraphicsPipeline* pipeline) const;

    bool FilterDraw();
    bool FilterDrawPasses() const;
    /// True for a draw of the game's motion blur while the motion blur setting is off.
    bool MotionBlurSkipped(const GraphicsPipeline& pipeline);
    /// A draw's display pass and frame start bookkeeping (DrawRecord, native unmarked draws).
    void StartFrame(VideoCore::ImageId display);
    void NoteDisplayDraw();
    /// Everything of a direct draw after the pipeline selection (GPU thread or stage B).
    void DrawRecord(const GraphicsPipeline* pipeline, const PreparedDraw* used_prepared,
                    bool is_indexed, u32 index_offset);
    static bool DrawPipeWanted();
    bool UseDrawPipe() const;
    u64 frame_wait_tick = 0; ///< DeferFrameWait; the recording thread's while it has packets
    bool OnStageA() const;
    /// A native pre-pass draw's bones and constants, copied into the constant ring by stage A.
    struct NativeMesh {
        u32 bones_offset, bones_size;
        u32 constants_offset, constants_size;
        u32 kind; ///< NativeDepthKind, and 3: the shadow pass with bones
        u32 prev_bones_offset = 0, prev_bones_size = 0; ///< the velocity pass's previous bones
        std::array<u8, 16> locations{};
        u8 num_inputs = 0;
        s8 vertex_offset_sgpr = -1;
        /// The alpha-tested shadow pass: its pixel shader's texture and sampler, read on stage A.
        AmdGpu::Image alpha_tsharp{};
        AmdGpu::Sampler alpha_ssharp{};
        /// The alpha-tested pre-pass: the reference its pixel shader's buffer holds.
        float alpha_ref = 0.f;
        /// The arena mirror's buffer when the bytes are bound from it (null: the ring).
        vk::Buffer bones_buffer{}, constants_buffer{}, prev_bones_buffer{};
        /// The velocity pass: its vertex inputs as this draw's fetch shader reads them (checked on
        /// stage A, so stage B never drops a draw the emulation skipped), by input slot. Last: only
        /// the first `num_inputs` are written into the packet.
        std::array<AmdGpu::Buffer, 16> inputs{};
    };
    /// Arguments of an indirect draw: `args` holds `max_count` commands `stride` apart.
    struct IndirectDraw {
        VAddr args;
        VAddr count; ///< the draw count, or 0 for max_count draws
        u32 stride;
        u32 max_count;
    };
    /// Everything of an indirect draw after the pipeline selection (GPU thread or stage B).
    void DrawIndirectRecord(const GraphicsPipeline* pipeline, bool is_indexed,
                            const IndirectDraw& indirect);
    /// Everything of an indirect dispatch after the pipeline selection.
    void DispatchIndirectRecord(const ComputePipeline* pipeline, VAddr args, u32 size);
    /// Hands a draw (or, with `cs`, a dispatch) to the recording thread.
    /// `native`: a native pre-pass draw (DrawNativeMesh); `pipeline` then only sets up the render
    /// pass and no stage data goes with the packet.
    bool PostDraw(const Pipeline* pipeline, const PreparedDraw* used_prepared, bool is_indexed,
                  u32 index_offset, const AmdGpu::ComputeProgram* cs = nullptr,
                  const IndirectDraw* indirect = nullptr, const NativeMesh* native = nullptr);
    /// Everything of a direct dispatch after the pipeline selection (GPU thread or stage B).
    void DispatchRecord(const ComputePipeline* pipeline);
    /// The compute registers of the dispatch being recorded.
    const AmdGpu::ComputeProgram& CsRegs() const;
    static bool RunDrawPacket(void* rasterizer, const u8* packet, u32 size);
    /// Applies a packet's register blocks to `target`'s copy and points this thread's stage
    /// snapshots and `target`'s ring stages at its user data; returns the rest of the packet.
    static const u8* ParsePacket(Rasterizer& target, const u8* data);
    /// Stage B, parallel recording: records the held direct draws as one block (DrawPipe::Flush).
    static void FlushBlock(void* rasterizer);
    static void OnStreamBreak(void* rasterizer);
    struct RingBinding;
    struct RingMiss;
    /// `large`: buffers past the stream threshold are copied too (an engine material, unless
    /// SPARTAN_NATIVE_BONES=0). `misses`, if given (one per buffer resource): why each buffer
    /// stayed out of the ring.
    void CollectRingBindings(const Shader::Info& stage, const PreparedDraw* prepared,
                             boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>& out,
                             bool large = false, RingMiss* misses = nullptr);
    void PrintPipeStats();
    /// The registers of the draw being recorded: stage B's copy there, else Liverpool's.
    const AmdGpu::Regs& Regs() const;
    AmdGpu::CbDbExtent CbExtent(u32 index) const;
    AmdGpu::CbDbExtent DbExtent() const;

    void BindBuffers(const Shader::Info& stage, const PreparedStage* prepared,
                     Shader::Backend::Bindings& binding,
                     Shader::PushData& push_data, u32& write_index);
    /// `on_helper`: run by the texture binding helper; out-of-date images are not refreshed.
    void BindTextures(const Shader::Info& stage, const PreparedStage* prepared,
                      Shader::Backend::Bindings& binding, u32& write_index, bool& barrier,
                      bool on_helper = false);
    bool BindResources(const Pipeline* pipeline);
    void BindSamplers(const Shader::Info& stage, const PreparedStage* prepared,
                      Shader::Backend::Bindings& binding, u32& write_index);
    /// spartanport: a stage's resolved textures remembered by its prepared T# hashes
    /// (TextureSetMemo): a hit only redoes the per-draw effects (binding flags, transitions).
    struct TextureSetEntry {
        VideoCore::ImageId id{}; ///< after the depth redirect; null descriptor when invalid
        vk::ImageView view;
        const void* backing = nullptr;
        VideoCore::SubresourceRange range;
        bool proxy = false; ///< sampled from the scene proxy (view: SampleProxy on each use)
    };
    struct TextureSet {
        u64 key = 0;
        const Shader::Info* stage = nullptr;
        u64 generation = ~0ull;
        u64 scene_generation = 0; ///< SceneTargets::Generation of the proxy views
        u32 count = 0;
        static constexpr u32 MaxImages = 16; ///< larger sets are not memoized
        std::array<u64, MaxImages> hashes{};
        std::array<TextureSetEntry, MaxImages> entries{};
    };
    std::array<TextureSet, 32768> texture_sets{};
    u64 texture_set_hits = 0, texture_set_misses = 0;
    std::array<u64, 4> texture_set_why{}; ///< misses: other key, generation, image check, new
    /// Returns true when the stage's images were bound from the memo.
    bool BindTexturesFromSet(const Shader::Info& stage, const PreparedStage* prepared,
                             u32 first_image_idx, bool& barrier, TextureSet*& slot);
    /// The prepared sharps of `stage` in the current prepared draw, if they fit it.
    const PreparedStage* FindPreparedStage(const Shader::Info& stage) const;
    /// Whether the helper may bind textures for this pipeline at all (fixed descriptor layout,
    /// no storage writes that invalidate cached images).
    bool HelperEligible(const Pipeline* pipeline) const;
    /// Whether every texture of `stage` takes the memoized path without refreshing, creating or
    /// redirecting anything that records commands or touches the buffer cache.
    bool TexturesBindableOnHelper(const Shader::Info& stage, const PreparedStage* prepared);
    static void RunTextureTask(void* rasterizer);
    static void JoinBindHelper(void* rasterizer);

    /// Display pass: counts the frame (SpartanStats::gpu_frames) and, with SPARTAN_BUFFER_STATS, the lag.
    void NoteFrameStart();
    /// Without an upscaler: the display buffer of the last NoteFrameStart (HUD draws go there too).
    VAddr& last_display_buffer;
    /// SPARTAN_GPU_PROFILE: a timestamp where a render pass starts (vk_gpu_profiler.h).
    void MarkPass(const GraphicsPipeline* pipeline, const RenderState& state);
    void BindVertexBuffers(const GraphicsPipeline* pipeline,
                           const PreparedDraw* prepared = nullptr);
    void BindIndexBuffer(u32 index_offset = 0);
    /// spartanport: BindVertexBuffers/BindIndexBuffer in two halves: obtaining the buffers
    /// (vertex_binds, index_bind) and recording the binds.
    void ResolveVertexBuffers(const GraphicsPipeline* pipeline, const PreparedDraw* prepared);
    void EmitVertexBuffers();
    void ResolveIndexBuffer(u32 index_offset, bool resident = false);
    void EmitIndexBuffer();

    void ResetBindings(bool is_compute);

    bool IsComputeMetaClear(const Pipeline* pipeline);
    bool IsComputeImageCopy(const Pipeline* pipeline);
    bool IsComputeImageClear(const Pipeline* pipeline);

private:
    friend class VideoCore::BufferCache;

    const Instance& instance;
    Scheduler& scheduler;
    Runtime& runtime;
    VideoCore::PageManager& page_manager;
    VideoCore::BufferCache& buffer_cache;
    VideoCore::TextureCache& texture_cache;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    boost::icl::interval_set<VAddr>& mapped_ranges;
    Common::SharedFirstMutex& mapped_ranges_mutex;
    PipelineCache& pipeline_cache;
    std::unique_ptr<DrawPreparation>& draw_prep;
    std::unique_ptr<CameraMotion>& camera_motion; // spartanport: motion vectors (docs/upscaler.md)
    std::unique_ptr<SceneTargets>& scene_targets;
    bool& scene_started;
    VAddr& read_scene_color; ///< The lit scene image the resolve last read (NoteSceneColorRead).
    u32& display_skip_draws; ///< mid-scene display buffer draws not taken as a frame start
    u32& prepass_start_buffers; ///< display buffers since a frame started at its pre-pass
    std::unique_ptr<ObjectMotion>& object_motion;
    bool motion_draw = false;
    u64 motion_geometry{};    ///< vertex-stream identity of the current direct draw
    /// The draw's depth target takes the upscaler's jitter (the scene's, or SpartanPort's second one).
    bool JitteredDepth(VideoCore::ImageId depth);
    /// Sets draw_jitter for the draw being recorded (DrawRecord, DrawNativeMesh).
    void SetDrawJitter();
    /// The upscaler's per-draw hooks, after the draw's targets are prepared (DrawRecord, DrawNativeMesh).
    void UpscalerDrawHooks(const GraphicsPipeline* pipeline);
    bool gbuffer_draw = false;
    bool scan_camera = false;                    ///< depth pre-pass draw: look for the camera constants
    std::array<u32, 2> scan_size{};              ///< its depth size
    bool& in_display_pass; ///< the draws of one display pass count once
    /// SpartanPort: this draw's depth when it is a depth-only pass at the render size (the depth pre-pass).
    VideoCore::ImageId prepass_depth{};
    /// spartanport: the draws of the game's motion blur skipped when the setting is off
    /// (spartanport_motion_blur.h). Only touched by the thread that selects pipelines.
    alignas(64) SpartanMotionBlur::Rule& motion_blur_rule;
    std::unique_ptr<TemporalUpscaler>& upscaler; // spartanport: FSR (docs/upscaler.md)
    const bool host_markers_enabled;
    const bool guest_markers_enabled;
    alignas(64) std::array<float, 2> draw_jitter{}; ///< viewport offset of the current draw, pixels
    std::array<float, 2> target_scale{1.0f, 1.0f}; ///< pass drawn into the upscaler's output-size images

    using RenderTargetInfo = std::pair<VideoCore::ImageId, VideoCore::TextureCache::ImageDesc>;
    std::array<RenderTargetInfo, AmdGpu::NUM_COLOR_BUFFERS> cb_descs;
    std::pair<VideoCore::ImageId, VideoCore::TextureCache::ImageDesc> db_desc;
    boost::container::static_vector<vk::DescriptorImageInfo, Shader::NUM_IMAGES> image_infos;
    boost::container::static_vector<vk::DescriptorBufferInfo, Shader::NUM_BUFFERS> buffer_infos;
    boost::container::static_vector<VideoCore::ImageId, Shader::NUM_IMAGES> bound_images;
    /// spartanport diagnostics (SPARTAN_DIAG_IMAGES=1, draw pipe off): while a frame capture records, the
    /// color targets of a pass are written to files when the next pass or dispatch begins.
    void DiagPassBoundary(bool force);
    std::array<VAddr, 8> diag_addresses{};
    boost::container::static_vector<VideoCore::ImageId, 8> diag_targets;
    u32 diag_pass{};
    struct BoundBuffer {
        const VideoCore::Buffer* buffer;
        u64 offset;
        u32 size;
        bool is_written;
    };
    boost::container::static_vector<BoundBuffer, Shader::NUM_BUFFERS> bound_buffers;

    u32 set_write_index{};
    Pipeline::DescriptorWrites set_writes;
    Shader::PushData push_data;

    // spartanport: bindings point at their description instead of copying it (a hot spot): into
    // image_desc_cache for memoized lookups (pinned for the current BindTextures call), else
    // into image_desc_storage.
    using ImageBindingInfo = std::pair<VideoCore::ImageId, const VideoCore::TextureCache::ImageDesc*>;
    // spartanport: texture descriptions depend only on the T# and three resource flags; building
    // them (mip layout sizes) for every binding of every draw was a hot spot.
    struct ImageDescCacheEntry {
        std::array<u64, 4> sharp{};
        u32 flags = ~0u;
        VideoCore::TextureCache::ImageDesc desc;
        // Memoized FindImage for bindings without mip overrides (TextureBindingMemo).
        u64 found_generation = ~0ULL;
        VideoCore::ImageId found_id{};
        VideoCore::TextureCache::ImageDesc found_desc;
        u64 pinned = 0; ///< bind_epoch of the BindTextures call referencing found_desc
        u64 last_use = 0;
        // Memoized FindView for found_id (after the depth redirect): valid while the entry's
        // FindImage memo holds and the image keeps this backing (TextureViewMemo).
        VideoCore::TextureCache::ViewMemo view_memo;
    };
    std::array<ImageDescCacheEntry, 4096> image_desc_cache{};
    u64 desc_use_counter = 0;
    /// Entries replacing pinned cache slots during one BindTextures call.
    boost::container::static_vector<ImageDescCacheEntry, Shader::NUM_IMAGES> image_desc_overflow;
    boost::container::static_vector<VideoCore::TextureCache::ImageDesc, Shader::NUM_IMAGES * 2>
        image_desc_storage;
    u64 bind_epoch = 0;
    // spartanport: render/depth target lookups memoized by their raw register bytes while image
    // registrations are unchanged (the descriptions depend only on those registers).
    struct TargetMemo {
        std::array<u8, 256> key{};
        u32 key_size = 0;
        u64 generation = ~0ULL;
        VideoCore::ImageId image_id{};
        VideoCore::TextureCache::ImageDesc desc;
    };
    std::array<TargetMemo, 64> target_memo{};
    // spartanport: consecutive draws mostly keep their targets; the slot's description (cb_descs,
    // db_desc) is then still the right one and is neither looked up nor copied.
    struct LastTarget {
        std::array<u8, 256> key{};
        u32 key_size = 0;
        u64 generation = ~0ULL;
        VideoCore::ImageId image_id{};
    };
    std::array<LastTarget, AmdGpu::NUM_COLOR_BUFFERS + 1> last_targets{}; ///< CBs, then DB
    template <typename... Parts>
    VideoCore::ImageId FindTargetMemoized(VideoCore::TextureCache::ImageDesc& desc,
                                          LastTarget& last, auto&& make_desc,
                                          const Parts&... parts);
    /// The prepared draw whose pipeline the current Draw uses (its sharps are valid), or null.
    const PreparedDraw* bind_prepared = nullptr;
    /// `hash` is ImageDescHash(sharp, res), computed by a draw-preparation worker or here.
    ImageDescCacheEntry& CachedImageDescEntry(const AmdGpu::Image& sharp,
                                              const Shader::ImageResource& res, u64 hash);
    ImageDescCacheEntry& CachedImageDescEntry(const AmdGpu::Image& sharp,
                                              const Shader::ImageResource& res) {
        return CachedImageDescEntry(sharp, res, ImageDescHash(sharp, res));
    }
    const VideoCore::TextureCache::ImageDesc& CachedImageDesc(const AmdGpu::Image& sharp,
                                                              const Shader::ImageResource& res) {
        return CachedImageDescEntry(sharp, res).desc;
    }
    /// Stage B, both native binders: the image of a T#'s `entry`: the one it remembers from registry
    /// `generation`, else FindImage's (remembered when the registry stayed); marked found either way.
    VideoCore::ImageId FindImageMemoized(ImageDescCacheEntry& entry, u64 generation);
    boost::container::static_vector<ImageBindingInfo, Shader::NUM_IMAGES> image_bindings;
    struct VertexBinds {
        VertexInputs<vk::VertexInputAttributeDescription2EXT> attributes;
        VertexInputs<vk::VertexInputBindingDescription2EXT> bindings;
        VertexInputs<vk::Buffer> host_buffers;
        VertexInputs<vk::DeviceSize> host_offsets;
        VertexInputs<vk::DeviceSize> host_sizes;
        VertexInputs<vk::DeviceSize> host_strides;
        u32 num_buffers = 0;
    } vertex_binds;
    struct IndexBind {
        vk::Buffer handle;
        u64 offset;
        vk::IndexType type;
    } index_bind{};
    /// The direct draw whose vertex/index buffers BindResources may resolve early.
    struct DrawInputs {
        const GraphicsPipeline* pipeline;
        const PreparedDraw* prepared;
        u32 index_offset;
        bool is_indexed;
        bool pending;
        bool resolved;
    } draw_inputs{};
    // spartanport: textures of a draw bound on the helper thread while this thread binds buffers.
    static bool BindHelperWanted();
    BindHelper bind_helper{BindHelperWanted()};
    struct TextureTask {
        struct Stage {
            const Shader::Info* info;
            const PreparedStage* prepared;
            Shader::Backend::Bindings binding;
            u32 write_index;
        };
        std::array<Stage, Shader::MaxStageTypes> stages;
        u32 count = 0;
        u32 completed = 0; ///< stages the helper bound; the rest are bound after the join
        bool barrier = false;
    } texture_task;
    /// Draws whose textures the helper bound completely, partly or not at all (SPARTAN_FRAME_STATS).
    u64 helper_full = 0, helper_partial = 0, helper_serial = 0;
    /// The memoized cache entry of each image binding (FindImage memo taken), else null.
    boost::container::static_vector<ImageDescCacheEntry*, Shader::NUM_IMAGES> image_binding_entries;
    bool& fault_process_pending; ///< shared: OnSubmit processes what any resolver flagged
    bool attachment_feedback_loop{};
    bool needs_barrier{};
    // spartanport: two-stage draw pipeline (stage B state; the thread is the last member so it
    // stops first).
    static inline thread_local const AmdGpu::Regs* stage_regs = nullptr;
    static inline thread_local const AmdGpu::ComputeProgram* stage_cs = nullptr;
    AmdGpu::Regs pipe_regs{};
    /// The blocks of pipe_regs ParsePacket wrote since the last reset to the defaults (PostDraw marks
    /// all of them when it copies the whole file). Not kept by the block resolvers, whose copies
    /// ApplyRegBlocks writes too.
    AmdGpu::RegDirty pipe_regs_written;
    /// ParsePacket changed a register of pipe_regs that UpdateDynamicState reads, since it last did:
    /// one of the viewports and scissors, one of the rest.
    bool viewport_regs_changed = true, dynamic_regs_changed = true;
    /// What else the dynamic state came from the last time (the rest DynamicState holds itself).
    struct DynamicInputs {
        AmdGpu::PrimitiveType primitive_type{};
        bool is_indexed{};
        std::array<float, 2> target_scale{}, draw_jitter{};
    } dynamic_inputs;
    alignas(64) bool& pipe_synced;
    alignas(64) std::array<AmdGpu::CbDbExtent, AmdGpu::NUM_COLOR_BUFFERS> pipe_cb_extent{};
    AmdGpu::CbDbExtent pipe_db_extent{};
    /// Stage A: small read-only guest buffers copied into the constant ring for a packet.
    struct RingBinding {
        u32 index;  ///< buffer resource of the stage
        u32 size;
        u64 offset; ///< in the ring
        VAddr address;
    };
    /// Stage A: why a buffer resource of a stage stayed out of the ring (nullptr: it is in it).
    struct RingMiss {
        const char* why;
        VAddr address;
        u64 size;
        bool null_sharp; ///< a null V#: no bytes to copy, bound as a null descriptor
    };
    struct PendingWrite {
        VAddr begin;
        VAddr end;
        u64 position;
    };
    alignas(64) std::vector<PendingWrite>& pending_writes;
    VAddr& pending_min; ///< bounds of pending_writes
    VAddr& pending_max;
    u32& pending_checks;
    alignas(64) u64 proxy_samples = 0; ///< texture bindings that read a scene proxy (statistics)
    float sampler_lod_bias = 0.0f; ///< spartanport: extra bias of this draw's samplers
    u64 scene_depth_address = 0;   ///< spartanport: guest address of the scene's depth (God of War III)
    bool& scene_debug_frame; ///< SPARTAN_SCENE_DEBUG: this frame's passes are printed
    bool PendingWriteOverlaps(VAddr address, u64 size);
    /// Stage A: the prepared draw's V# check (TryPreparedPipeline) stays true until stage B records
    /// it: no queued write overlaps the V# table (toggle SharpsCheckedOnce).
    bool VertexTableSettled(const GraphicsPipeline& pipeline, const PreparedDraw& prepared);
    /// Stage B: set while recording a packet whose V#s stage A found settled.
    bool sharps_final = false;
    /// spartanport: parallel recording (ParallelBlocks): the resolver stage B records direct draws
    /// with, and the stream it records them into.
    std::unique_ptr<Rasterizer> resolver;
    RecordStream block_commands;
    BlockBarriers block_barriers;
    /// Held direct draw packets (in the draw pipe ring) of the block being collected.
    std::vector<std::pair<const u8*, u32>> block_packets;
    /// Draws per block (SPARTAN_BLOCK_DRAWS, default 32: City of Olympia 88.7 FPS against 86 with 64).
    static size_t BlockDraws() {
        static const size_t draws = [] {
            const char* env = std::getenv("SPARTAN_BLOCK_DRAWS");
            return env ? std::clamp<size_t>(std::strtoul(env, nullptr, 10), 8, 1024) : 32;
        }();
        return draws;
    }
    /// A thread with a second resolver that records the earlier of two blocks (P2).
    struct BlockWorker;
    std::vector<std::unique_ptr<BlockWorker>> workers;
    /// The blocks handed to workers since the last flush, in stream order.
    std::vector<BlockWorker*> block_group;
    /// The register blocks of `packets` applied to `regs`, in order.
    static void ApplyRegBlocks(std::span<const std::pair<const u8*, u32>> packets,
                               AmdGpu::Regs& regs);
    /// Resolvers running in parallel take this around the part of DrawRecord that touches the
    /// shared caches and state.
    static inline SpartanSpin::RecursiveLock resolve_lock;
    bool lock_resolve = false;
    /// Adds `image_id` to this draw's bound images and counts this draw as one of its users.
    VideoCore::ImageId BindImage(VideoCore::ImageId image_id);
    /// The resolve lock while resolvers run in parallel, else nothing.
    [[nodiscard]] std::unique_lock<SpartanSpin::RecursiveLock> SharedScope() const {
        return lock_resolve ? std::unique_lock{resolve_lock}
                            : std::unique_lock<SpartanSpin::RecursiveLock>{};
    }
    [[nodiscard]] static std::unique_lock<SpartanSpin::RecursiveLock> NoScope() {
        return {};
    }
    u64 blocks_parallel = 0, blocks_serial = 0, block_draws = 0;
    /// The register blocks of a packet applied to `regs` (a resolver that does not record it).
    static void ApplyRegBlocks(const u8* data, AmdGpu::Regs& regs);
    /// Records `packets` on `r` into `stream` with `barriers` (this thread's block mode).
    static void ResolveBlock(Rasterizer& r, std::span<const std::pair<const u8*, u32>> packets,
                             RecordStream& stream, BlockBarriers& barriers);
    /// Whether a held draw may go to a block (P2 limits: no upscaler, motion vectors, frame
    /// capture, GPU profiler or texture helper; not a display buffer draw).
    [[nodiscard]] bool BlockEligible() const;
    /// Stage B: the ring bindings of the stages of the packet being recorded.
    struct RingStage {
        const Shader::Info* info;
        const RingBinding* bindings;
        u32 count;
    };
    std::array<RingStage, Shader::MaxStageTypes> ring_stages{};
    u32 num_ring_stages = 0;
    const RingBinding* FindRingBinding(const Shader::Info& stage, u32 index) const {
        for (u32 i = 0; i < num_ring_stages; ++i) {
            if (ring_stages[i].info == &stage) {
                for (u32 j = 0; j < ring_stages[i].count; ++j) {
                    if (ring_stages[i].bindings[j].index == index) {
                        return &ring_stages[i].bindings[j];
                    }
                }
                return nullptr;
            }
        }
        return nullptr;
    }
    struct QueuedFlip {
        u64 id;
        u64 frame; ///< the guest's last ended frame when it was queued
        std::function<void()> run;
    };
    alignas(64) std::mutex flips_mutex;
    std::deque<QueuedFlip> flips;
    std::atomic<u32> num_flips{0};
    u64 last_flip = 0;
    /// Runs the flips up to `id` and those whose frame is recorded.
    void RunFlips(u64 id);
    std::unique_ptr<ConstantRing>& constant_ring;
    /// Submissions (prepared draws) kept alive until stage B reaches the position.
    std::deque<std::pair<u64, std::shared_ptr<const void>>>& pipe_keepalive;
    std::unique_ptr<DrawPipe>& draw_pipe;
};

} // namespace Vulkan
