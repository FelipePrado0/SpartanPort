//! The Support page: help and community links, the log of the last start, the port's files and
//! the diagnostics (spec 3.3.0 item 10). The file actions run in `advanced::update`.

use std::path::{Path, PathBuf};

use iced::widget::{button, column, container, row as layout, text, tooltip};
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

/// The brand icon of a Discord or GitHub link (the official marks, Simple Icons, CC0), drawn in the
/// text colour.
fn brand_icon(name: &str) -> iced::widget::image::Handle {
    use std::sync::OnceLock;
    static DISCORD_ICON: OnceLock<iced::widget::image::Handle> = OnceLock::new();
    static GITHUB_ICON: OnceLock<iced::widget::image::Handle> = OnceLock::new();
    let (cell, png): (_, &'static [u8]) = if name == "Discord" {
        (&DISCORD_ICON, include_bytes!("../../../assets/discord.png"))
    } else {
        (&GITHUB_ICON, include_bytes!("../../../assets/github.png"))
    };
    cell.get_or_init(|| iced::widget::image::Handle::from_bytes(png))
        .clone()
}

/// A Discord or GitHub link shown as its brand icon: `name` stays its widget id (what finds it)
/// and its tooltip. `opacity` fades it as the Home corner's other buttons; `enabled` off leaves it
/// unclickable; `icon` is its size, `padding` the button's (as the text buttons beside it).
pub fn brand_link(
    name: &'static str,
    url: &str,
    opacity: f32,
    enabled: bool,
    (icon, padding): (f32, [u16; 2]),
) -> Element<'static, Message> {
    let icon = container(
        iced::widget::image(brand_icon(name))
            .width(icon)
            .height(icon)
            .opacity(opacity),
    )
    .id(iced::widget::Id::new(name));
    let link = button(icon)
        .padding(padding)
        .style(move |theme, status| theme::faded_button(theme::button_flat(theme, status), opacity))
        .on_press_maybe(enabled.then(|| Message::OpenUrl(url.to_string())));
    let tip = container(text(name).size(13))
        .padding(6)
        .style(theme::container_card);
    tooltip(link, tip, tooltip::Position::Bottom)
        .gap(4.0)
        .into()
}

/// Spec 3.3.0 Parte 4 item 19: what the Report section says about data leaving the PC.
pub const NO_TELEMETRY: &str = "SpartanPort sends nothing on its own: there is no telemetry. Logs and reports leave your PC only when you attach or paste them yourself.";

/// Parte 4 items 11 and 18: the issue form fields the one-click report fills, by their ids in
/// `.github/ISSUE_TEMPLATE/bug_report.yml` and `performance.yml`.
pub const REPORT_FIELDS: [&str; 6] = ["version", "os", "gpu", "cpu", "game_version", "settings"];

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
        community = community.push(match label {
            "Discord" | "GitHub" => brand_link(label, &url, 1.0, true, (20.0, [6, 14])),
            _ => flat(tr(lang, label), Message::OpenUrl(url)),
        });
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
        text(tr(lang, NO_TELEMETRY)).size(13).style(theme::text_muted),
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

#[cfg(test)]
mod tests {
    use super::*;

    fn template(name: &str) -> String {
        let path = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../.github/ISSUE_TEMPLATE")
            .join(name);
        std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
    }

    #[test]
    fn the_issue_templates_have_the_fields_the_report_fills() {
        // Parte 4 item 18: bug, feature and performance forms; the report fills the same ids.
        for name in ["bug_report.yml", "performance.yml"] {
            let text = template(name);
            for id in REPORT_FIELDS {
                assert!(
                    text.contains(&format!("id: {id}\r\n"))
                        || text.contains(&format!("id: {id}\n")),
                    "{name}: {id}"
                );
            }
        }
        assert!(template("feature_request.yml").contains("labels: [\"enhancement\"]"));
        assert!(template("performance.yml").contains("labels: [\"bug\", \"performance\"]"));
    }
}
