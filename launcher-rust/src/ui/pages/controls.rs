//! The Controls page: the in-game button icons, the device, and the table of the chosen device
//! (keyboard & mouse, or gamepad).
//!
//! The edited tables live in `ControlsView`, not in the settings: Task 32's `gather` writes their
//! `control_changes` into `settings.controls`. A key box waits for an input after a click: the next
//! key (`key_pressed`, fed by `Message::Key`), mouse button or wheel turn (`subscription`) is bound
//! with `bind_key`, or the box gives up after `CAPTURE_SECONDS`. Each keyboard row has three boxes: the
//! main input and two optional alternatives that press the same button.

use std::path::PathBuf;
use std::time::Duration;

use iced::keyboard::key::Named;
use iced::keyboard::{self, Key, Location};
use iced::time::Instant;
use iced::widget::{
    button, column, container, mouse_area, pick_list, row as layout, space, text, tooltip,
};
use iced::{event, mouse, window, Center, Element, Event, Fill, Padding, Subscription, Task};
use indexmap::IndexMap;
use serde_json::Value;

use crate::core::control_profiles::{Profile, DEFAULT_PROFILE};
use crate::core::controls::{
    alternative_values, at_defaults, bind_key, control_values, default_input, is_mouse_name,
    sdl_key_name, table_rows, Kind, Slot, CAMERA_ROW, CONTROLS, LOCK_ROW, PAD_STYLES, RAGE_BUTTONS,
};
use crate::core::gpu::connected_gamepad;
use crate::core::i18n::{tr, tr_fmt};
use crate::core::ini::INI_DEFAULTS;
use crate::core::options::{
    AIM_STYLES, GLYPH_KEYS, GLYPH_STYLES, KEY_COLORS, KEY_COLOR_STYLES, MENU_CONFIRM_STYLES,
    STICK_PROMPTS,
};
use crate::core::pad_model::PadModel;
use crate::core::platform::tool::SystemTools;
use crate::core::settings::Settings;
use crate::ui::app::{apply_set, Message, State};
use crate::ui::pages::control_center;
use crate::ui::pages::mapper::MapperMessage;
use crate::ui::pages::Page;
use crate::ui::tasks::blocking;
use crate::ui::theme::{self, palette};
use crate::ui::widgets::button_icon::game_button;
use crate::ui::widgets::pad_diagram::{input_glyph, input_glyph_sized};
use crate::ui::widgets::{
    button_icon, checkbox, min_width, row, section, select, select_pairs_small, slider, SELECT_MIN,
    SELECT_TEXT,
};

/// A waiting key box gives up after this long.
pub const CAPTURE_SECONDS: u64 = 5;

/// The game's buttons as the page names them.
pub const PS_BUTTON_NAMES: &[(&str, &str)] = &[
    ("cross", "Cross"),
    ("circle", "Circle"),
    ("square", "Square"),
    ("triangle", "Triangle"),
    ("l1", "L1"),
    ("r1", "R1"),
    ("l2", "L2"),
    ("r2", "R2"),
    ("l3", "L3"),
    ("r3", "R3"),
    ("options", "Options"),
    ("touchpad_left", "Touchpad left"),
    ("touchpad_right", "Touchpad right"),
    ("up", "D-pad up"),
    ("down", "D-pad down"),
    ("left", "D-pad left"),
    ("right", "D-pad right"),
];

/// The actions of the keyboard & mouse table only.
pub const ACTION_NAMES: &[(&str, &str)] = &[
    ("rage", "Rage of Sparta"),
    ("grab", "Grab"),
    ("dodge", "Dodge"),
    ("weapon_next", "Next weapon"),
    ("weapon_prev", "Previous weapon"),
    ("camera", "Free camera on/off"),
    ("lock", "Target lock"),
    ("move_up", "Move forward"),
    ("move_down", "Move backward"),
    ("move_left", "Move left"),
    ("move_right", "Move right"),
    ("look_up", "Right stick up"),
    ("look_down", "Right stick down"),
    ("look_left", "Right stick left"),
    ("look_right", "Right stick right"),
];

const GLYPH_HINT: &str = "Replaces the PlayStation button icons inside the game with the ones of your controller. Works on a copy of up to three game files in the port's data folder (about 410 MB); your game folder is never changed. Applied when the game starts.";
const SWITCH_CHECK: &str = "Switch attacks on L1 + d-pad and L1 + Cross";
const SWITCH_HINT: &str = "L1 + a d-pad direction switches to that weapon with its switch attack (the weapon in Kratos' hands does its attack again). L1 + Cross does the switch attack of the weapon in his hands instead of cycling to the next weapon. The d-pad alone switches as before. Applied when the game starts.";
const RAGE_CHECK: &str = "Rage of Sparta on one input (L3 + R3 together)";
const KEY_NOTE: &str = "Click a box, then press a key, click a mouse button or turn the wheel (it gives up after {} seconds). An input already used by another button swaps with it; the arrow puts one button back on its default. Rage of Sparta presses L3 and R3 together: tick the box above it to use one input instead of two. Grab presses L1 and Circle together. Dodge evades the way you are moving, or back when standing still. Touchpad right opens the game's pause menu. F1 always opens the port's menu and cannot be bound. Applied when the game starts.";
const STICK_HINT: &str = "Keyboard: enter the rotation with your movement inputs. With default keys, the sequences are A W D / D W A, D S A / A S D and D S A W / A S D W. Remapping movement changes these inputs too. Adaptive mouse: draw the turn with the mouse.";
const DISTANCE_HINT: &str =
    "Adaptive mouse: how far the mouse moves for one step of a rotation. Also in the in-game menu.";
const AIM_STYLE_HINT: &str = "Aiming with the mouse while L2 is held (Head of Helios, Bow of Apollo). Relative: the stick follows the movement and goes back to neutral when the mouse stops. Absolute: where the mouse was when L2 was pressed is the centre, and the stick points from it to the mouse. Also in the in-game menu.";
const SENSITIVITY_HINT: &str = "Aiming with the mouse while L2 is held: lower needs more mouse movement for the same stick, higher less. Also in the in-game menu.";
const MOUSE_LOCK_HINT: &str = "While you play, the mouse stays in the game window, so a click cannot land on another monitor or app. The in-game menu and switching windows get it back. Also in the in-game menu.";
pub const FREE_CAMERA_HINT: &str = "The right stick or the mouse turns the camera all the way around Kratos and Kratos moves the way the camera looks; L1 + right stick dodges. In play, the Free camera key (G by default) or a tap of L3 on the gamepad switches it off and on, for boss fights; quick-time events and the game's camera cuts go back to the game's camera. Also in the in-game menu.";
pub const SHOULDER_CAMERA_HINT: &str = "The camera stays close behind Kratos, over his shoulder, and the right stick or the mouse turns it freely; it takes the place of the free camera. The Free camera key (G by default) or a tap of L3 on the gamepad switches it off and on; quick-time events, cutscenes and the largest fights use the game's camera. Also in the in-game menu.";
pub const TARGET_LOCK_HINT: &str = "For the Over The Shoulder camera. The Target lock key (T by default) or a tap of R3 on the gamepad keeps the camera on an enemy, with a mark on it; the right stick or the mouse goes to the next one at that side, and the same key lets it go. Also in the in-game menu.";
const VIBRATION_HINT: &str = "Strength of the gamepad's vibration; 0% turns it off.";
const CONFIRM_HINT: &str = "Which button confirms choices in save/load dialogs and menu lists. Default: Cross confirms, Circle cancels. Swapped: Circle confirms, Cross cancels. Does not change gameplay or combat controls.";
const PAD_NOTE: &str = "Touchpad right opens the game's pause menu. Touchpad left (photo mode) is L1 + Touchpad right, or a button of its own if you choose one. R3+L2 always opens the port's menu. Applied when the game starts.";
const DEADZONE_HINT: &str = "How far a stick must move before the game sees it. Raise it if the camera or Kratos moves by itself. 0% is the game's own stick. Applied when the game starts.";

/// Side of a button icon.
const ICON_SIZE: f32 = 28.0;
/// Width of a key box. Three boxes must leave the row's title two readable lines at 1280x800.
const BOX_WIDTH: f32 = 144.0;
const MOUSE_ICON: f32 = 28.0;
/// What an empty alternative box says.
const ALTERNATIVE_EMPTY: &str = "(alternative)";
const SECOND_ALTERNATIVE_EMPTY: &str = "(2nd alternative)";
const ALTERNATIVE_NOTE: &str = "The second and third boxes of a row are alternative inputs for the same button: keep Square on the left mouse button for combat and add J and Keypad 4 for the minigames, for example. \"Clear input\" empties the main box, the × button next to a box empties that alternative, and the arrow puts the row back on its default with no alternatives.";
const KEY_COLORS_HINT: &str = "Colour of the key labels of Cross, Circle, Square and Triangle on the keyboard icons, the Muses' lyre included; every other icon keeps its colour. PlayStation colors are the symbols' own colours; Custom picks one for each button. Applied when the game starts.";
const GLYPH_KEYS_HINT: &str = "Which input the keyboard icons in the game show for a button that has an alternative: its main key, its alternative key on every icon, or its alternative key only on the Muses' lyre while the other icons keep the main key. A button without an alternative always shows its main input. Applied when the game starts.";

/// The device whose table the page shows; both keep working in the game.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Device {
    #[default]
    Keyboard,
    Gamepad,
}

impl Device {
    /// The Python launcher's `CONTROL_DEVICES` order.
    pub const ALL: [Device; 2] = [Device::Keyboard, Device::Gamepad];

    /// The value saved as `controls_device`.
    pub fn value(self) -> &'static str {
        match self {
            Device::Keyboard => "keyboard",
            Device::Gamepad => "gamepad",
        }
    }

    /// The English radio label, which is also the translation key.
    pub fn label_en(self) -> &'static str {
        match self {
            Device::Keyboard => "Keyboard & mouse",
            Device::Gamepad => "Gamepad",
        }
    }

    pub fn from_value(value: &str) -> Option<Device> {
        Device::ALL
            .into_iter()
            .find(|device| device.value() == value)
    }
}

/// The page's edits: the device, both tables and the key box that waits for an input.
#[derive(Debug, Clone)]
pub struct ControlsView {
    pub device: Device,
    /// Whether the player chose the device; an untouched first choice follows the gamepad probe.
    pub device_chosen: bool,
    /// Keyboard & mouse input by game button (`table_rows(Kind::Key)`).
    // Task 32: `gather` writes `control_changes` of `key` and `pad` into `settings.controls`.
    pub key: IndexMap<String, String>,
    /// Alternative input by game button; a button without one has no entry.
    pub key_alt: IndexMap<String, String>,
    /// The second alternative input, kept like `key_alt`.
    pub key_alt2: IndexMap<String, String>,
    /// SDL gamepad button by game button (`CONTROLS`); empty for a Touchpad left left on L1 +
    /// Touchpad right.
    pub pad: IndexMap<String, String>,
    pub pad_style: String,
    /// The controller the picture shows.
    pub pad_model: PadModel,
    /// The game button whose key box waits for an input.
    pub capturing: Option<String>,
    /// Which of its three boxes waits.
    pub capturing_slot: Slot,
    pub capture_started: Option<Instant>,
    /// Whether the first open already looked for a gamepad.
    pub gamepad_probe_started: bool,
    /// The game button that waits for a press on the pad.
    pub pad_capturing: Option<String>,
    pub pad_capture_started: Option<Instant>,
    /// Keys and mouse buttons held, for the keyboard picture.
    pub held: Vec<String>,
    /// Why the pad could not be read.
    pub live_error: Option<String>,
    /// The saved profiles, the one chosen, and the name box.
    pub profiles: IndexMap<String, Profile>,
    pub profile: String,
    pub profile_name: String,
    /// Whether the name box is open.
    pub profile_naming: bool,
    /// The profile file could not be read, so it must not be replaced.
    pub profiles_damaged: bool,
    /// The last thing the page has to say.
    pub status: String,
}

impl ControlsView {
    /// The saved tables, device and controller type (Python `build_controls`).
    pub fn new(settings: &Settings) -> ControlsView {
        let null = Value::Null;
        let saved = settings.get("controls").unwrap_or(&null);
        let style = settings.get_str("pad_style");
        let pad_style = if PAD_STYLES.iter().any(|(known, _)| *known == style) {
            style
        } else {
            "playstation".to_string()
        };
        let device = Device::from_value(&settings.get_str("controls_device"));
        ControlsView {
            device: device.unwrap_or_default(),
            device_chosen: device.is_some(),
            key: table(saved, Kind::Key),
            key_alt: alternative_values(saved, Slot::Alternative),
            key_alt2: alternative_values(saved, Slot::SecondAlternative),
            pad: table(saved, Kind::Pad),
            pad_model: PadModel::saved(&settings.get_str("pad_art"), &pad_style),
            pad_style,
            capturing: None,
            capturing_slot: Slot::Main,
            capture_started: None,
            gamepad_probe_started: false,
            pad_capturing: None,
            pad_capture_started: None,
            held: Vec::new(),
            live_error: None,
            profiles: IndexMap::new(),
            profile: DEFAULT_PROFILE.to_string(),
            profile_name: String::new(),
            profile_naming: false,
            profiles_damaged: false,
            status: String::new(),
        }
    }
}

impl ControlsView {
    /// The main inputs, the alternatives and the second alternatives, as `bind_key` takes them.
    fn key_tables(&mut self) -> [&mut IndexMap<String, String>; 3] {
        [&mut self.key, &mut self.key_alt, &mut self.key_alt2]
    }
}

/// Every row of a table on its saved input, or on its default (`""` when it has none).
fn table(saved: &Value, kind: Kind) -> IndexMap<String, String> {
    let chosen = control_values(saved, kind);
    table_rows(kind)
        .into_iter()
        .map(|row| {
            let value = chosen
                .get(row.button)
                .cloned()
                .unwrap_or_else(|| default_input(row, kind).unwrap_or_default().to_string());
            (row.button.to_string(), value)
        })
        .collect()
}

/// Controls page events.
#[derive(Debug, Clone)]
pub enum ControlsMessage {
    Device(Device),
    /// A key box was clicked: it waits for an input for this game button.
    Capture(String, Slot),
    /// The input (SDL name) the waiting box of this game button got.
    Captured(String, Slot, String),
    /// The waiting box gives up (Python `finish`): its time ran out, the window lost the focus,
    /// or a mouse button without an input name was pressed.
    CaptureTimeout,
    /// The arrow of a row: that button back on its default, without alternatives.
    ResetKey(String),
    /// "Clear input" of a row: that button's main input on none, or an alternative dropped.
    Clear(String, Slot),
    ResetTable(Kind),
    /// A controller picked by hand; it stops following the connected one.
    PadModel(PadModel),
    /// A gamepad box: the game button and the SDL gamepad button chosen for it.
    PadPick(String, String),
    /// What the probe of the first open found.
    GamepadDetected(bool),
    /// The "Automatic" controller type.
    PadStyleAuto,
    /// A click on the picture, with the input's SDL name.
    PartPressed(String),
    /// The pad's clock.
    LivePoll,
    /// A key or mouse button went down or up.
    Held(String, bool),
    MeasureDrift,
    ApplyDrift,
    /// The test of a motor: left when true.
    Rumble(bool),
    ProfilePick(String),
    ProfileName(String),
    ProfileNaming,
    ProfileSave,
    ProfileDelete,
    ProfileImport,
    ProfileExport,
    ProfileImported(Option<PathBuf>),
    ProfileExported(Option<PathBuf>),
}

pub fn update(state: &mut State, message: ControlsMessage) -> Task<Message> {
    match message {
        ControlsMessage::Device(device) => {
            show_device(state, device);
            state.controls.device_chosen = true;
            control_center::open_live(state);
            return apply_set(state, "controls_device", Value::from(device.value()));
        }
        ControlsMessage::Capture(button, slot) => {
            let now = Instant::now();
            state.now = now;
            state.controls.capturing = Some(button);
            state.controls.capturing_slot = slot;
            state.controls.capture_started = Some(now);
        }
        // An input that arrives for a box no longer waiting binds nothing.
        ControlsMessage::Captured(button, slot, name) => {
            if state.controls.capturing.as_deref() == Some(button.as_str())
                && state.controls.capturing_slot == slot
            {
                let view = &mut state.controls;
                bind_key(view.key_tables(), &button, slot, &name);
                stop_capture(state);
            }
        }
        ControlsMessage::CaptureTimeout => stop_capture(state),
        ControlsMessage::ResetKey(button) => {
            if let Some(row) = table_rows(Kind::Key)
                .into_iter()
                .find(|row| row.button == button)
            {
                let default = default_input(row, Kind::Key).unwrap_or_default();
                let view = &mut state.controls;
                view.key_alt.shift_remove(&button);
                view.key_alt2.shift_remove(&button);
                bind_key(view.key_tables(), &button, Slot::Main, default);
            }
        }
        ControlsMessage::Clear(button, slot) => {
            let view = &mut state.controls;
            bind_key(view.key_tables(), &button, slot, "None");
        }
        ControlsMessage::ResetTable(kind) => {
            if kind == Kind::Key {
                state.controls.key_alt.clear();
                state.controls.key_alt2.clear();
            }
            let values = match kind {
                Kind::Key => &mut state.controls.key,
                Kind::Pad => &mut state.controls.pad,
            };
            for row in table_rows(kind) {
                if let Some(value) = values.get_mut(row.button) {
                    *value = default_input(row, kind).unwrap_or_default().to_string();
                }
            }
        }
        ControlsMessage::PadModel(model) => {
            state.controls.pad_model = model;
            state.controls.pad_style = model.style().to_string();
            return Task::batch([
                apply_set(state, "pad_style_auto", Value::Bool(false)),
                apply_set(state, "pad_art", Value::from(model.value())),
                apply_set(state, "pad_style", Value::from(model.style())),
            ]);
        }
        ControlsMessage::PadStyleAuto => {
            return apply_set(state, "pad_style_auto", Value::Bool(true));
        }
        ControlsMessage::PartPressed(part) => return control_center::part_pressed(state, &part),
        ControlsMessage::LivePoll => control_center::poll(state),
        ControlsMessage::Held(input, down) => {
            state.controls.held.retain(|known| *known != input);
            if down {
                state.controls.held.push(input);
            }
        }
        ControlsMessage::MeasureDrift => control_center::measure_drift(state),
        ControlsMessage::ApplyDrift => return control_center::apply_drift(state),
        ControlsMessage::Rumble(left) => control_center::rumble(state, left),
        ControlsMessage::ProfilePick(name) => return control_center::pick_profile(state, &name),
        ControlsMessage::ProfileName(name) => state.controls.profile_name = name,
        ControlsMessage::ProfileNaming => state.controls.profile_naming = true,
        ControlsMessage::ProfileSave => control_center::save_profile(state),
        ControlsMessage::ProfileDelete => control_center::delete_profile(state),
        ControlsMessage::ProfileImport => return control_center::import_dialog(),
        ControlsMessage::ProfileExport => return control_center::export_dialog(state),
        ControlsMessage::ProfileImported(path) => return control_center::imported(state, path),
        ControlsMessage::ProfileExported(path) => control_center::exported(state, path),
        ControlsMessage::PadPick(button, name) => {
            if let Some(value) = state.controls.pad.get_mut(&button) {
                *value = name;
            }
        }
        ControlsMessage::GamepadDetected(found) => {
            if found && !state.controls.device_chosen {
                show_device(state, Device::Gamepad);
                control_center::open_live(state);
            }
        }
    }
    Task::none()
}

/// Shows a device's section. The keyboard table's waiting box gives up when it hides, so no
/// click is bound to a box out of sight.
fn show_device(state: &mut State, device: Device) {
    if device != Device::Keyboard {
        stop_capture(state);
    } else {
        control_center::close_live(state);
    }
    state.controls.held.clear();
    state.controls.device = device;
}

fn stop_capture(state: &mut State) {
    state.controls.capturing = None;
    state.controls.capture_started = None;
}

/// The first open without a chosen device looks for a gamepad, once, in the background.
pub fn opened(state: &mut State) -> Task<Message> {
    control_center::load_profiles(state);
    control_center::open_live(state);
    if state.controls.device_chosen || state.controls.gamepad_probe_started {
        return Task::none();
    }
    state.controls.gamepad_probe_started = true;
    let paths = state.paths.clone();
    blocking(move || connected_gamepad(&SystemTools, &paths, &|key| std::env::var(key).ok()))
        .map(|found| Message::Controls(ControlsMessage::GamepadDetected(found.unwrap_or(false))))
}

/// A key pressed while a box waits: its SDL name binds it; a key that cannot be bound leaves the
/// box waiting.
pub fn key_pressed(state: &mut State, key: &Key, location: Location) -> Task<Message> {
    let Some(button) = state.controls.capturing.clone() else {
        return Task::none();
    };
    let slot = state.controls.capturing_slot;
    match neutral_key_name(key, location).and_then(|name| sdl_key_name(&name)) {
        Some(name) => update(state, ControlsMessage::Captured(button, slot, name)),
        None => Task::none(),
    }
}

/// Gives up on the waiting box `CAPTURE_SECONDS` after it started.
pub fn tick(state: &mut State, at: Instant) {
    let expired = state.controls.capture_started.is_some_and(|started| {
        at.saturating_duration_since(started) >= Duration::from_secs(CAPTURE_SECONDS)
    });
    if expired && state.controls.capturing.is_some() {
        let _ = update(state, ControlsMessage::CaptureTimeout);
    }
}

/// While a box waits: mouse buttons and wheel turns, as its input.
pub fn subscription(state: &State) -> Subscription<Message> {
    if state.page != Page::Controls {
        return Subscription::none();
    }
    let live = match state.controls.device {
        Device::Keyboard => event::listen_with(|event: Event, _, _| held_input(&event))
            .map(|(input, down)| Message::Controls(ControlsMessage::Held(input, down))),
        Device::Gamepad if state.live_pad.is_some() => iced::time::every(control_center::POLL)
            .map(|_| Message::Controls(ControlsMessage::LivePoll)),
        Device::Gamepad => Subscription::none(),
    };
    Subscription::batch([live, capture_subscription(state)])
}

/// Whether the keyboard picture is on screen.
pub fn shows_keys(state: &State) -> bool {
    state.page == Page::Controls && state.controls.device == Device::Keyboard
}

/// A key or mouse button that went down or up, with its input name, for the keyboard picture.
pub fn held_input(event: &Event) -> Option<(String, bool)> {
    let key_name = |key: &Key, location: Location| {
        neutral_key_name(key, location).and_then(|name| sdl_key_name(&name))
    };
    match event {
        Event::Keyboard(keyboard::Event::KeyPressed { key, location, .. }) => {
            Some((key_name(key, *location)?, true))
        }
        Event::Keyboard(keyboard::Event::KeyReleased { key, location, .. }) => {
            Some((key_name(key, *location)?, false))
        }
        Event::Mouse(mouse::Event::ButtonPressed(button)) => {
            Some((mouse_button(*button)?.to_string(), true))
        }
        Event::Mouse(mouse::Event::ButtonReleased(button)) => {
            Some((mouse_button(*button)?.to_string(), false))
        }
        _ => None,
    }
}

fn mouse_button(button: mouse::Button) -> Option<&'static str> {
    Some(match button {
        mouse::Button::Left => "Mouse Left",
        mouse::Button::Middle => "Mouse Middle",
        mouse::Button::Right => "Mouse Right",
        mouse::Button::Back => "Mouse Back",
        mouse::Button::Forward => "Mouse Forward",
        mouse::Button::Other(_) => return None,
    })
}

fn capture_subscription(state: &State) -> Subscription<Message> {
    let Some(button) = state.controls.capturing.clone() else {
        return Subscription::none();
    };
    event::listen_with(
        |event: Event, _status: event::Status, _window: window::Id| mouse_input(&event),
    )
    .with((button, state.controls.capturing_slot))
    .map(|((button, slot), input)| {
        Message::Controls(match input {
            MouseInput::Bind(name) => ControlsMessage::Captured(button, slot, name.to_string()),
            MouseInput::GiveUp => ControlsMessage::CaptureTimeout,
        })
    })
}

/// While a box waits, a layer over the whole window takes the clicks and the wheel (the Python's
/// `grab_set`): they reach the box through `subscription`, and nothing under the layer reacts, so
/// a click on the box itself does not start it waiting again. The idle cursor keeps the hover
/// look of the widgets under it off.
pub fn input_catcher<'a>() -> Element<'a, Message> {
    mouse_area(container(space()).width(Fill).height(Fill))
        .on_press(Message::Noop)
        .on_scroll(|_| Message::Noop)
        .interaction(mouse::Interaction::Idle)
        .into()
}

/// What a mouse event does to the waiting box.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MouseInput {
    /// The input it binds.
    Bind(&'static str),
    /// A button without an input name: the box gives up (Python `clicked` -> `finish`).
    GiveUp,
}

/// A mouse button press or a wheel turn as the waiting box's input (Python `TK_TO_MOUSE`,
/// `mouse_name`); `None` for any other event.
pub fn mouse_input(event: &Event) -> Option<MouseInput> {
    let name = match event {
        Event::Mouse(mouse::Event::ButtonPressed(button)) => match mouse_button(*button) {
            Some(name) => name,
            None => return Some(MouseInput::GiveUp),
        },
        Event::Mouse(mouse::Event::WheelScrolled { delta }) => {
            let (mouse::ScrollDelta::Lines { y, .. } | mouse::ScrollDelta::Pixels { y, .. }) =
                delta;
            if *y > 0.0 {
                "Wheel Up"
            } else if *y < 0.0 {
                "Wheel Down"
            } else {
                return None;
            }
        }
        _ => return None,
    };
    Some(MouseInput::Bind(name))
}

const FUNCTION_KEYS: [Named; 24] = [
    Named::F1,
    Named::F2,
    Named::F3,
    Named::F4,
    Named::F5,
    Named::F6,
    Named::F7,
    Named::F8,
    Named::F9,
    Named::F10,
    Named::F11,
    Named::F12,
    Named::F13,
    Named::F14,
    Named::F15,
    Named::F16,
    Named::F17,
    Named::F18,
    Named::F19,
    Named::F20,
    Named::F21,
    Named::F22,
    Named::F23,
    Named::F24,
];

/// The neutral name `sdl_key_name` reads for an iced key (the Python's `TK_TO_SDL_KEYS` inputs),
/// or `None` for a key without one. Characters come as typed, ASCII letters upper-cased.
pub fn neutral_key_name(key: &Key, location: Location) -> Option<String> {
    match key {
        Key::Character(typed) if location == Location::Numpad => keypad_character(typed.as_str()),
        Key::Character(typed) if typed.as_str() == " " => Some("Space".to_string()),
        Key::Character(typed) => Some(typed.as_str().to_ascii_uppercase()),
        Key::Named(named) if location == Location::Numpad => {
            keypad_named(*named).or_else(|| named_key(*named, location))
        }
        Key::Named(named) => named_key(*named, location),
        Key::Unidentified => None,
    }
}

/// A numpad key that types a character (Num Lock on).
fn keypad_character(typed: &str) -> Option<String> {
    match typed {
        "+" | "-" | "*" | "/" => Some(format!("Keypad {typed}")),
        // The decimal key types a comma on some layouts; it is the same key (Tk's KP_Decimal).
        "." | "," => Some("Keypad .".to_string()),
        digit if digit.len() == 1 && digit.bytes().all(|byte| byte.is_ascii_digit()) => {
            Some(format!("Keypad {digit}"))
        }
        _ => None,
    }
}

/// Enter and, with Num Lock off, the other names the numpad reports; SDL sees the keypad keys.
fn keypad_named(named: Named) -> Option<String> {
    let name = match named {
        Named::Enter => "Keypad Enter",
        Named::Insert => "Keypad 0",
        Named::End => "Keypad 1",
        Named::ArrowDown => "Keypad 2",
        Named::PageDown => "Keypad 3",
        Named::ArrowLeft => "Keypad 4",
        Named::Clear => "Keypad 5",
        Named::ArrowRight => "Keypad 6",
        Named::Home => "Keypad 7",
        Named::ArrowUp => "Keypad 8",
        Named::PageUp => "Keypad 9",
        Named::Delete => "Keypad .",
        _ => return None,
    };
    Some(name.to_string())
}

fn named_key(named: Named, location: Location) -> Option<String> {
    let side = |left: &'static str, right: &'static str| {
        if location == Location::Right {
            right
        } else {
            left
        }
    };
    let name = match named {
        Named::Space => "Space",
        Named::Enter => "Return",
        Named::Tab => "Tab",
        Named::Backspace => "Backspace",
        Named::Delete => "Delete",
        Named::Escape => "Escape",
        Named::Home => "Home",
        Named::End => "End",
        Named::PageUp => "PageUp",
        Named::PageDown => "PageDown",
        Named::CapsLock => "CapsLock",
        Named::NumLock => "Numlock",
        Named::ScrollLock => "ScrollLock",
        Named::Pause => "Pause",
        Named::ContextMenu => "Application",
        Named::ArrowUp => "Up",
        Named::ArrowDown => "Down",
        Named::ArrowLeft => "Left",
        Named::ArrowRight => "Right",
        Named::Shift => side("Left Shift", "Right Shift"),
        Named::Control => side("Left Ctrl", "Right Ctrl"),
        Named::Alt => side("Left Alt", "Right Alt"),
        // AltGr is the right Alt key (Tk's Alt_R, SDL's RALT).
        Named::AltGraph => "Right Alt",
        _ => {
            return FUNCTION_KEYS
                .iter()
                .position(|key| *key == named)
                .map(|index| format!("F{}", index + 1))
        }
    };
    Some(name.to_string())
}

/// The id of the "Clear input" button of a keyboard row.
pub fn clear_id(button: &str) -> iced::widget::Id {
    iced::widget::Id::from(format!("controls-clear: {button}"))
}

/// The id of the button that drops the alternative of a keyboard row.
pub fn clear_alternative_id(button: &str) -> iced::widget::Id {
    iced::widget::Id::from(format!("controls-clear-alternative: {button}"))
}

/// The id of the button that drops the second alternative of a keyboard row.
pub fn clear_second_alternative_id(button: &str) -> iced::widget::Id {
    iced::widget::Id::from(format!("controls-clear-second-alternative: {button}"))
}

/// The English name of a game button or action, which is also the translation key.
pub(crate) fn button_name(button: &'static str) -> &'static str {
    PS_BUTTON_NAMES
        .iter()
        .chain(ACTION_NAMES)
        .find(|(name, _)| *name == button)
        .map_or(button, |(_, english)| *english)
}

/// `button_name` of a game button held as text.
pub(crate) fn button_name_of(button: &str) -> &'static str {
    PS_BUTTON_NAMES
        .iter()
        .chain(ACTION_NAMES)
        .find(|(name, _)| *name == button)
        .map_or("", |(_, english)| *english)
}

/// The game button's icon as `(icon, style)`: its PlayStation button, a pill for the two-button
/// actions (Rage of Sparta, Grab), a D-pad pill for the weapon cycle, the left stick for the
/// movement rows and the right stick labelled RS for Dodge and the look rows.
fn game_icon(button: &str) -> (&'static str, &'static str) {
    match (game_button(button), button) {
        (Some(sdl), _) => (sdl, "playstation"),
        (None, "rage") => ("label:L3+R3", "playstation"),
        (None, "grab") => ("label:L1+O", "playstation"),
        (None, "weapon_next" | "weapon_prev") => ("label:D-PAD", "playstation"),
        (None, move_stick) if move_stick.starts_with("move_") => ("leftstick", "xbox"),
        _ => ("rightstick", "xbox"),
    }
}

/// One row of the keyboard & mouse table as the page draws it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KeyRow {
    pub button: &'static str,
    pub title: String,
    /// What the key box shows: the input, `(none)`, or the countdown while it waits.
    pub input: String,
    /// What the alternative box shows: the input, a hint when there is none, or the countdown.
    pub alternative: String,
    /// Whether the row has an alternative to drop.
    pub has_alternative: bool,
    /// What the second alternative box shows, like `alternative`.
    pub second_alternative: String,
    /// Whether the row has a second alternative to drop.
    pub has_second_alternative: bool,
    /// Off for L3 and R3 while Rage of Sparta is on one input, and for the Rage row otherwise.
    pub enabled: bool,
}

/// The rows of the keyboard & mouse table; `view` draws them.
pub fn key_rows(state: &State, lang: &str) -> Vec<KeyRow> {
    let combined = state.store.flag("rage_one_input");
    table_rows(Kind::Key)
        .into_iter()
        .map(|row| {
            let enabled = if row.button == "rage" {
                combined
            } else {
                !(combined && RAGE_BUTTONS.contains(&row.button))
            };
            KeyRow {
                button: row.button,
                title: tr(lang, button_name(row.button)),
                input: key_box_text(state, lang, row.button, Slot::Main),
                alternative: key_box_text(state, lang, row.button, Slot::Alternative),
                has_alternative: state.controls.key_alt.contains_key(row.button),
                second_alternative: key_box_text(state, lang, row.button, Slot::SecondAlternative),
                has_second_alternative: state.controls.key_alt2.contains_key(row.button),
                enabled,
            }
        })
        .collect()
}

fn key_box_text(state: &State, lang: &str, button: &str, slot: Slot) -> String {
    let view = &state.controls;
    if view.capturing.as_deref() == Some(button) && view.capturing_slot == slot {
        let waited = view.capture_started.map_or(0, |started| {
            state.now.saturating_duration_since(started).as_secs()
        });
        let left = CAPTURE_SECONDS.saturating_sub(waited).max(1);
        return format!("{} ({left})", tr(lang, "Press a key or mouse"));
    }
    let (inputs, empty) = match slot {
        Slot::Main => (&view.key, "(none)"),
        Slot::Alternative => (&view.key_alt, ALTERNATIVE_EMPTY),
        Slot::SecondAlternative => (&view.key_alt2, SECOND_ALTERNATIVE_EMPTY),
    };
    match inputs.get(button).map(String::as_str) {
        None | Some("" | "None") => tr(lang, empty),
        Some(input) => input.to_string(),
    }
}

/// What a row of the gamepad table offers: a drop-down over `(SDL name, label)` pairs; `current`
/// is the label shown, and a fixed text when there are no pairs.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PadChoice {
    pub pairs: Vec<(String, String)>,
    pub current: String,
}

/// One row of the gamepad table as the page draws it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PadRow {
    pub button: &'static str,
    pub title: String,
    /// The SDL button of the gamepad column's icon, in the chosen controller type.
    pub icon: String,
    pub choice: PadChoice,
}

/// SDL gamepad button and its label in a controller type, in `lang` (Python `pad_labels`).
pub fn pad_labels(style: &str, lang: &str) -> Vec<(String, String)> {
    PAD_STYLES
        .iter()
        .find(|(known, _)| *known == style)
        .map(|(_, labels)| {
            labels
                .iter()
                .map(|(name, label)| (name.to_string(), tr(lang, label)))
                .collect()
        })
        .unwrap_or_default()
}

/// The rows of the gamepad table; `view` draws them.
pub fn pad_rows(state: &State, lang: &str) -> Vec<PadRow> {
    let view = &state.controls;
    let pairs = pad_labels(&view.pad_style, lang);
    let mut rows: Vec<PadRow> = CONTROLS
        .iter()
        .map(|row| {
            let chosen = view.pad.get(row.button).cloned().unwrap_or_default();
            // L2/R2 show their trigger, Touchpad left the touchpad.
            let icon = if chosen.is_empty() {
                game_button(row.button).unwrap_or_default().to_string()
            } else {
                chosen.clone()
            };
            // Touchpad left can stay on the combination it has by default.
            let mut pairs = pairs.clone();
            if row.button == "touchpad_left" {
                pairs.insert(0, (String::new(), tr(lang, "L1 + Touchpad right")));
            }
            let choice = PadChoice {
                current: pairs
                    .iter()
                    .find(|(name, _)| *name == chosen)
                    .map_or(chosen, |(_, label)| label.clone()),
                pairs,
            };
            PadRow {
                button: row.button,
                title: tr(lang, button_name(row.button)),
                icon,
                choice,
            }
        })
        .collect();
    // The camera's switches are taps of a stick's click alone, not remapped (it still reaches the game).
    for (row, icon, tap) in [
        (&CAMERA_ROW, "leftstick", "Tap L3"),
        (&LOCK_ROW, "rightstick", "Tap R3"),
    ] {
        rows.push(PadRow {
            button: row.button,
            title: tr(lang, button_name(row.button)),
            icon: icon.to_string(),
            choice: PadChoice {
                pairs: Vec::new(),
                current: tr(lang, tap),
            },
        });
    }
    rows
}

/// Choosing `label` in the gamepad box of `button`: its SDL name, or the label itself when no
/// pair has it (Python `pad_name`).
pub fn pad_pick(button: &str, pairs: &[(String, String)], label: &str) -> Message {
    let name = pairs
        .iter()
        .find(|(_, known)| known == label)
        .map_or(label, |(name, _)| name.as_str());
    Message::Controls(ControlsMessage::PadPick(
        button.to_string(),
        name.to_string(),
    ))
}

/// An ini number, or its default when it is not one.
pub(crate) fn ini_number(state: &State, key: &str) -> f32 {
    let parse = |text: &str| text.trim().parse::<f32>().ok();
    parse(&state.store.text(key))
        .or_else(|| {
            INI_DEFAULTS
                .iter()
                .find(|(name, _)| *name == key)
                .and_then(|(_, text)| parse(text))
        })
        .unwrap_or_default()
}

fn note<'a>(body: String) -> Element<'a, Message> {
    container(text(body).size(13).style(theme::text_muted))
        .padding(Padding::ZERO.top(4))
        .into()
}

/// A radio of the page drawn as a flat button; the chosen one reads like the active tab.
fn radio<'a>(label: String, active: bool, message: Message) -> Element<'a, Message> {
    button(text(label))
        .style(move |theme, status| {
            let mut style = theme::button_flat(theme, status);
            if active {
                style.text_color = palette::RED_HI;
                style.border.color = palette::RED_HI;
            }
            style
        })
        .on_press(message)
        .into()
}

/// The reset of the `kind` table: off while the table already holds the defaults, so a click,
/// whose rows may be out of sight, still shows that it acted.
fn reset_button<'a>(state: &State, label: String, kind: Kind) -> Element<'a, Message> {
    let (values, has_alternatives) = match kind {
        Kind::Key => (
            &state.controls.key,
            !state.controls.key_alt.is_empty() || !state.controls.key_alt2.is_empty(),
        ),
        Kind::Pad => (&state.controls.pad, false),
    };
    let reset = (has_alternatives || !at_defaults(values, kind))
        .then_some(Message::Controls(ControlsMessage::ResetTable(kind)));
    container(
        button(text(label))
            .style(theme::button_flat)
            .on_press_maybe(reset),
    )
    .padding(Padding::ZERO.top(14))
    .into()
}

/// A mouse input shows its icon in the box, with the name as a tooltip; any other input is text.
fn input_face<'a>(label: String, muted: bool) -> Element<'a, Message> {
    if is_mouse_name(&label) {
        if let Some(icon) = input_glyph_sized(&label, MOUSE_ICON) {
            return tooltip(
                container(icon).center_x(Fill),
                container(text(label))
                    .padding(4)
                    .style(theme::container_card),
                tooltip::Position::Top,
            )
            .into();
        }
    }
    let label = text(label);
    if muted {
        label.style(theme::text_muted).into()
    } else {
        label.into()
    }
}

/// The key icon beside a box; a mouse input has its icon inside the box instead.
fn side_glyph<'a>(input: &str) -> Option<Element<'a, Message>> {
    if is_mouse_name(input) {
        None
    } else {
        input_glyph(input)
    }
}

fn key_line<'a>(row: KeyRow, lang: &str) -> Element<'a, Message> {
    let (icon, style) = game_icon(row.button);
    let glyph = side_glyph(&row.input);
    let alternative_glyph = side_glyph(&row.alternative);
    let second_glyph = side_glyph(&row.second_alternative);
    let mut input = button(input_face(row.input, false))
        .width(BOX_WIDTH)
        .style(theme::button_flat);
    let mut reset = button(text("\u{21a9}")).style(theme::button_flat);
    let mut clear = button(text(tr(lang, "Clear input"))).style(theme::button_flat);
    let mut alternative = button(input_face(row.alternative, !row.has_alternative))
        .width(BOX_WIDTH)
        .style(theme::button_flat);
    let mut clear_alternative = button(text("\u{00d7}")).style(theme::button_flat);
    let mut second = button(input_face(
        row.second_alternative,
        !row.has_second_alternative,
    ))
    .width(BOX_WIDTH)
    .style(theme::button_flat);
    let mut clear_second = button(text("\u{00d7}")).style(theme::button_flat);
    if row.enabled {
        let button = row.button.to_string();
        input = input.on_press(Message::Controls(ControlsMessage::Capture(
            button.clone(),
            Slot::Main,
        )));
        alternative = alternative.on_press(Message::Controls(ControlsMessage::Capture(
            button.clone(),
            Slot::Alternative,
        )));
        second = second.on_press(Message::Controls(ControlsMessage::Capture(
            button.clone(),
            Slot::SecondAlternative,
        )));
        reset = reset.on_press(Message::Controls(ControlsMessage::ResetKey(button.clone())));
        clear = clear.on_press(Message::Controls(ControlsMessage::Clear(
            button.clone(),
            Slot::Main,
        )));
        if row.has_alternative {
            clear_alternative = clear_alternative.on_press(Message::Controls(
                ControlsMessage::Clear(button.clone(), Slot::Alternative),
            ));
        }
        if row.has_second_alternative {
            clear_second = clear_second.on_press(Message::Controls(ControlsMessage::Clear(
                button,
                Slot::SecondAlternative,
            )));
        }
    }
    let mut line = layout![
        button_icon(icon, style, ICON_SIZE),
        text(row.title).width(Fill),
        glyph.unwrap_or_else(|| space().width(28).into()),
        input,
    ];
    if let Some(glyph) = alternative_glyph {
        line = line.push(glyph);
    }
    line = line
        .push(alternative)
        .push(container(clear_alternative).id(clear_alternative_id(row.button)));
    if let Some(glyph) = second_glyph {
        line = line.push(glyph);
    }
    line.push(second)
        .push(container(clear_second).id(clear_second_alternative_id(row.button)))
        .push(reset)
        .push(container(clear).id(clear_id(row.button)))
        .spacing(6)
        .align_y(Center)
        .into()
}

fn pad_line<'a>(row: PadRow, pad_style: &str) -> Element<'a, Message> {
    let (icon, style) = game_icon(row.button);
    let PadChoice { pairs, current } = row.choice;
    let labels: Vec<String> = pairs.iter().map(|(_, label)| label.clone()).collect();
    let button = row.button;
    let choice: Element<'a, Message> = if pairs.is_empty() {
        text(current).style(theme::text_muted).into()
    } else {
        min_width(
            SELECT_MIN,
            pick_list(labels, Some(current), move |label: String| {
                pad_pick(button, &pairs, &label)
            })
            .text_size(SELECT_TEXT)
            .style(theme::pick_list_dark),
        )
        .into()
    };
    layout![
        button_icon(icon, style, ICON_SIZE),
        text(row.title).width(Fill),
        button_icon(&row.icon, pad_style, ICON_SIZE),
        choice,
    ]
    .spacing(10)
    .align_y(Center)
    .into()
}

fn keyboard_section<'a>(state: &State, lang: &str) -> Element<'a, Message> {
    let hint = |english: &str| tr(lang, english);
    let rage_on = state.store.flag("rage_one_input");
    let mut lines = column![].spacing(6);
    for key_row in key_rows(state, lang) {
        if key_row.button == "rage" {
            lines = lines.push(checkbox(
                state.rtl,
                "rage_one_input",
                &tr(lang, RAGE_CHECK),
                rage_on,
                None,
            ));
        }
        lines = lines.push(key_line(key_row, lang));
    }
    let aim_style = state.store.text("mouse_aim_style");
    column![
        section(state.rtl, &tr(lang, "Keyboard & Mouse Mapping")),
        note(tr(
            lang,
            "Which key or mouse input presses each button of the game."
        )),
        container(lines).padding(Padding::ZERO.top(12)),
        note(tr_fmt(lang, KEY_NOTE, &[&CAPTURE_SECONDS.to_string()])),
        note(tr(lang, ALTERNATIVE_NOTE)),
        reset_button(
            state,
            tr(lang, "Reset keyboard & mouse to defaults"),
            Kind::Key
        ),
        row(
            state.rtl,
            &tr(lang, "Joystick prompts"),
            select(
                "stick_prompts",
                STICK_PROMPTS,
                &state.store.text("stick_prompts"),
                lang
            ),
            Some(&hint(STICK_HINT)),
        ),
        row(
            state.rtl,
            &tr(lang, "Mouse prompt distance"),
            slider(
                "mouse_prompt_distance",
                16.0,
                200.0,
                "px",
                ini_number(state, "mouse_prompt_distance")
            ),
            Some(&hint(DISTANCE_HINT)),
        ),
        row(
            state.rtl,
            &tr(lang, "Right stick style"),
            select("mouse_aim_style", AIM_STYLES, &aim_style, lang),
            Some(&hint(AIM_STYLE_HINT)),
        ),
        row(
            state.rtl,
            &tr(lang, "Right stick sensitivity"),
            slider(
                "mouse_aim_sensitivity",
                10.0,
                200.0,
                "%",
                ini_number(state, "mouse_aim_sensitivity")
            ),
            Some(&hint(SENSITIVITY_HINT)),
        ),
        checkbox(
            state.rtl,
            "mouse_lock",
            &tr(lang, "Keep the mouse in the game window"),
            state.store.flag("mouse_lock"),
            Some(&hint(MOUSE_LOCK_HINT)),
        ),
    ]
    .spacing(2)
    .into()
}

/// Which controller the page draws: the one found, or the one the player picks.
fn pad_type_row<'a>(state: &State, lang: &str) -> Element<'a, Message> {
    let auto = state.store.flag("pad_style_auto");
    let styles = PadModel::ALL.into_iter().fold(
        layout![radio(
            tr(lang, "Automatic"),
            auto,
            Message::Controls(ControlsMessage::PadStyleAuto),
        )]
        .spacing(10),
        |radios, model| {
            radios.push(radio(
                model.name().to_string(),
                !auto && state.controls.pad_model == model,
                Message::Controls(ControlsMessage::PadModel(model)),
            ))
        },
    );
    row(state.rtl, &tr(lang, "Controller type"), styles.into(), None)
}

fn gamepad_section<'a>(state: &State, lang: &str) -> Element<'a, Message> {
    let lines = pad_rows(state, lang)
        .into_iter()
        .fold(column![].spacing(6), |lines, pad_row| {
            lines.push(pad_line(pad_row, &state.controls.pad_style))
        });
    column![
        section(state.rtl, &tr(lang, "Gamepad Mapping")),
        note(tr(
            lang,
            "Which gamepad button presses each button of the game."
        )),
        container(lines).padding(Padding::ZERO.top(12)),
        note(tr(lang, PAD_NOTE)),
        reset_button(state, tr(lang, "Reset gamepad to defaults"), Kind::Pad),
        control_center::pad_tools(state, lang),
        row(
            state.rtl,
            &tr(lang, "Vibration"),
            slider("vibration", 0.0, 100.0, "%", ini_number(state, "vibration")),
            Some(&tr(lang, VIBRATION_HINT)),
        ),
        row(
            state.rtl,
            &tr(lang, "Menu confirmation"),
            select(
                "menu_confirm_swap",
                MENU_CONFIRM_STYLES,
                &state.store.text("menu_confirm_swap"),
                lang,
            ),
            Some(&tr(lang, CONFIRM_HINT)),
        ),
        note(tr(lang, DEADZONE_HINT)),
    ]
    .spacing(2)
    .into()
}

/// The device, its picture and only its section (Python `show_device`), then what both share.
pub fn view(state: &State) -> Element<'_, Message> {
    let lang = state.lang.as_str();
    let devices = Device::ALL
        .into_iter()
        .fold(layout![].spacing(18), |radios, device| {
            radios.push(radio(
                tr(lang, device.label_en()),
                state.controls.device == device,
                Message::Controls(ControlsMessage::Device(device)),
            ))
        });
    let device_section = match state.controls.device {
        Device::Keyboard => keyboard_section(state, lang),
        Device::Gamepad => gamepad_section(state, lang),
    };
    // The generic controller mapper belongs to the gamepad only.
    let devices: Element<'_, Message> = match state.controls.device {
        Device::Keyboard => devices.into(),
        Device::Gamepad => layout![
            button(text(tr(lang, "Set up a controller")))
                .style(theme::button_flat)
                .on_press(Message::Mapper(MapperMessage::Open)),
            devices
        ]
        .spacing(18)
        .align_y(Center)
        .into(),
    };
    let pad_type = match state.controls.device {
        Device::Keyboard => space().height(0).into(),
        Device::Gamepad => pad_type_row(state, lang),
    };
    column![
        row(state.rtl, &tr(lang, "Device"), devices, None),
        pad_type,
        control_center::picture_panel(state, lang),
        device_section,
        row(
            state.rtl,
            &tr(lang, "In-game button icons"),
            select(
                "glyph_style",
                GLYPH_STYLES,
                &state.store.text("glyph_style"),
                lang
            ),
            Some(&tr(lang, GLYPH_HINT)),
        ),
        glyph_keys_row(state, lang),
        glyph_key_colors_rows(state, lang),
        // For both devices, under the icons as in the Python's page.
        checkbox(
            state.rtl,
            "switch_attacks",
            &tr(lang, SWITCH_CHECK),
            state.store.flag("switch_attacks"),
            Some(&tr(lang, SWITCH_HINT)),
        ),
        control_center::profile_section(state, lang),
    ]
    .spacing(2)
    .into()
}

/// Whether the in-game icons can draw the keyboard: the keyboard style, and "match my controller"
/// while no gamepad is connected.
fn draws_the_keyboard(state: &State) -> bool {
    matches!(
        state.store.text("glyph_style").as_str(),
        "keyboard" | "auto"
    )
}

/// How the key labels of the face buttons are coloured, with a box for each button when the
/// colours are custom.
fn glyph_key_colors_rows<'a>(state: &State, lang: &str) -> Element<'a, Message> {
    if !draws_the_keyboard(state) {
        return space().height(0).into();
    }
    let style = state.store.text("glyph_key_colors");
    let mut rows = column![row(
        state.rtl,
        &tr(lang, "Key colors"),
        select("glyph_key_colors", KEY_COLOR_STYLES, &style, lang),
        Some(&tr(lang, KEY_COLORS_HINT)),
    )]
    .spacing(2);
    if style == "custom" {
        let palette: Vec<(String, String)> = KEY_COLORS
            .iter()
            .map(|choice| (choice.value.to_string(), tr(lang, choice.en)))
            .collect();
        let boxes = ["cross", "circle", "square", "triangle"].map(|button| {
            let key = format!("glyph_color_{button}");
            column![
                text(tr(lang, button_name(button)))
                    .size(12)
                    .style(theme::text_muted),
                select_pairs_small(&key, &palette, &state.store.text(&key)),
            ]
            .spacing(2)
            .into()
        });
        rows = rows.push(row(
            state.rtl,
            &tr(lang, "Face button colors"),
            layout(boxes).spacing(10).into(),
            None,
        ));
    }
    rows.into()
}

/// Which input the keyboard icons show, for the styles that can draw the keyboard (the keyboard
/// style, and "match my controller" while no gamepad is connected).
fn glyph_keys_row<'a>(state: &State, lang: &str) -> Element<'a, Message> {
    if !draws_the_keyboard(state) {
        return space().height(0).into();
    }
    row(
        state.rtl,
        &tr(lang, "Keys on the icons"),
        select(
            "glyph_keys",
            GLYPH_KEYS,
            &state.store.text("glyph_keys"),
            lang,
        ),
        Some(&tr(lang, GLYPH_KEYS_HINT)),
    )
}
