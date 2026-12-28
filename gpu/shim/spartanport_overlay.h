// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: in-game settings menu (Dear ImGui), drawn by the presenter into the swapchain image
// after the game frame, at display resolution. F1 (keyboard) or R3+L2 (gamepad) opens it;
// while it is open the game gets no pad/keyboard input. Settings live in spartanport_settings.h.

#pragma once

#include <string>
#include <vector>
#include "common/types.h"
#include "spartanport_health.h"
#include "spartanport_png.h"
#include "video_core/renderer_vulkan/vk_common.h"

union SDL_Event;
struct SDL_Window;

namespace Vulkan {
class Instance;
}

namespace SpartanOverlay {

/// Present thread, once: the ImGui context and its Vulkan backend. hdr10_white_nits: 0 on an SDR
/// swapchain; on the HDR10 one (HDR output), the menu is encoded to PQ with its white at these nits.
void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count, float hdr10_white_nits);

/// Window thread, for every SDL event: true when the menu consumed it.
bool HandleEvent(const SDL_Event& event);
/// Turns SDL text input on while the menu edits a value (window thread, once per poll).
void UpdateTextInput(SDL_Window* window);

/// Start-up loading screen (pipeline cache warm-up): `total` 0 shows no count.
void SetLoading(bool active, u32 done, u32 total);
/// The shader preparation's steps, as bits; the loading screen lists the ones added.
enum LoadingStep : u32 { LoadingShaders = 1, LoadingPipelines = 2, LoadingCache = 4 };
/// Why the screen shows: Vulkan::PrecompileReason, or LoadingCacheOnly for a plain cache read.
inline constexpr u32 LoadingCacheOnly = 4;
void AddLoadingSteps(u32 steps);
void SetLoadingReason(u32 reason);
/// The step running now (one LoadingStep), 0 for none.
void SetLoadingStage(u32 step);
/// Background cache warm-up: a small corner note while the game runs; `total` 0 hides it.
void SetBackgroundLoading(u32 done, u32 total);
/// Saved shaders read into memory at start (any thread): a lower-right note; `total` 0 hides it.
void SetShaderPrefetch(u32 done, u32 total);
/// GPU thread, when shader translations start or finish: `pending` still running, `started`
/// new since the last call. A lower-right note shows while any run and 2 s after.
void NoteShaderCompiles(u32 pending, u32 started);

/// Whether anything is drawn this frame (menu open or FPS counter on).
bool Visible();

/// Any thread: a short message in the lower right corner (a saved screenshot).
void ShowNotice(const std::string& text, int milliseconds = 3000);

/// Any thread (R3 + R1 / L1, F9 + Right / Left): the engine frame rate 5 FPS up (1) or down (-1),
/// said on screen.
void StepEngineFps(int direction);

/// Present thread: draws into `view` (layout ColorAttachmentOptimal).
void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent);

/// The menu is open or a text entry is shown: the game's input is held neutral.
bool CapturesInput();

/// The menu or the trophy list is open and the player keeps the game stopped meanwhile
/// (SpartanSettings::pause_game): the present thread draws the last frame again for the overlay.
bool GamePaused();

/// Game threads, where they hand in a frame or a sound buffer: waits while GamePaused().
void WaitWhilePaused();

/// Window thread: the game's text dialog (sceImeDialog). Shown as a box on screen until
/// `active` is false; typing goes to the window (sdl_window), the box only displays it.
void SetTextEntry(bool active, const std::string& prompt, const std::string& text);
// The mark on the target lock's enemy (gpu/spartanportgpu.h, spartanportgpu_target_mark).
void SetTargetMark(bool on, float right, float up);
/// Present thread, before Visible: the camera of the frame about to be shown and the shape of its picture.
void SetHealthFrame(const SpartanHealth::FrameView& frame, float shape);

/// The game's save list: shown until the player chooses (arrows/D-pad, Enter/Cross) or
/// cancels (Esc/Circle). `pictures`: one per item (empty = none), drawn beside its text.
/// `photos`: a larger picture file per item, read when the item is chosen ("*": the photo just taken
/// for the save, which a confirmation always shows; empty = none).
/// PollChoice: -1 while open, -2 cancelled, else the chosen index.
void BeginChoice(const std::string& title, const std::vector<std::string>& items,
                 std::vector<SpartanPng::Image> pictures, int focus,
                 const std::string& preview_label = {}, SpartanPng::Image preview = {},
                 std::vector<std::string> photos = {});
/// PollChoice also answers -1 while a file of the list is still being read.
int PollChoice();
/// What a list shows for a name (SpartanChoiceRow, gpu/spartanportgpu.h). Called on another thread.
using SaveRow = void (*)(const char* name, char* text, size_t text_size, char* icon, size_t icon_size,
                           char* photo, size_t photo_size);
/// The game's save list, as BeginChoice, its rows read as the player gets near them. `note`: lines shown
/// over the list (empty = none).
void BeginList(const std::string& title, std::vector<std::string> names, int focus, SaveRow row, const std::string& note);

} // namespace SpartanOverlay
