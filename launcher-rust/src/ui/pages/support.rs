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

/// The form fields read from `last_run.log`'s System header: (field id, value).
pub fn report_fields(log: &str) -> Vec<(&'static str, String)> {
    let mut fields = Vec::new();
    for line in log.lines().filter_map(|l| l.strip_prefix("System: ")) {
        let field = if let Some(port) = line.strip_prefix("port ") {
            (
                "version",
                format!("v{}", port.split(", started").next().unwrap_or(port)),
            )
        } else if let Some(cpu) = line.strip_prefix("CPU ") {
            ("cpu", cpu.to_string())
        } else if let Some(os) = line.strip_prefix("OS ") {
            let family = ["Windows", "Linux", "macOS"]
                .into_iter()
                .find(|f| os.starts_with(f))
                .unwrap_or("Other");
            ("os", family.to_string())
        } else if let Some(gpu) = line.strip_prefix("GPU ") {
            (
                "gpu",
                gpu.split(", Vulkan").next().unwrap_or(gpu).to_string(),
            )
        } else if let Some(game) = line.strip_prefix("game ") {
            ("game_version", game.to_string())
        } else if line.starts_with("render ") {
            ("settings", line.to_string())
        } else {
            continue;
        };
        fields.push(field);
    }
    fields
}

/// `text` percent-encoded for a query string (RFC 3986 unreserved characters kept).
fn query_escape(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for byte in text.bytes() {
        if byte.is_ascii_alphanumeric() || b"-_.~".contains(&byte) {
            out.push(byte as char);
        } else {
            out.push_str(&format!("%{byte:02X}"));
        }
    }
    out
}

/// The new-issue address of the bug form, filled from `log`'s header; `zip` is named in it.
pub fn report_url(log: &str, zip: &Path) -> String {
    let mut url = format!("{GITHUB}/issues/new?template=bug_report.yml");
    let name = zip
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_default();
    let note = format!("(Attach {name} here: Support > Report a bug saved it in the logs folder.)");
    for (id, value) in report_fields(log).into_iter().chain([("log", note)]) {
        url.push_str(&format!("&{id}={}", query_escape(&value)));
    }
    url
}

/// The report's zip: the logs of `user` and the ini. How many files went in.
pub fn report_zip(user: &Path, ini: &Path, out: &Path) -> Result<usize, String> {
    let mut files: Vec<(String, PathBuf)> = LOGS
        .iter()
        .map(|name| (name.to_string(), user.join(name)))
        .filter(|(_, path)| path.is_file())
        .collect();
    if files.is_empty() {
        return Ok(0);
    }
    if ini.is_file() {
        files.push(("spartanport.ini".to_string(), ini.to_path_buf()));
    }
    write_zip(&files, out).map(|()| files.len())
}

/// Spec 3.3.0 Parte 4 item 20: the ten most common questions in the project's issues, answered
/// in short (English; the other languages come from the i18n table).
pub const FAQ: [(&str, &str); 10] = [
    (
        "The first start after an update is slow or stutters. Is something wrong?",
        "No. After a SpartanPort update or a new GPU driver the game prepares its shaders once, for a few minutes. Later starts are quick. Stutter in the first minutes of play is the shader cache being read; Performance > \"Read the shader cache before the game starts\" waits for it instead.",
    ),
    (
        "The game loads forever or crashes at the same place.",
        "Check the game dump first: the game folder is about 40 GB and the launcher warns before playing when a file looks short. Then send a report with Support > Report a bug.",
    ),
    (
        "Which version of the game do I need?",
        "A full dump of God of War III Remastered for PS4 with its update; CUSA01623 v01.02 is the reference. The Home page shows the code and version the launcher found.",
    ),
    (
        "How do I report a crash or a bug?",
        "Support > Report a bug saves a zip with the logs and settings and opens a GitHub form with your PC's details filled in. Attach the zip and submit. Nothing is sent on its own.",
    ),
    (
        "How do I get more FPS?",
        "Lower the render resolution in Performance or turn on an upscaler (FSR or XeSS) in Graphics. Press Insert in game to see FPS, CPU and GPU in the overlay.",
    ),
    (
        "Does it run on Intel integrated graphics?",
        "It can, at a low resolution with an upscaler. Update the Intel driver first; crashes inside the Intel driver are reported with Support > Report a bug.",
    ),
    (
        "Where are my saves and logs?",
        "In the user folder of the port. Support > Open logs folder opens it; the saves are backed up there at every start.",
    ),
    (
        "My controller does not work or the buttons are wrong.",
        "Set it up in Controls; the mapper there reads any controller. Keyboard and mouse work too, and their keys are in Controls.",
    ),
    (
        "A quick time event is too hard (for example L3+R3 on Poseidon).",
        "Turn on Automatic QTE in the port's menu in game (Insert, or R3+L2 on a controller).",
    ),
    (
        "How do I change the field of view or hide the HUD?",
        "In game, hold F9 and press Up or Down to change the field of view, or use the overlay (Insert) or the pause menu. F7 hides the combat HUD. On wide screens the HUD sits at the corners; Graphics can keep it in the 16:9 middle.",
    ),
];
pub const FAQ_FOLD: &str = "support-faq";

/// The links of the Community section: (English label, address).
fn links() -> [(&'static str, String); 5] {
    [
        ("Discord", DISCORD.to_string()),
        ("GitHub", GITHUB.to_string()),
        ("Report an issue", format!("{GITHUB}/issues/new/choose")),
        (
            "Propose a feature",
            format!("{GITHUB}/issues/new?template=feature_request.yml"),
        ),
        ("Troubleshooting", format!("{GITHUB}#troubleshooting")),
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
    // The "What's new" dialog of this version, inside the launcher (not the GitHub page).
    community = community.push(flat(
        tr(lang, "Release notes"),
        Message::Notes(crate::ui::notes::NotesMessage::Open),
    ));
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
        flat(tr(lang, "Report a bug"), Message::ReportBug),
        flat(tr(lang, "Export logs (zip)"), Message::ExportLogs),
        flat(tr(lang, "Open logs folder"), Message::OpenFolder(user)),
    ]
    .spacing(6)
    .align_y(Center);

    let faq_open = state.folds.contains(FAQ_FOLD);
    let mut faq = column![fold(
        state.rtl,
        &tr(lang, "Frequently asked questions"),
        FAQ_FOLD,
        faq_open
    )]
    .spacing(2);
    if faq_open {
        for (question, answer) in FAQ {
            faq = faq.push(
                column![
                    text(tr(lang, question)).size(14),
                    text(tr(lang, answer)).size(13).style(theme::text_muted),
                ]
                .spacing(2)
                .padding([6, 0]),
            );
        }
    }
    let diagnostics_open = state.folds.contains(DIAGNOSTICS_FOLD);
    let mut page = column![
        section(state.rtl, &tr(lang, "Community")),
        // A narrow drawer in a long language moves the last buttons to a second line.
        column![community.wrap().vertical_spacing(6)].padding([4, 0]),
        faq,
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

    const HEADER: &str = "Upscaler: render 2646x1108, output 3440x1440
System: port 3.3.0 (88a625cda), started 2026-12-14 00:18:05 -0300
System: CPU AMD Ryzen 5 5600X 6-Core Processor (6 cores, 12 threads), RAM 31.9 GB
System: OS Windows 11 (build 26300)
System: GPU AMD Radeon RX 6700 XT, driver AMD proprietary driver 26.11.2 (AMD proprietary shader compiler), Vulkan 1.4.315, VRAM 12.0 GB
System: display G34WQC2 3440x1440 @ 200 Hz
System: render 2646x1108, output 3440x1440, upscaler FSR 3.1, renderer Emulated (Vulkan), HDR off
System: game CUSA01623 v01.02
Settings: upscaler=fsr3
";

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

    #[test]
    fn the_report_reads_the_logs_system_header() {
        let fields = report_fields(HEADER);
        let get = |id: &str| {
            fields
                .iter()
                .find(|(k, _)| *k == id)
                .map(|(_, v)| v.as_str())
        };
        assert_eq!(get("version"), Some("v3.3.0 (88a625cda)"));
        assert_eq!(get("os"), Some("Windows"));
        assert_eq!(
            get("cpu"),
            Some("AMD Ryzen 5 5600X 6-Core Processor (6 cores, 12 threads), RAM 31.9 GB")
        );
        assert_eq!(get("gpu"), Some("AMD Radeon RX 6700 XT, driver AMD proprietary driver 26.11.2 (AMD proprietary shader compiler)"));
        assert_eq!(get("game_version"), Some("CUSA01623 v01.02"));
        assert_eq!(get("settings"), Some("render 2646x1108, output 3440x1440, upscaler FSR 3.1, renderer Emulated (Vulkan), HDR off"));
        assert!(report_fields("").is_empty());
    }

    #[test]
    fn the_report_url_opens_the_bug_form_filled_and_nothing_else() {
        let url = report_url(HEADER, Path::new("C:/x/spartanport-report.zip"));
        assert!(
            url.starts_with(&format!("{GITHUB}/issues/new?template=bug_report.yml&")),
            "{url}"
        );
        assert!(url.contains("&os=Windows&"), "{url}");
        assert!(url.contains("&version=v3.3.0%20%2888a625cda%29"), "{url}");
        assert!(url.contains("&log="), "{url}");
        // Only the address: no user name, no path beyond the zip's name.
        assert!(!url.contains("C%3A%2Fx"), "{url}");
        assert!(url.contains("spartanport-report.zip"), "{url}");
    }

    #[test]
    fn the_report_zip_holds_the_logs_and_the_ini_never_the_saves() {
        let dir = tempfile::tempdir().unwrap();
        let user = dir.path().join("user");
        std::fs::create_dir_all(user.join("savedata")).unwrap();
        std::fs::write(user.join("last_run.log"), HEADER).unwrap();
        std::fs::write(user.join("savedata/save.bin"), b"save").unwrap();
        let ini = dir.path().join("spartanport.ini");
        std::fs::write(&ini, "fov_scale=100\n").unwrap();
        let out = dir.path().join("r.zip");
        assert_eq!(report_zip(&user, &ini, &out), Ok(2));
        let mut zip = zip::ZipArchive::new(std::fs::File::open(&out).unwrap()).unwrap();
        let mut names: Vec<String> = (0..zip.len())
            .map(|i| zip.by_index(i).unwrap().name().unwrap().to_string())
            .collect();
        names.sort();
        assert_eq!(names, ["last_run.log", "spartanport.ini"]);
    }
}
