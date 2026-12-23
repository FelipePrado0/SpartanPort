// SPDX-FileCopyrightText: Copyright 2026 SpartanPort contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

// Native HDR (docs/HDR.md): the game's own frame, kept above SDR white.
//
// God of War III tone-maps each draw into 8-bit (RGBA8) images and composites its effects after the tone
// map, so its highlights above white are lost to the 8-bit clip, not to the tone map. Native HDR gives a
// few of those images an RGBA16F proxy (SceneTargets: the "float targets") holding exactly what the 8-bit
// image holds, without the clip: the scene image the resolve writes, the display buffers the frame copy
// writes, and the motion blur's images. The game's own shaders draw into them unchanged (an sRGB colour
// buffer's encode is done by the shader's export: PsColorBuffer::hdr_encode), and the presenter maps the
// result to the display (post_process.frag, hdr mode 3). No game shader is replaced or shipped.
//
// The images are recognised by the program hash of the GCN shader that first draws into them, which is the
// same on every GPU and driver (TagsTarget), and remembered by guest address (TagTarget). Pipeline
// selection (PipelineCache::RefreshGraphicsKey) asks FloatDraw, so a pipeline's first attachment is RGBA16F
// exactly when its draw goes to a float target.
namespace SpartanHdr {

/// Per frame (presenter): native HDR on, HDR10 output, no reduced scene, no upscaler.
void SetTargetsActive(bool active);
[[nodiscard]] bool TargetsActive();
/// Why the float targets are off (for the menu): set by the presenter with SetTargetsActive.
enum class TargetsOff { None, Disabled, Upscaler, ReducedScene, NotHdrOutput };
void SetTargetsOffReason(TargetsOff reason);
[[nodiscard]] TargetsOff TargetsOffReason();

/// Kinds of float target. Scene: the scene image and the display buffers, float for every draw that writes
/// what they store. MotionBlur: the motion blur's 1080p images (the scene downsampled, then blurred), float
/// only for the motion blur's own draws; the bloom reuses one of them and stays 8-bit, as made (its source
/// is the resolve's separate HDR/8 output).
enum class TargetKind : int { None = -1, Scene = 0, MotionBlur = 1 };
/// The kind of target a draw by this program tags: Scene for the resolve (475a4146e3a74097,
/// 4add57aa5eec8eb1) and the frame copy (6d2dc8a47f6d9c23), MotionBlur for the motion blur's downsample
/// (abd418f2b4587d5d) and blur (107d87f9d56574cf), else None.
[[nodiscard]] TargetKind TagsTarget(uint64_t pgm_hash);
/// Whether a draw by this program into a target of this kind goes to its float proxy.
[[nodiscard]] bool FloatDraw(TargetKind kind, uint64_t pgm_hash);
void TagTarget(uint64_t address, uint32_t width, uint32_t height, TargetKind kind = TargetKind::Scene);
[[nodiscard]] TargetKind TargetKindOf(uint64_t address);
[[nodiscard]] bool TaggedTarget(uint64_t address);
/// Tagged images, for the menu.
[[nodiscard]] uint32_t TaggedTargets();

/// The colour-grading pass over the finished frame (a 32x32x32 LUT indexed by the frame's colour). Above
/// white its lookup would read the LUT's edge and clip the highlights; the rasterizer follows the draw with
/// SceneTargets::HdrLutGrade, which moves the LUT's grade onto the unclipped colour.
inline constexpr uint64_t GradeLutProgram = 0xa8c2265fd27a6203ull;
/// The frame copy: the finished scene into the display buffer, before the HUD. The rasterizer follows it
/// with SceneTargets::HdrIntermediate (Game to UI Brightness).
inline constexpr uint64_t FrameCopyProgram = 0x6d2dc8a47f6d9c23ull;
/// The prerendered videos: the game's YUV to RGB conversion (its target is the video frame, a 1920x1080
/// RGBA8 image that a general textured-quad shader then stretches over the scene).
/// The same code has another hash in the game's update (1.02): every program of the eboot has.
[[nodiscard]] constexpr bool IsVideoConvert(uint64_t pgm_hash) {
    return pgm_hash == 0x00000000c4ac8e54ull || pgm_hash == 0x018bd0c8b46e8e4aull;
}
/// The rasterizer tags the conversion's target; a draw that samples a tagged image shows the video.
void TagVideoFrame(uint64_t address);
/// Another program draws into the image: it no longer holds the video.
void UntagVideoFrame(uint64_t address);
[[nodiscard]] bool IsVideoFrame(uint64_t address);
/// Changes with every tag set or removed: what was resolved for an image before no longer holds.
[[nodiscard]] uint64_t VideoFrameGeneration();

/// The program whose resources the rasterizer binds on this thread (fragment or compute), for the float
/// targets' diagnostics: which pass made a float target go back to 8 bits.
void SetCurrentShader(uint64_t pgm_hash);
[[nodiscard]] uint64_t CurrentShader();
/// Logs `what` once per key and program.
void LogOnce(uint64_t key, const char* what, uint64_t pgm_hash);

} // namespace SpartanHdr
