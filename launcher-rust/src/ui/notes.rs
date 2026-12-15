//! The "What's new" dialog showing the text of the release itself, pictures included. The short
//! notes of `core::notes` show first and stay when GitHub cannot be reached.

use std::cell::Cell;
use std::collections::HashMap;

use iced::widget::image::Handle;
use iced::widget::{button, column, container, image, markdown, mouse_area, row, scrollable, text};
use iced::{Background, Center, Color, Element, Fill, Right, Task};

use crate::core::i18n::tr;
use crate::core::notes;
use crate::ui::app::{Message, State};
use crate::ui::theme::{self, palette, CINZEL_BOLD};
use crate::ui::widgets::modal::{ModalKind, ModalMessage};

const CARD_WIDTH: f32 = 820.0;
const BODY_HEIGHT: f32 = 460.0;

/// The release text, parsed, and the pictures that arrived so far.
pub struct NotesView {
    content: markdown::Content,
    images: HashMap<String, Handle>,
}

#[derive(Debug, Clone)]
pub enum NotesMessage {
    /// The release text, or None when it could not be read.
    Body(Option<String>),
    /// A picture of the text (PNG bytes), or None when it could not be read.
    Image(String, Option<Vec<u8>>),
    Link(String),
    /// Support > Release notes: the same dialog, on demand.
    Open,
}

/// Opens the "What's new" dialog with the short notes; the release text replaces them when
/// GitHub answers (`start`).
pub fn open(state: &mut State) {
    state.notes = None;
    state.modal = Some(crate::ui::widgets::modal::Modal {
        kind: ModalKind::Notes,
        title: crate::core::i18n::tr_fmt(
            &state.lang,
            "What's new in SpartanPort {}",
            &[crate::VERSION],
        ),
        text: notes::text(&state.lang).to_string(),
    });
}

/// Runs `work` on its own thread and delivers its result as a message.
fn background<T: Send + 'static>(
    work: impl FnOnce() -> T + Send + 'static,
    then: impl Fn(T) -> Message + Send + 'static,
) -> Task<Message> {
    let (send, receive) = iced::futures::channel::oneshot::channel();
    std::thread::spawn(move || {
        let _ = send.send(work());
    });
    Task::perform(receive, move |done| match done {
        Ok(value) => then(value),
        Err(_) => Message::Noop,
    })
}

/// Fetches the release text when the notes dialog is the one open.
pub fn start(state: &State) -> Task<Message> {
    let open = state
        .modal
        .as_ref()
        .is_some_and(|modal| matches!(modal.kind, ModalKind::Notes));
    if !open {
        return Task::none();
    }
    background(
        || notes::fetch_body(crate::VERSION),
        |body| Message::Notes(NotesMessage::Body(body)),
    )
}

pub fn update(state: &mut State, message: NotesMessage) -> Task<Message> {
    match message {
        NotesMessage::Body(Some(body)) => {
            let open = state
                .modal
                .as_ref()
                .is_some_and(|modal| matches!(modal.kind, ModalKind::Notes));
            if !open {
                return Task::none();
            }
            let content = markdown::Content::parse(&body);
            let pictures: Vec<String> = content
                .images()
                .iter()
                .filter(|url| notes::image_allowed(url))
                .cloned()
                .collect();
            state.notes = Some(NotesView {
                content,
                images: HashMap::new(),
            });
            Task::batch(pictures.into_iter().map(|url| {
                let name = url.clone();
                background(
                    move || notes::fetch_image(&name),
                    move |png| Message::Notes(NotesMessage::Image(url.clone(), png)),
                )
            }))
        }
        NotesMessage::Body(None) => Task::none(),
        NotesMessage::Image(url, Some(png)) => {
            if let Some(view) = &mut state.notes {
                view.images.insert(url, Handle::from_bytes(png));
            }
            Task::none()
        }
        NotesMessage::Image(_, None) => Task::none(),
        NotesMessage::Open => {
            open(state);
            start(state)
        }
        NotesMessage::Link(url) => {
            if url.starts_with("https://") {
                let _ = crate::core::desktop::open_url(&url);
            }
            Task::none()
        }
    }
}

/// Draws the pictures that arrived; the others show their description.
struct Viewer<'a> {
    images: &'a HashMap<String, Handle>,
    /// While a table is built: the width of a cell's picture. A table scrolls sideways, so a
    /// picture told to fill has no width to fill.
    cell: Cell<Option<f32>>,
}

impl<'a> markdown::Viewer<'a, Message> for Viewer<'a> {
    fn on_link_click(url: markdown::Uri) -> Message {
        Message::Notes(NotesMessage::Link(url))
    }

    fn image(
        &self,
        settings: markdown::Settings,
        url: &'a markdown::Uri,
        _title: &'a str,
        alt: &markdown::Text,
    ) -> Element<'a, Message> {
        match self.images.get(url) {
            Some(handle) => match self.cell.get() {
                Some(width) => image(handle.clone()).width(width).into(),
                None => image(handle.clone()).width(Fill).into(),
            },
            None => markdown::paragraph(settings, alt, Self::on_link_click),
        }
    }

    fn table(
        &self,
        settings: markdown::Settings,
        columns: &'a [markdown::Column],
        rows: &'a [markdown::Row],
    ) -> Element<'a, Message> {
        let count = columns.len().max(1) as f32;
        self.cell
            .set(Some(((CARD_WIDTH - 40.0 - 24.0) / count - 16.0).max(80.0)));
        let table = markdown::table(self, settings, columns, rows);
        self.cell.set(None);
        table
    }
}

/// The dialog with the release text; None while only the short notes are there.
pub fn card<'a>(state: &'a State, title: &'a str) -> Option<Element<'a, Message>> {
    let view = state.notes.as_ref()?;
    let settings = markdown::Settings::with_text_size(14, theme::theme());
    let body = markdown::view_with(
        view.content.items(),
        settings,
        &Viewer {
            images: &view.images,
            cell: Cell::new(None),
        },
    );
    let ok = button(text(tr(&state.lang, "OK")))
        .style(theme::button_flat)
        .on_press(Message::Modal(ModalMessage::Dismiss));
    let card = container(
        column![
            text(title.to_string())
                .font(CINZEL_BOLD)
                .size(18)
                .color(palette::TEXT),
            container(scrollable(container(body).padding([0, 12]))).max_height(BODY_HEIGHT),
            container(row![ok]).width(Fill).align_x(Right),
        ]
        .spacing(14),
    )
    .padding(20)
    .width(CARD_WIDTH)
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
    Some(mouse_area(layer).on_press(Message::Noop).into())
}
