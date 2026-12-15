//! A setting: its name on the left, the control at the row's right end, an optional note below
//! across the row (mockup `.row { grid-template-columns: 1fr auto }`); mirrored right to left
//! (spec 4.5): the control at the left end, the name against the right edge.

use iced::widget::text::Wrapping;
use iced::widget::{column, container, row as layout, space, text, tooltip, Id, Text};
use iced::{Border, Center, Element, Fill, Right};

use crate::core::i18n::tr;
use crate::ui::app::Message;
use crate::ui::theme::{self, palette};
use crate::ui::widgets::{chip, leave_room, ChipKind};

/// Space between the name and the control (mockup `.row` gap).
pub const GAP: f32 = 14.0;
/// The narrowest a row's name gets beside a wide control (R98).
pub const NAME_MIN: f32 = 120.0;

/// The id of the box that holds the control of the row named `label`.
pub fn control_id(label: &str) -> Id {
    Id::from(format!("row-control: {label}"))
}

/// The longest note a row shows under its name (spec 3.3.0 item 9): a longer one is the detail
/// the name's tooltip shows.
pub const NOTE_MAX: usize = 60;

/// The name of a row whose option applies on the game's next start: the name and a small restart
/// mark (spec 3.3.0 item 9, rule 4).
pub fn restart(lang: &str, english: &str) -> String {
    format!("{}  \u{21bb}", tr(lang, english))
}

/// The id of the box that holds the note under the row named `label`.
pub fn note_id(label: &str) -> Id {
    Id::from(format!("row-note: {label}"))
}

/// A row's name: a word longer than the name's room breaks inside it (iced does not clip text, and
/// the default `Word` wrapping lets a long word run under the control).
pub fn name<'a>(label: &str) -> Text<'a> {
    text(label.to_string()).wrapping(Wrapping::WordOrGlyph)
}

/// A row's name with a small `tag` chip after it, as "Experimental" (spec 3.3.0 item 9, rule 5).
pub fn tagged<'a>(label: &str, tag: &str) -> Element<'a, Message> {
    layout![name(label), chip(tag, ChipKind::Plain, 1.0)]
        .spacing(8)
        .align_y(Center)
        .into()
}

/// A note too long for one short line: the detail of a tooltip instead.
pub fn detail(hint: Option<&str>) -> Option<&str> {
    hint.filter(|hint| hint.chars().count() > NOTE_MAX || hint.contains('\n'))
}

/// `target` with a small "i" mark right after it; the mouse over either shows `detail`.
pub fn with_detail<'a>(
    rtl: bool,
    target: Element<'a, Message>,
    detail: &str,
) -> Element<'a, Message> {
    let mark = container(text("i").size(11).style(theme::text_muted))
        .padding([0, 6])
        .style(|_| container::Style {
            border: Border {
                color: palette::LINE,
                width: 1.0,
                radius: 8.0.into(),
            },
            ..container::Style::default()
        });
    let marked = if rtl {
        layout![mark, target]
    } else {
        layout![target, mark]
    }
    .spacing(8)
    .align_y(Center);
    let tip = container(text(detail.to_string()).size(13))
        .padding(10)
        .max_width(360.0)
        .style(theme::container_card);
    tooltip(marked, tip, tooltip::Position::Bottom)
        .gap(4.0)
        .into()
}

/// A row named by the text `label`.
pub fn row<'a>(
    rtl: bool,
    label: &str,
    control: Element<'a, Message>,
    hint: Option<&str>,
) -> Element<'a, Message> {
    line(rtl, name(label).into(), label, control, hint)
}

/// A row named by `name` (a check box's name, which toggles it too); `label` is its text, which
/// names the control's box.
///
/// The control keeps its own width and the name takes what is left, so a narrow drawer wraps the
/// name, never the control; a control wider than the row less `NAME_MIN` is held to that, so the
/// name keeps at least `NAME_MIN`.
pub fn line<'a>(
    rtl: bool,
    name: Element<'a, Message>,
    label: &str,
    control: Element<'a, Message>,
    hint: Option<&str>,
) -> Element<'a, Message> {
    lay_out(rtl, Some(name), label, control, hint, NAME_MIN)
}

/// A row without a name (R93): `control` (a group of buttons) at the row's end, with the whole
/// row for itself, and the note under it; `label` names the control's box.
pub fn actions<'a>(
    rtl: bool,
    label: &str,
    control: Element<'a, Message>,
    hint: Option<&str>,
) -> Element<'a, Message> {
    lay_out(rtl, None, label, control, hint, 0.0)
}

/// `name`, `control` and the note as a row; the control keeps `room` free for the name. A long
/// note is the tooltip of the name, or of the control in a row without a name.
fn lay_out<'a>(
    rtl: bool,
    name: Option<Element<'a, Message>>,
    label: &str,
    control: Element<'a, Message>,
    hint: Option<&str>,
    room: f32,
) -> Element<'a, Message> {
    let long = detail(hint);
    let (name, control) = match (name, long) {
        (Some(name), Some(long)) => (with_detail(rtl, name, long), control),
        (Some(name), None) => (name, control),
        (None, Some(long)) => (space().into(), with_detail(rtl, control, long)),
        (None, None) => (space().into(), control),
    };
    let hint = if long.is_some() { None } else { hint };
    // The row lays the control out first, against its width less the gap; the name gets the rest.
    let control = leave_room(room, container(control).id(control_id(label)));
    let line = if rtl {
        // The text keeps its own alignment: an explicit one hides Arabic text in iced 0.14.
        let name = container(name).width(Fill).align_x(Right);
        layout![control, name]
    } else {
        layout![container(name).width(Fill), control]
    };
    with_note(rtl, label, line.spacing(GAP).align_y(Center).into(), hint)
}

/// A row whose control sits beside its name, with `action` at the row's end (R94): a check box
/// that also has a button, as "Load mods" and "Open folder" on the Mods page. Right to left the
/// row is mirrored. `label` names the control's box.
pub fn beside<'a>(
    rtl: bool,
    name: Element<'a, Message>,
    label: &str,
    control: Element<'a, Message>,
    action: Element<'a, Message>,
    hint: Option<&str>,
) -> Element<'a, Message> {
    let (name, hint) = match detail(hint) {
        Some(long) => (with_detail(rtl, name, long), None),
        None => (name, hint),
    };
    let control = container(control).id(control_id(label));
    let line = if rtl {
        let named = layout![control, name].spacing(GAP).align_y(Center);
        layout![action, space::horizontal(), named]
    } else {
        let named = layout![name, control].spacing(GAP).align_y(Center);
        layout![named, space::horizontal(), action]
    };
    with_note(rtl, label, line.spacing(GAP).align_y(Center).into(), hint)
}

/// `line` with the note under it across the row, and the rows' padding.
fn with_note<'a>(
    rtl: bool,
    label: &str,
    line: Element<'a, Message>,
    hint: Option<&str>,
) -> Element<'a, Message> {
    let mut body = column![line].spacing(2);
    if rtl {
        body = body.align_x(Right);
    }
    if let Some(hint) = hint.filter(|hint| !hint.is_empty()) {
        let note = text(hint.to_string()).size(13).style(theme::text_muted);
        // Left to right the note spans the row from the name's edge.
        let note = if rtl { note } else { note.width(Fill) };
        body = body.push(container(note).id(note_id(label)));
    }
    body.padding([4, 0]).into()
}
