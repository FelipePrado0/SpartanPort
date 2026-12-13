//! The Support page: help and community links, the log of the last start, the port's files and
//! the diagnostics (spec 3.3.0 item 10). The file actions run in `advanced::update`.

use std::path::{Path, PathBuf};

use iced::widget::{button, column, row as layout, text};
use iced::{Center, Element};

use crate::core::i18n::tr;
use crate::ui::app::{Message, State};
use crate::ui::pages::advanced::{
    check_view, diagnostic_checks, flat, write_zip, FILES_ROW, SHADERS_ROW,
};
use crate::ui::pages::log;
use crate::ui::theme;
use crate::ui::update::UpdateMessage;
use crate::ui::widgets::row::actions;
use crate::ui::widgets::{fold, section};

/// The project's page.
pub const GITHUB: &str = "https://github.com/FelipePrado0/SpartanPort";
/// The community server: a placeholder until the invite link exists (spec 3.3.0, part 5).
pub const DISCORD: &str = "https://discord.gg/PLACEHOLDER";
/// The fold of the Diagnostics rows (`Message::Fold`).
pub const DIAGNOSTICS_FOLD: &str = "support-diagnostics";
/// The id of the Report row (the logs' export and folder).
pub const REPORT_ROW: &str = "report";

/// The logs a report needs, in the saves folder: this start's, the two before it and the journal.
const LOGS: [&str; 4] = [
    "last_run.log",
    "previous_run.log",
    "previous_run_2.log",
    "last_run.jsonl",
];

/// Zips the logs of the saves folder `user` into `out`: how many went in (0 writes nothing).
/// Only the logs go in, never the saves or the ini.
pub fn export_logs(user: &Path, out: &Path) -> Result<usize, String> {
    let files: Vec<(String, PathBuf)> = LOGS
        .iter()
        .map(|name| (name.to_string(), user.join(name)))
        .filter(|(_, path)| path.is_file())
        .collect();
    if files.is_empty() {
        return Ok(0);
    }
    write_zip(&files, out).map(|()| files.len())
}

/// The links of the Community section: (English label, address).
fn links() -> [(&'static str, String); 6] {
    [
        ("Discord", DISCORD.to_string()),
        ("GitHub", GITHUB.to_string()),
        ("Report an issue", format!("{GITHUB}/issues/new/choose")),
        (
            "Propose a feature",
            format!("{GITHUB}/issues/new?template=feature_request.yml"),
        ),
        ("Troubleshooting", format!("{GITHUB}#troubleshooting")),
        ("Release notes", format!("{GITHUB}/releases")),
    ]
}

pub fn view(state: &State) -> Element<'_, Message> {
    let lang = state.lang.as_str();
    let mut community = layout![].spacing(6).align_y(Center);
    for (label, url) in links() {
        community = community.push(flat(tr(lang, label), Message::OpenUrl(url)));
    }
    if state.updater.self_update() {
        community = community.push(flat(
            tr(lang, "Check for updates"),
            Message::Update(UpdateMessage::Check { manual: true }),
        ));
    }

    let clear = button(text(tr(lang, "Clear shader cache"))).style(theme::button_flat);
    let clear = if state.game.is_live() {
        clear
    } else {
        clear.on_press(Message::ClearShaderCache)
    };
    let export = button(text(tr(lang, "Export recorded shaders"))).style(theme::button_flat);
    let export = if state.game.is_live() {
        export
    } else {
        export.on_press(Message::ExportShaders)
    };
    // One row (R93): the three buttons where every row's control ends, the note under them.
    let files = layout![
        flat(
            tr(lang, "Port folder"),
            Message::OpenFolder(state.paths.data_dir.clone())
        ),
        flat("spartanport.ini".to_string(), Message::OpenIni),
        clear,
    ]
    .spacing(6)
    .align_y(Center);

    let user = state.paths.user_dir(&state.store.text("user_dir"));
    let report = layout![
        flat(tr(lang, "Export logs (zip)"), Message::ExportLogs),
        flat(tr(lang, "Open logs folder"), Message::OpenFolder(user)),
    ]
    .spacing(6)
    .align_y(Center);

    let diagnostics_open = state.folds.contains(DIAGNOSTICS_FOLD);
    let mut page = column![
        section(state.rtl, &tr(lang, "Community")),
        // A narrow drawer in a long language moves the last buttons to a second line.
        column![community.wrap().vertical_spacing(6)].padding([4, 0]),
        section(state.rtl, &tr(lang, "Report")),
        actions(
            state.rtl,
            REPORT_ROW,
            report.into(),
            Some(&tr(lang, "Attach the zip to a GitHub issue.")),
        ),
        section(state.rtl, &tr(lang, "Log")),
        log::view(state),
        section(state.rtl, &tr(lang, "Files")),
        actions(
            state.rtl,
            FILES_ROW,
            files.into(),
            Some(&tr(
                lang,
                "If the game only shows a black screen, this usually helps."
            )),
        ),
        actions(
            state.rtl,
            SHADERS_ROW,
            export.into(),
            Some(&tr(
                lang,
                "The shaders this PC recorded while playing, for the shader list the team ships. No game files go in.",
            )),
        ),
        fold(
            state.rtl,
            &tr(lang, "Diagnostics (for development)"),
            DIAGNOSTICS_FOLD,
            diagnostics_open,
        ),
    ]
    .spacing(2);
    if diagnostics_open {
        for check in diagnostic_checks(state, lang) {
            page = page.push(check_view(state.rtl, &check));
        }
    }
    page.into()
}
