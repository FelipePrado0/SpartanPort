//! A section heading with a line under it; at the right edge right to left. `fold` is the same
//! heading as a button that opens and closes the rows under it.

use iced::widget::{button, column, container, row, space, text, Text};
use iced::{Background, Center, Element, Fill, Left, Right};

use crate::ui::app::Message;
use crate::ui::theme::{palette, CINZEL_BOLD};

fn heading<'a>(title: &str) -> Text<'a> {
    text(title.to_uppercase())
        .font(CINZEL_BOLD)
        .size(16)
        .color(palette::RED_HI)
}

fn ruled<'a>(rtl: bool, head: Element<'a, Message>) -> Element<'a, Message> {
    let rule = container(space())
        .width(Fill)
        .height(1)
        .style(|_| container::Style {
            background: Some(Background::Color(palette::LINE)),
            ..container::Style::default()
        });
    column![head, rule]
        .spacing(4)
        .padding([12, 0])
        .align_x(if rtl { Right } else { Left })
        .into()
}

pub fn section<'a>(rtl: bool, title: &str) -> Element<'a, Message> {
    ruled(rtl, heading(title).into())
}

/// A section heading that folds the rows under it: a click sends `Message::Fold(id)`; `+` marks
/// a closed fold, `-` an open one.
pub fn fold<'a>(rtl: bool, title: &str, id: &'static str, open: bool) -> Element<'a, Message> {
    let mark = heading(if open { "-" } else { "+" });
    let named = if rtl {
        row![mark, heading(title)]
    } else {
        row![heading(title), mark]
    };
    let head = button(named.spacing(10).align_y(Center))
        .padding(0)
        .style(|_, _| button::Style::default())
        .on_press(Message::Fold(id));
    ruled(rtl, head.into())
}
