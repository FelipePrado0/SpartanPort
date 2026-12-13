#![allow(clippy::unwrap_used, clippy::expect_used)]
//! Lean launcher text (spec 3.3.0 item 9): one short note line per option at most, the detail in
//! a tooltip over the option's name.

mod common;

use std::time::Duration;

use common::{headless_renderer, open, state};
use iced::advanced::widget::Operation;
use iced::mouse;
use iced::time::Instant;
use iced::{Event, Point, Rectangle, Size};
use iced_test::runtime::user_interface::{Cache, UserInterface};
use iced_test::simulator::Simulator;
use spartanport_launcher::core::i18n::{tr, LANGS};
use spartanport_launcher::ui::app::{self, Message, State};
use spartanport_launcher::ui::pages::{graphics, Page};
use spartanport_launcher::ui::theme;

/// The longest note a row may show under its name (spec 3.3.0 item 9, rule 2).
const NOTE_MAX: usize = 60;

/// Every text of the window inside a row's note box, as (text, its bounds).
fn notes(state: &State) -> Vec<String> {
    #[derive(Default)]
    struct Collect {
        boxes: Vec<Rectangle>,
        texts: Vec<(Rectangle, String)>,
    }
    impl Operation for Collect {
        fn traverse(&mut self, operate: &mut dyn FnMut(&mut dyn Operation)) {
            operate(self);
        }
        fn container(&mut self, id: Option<&iced::widget::Id>, bounds: Rectangle) {
            if id.is_some_and(|id| format!("{id:?}").contains("row-note: ")) {
                self.boxes.push(bounds);
            }
        }
        fn text(&mut self, _id: Option<&iced::widget::Id>, bounds: Rectangle, text: &str) {
            self.texts.push((bounds, text.to_string()));
        }
    }
    let mut renderer = headless_renderer();
    let mut ui = UserInterface::build(
        app::view(state),
        Size::new(1280.0, 800.0),
        Cache::default(),
        &mut renderer,
    );
    let mut found = Collect::default();
    ui.operate(&renderer, &mut found);
    found
        .texts
        .into_iter()
        .filter(|(bounds, _)| {
            found.boxes.iter().any(|b| {
                b.contains(Point::new(bounds.x + 0.5, bounds.y + 0.5))
                    || b.contains(Point::new(bounds.x + bounds.width - 0.5, bounds.y + 0.5))
            })
        })
        .map(|(_, text)| text)
        .collect()
}

fn settle(state: &mut State) {
    let _ = app::update(
        state,
        Message::Tick(Instant::now() + Duration::from_secs(1)),
    );
}

#[test]
fn every_note_under_an_option_is_one_short_line_in_every_language() {
    let dir = tempfile::tempdir().unwrap();
    let mut state = state(dir.path());
    let mut long = Vec::new();
    let mut seen = 0;
    for lang in LANGS {
        state.lang = lang.into();
        state.rtl = lang == "ar";
        for page in Page::ALL.into_iter().filter(|page| *page != Page::Home) {
            open(&mut state, page);
            settle(&mut state);
            for note in notes(&state) {
                seen += 1;
                let chars = note.chars().count();
                if chars > NOTE_MAX || note.contains('\n') {
                    long.push(format!("{page:?} {lang} ({chars}): {note}"));
                }
            }
        }
    }
    assert!(seen > 0, "no note was found: the note boxes lost their id");
    assert!(
        long.is_empty(),
        "{} long notes:\n{}",
        long.len(),
        long.join("\n")
    );
}

/// The pixels `ui` draws now, as the PNG bytes the simulator writes.
fn picture(ui: &mut Simulator<'_, Message>) -> Vec<u8> {
    let scratch = tempfile::tempdir().unwrap();
    let snapshot = ui.snapshot(&theme::theme()).unwrap();
    // `Snapshot` keeps its pixels private; `matches_image` writes them to a missing file.
    assert!(snapshot
        .matches_image(scratch.path().join("shot.png"))
        .unwrap());
    let written = std::fs::read_dir(scratch.path())
        .unwrap()
        .next()
        .unwrap()
        .unwrap()
        .path();
    std::fs::read(written).unwrap()
}

#[test]
fn a_long_detail_shows_when_the_mouse_is_over_the_option_name() {
    // The tooltip's overlay is not reachable by `find`: what it draws is compared instead.
    std::env::set_var("ICED_TEST_BACKEND", "tiny-skia");
    let dir = tempfile::tempdir().unwrap();
    let mut state = state(dir.path());
    open(&mut state, Page::Graphics);
    settle(&mut state);
    let detail = tr("en", graphics::AA_HINT);
    let mut ui = Simulator::with_size(
        iced::Settings::default(),
        Size::new(1280.0, 800.0),
        app::view(&state),
    );
    assert!(
        ui.find(detail.as_str()).is_err(),
        "the detail is shown under the row"
    );
    let before = picture(&mut ui);
    let name = ui.find("Anti-aliasing").unwrap().bounds();
    let at = Point::new(name.x + 2.0, name.y + name.height / 2.0);
    ui.point_at(at);
    let _ = ui.simulate([Event::Mouse(mouse::Event::CursorMoved { position: at })]);
    assert!(before != picture(&mut ui), "no tooltip over the name");
}
