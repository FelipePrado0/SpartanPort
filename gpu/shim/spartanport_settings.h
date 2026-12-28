// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: user settings changed at run time from the in-game menu (spartanport_overlay.h) and kept
// in spartanport.ini (SPARTAN_CONFIG overrides the path). Environment variables override the file at
// start. Readers load the atomics every frame; writers are the menu and Load().

#pragma once

#include "../../src/cheat_hook.h"
#include "spartanport_graphics.h"
#include "spartanport_hdr_settings.h"
#include "spartanport_hud_rule.h"

#include <atomic>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>
#include <string_view>

namespace SpartanSettings {

/// Speaker layout the game's 7.1 audio is mixed down to (src/runtime_audio.c): the playback
/// device's own, stereo, 5.1 or 7.1. spartanport.ini and SPARTAN_AUDIO_CHANNELS name them as below.
enum AudioChannels : int { AudioChannelsAuto = 0, AudioStereo, Audio51, Audio71, AudioChannelsCount };
inline constexpr std::string_view AudioChannelKeys[AudioChannelsCount] = {"auto", "stereo", "5.1", "7.1"};
/// A layout key (also "2.0", "6" and "8"); anything else is automatic.
inline int ParseAudioChannels(std::string_view value) {
    for (int c = 0; c < AudioChannelsCount; ++c) {
        if (value == AudioChannelKeys[c]) return c;
    }
    if (value == "2.0" || value == "2") return AudioStereo;
    if (value == "6") return Audio51;
    if (value == "8") return Audio71;
    return AudioChannelsAuto;
}
/// Health bars and damage numbers (spartanport_health.h): the choices as spartanport.ini names them, in the
/// menu's order. A word it does not know is the default.
enum EnemyBarPlace : int { BarTop = 0, BarOver };
enum EnemyBarWhen : int { BarAlways = 0, BarHit, BarLocked, BarBosses };
enum DamageNumbers : int { NumbersOff = 0, NumbersOn, NumbersCombo };
enum EnemyBarValue : int { ValueNone = 0, ValueNumber, ValuePercent };
enum EnemyBarStyle : int { StyleClassic = 0, StyleSlim, StyleNotched };
inline constexpr std::string_view EnemyBarPlaceKeys[] = {"top", "over"};
inline constexpr std::string_view EnemyBarWhenKeys[] = {"always", "hit", "locked", "bosses"};
inline constexpr std::string_view DamageNumberKeys[] = {"off", "numbers", "numbers+combo"};
inline constexpr std::string_view EnemyBarValueKeys[] = {"none", "number", "percent"};
inline constexpr std::string_view EnemyBarStyleKeys[] = {"classic", "slim", "notched"};
inline constexpr std::string_view EnemyBarColourKeys[] = {"red", "gold", "bronze", "silver", "platinum"};
inline constexpr std::string_view EnemyBarDistanceKeys[] = {"near", "medium", "far", "no limit"};
template <size_t N>
int ParseKey(const std::string_view (&keys)[N], std::string_view value, int otherwise) {
    for (size_t i = 0; i < N; ++i) {
        if (value == keys[i]) return int(i);
    }
    return otherwise;
}
inline constexpr float OverlayIntervalMin = 0.5f, OverlayIntervalMax = 2.0f;
inline constexpr int MasterVolumeMin = 0, MasterVolumeMax = 200, MasterVolumeDefault = 100;

// UpscalerFsr3Ui (appended: saved numbers keep their meaning) is FSR 3.1 with the game at its own
// 1920x1080 targets, so the HUD, text and loading screens are not drawn small and stretched.
// UpscalerXess (Windows only) is Intel XeSS anti-aliasing in place of the TAA's accumulation, at the
// game's own resolution: everything the TAA gets (jitter, motion vectors, live path) with XeSS inside.
enum Upscaler : int { UpscalerOff = 0, UpscalerFsr3 = 1, UpscalerFsr4 = 2, UpscalerFsr411 = 3,
                      UpscalerTaa = 4, UpscalerFsr3Ui = 5, UpscalerXess = 6, UpscalerCount };
/// The scene TAA path: our TAA, or XeSS in place of its accumulation.
inline bool IsTaa(int upscaler) {
    return upscaler == UpscalerTaa || upscaler == UpscalerXess;
}
/// FSR 3.1, either variant.
inline bool IsFsr3(int upscaler) {
    return upscaler == UpscalerFsr3 || upscaler == UpscalerFsr3Ui;
}
/// The upscalers that need the game's own 1920x1080 targets (no resolution patch): a switch between
/// them and the patched ones needs a restart.
inline bool NeedsLivePath(int upscaler) {
    return IsTaa(upscaler) || upscaler == UpscalerFsr3Ui;
}
/// XeSS needs its Vulkan extensions and features when the GPU device is created: choosing it when the
/// game did not start with it needs a restart (leaving it does not).
inline bool NeedsXessRestart(int upscaler, int startup_upscaler) {
    return upscaler == UpscalerXess && startup_upscaler != UpscalerXess;
}
/// Frame generation (frame_generation_policy.h Mode) and generated frames per real frame, in the menus'
/// order.
struct FrameGenerationChoice {
    int mode, frames;
    const char* label;
};
inline constexpr FrameGenerationChoice FrameGenerationChoices[] = {
    {0, 1, "Off"}, {1, 1, "AMD FSR 2x"}, {1, 2, "AMD FSR 3x"}, {1, 3, "AMD FSR 4x"}};
inline constexpr int FrameGenerationChoiceCount = int(std::size(FrameGenerationChoices));
/// The entry for these settings; 0 (off) when there is none.
inline int FrameGenerationIndex(int mode, int frames) {
    for (int i = 1; i < FrameGenerationChoiceCount; ++i) {
        if (FrameGenerationChoices[i].mode == mode && FrameGenerationChoices[i].frames == frames) return i;
    }
    return 0;
}
/// The port's own FSR sharpening (the RCAS switch and strength, the extra pass): the native-HUD FSR 3.1.
/// The other upscalers keep the upstream behaviour (`sharpen` and `sharpness`). The TAA's sharpening
/// is separate from all of this: it has its own slider (`taa_sharpen`, 0 = off).
inline bool OwnSharpening(int upscaler) {
    return upscaler == UpscalerFsr3Ui;
}
/// FSR 4 v07 or FSR 4.1.1: the same inputs, settings and placement in the frame.
inline bool IsFsr4(int upscaler) {
    return upscaler == UpscalerFsr4 || upscaler == UpscalerFsr411;
}
// Ultra Quality (FSR 1's 1.3x) is appended: saved preset numbers keep their meaning.
enum Preset : int { NativeAA = 0, Quality, Balanced, Performance, UltraPerformance, UltraQuality, PresetCount };
enum DebugView : int { DebugNone = 0, DebugReactive = 1, DebugMotion = 2, DebugViewCount };

/// Live output resolutions: the upscaler's output and the UI host targets.
inline constexpr int OutputWidths[] = {1280, 1920, 2560, 3840};
inline constexpr int OutputHeights[] = {720, 1080, 1440, 2160};
inline constexpr int OutputCount = 4;
inline constexpr int OutputDefault = 1; ///< 1920x1080, the game's own size

/// Texture Quality steps: their labels, and the extra mip LOD bias each one adds.
inline constexpr int TextureQualityCount = 4;
inline constexpr const char* TextureQualityNames[TextureQualityCount] = {"High", "Medium", "Low", "Very Low"};
inline constexpr const char* TextureQualityNamesPt[TextureQualityCount] = {"Alto", "Médio", "Baixo", "Muito Baixo"};
inline float TextureLodBias(int quality) {
    return quality > 0 && quality < TextureQualityCount ? float(quality) : 0.0f;
}

struct Values {
    std::atomic<int> upscaler{UpscalerOff};
    std::atomic<int> preset{NativeAA};
    /// Frame generation (frame_generation_policy.h Mode): off, fsr in spartanport.ini.
    std::atomic<int> frame_generation{0};
    /// Generated frames per real frame: 1 (2x), 2 (3x) or 3 (4x).
    std::atomic<int> frame_generation_frames{1};
    std::atomic<bool> sharpen{true};
    std::atomic<float> sharpness{0.3f};
    std::atomic<bool> jitter{true};
    std::atomic<bool> reactive{false};
    std::atomic<bool> object_motion{true};
    std::atomic<float> reactive_scale{1.0f};
    std::atomic<float> reactive_threshold{0.2f};
    std::atomic<float> reactive_max{0.9f};
    std::atomic<int> debug_view{DebugNone};
    std::atomic<bool> show_fps{true};
    /// Performance overlay (spartanport_perf_stats.h): items shown, font size and background opacity
    /// in percent, corner (0 top left, 1 top right, 2 bottom left, 3 bottom right), layout
    /// (0 one line, 1 one item per line). menu_tab: the menu's last tab.
    std::atomic<unsigned> overlay_items{0x107};
    std::atomic<int> overlay_scale{100}, overlay_corner{1}, overlay_opacity{50}, overlay_layout{0};
    /// Seconds between two changes of its numbers.
    std::atomic<float> overlay_interval{0.5f};
    std::atomic<int> menu_tab{0};
    /// The F1 menu's opacity (30 to 100 %) and size (60 to 100 %, anchored left).
    std::atomic<int> menu_opacity{85}, menu_size{100};
    /// The menu's and the trophies' language chosen in the game (SpartanUi::Languages index), -1 for
    /// the launcher's (SPARTAN_UI_LANGUAGE).
    std::atomic<int> ui_language{-1};
    /// Whether the game stops while the menu or the trophy list is open (SpartanOverlay::GamePaused).
    std::atomic<bool> pause_game{true};
    std::atomic<float> red_orb_multiplier{1.0f};
    std::atomic<bool> red_orbs_supported{false};
    /// Damage and orb pickup multipliers (src/damage_hook.h, src/orb_hook.h), 0.1x to 100x.
    /// The game's code reads these floats directly.
    std::atomic<float> damage_dealt{1.0f}, damage_taken{1.0f};
    std::atomic<float> green_orb_multiplier{1.0f}, blue_orb_multiplier{1.0f}, gold_orb_multiplier{1.0f};
    std::atomic<bool> damage_supported{false}, orb_pickup_supported{false};
    std::atomic<bool> cheats[SPARTAN_CHEAT_COUNT]{};
    std::atomic<uint32_t> cheats_supported{0};
    /// Damage hook (src/actor_hook.h): enemy health bar, off by default.
    std::atomic<bool> enemy_health_bar{false};
    /// Where and when it shows, and its look; the look is the boss bar's and the numbers' too.
    std::atomic<int> enemy_bar_place{BarOver}, enemy_bar_when{BarHit}, damage_numbers{NumbersOff};
    std::atomic<bool> boss_health_bar{false}, enemy_names{false};
    std::atomic<int> enemy_bar_value{ValueNumber}, enemy_bar_style{StyleClassic}, enemy_bar_colour{0};
    std::atomic<int> enemy_bar_scale{100}, enemy_bar_opacity{100}, enemy_bar_distance{1};
    /// What this game version's code gives of them (src/probe.c).
    std::atomic<bool> damage_numbers_supported{false}, enemy_bars_supported{false};
    /// Hide the HUD (F7; spartanport_hud_rule.h). Saved as hud_hidden (a key the ini lacks is false, so a
    /// player who never touched it keeps the HUD). hud_context_blocked: the overlay is open or a QTE prompt
    /// is up (set by the pad, src/runtime_pad.c), which makes the HUD show regardless.
    std::atomic<bool> hud_hidden{false};
    /// The combat HUD in the 16:9 middle past 16:9 (hud_centered): the launcher places it at start;
    /// the game only keeps the key, so a change waits for Apply and restart (startup_hud_centered).
    std::atomic<bool> hud_centered{false};
    bool startup_hud_centered = false;
    std::atomic<bool> hud_context_blocked{false};
    /// What the F7 stub reads (src/hud_hook.h): [0] HudHidden() as the pad last saw it, [1] how many
    /// times the stub collapsed the combat HUD's camera.
    std::atomic<uint32_t> hud_camera[2]{};
    bool HudHidden() const {
        return SpartanHud::HiddenNow(hud_hidden.load(std::memory_order_relaxed),
                                     hud_context_blocked.load(std::memory_order_relaxed));
    }
    std::atomic<bool> actor_watch_supported{false};
    /// QTE prompts answered in the game's own checks (src/qte_hook.h), off by default. Live.
    std::atomic<bool> auto_qte{false};
    std::atomic<bool> qte_supported{false};
    /// Options > Graphics (src/graphics_hook.h): the game's bloom and motion blur, on by default.
    /// The hooks read these bytes every frame. graphics_supported: bit per SPARTAN_GRAPHICS_* id.
    std::atomic<bool> bloom{true};
    /// The one motion blur setting (ini key motion_blur, SPARTAN_MOTION_BLUR): read by the game hook
    /// and by the renderer, which also skips the blur's draws when it is off (spartanport_motion_blur.h).
    std::atomic<bool> motion_blur{true};
    std::atomic<bool> shadows{true};
    std::atomic<uint32_t> graphics_supported{0};
    /// Options > Graphics > Texture Quality: 0 High (the game's own) .. TextureQualityCount - 1.
    /// Each step reads mipmapped textures one mip level smaller (texture_cache.cpp). Live.
    std::atomic<int> texture_quality{0};
    // Graphics (spartanport_graphics.h). Live: applied on the next frame.
    std::atomic<int> display_mode{0};
    std::atomic<bool> vsync{true};
    std::atomic<int> monitor{-1};
    std::atomic<bool> hdr{false};
    int startup_monitor = -1;
    bool startup_hdr = false;
    std::vector<int> monitors; ///< SDL indices, populated before the guest starts
    std::atomic<int> fps_limit{0};
    std::atomic<bool> async_shaders{true};
    std::atomic<bool> fsr1{false};
    std::atomic<bool> rcas{true};
    std::atomic<int> rcas_strength{75};
    /// God of War III TAA look (percent; the in-game menu, Image tab). Live.
    /// taa_static / taa_moving: share of the history on a still / fast moving pixel;
    /// taa_tolerance: width of the colour range the history is clipped to; taa_objects: how much
    /// history a changed patch (a moving object without motion vectors) loses; taa_sharpen: sharpening
    /// after the accumulation.
    std::atomic<int> taa_static{99}, taa_moving{55}, taa_tolerance{175}, taa_objects{55}, taa_sharpen{130};
    /// Texture detail of the scene's materials: a negative mip bias of taa_lod / 100 levels, which the
    /// accumulation (jitter) turns into detail instead of shimmer (the usual TAA texture bias).
    std::atomic<int> taa_lod{80};
    /// Edge smoothing of the pixels whose history was refused (moving characters): percent.
    std::atomic<int> taa_spatial{55};
    /// FSR 3.1 with native HUD and text (UpscalerFsr3Ui), percent, live: fsr_lod is the texture detail
    /// (a negative mip bias of fsr_lod / 100 levels on top of FSR's own); fsr_objects the reactive
    /// strength of characters and objects (the stencil mask: 100 is upstream's, lower is sharper but
    /// ghosts more).
    std::atomic<int> fsr_lod{0}, fsr_objects{100};
    /// TAA debug view (not saved): red = history rejected by depth, green = lost to colour change /
    /// moving-object detection, blue = history weight used.
    std::atomic<bool> taa_debug{false};
    /// Why XeSS (upscaler=xess; libxess.dll) is not running, or null. The device is created with XeSS's
    /// extensions only when it is the saved upscaler at start.
    const char* xess_problem = nullptr;
    /// XeSS: how far its history is distrusted on characters and objects (the scene stencil as its
    /// responsive mask, as FSR 3.1's "moving objects"); 0 = off, saved. Live.
    std::atomic<int> xess_objects{95};
    /// XeSS: sharpening after it (the same pass as taa_sharpen, which is the TAA's own), percent, live.
    std::atomic<int> xess_sharpen{145};
    /// The game's depth of field (spartanport_depth_of_field.h); off keeps the whole picture sharp. Live.
    std::atomic<bool> depth_of_field{true};
    /// Picture controls of the finished SDR frame (SpartanGraphics::Picture*; ini keys picture_brightness,
    /// picture_contrast, picture_gamma). They act after the game's own Brightness. Live.
    std::atomic<int> picture_brightness{SpartanGraphics::PictureBrightnessNeutral};
    std::atomic<int> picture_contrast{SpartanGraphics::PictureContrastNeutral};
    std::atomic<int> picture_gamma{SpartanGraphics::PictureGammaNeutral};
    /// Field of view of the world camera, percent (fov_scale), at any render size. Live: SyncFov turns it
    /// into fov_world, the factor the game's projection code reads (src/fov_hook.h); fov_shape is the
    /// picture's own k (1 up to 16:9), set once by the hook. fov_supported: the hook is in.
    std::atomic<int> fov_scale{SpartanGraphics::FovScaleNeutral};
    std::atomic<float> fov_world{1.0f};
    float fov_shape = 1.0f;
    std::atomic<bool> fov_supported{false};
    /// The title screen is up (src/runtime_camera.c): its 3D scene keeps the game's own view (100%).
    std::atomic<bool> fov_title{false};
    /// Combat HUD size, percent (hud_scale); startup_hud_scale is the one in the running copy of
    /// R_UI.WAD (a change waits for a restart).
    std::atomic<int> hud_scale{SpartanGraphics::HudScaleNeutral};
    int startup_hud_scale = SpartanGraphics::HudScaleNeutral;
    /// Colour strength (picture_saturation, percent; 100 as made). Live, SDR only.
    std::atomic<int> picture_saturation{SpartanGraphics::PictureSaturationNeutral};
    /// HDR output's paper white and peak, in nits (SpartanGraphics::Hdr*; ini keys hdr_paper_white,
    /// hdr_peak). Live.
    std::atomic<int> hdr_paper_white{SpartanGraphics::HdrPaperWhiteDefault};
    std::atomic<int> hdr_peak{SpartanGraphics::HdrPeakDefault};
    /// Match Windows HDR settings (ini key hdr_auto): at start the presenter replaces the two values
    /// above with the display's (SpartanGraphics::HdrFromDisplay), when Windows reports them.
    std::atomic<bool> hdr_auto{true};
    /// Native HDR (ini key hdr_native; docs/HDR.md): with HDR output, the game's scene targets are kept
    /// in float (spartanport_hdr_targets.h) and the picture is shown by the native-HDR display pass
    /// (post_process.frag hdr 3) instead of the SDR expansion. Takes effect at the next start.
    std::atomic<bool> hdr_native{false};
    bool startup_hdr_native = false;
    /// Native HDR's sliders (SpartanHdrSettings::Settings; ini keys hdr_<Key>). Live.
    SpartanHdrSettings::Values hdr_values;
    /// Set by the presenter: the last frame went through the native-HDR display pass (hdr 3), and
    /// whether its picture came from a float scene target.
    std::atomic<bool> hdr_native_active{false};
    std::atomic<bool> hdr_native_float{false};
    /// Set by the presenter at start: Windows reported the display's paper white and peak
    /// (SpartanGraphics::HdrNits), so hdr_auto uses them and their sliders are greyed out.
    std::atomic<bool> hdr_paper_white_known{false};
    std::atomic<bool> hdr_peak_known{false};
    /// Set by the presenter: the last frame was the SDR picture expanded to HDR10 (the HDR rows act).
    std::atomic<bool> hdr_active{false};
    /// Anti-aliasing of the finished frame (SpartanGraphics::AntiAliasing: off, FXAA, SMAA). Live.
    std::atomic<int> anti_aliasing{0};
    /// Set by the presenter: the anti-aliasing pass ran on the last frame (a mode that could not be
    /// set up on this GPU falls back to off).
    std::atomic<bool> aa_applied{false};
    /// Set by the temporal upscaler: TAA or FSR ran on the last frame (the menu says when it did not).
    std::atomic<bool> temporal_applied{false};
    /// Set by the presenter: sharpening ran on the last frame (it needs FSR 1 when the game's
    /// image is smaller than the window).
    std::atomic<bool> rcas_applied{false};
    /// Set by the presenter: the game's image and the window it is shown in, in pixels.
    std::atomic<int> image_width{0}, image_height{0}, window_width{0}, window_height{0};
    std::atomic<int> frames_queued{1};
    /// Controller vibration strength in percent; 0 turns it off (runtime_pad.c). Live.
    std::atomic<int> vibration{100};
    /// Light bar brightness in percent (DualShock 4 and DualSense); 0 turns it off (runtime_pad.c). Live.
    std::atomic<int> light_bar_brightness{100};
    /// Menu confirmation button: 0 Cross confirms, Circle cancels (default); 1 Circle confirms, Cross cancels. Live.
    std::atomic<int> menu_confirm_swap{0};
    bool menu_confirm_swap_explicit{false};
    /// DualSense extras (src/dualsense.h), shown in the menu while a DualSense is connected.
    /// Live, except the speaker, which is taken when the game opens its audio ports at start.
    /// The trigger click starts off (#1376): a saved dualsense_triggers=1 keeps it on.
    std::atomic<bool> dualsense_triggers{false}, dualsense_hitflash{true}, dualsense_qte{true};
    std::atomic<bool> dualsense_speaker{true}, dualsense_motion{true}, dualsense_gyroaim{true};
    /// The pad speaker's preamp gain, 0 to 7.
    std::atomic<int> dualsense_speaker_gain{4};
    std::atomic<int> glyph_style{0}; ///< PlayStation, Xbox, Nintendo, keyboard, legacy automatic
    int startup_glyph_style = 0;
    /// Master volume of the game's audio in percent, 0 to 200: above 100 boosts the mix behind a
    /// soft limiter (src/runtime_audio.c). Live.
    std::atomic<int> master_volume{MasterVolumeDefault};
    /// Speaker layout of the game's 7.1 audio (AudioChannels). Read when the game opens its
    /// audio ports, so a change applies from the next start.
    std::atomic<int> audio_channels{AudioChannelsAuto};
    /// Mouse movement in px that counts as one step of a stick prompt (runtime_pad.c). Live.
    std::atomic<int> mouse_prompt_distance{48};
    /// Keep the mouse in the game window while the game has it (window.cpp). Live.
    std::atomic<bool> mouse_lock{true};
    /// L2 aim with the mouse (runtime_pad.c): 0 relative (follows movement), 1 absolute. Live.
    std::atomic<int> mouse_aim_style{0};
    /// L2 aim sensitivity in percent, 10 to 200: lower needs more mouse for the same stick. Live.
    std::atomic<int> mouse_aim_sensitivity{100};
    /// Free camera (src/runtime_camera.c): the right stick turns the camera around Kratos. Off by
    /// default. Live.
    std::atomic<bool> free_camera{false};
    /// Over The Shoulder camera (src/runtime_camera.c): close behind Kratos, turned by the player; it takes
    /// the place of the free camera while on. Off by default. Live.
    std::atomic<bool> shoulder_camera{false};
    /// Target lock (src/runtime_camera.c): R3 keeps the Over The Shoulder camera on an enemy. Live.
    std::atomic<bool> target_lock{true};
    /// The picture is the Over The Shoulder camera's now (src/runtime_camera.c): no motion blur, which smears
    /// everything this close to Kratos. Not a setting.
    std::atomic<bool> shoulder_picture{false};
    std::atomic<bool> free_camera_supported{false};
    // Startup: run.py turns them into patches and environment variables; "Apply and restart".
    std::atomic<int> render_resolution{0};
    std::atomic<int> engine_fps{120};
    std::atomic<bool> deferred_readback{true};
    std::atomic<bool> stale_readback{true};
    /// SpartanGraphics::Anisotropies; the samplers read startup_anisotropy.
    std::atomic<int> anisotropy{0};
    int startup_anisotropy = 0;
    /// Set before an "Apply and restart"; cleared once the new launch shows the game. run.py
    /// restores the previous startup options when a launch never cleared it.
    std::atomic<bool> restart_unconfirmed{false};
    int startup_render_resolution = 0;
    /// The engine rate this launch really runs at (run.py's SPARTAN_ENGINE_FPS): 60 when the frame
    /// rate patch does not apply to this game build.
    std::atomic<int> applied_engine_fps{120};
    /// The game's maximum frame rate, read every frame (src/probe.c finds it): as a float and
    /// rounded. Null when this eboot.bin's code does not match. engine_fps is written there live.
    std::atomic<float*> engine_fps_global{nullptr};
    std::atomic<int32_t*> engine_fps_int_global{nullptr};
    /// The engine rate goes to 60 while a QTE prompt is up (spartanport.ini auto_safe_fps). Live.
    std::atomic<bool> auto_safe_fps{true};
    /// spartanport.ini engine_fps_unlimited (startup, off by default): with the 240
    /// FPS patch the engine rate follows the real frame rate (NoteEngineFlip) and vblank runs at
    /// SpartanGraphics::MaxUnlimitedEngineFps. engine_fps_auto: the rate picked, 0 before the first
    /// window.
    std::atomic<bool> engine_fps_unlimited{false};
    std::atomic<int> engine_fps_auto{0};
    /// The launch's choice: vblank is set once, so a change needs Apply and restart.
    bool startup_engine_fps_unlimited = false;
    /// Temporary cap of the engine rate, 0 for none (runtime_pad.c sets 60 during a QTE). Never in
    /// the ini: engine_fps keeps the player's rate. qte_type: the prompt's type, for the log.
    std::atomic<int> engine_fps_cap{0};
    std::atomic<int> engine_fps_cap_qte_type{-1};
    /// For the log: the prompt kinds counting when the cap started (src/qte_hook.h SPARTAN_QTE_KIND_*
    /// bits), and those still counting after 20 s (0 once logged).
    std::atomic<unsigned> engine_fps_cap_kinds{0}, engine_fps_cap_held{0};
    /// The script global inPowerUpMenu (src/probe.c finds it): non-zero while the upgrade menu is
    /// open. Texture Quality adds no LOD bias then. Null when this eboot.bin's code does not match.
    std::atomic<int32_t*> power_up_menu_global{nullptr};
    bool startup_deferred_readback = true, startup_stale_readback = true;
    // FSR 4 checks (menu): the provider's auto exposure, the jitter sign it is given.
    std::atomic<bool> fsr4_auto_exposure{true};
    std::atomic<bool> fsr4_invert_jitter{false};
    std::atomic<int> active_render_width{1920}, active_render_height{1080};
    std::atomic<int> output_res{OutputDefault}; ///< index into OutputWidths
    /// Live resolution and preset changes (run.sh): 0 off by default (startup patch, fastest
    /// on the Steam Deck and older GPUs), -1 auto (strong discrete GPUs), 1 on. On restart.
    std::atomic<int> live_resolution{0};
    /// Why FSR 4 cannot run (assets, device features), or null. Set by the renderer.
    std::atomic<const char*> fsr4_problem{nullptr};
    std::atomic<bool> fsr4_supported{false}, fsr411_supported{false};
    /// Why frame generation stopped or cannot run, or null; its rates for the F1 menu
    /// ("FSR FG 2x, 60 -> 120 fps"), or null.
    std::atomic<const char*> fg_problem{nullptr};
    std::atomic<const char*> fg_status{nullptr};
    /// Frame generation running: the game's frames per second (the overlay shows both), else 0.
    std::atomic<float> fg_game_fps{0.0f};

    /// Startup settings for the explicit SPARTAN_RENDER_RES compatibility patch only.
    int startup_preset = NativeAA;
    int startup_upscaler = UpscalerOff;
    int startup_frame_generation = 0;
    bool startup_object_motion = true;
    int startup_output_res = OutputDefault;
    int startup_live_resolution = 0;
};

Values& Get();

/// Native HDR: the nits of the HUD's white (UI Brightness). With "Match Windows HDR settings" and a
/// value from Windows it follows HDR brightness (the game's white), as Windows' SDR content does.
[[nodiscard]] inline float HdrUiNits(const Values& v) {
    return v.hdr_auto && v.hdr_paper_white_known ? float(v.hdr_paper_white.load())
                                                 : v.hdr_values[SpartanHdrSettings::ToneMapUINits];
}

/// Reads the file, then the environment overrides. Called once at start.
void Load();
/// Checks the loaded choice before the first frame; unsupported FSR 4 uses FSR 3.1.
void ConfigureUpscalerSupport(bool fsr4, bool fsr411, const char* fsr411_problem = nullptr);
/// Startup-patched scene dimensions cannot change until run.sh prepares a new image.
bool FixedRenderSession();
/// The size the game draws at in this run: the upscaler's, or the resolution chosen at start.
std::pair<int, int> PictureSize();
int RenderPreset();
bool ResolutionNeedsRestart();
/// A startup graphics option differs from the one this launch started with.
bool GraphicsNeedRestart();
/// This launch started with engine_fps_unlimited on and has the 240 FPS patch.
bool EngineFpsUnlimited();
/// The player's engine rate: engine_fps, up to what this launch's patch allows; the unlimited
/// rate when EngineFpsUnlimited().
int EngineFpsChosen();
/// Every flip: the unlimited rate from the real flip rate (0.5 s windows). Nothing when off.
void NoteEngineFlip();
/// The engine rate in effect: EngineFpsChosen(), up to the QTE cap while auto_safe_fps is on.
int EngineFpsNow();
/// Present thread, every vblank: writes EngineFpsNow() into the game once the game has set its
/// own rate (a frame rate patch applied), when they differ.
void SyncEngineFps();
/// fov_world = fov_shape x the player's fov_scale. On load, at every flip and when the hook reports.
void SyncFov();
/// R3 + R1 / L1, F9 + Right / Left: the next stop from EngineFpsChosen() toward `direction` (saved);
/// 0 when this launch cannot change it.
int StepEngineFps(int direction);
/// F9 + Up / Down and the pause menu's Field of View row: fov_scale 5% toward `direction`, clamped
/// and saved; live from the next flip (SyncFov). The new percent.
int StepFov(int direction);
/// F10 + 1 to 8 (#320): cheat `number` switched and saved, 1 to 7 the cheats and 8 Automatic QTE;
/// 1 now on, 0 now off, -1 when this game build lacks it or the number is out of range.
int ToggleCheat(int number);
/// Writes the file (menu changes).
void Save();

/// Render resolution divisor of a preset (1.0 native, 1.5 quality, ...).
float PresetScale(int preset);
const char* PresetName(int preset);
/// The game's render size for a preset at an output size (tests/upscale_render_sizes.txt, the
/// launcher's upscale_render_size): even, never the game's 1920x1080 nor the output size.
std::pair<int, int> UpscaleRenderSize(int preset, int width, int height);
const char* UpscalerName(int upscaler);

} // namespace SpartanSettings
