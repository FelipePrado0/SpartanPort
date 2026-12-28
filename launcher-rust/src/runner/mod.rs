//! The runner (Python `run.py`): starts the game under the probe and reports what it saw.

pub mod content_profile;
pub mod discord;
pub mod dxt;
pub mod game_update;
pub mod glyphs;
pub mod guest_memory;
pub mod host;
pub mod hud_layout;
pub mod isa_rewrite;
pub mod link_libc;
pub mod link_modules;
pub mod new_game_menu;
pub mod pause_menu;
pub mod plan;
pub mod prepare;
pub mod probe_image;
pub mod sce;
pub mod switch_text;
pub mod window_icon;

/// The synthetic probe inputs the runner's tests build (`tests/test_probe.py::package` and more).
#[cfg(test)]
#[path = "../../tests/common/packages.rs"]
mod packages;

use std::ffi::{OsStr, OsString};
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::time::Duration;

use crate::core::controller_mappings;
use crate::core::env::{game_environment, Lookup};
use crate::core::graphics_options::{self, DEFAULT_VBLANK_HZ};
use crate::core::i18n::{launcher_language, system_language, tr};
use crate::core::launch::{run_command, spawn_game, GameEvent, Group, Launch, LaunchError};
use crate::core::log::RunLog;
use crate::core::mods::{self, Overlay};
use crate::core::options::RESOLUTIONS;
use crate::core::patches::{self, Applied, External, PlanInput, Selection};
use crate::core::paths::Paths;
use crate::core::platform;
use crate::core::platform::tool::{Stderr, ToolCall, Window};
use crate::core::python::py_int;
use crate::core::save_backup;
use crate::core::settings::Settings;
use crate::core::sfo::SfoValue;
use crate::startup::Context;
use content_profile::Sku;
pub use host::{run_with, Host, SystemHost};
use pause_menu::python_path;
use plan::RunPlan;

use indexmap::IndexMap;

/// What one run needs from the program around it.
pub struct RunContext<'a> {
    pub context: &'a Context,
    pub args: Vec<OsString>,
    pub out: &'a mut dyn Write,
}

/// How long `--after` waits for the previous game process (`run.py` `wait_for`).
pub const AFTER_LIMIT: Duration = Duration::from_secs(30);
/// The exit code after Ctrl+C (`run.py` on `KeyboardInterrupt`).
pub const INTERRUPTED: i32 = 130;
/// The probe's exit code for a CPU without an instruction set the ISA rewrite covers.
pub const UNSUPPORTED_CPU: i32 = 20;
const EXE_SUFFIX: &str = if cfg!(windows) { ".exe" } else { "" };

/// Prepares the game image and starts the probe on it (`run.py` `main`, spec §5): `--after <pid>`
/// first waits for that process; the other arguments go to the probe. Returns the probe's exit
/// code; 1 when the run stops on an error (its message printed, as `run.py`'s `fail`), 20 for an
/// unsupported CPU, 130 after Ctrl+C. Everything it prints goes to `context.out`, in English and
/// as `run.py` prints it (the launcher reads its Log and `exit_hint` from these lines); the probe
/// and the game print to this process's own output. Relative paths in the environment are taken
/// from the port folder, as `run.sh` does, by joining them to it; the current folder is left as
/// it is, and every tool and the probe start in the port folder.
pub fn run(context: RunContext<'_>) -> i32 {
    platform::catch_interrupt();
    run_with(context, &SystemHost)
}

/// `--prepare --game <folder>` (RecompLauncher's setup step): the image preparation and the content
/// profile of that folder into the data folder's `out/`, as a start does them, then stop: no probe,
/// no window and no game. Prints `progress <0 to 1> <text>` lines, and returns 0 when it worked, 1
/// with the reason printed when it did not.
pub fn prepare(context: RunContext<'_>) -> i32 {
    let RunContext {
        context: program,
        args,
        out,
    } = context;
    Runner::new(out, program.env.clone(), &SystemHost).prepare_only(&program.paths, &args)
}

/// `SPARTAN_RESTART_COMMAND`, what the in-game "Apply and restart" starts (`run.py`, from
/// `sys.executable`): on Windows `<exe> --run --after <pid> <args>` quoted as
/// `subprocess.list2cmdline` does (the probe starts it and ends, so the new launch waits for this
/// process); elsewhere `<exe> --run <args>` quoted as `shlex.join` does (the probe replaces itself
/// with it through `sh -c` while this process waits).
pub fn restart_command(exe: &Path, pid: u32, args: &[OsString]) -> String {
    let mut words = vec![exe.to_string_lossy().into_owned(), "--run".to_string()];
    if cfg!(windows) {
        words.extend(["--after".to_string(), pid.to_string()]);
    }
    words.extend(args.iter().map(|arg| arg.to_string_lossy().into_owned()));
    if cfg!(windows) {
        list2cmdline(&words)
    } else {
        shlex_join(&words)
    }
}

/// Python's `subprocess.list2cmdline`: the words as `CommandLineToArgvW` reads them back.
fn list2cmdline(words: &[String]) -> String {
    let mut line = String::new();
    for word in words {
        if !line.is_empty() {
            line.push(' ');
        }
        let quoted = word.is_empty() || word.contains([' ', '\t']);
        if quoted {
            line.push('"');
        }
        let mut backslashes = 0;
        for c in word.chars() {
            match c {
                '\\' => backslashes += 1,
                '"' => {
                    line.push_str(&"\\".repeat(backslashes * 2));
                    backslashes = 0;
                    line.push_str("\\\"");
                }
                c => {
                    line.push_str(&"\\".repeat(backslashes));
                    backslashes = 0;
                    line.push(c);
                }
            }
        }
        line.push_str(&"\\".repeat(backslashes));
        if quoted {
            line.push_str(&"\\".repeat(backslashes));
            line.push('"');
        }
    }
    line
}

/// Python's `shlex.join`: each word as `sh` reads it back.
fn shlex_join(words: &[String]) -> String {
    let safe = |c: char| c.is_ascii_alphanumeric() || "_@%+=:,./-".contains(c);
    words
        .iter()
        .map(|word| {
            if word.is_empty() {
                "''".to_string()
            } else if word.chars().all(safe) {
                word.clone()
            } else {
                format!("'{}'", word.replace('\'', "'\"'\"'"))
            }
        })
        .collect::<Vec<_>>()
        .join(" ")
}

/// `--play` (Python `play_without_window`): the game with the saved settings, for a shortcut or
/// Steam. `<this exe> --run` runs in the port folder with the game's environment
/// (`core::env::game_environment`); its output goes to `context.out` and to the saves folder's
/// `last_run.log`. When the game closed on an error an output line explains, the advice is added to
/// the log and, on Windows without a console, shown in a dialog. Returns the game's exit code.
/// (`main` attached the output to a parent console first: Python's `attach_stdio`.)
pub fn play(context: RunContext<'_>, settings: &Settings, paths: &Paths) -> i32 {
    let command = run_command(&this_exe(), &[]);
    play_with(context, settings, paths, &command, &mut |advice| {
        if !platform::has_console() {
            platform::show_error(crate::APP_NAME, advice);
        }
    })
}

/// [`play`] starting `command` and handing the advice to `notify` instead of showing it.
pub fn play_with(
    context: RunContext<'_>,
    settings: &Settings,
    paths: &Paths,
    command: &[String],
    notify: &mut dyn FnMut(&str),
) -> i32 {
    let RunContext {
        context: program,
        out,
        ..
    } = context;
    let (port_dir, env) = (program.paths.port_dir.as_path(), &program.env);
    let lang = launcher_language(&settings.get_str("ui_language"), system_language);
    let env = game_environment(settings, paths, &lang, env, cfg!(windows));
    let run_log = RunLog::open(&paths.run_log_path(&settings.get_str("user_dir")));
    let started = spawn_game(Launch {
        command,
        cwd: port_dir,
        env: &env,
        run_log,
        lang: &lang,
        group: Group::Caller,
    });
    let game = match started {
        Ok(game) => game,
        Err(error) => {
            let program = command.first().map_or("", String::as_str);
            // The OS's own message, as before, without the session's prefix.
            let error = match error {
                LaunchError::Spawn(error) => error.to_string(),
                error => error.to_string(),
            };
            say(out, &format!("{program}: {error}"));
            return 1;
        }
    };
    // The run log is written by the session; the console gets the same lines.
    while let Ok(event) = game.events.recv() {
        match event {
            GameEvent::Output(text) => {
                // A console that went away is no reason to stop reading the game.
                let _ = out.write_all(text.as_bytes());
                let _ = out.flush();
            }
            GameEvent::Exited(exit) => {
                if let Some(hint) = exit.hint.filter(|_| exit.code != 0) {
                    notify(&tr(&lang, hint.text_en()));
                }
                return exit.code;
            }
        }
    }
    1
}

/// This program (Python's `sys.executable`), by its name when the system cannot say where it is.
fn this_exe() -> PathBuf {
    std::env::current_exe()
        .unwrap_or_else(|_| PathBuf::from(format!("spartanport-launcher{EXE_SUFFIX}")))
}

/// Writes `line` and flushes it, so it keeps its place among the probe's lines. A closed output is
/// nothing to stop for: the game still runs.
fn say(out: &mut dyn Write, line: &str) {
    let _ = writeln!(out, "{line}");
    let _ = out.flush();
}

/// The temporary game folders of a run, removed on every way out (`run.py`'s `finally`): the mods
/// overlay, then the update view. What cannot go is left, as `rmtree(..., ignore_errors=True)`.
#[derive(Default)]
struct Views {
    overlay: Option<Overlay>,
    update: Option<PathBuf>,
}

impl Drop for Views {
    fn drop(&mut self) {
        if let Some(overlay) = self.overlay.take() {
            let _ = overlay.remove();
        }
        if let Some(view) = self.update.take() {
            let _ = game_update::remove_view(&view);
        }
    }
}

/// One run: its output and its environment (the Python's `os.environ`), with the keys it derived.
struct Runner<'a> {
    out: &'a mut dyn Write,
    env: IndexMap<String, String>,
    derived: Vec<String>,
    host: &'a dyn Host,
    /// The port folder: relative `SPARTAN_*` paths are from it, and every tool starts in it.
    port: PathBuf,
}

impl<'a> Runner<'a> {
    /// `env` is the program's: its names are already upper case on Windows (`startup::start`).
    fn new(
        out: &'a mut dyn Write,
        env: IndexMap<String, String>,
        host: &'a dyn Host,
    ) -> Runner<'a> {
        Runner {
            out,
            env,
            derived: Vec::new(),
            host,
            port: PathBuf::new(),
        }
    }

    fn say(&mut self, line: &str) {
        say(self.out, line);
    }

    /// `run.py`'s `fail`: the message, then exit code 1.
    fn fail(&mut self, message: &str) -> i32 {
        self.say(message);
        1
    }

    fn get(&self, key: &str) -> Option<&str> {
        self.env.get(key).map(String::as_str)
    }

    /// `env.get(key, default)`: an empty value counts.
    fn get_or(&self, key: &str, default: &str) -> String {
        self.get(key).unwrap_or(default).to_string()
    }

    fn set(&mut self, key: &str, value: impl Into<String>) {
        self.env.insert(key.to_string(), value.into());
    }

    /// `env.setdefault(key, value)`.
    fn set_default(&mut self, key: &str, value: impl Into<String>) {
        self.env
            .entry(key.to_string())
            .or_insert_with(|| value.into());
    }

    /// Sets a value this run derived: the next start ("Apply and restart") derives it again.
    fn derive(&mut self, key: &str, value: impl Into<String>) {
        self.set(key, value);
        self.derived.push(key.to_string());
    }

    fn lookup(&self) -> impl Fn(&str) -> Option<String> + '_ {
        let env = &self.env;
        move |key| env.get(key).cloned()
    }

    /// Spec §5, steps 1 to 16, in `run.py`'s order.
    fn start(&mut self, paths: &Paths, args: Vec<OsString>) -> i32 {
        // 1. `--after <pid>`: the previous game process has gone (its GPU device and memory).
        let args = match self.after(args) {
            Ok(args) => args,
            Err(code) => return code,
        };
        // 2. As run.sh: relative paths (SPARTAN_GAME_DIR, SPARTAN_DATA_DIR, fsr4_shaders/) are
        // from the port. The working folder is not changed: they are joined to it, and every tool
        // starts in it.
        let plan = RunPlan::read(paths, &self.env);
        let port = plan.port.clone();
        self.port.clone_from(&port);
        // 3. The data folder, its out/ and the ini.
        let (data, out) = (&plan.data, &plan.out);
        if let Err(error) = fs::create_dir_all(out) {
            return self.fail(&format!("{}: {error}", python_path(out)));
        }
        if self.get("SPARTAN_CONFIG").is_none_or(str::is_empty) {
            self.set("SPARTAN_CONFIG", python_path(&plan.config));
        }
        // Values the previous start derived ("Apply and restart" inherits them) are derived again
        // from the new options.
        if let Some(keys) = self.env.shift_remove("SPARTAN_DERIVED") {
            for key in keys.split(',') {
                self.env.shift_remove(key);
            }
        }
        // The controller profiles of the data folder: the CPU check, `--gamepad` and the game see
        // the same mappings.
        for line in controller_mappings::configure_environment(&mut self.env, &port, data) {
            self.say(&line);
        }
        // 4. The enabled mods' patch files: their "Resolution Patch - <size>" entries are render
        // resolutions too (SPARTAN_EXTRA_RESOLUTIONS tells the game). A selection that cannot be
        // read stops the start, as run.py's.
        let mut game = plan.game.clone();
        let mut mod_patch_files: Vec<PathBuf> = match mods::enabled_patch_files(
            &plan.mods_dir,
            &plan.mods_config,
            plan.mods_switch != "0",
            Some(&game),
        ) {
            Ok(files) => files,
            Err(error) => return self.fail(&format!("Mods: {error}")),
        };
        let extra: Vec<String> = patches::resolution_names(&mod_patch_files)
            .into_iter()
            .filter(|size| !RESOLUTIONS.contains(&size.as_str()))
            .collect();
        self.derive("SPARTAN_EXTRA_RESOLUTIONS", extra.join(";"));
        // 5. The start-up graphics options of spartanport.ini.
        let mut graphics = graphics_options::prepare(
            &plan.config,
            &out.join("graphics_state.json"),
            &extra,
            &self.env,
        );
        if let Some(message) = &graphics.message {
            self.say(message);
        }
        for (key, value) in graphics_options::environment(&graphics.options) {
            self.set(&key, value);
        }
        if let Some(upscaler) = graphics_options::live_path_fallback(&plan.config, &self.env) {
            self.say("Upscaler: FSR 3.1 (native HUD and text) needs 1920x1080, using FSR 3.1");
            self.derive("SPARTAN_UPSCALER", upscaler);
        }
        // A temporal upscaler preset: the game renders at the preset's size (a resolution patch of
        // that size, never the display's) and the upscaler outputs the chosen resolution. Its
        // full-size passes are the HUD's.
        if let Some((width, height, output)) =
            graphics_options::upscaler_render_size(&plan.config, &self.env)
        {
            let base = port.join("patches").join("CUSA01623.xml");
            let patch = fs::read_to_string(&base).ok().and_then(|xml| {
                graphics_options::resolution_patch_xml(&xml, width, height, output)
            });
            match patch {
                Some(text) => {
                    let file = out.join("upscale-resolution.xml");
                    if let Err(error) = fs::write(&file, text) {
                        return self.fail(&format!("Upscaler: {error}"));
                    }
                    mod_patch_files.push(file);
                    graphics.options.render_resolution = format!("{width}x{height}");
                    self.derive("SPARTAN_RENDER_RES", format!("{width}x{height}"));
                }
                None => self.say("Upscaler: no resolution patch to scale from"),
            }
            self.derive("SPARTAN_OUTPUT_RES", format!("{}x{}", output.0, output.1));
            self.say(&format!(
                "Upscaler: render {width}x{height}, output {}x{}",
                output.0, output.1
            ));
        }
        if plan.fsr411_dir.is_none()
            && !port.join("fsr4_411").is_dir()
            && data.join("fsr4_411").is_dir()
        {
            self.set("SPARTAN_FSR411_DIR", python_path(&data.join("fsr4_411")));
        }
        // 6. The probe.
        let probe = plan
            .probe
            .as_ref()
            .map(|probe| port.join(probe))
            .filter(|probe| probe.is_file());
        let Some(probe) = probe else {
            return self.fail(&format!(
                "spartanport-probe{EXE_SUFFIX} not found: build it with build.sh or use a packaged \
                 build."
            ));
        };
        let probe_text = python_path(&probe);
        // Development builds run from the MSYS2 tree: its CLANG64 DLLs (SDL3, FFmpeg, ...).
        if cfg!(windows) && !probe.with_file_name("SDL3.dll").is_file() {
            let clang64 = plan.msys2_root.join("clang64").join("bin");
            if clang64.is_dir() {
                let path = format!("{};{}", python_path(&clang64), self.get_or("PATH", ""));
                self.set("PATH", path);
            }
        }
        // 7. Instruction sets this CPU lacks (MOVBE, BMI1, LZCNT): the ISA rewrite covers them;
        // exit 20 is a set nothing covers.
        let features = self.host.run(&ToolCall {
            program: probe_text.clone().into(),
            args: vec!["--cpu-features".into()],
            env: Some(&self.env),
            cwd: Some(&port),
            limit: None,
            stderr: Stderr::Inherit,
            window: Window::LikeConsole,
        });
        let features = match features {
            Ok(features) => features,
            Err(error) => return self.fail(&format!("{probe_text}: {error}")),
        };
        let stdout = features.stdout;
        if features.code == Some(UNSUPPORTED_CPU) {
            let _ = self.out.write_all(stdout.as_bytes());
            let _ = self.out.flush();
            return UNSUPPORTED_CPU;
        }
        let missing = parse_cpu_features(&stdout);
        if self.host.interrupted() {
            return INTERRUPTED;
        }
        // 8. The game, and the update over it.
        if !game.join("eboot.bin").is_file() {
            return self.fail(&format!(
                "No eboot.bin in {} (set SPARTAN_GAME_DIR).",
                python_path(&game)
            ));
        }
        let mut views = Views::default();
        if let Some(update) = &plan.update {
            match game_update::create_view(&game, update, out) {
                Ok(view) => {
                    game = view.clone();
                    views.update = Some(view);
                }
                Err(error) => return self.fail(&error.to_string()),
            }
            self.say(&format!(
                "Game and update combined from {}",
                python_path(update)
            ));
        }
        // 9. The mods overlay, then what were the preparation scripts.
        let enabled = match plan.mods_switch.as_str() {
            "0" => false,
            "1" => true,
            other => {
                // mods.py's --enabled takes 0 or 1; its argument error ends with code 2.
                self.say(&format!(
                    "Mods: SPARTAN_MODS_ENABLED must be 0 or 1, not {other}"
                ));
                return 2;
            }
        };
        let layers = mods::overlay_layers(&game, &plan.mods_dir, Some(&plan.mods_config), enabled)
            .and_then(|layers| mods::build_overlay(&game, out, &layers));
        match layers {
            Ok(overlay) => {
                game = overlay.root.clone();
                views.overlay = Some(overlay);
            }
            Err(error) => return self.fail(&format!("Mods: {error}")),
        }
        if let Err(code) = self.prepare_image(&game, out) {
            return code;
        }
        // A failed rewrite prints its reason and the game starts without the table.
        let mut isa_args: Vec<OsString> = Vec::new();
        if plan.isa_rewrite.unwrap_or(!missing.is_empty()) {
            match isa_rewrite::rewrite(&out.join("boot-linked.bin"), out) {
                Ok(sites) => {
                    self.say(&isa_rewrite::summary(&sites));
                    let table = python_path(&out.join("isa-rewrite.bin"));
                    isa_args = vec!["--isa-rewrite".into(), table.into()];
                }
                Err(error) => self.say(&format!("ISA: rewrite table unavailable ({error})")),
            }
        }
        if let Err(code) = self.content_profile(&plan, &game) {
            return code;
        }
        if self.host.interrupted() {
            return INTERRUPTED;
        }
        // 10. The window icon (BMP: the format SDL loads without extra libraries); on Linux also
        // the application id the desktop entry matches.
        if !cfg!(windows) {
            self.set_default("SDL_APP_ID", "spartanport");
        }
        let icon = port.join("launcher").join("spartanport.png");
        if let Some(icon) = window_icon::write(&icon, out) {
            self.set_default("SPARTAN_WINDOW_ICON", python_path(&icon));
        }
        // Linear image readbacks fix the game's corrupted textures.
        self.set_default("SPARTAN_READBACK_LINEAR", "1");
        // 11 and 12. The patches.
        let applied = match self.patches(&plan, &game, &mod_patch_files, &graphics) {
            Ok(applied) => applied,
            Err(code) => return code,
        };
        for (key, value) in applied.environment() {
            if key == "SPARTAN_ENGINE_FPS" || !self.env.contains_key(key) {
                self.derive(key, value);
            }
        }
        // The highest engine rate this launch allows (the menu picks a lower one live). Without
        // the frame rate patch the engine steps 1/60 s per frame: the present thread must not flip
        // faster, or the game speeds up.
        let engine_fps = applied.engine_fps;
        let chosen = graphics.options.engine_fps.parse().unwrap_or(engine_fps);
        let note = if engine_fps > DEFAULT_VBLANK_HZ || graphics.options.engine_fps == "60" {
            ""
        } else {
            " (the frame rate patch was not found in this eboot.bin)"
        };
        self.say(&format!(
            "Engine frame rate: {} FPS, live up to {engine_fps}{note}",
            chosen.min(engine_fps)
        ));
        // 13. The controller glyphs and the pause menu's Exit to Desktop row.
        // The combat HUD at the screen's edges past 16:9, for the size the game renders, at the
        // player's HUD scale.
        let (width, height) =
            crate::core::options::resolution_size(&graphics.options.render_resolution)
                .unwrap_or((1920, 1080));
        let hud = hud_layout::Layout::new(width, height, graphics_options::hud_scale(&plan.config))
            .centred(graphics_options::hud_centered(&plan.config));
        let mount_args = self.mounts(&plan, &probe_text, &game, &hud);
        if self.host.interrupted() {
            return INTERRUPTED;
        }
        // 14. What this run derived; the guest memory check; the saves.
        self.set("SPARTAN_DERIVED", self.derived.join(","));
        let dmem = self
            .get("SPARTAN_DMEM_MB")
            .filter(|text| !text.is_empty())
            .and_then(|text| py_int(text, 10))
            .and_then(|mb| u64::try_from(mb).ok())
            .unwrap_or(0);
        let physical = self.host.physical_memory_mb();
        if let Some(warning) = guest_memory::memory_warning(dmem, physical, &plan.stream_memory) {
            self.say(&warning);
        }
        let user = plan.user.clone();
        let user = mods::resolve_in(&user, &port).unwrap_or(user);
        if let Err(error) = fs::create_dir_all(&user) {
            return self.fail(&format!("{}: {error}", python_path(&user)));
        }
        // GPU caches (shaders, pipelines) beside the saves.
        self.set_default("SPARTAN_GPU_USER_DIR", python_path(&user));
        match save_backup::backup(&user, None) {
            Ok(Some(made)) => self.say(&format!("Saves backed up to {}", python_path(&made))),
            Ok(None) => {}
            Err(error) => self.say(&format!("Save backup failed, starting anyway: {error}")),
        }
        // 15. The in-game restart starts this program again once this process is gone.
        let (this_exe, this_pid) = self.host.this_process();
        let restart = restart_command(&this_exe, this_pid, &args);
        self.set("SPARTAN_RESTART_COMMAND", restart);
        // 16. The game. MangoHud is a Vulkan layer (a variable), GameMode a command that starts
        // the game.
        if !cfg!(windows) && self.get("SPARTAN_MANGOHUD") == Some("1") {
            self.set_default("MANGOHUD", "1");
        }
        let prefix = launch_prefix(&self.lookup());
        if !cfg!(windows) && self.get("SPARTAN_GAMEMODE") == Some("1") && prefix.is_empty() {
            self.say("GameMode: gamemoderun not found, starting without it");
        }
        let path = |name: &str| OsString::from(python_path(&out.join(name)));
        let mut command: Vec<OsString> = prefix.into_iter().map(OsString::from).collect();
        command.extend([
            probe_text.into(),
            path("boot-linked.bin"),
            "--content-profile".into(),
            path("content.bin"),
            "--patches".into(),
            path("patches.bin"),
            "--app0".into(),
            python_path(&game).into(),
            "--user".into(),
            python_path(&user).into(),
            "--timeout".into(),
            plan.timeout.clone().into(),
        ]);
        command.extend(isa_args);
        command.extend(mount_args.into_iter().map(OsString::from));
        command.extend(args);
        let code = self.play_game(&command);
        drop(views);
        code
    }

    /// [`prepare`]: steps 3, 8 and 9 of a start for `--game <folder>`, without the update and mods.
    fn prepare_only(&mut self, paths: &Paths, args: &[OsString]) -> i32 {
        let [flag, game] = args else {
            return self.fail("--prepare needs --game <folder>");
        };
        if flag != "--game" {
            return self.fail("--prepare needs --game <folder>");
        }
        let game = PathBuf::from(game);
        let plan = RunPlan::read(paths, &self.env);
        self.port.clone_from(&plan.port);
        if let Err(error) = fs::create_dir_all(&plan.out) {
            return self.fail(&format!("{}: {error}", python_path(&plan.out)));
        }
        if !game.join("eboot.bin").is_file() {
            return self.fail(&format!("No eboot.bin in {}.", python_path(&game)));
        }
        self.say("progress 0.1 Reading the game");
        if let Err(code) = self.prepare_image(&game, &plan.out) {
            return code;
        }
        self.say("progress 0.8 Reading the game's content");
        if let Err(code) = self.content_profile(&plan, &game) {
            return code;
        }
        self.say("progress 1 Ready");
        0
    }

    /// `--after <pid>` at the front of `args`: waits for that process (at most 30 s) and returns
    /// the other arguments.
    fn after(&mut self, mut args: Vec<OsString>) -> Result<Vec<OsString>, i32> {
        if args.len() < 2 || args[0] != "--after" {
            return Ok(args);
        }
        let text = args[1].to_string_lossy().into_owned();
        let Some(pid) = py_int(&text, 10).and_then(|pid| u32::try_from(pid).ok()) else {
            return Err(self.fail(&format!("--after needs a process id, not {text}")));
        };
        self.host.wait_for_pid(pid, AFTER_LIMIT);
        args.drain(..2);
        Ok(args)
    }

    /// `prepare`, `link_libc` and `link_modules`, with the lines their scripts printed.
    fn prepare_image(&mut self, game: &Path, out: &Path) -> Result<(), i32> {
        let report = prepare::prepare(game, out)
            .map_err(|error| self.fail(&format!("prepare failed: {error}")))?;
        let title = match report.sfo.get("TITLE") {
            Some(SfoValue::Text(text)) => text.clone(),
            Some(SfoValue::Int(number)) => number.to_string(),
            None => "None".to_string(),
        };
        let relocations: u64 = report.relocation_counts.values().sum();
        let missing: Vec<String> = report
            .unavailable_metadata_headers
            .iter()
            .map(usize::to_string)
            .collect();
        let resolved = mods::resolve_in(out, &self.port).unwrap_or_else(|_| out.to_path_buf());
        let ret = if report.libc_evidence.init_env_is_ret {
            "True"
        } else {
            "False"
        };
        for line in [
            format!(
                "{title} | entry={:#x} | image={} bytes",
                report.entry,
                thousands(report.image_bytes)
            ),
            format!(
                "{} imported symbols; {} relocations; {} required modules",
                report.import_count,
                thousands(relocations),
                report.needed.len()
            ),
            format!(
                "Unavailable non-loadable metadata headers: [{}]; not a byte-exact ELF \
                 reconstruction",
                missing.join(", ")
            ),
            format!("Output: {}", python_path(&resolved)),
            format!("libc _init_env verified RET: {ret}"),
        ] {
            self.say(&line);
        }
        let libc = link_libc::link(game, out)
            .map_err(|error| self.fail(&format!("link_libc failed: {error}")))?;
        self.say(&format!(
            "Linked native libc: base={:#x}, {} fallback exports, TLS={} bytes; eboot TLS={} \
             bytes, fs->gs patched={}",
            libc.base,
            libc.bindings,
            libc.tls_memory_bytes,
            libc.main_tls.memsz,
            libc.fs_loads_patched
        ));
        let linked = link_modules::link(game, out, &link_modules::DEFAULT_MODULES)
            .map_err(|error| self.fail(&format!("link_modules failed: {error}")))?;
        let summary: Vec<String> = linked
            .modules
            .iter()
            .map(|module| format!("{}@{:#x}", module.file, module.base))
            .collect();
        self.say(&format!(
            "Linked modules: {}; {} native bindings, {} imports left to the host runtime, \
             fs->gs patched={}",
            summary.join(", "),
            linked.bindings,
            linked.unresolved_imports.len(),
            linked.fs_loads_patched
        ));
        Ok(())
    }

    /// `content_profile` with `SPARTAN_CONTENT_SKU`, and its line.
    fn content_profile(&mut self, plan: &RunPlan, game: &Path) -> Result<(), i32> {
        let sku = &plan.content_sku;
        let choice: Sku = match sku.parse() {
            Ok(choice) => choice,
            Err(error) => {
                // The script's argument error ends with code 2.
                self.say(&format!(
                    "content_profile.py: error: argument --sku: {error}"
                ));
                return Err(2);
            }
        };
        let profile = content_profile::prepare(game, &plan.out, choice)
            .map_err(|error| self.fail(&format!("content_profile failed: {error}")))?;
        let params: Vec<String> = profile.user_params.iter().map(u32::to_string).collect();
        self.say(&format!(
            "AppContent profile: SKU={sku} (probe setting), user params=[{}], mounted add-ons=0",
            params.join(", ")
        ));
        Ok(())
    }

    /// Steps 11 and 12: the patch plan (the launcher's list goes to `SPARTAN_PATCHES` and
    /// `SPARTAN_PATCHES_ONLY`; a game without a patch profile keeps the inherited ones), then its
    /// compile into `patches.bin` and `patch_status.json`. Returns what the applied patches ask for.
    fn patches(
        &mut self,
        plan: &RunPlan,
        game: &Path,
        mod_patch_files: &[PathBuf],
        graphics: &graphics_options::Prepared,
    ) -> Result<Applied, i32> {
        let builtin = plan.port.join("patches");
        let input = PlanInput {
            game,
            builtin_dir: &builtin,
            out: &plan.out,
            mod_patches: mod_patch_files,
            selection: Selection::Launch {
                chosen: &plan.chosen_patches,
                only: plan.patches_only,
                graphics: &graphics.options,
            },
            external: Some(External {
                dir: &plan.patches_dir,
                config: &plan.patches_config,
            }),
        };
        let chosen = patches::plan(&input, &mut *self.out)
            .map_err(|error| self.fail(&format!("Patches: {error}")))?;
        if let Some(list) = chosen.launcher_list() {
            self.set("SPARTAN_PATCHES", list.join(";"));
            self.set("SPARTAN_PATCHES_ONLY", "1");
        }
        patches::apply(&chosen, &plan.out.join("eboot.elf"), &mut *self.out)
            .map_err(|error| self.fail(&format!("Patches: {error}")))
    }

    /// Step 13: the probe arguments of the glyph copies, of the pause menu's copy and of the
    /// switch attacks' tutorial texts; sets `SPARTAN_GLYPHS` (the in-game menu names the buttons the
    /// same way). Failures only reach the output: the game then keeps its own icons, starts without
    /// the row, or keeps its tutorial texts.
    fn mounts(
        &mut self,
        plan: &RunPlan,
        probe: &str,
        game: &Path,
        layout: &hud_layout::Layout,
    ) -> Vec<String> {
        let (port, out) = (&plan.port, &plan.out);
        let assets = glyphs::Assets::in_port(port);
        let (glyph_args, style) = {
            let (env, log) = (&self.env, &mut *self.out);
            let host = self.host;
            let cwd = &self.port;
            let gamepad =
                |command: &[&str], limit: Duration| run_within(host, command, limit, env, cwd);
            glyph_mounts(
                env,
                Path::new(probe),
                game,
                out,
                &assets,
                &gamepad,
                &mut |line| say(log, &line),
            )
        };
        if let Some(style) = style {
            self.derive("SPARTAN_GLYPHS", style);
        }
        let log = &mut *self.out;
        let env = &self.env;
        let lookup = |key: &str| env.get(key).cloned();
        let menu_args = pause_menu_args(
            game,
            out,
            &glyph_args,
            plan.language.as_deref(),
            &lookup,
            layout,
            &mut |line| say(log, &line),
        );
        let text_args = switch_text_mounts(env, game, out, &mut |line| say(log, &line));
        let title_args = title_mounts(game, out, layout, &mut |line| say(log, &line));
        [glyph_args, menu_args, text_args, title_args].concat()
    }

    /// Starts the probe with `command` and waits for it, with the Discord presence while it runs:
    /// its exit code; 130 when Ctrl+C came first. A Ctrl+C before the start starts nothing (the
    /// cleanup would remove the folders under a game that never got it); one while the game runs
    /// leaves the game to end on its own, as the console gave it the Ctrl+C too.
    fn play_game(&mut self, command: &[OsString]) -> i32 {
        let Some((program, rest)) = command.split_first() else {
            return 1;
        };
        if self.host.interrupted() {
            return INTERRUPTED;
        }
        let call = ToolCall {
            program: program.clone(),
            args: rest.to_vec(),
            env: Some(&self.env),
            cwd: Some(&self.port),
            limit: None,
            stderr: Stderr::Inherit,
            window: Window::LikeConsole,
        };
        let log = &mut *self.out;
        let ended = self.host.play(&call, &mut |line| say(log, &line));
        match ended {
            Ok(Some(code)) => code,
            Ok(None) => INTERRUPTED,
            Err(error) => self.fail(&error.to_string()),
        }
    }
}

/// `value` with Python's `{:,}` thousands separators.
fn thousands(value: u64) -> String {
    let digits = value.to_string();
    let mut text = String::with_capacity(digits.len() + digits.len() / 3);
    for (index, digit) in digits.chars().enumerate() {
        if index > 0 && (digits.len() - index).is_multiple_of(3) {
            text.push(',');
        }
        text.push(digit);
    }
    text
}

/// Runs `command` with `env`, no input and, without a console, no window of its own, and returns
/// what it printed; the error to print when it cannot start or has not ended within `limit` (it is
/// then stopped), with the text of Python's `subprocess.TimeoutExpired`.
fn run_within(
    host: &dyn Host,
    command: &[&str],
    limit: Duration,
    env: &IndexMap<String, String>,
    cwd: &Path,
) -> Result<String, String> {
    let Some((program, args)) = command.split_first() else {
        return Err("no command".to_string());
    };
    host.run(&ToolCall {
        program: program.into(),
        args: args.iter().map(OsString::from).collect(),
        env: Some(env),
        cwd: Some(cwd),
        limit: Some(limit),
        stderr: Stderr::Inherit,
        window: Window::LikeConsole,
    })
    .map(|output| output.stdout)
    .map_err(|error| error.to_string())
}

/// Instruction sets `spartanport-probe --cpu-features` reports missing (empty when complete).
fn parse_cpu_features(output: &str) -> Vec<String> {
    output
        .lines()
        .find_map(|line| line.strip_prefix("CPU: missing "))
        .map(|names| {
            names
                .split(',')
                .map(str::trim)
                .filter(|name| !name.is_empty())
                .map(str::to_string)
                .collect()
        })
        .unwrap_or_default()
}

/// The command that starts the game on Linux when GameMode is chosen in the launcher (empty on
/// Windows, without the choice, or when `gamemoderun` is not on `PATH`).
fn launch_prefix(env: &dyn Fn(&str) -> Option<String>) -> Vec<String> {
    if cfg!(windows) || env("SPARTAN_GAMEMODE").as_deref() != Some("1") {
        return Vec::new();
    }
    match env("PATH").and_then(|path| platform::which("gamemoderun", OsStr::new(&path))) {
        Some(found) => vec![found.to_string_lossy().into_owned()],
        None => Vec::new(),
    }
}

/// Runs a command within a time limit: its output, or the error to print.
pub type ProbeRunner<'a> = dyn Fn(&[&str], Duration) -> Result<String, String> + 'a;

/// How long `glyph_mounts` waits for `spartanport-probe --gamepad`.
pub const GAMEPAD_PROBE_LIMIT: Duration = Duration::from_secs(15);

/// The probe arguments and style of the controller glyphs (`run.py` `glyph_mounts`): patched copies
/// of the WADs that hold the game's button icons, mounted over them (`glyphs::build`). Opt-in:
/// unless `SPARTAN_GLYPH_STYLE` is auto, xbox, nintendo or keyboard nothing is asked, drawn or
/// mounted, and old copies are removed. The keyboard keys follow `SPARTAN_KEY_MAP` (the main key of a
/// button, or its alternative with `SPARTAN_GLYPH_KEYS=alternative`, or on the Muses' lyre alone with
/// `SPARTAN_GLYPH_KEYS=lyre`), coloured as `SPARTAN_GLYPH_KEY_COLORS` (and its `SPARTAN_GLYPH_KEY_COLOR_MAP`) says for the four face
/// buttons; auto shows them when no gamepad is connected. Whatever fails only reaches the Log: the game then keeps its own
/// icons. `run_probe` runs a command (`[probe, --gamepad]`) within a time limit and returns its
/// output or the error to print.
pub fn glyph_mounts(
    env: &IndexMap<String, String>,
    probe: &Path,
    game: &Path,
    out: &Path,
    assets: &glyphs::Assets,
    run_probe: &ProbeRunner<'_>,
    log: &mut dyn FnMut(String),
) -> (Vec<String>, Option<String>) {
    let get = |key: &str| env.get(key).map(String::as_str).unwrap_or("");
    let choice = env
        .get("SPARTAN_GLYPH_STYLE")
        .map(String::as_str)
        .unwrap_or("off");
    if !["auto", "xbox", "nintendo", "keyboard"].contains(&choice) {
        let _ = std::fs::remove_dir_all(out.join("glyphs"));
        return (Vec::new(), None);
    }
    let failed = |log: &mut dyn FnMut(String), error: &dyn std::fmt::Display| {
        log(format!(
            "Glyphs: {error}; the game keeps its own button icons"
        ));
        (Vec::new(), None)
    };
    let pad = if choice == "auto" {
        let program = probe.to_string_lossy();
        match run_probe(&[&program, "--gamepad"], GAMEPAD_PROBE_LIMIT) {
            Ok(output) => output,
            Err(error) => return failed(log, &error),
        }
    } else {
        String::new()
    };
    let resolved = glyphs::resolve(choice, &pad);
    // Only the keys the icons show go in, so a copy is redrawn when one of them changes.
    let icon_keys = get("SPARTAN_GLYPH_KEYS");
    let key_map = glyphs::shown_keys(get("SPARTAN_KEY_MAP"), icon_keys == "alternative");
    let lyre_key_map = if icon_keys == "lyre" {
        glyphs::lyre_keys(get("SPARTAN_KEY_MAP"))
    } else {
        String::new()
    };
    let face_colors = match get("SPARTAN_GLYPH_KEY_COLORS") {
        "playstation" => glyphs::face_colors("playstation"),
        "custom" => glyphs::face_colors(get("SPARTAN_GLYPH_KEY_COLOR_MAP")),
        _ => String::new(),
    };
    let mounts = match glyphs::build(
        game,
        out,
        &resolved.style,
        resolved.faces.as_ref(),
        get("SPARTAN_PAD_MAP"),
        &key_map,
        &lyre_key_map,
        &face_colors,
        assets,
        log,
    ) {
        Ok(mounts) => mounts,
        Err(error) => return failed(log, &error),
    };
    if mounts.is_empty() {
        log(if resolved.style == "playstation" {
            "Glyphs: a PlayStation controller, the game keeps its own button icons".to_string()
        } else {
            "Glyphs: no button icons found in this game folder".to_string()
        });
        return (Vec::new(), None);
    }
    let name = if resolved.name.is_empty() {
        String::new()
    } else {
        format!(" ({})", resolved.name)
    };
    log(format!(
        "Glyphs: {}{name}, on copies in {}; game files untouched",
        resolved.style,
        out.join("glyphs").display()
    ));
    let arguments = mounts
        .iter()
        .flat_map(|(guest, path)| ["--mount".to_string(), format!("{guest}={}", path.display())])
        .collect();
    (arguments, Some(resolved.style))
}

/// Probe arguments for the copy of `R_UI.WAD` with the pause menu's Exit to Desktop row
/// (`pause_menu::build`), made from the glyphs' copy when `mounts` (the probe arguments of
/// [`glyph_mounts`]) has one (`run.py` `pause_menu_args`). The probe mounts it over both once its
/// hook is in (`src/menu_hook.h`). The game folder is never written; what fails only reaches the
/// Log, and the game then starts without the row.
pub fn pause_menu_args(
    game: &Path,
    out: &Path,
    mounts: &[String],
    language: Option<&str>,
    env: Lookup,
    layout: &hud_layout::Layout,
    log: &mut dyn FnMut(String),
) -> Vec<String> {
    let guest = format!("/app0/{}=", pause_menu::WAD);
    let source = mounts
        .iter()
        .find_map(|part| part.strip_prefix(guest.as_str()))
        .map(Path::new);
    match pause_menu::build(game, out, source, language, env, layout, log) {
        Ok(made) => made
            .into_iter()
            .flat_map(|path| {
                // A HUD scale resized the combat HUD's camera: the F7 hook finds it by these bits.
                let mark = path
                    .parent()
                    .and_then(|dir| std::fs::read_to_string(dir.join("hud_mark.txt")).ok())
                    .map(|bits| vec!["--hud-mark".to_string(), bits.trim().to_string()]);
                [
                    vec!["--pause-menu".to_string(), pause_menu::python_path(&path)],
                    mark.unwrap_or_default(),
                ]
                .concat()
            })
            .collect(),
        Err(error) => {
            log(format!("Pause menu: {error}; no Exit to Desktop row"));
            Vec::new()
        }
    }
}

/// Probe arguments for the Weapon Switching tutorials that match the switch attacks (`run.py`
/// `switch_text_mounts`): patched copies of the language WADs (`switch_text::build`), only with
/// `SPARTAN_SWITCH_ATTACKS=1`; without it old copies are removed. The game folder is never written;
/// what fails only reaches the Log, and the tutorials then keep their own text.
pub fn switch_text_mounts(
    env: &IndexMap<String, String>,
    game: &Path,
    out: &Path,
    log: &mut dyn FnMut(String),
) -> Vec<String> {
    if env.get("SPARTAN_SWITCH_ATTACKS").map(String::as_str) != Some("1") {
        let _ = std::fs::remove_dir_all(out.join("switch_text"));
        return Vec::new();
    }
    let mounts = match switch_text::build(game, out, log) {
        Ok(mounts) => mounts,
        Err(error) => {
            log(format!(
                "Switch attacks: {error}; the tutorials keep their own text"
            ));
            return Vec::new();
        }
    };
    if !mounts.is_empty() {
        log(format!(
            "Switch attacks: tutorial text on copies in {}; game files untouched",
            out.join("switch_text").display()
        ));
    }
    mounts
        .iter()
        .flat_map(|(guest, path)| ["--mount".to_string(), format!("{guest}={}", path.display())])
        .collect()
}

/// Of the title screen's copy: a change rebuilds it.
const TITLE_VERSION: u32 = 4;

/// Step 13: the title screen's copy of `SHELL.WAD` in `out/title`, kept while the game's file and the
/// picture's shape stay the same: the question New Game+ asks
/// (`new_game_menu`) and, past 16:9, its darkening and fades across the whole picture. What fails
/// only reaches the Log, and the game keeps its own.
pub fn title_mounts(
    game: &Path,
    out: &Path,
    layout: &hud_layout::Layout,
    log: &mut dyn FnMut(String),
) -> Vec<String> {
    let target = out.join("title");
    let source = game.join(hud_layout::TITLE_WAD);
    if !source.is_file() {
        let _ = std::fs::remove_dir_all(&target);
        return Vec::new();
    }
    let copy = target.join("SHELL.WAD");
    let made = || -> std::io::Result<String> {
        let meta = std::fs::metadata(&source)?;
        let modified = meta
            .modified()?
            .duration_since(std::time::UNIX_EPOCH)
            .map_or(0, |d| d.as_nanos());
        let stamp = format!(
            "{TITLE_VERSION} {} {modified} {}",
            meta.len(),
            layout.title_key()
        );
        let stamp_file = target.join("stamp.txt");
        if let Ok(text) = std::fs::read_to_string(&stamp_file) {
            if let Some((kept, said)) = text.split_once('\n') {
                if kept == stamp {
                    return Ok(said.to_string());
                }
            }
        }
        let _ = std::fs::remove_dir_all(&target);
        std::fs::create_dir_all(&target)?;
        let mut data = std::fs::read(&source)?;
        let (found, _) = hud_layout::apply_title(&mut data, layout);
        let mut said = Vec::new();
        if layout.wide() {
            said.push(format!(
                "Title screen: {found}/3 screen quads widened ({})",
                layout.title_key()
            ));
        }
        let asks = match new_game_menu::patch(&data) {
            Ok(patched) => {
                data = patched;
                true
            }
            Err(error) => {
                said.push(format!("New Game+: {error}; not offered"));
                false
            }
        };
        if found > 0 || asks {
            crate::core::fs::atomic_write(&copy, &data)?;
        }
        let said = said.join("\n");
        crate::core::fs::atomic_write(&stamp_file, format!("{stamp}\n{said}").as_bytes())?;
        Ok(said)
    };
    match made() {
        Ok(said) => {
            said.lines().for_each(|line| log(line.to_string()));
            if !copy.is_file() {
                return Vec::new();
            }
            vec![
                "--mount".to_string(),
                format!("/app0/{}={}", hud_layout::TITLE_WAD, copy.display()),
            ]
        }
        Err(error) => {
            log(format!("Title screen: {error}; the game keeps its own"));
            Vec::new()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn words(items: &[&str]) -> Vec<String> {
        items.iter().map(|item| item.to_string()).collect()
    }

    /// Both quotings on every system (`restart_command` takes the one of the system it runs on);
    /// the texts are Python 3.14's `subprocess.list2cmdline` and `shlex.join` of the same words.
    #[test]
    fn list2cmdline_is_the_pythons() {
        let line = list2cmdline(&words(&[
            r"C:\Spartan Port\SpartanPort.exe",
            "--run",
            "--after",
            "42",
            "a\"b",
            "c\\",
            "d e\\",
            "",
            "tab\there",
            "back\\\\\"q",
            "x\\y",
        ]));
        assert_eq!(
            line,
            "\"C:\\Spartan Port\\SpartanPort.exe\" --run --after 42 a\\\"b c\\ \"d e\\\\\" \"\" \
             \"tab\there\" back\\\\\\\\\\\"q x\\y"
        );
    }

    #[test]
    fn shlex_join_is_the_pythons() {
        let line = shlex_join(&words(&[
            "/tmp/Spartan \"Port's\"/spartanport",
            "--run",
            "a\"b",
            "",
            "it's",
            "$HOME",
            "*",
            "x=y,z:a.b/c-d_e@f%g+h",
            "café",
        ]));
        assert_eq!(
            line,
            "'/tmp/Spartan \"Port'\"'\"'s\"/spartanport' --run 'a\"b' '' 'it'\"'\"'s' '$HOME' \
             '*' x=y,z:a.b/c-d_e@f%g+h 'café'"
        );
    }

    #[test]
    fn thousands_are_separated_as_python_does() {
        assert_eq!(thousands(0), "0");
        assert_eq!(thousands(999), "999");
        assert_eq!(thousands(1000), "1,000");
        assert_eq!(thousands(1_234_567), "1,234,567");
    }

    // -- RunGlyphs (tests/test_glyphs.py): the option is off unless SPARTAN_GLYPH_STYLE asks ----------

    struct GlyphRun {
        _dir: tempfile::TempDir,
        game: PathBuf,
        out: PathBuf,
    }

    /// `out/glyphs/R_UI.WAD` left from an earlier run, and a game folder holding the synthetic
    /// `R_UI.WAD` of the glyph tests when `with_wad`.
    fn glyph_run(with_wad: bool) -> GlyphRun {
        let dir = tempfile::tempdir().unwrap();
        let out = dir.path().join("out");
        std::fs::create_dir_all(out.join("glyphs")).unwrap();
        std::fs::write(out.join("glyphs/R_UI.WAD"), b"old").unwrap();
        let game = dir.path().join("game");
        std::fs::create_dir_all(game.join("EXEC/WAD/PS4_LE")).unwrap();
        if with_wad {
            std::fs::write(game.join("EXEC/WAD/PS4_LE/R_UI.WAD"), glyphs::tests::wad()).unwrap();
        }
        GlyphRun {
            _dir: dir,
            game,
            out,
        }
    }

    fn glyph_assets() -> glyphs::Assets {
        glyphs::Assets::in_port(Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/..")))
    }

    fn env_map(pairs: &[(&str, &str)]) -> IndexMap<String, String> {
        pairs
            .iter()
            .map(|(k, v)| (k.to_string(), v.to_string()))
            .collect()
    }

    /// What `glyph_mounts` returned, the probe calls and the Log lines.
    type GlyphOutcome = (
        (Vec<String>, Option<String>),
        Vec<(Vec<String>, Duration)>,
        Vec<String>,
    );

    /// Runs `glyph_mounts` with `probe` standing in for `spartanport-probe --gamepad`.
    fn mounts_with(
        run: &GlyphRun,
        env: &[(&str, &str)],
        probe: Result<&str, &str>,
    ) -> GlyphOutcome {
        let calls = std::cell::RefCell::new(Vec::new());
        let answer = |args: &[&str], limit: Duration| {
            calls
                .borrow_mut()
                .push((args.iter().map(|a| a.to_string()).collect(), limit));
            probe.map(str::to_string).map_err(str::to_string)
        };
        let mut log = Vec::new();
        let result = glyph_mounts(
            &env_map(env),
            Path::new("probe"),
            &run.game,
            &run.out,
            &glyph_assets(),
            &answer,
            &mut |line| log.push(line),
        );
        (result, calls.into_inner(), log)
    }

    fn stamp(run: &GlyphRun) -> String {
        std::fs::read_to_string(run.out.join("glyphs/stamp.json")).unwrap()
    }

    #[test]
    fn off_runs_nothing_and_removes_old_copies() {
        let run = glyph_run(true);
        for env in [
            vec![],
            vec![("SPARTAN_GLYPH_STYLE", "off")],
            vec![("SPARTAN_GLYPH_STYLE", "playstation")],
        ] {
            std::fs::create_dir_all(run.out.join("glyphs")).unwrap();
            let (result, calls, _) = mounts_with(&run, &env, Ok(""));
            assert_eq!(result, (vec![], None));
            assert!(calls.is_empty());
            assert!(!run.out.join("glyphs").exists());
        }
    }

    #[test]
    fn auto_asks_the_probe_and_mounts_the_copies() {
        let run = glyph_run(true);
        let pad = "Gamepad: type=xboxone south=a east=b west=x north=y name=Xbox Controller\n";
        let env = [
            ("SPARTAN_GLYPH_STYLE", "auto"),
            ("SPARTAN_PAD_MAP", "cross=b"),
        ];
        let ((arguments, style), calls, log) = mounts_with(&run, &env, Ok(pad));
        assert_eq!(
            calls,
            [(
                vec!["probe".to_string(), "--gamepad".to_string()],
                Duration::from_secs(15)
            )]
        );
        // glyphs::build got the controller's style and letters and the gamepad map, no key map.
        let faces = r#"{"south": "a", "east": "b", "west": "x", "north": "y"}"#;
        assert!(
            stamp(&run).starts_with(&format!("[13, \"xbox\", {faces}, \"cross=b\", 1")),
            "{}",
            stamp(&run)
        );
        let copy = run.out.join("glyphs").join("R_UI.WAD");
        assert_eq!(
            arguments,
            [
                "--mount".to_string(),
                format!("/app0/EXEC/WAD/PS4_LE/R_UI.WAD={}", copy.display())
            ]
        );
        assert_eq!(style.as_deref(), Some("xbox"));
        let folder = run.out.join("glyphs");
        assert_eq!(
            log,
            [format!(
                "Glyphs: xbox (Xbox Controller), on copies in {}; game files untouched",
                folder.display()
            )]
        );
    }

    #[test]
    fn a_chosen_style_does_not_ask_the_probe() {
        let run = glyph_run(false);
        let (result, calls, log) =
            mounts_with(&run, &[("SPARTAN_GLYPH_STYLE", "nintendo")], Ok(""));
        assert_eq!(result, (vec![], None));
        assert!(calls.is_empty());
        assert!(
            stamp(&run).starts_with("[13, \"nintendo\", null, \"\", 1"),
            "{}",
            stamp(&run)
        );
        assert_eq!(log, ["Glyphs: no button icons found in this game folder"]);
    }

    #[test]
    fn keyboard_passes_the_key_map() {
        let run = glyph_run(true);
        let env = [
            ("SPARTAN_GLYPH_STYLE", "keyboard"),
            ("SPARTAN_KEY_MAP", "cross=Q"),
        ];
        let ((_, style), calls, _) = mounts_with(&run, &env, Ok(""));
        assert_eq!(style.as_deref(), Some("keyboard"));
        assert!(calls.is_empty());
        assert!(
            stamp(&run).starts_with("[13, \"keyboard\", null, \"\", \"cross=Q\", null, "),
            "{}",
            stamp(&run)
        );
    }

    #[test]
    fn auto_without_a_gamepad_shows_the_keys() {
        let run = glyph_run(true);
        let env = [
            ("SPARTAN_GLYPH_STYLE", "auto"),
            ("SPARTAN_KEY_MAP", "square=G"),
        ];
        let ((_, style), _, _) = mounts_with(&run, &env, Ok("Gamepad: none\n"));
        assert_eq!(style.as_deref(), Some("keyboard"));
        assert!(
            stamp(&run).starts_with("[13, \"keyboard\", null, \"\", \"square=G\", null, "),
            "{}",
            stamp(&run)
        );
    }

    #[test]
    fn the_icons_show_the_main_key_unless_the_alternative_is_chosen() {
        let run = glyph_run(true);
        let map = "cross=Space|K,square=Mouse Left|J,triangle=Q";
        let main = [
            ("SPARTAN_GLYPH_STYLE", "keyboard"),
            ("SPARTAN_KEY_MAP", map),
        ];
        mounts_with(&run, &main, Ok(""));
        let drawn_main = stamp(&run);
        assert!(
            drawn_main.starts_with(
                "[13, \"keyboard\", null, \"\", \"cross=Space,square=Mouse Left,triangle=Q\", null, "
            ),
            "{drawn_main}"
        );
        // Choosing the alternative redraws the copy: only the keys a button shows are stamped.
        let alternative = [
            ("SPARTAN_GLYPH_STYLE", "keyboard"),
            ("SPARTAN_KEY_MAP", map),
            ("SPARTAN_GLYPH_KEYS", "alternative"),
        ];
        mounts_with(&run, &alternative, Ok(""));
        let drawn_alternative = stamp(&run);
        assert!(
            drawn_alternative.starts_with(
                "[13, \"keyboard\", null, \"\", \"cross=K,square=J,triangle=Q\", null, "
            ),
            "{drawn_alternative}"
        );
        // Back to the main keys: the stamp is the first one again, so a copy made before is reused.
        mounts_with(&run, &main, Ok(""));
        assert_eq!(stamp(&run), drawn_main);
    }

    #[test]
    fn the_lyre_alone_stamps_the_keys_it_shows_and_redraws_when_they_change() {
        let run = glyph_run(true);
        let lyre = |map: &'static str| {
            [
                ("SPARTAN_GLYPH_STYLE", "keyboard"),
                ("SPARTAN_KEY_MAP", map),
                ("SPARTAN_GLYPH_KEYS", "lyre"),
            ]
        };
        mounts_with(&run, &lyre("cross=Space|K,l1=Q|G"), Ok(""));
        let first = stamp(&run);
        assert!(
            first.starts_with(
                "[13, \"keyboard\", null, \"\", \"cross=Space,l1=Q\", [\"lyre\", \"cross=K\"], null, "
            ),
            "{first}"
        );
        // An alternative on a button the lyre shows redraws the copy.
        mounts_with(&run, &lyre("cross=Space|L,l1=Q|G"), Ok(""));
        let moved = stamp(&run);
        assert_ne!(moved, first);
        assert!(moved.contains("[\"lyre\", \"cross=L\"]"), "{moved}");
        // So does one on a button that had none.
        mounts_with(&run, &lyre("cross=Space|L,square=Mouse Left|J"), Ok(""));
        assert_ne!(stamp(&run), moved);
        // An alternative on a button it does not show does not.
        mounts_with(&run, &lyre("cross=Space|L,l1=Q|G,r1=E|T"), Ok(""));
        let other_button = stamp(&run);
        mounts_with(&run, &lyre("cross=Space|L,l1=Q|H,r1=E"), Ok(""));
        assert_eq!(stamp(&run), other_button);
        // Back to the main key: the stamp has no trace of the lyre, as before this choice existed.
        let main = [
            ("SPARTAN_GLYPH_STYLE", "keyboard"),
            ("SPARTAN_KEY_MAP", "cross=Space|L,l1=Q"),
        ];
        mounts_with(&run, &main, Ok(""));
        assert!(!stamp(&run).contains("lyre"), "{}", stamp(&run));
    }

    #[test]
    fn the_colors_are_stamped_with_the_keys_the_lyre_shows() {
        let run = glyph_run(true);
        // Square and Cross blue, Triangle and Circle orange; first alternatives 5, 6, 9, 0 and
        // second alternatives on the keypad; the lyre alone shows the first alternatives.
        let map = "cross=Space|6|Keypad 2,circle=Left Ctrl|0|Keypad 6,square=Mouse Left|5|Keypad 4,triangle=Mouse Right|9|Keypad 8";
        let env = |colors: &'static str| {
            let style = match colors {
                "playstation" | "gray" => colors,
                _ => "custom",
            };
            [
                ("SPARTAN_GLYPH_STYLE", "keyboard"),
                ("SPARTAN_KEY_MAP", map),
                ("SPARTAN_GLYPH_KEYS", "lyre"),
                ("SPARTAN_GLYPH_KEY_COLORS", style),
                ("SPARTAN_GLYPH_KEY_COLOR_MAP", colors),
            ]
        };
        mounts_with(
            &run,
            &env("square=blue,cross=blue,triangle=orange,circle=orange"),
            Ok(""),
        );
        let first = stamp(&run);
        assert!(
            first.starts_with(
                "[13, \"keyboard\", null, \"\", \"cross=Space,circle=Left Ctrl,square=Mouse Left,triangle=Mouse Right\", [\"lyre\", \"cross=6,circle=0,square=5,triangle=9\"], [\"colors\", \"cross=428ee8,circle=f28c28,square=428ee8,triangle=f28c28\"], null, "
            ),
            "{first}"
        );
        // A colour of another name or a hex that comes to the same colour is the same stamp.
        mounts_with(
            &run,
            &env("triangle=#f28c28,circle=orange,cross=428ee8,square=Blue"),
            Ok(""),
        );
        assert_eq!(stamp(&run), first);
        // Another colour redraws the copies; PlayStation colors are one more stamp.
        mounts_with(
            &run,
            &env("square=pink,cross=blue,triangle=orange,circle=orange"),
            Ok(""),
        );
        let pink = stamp(&run);
        assert_ne!(pink, first);
        assert!(pink.contains("square=d683d6"), "{pink}");
        mounts_with(&run, &env("playstation"), Ok(""));
        assert!(stamp(&run).contains("cross=6b9ae8"), "{}", stamp(&run));
        // Gray, or nothing, leaves no trace: the stamp is the one of before the colours.
        for colors in ["", "gray", "cross=gray"] {
            mounts_with(&run, &env(colors), Ok(""));
            assert!(!stamp(&run).contains("colors"), "{colors}: {}", stamp(&run));
        }
    }

    #[test]
    fn a_new_alternative_does_not_redraw_the_icons_of_the_main_keys() {
        let run = glyph_run(true);
        let before = [
            ("SPARTAN_GLYPH_STYLE", "keyboard"),
            ("SPARTAN_KEY_MAP", "cross=Space|K"),
        ];
        mounts_with(&run, &before, Ok(""));
        let first = stamp(&run);
        let after = [
            ("SPARTAN_GLYPH_STYLE", "keyboard"),
            ("SPARTAN_KEY_MAP", "cross=Space|L"),
        ];
        mounts_with(&run, &after, Ok(""));
        assert_eq!(stamp(&run), first);
    }

    #[test]
    fn a_failure_starts_the_game_with_its_own_glyphs() {
        let run = glyph_run(true);
        let (result, _, log) =
            mounts_with(&run, &[("SPARTAN_GLYPH_STYLE", "auto")], Err("no probe"));
        assert_eq!(result, (vec![], None));
        assert_eq!(
            log,
            ["Glyphs: no probe; the game keeps its own button icons"]
        );
        // glyphs.build failing (here: out/ is a file, so out/glyphs cannot be made).
        let blocked = GlyphRun {
            _dir: tempfile::tempdir().unwrap(),
            game: run.game.clone(),
            out: run.out.join("glyphs").join("R_UI.WAD"),
        };
        let (result, _, log) = mounts_with(&blocked, &[("SPARTAN_GLYPH_STYLE", "xbox")], Ok(""));
        assert_eq!(result, (vec![], None));
        assert!(
            log.len() == 1
                && log[0].starts_with("Glyphs: ")
                && log[0].ends_with("; the game keeps its own button icons"),
            "{log:?}"
        );
    }

    // -- pause_menu_args (run.py): the copy with the Exit to Desktop row ---------------------------

    /// What `pause_menu_args` returned and the Log lines.
    fn menu_args(game: &Path, out: &Path, mounts: &[String]) -> (Vec<String>, Vec<String>) {
        let mut log = Vec::new();
        let neutral = hud_layout::Layout::neutral();
        let args = pause_menu_args(
            game,
            out,
            mounts,
            Some("en"),
            &|_| None,
            &neutral,
            &mut |line| log.push(line),
        );
        (args, log)
    }

    #[test]
    fn pause_menu_args_patch_the_glyph_copy_when_it_is_mounted() {
        // The game folder has no R_UI.WAD: only the glyph copy can be the source.
        let run = glyph_run(false);
        let copy = run.out.join("glyphs").join("R_UI.WAD");
        std::fs::write(&copy, glyphs::tests::wad()).unwrap();
        let mounts = [
            "--mount".to_string(),
            "/app0/EXEC/WAD/PS4_LE/R_UI.WAD.bak=elsewhere".to_string(),
            "--mount".to_string(),
            format!("/app0/EXEC/WAD/PS4_LE/R_UI.WAD={}", copy.display()),
        ];
        let (args, log) = menu_args(&run.game, &run.out, &mounts);
        assert!(args.is_empty());
        assert_eq!(
            log,
            ["Pause menu: no SMI_R_UI in this WAD; no Exit to Desktop row"]
        );
        // Without the mount the game's own R_UI.WAD is the source; there is none here.
        let (args, log) = menu_args(&run.game, &run.out, &[]);
        assert!(args.is_empty());
        assert!(log.is_empty(), "{log:?}");
    }

    #[test]
    fn pause_menu_args_report_what_fails_and_start_without_the_row() {
        let run = glyph_run(true);
        // out/ is a file, so out/pause_menu cannot be made.
        let out = run.out.join("glyphs").join("R_UI.WAD");
        let (args, log) = menu_args(&run.game, &out, &[]);
        assert!(args.is_empty());
        assert!(
            log.len() == 1
                && log[0].starts_with("Pause menu: ")
                && log[0].ends_with("; no Exit to Desktop row"),
            "{log:?}"
        );
    }

    // -- switch_text_mounts (run.py): the tutorials' copies, only with SPARTAN_SWITCH_ATTACKS=1 ----

    /// A game folder with the synthetic English language WAD, and an `out` holding a copy left
    /// from an earlier run.
    fn text_run() -> (tempfile::TempDir, PathBuf, PathBuf) {
        let temp = tempfile::tempdir().unwrap();
        let (game, out) = (temp.path().join("game"), temp.path().join("out"));
        let folder = game.join(switch_text::FOLDER);
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join("R_LANG_EN.WAD"), switch_text::tests::wad()).unwrap();
        std::fs::create_dir_all(out.join("switch_text")).unwrap();
        std::fs::write(out.join("switch_text/R_LANG_EN.WAD"), b"old").unwrap();
        (temp, game, out)
    }

    /// What `switch_text_mounts` returned and the Log lines.
    fn text_mounts(env: &[(&str, &str)], game: &Path, out: &Path) -> (Vec<String>, Vec<String>) {
        let mut log = Vec::new();
        let args = switch_text_mounts(&env_map(env), game, out, &mut |line| log.push(line));
        (args, log)
    }

    /// A game with a `SHELL.WAD` holding the title's darkening quad (`MG_3a17dc07_0`).
    fn title_run() -> (tempfile::TempDir, PathBuf, PathBuf) {
        let temp = tempfile::tempdir().unwrap();
        let (game, out) = (temp.path().join("game"), temp.path().join("out"));
        let mut wad = b"MG_3a17dc07_0\0\0\0".to_vec();
        let (hw, hh) = (f32::from_bits(0x4180_5530), f32::from_bits(0x4110_5fd6));
        for (x, y) in [
            (400.0 - hw, -hh),
            (400.0 + hw, hh),
            (400.0 + hw, -hh),
            (400.0 - hw, hh),
        ] {
            for value in [x, y, -89.5f32, 0.0, 0.0] {
                wad.extend_from_slice(&value.to_le_bytes());
            }
        }
        wad.extend_from_slice(b"MG_3a17dc07_0\0");
        let file = game.join(hud_layout::TITLE_WAD);
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        std::fs::write(&file, wad).unwrap();
        (temp, game, out)
    }

    #[test]
    fn title_darkening_widens_on_a_copy_past_16_9_only() {
        let (_temp, game, out) = title_run();
        let original = std::fs::read(game.join(hud_layout::TITLE_WAD)).unwrap();
        let mut log = Vec::new();
        let wide = hud_layout::Layout::new(3440, 1440, 100);
        let args = title_mounts(&game, &out, &wide, &mut |line| log.push(line));
        let copy = out.join("title").join("SHELL.WAD");
        assert_eq!(
            args,
            [
                "--mount".to_string(),
                format!("/app0/EXEC/WAD/PS4_LE/SHELL.WAD={}", copy.display())
            ]
        );
        assert_eq!(
            log,
            [
                "Title screen: 1/3 screen quads widened (title k 1.3438)",
                "New Game+: no SMI_Shell in this WAD; not offered"
            ]
        );
        let mut expected = original.clone();
        assert_eq!(hud_layout::apply_title(&mut expected, &wide).0, 1);
        assert_eq!(std::fs::read(&copy).unwrap(), expected);
        assert_eq!(
            std::fs::read(game.join(hud_layout::TITLE_WAD)).unwrap(),
            original
        );
        // The same size again reuses the copy; at 16:9 this WAD has nothing to change.
        let mut again = Vec::new();
        assert_eq!(
            title_mounts(&game, &out, &wide, &mut |line| again.push(line)),
            args
        );
        assert_eq!(again, log);
        let mut quiet = Vec::new();
        let narrow = hud_layout::Layout::new(1920, 1080, 100);
        assert!(title_mounts(&game, &out, &narrow, &mut |line| { quiet.push(line) }).is_empty());
        assert_eq!(quiet, log[1..]);
        assert!(!copy.exists());
    }

    #[test]
    fn switch_text_off_mounts_nothing_and_removes_old_copies() {
        for env in [vec![], vec![("SPARTAN_SWITCH_ATTACKS", "0")]] {
            let (_temp, game, out) = text_run();
            let (args, log) = text_mounts(&env, &game, &out);
            assert!(args.is_empty() && log.is_empty(), "{args:?} {log:?}");
            assert!(!out.join("switch_text").exists());
        }
    }

    #[test]
    fn switch_text_on_mounts_the_copies() {
        let (_temp, game, out) = text_run();
        let (args, log) = text_mounts(&[("SPARTAN_SWITCH_ATTACKS", "1")], &game, &out);
        let copy = out.join("switch_text").join("R_LANG_EN.WAD");
        assert_eq!(
            args,
            [
                "--mount".to_string(),
                format!("/app0/EXEC/WAD/PS4_LE/R_LANG_EN.WAD={}", copy.display()),
            ]
        );
        assert_eq!(
            log,
            [format!(
                "Switch attacks: tutorial text on copies in {}; game files untouched",
                out.join("switch_text").display()
            )]
        );
        let mut expected = switch_text::tests::wad();
        assert_eq!(switch_text::patch(&mut expected, &switch_text::ENGLISH), 2);
        assert_eq!(std::fs::read(&copy).unwrap(), expected);
        assert_eq!(
            std::fs::read(game.join(switch_text::FOLDER).join("R_LANG_EN.WAD")).unwrap(),
            switch_text::tests::wad()
        );
    }

    #[test]
    fn switch_text_failures_start_the_game_with_its_own_text() {
        let (_temp, game, out) = text_run();
        // out/ is a file, so out/switch_text cannot be made.
        let file = out.join("switch_text").join("R_LANG_EN.WAD");
        let (args, log) = text_mounts(&[("SPARTAN_SWITCH_ATTACKS", "1")], &game, &file);
        assert!(args.is_empty());
        assert!(
            log.len() == 1
                && log[0].starts_with("Switch attacks: ")
                && log[0].ends_with("; the tutorials keep their own text"),
            "{log:?}"
        );
        // No language of the game in the folder: nothing to mount, nothing said.
        let (args, log) = text_mounts(&[("SPARTAN_SWITCH_ATTACKS", "1")], &out, &out);
        assert!(args.is_empty() && log.is_empty(), "{args:?} {log:?}");
    }
}
