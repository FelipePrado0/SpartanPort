//! The checks PLAY runs before it starts the game (spec 3.3.0, item 12). Each one only warns:
//! nothing here can stop the game, the player always gets "Play anyway". Every warning has a short
//! code that goes to `last_run.log` and to the copied report.

use std::path::{Path, PathBuf};
use std::sync::mpsc;
use std::time::Duration;

use serde_json::{Map, Value};

use crate::core::i18n::tr_fmt;

/// The WADs of a complete CUSA01623 01.02 dump and their sizes (`<bytes>\t<path>` lines).
const WAD_MANIFEST: &str = include_str!("../../assets/dump_manifest_CUSA01623.txt");
/// The dump the manifest describes; other regions are not checked (their files may differ).
const MANIFEST_TITLE: &str = "CUSA01623";
/// The game version the port's patches are made for.
pub const GAME_VERSION: &str = "01.02";
/// A WAD under this share of its expected size counts as truncated (#1131: 165 of 380 MB).
const SIZE_SHARE: f64 = 0.9;
/// Files named in one warning; the rest are counted.
const NAMED: usize = 3;
/// Recommended RAM (README, system requirements).
const RAM_MB: u64 = 8 * 1024;
/// Free space below which the shader cache and saves may fail to write.
const FREE_MB: u64 = 2 * 1024;
/// The engine frame rate above which the wall seam fix matters (#1327).
const WALL_SEAM_FPS: u32 = 60;
pub const WALL_SEAM_PATCH: &str = "High FPS Wall Seam Fix";
/// The longest PLAY waits for the checks; after it the game starts without them.
pub const DEADLINE: Duration = Duration::from_millis(1500);
/// `settings.json` key of the warnings the player asked not to see again (code -> detail).
pub const MUTED_KEY: &str = "preflight_muted";

/// One warning: its code, the English text with `{}` and the values that fill it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Warning {
    pub code: &'static str,
    pub text: &'static str,
    pub args: Vec<String>,
}

impl Warning {
    fn new(code: &'static str, text: &'static str, args: Vec<String>) -> Self {
        Self { code, text, args }
    }

    /// What identifies this occurrence: a muted warning comes back when it changes.
    pub fn detail(&self) -> String {
        self.args.join("|")
    }

    pub fn render(&self, lang: &str) -> String {
        let args: Vec<&str> = self.args.iter().map(String::as_str).collect();
        tr_fmt(lang, self.text, &args)
    }
}

pub const DUMP_WAD_MISSING: &str = "{} game files (WAD) are missing, for example {}. The dump may be incomplete: copy the game files again.";
pub const DUMP_WAD_SIZE: &str =
    "Files smaller than expected: {}. The dump may be incomplete: copy these files again.";
pub const DUMP_VERSION: &str = "The game is version {}; the port is made for 01.02. Install the 01.02 update if the game has problems.";
pub const DUMP_READ: &str = "The game folder could not be read ({}). Check its permissions, or wait if it is still being copied.";
pub const CPU_REQUIRED: &str = "The CPU lacks {}. The game may not start on this PC.";
pub const CPU_EMULATED: &str =
    "The CPU lacks {}. The game emulates these instructions and may run slowly.";
pub const RAM_LOW: &str = "The PC has {} GB of RAM; 8 GB or more is recommended. Close other programs and keep a large page file.";
pub const DISK_LOW: &str = "Only {} MB free where the saves and the shader cache are written. The game may stutter or fail to save.";
pub const CFG_MOTION_BLUR: &str =
    "Motion Blur is off. Some scenes may crash without it: turn it on in Graphics if that happens.";
pub const CFG_AA_FG: &str = "{} with frame generation may break the image. Turn one of them off in Graphics if that happens.";
pub const CFG_WALL_SEAM: &str = "The engine runs at {} FPS without the High FPS Wall Seam Fix patch. Kratos may get stuck on walls: turn the patch on in Game.";
pub const CFG_WRITE: &str = "The folder {} cannot be written. Saves or the shader cache may be lost: fix its permissions or choose another folder.";

/// Every English text a warning can show, for the translation tests.
pub const TEXTS: &[&str] = &[
    DUMP_WAD_MISSING,
    DUMP_WAD_SIZE,
    DUMP_VERSION,
    DUMP_READ,
    CPU_REQUIRED,
    CPU_EMULATED,
    RAM_LOW,
    DISK_LOW,
    CFG_MOTION_BLUR,
    CFG_AA_FG,
    CFG_WALL_SEAM,
    CFG_WRITE,
];

/// What the PC offers, read once per PLAY (`Host::read`); tests fill it by hand.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Host {
    /// Instructions the game cannot run without (SSE4.2, POPCNT, AVX).
    pub cpu_required: Vec<&'static str>,
    /// Instructions the game emulates when absent (MOVBE, BMI1, LZCNT).
    pub cpu_emulated: Vec<&'static str>,
    pub ram_mb: Option<u64>,
    /// Free space on the drive of the saves and shader cache.
    pub free_mb: Option<u64>,
}

impl Host {
    pub fn read(user_dir: &Path) -> Self {
        let (cpu_required, cpu_emulated) = missing_cpu_features();
        let existing = user_dir
            .ancestors()
            .find(|dir| dir.is_dir())
            .unwrap_or(user_dir);
        Host {
            cpu_required,
            cpu_emulated,
            ram_mb: crate::core::platform::physical_memory_mb(),
            free_mb: fs2::available_space(existing).ok().map(|bytes| bytes >> 20),
        }
    }
}

#[cfg(target_arch = "x86_64")]
fn missing_cpu_features() -> (Vec<&'static str>, Vec<&'static str>) {
    let mut required = Vec::new();
    let mut emulated = Vec::new();
    for (name, has) in [
        ("SSE4.2", std::arch::is_x86_feature_detected!("sse4.2")),
        ("POPCNT", std::arch::is_x86_feature_detected!("popcnt")),
        ("AVX", std::arch::is_x86_feature_detected!("avx")),
    ] {
        if !has {
            required.push(name);
        }
    }
    for (name, has) in [
        ("MOVBE", std::arch::is_x86_feature_detected!("movbe")),
        ("BMI1", std::arch::is_x86_feature_detected!("bmi1")),
        ("LZCNT", std::arch::is_x86_feature_detected!("lzcnt")),
    ] {
        if !has {
            emulated.push(name);
        }
    }
    (required, emulated)
}

#[cfg(not(target_arch = "x86_64"))]
fn missing_cpu_features() -> (Vec<&'static str>, Vec<&'static str>) {
    (Vec::new(), Vec::new())
}

/// The settings that carry a known risk.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Config {
    pub motion_blur: bool,
    pub anti_aliasing: String,
    pub frame_generation: String,
    pub engine_fps: u32,
    pub wall_seam_fix: bool,
}

/// Everything the checks look at.
#[derive(Debug, Clone)]
pub struct Input {
    pub game: PathBuf,
    pub title_id: Option<String>,
    /// The version the game runs as (the update's when there is one).
    pub app_version: Option<String>,
    pub host: Host,
    pub config: Config,
    /// Folders the game writes to (saves, shader cache).
    pub writable: Vec<PathBuf>,
}

/// `(expected bytes, path from the game folder)` of the embedded manifest.
pub fn wad_manifest() -> Vec<(u64, &'static str)> {
    parse_manifest(WAD_MANIFEST)
}

fn parse_manifest(text: &str) -> Vec<(u64, &str)> {
    text.lines()
        .filter(|line| !line.starts_with('#'))
        .filter_map(|line| {
            let (size, path) = line.split_once('\t')?;
            Some((size.trim().parse().ok()?, path.trim()))
        })
        .collect()
}

fn mb(bytes: u64) -> u64 {
    (bytes + (1 << 19)) >> 20
}

fn file_name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

/// Missing and truncated WADs. A folder that cannot be read is `DUMP-READ`.
pub fn dump_warnings(game: &Path, manifest: &[(u64, &str)]) -> Vec<Warning> {
    let mut missing = Vec::new();
    let mut small = Vec::new();
    for (expected, path) in manifest {
        match std::fs::metadata(game.join(path)) {
            Ok(meta) => {
                let size = meta.len();
                if (size as f64) < (*expected as f64) * SIZE_SHARE {
                    small.push(format!(
                        "{} ({} / {} MB)",
                        file_name(path),
                        mb(size),
                        mb(*expected)
                    ));
                }
            }
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                missing.push(file_name(path).to_string());
            }
            Err(error) => {
                return vec![Warning::new(
                    "DUMP-READ",
                    DUMP_READ,
                    vec![error.to_string()],
                )];
            }
        }
    }
    let mut out = Vec::new();
    if !missing.is_empty() {
        out.push(Warning::new(
            "DUMP-WAD-MISSING",
            DUMP_WAD_MISSING,
            vec![missing.len().to_string(), missing[0].clone()],
        ));
    }
    if !small.is_empty() {
        let mut named = small[..small.len().min(NAMED)].join(", ");
        if small.len() > NAMED {
            named.push_str(&format!(" (+{})", small.len() - NAMED));
        }
        out.push(Warning::new("DUMP-WAD-SIZE", DUMP_WAD_SIZE, vec![named]));
    }
    out
}

pub fn version_warning(app_version: Option<&str>) -> Option<Warning> {
    let version = app_version?;
    (version != GAME_VERSION)
        .then(|| Warning::new("DUMP-VERSION", DUMP_VERSION, vec![version.to_string()]))
}

pub fn host_warnings(host: &Host) -> Vec<Warning> {
    let mut out = Vec::new();
    if !host.cpu_required.is_empty() {
        out.push(Warning::new(
            "CPU-INSTR",
            CPU_REQUIRED,
            vec![host.cpu_required.join(", ")],
        ));
    } else if !host.cpu_emulated.is_empty() {
        out.push(Warning::new(
            "CPU-INSTR",
            CPU_EMULATED,
            vec![host.cpu_emulated.join(", ")],
        ));
    }
    // A machine "with 8 GB" reports a little less to the system.
    if let Some(ram) = host.ram_mb.filter(|ram| *ram < RAM_MB * 15 / 16) {
        out.push(Warning::new(
            "RAM-LOW",
            RAM_LOW,
            vec![format!("{:.1}", ram as f64 / 1024.0)],
        ));
    }
    if let Some(free) = host.free_mb.filter(|free| *free < FREE_MB) {
        out.push(Warning::new("DISK-LOW", DISK_LOW, vec![free.to_string()]));
    }
    out
}

pub fn config_warnings(config: &Config) -> Vec<Warning> {
    let mut out = Vec::new();
    if !config.motion_blur {
        out.push(Warning::new("CFG-MOTIONBLUR", CFG_MOTION_BLUR, Vec::new()));
    }
    let aa = config.anti_aliasing.to_lowercase();
    if (aa == "fxaa" || aa == "smaa") && config.frame_generation != "off" {
        out.push(Warning::new(
            "CFG-AA-FG",
            CFG_AA_FG,
            vec![aa.to_uppercase()],
        ));
    }
    if config.engine_fps > WALL_SEAM_FPS && !config.wall_seam_fix {
        out.push(Warning::new(
            "CFG-WALLSEAM",
            CFG_WALL_SEAM,
            vec![config.engine_fps.to_string()],
        ));
    }
    out
}

/// Whether a file can be made in `folder` (made first when missing), the way the game will.
fn can_write(folder: &Path) -> bool {
    std::fs::create_dir_all(folder).is_ok() && tempfile::tempfile_in(folder).is_ok()
}

pub fn write_warnings(folders: &[PathBuf]) -> Vec<Warning> {
    folders
        .iter()
        .find(|folder| !can_write(folder))
        .map(|folder| {
            vec![Warning::new(
                "CFG-WRITE",
                CFG_WRITE,
                vec![folder.display().to_string()],
            )]
        })
        .unwrap_or_default()
}

/// Every check, in the order the dialog lists them.
pub fn check(input: &Input) -> Vec<Warning> {
    let mut out = Vec::new();
    if input.title_id.as_deref() == Some(MANIFEST_TITLE) {
        out.extend(dump_warnings(&input.game, &wad_manifest()));
    }
    out.extend(version_warning(input.app_version.as_deref()));
    out.extend(host_warnings(&input.host));
    out.extend(config_warnings(&input.config));
    out.extend(write_warnings(&input.writable));
    out
}

/// What PLAY does with the checks' outcome.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Outcome {
    /// The warnings found (possibly none).
    Found(Vec<Warning>),
    /// The checks failed or took too long: the game starts anyway, and the log says why.
    Skipped(String),
}

/// Runs `checks` on a thread and waits up to `deadline`. A panic or a late answer is `Skipped`,
/// never an error: a failing check must not keep the game from starting.
pub fn run_bounded<F>(checks: F, deadline: Duration) -> Outcome
where
    F: FnOnce() -> Vec<Warning> + Send + 'static,
{
    let (sender, receiver) = mpsc::channel();
    let spawned = std::thread::Builder::new()
        .name("preflight".into())
        .spawn(move || {
            let _ = sender.send(checks());
        });
    if let Err(error) = spawned {
        return Outcome::Skipped(format!("could not start the checks: {error}"));
    }
    match receiver.recv_timeout(deadline) {
        Ok(found) => Outcome::Found(found),
        Err(mpsc::RecvTimeoutError::Timeout) => Outcome::Skipped(format!(
            "the checks took more than {} ms",
            deadline.as_millis()
        )),
        Err(mpsc::RecvTimeoutError::Disconnected) => {
            Outcome::Skipped("the checks failed".to_string())
        }
    }
}

/// The warnings not muted, or muted for another detail (the problem changed since).
pub fn unmuted(warnings: &[Warning], muted: Option<&Value>) -> Vec<Warning> {
    warnings
        .iter()
        .filter(|warning| {
            muted
                .and_then(|muted| muted.get(warning.code))
                .and_then(Value::as_str)
                != Some(warning.detail().as_str())
        })
        .cloned()
        .collect()
}

/// `muted` with these warnings added (code -> detail).
pub fn mute(muted: Option<&Value>, warnings: &[Warning]) -> Value {
    let mut map = muted
        .and_then(Value::as_object)
        .cloned()
        .unwrap_or_else(Map::new);
    for warning in warnings {
        map.insert(warning.code.to_string(), Value::String(warning.detail()));
    }
    Value::Object(map)
}

/// The line `last_run.log` gets before the game's output.
pub fn log_line(outcome: &Outcome) -> String {
    match outcome {
        Outcome::Found(found) if found.is_empty() => "Preflight: no warnings\n".to_string(),
        Outcome::Found(found) => {
            let codes: Vec<&str> = found.iter().map(|w| w.code).collect();
            format!("Preflight: {}\n", codes.join(" "))
        }
        Outcome::Skipped(why) => format!("Preflight: skipped ({why})\n"),
    }
}

/// The report of the dialog's "Copy report": English, one warning per line with its code.
pub fn report(warnings: &[Warning]) -> String {
    let mut out = String::from("SpartanPort: warnings before playing\n");
    for warning in warnings {
        out.push_str(&format!("[{}] {}\n", warning.code, warning.render("en")));
    }
    out
}

#[cfg(test)]
mod tests {
    #![allow(clippy::unwrap_used, clippy::expect_used)]
    use super::*;
    use serde_json::json;
    use std::fs;

    fn put(root: &Path, path: &str, size: u64) {
        let file = root.join(path);
        fs::create_dir_all(file.parent().unwrap()).unwrap();
        fs::File::create(&file).unwrap().set_len(size).unwrap();
    }

    const MANIFEST: &[(u64, &str)] = &[
        (380_330_752, "EXEC/WAD/PS4_LE/BAS400.WAD"),
        (4_000, "EXEC/WAD/PS4_LE/A.WAD"),
        (2_000, "EXEC/WAD/PS4_LE/B.WAD"),
    ];

    fn codes(warnings: &[Warning]) -> Vec<&str> {
        warnings.iter().map(|w| w.code).collect()
    }

    fn safe_config() -> Config {
        Config {
            motion_blur: true,
            anti_aliasing: "off".into(),
            frame_generation: "off".into(),
            engine_fps: 120,
            wall_seam_fix: true,
        }
    }

    #[test]
    fn a_complete_dump_has_no_warning() {
        let dir = tempfile::tempdir().unwrap();
        for (size, path) in MANIFEST {
            put(dir.path(), path, *size);
        }
        assert!(dump_warnings(dir.path(), MANIFEST).is_empty());
    }

    #[test]
    fn a_truncated_wad_is_dump_wad_size_with_both_sizes() {
        let dir = tempfile::tempdir().unwrap();
        put(dir.path(), MANIFEST[0].1, 165 << 20);
        put(dir.path(), MANIFEST[1].1, 4_000);
        // A little smaller is still fine: dumps vary.
        put(dir.path(), MANIFEST[2].1, 1_900);
        let found = dump_warnings(dir.path(), MANIFEST);
        assert_eq!(codes(&found), ["DUMP-WAD-SIZE"]);
        assert_eq!(found[0].args, ["BAS400.WAD (165 / 363 MB)"]);
        assert!(found[0].render("en").contains("BAS400.WAD (165 / 363 MB)"));
    }

    #[test]
    fn missing_wads_are_counted_and_one_is_named() {
        let dir = tempfile::tempdir().unwrap();
        put(dir.path(), MANIFEST[0].1, MANIFEST[0].0);
        let found = dump_warnings(dir.path(), MANIFEST);
        assert_eq!(codes(&found), ["DUMP-WAD-MISSING"]);
        assert_eq!(found[0].args, ["2", "A.WAD"]);
    }

    #[test]
    fn the_embedded_manifest_lists_the_408_wads_of_01_02() {
        let manifest = wad_manifest();
        assert_eq!(manifest.len(), 408);
        assert!(manifest.contains(&(380_330_752, "EXEC/WAD/PS4_LE/BAS400.WAD")));
    }

    #[test]
    fn only_the_manifest_region_is_checked_for_wads() {
        let dir = tempfile::tempdir().unwrap();
        let input = |title: &str| Input {
            game: dir.path().to_path_buf(),
            title_id: Some(title.to_string()),
            app_version: Some("01.02".into()),
            host: Host::default(),
            config: safe_config(),
            writable: Vec::new(),
        };
        assert_eq!(codes(&check(&input("CUSA01623"))), ["DUMP-WAD-MISSING"]);
        assert!(check(&input("CUSA01715")).is_empty());
    }

    #[test]
    fn version_01_00_warns_and_01_02_does_not() {
        assert_eq!(
            version_warning(Some("01.00")).unwrap().args,
            ["01.00".to_string()]
        );
        assert_eq!(version_warning(Some("01.02")), None);
        assert_eq!(version_warning(None), None);
    }

    #[test]
    fn a_cpu_without_avx_may_not_start_and_without_movbe_is_slow() {
        let host = Host {
            cpu_required: vec!["AVX"],
            cpu_emulated: vec!["MOVBE"],
            ..Host::default()
        };
        let found = host_warnings(&host);
        assert_eq!(codes(&found), ["CPU-INSTR"]);
        assert_eq!(found[0].text, CPU_REQUIRED);
        let host = Host {
            cpu_emulated: vec!["MOVBE", "BMI1"],
            ..Host::default()
        };
        let found = host_warnings(&host);
        assert_eq!(found[0].text, CPU_EMULATED);
        assert_eq!(found[0].args, ["MOVBE, BMI1"]);
    }

    #[test]
    fn little_ram_or_disk_warns() {
        let host = Host {
            ram_mb: Some(4096),
            free_mb: Some(500),
            ..Host::default()
        };
        assert_eq!(codes(&host_warnings(&host)), ["RAM-LOW", "DISK-LOW"]);
        let roomy = Host {
            ram_mb: Some(8 * 1024 - 200),
            free_mb: Some(50_000),
            ..Host::default()
        };
        assert!(host_warnings(&roomy).is_empty());
    }

    #[test]
    fn risky_settings_warn() {
        assert!(config_warnings(&safe_config()).is_empty());
        let risky = Config {
            motion_blur: false,
            anti_aliasing: "smaa".into(),
            frame_generation: "fsr".into(),
            engine_fps: 240,
            wall_seam_fix: false,
        };
        assert_eq!(
            codes(&config_warnings(&risky)),
            ["CFG-MOTIONBLUR", "CFG-AA-FG", "CFG-WALLSEAM"]
        );
        let sixty = Config {
            engine_fps: 60,
            wall_seam_fix: false,
            ..safe_config()
        };
        assert!(config_warnings(&sixty).is_empty());
    }

    #[test]
    fn a_folder_that_cannot_be_made_is_cfg_write() {
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join("a file");
        fs::write(&file, b"x").unwrap();
        let found = write_warnings(&[dir.path().join("ok"), file.join("user")]);
        assert_eq!(codes(&found), ["CFG-WRITE"]);
        assert!(write_warnings(&[dir.path().join("ok")]).is_empty());
    }

    #[test]
    fn a_muted_warning_stays_hidden_until_it_changes() {
        let size = Warning::new("DUMP-WAD-SIZE", DUMP_WAD_SIZE, vec!["A (1 / 2 MB)".into()]);
        let blur = Warning::new("CFG-MOTIONBLUR", CFG_MOTION_BLUR, Vec::new());
        let muted = mute(None, std::slice::from_ref(&size));
        assert_eq!(muted, json!({"DUMP-WAD-SIZE": "A (1 / 2 MB)"}));
        assert_eq!(unmuted(&[size, blur.clone()], Some(&muted)), [blur]);
        let changed = Warning::new("DUMP-WAD-SIZE", DUMP_WAD_SIZE, vec!["B (1 / 2 MB)".into()]);
        assert_eq!(
            unmuted(std::slice::from_ref(&changed), Some(&muted)),
            [changed]
        );
    }

    #[test]
    fn a_failing_or_slow_check_is_skipped_not_an_error() {
        let panicked = run_bounded(|| panic!("boom"), Duration::from_secs(5));
        assert!(matches!(panicked, Outcome::Skipped(_)), "{panicked:?}");
        let slow = run_bounded(
            || {
                std::thread::sleep(Duration::from_secs(2));
                Vec::new()
            },
            Duration::from_millis(50),
        );
        assert_eq!(
            log_line(&slow),
            "Preflight: skipped (the checks took more than 50 ms)\n"
        );
        let found = run_bounded(
            || vec![Warning::new("CFG-MOTIONBLUR", CFG_MOTION_BLUR, Vec::new())],
            Duration::from_secs(5),
        );
        assert_eq!(log_line(&found), "Preflight: CFG-MOTIONBLUR\n");
    }

    #[test]
    fn the_report_names_every_code() {
        let found = [
            Warning::new("DUMP-VERSION", DUMP_VERSION, vec!["01.00".into()]),
            Warning::new("CFG-MOTIONBLUR", CFG_MOTION_BLUR, Vec::new()),
        ];
        let report = report(&found);
        assert!(report.contains("[DUMP-VERSION] The game is version 01.00;"));
        assert!(report.contains("[CFG-MOTIONBLUR] Motion Blur is off."));
    }

    #[test]
    fn every_warning_text_has_every_language() {
        let dialog = [
            "Before you play",
            "1 warning. The game may work anyway.",
            "{} warnings. The game may work anyway.",
            "Copy report",
            "Play anyway",
            "Don't warn me about these again",
        ];
        for text in TEXTS.iter().chain(dialog.iter()) {
            for lang in [
                "pt", "es", "pl", "fr", "de", "it", "tr", "ar", "zh", "ja", "ko", "id", "cs", "ru",
            ] {
                let translated = crate::core::i18n::tr(lang, text);
                assert_ne!(translated, *text, "{lang}: {text}");
                assert_eq!(translated.matches("{}").count(), text.matches("{}").count());
            }
        }
    }

    #[test]
    fn no_text_sounds_fatal() {
        for text in TEXTS {
            let lower = text.to_lowercase();
            for word in [
                "cannot play",
                "can't play",
                "not possible",
                "error",
                "fatal",
            ] {
                assert!(!lower.contains(word), "{text}");
            }
        }
    }
}
