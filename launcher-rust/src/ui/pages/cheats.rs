//! The Cheats page: the in-game menu's cheats, its multipliers and the free camera.

use iced::widget::{button, column, row as layout, text};
use iced::{Center, Element, Task};
use serde_json::Value;

use crate::core::i18n::tr;
use crate::ui::app::{Message, State};
use crate::ui::follow::{follow, Cause};
use crate::ui::pages::controls::{
    ini_number, FREE_CAMERA_HINT, SHOULDER_CAMERA_HINT, TARGET_LOCK_HINT,
};
use crate::ui::theme;
use crate::ui::widgets::row::actions;
use crate::ui::widgets::{checkbox, row, section};

/// The in-game menu's cheats in its order, which F10 + 1 to 8 follows: (ini key, label, note).
/// A note that only repeats the label is empty (spec 3.3.0 item 9).
const CHEATS: [(&str, &str, &str); 8] = [
    ("cheat_health", "Infinite health", "Health stays full. Only Kratos is protected. Turning it off does not undo past refills."),
    ("cheat_magic", "Infinite magic", ""),
    ("cheat_item", "Infinite item meter", "The item meter (bow, Helios' head, boots) stays full."),
    ("cheat_rage", "Infinite Rage of Sparta", ""),
    ("cheat_orbs", "Max red orbs", ""),
    ("cheat_very_hard", "Unlock Very Hard", "Select Very Hard without completing the game. Does not change existing save difficulty. In-game: enable before opening New Game."),
    ("cheat_double_jumps", "Infinite Double Jumps", "Repeat air jumps without landing. Also available in the in-game Cheats menu."),
    ("auto_qte", "Automatic QTE", "Quick-time prompts answer themselves: single presses, repeated presses, holds and stick rotations."),
];

/// The in-game menu's multipliers, 0.1x to 100x: (ini key, label, note).
const MULTIPLIERS: [(&str, &str, &str); 6] = [
    (
        "red_orb_multiplier",
        "Red orbs",
        "Red orbs gained. Orbs you have and prices stay the same.",
    ),
    (
        "green_orb_multiplier",
        "Green orbs (health)",
        "Health from each green orb. The bar stays within its maximum.",
    ),
    (
        "blue_orb_multiplier",
        "Blue orbs (magic)",
        "Magic from each blue orb. The bar stays within its maximum.",
    ),
    (
        "gold_orb_multiplier",
        "Gold orbs (Rage of Sparta)",
        "Rage of Sparta from each gold orb. The bar stays within its maximum.",
    ),
    ("damage_dealt", "Damage dealt", ""),
    ("damage_taken", "Damage taken", ""),
];

const MULTIPLIER_MIN: f32 = 0.1;
const MULTIPLIER_MAX: f32 = 100.0;
/// Slider positions: the multiplier follows them on a logarithmic scale, as the in-game slider.
const MULTIPLIER_STEPS: f32 = 1000.0;

fn multiplier_text(value: f32) -> String {
    format!("{:.3}", value.clamp(MULTIPLIER_MIN, MULTIPLIER_MAX))
}

/// A multiplier as the in-game menu shows it: a logarithmic 0.1x to 100x slider and a 1x button.
fn multiplier<'a>(key: &'static str, value: f32) -> Element<'a, Message> {
    let value = if value.is_finite() {
        value.clamp(MULTIPLIER_MIN, MULTIPLIER_MAX)
    } else {
        1.0
    };
    let span = (MULTIPLIER_MAX / MULTIPLIER_MIN).ln();
    let position = (value / MULTIPLIER_MIN).ln() / span * MULTIPLIER_STEPS;
    let track = iced::widget::slider(0.0..=MULTIPLIER_STEPS, position, move |at: f32| {
        let chosen = MULTIPLIER_MIN * (at / MULTIPLIER_STEPS * span).exp();
        Message::Set(key.to_string(), Value::String(multiplier_text(chosen)))
    })
    .width(220.0);
    let one = button(text("1x"))
        .style(theme::button_flat)
        .on_press(Message::Set(
            key.to_string(),
            Value::String(multiplier_text(1.0)),
        ));
    layout![track, text(format!("{value:.2}x")), one]
        .spacing(10)
        .align_y(Center)
        .into()
}

/// Turn off all cheats: the original game, every cheat off and every multiplier 1x (#1135).
pub(crate) fn cheats_off(state: &mut State) -> Task<Message> {
    let mut changed = Vec::new();
    for (key, _, _) in CHEATS {
        if state.store.set(key, Value::Bool(false)) {
            changed.push(key);
        }
    }
    for (key, _, _) in MULTIPLIERS {
        if state.store.set(key, Value::String(multiplier_text(1.0))) {
            changed.push(key);
        }
    }
    follow(state, Cause::Keys(&changed))
}

pub fn view(state: &State) -> Element<'_, Message> {
    let lang = state.lang.as_str();
    let note = |english: &str| (!english.is_empty()).then(|| tr(lang, english));
    let mut body = column![].spacing(2);
    for (key, label, hint) in CHEATS {
        body = body.push(checkbox(
            state.rtl,
            key,
            &tr(lang, label),
            state.store.flag(key),
            note(hint).as_deref(),
        ));
    }
    body = body.push(actions(
        state.rtl,
        "cheats off",
        button(text(tr(lang, "Turn off all cheats")))
            .style(theme::button_flat)
            .on_press(Message::CheatsOff)
            .into(),
        Some(&tr(
            lang,
            "Turns off every cheat and sets every multiplier back to 1x: the game as it was made. In game, hold F10 and press 1 to 8 to switch the cheats above, in their order.",
        )),
    ));
    body = body.push(section(state.rtl, &tr(lang, "Multipliers")));
    for (key, label, hint) in MULTIPLIERS {
        body = body.push(row(
            state.rtl,
            &tr(lang, label),
            multiplier(key, ini_number(state, key)),
            note(hint).as_deref(),
        ));
    }
    body = body.push(section(state.rtl, &tr(lang, "Camera")));
    body = body.push(checkbox(
        state.rtl,
        "free_camera",
        &tr(lang, "Free camera"),
        state.store.flag("free_camera"),
        Some(&tr(lang, FREE_CAMERA_HINT)),
    ));
    body = body.push(checkbox(
        state.rtl,
        "shoulder_camera",
        &tr(lang, "Over The Shoulder camera"),
        state.store.flag("shoulder_camera"),
        Some(&tr(lang, SHOULDER_CAMERA_HINT)),
    ));
    body = body.push(checkbox(
        state.rtl,
        "target_lock",
        &tr(lang, "Target lock"),
        state.store.flag("target_lock"),
        Some(&tr(lang, TARGET_LOCK_HINT)),
    ));
    body.into()
}
