//! The Launcher page: the launcher's own options and Linux integrations; the actions of the
//! Support page's files (the shader cache, the shortcut, Steam) run here too.
//!
//! `view` only draws. The slow work (the shortcut, the Steam bridge, the cache removal) runs on a
//! thread and comes back as a message; the Linux tools were probed once in `State::new`.

use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use iced::widget::{button, column, row as layout, text};
use iced::{Center, Element, Task};

use crate::core::desktop::{host_environment, windows_shortcut, write_linux_shortcut};
use crate::core::i18n::{tr, tr_fmt};
use crate::core::installation::Installation;
use crate::core::options::{ui_scale_choice, UI_LANGUAGES, UI_SCALES, VIDEO_BACKENDS};
use crate::core::paths::Paths;
use crate::core::platform;
use crate::core::platform::tool::SystemTools;
use crate::core::settings::Settings;
use crate::core::steam::{self, Added, Shortcut, SteamError};
use crate::core::steam_art;
use crate::ui::app::{Message, State};
use crate::ui::pages::performance::SelectRow;
use crate::ui::persist;
use crate::ui::play::{refuse_while_live, LiveAction};
use crate::ui::tasks::blocking;
use crate::ui::theme;
use crate::ui::update::UpdateMessage;
use crate::ui::widgets::row::restart;
use crate::ui::widgets::{
    checkbox, choice_pairs, row, section, select_pairs, select_pairs_small, toggle_row, Modal,
};
use crate::{APP_NAME, VERSION};

/// What names the box of the Files row's buttons (`row::control_id`).
pub const FILES_ROW: &str = "files";
pub const SHADERS_ROW: &str = "recorded shaders";

/// One check box of the page.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CheckRow {
    pub key: &'static str,
    pub label: String,
    pub hint: String,
    pub checked: bool,
    /// False for a tool this system does not have.
    pub enabled: bool,
}

/// The drop-downs of the page: the language, the scale and (off Windows) the window system.
pub fn rows(state: &State, lang: &str) -> Vec<SelectRow> {
    let app = |key: &str| state.store.text(key);
    let mut rows = vec![
        SelectRow {
            key: "ui_language",
            pairs: choice_pairs(UI_LANGUAGES, lang),
            current: app("ui_language"),
        },
        SelectRow {
            key: "ui_scale",
            pairs: choice_pairs(UI_SCALES, lang),
            // An older file's "auto" or "2" shows as the choice it now stands for (R90).
            current: ui_scale_choice(&app("ui_scale")).to_string(),
        },
    ];
    if !cfg!(windows) {
        rows.push(SelectRow {
            key: "video_backend",
            pairs: choice_pairs(VIDEO_BACKENDS, lang),
            current: app("video_backend"),
        });
    }
    rows
}

fn check_row(
    state: &State,
    key: &'static str,
    label: String,
    hint: String,
    enabled: bool,
) -> CheckRow {
    CheckRow {
        key,
        label,
        hint,
        checked: state.store.flag(key),
        enabled,
    }
}

/// The check boxes of the Launcher section, the Effects row last.
pub fn launcher_checks(state: &State, lang: &str) -> Vec<CheckRow> {
    let mut checks = vec![
        check_row(
            state,
            "discord_rpc",
            tr(lang, "Show Discord Rich Presence"),
            tr(
                lang,
                "Shows only the game name and the time played on your Discord profile.",
            ),
            true,
        ),
        check_row(
            state,
            "close_on_play",
            tr(lang, "Close the launcher when the game starts"),
            String::new(),
            true,
        ),
    ];
    if state.updater.self_update() {
        checks.push(check_row(
            state,
            "check_updates",
            tr(lang, "Check for updates when the launcher opens"),
            String::new(),
            true,
        ));
    }
    checks.push(check_row(
        state,
        "launcher_effects",
        tr(lang, "Effects"),
        tr(
            lang,
            "Embers and flames on the Home screen. Off saves GPU time.",
        ),
        true,
    ));
    checks
}

/// The check boxes of the Linux section; empty on Windows.
pub fn linux_checks(state: &State, lang: &str) -> Vec<CheckRow> {
    if cfg!(windows) {
        return Vec::new();
    }
    let tools = state.linux_tools;
    let missing = |present: bool| {
        if present {
            String::new()
        } else {
            format!("  {}", tr(lang, "Not installed."))
        }
    };
    vec![
        check_row(
            state,
            "desktop_integration",
            tr(lang, "Menu entry and icon (AppImage)"),
            tr(
                lang,
                "Creates spartanport.desktop in ~/.local/share/applications so the launcher and the game show their icon in the dock and the menu. Turning it off removes the entry.",
            ),
            true,
        ),
        check_row(
            state,
            "gamemode",
            restart(lang, "GameMode"),
            tr(
                lang,
                "Asks GameMode (gamemoderun) for the performance governor while the game runs.",
            ) + &missing(tools.gamemode),
            tools.gamemode,
        ),
        check_row(
            state,
            "mangohud",
            restart(lang, "MangoHud overlay"),
            tr(
                lang,
                "Shows MangoHud (FPS, frame times, temperatures) through its Vulkan layer.",
            ) + &missing(tools.mangohud),
            tools.mangohud,
        ),
    ]
}

/// The check boxes of the Diagnostics section.
pub fn diagnostic_checks(state: &State, lang: &str) -> Vec<CheckRow> {
    vec![
        check_row(
            state,
            "frame_stats",
            tr(lang, "Frame statistics in the log (every 5 s)"),
            String::new(),
            true,
        ),
        check_row(
            state,
            "gpu_profile",
            tr(lang, "GPU time per pass in the log"),
            String::new(),
            true,
        ),
        check_row(
            state,
            "perf_diag",
            tr(lang, "GPU wait and readback report in the log (every 5 s)"),
            tr(
                lang,
                "Shows where the frame waits for the GPU and which reads cause it. For performance tests.",
            ),
            true,
        ),
        check_row(
            state,
            "frame_capture_key",
            tr(lang, "F11 captures a frame for analysis"),
            tr(
                lang,
                "Records how the next frame is drawn into the captures folder.",
            ),
            true,
        ),
        check_row(
            state,
            "vk_validation",
            tr(
                lang,
                "Vulkan validation layers (needs the Vulkan SDK; much slower)",
            ),
            String::new(),
            true,
        ),
    ]
}

/// The setting keys of every check box that is shown.
pub fn check_keys(state: &State) -> Vec<&'static str> {
    let lang = state.lang.as_str();
    let mut all = launcher_checks(state, lang);
    all.extend(linux_checks(state, lang));
    all.extend(diagnostic_checks(state, lang));
    all.into_iter().map(|check| check.key).collect()
}

// --- View ---

pub(crate) fn check_view<'a>(rtl: bool, check: &CheckRow) -> Element<'a, Message> {
    let hint = Some(check.hint.as_str());
    if check.enabled {
        return checkbox(rtl, check.key, &check.label, check.checked, hint);
    }
    // A tool this system lacks: the box is drawn, but nothing toggles it.
    toggle_row(
        rtl,
        &check.label,
        check.checked,
        None::<fn(bool) -> Message>,
        hint,
    )
}

pub(crate) fn flat<'a>(label: String, message: Message) -> Element<'a, Message> {
    button(text(label))
        .style(theme::button_flat)
        .on_press(message)
        .into()
}

pub fn view(state: &State) -> Element<'_, Message> {
    let lang = state.lang.as_str();
    let hint = |english: &str| tr(lang, english);
    let selects = rows(state, lang);
    let pick = |key: &str| match selects.iter().find(|row| row.key == key) {
        // Mockup `.sel.sm`: the scale's short choices take a narrower box.
        Some(row) if key == "ui_scale" => select_pairs_small(key, &row.pairs, &row.current),
        Some(row) => select_pairs(key, &row.pairs, &row.current),
        None => select_pairs(key, &[], ""),
    };
    let mut page = column![
        row(
            state.rtl,
            &tr(lang, "Launcher language"),
            pick("ui_language"),
            Some(&hint("Applies when the launcher opens again.")),
        ),
        row(
            state.rtl,
            &tr(lang, "GUI Scale"),
            pick("ui_scale"),
            Some(&hint("For launcher only. Applies after Save.")),
        ),
    ]
    .spacing(2);
    for check in launcher_checks(state, lang) {
        page = page.push(check_view(state.rtl, &check));
    }

    let mut buttons = layout![].spacing(6).align_y(Center);
    if state.updater.self_update() {
        buttons = buttons.push(flat(
            tr(lang, "Check for updates"),
            Message::Update(UpdateMessage::Check { manual: true }),
        ));
    }
    buttons = buttons
        .push(flat(tr(lang, "Desktop shortcut"), Message::DesktopShortcut))
        .push(flat(tr(lang, "Add to Steam"), Message::AddToSteam))
        .push(text(format!("v{VERSION}")).style(theme::text_muted));
    // A narrow drawer in a long language moves the last buttons to a second line.
    page = page.push(column![buttons.wrap().vertical_spacing(6)].padding([10, 0]));

    if !cfg!(windows) {
        page = page.push(section(state.rtl, &tr(lang, "Linux")));
        let linux = linux_checks(state, lang);
        if let Some(first) = linux.first() {
            page = page.push(check_view(state.rtl, first));
        }
        let wayland = if state.linux_tools.wayland {
            String::new()
        } else {
            format!("  {}", tr(lang, "No Wayland session detected."))
        };
        page = page.push(row(
            state.rtl,
            &restart(lang, "Window system"),
            pick("video_backend"),
            Some(
                &(hint(
                    "Automatic lets SDL choose. Pick X11 if the window misbehaves on Wayland (it runs through XWayland).",
                ) + &wayland),
            ),
        ));
        for check in linux.iter().skip(1) {
            page = page.push(check_view(state.rtl, check));
        }
    }

    page.into()
}

// --- Actions ---

/// The shader and pipeline caches of `user_dir`.
fn cache_dir(user_dir: &Path) -> PathBuf {
    user_dir.join("cache")
}

/// The bytes of every file under the shader cache; 0 without one.
pub fn cache_size(user_dir: &Path) -> u64 {
    fn walk(folder: &Path) -> u64 {
        let Ok(entries) = std::fs::read_dir(folder) else {
            return 0;
        };
        entries
            .flatten()
            .map(|entry| {
                let path = entry.path();
                if path.is_dir() {
                    walk(&path)
                } else {
                    entry.metadata().map(|meta| meta.len()).unwrap_or(0)
                }
            })
            .sum()
    }
    walk(&cache_dir(user_dir))
}

/// Whole megabytes, halves rounded to even as the Python's `round(size / 2**20)`.
pub fn megabytes(bytes: u64) -> u64 {
    (bytes as f64 / 1_048_576.0).round_ties_even() as u64
}

/// Removes the shader and pipeline caches; they are rebuilt while playing. A missing folder is
/// fine; a folder that stays (a file open elsewhere) is the error, by its path.
pub fn clear_cache(user_dir: &Path) -> Result<(), String> {
    let cache = cache_dir(user_dir);
    let _ = std::fs::remove_dir_all(&cache);
    if cache.exists() {
        Err(cache.display().to_string())
    } else {
        Ok(())
    }
}

/// The recorded shaders of each game in the cache (`<serial>/*.meta`, `*.key` and the
/// `profile.bin` they were translated with), with their times: what the team builds the shipped
/// shader list from, ordered by when each shader was recorded. No compiled shader, driver binary or
/// game code goes in. The number of files written; 0 writes no file.
pub fn export_shaders(user_dir: &Path, out: &Path) -> Result<usize, String> {
    // A game's folder is its serial; the preparation's `CUSA01623.pre-precompile` is not.
    let is_serial = |name: &str| {
        let bytes = name.as_bytes();
        bytes.len() == 9
            && bytes[..4].iter().all(u8::is_ascii_uppercase)
            && bytes[4..].iter().all(u8::is_ascii_digit)
    };
    let read_error = |path: &Path, error: std::io::Error| format!("{}: {error}", path.display());
    let cache = cache_dir(user_dir);
    let games = match std::fs::read_dir(&cache) {
        Ok(games) => games,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(0),
        Err(error) => return Err(read_error(&cache, error)),
    };
    let mut files = Vec::new();
    // A folder that cannot be read fails the export: a partial zip would look complete.
    for game in games {
        let game = game.map_err(|error| read_error(&cache, error))?;
        let serial = game.file_name().to_string_lossy().into_owned();
        if !is_serial(&serial) || !game.path().is_dir() {
            continue;
        }
        let entries =
            std::fs::read_dir(game.path()).map_err(|error| read_error(&game.path(), error))?;
        for file in entries {
            let file = file.map_err(|error| read_error(&game.path(), error))?;
            let path = file.path();
            if file.file_name() == "profile.bin"
                || matches!(
                    path.extension().and_then(|e| e.to_str()),
                    Some("meta" | "key")
                )
            {
                let name = format!("{serial}/{}", file.file_name().to_string_lossy());
                files.push((name, path));
            }
        }
    }
    if files.is_empty() {
        return Ok(0);
    }
    files.sort();
    write_zip(&files, out).map(|()| files.len())
}

/// Zips `files` (name in the zip, file on disk) into `out`, written beside it and moved over it
/// at the end: a failed export keeps the zip saved there before.
pub(crate) fn write_zip(files: &[(String, PathBuf)], out: &Path) -> Result<(), String> {
    let mut part = out.as_os_str().to_owned();
    part.push(".part");
    let part = PathBuf::from(part);
    let write = || -> zip::result::ZipResult<()> {
        let mut archive = zip::ZipWriter::new(std::fs::File::create(&part)?);
        let options = zip::write::SimpleFileOptions::default()
            .compression_method(zip::CompressionMethod::Deflated);
        for (name, path) in files {
            let mut file = std::fs::File::open(path)?;
            let modified = file.metadata().and_then(|m| m.modified()).ok();
            let options = match modified.and_then(zip_time) {
                Some(time) => options.last_modified_time(time),
                None => options,
            };
            archive.start_file(name.as_str(), options)?;
            std::io::copy(&mut file, &mut archive)?;
        }
        archive.finish()?;
        std::fs::rename(&part, out)?;
        Ok(())
    };
    write().map_err(|error| {
        let _ = std::fs::remove_file(&part);
        error.to_string()
    })
}

/// A file time as a zip entry time (local, as zip tools read it back).
fn zip_time(time: std::time::SystemTime) -> Option<zip::DateTime> {
    use chrono::{Datelike, Timelike};
    let local: chrono::DateTime<chrono::Local> = time.into();
    zip::DateTime::from_date_and_time(
        u16::try_from(local.year()).ok()?,
        local.month() as u8,
        local.day() as u8,
        local.hour() as u8,
        local.minute() as u8,
        local.second() as u8,
    )
    .ok()
}

fn env_var(key: &str) -> Option<String> {
    std::env::var(key).ok()
}

/// The launcher the shortcuts start: the AppImage when there is one, else this executable.
fn launcher_path() -> PathBuf {
    env_var("APPIMAGE")
        .filter(|path| !path.is_empty())
        .map(PathBuf::from)
        .or_else(|| std::env::current_exe().ok())
        .unwrap_or_default()
}

/// The desktop shortcut; runs on a thread. Windows makes `SpartanPort.lnk` and returns no files.
fn make_shortcut(paths: &Paths) -> Result<Vec<String>, String> {
    if cfg!(windows) {
        let exe = std::env::current_exe().map_err(|error| error.to_string())?;
        return windows_shortcut(&paths.port_dir, &exe).map(|()| Vec::new());
    }
    let launcher = launcher_path().display().to_string();
    let mut probe = Command::new("xdg-user-dir");
    probe
        .arg("DESKTOP")
        .env_clear()
        .envs(host_environment())
        .stdin(Stdio::null());
    let desktop = probe
        .output()
        .map(|out| String::from_utf8_lossy(&out.stdout).trim().to_string())
        .unwrap_or_default();
    let desktop = if desktop.is_empty() {
        platform::home(&env_var).unwrap_or_default().join("Desktop")
    } else {
        PathBuf::from(desktop)
    };
    write_linux_shortcut(
        &format!("\"{launcher}\""),
        &launcher,
        &paths.port_dir.join("launcher").join("spartanport.png"),
        &desktop,
        None,
        &env_var,
    )
    .map_err(|error| error.to_string())
}

/// What Steam starts for `launcher`: it with `--play`, in its own folder.
pub fn steam_shortcut(launcher: &Path) -> Shortcut {
    Shortcut {
        exe: launcher.to_path_buf(),
        options: "--play".to_string(),
        start_dir: launcher.parent().map(Path::to_path_buf).unwrap_or_default(),
    }
}

/// What `add_to_steam` said, as the text of the dialog: `Ok` for the info, `Err` for the error.
pub fn steam_message(lang: &str, result: &Result<Added, SteamError>) -> Result<String, String> {
    match result {
        Ok(added) => {
            let english = if added.updated {
                "The shortcut \"{}\" was updated in Steam (accounts: {}), with its icon, capsules, background and logo. Open Steam to see it in the library."
            } else {
                "The shortcut \"{}\" was added to Steam (accounts: {}), with its icon, capsules, background and logo. Open Steam to see it in the library."
            };
            Ok(tr_fmt(
                lang,
                english,
                &[APP_NAME, &added.accounts.to_string()],
            ))
        }
        Err(SteamError::Running) => Err(tr(
            lang,
            "Steam is open. Close it completely (Steam > Exit) and click again: Steam rewrites its shortcuts when it closes.",
        )),
        Err(SteamError::NoSteam) => Err(tr(lang, "Steam was not found for this user.")),
        Err(SteamError::NoArt(_)) => Err(tr(
            lang,
            "The game folder has no sce_sys/pic1.png for the pictures.",
        )),
        Err(error) => Err(error.to_string().chars().take(400).collect()),
    }
}

/// Adds the game to Steam; on a thread.
fn add_to_steam(paths: &Paths, settings: &Settings, lang: &str) -> Result<String, String> {
    let game = settings.get_str("game_dir");
    if !Installation::read(&game, "").has_game() {
        return Err(tr(
            lang,
            "Choose the game folder with eboot.bin (CUSA01623).",
        ));
    }
    let result = steam::add_to_steam(
        Path::new(&game),
        &steam_shortcut(&launcher_path()),
        &paths.port_dir.join("launcher").join("spartanport.png"),
        &steam_art::fonts(&paths.port_dir),
        None,
        &SystemTools,
        None,
    );
    steam_message(lang, &result)
}

/// Applies the page's events.
pub fn update(state: &mut State, message: Message) -> Task<Message> {
    let lang = state.lang.clone();
    match message {
        Message::ClearShaderCache => {
            if refuse_while_live(state, LiveAction::ClearShaderCache) {
                return Task::none();
            }
            let user = state.paths.user_dir(&state.store.text("user_dir"));
            return blocking(move || cache_size(&user)).map(Message::ShaderCacheSized);
        }
        Message::ShaderCacheSized(0) => {
            state.modal = Some(Modal::info(tr(&lang, "The shader cache is already empty.")));
        }
        Message::ShaderCacheSized(bytes) => {
            let cache = cache_dir(&state.paths.user_dir(&state.store.text("user_dir")));
            let body = tr_fmt(
                &lang,
                "Delete the shader cache ({} MB in {})? The game compiles the shaders again, so the next start stutters for a few minutes.",
                &[&megabytes(bytes).to_string(), &cache.display().to_string()],
            );
            state.modal = Some(Modal::confirm(body, Message::ClearShaderCacheConfirmed));
        }
        Message::ClearShaderCacheConfirmed => {
            state.modal = None;
            let user = state.paths.user_dir(&state.store.text("user_dir"));
            return blocking(move || clear_cache(&user)).map(Message::ShaderCacheCleared);
        }
        Message::ShaderCacheCleared(Ok(())) => {
            state.modal = Some(Modal::info(tr(
                &lang,
                "Shader cache cleared. The next start stutters for a few minutes while it is rebuilt.",
            )));
        }
        Message::ShaderCacheCleared(Err(cache)) => {
            let body = tr_fmt(
                &lang,
                "Could not delete all of the shader cache; another program may be using it: {}",
                &[&cache],
            );
            state.modal = Some(Modal::error(body));
        }
        Message::ExportShaders => {
            let name = format!(
                "spartanport-shaders-{}.zip",
                chrono::Local::now().format("%Y-%m-%d")
            );
            let dialog = rfd::AsyncFileDialog::new()
                .add_filter("Zip", &["zip"])
                .set_file_name(name)
                .save_file();
            return Task::perform(dialog, |handle| {
                Message::ShaderExportPicked(handle.map(|h| h.path().to_path_buf()))
            });
        }
        Message::ShaderExportPicked(None) => {}
        Message::ShaderExportPicked(Some(out)) => {
            let user = state.paths.user_dir(&state.store.text("user_dir"));
            return blocking(move || {
                let result = export_shaders(&user, &out);
                (out, result)
            })
            .map(|(out, result)| Message::ShadersExported(out, result));
        }
        Message::ShadersExported(_, Ok(0)) => {
            state.modal = Some(Modal::info(tr(
                &lang,
                "No recorded shaders yet: play the game first.",
            )));
        }
        Message::ShadersExported(out, Ok(_)) => {
            state.modal = Some(Modal::info(tr_fmt(
                &lang,
                "Saved to {}. Send this file to the SpartanPort team: it helps make the first start smooth for everyone.",
                &[&out.display().to_string()],
            )));
        }
        Message::ShadersExported(_, Err(error)) => {
            state.modal = Some(Modal::error(tr_fmt(
                &lang,
                "Could not export the recorded shaders: {}",
                &[&error],
            )));
        }
        Message::ExportLogs => {
            let name = format!(
                "spartanport-logs-{}.zip",
                chrono::Local::now().format("%Y-%m-%d")
            );
            let dialog = rfd::AsyncFileDialog::new()
                .add_filter("Zip", &["zip"])
                .set_file_name(name)
                .save_file();
            return Task::perform(dialog, |handle| {
                Message::LogsExportPicked(handle.map(|h| h.path().to_path_buf()))
            });
        }
        Message::LogsExportPicked(None) => {}
        Message::LogsExportPicked(Some(out)) => {
            let user = state.paths.user_dir(&state.store.text("user_dir"));
            return blocking(move || {
                let result = crate::ui::pages::support::export_logs(&user, &out);
                (out, result)
            })
            .map(|(out, result)| Message::LogsExported(out, result));
        }
        Message::ReportBug => {
            // The zip holds the ini as saved now.
            if !crate::ui::persist::collect_unless_unreadable(state) {
                return Task::none();
            }
            let user = state.paths.user_dir(&state.store.text("user_dir"));
            let ini = state.paths.ini_path();
            return blocking(move || {
                let name = format!(
                    "spartanport-report-{}.zip",
                    chrono::Local::now().format("%Y-%m-%d-%H%M%S")
                );
                let out = user.join(name);
                let support = crate::ui::pages::support::report_zip(&user, &ini, &out)?;
                if support == 0 {
                    return Ok(None);
                }
                let log = std::fs::read_to_string(user.join("last_run.log")).unwrap_or_default();
                let url = crate::ui::pages::support::report_url(&log, &out);
                Ok(Some((out, url)))
            })
            .map(Message::BugReportReady);
        }
        Message::BugReportReady(Ok(None)) => {
            state.modal = Some(Modal::info(tr(&lang, "No log yet: start the game first.")));
        }
        Message::BugReportReady(Ok(Some((zip, url)))) => {
            state.modal = Some(Modal::info(tr_fmt(
                &lang,
                "Saved to {}. Your browser opens a bug report with your PC's details filled in: attach the zip there. Nothing is sent until you submit it.",
                &[&zip.display().to_string()],
            )));
            let folder = zip.parent().map(Path::to_path_buf).unwrap_or_default();
            return Task::batch([
                Task::done(Message::OpenUrl(url)),
                Task::done(Message::OpenFolder(folder)),
            ]);
        }
        Message::BugReportReady(Err(error)) => {
            state.modal = Some(Modal::error(tr_fmt(
                &lang,
                "Could not export the logs: {}",
                &[&error],
            )));
        }
        Message::LogsExported(_, Ok(0)) => {
            state.modal = Some(Modal::info(tr(&lang, "No log yet: start the game first.")));
        }
        Message::LogsExported(out, Ok(_)) => {
            state.modal = Some(Modal::info(tr_fmt(
                &lang,
                "Saved to {}. Attach it to your GitHub issue.",
                &[&out.display().to_string()],
            )));
        }
        Message::LogsExported(_, Err(error)) => {
            state.modal = Some(Modal::error(tr_fmt(
                &lang,
                "Could not export the logs: {}",
                &[&error],
            )));
        }
        Message::DesktopShortcut => {
            let paths = state.paths.clone();
            return blocking(move || make_shortcut(&paths)).map(Message::ShortcutDone);
        }
        Message::ShortcutDone(Ok(files)) => {
            let body = if files.is_empty() {
                tr(&lang, "Shortcut created on the desktop.")
            } else {
                format!("{}\n{}", tr(&lang, "Shortcut created:"), files.join("\n"))
            };
            state.modal = Some(Modal::info(body));
        }
        Message::ShortcutDone(Err(error)) => state.modal = Some(Modal::error(error)),
        Message::AddToSteam => {
            // The shortcut starts `--play`, which reads the files: they get the window's settings
            // first (Python `add_to_steam`).
            if !persist::collect_unless_unreadable(state) {
                return Task::none();
            }
            let (paths, settings) = (state.paths.clone(), state.store.app().clone());
            return blocking(move || add_to_steam(&paths, &settings, &lang))
                .map(Message::SteamDone);
        }
        Message::SteamDone(Ok(body)) => state.modal = Some(Modal::info(body)),
        Message::SteamDone(Err(error)) => state.modal = Some(Modal::error(error)),
        _ => {}
    }
    Task::none()
}
