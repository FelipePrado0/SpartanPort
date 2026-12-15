//! The program's start (Python `main`): what the arguments ask for, and the steps that run before
//! the window opens. None of these steps stops the launcher.

use std::ffi::{OsStr, OsString};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::Duration;

use indexmap::IndexMap;

use crate::core::env::{environment_of, start_up_environment};
use crate::core::i18n::tr;
use crate::core::mods;
use crate::core::paths::{default_port_dir, Paths};
use crate::core::save_backup::{copy_tree, has_saves};
use crate::core::settings::load_app_settings;
use crate::core::update::{self, is_packaged, update_dir};
use crate::core::{desktop, platform};
use crate::{APP_NAME, VERSION};

/// What the command line asks for, with the arguments each role takes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Route {
    /// `--version`: the name and the version.
    Version,
    /// `--run`: the Rust runner, with everything after it.
    Run { args: Vec<OsString> },
    /// `--play`: the Rust runner's play role.
    Play,
    /// `--prepare`: the game image of a folder, without the window or the game, for RecompLauncher's
    /// setup step; everything after it is the runner's (`--game <folder>`).
    Prepare { args: Vec<OsString> },
    /// `--install-update TARGET PID`: the downloaded version installs itself over the old one.
    /// A `pid` that is not a number is 0.
    InstallUpdate { target: PathBuf, pid: u32 },
    /// `--voice-swap`: the voice-line tool, with everything after it.
    VoiceSwap { args: Vec<OsString> },
    /// Anything else: the window.
    Launcher,
}

/// [`route_on`] for the system this program runs on.
pub fn route<S: AsRef<OsStr>>(args: &[S]) -> Route {
    route_on(args, cfg!(windows))
}

/// `--run`, `--voice-swap` and `--install-update` count first (what follows them is theirs); `--install-update`
/// needs exactly `TARGET PID` and Windows, the only system that updates itself this way. `--play`
/// counts anywhere, as in the Python `main`. Other arguments, `--script` included, are ignored.
pub fn route_on<S: AsRef<OsStr>>(args: &[S], windows: bool) -> Route {
    let is = |arg: &S, flag: &str| arg.as_ref() == OsStr::new(flag);
    let rest = || {
        args[1..]
            .iter()
            .map(|arg| arg.as_ref().to_owned())
            .collect()
    };
    match args.first() {
        Some(first) if is(first, "--run") => return Route::Run { args: rest() },
        Some(first) if is(first, "--prepare") => return Route::Prepare { args: rest() },
        Some(first) if is(first, "--voice-swap") => return Route::VoiceSwap { args: rest() },
        Some(first) if is(first, "--install-update") && windows && args.len() == 3 => {
            return Route::InstallUpdate {
                target: PathBuf::from(args[1].as_ref()),
                pid: args[2]
                    .as_ref()
                    .to_str()
                    .and_then(|pid| pid.parse().ok())
                    .unwrap_or(0),
            };
        }
        _ => {}
    }
    if args.iter().any(|arg| is(arg, "--version")) {
        return Route::Version;
    }
    if args.iter().any(|arg| is(arg, "--play")) {
        return Route::Play;
    }
    Route::Launcher
}

/// `--update-dir <folder>` of a `--play` start (RecompLauncher puts the update the player picked in
/// one): the folder, when it holds an `eboot.bin`. A folder without one (the pick was skipped) or no
/// such argument is `None`, and the saved update folder stays.
pub fn update_dir_arg(args: &[OsString]) -> Option<PathBuf> {
    let at = args.iter().position(|arg| arg == "--update-dir")?;
    let dir = std::path::absolute(args.get(at + 1)?).ok()?;
    dir.join("eboot.bin").is_file().then_some(dir)
}

/// Python `install_update`: waits for the old launcher (`pid`) to close, copies this version
/// (`source`) over `target` and starts it. Returns the exit code.
pub fn install_update(source: &Path, target: &Path, pid: u32, lang: &str) -> i32 {
    platform::wait_for_process(pid, Duration::from_secs(60));
    let mut pause = || std::thread::sleep(Duration::from_secs(1));
    if update::install_over(source, target, 30, &mut pause).is_err() {
        platform::show_error(
            APP_NAME,
            &tr(
                lang,
                "Could not install the update. Download it from the releases page.",
            ),
        );
        let _ = desktop::open_url(update::RELEASES_PAGE);
        return 1;
    }
    let started = Command::new(target.join("SpartanPort.exe"))
        .current_dir(target)
        .stdin(Stdio::null())
        .spawn();
    match started {
        Ok(_) => 0,
        Err(error) => {
            platform::show_error(APP_NAME, &error.to_string());
            1
        }
    }
}

/// What every route starts from: the folders and the environment, upper-cased once.
#[derive(Debug, Clone)]
pub struct Context {
    pub paths: Paths,
    pub env: IndexMap<String, String>,
    /// The data folder is RecompLauncher's (`RECOMPLAUNCHER_DATA`), not one set by hand.
    pub data_from_recomplauncher: bool,
}

/// The route and its [`Context`], in the Python's order: the environment (on Windows with upper
/// case names, as `os.environ`), then the folders from it. The `--run` folders start at the port
/// the runner resolves. Nothing here touches the process: see [`apply_to_process`].
pub fn start(
    args: &[OsString],
    exe_dir: &Path,
    vars: impl IntoIterator<Item = (OsString, OsString)>,
    windows: bool,
) -> (Route, Context) {
    let route = route_on(args, windows);
    let mut env = environment_of(vars);
    if windows {
        env = env
            .into_iter()
            .map(|(key, value)| (key.to_uppercase(), value))
            .collect();
    }
    let given = |key: &str| env.get(key).is_some_and(|value| !value.is_empty());
    let data_from_recomplauncher = !given("SPARTAN_DATA_DIR") && given("RECOMPLAUNCHER_DATA");
    start_up_environment(&mut env, windows);
    let port_dir = default_port_dir(exe_dir);
    let read = |env: &IndexMap<String, String>, port: Option<&Path>| {
        let port = port.map(|port| port.to_string_lossy().into_owned());
        Paths::from_env(&port_dir, &|key| match (key, &port) {
            ("SPARTAN_PORT_DIR", Some(port)) => Some(port.clone()),
            _ => env.get(key).cloned(),
        })
    };
    let mut paths = read(&env, None);
    if matches!(route, Route::Run { .. } | Route::Prepare { .. }) {
        if let Ok(resolved) = mods::resolve(&paths.port_dir) {
            if resolved != paths.port_dir {
                paths = read(&env, Some(&resolved));
            }
        }
    }
    let context = Context {
        paths,
        env,
        data_from_recomplauncher,
    };
    (route, context)
}

/// Sets what `context` changed in this process's environment, for the code that reads it there
/// (the window and the game it starts). Runs while the program has a single thread.
pub fn apply_to_process(context: &Context) {
    for (key, value) in &context.env {
        if std::env::var_os(key).as_deref() != Some(OsStr::new(value)) {
            std::env::set_var(key, value);
        }
    }
}

/// Under RecompLauncher the data folder is its own (`RECOMPLAUNCHER_DATA`), no longer the port
/// folder: the first start there copies the old saves over (see [`copy_old_saves`]). A failure is
/// logged and tried again at the next start.
pub fn copy_old_data(context: &Context) {
    let Context { paths, .. } = context;
    if !context.data_from_recomplauncher || paths.port_dir == paths.data_dir {
        return;
    }
    let from = paths.port_dir.display();
    match copy_old_saves(&paths.port_dir, &paths.data_dir) {
        Ok(true) => log_failure(&paths.data_dir, &format!("Copied the saves from {from}")),
        Ok(false) => {}
        Err(error) => log_failure(
            &paths.data_dir,
            &format!("Could not copy the saves from {from}: {error}"),
        ),
    }
}

/// When `new_data/user/savedata` holds no saves and `old_data/user/savedata` does: copies them
/// (never moves) with `trophies.dat`, and `settings.json`/`spartanport.ini` where the new folder
/// has none. The shader cache and the logs stay behind. The saves go to `savedata.tmp` first and
/// are renamed last, so a copy cut short leaves no half of them; a failure removes the temporary
/// folder. Done once: [`MIGRATED`] in the new user folder keeps saves deleted there later from
/// coming back. A new savedata folder that cannot be read is an error and nothing is touched.
/// `Ok(true)`: copied.
pub fn copy_old_saves(old_data: &Path, new_data: &Path) -> std::io::Result<bool> {
    let (old_user, new_user) = (old_data.join("user"), new_data.join("user"));
    let saves = new_user.join("savedata");
    if new_user.join(MIGRATED).exists()
        || holds_files(&saves)?
        || !has_saves(&old_user.join("savedata"))
    {
        return Ok(false);
    }
    std::fs::create_dir_all(&new_user)?;
    let temporary = new_user.join("savedata.tmp");
    // Left by a start that died while copying.
    let _ = std::fs::remove_dir_all(&temporary);
    let copied = (|| {
        copy_tree(&old_user.join("savedata"), &temporary)?;
        for (from, to) in [
            (old_user.join("trophies.dat"), new_user.join("trophies.dat")),
            (
                old_data.join("settings.json"),
                new_data.join("settings.json"),
            ),
            (
                old_data.join("spartanport.ini"),
                new_data.join("spartanport.ini"),
            ),
        ] {
            if from.is_file() && !to.exists() {
                let part = to.with_extension("tmp");
                std::fs::copy(&from, &part)
                    .and_then(|_| std::fs::rename(&part, &to))
                    .inspect_err(|_| drop(std::fs::remove_file(&part)))?;
            }
        }
        // Only empty folders can be there: a file found now stops the copy instead of going.
        if saves.exists() {
            remove_empty_dirs(&saves)?;
        }
        std::fs::rename(&temporary, &saves)
    })();
    if copied.is_err() {
        let _ = std::fs::remove_dir_all(&temporary);
    }
    copied?;
    std::fs::write(new_user.join(MIGRATED), b"")?;
    Ok(true)
}

/// In the new user folder once the saves were copied there.
const MIGRATED: &str = ".migrated_from_exe_folder";

/// Whether `folder` holds a file at any depth; a missing folder holds none, any other read error
/// is returned (it may hide saves).
fn holds_files(folder: &Path) -> std::io::Result<bool> {
    let entries = match std::fs::read_dir(folder) {
        Ok(entries) => entries,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(error),
    };
    for entry in entries {
        let entry = entry?;
        if !entry.file_type()?.is_dir() || holds_files(&entry.path())? {
            return Ok(true);
        }
    }
    Ok(false)
}

/// Removes `dir` and the empty folders in it, deepest first; a file anywhere makes it fail and stay.
fn remove_empty_dirs(dir: &Path) -> std::io::Result<()> {
    for entry in std::fs::read_dir(dir)? {
        let entry = entry?;
        if entry.file_type()?.is_dir() {
            remove_empty_dirs(&entry.path())?;
        }
    }
    std::fs::remove_dir(dir)
}

/// In the data folder: how the window starts. `starting VERSION` until the window has run a
/// while; a mark still there means the start died, and a driver that takes the process down
/// leaves nothing else behind. Each death moves one step away from the default: Direct3D 12 only
/// (`trying-dx12` until it has run a while, then `dx12`), and last the software renderer, which
/// opens anywhere but is slow.
pub const WINDOW_STATE: &str = "launcher_gpu.txt";
/// In the data folder: what stopped the launcher. A windowed program has no console to say it on.
const ERROR_LOG: &str = "launcher_error.log";
/// A mark younger than this is another launcher still starting, not a dead one: a second click
/// must not push a healthy PC towards the slow software renderer.
const WINDOW_RETRY: Duration = Duration::from_secs(10);

/// The environment variable the window has to start with, if any. `chosen`: a backend set by hand
/// wins. `dx12`: the system has Direct3D 12, which leaves out the Vulkan drivers the default
/// loads. A failed write only costs the fallback.
pub fn prepare_window(
    data_dir: &Path,
    chosen: bool,
    dx12: bool,
) -> Option<(&'static str, &'static str)> {
    if chosen {
        return None;
    }
    let state = data_dir.join(WINDOW_STATE);
    let last = std::fs::read_to_string(&state).unwrap_or_default();
    let step = last.strip_suffix(VERSION).map(str::trim_end);
    let fresh = std::fs::metadata(&state)
        .and_then(|metadata| metadata.modified())
        .is_ok_and(|at| at.elapsed().is_ok_and(|age| age < WINDOW_RETRY));
    let next = match step {
        Some(going @ ("starting" | "trying-dx12")) if fresh => going,
        Some("software" | "trying-dx12") => "software",
        Some("starting") if !dx12 => "software",
        Some("starting" | "dx12") => "trying-dx12",
        _ => "starting",
    };
    if step != Some(next) {
        let _ = std::fs::write(&state, format!("{next} {VERSION}"));
    }
    match next {
        "software" => Some(("ICED_BACKEND", "tiny-skia")),
        "trying-dx12" => Some(("WGPU_BACKEND", "dx12")),
        _ => None,
    }
}

/// The window works: the default needs no mark, and `dx12` stays for the next start. `software`
/// stays until the next version.
pub fn confirm_window(data_dir: &Path) {
    let state = data_dir.join(WINDOW_STATE);
    let Ok(last) = std::fs::read_to_string(&state) else {
        return;
    };
    if last.starts_with("starting ") {
        let _ = std::fs::remove_file(state);
    } else if last.starts_with("trying-dx12 ") {
        let _ = std::fs::write(state, format!("dx12 {VERSION}"));
    }
}

/// Adds one line to the error log; with nowhere to write it, the failure stays unrecorded.
pub fn log_failure(data_dir: &Path, text: &str) {
    let at = chrono::Local::now().format("%Y-%m-%d %H:%M:%S");
    let line = format!("{at} {VERSION}: {}\n", text.replace('\n', " "));
    let file = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(data_dir.join(ERROR_LOG));
    if let Ok(mut file) = file {
        let _ = file.write_all(line.as_bytes());
    }
}

/// The steps between the arguments and the window, in the Python `main`'s order: the settings,
/// the Linux menu entry and what a finished update left behind. The language is the window's
/// (`State::new`).
pub fn prepare(paths: &Paths) {
    // Python `WINDOWS and FROZEN and UPDATE_DIR not in PORT_DIR.parents`: the installed Windows
    // launcher, not the copy that runs from a downloaded update.
    let installed = cfg!(windows) && is_packaged() && !runs_from_update_dir(&paths.port_dir);
    let settings = load_app_settings(paths);
    if !cfg!(windows) {
        let env = |key: &str| std::env::var(key).ok();
        let appimage = env("APPIMAGE");
        let icon = paths.port_dir.join("launcher").join("spartanport.png");
        desktop::integrate_desktop(
            settings.flag("desktop_integration"),
            appimage.as_deref(),
            &icon,
            &paths.data_dir,
            None,
            &env,
        );
    }
    if installed {
        // In use or already gone: tried again at the next start.
        let _ = std::fs::remove_dir_all(update_dir());
    }
}

/// Python `UPDATE_DIR in PORT_DIR.parents`: this copy runs from a downloaded update. Both folders
/// are compared in their canonical form, so a short (8.3) temporary folder still matches.
fn runs_from_update_dir(port_dir: &Path) -> bool {
    let port = port_dir
        .canonicalize()
        .unwrap_or_else(|_| port_dir.to_path_buf());
    let update = update_dir();
    let update = update.canonicalize().unwrap_or(update);
    port != update && port.starts_with(&update)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_folder_holding_a_file_is_never_removed() {
        let dir = tempfile::tempdir().unwrap();
        let saves = dir.path().join("savedata");
        std::fs::create_dir_all(saves.join("empty/deeper")).unwrap();
        std::fs::create_dir_all(saves.join("slot0")).unwrap();
        std::fs::write(saves.join("slot0/SAVE.DAT"), b"save").unwrap();
        assert!(remove_empty_dirs(&saves).is_err());
        assert_eq!(
            std::fs::read(saves.join("slot0/SAVE.DAT")).unwrap(),
            b"save"
        );

        std::fs::remove_file(saves.join("slot0/SAVE.DAT")).unwrap();
        remove_empty_dirs(&saves).unwrap();
        assert!(!saves.exists());
    }
}
