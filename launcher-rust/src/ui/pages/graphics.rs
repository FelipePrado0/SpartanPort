//! The Graphics page: window, upscaling, image, textures, overlay and screenshots.
//!
//! Upscaling shows the switch, the upscaler and its preset; the upscaler outputs the Render
//! resolution of the Performance page. `output_res`, `live_resolution` and `object_motion` stay
//! parked.

use iced::widget::{button, column, text};
use iced::Element;

use crate::core::i18n::tr;
use crate::core::options::{
    ANISOTROPY, ANTI_ALIASING, DAMAGE_NUMBERS, DISPLAY_MODES, ENEMY_BAR_COLOURS,
    ENEMY_BAR_DISTANCES, ENEMY_BAR_PLACES, ENEMY_BAR_STYLES, ENEMY_BAR_TIMES, ENEMY_BAR_VALUES,
    FRAME_GENERATION, FRAME_GENERATION_FRAMES, OVERLAY_INTERVALS, PRESETS, UPSCALERS,
};
use crate::ui::app::{Message, State};
use crate::ui::pages::controls::ini_number;
use crate::ui::theme;
use crate::ui::widgets::row::restart;
use crate::ui::widgets::{checkbox, choice_pairs, row, section, select, select_pairs, slider};

/// The hint of the Anti-aliasing row: FXAA / SMAA here, and the port's own TAA under Upscaler.
pub const AA_HINT: &str = "Smooths jagged edges. FXAA is cheap and a little soft; SMAA keeps the picture sharper and costs a bit more. Both also touch the HUD slightly. For temporal anti-aliasing at native resolution choose TAA under Upscaler (Native AA preset): the port's own, tuned for this game. Its default values are the optimized ones, and every setting can be adjusted to your taste in the in-game menu (F1 / R3+L2) > Image. Use TAA with this set to Off.";

/// The hint of the Field of view row.
pub const FOV_HINT: &str = "Widens or narrows the world's view at any render size, on the next frame; the HUD keeps its size. 100% is the game's own. Also in the in-game menu (F1 / R3+L2) > Image. In game, hold F9 and press Up or Down.";
/// The Field of view slider, percent: below 100 the camera closes in on Kratos (FovScaleMin and
/// FovScaleMax in gpu/shim/spartanport_graphics.h, which the game clamps to as well).
const FOV_LOW: f32 = 100.0;
const FOV_HIGH: f32 = 200.0;

/// An older ini's 50 to 95 shows as 100, as the game plays it.
fn fov_shown(value: f32) -> f32 {
    value.clamp(FOV_LOW, FOV_HIGH)
}

pub const HUD_SCALE_HINT: &str = "Size of the combat HUD and the button prompts, kept in the screen's corners. 100% is the game's own. Applies on the next start. Also in the in-game menu (F1 / R3+L2) > Image and in the pause menu's Options.";

pub fn view(state: &State) -> Element<'_, Message> {
    let lang = state.lang.as_str();
    let hint = |english: &str| tr(lang, english);
    let ini = |key: &str| state.store.text(key);
    // Each preset with the size the game renders at for the chosen Render resolution (Performance
    // page), as the game's menus show it: "Quality (1706x960)".
    let output =
        crate::core::options::resolution_size(&ini("render_resolution")).unwrap_or((1920, 1080));
    let preset_pairs: Vec<(String, String)> = choice_pairs(PRESETS, lang)
        .into_iter()
        .map(|(value, label)| {
            let name = label
                .rsplit_once(" (")
                .map_or(label.as_str(), |(name, _)| name)
                .to_string();
            match crate::core::graphics_options::upscale_render_size(&value, output) {
                Some((w, h)) => (value, format!("{name} ({w}x{h})")),
                None => (value, label),
            }
        })
        .collect();

    // The list the probe made, or just the primary default while it has not answered.
    let pairs: Vec<(String, String)> = if state.monitor_pairs.is_empty() {
        crate::core::gpu::monitor_options(&[])
    } else {
        state.monitor_pairs.clone()
    }
    .into_iter()
    .map(|(value, label)| {
        let label = if value.is_empty() {
            tr(lang, &label)
        } else {
            label
        };
        (value, label)
    })
    .collect();
    let monitor = state.store.text("monitor");

    // A row that needs a new start of the game carries the restart mark.
    let anisotropy_label = restart(lang, "Anisotropic filtering");
    let fov_label = tr(lang, "Field of view");
    let hud_scale_label = restart(lang, "HUD scale");

    let shots = button(text(tr(lang, "Open the screenshots folder")))
        .style(theme::button_flat)
        .on_press(Message::OpenFolder(
            state
                .paths
                .user_dir(&state.store.text("user_dir"))
                .join("screenshots"),
        ));

    column![
        section(state.rtl, &tr(lang, "Window")),
        row(
            state.rtl,
            &tr(lang, "Display mode"),
            select("display_mode", DISPLAY_MODES, &ini("display_mode"), lang),
            Some(&hint(
                "Borderless covers the screen without changing the display mode."
            )),
        ),
        row(
            state.rtl,
            &tr(lang, "Monitor"),
            select_pairs("monitor", &pairs, &monitor),
            Some(&hint(
                "The screen the game opens its window on. Primary is the monitor the system considers the main one."
            )),
        ),
        checkbox(
            state.rtl,
            "vsync",
            &tr(lang, "VSync"),
            state.store.flag("vsync"),
            Some(&hint("Off allows tearing for the lowest latency.")),
        ),
        checkbox(
            state.rtl,
            "hdr",
            &tr(lang, "Allow HDR output"),
            state.store.flag("hdr"),
            Some(&hint("When HDR is on in Windows and the display supports it.")),
        ),
        section(state.rtl, &tr(lang, "Upscaling")),
        row(
            state.rtl,
            &tr(lang, "Upscaler"),
            select("upscaler", UPSCALERS, &ini("upscaler"), lang),
            Some(&hint(if ini("upscaler") == "fsr3ui" {
                "FSR 3.1 (native HUD and text): the game keeps its own 1920x1080 targets, so the HUD, text and loading screens are not stretched (FSR 3.1 draws everything at 1904x1072 with Native AA). Has the port's own sharpening in the in-game menu."
            } else if ini("upscaler") == "xess" {
                "XeSS (Intel): anti-aliasing at the game's own resolution, in place of the TAA's accumulation. Needs libxess.dll next to the game (the Windows package includes it). Texture detail and sharpening are in the in-game menu."
            } else {
                "FSR 4.1 requires AMD Adrenalin 26.10.1 or newer. The log shows the active provider; fallback to FSR 3.1 is not FSR 4.1."
            })),
        ),
        row(
            state.rtl,
            &restart(lang, "Quality preset"),
            select_pairs("preset", &preset_pairs, &ini("preset")),
            Some(&hint(
                "Share of the Render resolution (Performance page) the game renders at; the upscaler rebuilds the full Render resolution. Lower renders faster. Native AA keeps the full resolution."
            )),
        ),
        row(
            state.rtl,
            &tr(lang, "Frame generation"),
            select("frame_generation", FRAME_GENERATION, &ini("frame_generation"), lang),
            Some(&hint(
                "Generated frames between the game's own: 2x, 3x or 4x the frames on screen. AMD FSR: any graphics card."
            )),
        ),
        row(
            state.rtl,
            &tr(lang, "Generated frames"),
            select(
                "frame_generation_frames",
                FRAME_GENERATION_FRAMES,
                &ini("frame_generation_frames"),
                lang,
            ),
            None,
        ),
        row(
            state.rtl,
            &tr(lang, "Anti-aliasing"),
            select("anti_aliasing", ANTI_ALIASING, &ini("anti_aliasing"), lang),
            Some(&hint(AA_HINT)),
        ),
        section(state.rtl, &tr(lang, "Image")),
        row(
            state.rtl,
            &tr(lang, "Saturation (SDR)"),
            slider(
                "picture_saturation",
                0.0,
                200.0,
                "%",
                ini_number(state, "picture_saturation"),
            ),
            Some(&hint("100% is the game's own. HDR has its own.")),
        ),
        row(
            state.rtl,
            &fov_label,
            slider("fov_scale", FOV_LOW, FOV_HIGH, "%", fov_shown(ini_number(state, "fov_scale"))),
            Some(&hint(FOV_HINT)),
        ),
        checkbox(
            state.rtl,
            "motion_blur",
            &tr(lang, "Motion blur"),
            state.store.flag("motion_blur"),
            None,
        ),
        checkbox(
            state.rtl,
            "depth_of_field",
            &tr(lang, "Depth of field"),
            state.store.flag("depth_of_field"),
            None,
        ),
        section(state.rtl, &tr(lang, "HUD")),
        row(
            state.rtl,
            &hud_scale_label,
            slider("hud_scale", 50.0, 150.0, "%", ini_number(state, "hud_scale")),
            Some(&hint(HUD_SCALE_HINT)),
        ),
        checkbox(
            state.rtl,
            "hud_centered",
            &restart(lang, "Centered HUD (16:9)"),
            state.store.flag("hud_centered"),
            Some(&hint("Keeps the HUD in the middle on screens wider than 16:9.")),
        ),
        checkbox(
            state.rtl,
            "hud_hidden",
            &tr(lang, "Hide HUD (F7)"),
            state.store.flag("hud_hidden"),
            Some(&hint("F7 in the game switches it too.")),
        ),
        section(state.rtl, &tr(lang, "Health bars and damage")),
        checkbox(
            state.rtl,
            "enemy_health_bar",
            &tr(lang, "Enemy health bar"),
            state.store.flag("enemy_health_bar"),
            Some(&hint("Health of the enemies: over each one, or at the top for the last one hit.")),
        ),
        row(
            state.rtl,
            &tr(lang, "Bar position"),
            select("enemy_bar_place", ENEMY_BAR_PLACES, &ini("enemy_bar_place"), lang),
            None,
        ),
        row(
            state.rtl,
            &tr(lang, "Show the bars"),
            select("enemy_bar_when", ENEMY_BAR_TIMES, &ini("enemy_bar_when"), lang),
            Some(&hint("Which enemies get a bar. Locked enemy: the one held by the target lock of the Over The Shoulder camera.")),
        ),
        row(
            state.rtl,
            &tr(lang, "Bar distance"),
            select("enemy_bar_distance", ENEMY_BAR_DISTANCES, &ini("enemy_bar_distance"), lang),
            None,
        ),
        row(
            state.rtl,
            &tr(lang, "Bar style"),
            select("enemy_bar_style", ENEMY_BAR_STYLES, &ini("enemy_bar_style"), lang),
            None,
        ),
        row(
            state.rtl,
            &tr(lang, "Health in the bar"),
            select("enemy_bar_value", ENEMY_BAR_VALUES, &ini("enemy_bar_value"), lang),
            None,
        ),
        checkbox(
            state.rtl,
            "enemy_names",
            &tr(lang, "Enemy names"),
            state.store.flag("enemy_names"),
            Some(&hint("The name over the bar, in the game's own words when it has them. An enemy the port does not know has none.")),
        ),
        row(
            state.rtl,
            &tr(lang, "Bar colour"),
            select("enemy_bar_colour", ENEMY_BAR_COLOURS, &ini("enemy_bar_colour"), lang),
            None,
        ),
        checkbox(
            state.rtl,
            "boss_health_bar",
            &tr(lang, "Boss health bar"),
            state.store.flag("boss_health_bar"),
            Some(&hint("A large bar at the bottom while a boss is in the fight, in place of the small one.")),
        ),
        row(
            state.rtl,
            &tr(lang, "Damage numbers"),
            select("damage_numbers", DAMAGE_NUMBERS, &ini("damage_numbers"), lang),
            Some(&hint("The health each weapon hit of Kratos takes jumps out of the enemy. With the combo, the total so far stays on screen while the game counts hits.")),
        ),
        row(
            state.rtl,
            &tr(lang, "Size of bars and numbers"),
            slider("enemy_bar_scale", 50.0, 200.0, "%", ini_number(state, "enemy_bar_scale")),
            None,
        ),
        row(
            state.rtl,
            &tr(lang, "Opacity of bars and numbers"),
            slider("enemy_bar_opacity", 20.0, 100.0, "%", ini_number(state, "enemy_bar_opacity")),
            None,
        ),
        section(state.rtl, &tr(lang, "Textures")),
        row(
            state.rtl,
            &anisotropy_label,
            select("anisotropy", ANISOTROPY, &ini("anisotropy"), lang),
            Some(&hint(
                "Sharper floors and walls seen at an angle, at little cost on most graphics cards."
            )),
        ),
        section(state.rtl, &tr(lang, "Overlay")),
        checkbox(
            state.rtl,
            "show_fps",
            &tr(lang, "Show performance overlay"),
            state.store.flag("show_fps"),
            Some(&hint(
                "Items, size and corner: in-game menu (F1 / R3+L2) > Overlay."
            )),
        ),
        row(
            state.rtl,
            &tr(lang, "Update interval"),
            select(
                "overlay_interval",
                OVERLAY_INTERVALS,
                &ini("overlay_interval"),
                lang,
            ),
            Some(&hint("How often the numbers of the overlay change.")),
        ),
        section(state.rtl, &tr(lang, "Screenshots")),
        row(
            state.rtl,
            &tr(lang, "F12 in the game"),
            shots.into(),
            Some(&hint(
                "Saves the game's image, without the overlay, as a PNG in the screenshots folder of the saves."
            )),
        ),
    ]
    .spacing(2)
    .into()
}

#[cfg(test)]
mod tests {
    use super::fov_shown;

    #[test]
    fn fov_slider_shows_an_older_ini_inside_100_to_200() {
        assert_eq!(fov_shown(50.0), 100.0);
        assert_eq!(fov_shown(120.0), 120.0);
        assert_eq!(fov_shown(250.0), 200.0);
    }
}
