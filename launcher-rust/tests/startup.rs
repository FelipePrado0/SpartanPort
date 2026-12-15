#![allow(clippy::unwrap_used, clippy::expect_used)]
//! The program's start: what the arguments ask for, the first language and the window.

use std::collections::BTreeMap;
use std::ffi::OsString;
use std::path::{Path, PathBuf};

use iced::{window, Point, Size};
use spartanport_launcher::core::i18n::launcher_language;
use spartanport_launcher::core::paths::Paths;
use spartanport_launcher::core::release::ReleaseId;
use spartanport_launcher::core::settings::app_defaults;
use spartanport_launcher::startup::{
    confirm_window, copy_old_data, copy_old_saves, log_failure, prepare_window, route, route_on,
    start, Context, Route, WINDOW_STATE,
};
use spartanport_launcher::ui::app::{
    self, centred_position, fitted_window, window_message, Message, State, WINDOW_SIZE,
};
use spartanport_launcher::ui::theme::window_zoom;
use spartanport_launcher::VERSION;

#[test]
fn arguments_route_to_their_roles() {
    let none: [&str; 0] = [];
    assert_eq!(route(&none), Route::Launcher);
    assert_eq!(route(&["--version"]), Route::Version);
    // The update installer: `--install-update TARGET PID`, on Windows only.
    let update = ["--install-update", r"C:\Port", "1234"];
    assert_eq!(
        route_on(&update, true),
        Route::InstallUpdate {
            target: r"C:\Port".into(),
            pid: 1234
        }
    );
    // Not the installer elsewhere, so it is the window.
    assert_eq!(route_on(&update, false), Route::Launcher);
    assert_eq!(
        route_on(&["--install-update", "a.zip"], true),
        Route::Launcher
    );
    assert_eq!(
        route_on(&["--install-update", "a", "1", "b"], true),
        Route::Launcher
    );
    // `--script` is an ordinary argument now.
    assert_eq!(route(&["--script", "prepare.py"]), Route::Launcher);
    assert_eq!(route(&["--script", "x.py", "--version"]), Route::Version);
    // Anything else opens the window; the Python ignores unknown arguments too.
    assert_eq!(route(&["--fullscreen"]), Route::Launcher);
    assert_eq!(route(&["play"]), Route::Launcher);
}

#[test]
fn install_update_carries_target_and_pid() {
    assert_eq!(
        route_on(&["--install-update", "C:/t", "42"], true),
        Route::InstallUpdate {
            target: "C:/t".into(),
            pid: 42
        }
    );
    // An unreadable pid is 0, as the launcher has always taken it.
    assert_eq!(
        route_on(&["--install-update", "C:/t", "x"], true),
        Route::InstallUpdate {
            target: "C:/t".into(),
            pid: 0
        }
    );
}

#[test]
fn run_carries_everything_after_it() {
    let args = |list: &[&str]| list.iter().map(OsString::from).collect::<Vec<_>>();
    assert_eq!(route(&["--run"]), Route::Run { args: Vec::new() });
    assert_eq!(
        route(&["--run", "--timeout", "5", "--play"]),
        Route::Run {
            args: args(&["--timeout", "5", "--play"])
        }
    );
}

#[test]
fn update_dir_is_used_only_when_it_holds_an_eboot() {
    use spartanport_launcher::startup::update_dir_arg;
    let args = |list: &[&std::ffi::OsStr]| list.iter().map(OsString::from).collect::<Vec<_>>();
    let dir = tempfile::tempdir().unwrap();
    let given = args(&[
        "--play".as_ref(),
        "--update-dir".as_ref(),
        dir.path().as_os_str(),
    ]);
    assert_eq!(
        update_dir_arg(&given),
        None,
        "a skipped pick has no eboot.bin"
    );
    std::fs::write(dir.path().join("eboot.bin"), b"x").unwrap();
    assert_eq!(update_dir_arg(&given), Some(dir.path().to_path_buf()));
    assert_eq!(update_dir_arg(&args(&["--play".as_ref()])), None);
    assert_eq!(update_dir_arg(&args(&["--update-dir".as_ref()])), None);
}

#[test]
fn prepare_carries_everything_after_it() {
    let args = |list: &[&str]| list.iter().map(OsString::from).collect::<Vec<_>>();
    assert_eq!(
        route(&["--prepare", "--game", "C:/dump"]),
        Route::Prepare {
            args: args(&["--game", "C:/dump"])
        }
    );
    // Only as the first argument, like `--run`: elsewhere it is ignored.
    assert_eq!(route(&["--game", "x", "--prepare"]), Route::Launcher);
}

#[test]
fn run_and_play_are_their_own_routes() {
    // `--play` counts anywhere, as in the Python `main`.
    assert_eq!(route(&["--play"]), Route::Play);
    assert_eq!(route(&["--fullscreen", "--play"]), Route::Play);
}

#[cfg(windows)]
#[test]
fn install_update_copies_and_starts_the_new_launcher() {
    use spartanport_launcher::startup::install_update;
    let dir = tempfile::tempdir().unwrap();
    let (source, target) = (dir.path().join("source"), dir.path().join("target"));
    std::fs::create_dir_all(source.join("bin")).unwrap();
    std::fs::create_dir_all(&target).unwrap();
    std::fs::copy(
        env!("CARGO_BIN_EXE_fake-game"),
        source.join("SpartanPort.exe"),
    )
    .unwrap();
    std::fs::write(source.join("bin").join("x"), "new").unwrap();
    std::fs::write(target.join("settings.json"), "mine").unwrap();
    // A process that has already ended: waiting for it returns at once.
    let mut child = std::process::Command::new(env!("CARGO_BIN_EXE_fake-game"))
        .spawn()
        .unwrap();
    let pid = child.id();
    child.wait().unwrap();
    assert_eq!(install_update(&source, &target, pid, "en"), 0);
    assert!(target.join("bin").join("x").exists());
    assert_eq!(
        std::fs::read_to_string(target.join("settings.json")).unwrap(),
        "mine"
    );
}

#[test]
fn run_without_a_probe_fails_with_the_python_message() {
    let dir = tempfile::tempdir().unwrap();
    let out = std::process::Command::new(LAUNCHER)
        .arg("--run")
        .env("SPARTAN_PORT_DIR", dir.path())
        .output()
        .unwrap();
    assert_eq!(out.status.code(), Some(1));
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("spartanport-probe"), "{stdout}");
    assert!(
        stdout.contains("not found: build it with build.sh"),
        "{stdout}"
    );
}

/// The launcher program cargo built for these tests.
const LAUNCHER: &str = env!("CARGO_BIN_EXE_spartanport-launcher");

#[test]
fn version_prints_the_name_and_the_version() {
    let out = std::process::Command::new(LAUNCHER)
        .arg("--version")
        .output()
        .unwrap();
    assert!(out.status.success());
    assert_eq!(
        String::from_utf8_lossy(&out.stdout).trim(),
        format!("SpartanPort {}", ReleaseId::this().plain())
    );
}

/// No console window opens with the launcher: Windows starts it as a windowed program
/// (`IMAGE_SUBSYSTEM_WINDOWS_GUI` in the PE optional header).
#[cfg(windows)]
#[test]
fn the_launcher_is_a_windowed_program() {
    let exe = std::fs::read(LAUNCHER).unwrap();
    let word = |at: usize| u16::from_le_bytes([exe[at], exe[at + 1]]);
    let pe = u32::from_le_bytes([exe[0x3c], exe[0x3d], exe[0x3e], exe[0x3f]]) as usize;
    assert_eq!(&exe[pe..pe + 4], b"PE\0\0");
    // The PE signature (4 bytes) and the file header (20) come first; Subsystem is at 68.
    assert_eq!(word(pe + 24 + 68), 2, "IMAGE_SUBSYSTEM_WINDOWS_GUI");
}

/// Explorer, the taskbar and a shortcut to the exe show its icon: `build.rs` embeds
/// `assets/spartanport.ico` as an `RT_GROUP_ICON` resource (R92, M14).
#[cfg(windows)]
#[test]
fn the_launcher_carries_its_icon() {
    let exe = std::fs::read(LAUNCHER).unwrap();
    let u16_at = |at: usize| u16::from_le_bytes([exe[at], exe[at + 1]]) as usize;
    let u32_at =
        |at: usize| u32::from_le_bytes([exe[at], exe[at + 1], exe[at + 2], exe[at + 3]]) as usize;
    let pe = u32_at(0x3c);
    let sections = u16_at(pe + 6);
    let optional = pe + 24;
    assert_eq!(u16_at(optional), 0x20b, "PE32+");
    // The resource table is the third data directory of the PE32+ optional header.
    let resources = u32_at(optional + 112 + 2 * 8);
    assert_ne!(resources, 0, "no resource table");
    let table = optional + u16_at(pe + 20);
    let offset = (0..sections)
        .map(|index| table + index * 40)
        .find_map(|section| {
            let (size, address, raw) = (
                u32_at(section + 8),
                u32_at(section + 12),
                u32_at(section + 20),
            );
            (address..address + size)
                .contains(&resources)
                .then(|| resources - address + raw)
        })
        .unwrap();
    // The root directory's entries name the resource types: 14 is RT_GROUP_ICON.
    let named = u16_at(offset + 12);
    let ids = u16_at(offset + 14);
    let types: Vec<usize> = (named..named + ids)
        .map(|entry| u32_at(offset + 16 + entry * 8))
        .collect();
    assert!(types.contains(&14), "resource types {types:?}");
}

#[test]
fn first_start_is_in_english_when_the_system_language_is_unknown() {
    // The translations are partial; 'System' stays a choice in Advanced.
    let defaults = app_defaults(&|_| None);
    let ui_language = defaults["ui_language"].as_str().unwrap();
    assert_eq!(ui_language, "en");
    assert_eq!(launcher_language(ui_language, || "xx".to_string()), "en");
    // 'System' (empty) follows the system language.
    assert_eq!(launcher_language("", || "pt".to_string()), "pt");
}

#[test]
fn the_window_zoom_leaves_out_the_desktop_scale() {
    // iced already draws at the desktop's scale; the zoom adds only what GUI Scale asks beyond it.
    assert_eq!(window_zoom(1.5, 1.5), 1.0);
    assert_eq!(window_zoom(1.0, 2.0), 0.5);
    assert!((window_zoom(2.0, 1.5) - 4.0 / 3.0).abs() < 1e-6);
    assert_eq!(window_zoom(2.0, 0.0), 2.0);
}

#[test]
fn the_window_fits_in_90_percent_of_the_monitor() {
    assert_eq!(fitted_window(None), WINDOW_SIZE);
    assert_eq!(fitted_window(Some(Size::new(1920.0, 1080.0))), WINDOW_SIZE);
    assert_eq!(
        fitted_window(Some(Size::new(1366.0, 768.0))),
        Size::new(1229.0, 691.0)
    );
    // A monitor without a size (Wayland: an output with no current mode) counts as unknown.
    for unknown in [
        Size::ZERO,
        Size::new(-1920.0, 1080.0),
        Size::new(1920.0, 0.0),
        Size::new(f32::NAN, 1080.0),
        Size::new(f32::INFINITY, 1080.0),
    ] {
        assert_eq!(fitted_window(Some(unknown)), WINDOW_SIZE, "{unknown:?}");
    }
    // Centred, in the desktop's units: at zoom 2 a logical pixel is two of them.
    let monitor = Size::new(1920.0, 1080.0);
    assert_eq!(
        centred_position(monitor, WINDOW_SIZE, 1.0),
        Point::new(320.0, 140.0)
    );
    let monitor = Size::new(960.0, 540.0);
    let size = fitted_window(Some(monitor));
    assert_eq!(size, Size::new(864.0, 486.0));
    assert_eq!(centred_position(monitor, size, 2.0), Point::new(96.0, 54.0));
}

#[test]
fn window_events_become_messages() {
    let id = window::Id::unique();
    assert!(matches!(
        window_message((id, window::Event::Focused)),
        Some(Message::WindowFocused(true))
    ));
    assert!(matches!(
        window_message((id, window::Event::Unfocused)),
        Some(Message::WindowFocused(false))
    ));
    let opened = window::Event::Opened {
        position: None,
        size: Size::new(1000.0, 700.0),
    };
    assert!(matches!(
        window_message((id, opened)),
        Some(Message::WindowOpened(at, size)) if at == id && size == Size::new(1000.0, 700.0)
    ));
    assert!(matches!(
        window_message((id, window::Event::Resized(Size::new(1300.0, 820.0)))),
        Some(Message::Resized(_))
    ));
    assert!(matches!(
        window_message((id, window::Event::Rescaled(1.25))),
        Some(Message::DesktopRescaled(factor)) if factor == 1.25
    ));
    assert!(window_message((id, window::Event::CloseRequested)).is_none());
}

/// A state over `dir` only, with `settings` as its `settings.json`.
fn state_with(dir: &Path, settings: &str) -> State {
    std::fs::write(dir.join("settings.json"), settings).unwrap();
    let root = dir.display().to_string();
    let env = move |key: &str| match key {
        "APPDATA" | "USERPROFILE" | "HOME" | "XDG_CONFIG_HOME" => Some(root.clone()),
        _ => None,
    };
    State::new(Paths::from_env(dir, &env))
}

#[test]
fn a_new_desktop_scale_keeps_the_chosen_zoom() {
    let dir = tempfile::tempdir().unwrap();
    // GUI Scale 1 on a 150 % laptop, then the window is dragged to a 100 % monitor.
    let mut state = state_with(dir.path(), r#"{"ui_scale": "1"}"#);
    let id = window::Id::unique();
    let _ = app::update(&mut state, Message::WindowOpened(id, WINDOW_SIZE));
    let _ = app::update(&mut state, Message::DesktopScale(1.5));
    assert!((window_zoom(state.scale, state.desktop_scale) - 1.0 / 1.5).abs() < 1e-6);
    let _ = app::update(&mut state, Message::DesktopRescaled(1.0));
    assert_eq!((state.desktop_scale, state.scale), (1.0, 1.0));
    assert_eq!(window_zoom(state.scale, state.desktop_scale), 1.0);
    // The window keeps its place and size: only a new zoom, no refit.
    assert_eq!(state.window_size, WINDOW_SIZE);

    // GUI Scale 1.5 (R90) stays 1.5 screen pixels per logical pixel on either desktop.
    let dir = tempfile::tempdir().unwrap();
    let mut state = state_with(dir.path(), r#"{"ui_scale": "1.5"}"#);
    let _ = app::update(&mut state, Message::WindowOpened(id, WINDOW_SIZE));
    let _ = app::update(&mut state, Message::DesktopScale(1.5));
    assert_eq!(state.scale, 1.5);
    assert_eq!(window_zoom(state.scale, state.desktop_scale), 1.0);
    let _ = app::update(&mut state, Message::DesktopRescaled(1.0));
    assert_eq!((state.desktop_scale, state.scale), (1.0, 1.5));
    assert_eq!(window_zoom(state.scale, state.desktop_scale), 1.5);

    // An older file's "2" is 1.5x; "auto" follows the new desktop (no monitor known here).
    for (stored, scale) in [("2", 1.5), ("auto", 2.0)] {
        let dir = tempfile::tempdir().unwrap();
        let mut state = state_with(dir.path(), &format!(r#"{{"ui_scale": "{stored}"}}"#));
        let _ = app::update(&mut state, Message::WindowOpened(id, WINDOW_SIZE));
        let _ = app::update(&mut state, Message::DesktopScale(1.5));
        let _ = app::update(&mut state, Message::DesktopRescaled(2.0));
        assert_eq!((state.desktop_scale, state.scale), (2.0, scale), "{stored}");
    }
}

#[test]
fn auto_scale_follows_the_desktop_and_fits_the_monitor() {
    let id = window::Id::unique();
    // No GUI Scale stored: Auto. A Retina Mac (2x, 2940 × 1912 screen pixels), reported by iced in
    // logical pixels of the zoom when asked (2x): the interface at 2x, the window at full size.
    let dir = tempfile::tempdir().unwrap();
    let mut state = state_with(dir.path(), "{}");
    assert_eq!(state.store.text("ui_scale"), "auto");
    let _ = app::update(&mut state, Message::WindowOpened(id, WINDOW_SIZE));
    let _ = app::update(&mut state, Message::DesktopScale(2.0));
    assert_eq!(state.scale, 2.0);
    let _ = app::update(
        &mut state,
        Message::MonitorSize(Some(Size::new(1470.0, 956.0))),
    );
    assert_eq!(state.scale, 2.0);
    assert_eq!(window_zoom(state.scale, state.desktop_scale), 1.0);
    assert_eq!(state.window_size, WINDOW_SIZE);

    // A 1080p laptop at 125 %: 1.25 would not fit, so the zoom that keeps 800 within 90 % of
    // 1080, and the whole 1280 × 800 window.
    let dir = tempfile::tempdir().unwrap();
    let mut state = state_with(dir.path(), r#"{"ui_scale": "auto"}"#);
    let _ = app::update(&mut state, Message::WindowOpened(id, WINDOW_SIZE));
    let _ = app::update(&mut state, Message::DesktopScale(1.25));
    assert_eq!(state.scale, 1.25);
    let _ = app::update(
        &mut state,
        Message::MonitorSize(Some(Size::new(1536.0, 864.0))),
    );
    assert!((state.scale - 1.215).abs() < 1e-4, "{}", state.scale);
    assert_eq!(state.window_size.width, WINDOW_SIZE.width);
    assert!(state.window_size.height >= WINDOW_SIZE.height - 1.0);

    // Dragged to a 100 % monitor: Auto is 1x there.
    let _ = app::update(&mut state, Message::DesktopRescaled(1.0));
    assert_eq!(state.scale, 1.0);
    let _ = app::update(
        &mut state,
        Message::MonitorSize(Some(Size::new(1920.0, 1080.0))),
    );
    assert_eq!((state.scale, state.window_size), (1.0, WINDOW_SIZE));
}

#[test]
fn the_window_fits_the_monitor_at_1_5x() {
    // R49/R70 at GUI Scale 1.5 on a 100 % 1920 × 1080 monitor: iced reports the monitor in
    // logical pixels of the total zoom (1280 × 720), and the window takes 90 % of that.
    let dir = tempfile::tempdir().unwrap();
    let mut state = state_with(dir.path(), r#"{"ui_scale": "1.5"}"#);
    let id = window::Id::unique();
    let _ = app::update(&mut state, Message::WindowOpened(id, WINDOW_SIZE));
    let _ = app::update(&mut state, Message::DesktopScale(1.0));
    assert_eq!(window_zoom(state.scale, state.desktop_scale), 1.5);
    let _ = app::update(
        &mut state,
        Message::MonitorSize(Some(Size::new(1280.0, 720.0))),
    );
    assert_eq!(state.window_size, Size::new(1152.0, 648.0));
}

#[test]
fn the_desktop_scale_is_read_when_the_window_opens() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path().display().to_string();
    let env = move |key: &str| match key {
        "APPDATA" | "USERPROFILE" | "HOME" | "XDG_CONFIG_HOME" => Some(root.clone()),
        _ => None,
    };
    // GUI Scale 1x (R90); the default, Auto, is `auto_scale_follows_the_desktop_and_fits_the_monitor`.
    std::fs::write(dir.path().join("settings.json"), r#"{"ui_scale": "1"}"#).unwrap();
    let mut state = State::new(Paths::from_env(dir.path(), &env));
    let id = window::Id::unique();
    let _ = app::update(
        &mut state,
        Message::WindowOpened(id, Size::new(1000.0, 700.0)),
    );
    assert_eq!(state.window_size, Size::new(1000.0, 700.0));
    assert_eq!(state.scale, 1.0);
    // 1x takes the desktop's 150 % back out.
    let _ = app::update(&mut state, Message::DesktopScale(1.5));
    assert_eq!(state.desktop_scale, 1.5);
    assert_eq!(state.scale, 1.0);
    assert!((window_zoom(state.scale, state.desktop_scale) - 1.0 / 1.5).abs() < 1e-6);
    let _ = app::update(
        &mut state,
        Message::MonitorSize(Some(Size::new(1366.0, 768.0))),
    );
    assert_eq!(state.window_size, Size::new(1229.0, 691.0));
    // A monitor that reports no size leaves the window at its usual size, minimum included.
    let _ = app::update(&mut state, Message::MonitorSize(Some(Size::ZERO)));
    assert_eq!(state.window_size, WINDOW_SIZE);
}

#[test]
fn voice_swap_is_its_own_role() {
    let args = |list: &[&str]| list.iter().map(OsString::from).collect::<Vec<_>>();
    assert_eq!(
        route(&["--voice-swap", "--help"]),
        Route::VoiceSwap {
            args: args(&["--help"])
        }
    );
    assert_eq!(
        route(&["--voice-swap", "a", "--play"]),
        Route::VoiceSwap {
            args: args(&["a", "--play"])
        }
    );
}

fn vars(pairs: &[(&str, &str)]) -> Vec<(OsString, OsString)> {
    pairs
        .iter()
        .map(|(k, v)| ((*k).into(), (*v).into()))
        .collect()
}

#[test]
fn run_paths_start_at_the_resolved_port() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::create_dir(dir.path().join("a")).unwrap();
    std::fs::create_dir(dir.path().join("port")).unwrap();
    let crooked = dir.path().join("a").join("..").join("port");
    let (_, context) = start(&[OsString::from("--run")], &crooked, Vec::new(), true);
    let found = std::fs::canonicalize(dir.path().join("port")).unwrap();
    let found = found.to_string_lossy().replace(r"\\?\", "");
    assert_eq!(context.paths.port_dir.to_string_lossy(), found);
    // Their data folder follows.
    assert_eq!(context.paths.data_dir, context.paths.port_dir);
}

#[test]
fn windows_names_are_upper_case() {
    let (_, context) = start(&[], Path::new("."), vars(&[("spartan_x", "1")]), true);
    assert_eq!(context.env["SPARTAN_X"], "1");
    assert!(!context.env.contains_key("spartan_x"));
}

#[test]
fn a_window_start_that_never_finished_moves_one_step_away() {
    const DX12: Option<(&str, &str)> = Some(("WGPU_BACKEND", "dx12"));
    const SOFTWARE: Option<(&str, &str)> = Some(("ICED_BACKEND", "tiny-skia"));
    let dir = tempfile::tempdir().unwrap();
    let state = dir.path().join(WINDOW_STATE);
    let read = || std::fs::read_to_string(&state).unwrap();
    // Each start here comes long after the last one, as a player opens it again after a crash.
    let prepare = |dx12| {
        if state.exists() {
            let file = std::fs::File::options().write(true).open(&state).unwrap();
            let past = std::time::SystemTime::now() - std::time::Duration::from_secs(60);
            file.set_modified(past).unwrap();
        }
        prepare_window(dir.path(), false, dx12)
    };

    // First start: the default, and a mark for the next one to find.
    assert_eq!(prepare(true), None);
    assert_eq!(read(), format!("starting {VERSION}"));

    // The window came up: the mark goes and the default stays.
    confirm_window(dir.path());
    assert!(!state.exists());
    assert_eq!(prepare(true), None);

    // It died before that: Direct3D 12, which stays once it has worked.
    assert_eq!(prepare(true), DX12);
    assert_eq!(read(), format!("trying-dx12 {VERSION}"));
    confirm_window(dir.path());
    assert_eq!(read(), format!("dx12 {VERSION}"));
    assert_eq!(prepare(true), DX12);
    confirm_window(dir.path());

    // Direct3D 12 died too: software, which stays with no crash in between.
    assert_eq!(prepare(true), DX12);
    assert_eq!(prepare(true), SOFTWARE);
    assert_eq!(read(), format!("software {VERSION}"));
    confirm_window(dir.path());
    assert_eq!(read(), format!("software {VERSION}"));
    assert_eq!(prepare(true), SOFTWARE);

    // A system with no Direct3D 12 goes straight to software.
    std::fs::remove_file(&state).unwrap();
    assert_eq!(prepare(false), None);
    assert_eq!(prepare(false), SOFTWARE);

    // A new version tries the default again.
    for old in [
        "starting 0.0.1",
        "trying-dx12 0.0.1",
        "dx12 0.0.1",
        "software 0.0.1",
    ] {
        std::fs::write(&state, old).unwrap();
        assert_eq!(prepare(true), None);
        assert_eq!(read(), format!("starting {VERSION}"));
    }
}

#[test]
fn a_second_click_does_not_count_as_a_dead_start() {
    let dir = tempfile::tempdir().unwrap();
    let state = dir.path().join(WINDOW_STATE);
    let read = || std::fs::read_to_string(&state).unwrap();
    for _ in 0..3 {
        assert_eq!(prepare_window(dir.path(), false, true), None);
        assert_eq!(read(), format!("starting {VERSION}"));
    }
    std::fs::write(&state, format!("trying-dx12 {VERSION}")).unwrap();
    for _ in 0..3 {
        assert_eq!(
            prepare_window(dir.path(), false, true),
            Some(("WGPU_BACKEND", "dx12"))
        );
        assert_eq!(read(), format!("trying-dx12 {VERSION}"));
    }
}

#[test]
fn a_chosen_backend_leaves_the_window_state_alone() {
    let dir = tempfile::tempdir().unwrap();
    let state = dir.path().join(WINDOW_STATE);
    assert_eq!(prepare_window(dir.path(), true, true), None);
    assert!(!state.exists());
    std::fs::write(&state, format!("software {VERSION}")).unwrap();
    assert_eq!(prepare_window(dir.path(), true, true), None);
    assert_eq!(
        std::fs::read_to_string(&state).unwrap(),
        format!("software {VERSION}")
    );
}

#[test]
fn an_unwritable_folder_never_stops_the_window() {
    let dir = tempfile::tempdir().unwrap();
    let missing = dir.path().join("missing");
    assert_eq!(prepare_window(&missing, false, true), None);
    confirm_window(&missing);
    log_failure(&missing, "boom");
}

#[test]
fn failures_add_up_in_the_error_log() {
    let dir = tempfile::tempdir().unwrap();
    log_failure(dir.path(), "first");
    log_failure(dir.path(), "second");
    let log = std::fs::read_to_string(dir.path().join("launcher_error.log")).unwrap();
    assert_eq!(log.lines().count(), 2);
    assert!(log.contains(VERSION) && log.contains("first") && log.contains("second"));
}

#[test]
fn the_window_start_is_confirmed_after_it_has_run_a_while() {
    let dir = tempfile::tempdir().unwrap();
    let mut state = state_with(dir.path(), "{}");
    let marker = dir.path().join(WINDOW_STATE);
    prepare_window(dir.path(), false, true);
    let opened = state.now;
    let _ = app::update(
        &mut state,
        Message::WindowOpened(window::Id::unique(), WINDOW_SIZE),
    );
    let _ = app::update(&mut state, Message::Tick(opened));
    assert!(marker.exists());
    let _ = app::update(&mut state, Message::Tick(opened + app::WINDOW_CONFIRM));
    assert!(!marker.exists());
}

/// A port folder from before RecompLauncher had its own data folder: saves, trophies, the
/// settings, a shader cache and a log.
fn old_port(dir: &Path) -> PathBuf {
    let port = dir.join("port");
    let user = port.join("user");
    for folder in ["launcher", "user/savedata/slot0", "user/cache"] {
        std::fs::create_dir_all(port.join(folder)).unwrap();
    }
    std::fs::write(port.join("launcher/spartanport.png"), b"png").unwrap();
    std::fs::write(
        user.join("savedata/slot0/SAVE.DAT"),
        [0u8, 1, 2, 255, 13, 10],
    )
    .unwrap();
    std::fs::write(user.join("savedata/param.sfo"), b"sfo").unwrap();
    std::fs::write(user.join("trophies.dat"), b"trophies").unwrap();
    std::fs::write(user.join("cache/shaders.bin"), b"cache").unwrap();
    std::fs::write(user.join("last_run.log"), b"log").unwrap();
    std::fs::write(port.join("settings.json"), br#"{"game_dir":"C:/old"}"#).unwrap();
    std::fs::write(port.join("spartanport.ini"), b"[main]\nold=1\n").unwrap();
    port
}

/// Every file under `dir` (relative path, contents); empty when `dir` is missing.
fn tree(dir: &Path) -> BTreeMap<String, Vec<u8>> {
    fn walk(root: &Path, dir: &Path, files: &mut BTreeMap<String, Vec<u8>>) {
        for entry in std::fs::read_dir(dir).into_iter().flatten().flatten() {
            let path = entry.path();
            if path.is_dir() {
                walk(root, &path, files);
            } else {
                let name = path.strip_prefix(root).unwrap().to_string_lossy();
                files.insert(name.replace('\\', "/"), std::fs::read(&path).unwrap());
            }
        }
    }
    let mut files = BTreeMap::new();
    walk(dir, dir, &mut files);
    files
}

fn started_from(port: &Path, pairs: &[(&str, &str)]) -> Context {
    start(&[], port, vars(pairs), true).1
}

#[test]
fn a_first_start_from_recomplauncher_copies_the_old_saves() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    let context = started_from(&port, &[("RECOMPLAUNCHER_DATA", data.to_str().unwrap())]);
    copy_old_data(&context);
    let (old, new) = (tree(&port), tree(&data));
    for file in [
        "user/savedata/slot0/SAVE.DAT",
        "user/savedata/param.sfo",
        "user/trophies.dat",
        "settings.json",
        "spartanport.ini",
    ] {
        assert!(new.contains_key(file), "{file}");
        assert_eq!(new.get(file), old.get(file), "{file}");
    }
    // The cache can be rebuilt and the log is the old run's.
    assert!(!data.join("user/cache").exists());
    assert!(!data.join("user/last_run.log").exists());
    assert!(!data.join("user/savedata.tmp").exists());
    // The next start finds the saves there and changes nothing.
    copy_old_data(&context);
    assert_eq!(tree(&data), new);
}

#[test]
fn the_old_folder_stays_byte_for_byte() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let before = tree(&port);
    assert!(copy_old_saves(&port, &dir.path().join("recompdata")).unwrap());
    assert_eq!(tree(&port), before);
}

#[test]
fn saves_already_in_the_new_folder_are_left_alone() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    std::fs::create_dir_all(data.join("user/savedata")).unwrap();
    std::fs::write(data.join("user/savedata/SAVE.DAT"), b"newer").unwrap();
    let before = tree(&data);
    assert!(!copy_old_saves(&port, &data).unwrap());
    assert_eq!(tree(&data), before);
}

#[test]
fn without_old_saves_nothing_is_copied() {
    let dir = tempfile::tempdir().unwrap();
    let port = dir.path().join("port");
    let data = dir.path().join("recompdata");
    std::fs::create_dir_all(port.join("user/savedata")).unwrap();
    std::fs::write(port.join("settings.json"), b"{}").unwrap();
    std::fs::create_dir(&data).unwrap();
    // An empty savedata folder holds no saves either.
    assert!(!copy_old_saves(&port, &data).unwrap());
    assert!(!copy_old_saves(&dir.path().join("missing"), &data).unwrap());
    assert!(tree(&data).is_empty());
    assert!(!data.join("user").exists());
}

#[test]
fn only_a_data_folder_from_recomplauncher_is_filled() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    let data = data.to_str().unwrap();
    for pairs in [
        vec![("SPARTAN_DATA_DIR", data)],
        vec![("SPARTAN_DATA_DIR", data), ("RECOMPLAUNCHER_DATA", data)],
        vec![("RECOMPLAUNCHER_DATA", "")],
        vec![],
    ] {
        copy_old_data(&started_from(&port, &pairs));
        assert!(tree(Path::new(data)).is_empty(), "{pairs:?}");
    }
}

#[test]
fn settings_ini_and_trophies_already_there_are_kept() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    std::fs::create_dir_all(data.join("user")).unwrap();
    std::fs::write(data.join("settings.json"), br#"{"game_dir":"D:/recomp"}"#).unwrap();
    std::fs::write(data.join("spartanport.ini"), b"[main]\nnew=1\n").unwrap();
    std::fs::write(data.join("user/trophies.dat"), b"mine").unwrap();
    let mine = tree(&data);
    assert!(copy_old_saves(&port, &data).unwrap());
    let new = tree(&data);
    for (file, contents) in &mine {
        assert_eq!(&new[file], contents, "{file}");
    }
    assert_eq!(
        new["user/savedata/param.sfo"],
        tree(&port)["user/savedata/param.sfo"]
    );
}

#[test]
fn a_copy_that_fails_midway_leaves_nothing_half_done() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    let before = tree(&port);
    let save = port.join("user/savedata/slot0/SAVE.DAT");
    // A save another program holds without sharing it cannot be read.
    #[cfg(windows)]
    let lock = {
        use std::os::windows::fs::OpenOptionsExt;
        std::fs::OpenOptions::new()
            .read(true)
            .share_mode(0)
            .open(&save)
            .unwrap()
    };
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&save, std::fs::Permissions::from_mode(0o000)).unwrap();
    }
    assert!(copy_old_saves(&port, &data).is_err());
    #[cfg(windows)]
    drop(lock);
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&save, std::fs::Permissions::from_mode(0o644)).unwrap();
    }
    assert!(tree(&data).is_empty(), "{:?}", tree(&data).keys());
    assert_eq!(tree(&port), before);
}

#[test]
fn a_last_step_that_fails_is_undone_and_tried_again() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    let before = tree(&port);
    // Something in the way of the finished copy, as a file an antivirus holds.
    std::fs::create_dir_all(data.join("user")).unwrap();
    std::fs::write(data.join("user/savedata"), b"").unwrap();
    assert!(copy_old_saves(&port, &data).is_err());
    assert!(!data.join("user/savedata.tmp").exists());
    assert!(data.join("user/savedata").is_file());
    assert_eq!(tree(&port), before);
    // The next start tries again.
    std::fs::remove_file(data.join("user/savedata")).unwrap();
    assert!(copy_old_saves(&port, &data).unwrap());
    assert_eq!(
        tree(&data.join("user/savedata")),
        tree(&port.join("user/savedata"))
    );
}

#[test]
fn saves_deleted_after_the_copy_are_not_brought_back() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    assert!(copy_old_saves(&port, &data).unwrap());
    std::fs::remove_dir_all(data.join("user/savedata")).unwrap();
    assert!(!copy_old_saves(&port, &data).unwrap());
    assert!(!data.join("user/savedata").exists());
}

/// Takes the right to list `dir` away (and gives it back on drop), so reading it fails.
struct Unlistable(PathBuf);

impl Unlistable {
    fn new(dir: &Path) -> Self {
        #[cfg(windows)]
        assert!(std::process::Command::new("icacls")
            .arg(dir)
            .args(["/deny", "*S-1-1-0:(RD)"])
            .output()
            .unwrap()
            .status
            .success());
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(dir, std::fs::Permissions::from_mode(0o000)).unwrap();
        }
        Unlistable(dir.to_path_buf())
    }
}

impl Drop for Unlistable {
    fn drop(&mut self) {
        #[cfg(windows)]
        let _ = std::process::Command::new("icacls")
            .arg(&self.0)
            .args(["/remove:d", "*S-1-1-0"])
            .output();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let _ = std::fs::set_permissions(&self.0, std::fs::Permissions::from_mode(0o755));
        }
    }
}

#[test]
fn new_saves_that_cannot_be_read_stop_the_copy() {
    let dir = tempfile::tempdir().unwrap();
    let port = old_port(dir.path());
    let data = dir.path().join("recompdata");
    let slot = data.join("user/savedata/slot0");
    std::fs::create_dir_all(&slot).unwrap();
    std::fs::write(slot.join("SAVE.DAT"), b"newer").unwrap();
    let unlistable = Unlistable::new(&slot);
    assert!(
        std::fs::read_dir(&slot).is_err(),
        "the test needs an unreadable folder"
    );
    assert!(copy_old_saves(&port, &data).is_err());
    drop(unlistable);
    assert_eq!(std::fs::read(slot.join("SAVE.DAT")).unwrap(), b"newer");
    // Nothing else was copied either.
    assert!(!data.join("settings.json").exists());
    assert!(!data.join("user/trophies.dat").exists());
    assert!(!data.join("user/savedata.tmp").exists());
}
