//! The ten pages of the tab bar, the controller mapper's page (opened from Controls, with no tab)
//! and the drawer body of each.

pub mod advanced;
pub mod cheats;
pub mod control_center;
pub mod controls;
pub mod game;
pub mod graphics;
pub mod log;
pub mod mapper;
pub mod mods;
pub mod performance;
pub mod support;
pub mod trophies;

use iced::widget::text;
use iced::Element;

use crate::ui::app::{Message, State};

/// A tab of the bottom bar. Home is the background; every other page opens in the drawer.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
pub enum Page {
    #[default]
    Home,
    Graphics,
    Performance,
    Game,
    Cheats,
    Controls,
    Trophies,
    Mods,
    /// Help links, the log, files and diagnostics.
    Support,
    /// The launcher's own options.
    Launcher,
    /// "Set up a controller", opened from the Controls page; it has no tab of its own.
    Mapper,
}

impl Page {
    /// Tab order, which is also the order of the arrow keys.
    pub const ALL: [Page; 10] = [
        Page::Home,
        Page::Graphics,
        Page::Performance,
        Page::Game,
        Page::Cheats,
        Page::Controls,
        Page::Trophies,
        Page::Mods,
        Page::Support,
        Page::Launcher,
    ];

    /// The English tab label, which is also the translation key.
    pub fn label_en(self) -> &'static str {
        match self {
            Page::Home => "Home",
            Page::Graphics => "Graphics",
            Page::Performance => "Performance",
            Page::Game => "Game",
            Page::Cheats => "Cheats",
            Page::Trophies => "Trophies",
            Page::Controls => "Controls",
            Page::Mods => "Mods",
            Page::Support => "Support",
            Page::Launcher => "Launcher",
            Page::Mapper => "Set up a controller",
        }
    }

    /// The English subtitle under the drawer's title, which is also the translation key: only the
    /// controller mapper, which has no tab, has one (spec 3.3.0 item 9, rule 6).
    pub fn subtitle_en(self) -> &'static str {
        match self {
            Page::Mapper => "Choose Configure next to a control. Each change is saved immediately.",
            _ => "",
        }
    }

    /// Pages whose drawer takes 72 % of the window instead of 46 % (W1, R95).
    pub fn wide(self) -> bool {
        matches!(
            self,
            Page::Performance
                | Page::Trophies
                | Page::Controls
                | Page::Mods
                | Page::Support
                | Page::Mapper
        )
    }

    /// The tab to the right, wrapping from the last tab to Home.
    pub fn next(self) -> Page {
        Page::ALL[(self.index() + 1) % Page::ALL.len()]
    }

    /// The tab to the left, wrapping from Home to the last tab.
    pub fn previous(self) -> Page {
        Page::ALL[(self.index() + Page::ALL.len() - 1) % Page::ALL.len()]
    }

    /// The tab that is active on this page: the controller mapper belongs to Controls.
    pub fn tab(self) -> Page {
        match self {
            Page::Mapper => Page::Controls,
            page => page,
        }
    }

    fn index(self) -> usize {
        Page::ALL
            .iter()
            .position(|page| *page == self.tab())
            .unwrap_or_default()
    }
}

/// The drawer body of `page`.
pub fn view(state: &State, page: Page) -> Element<'_, Message> {
    match page {
        Page::Home => text("…").into(),
        Page::Graphics => graphics::view(state),
        Page::Performance => performance::view(state),
        Page::Game => game::view(state),
        Page::Cheats => cheats::view(state),
        Page::Trophies => trophies::view(state),
        Page::Controls => controls::view(state),
        Page::Mods => mods::view(state),
        Page::Support => support::view(state),
        Page::Launcher => advanced::view(state),
        Page::Mapper => mapper::view(state),
    }
}
