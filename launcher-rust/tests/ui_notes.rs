#![allow(clippy::unwrap_used, clippy::expect_used)]
//! The "What's new" dialog draws the release's own text and its pictures; without them it keeps
//! the short notes.

mod common;

use std::borrow::Cow;
use std::time::{Duration, Instant};

use iced::Size;
use iced_test::core::Settings;
use iced_test::simulator::Simulator;
use spartanport_launcher::core::notes;
use spartanport_launcher::core::paths::Paths;
use spartanport_launcher::ui::app::{self, Message, State};
use spartanport_launcher::ui::notes::NotesMessage;
use spartanport_launcher::ui::theme;
use spartanport_launcher::ui::widgets::modal::{ModalKind, ModalMessage};

const PICTURE: &str =
    "https://github.com/FelipePrado0/SpartanPort/releases/download/windows-v9.9.9/shot.jpg";
const BODY: &str = "## Field of view\n\n- Live, from 100% to 200%.\n\n| Before | Now |\n| --- | --- |\n| ![HUD before](https://github.com/FelipePrado0/SpartanPort/releases/download/windows-v9.9.9/shot.jpg) | ![HUD now](https://example.com/other.png) |\n\nSee the [issues](https://github.com/FelipePrado0/SpartanPort/issues).";

fn png() -> Vec<u8> {
    let mut picture = ::image::RgbaImage::new(400, 120);
    for (x, _, pixel) in picture.enumerate_pixels_mut() {
        *pixel = ::image::Rgba([(x * 255 / 400) as u8, 60, 90, 255]);
    }
    let mut bytes = Vec::new();
    picture
        .write_to(
            &mut std::io::Cursor::new(&mut bytes),
            ::image::ImageFormat::Png,
        )
        .unwrap();
    bytes
}

fn with_notes(dir: &std::path::Path) -> State {
    let paths = Paths::from_env(dir, &|_| None);
    std::fs::create_dir_all(paths.config_file().parent().unwrap()).unwrap();
    std::fs::write(paths.config_file(), r#"{"ui_language": "en"}"#).unwrap();
    let state = State::open(paths);
    assert!(matches!(
        state.modal.as_ref().unwrap().kind,
        ModalKind::Notes
    ));
    state
}

fn ui(state: &mut State) -> Simulator<'_, Message> {
    let _ = app::update(
        state,
        Message::Tick(Instant::now() + Duration::from_secs(1)),
    );
    let settings = Settings {
        fonts: theme::font_bytes().map(Cow::Borrowed).to_vec(),
        ..Settings::default()
    };
    Simulator::with_size(settings, Size::new(1280.0, 800.0), app::view(state))
}

#[test]
fn the_short_notes_stay_until_the_release_text_arrives() {
    let dir = tempfile::tempdir().unwrap();
    let mut state = with_notes(dir.path());
    assert!(state.notes.is_none());
    assert!(
        ui(&mut state).find(notes::text("en")).is_ok(),
        "the short notes"
    );
    // GitHub could not be reached: nothing changes.
    let _ = app::update(&mut state, Message::Notes(NotesMessage::Body(None)));
    assert!(state.notes.is_none());
    assert!(state.modal.is_some());
}

#[test]
fn the_release_text_and_its_pictures_replace_the_short_notes() {
    let dir = tempfile::tempdir().unwrap();
    let mut state = with_notes(dir.path());
    let _ = app::update(
        &mut state,
        Message::Notes(NotesMessage::Body(Some(
            std::env::var("NOTES_BODY_FILE")
                .ok()
                .and_then(|path| std::fs::read_to_string(path).ok())
                .unwrap_or_else(|| BODY.to_string()),
        ))),
    );
    assert!(state.notes.is_some());
    let _ = app::update(
        &mut state,
        Message::Notes(NotesMessage::Image(PICTURE.to_string(), Some(png()))),
    );
    {
        let mut shown = ui(&mut state);
        // The release text took the place of the short notes.
        assert!(
            shown.find(notes::text("en")).is_err(),
            "still the short notes"
        );
        if let Ok(path) = std::env::var("NOTES_SHOT") {
            let snapshot = shown.snapshot(&theme::theme()).unwrap();
            let scratch = tempfile::tempdir().unwrap();
            let _ = snapshot.matches_image(scratch.path().join("render.png"));
            let written = std::fs::read_dir(scratch.path())
                .unwrap()
                .next()
                .unwrap()
                .unwrap()
                .path();
            std::fs::copy(written, path).unwrap();
        }
    }
    // Closing the dialog drops the text.
    let _ = app::update(&mut state, Message::Modal(ModalMessage::Dismiss));
    assert!(state.notes.is_none() && state.modal.is_none());
}

#[test]
fn a_late_answer_after_the_dialog_closed_changes_nothing() {
    let dir = tempfile::tempdir().unwrap();
    let mut state = with_notes(dir.path());
    state.modal = None;
    let _ = app::update(
        &mut state,
        Message::Notes(NotesMessage::Body(Some(BODY.to_string()))),
    );
    assert!(state.notes.is_none());
}

#[test]
fn support_release_notes_open_the_whats_new_dialog_not_github() {
    let dir = tempfile::tempdir().unwrap();
    let mut state = common::state(dir.path());
    state.modal = None;
    common::open(&mut state, spartanport_launcher::ui::pages::Page::Support);
    let sent = common::messages(&state, "Release notes");
    assert!(
        !sent.iter().any(|m| matches!(m, Message::OpenUrl(_))),
        "Release notes must not open the browser: {sent:?}"
    );
    for message in sent {
        let _ = app::update(&mut state, message);
    }
    assert!(matches!(
        state.modal.as_ref().unwrap().kind,
        ModalKind::Notes
    ));
    assert!(
        ui(&mut state).find(notes::text("en")).is_ok(),
        "the short notes show until the release text arrives"
    );
}
