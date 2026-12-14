//! Info, error and yes/no dialogs over a dim layer.

use iced::widget::{button, checkbox, column, container, mouse_area, row, scrollable, text};
use iced::{Background, Center, Color, Element, Fill, Right};

use crate::core::i18n::tr;
use crate::ui::app::Message;
use crate::ui::play::{GameMessage, PreflightAnswer};
use crate::ui::theme::{self, palette, CINZEL_BOLD};

/// What a dialog asks.
// The Yes/No answers carry a `Message`, which now holds a `Release`: boxing every answer costs
// more than the bytes.
#[allow(clippy::large_enum_variant)]
#[derive(Debug, Clone)]
pub enum ModalKind {
    Info,
    /// The "What's new" dialog: `ui::notes` draws the release text once it arrives, else this
    /// shows the short notes like an Info.
    Notes,
    Error,
    YesNo {
        yes: Message,
        no: Message,
    },
    /// The warnings PLAY found (spec 3.3.0 item 12): Play anyway, Cancel, Copy report, and
    /// whether "Don't warn me about these again" is ticked.
    Preflight {
        mute: bool,
    },
}

/// An open dialog.
#[derive(Debug, Clone)]
pub struct Modal {
    pub kind: ModalKind,
    pub title: String,
    pub text: String,
}

impl Modal {
    fn titled(kind: ModalKind, text: String) -> Self {
        Self {
            kind,
            title: crate::APP_NAME.to_string(),
            text,
        }
    }

    /// An OK-only notice.
    pub fn info(text: String) -> Self {
        Self::titled(ModalKind::Info, text)
    }

    /// An OK-only failure notice.
    pub fn error(text: String) -> Self {
        Self::titled(ModalKind::Error, text)
    }

    /// A Yes/No question with explicit answers.
    pub fn ask(text: String, yes: Message, no: Message) -> Self {
        Self::titled(ModalKind::YesNo { yes, no }, text)
    }

    /// A Yes/No question where No just closes the dialog.
    pub fn confirm(text: String, yes: Message) -> Self {
        Self::ask(text, yes, Message::Modal(ModalMessage::Dismiss))
    }
}

/// Dialog events.
#[derive(Debug, Clone)]
pub enum ModalMessage {
    Dismiss,
}

/// Width of the card.
const CARD_WIDTH: f32 = 440.0;
/// Width of the warnings card, and the tallest its list grows before it scrolls.
const WARNINGS_WIDTH: f32 = 560.0;
const WARNINGS_HEIGHT: f32 = 360.0;

fn preflight(answer: PreflightAnswer) -> Message {
    Message::Game(GameMessage::Preflight(answer))
}

pub fn modal<'a>(kind: ModalKind, title: &str, body: &str, lang: &str) -> Element<'a, Message> {
    let title_color = match kind {
        ModalKind::Error => palette::RED_HI,
        _ => palette::TEXT,
    };
    let ok = || {
        button(text(tr(lang, "OK")))
            .style(theme::button_flat)
            .on_press(Message::Modal(ModalMessage::Dismiss))
    };
    let flat = |label: &str, message: Message| {
        button(text(tr(lang, label)))
            .style(theme::button_flat)
            .on_press(message)
    };
    let buttons = match &kind {
        ModalKind::Info | ModalKind::Notes | ModalKind::Error => row![ok()],
        ModalKind::Preflight { .. } => row![
            flat("Copy report", preflight(PreflightAnswer::CopyReport)),
            flat("Cancel", Message::Modal(ModalMessage::Dismiss)),
            button(text(tr(lang, "Play anyway")))
                .style(theme::button_play)
                .on_press(preflight(PreflightAnswer::PlayAnyway)),
        ],
        ModalKind::YesNo { yes, no } => row![
            button(text(tr(lang, "Yes")))
                .style(theme::button_play)
                .on_press(yes.clone()),
            button(text(tr(lang, "No")))
                .style(theme::button_flat)
                .on_press(no.clone()),
        ],
    }
    .spacing(8);
    let heading = text(title.to_string())
        .font(CINZEL_BOLD)
        .size(18)
        .color(title_color);
    let card = match kind {
        ModalKind::Preflight { mute } => container(
            column![
                heading,
                container(scrollable(text(body.to_string()))).max_height(WARNINGS_HEIGHT),
                checkbox(mute)
                    .label(tr(lang, "Don't warn me about these again"))
                    .on_toggle(|on| preflight(PreflightAnswer::Mute(on)))
                    .style(theme::checkbox_red),
                container(buttons).width(Fill).align_x(Right),
            ]
            .spacing(14),
        )
        .padding(20)
        .width(WARNINGS_WIDTH),
        _ => container(
            column![
                heading,
                text(body.to_string()),
                container(buttons).width(Fill).align_x(Right),
            ]
            .spacing(14),
        )
        .padding(20)
        .width(CARD_WIDTH),
    }
    .style(theme::container_card);
    let layer = container(card)
        .width(Fill)
        .height(Fill)
        .align_x(Center)
        .align_y(Center)
        .style(|_| container::Style {
            background: Some(Background::Color(Color {
                a: 0.6,
                ..palette::BG
            })),
            ..container::Style::default()
        });
    // Swallows clicks so nothing under the dialog reacts.
    mouse_area(layer).on_press(Message::Noop).into()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::APP_NAME;

    #[test]
    fn constructors_title_the_dialog_with_the_app_name() {
        let info = Modal::info("a".to_string());
        assert!(matches!(info.kind, ModalKind::Info));
        let error = Modal::error("b".to_string());
        assert!(matches!(error.kind, ModalKind::Error));
        let ask = Modal::ask("c".to_string(), Message::Noop, Message::Noop);
        assert!(matches!(ask.kind, ModalKind::YesNo { .. }));
        let confirm = Modal::confirm("d".to_string(), Message::Noop);
        match &confirm.kind {
            ModalKind::YesNo { yes, no } => {
                assert!(matches!(yes, Message::Noop));
                assert!(matches!(no, Message::Modal(ModalMessage::Dismiss)));
            }
            other => panic!("expected YesNo, got {other:?}"),
        }
        for (modal, text) in [(&info, "a"), (&error, "b"), (&ask, "c"), (&confirm, "d")] {
            assert_eq!(modal.title, APP_NAME);
            assert_eq!(modal.text, text);
        }
    }
}
