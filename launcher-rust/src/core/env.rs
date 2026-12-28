//! The environment the game is started with (`SPARTAN_*`) and the trophy texts it reads.

use std::ffi::OsStr;
use std::fs;
use std::path::Path;

use indexmap::IndexMap;
use serde_json::Value;

use crate::core::catalog::{run_default, setting, Kind};
use crate::core::controls::{control_map, keyboard_map, Kind as ControlKind};
use crate::core::i18n::{tr, trophy_text, LANGS};
use crate::core::installation::Installation;
use crate::core::options::Choice;
use crate::core::pad_model::MAX_DEADZONE;
use crate::core::paths::Paths;
use crate::core::settings::Settings;

/// Reads one environment variable; tests pass a closure over a map instead of the process.
pub type Lookup<'a> = &'a dyn Fn(&str) -> Option<String>;

const TROPHY_COUNT: usize = 35;

/// AMD hybrid laptops: this Vulkan layer hides the NVIDIA GPU and the game stays black (#263).
const VULKAN_LAYERS_DISABLE: (&str, &str) = (
    "VK_LOADER_LAYERS_DISABLE",
    "VK_LAYER_AMD_switchable_graphics",
);

/// What the launcher changes in its own environment before anything reads it: on Windows, the AMD
/// switchable-graphics layer is disabled unless the player set the variable; under RecompLauncher
/// (`RECOMPLAUNCHER_DATA`) the data folder is the one it gives, unless `SPARTAN_DATA_DIR` is set.
/// The game and the probes inherit it.
pub fn start_up_environment(env: &mut IndexMap<String, String>, windows: bool) {
    if windows {
        let (key, value) = VULKAN_LAYERS_DISABLE;
        env.entry(key.to_string())
            .or_insert_with(|| value.to_string());
    }
    let given = |key: &str| env.get(key).filter(|value| !value.is_empty()).cloned();
    if let (None, Some(data)) = (given("SPARTAN_DATA_DIR"), given("RECOMPLAUNCHER_DATA")) {
        env.insert("SPARTAN_DATA_DIR".to_string(), data);
    }
}

fn one_or_zero(on: bool) -> String {
    if on { "1" } else { "0" }.to_string()
}

/// The labels of the game's trophy notice and window, as (key, English).
const TROPHY_LABELS: [(&str, &str); 20] = [
    ("heading", "Trophies"),
    ("notice", "TROPHY UNLOCKED"),
    ("unlocked", "UNLOCKED"),
    ("locked", "LOCKED"),
    ("all", "All trophies"),
    ("only_unlocked", "Unlocked"),
    ("only_locked", "Locked"),
    ("counter", "{} of {} unlocked"),
    (
        "hint",
        "Up/Down: scroll   Left/Right: filter   F8 / R3+R2 / Esc: close",
    ),
    ("notifications", "Notifications"),
    ("order_list", "List order"),
    ("order_common", "Most earned first"),
    ("order_rare", "Rarest first"),
    ("rarity", "{}% of players"),
    ("common", "Common"),
    ("rare", "Rare"),
    ("very_rare", "Very rare"),
    ("ultra_rare", "Ultra rare"),
    ("hint_order", "Triangle/Tab: order   L1/R1: notifications"),
    (
        "hint_notifications",
        "L1/R1: trophies   F8 / R3+R2 / Esc: close",
    ),
];

/// The text of a trophy_texts.txt in `lang`: the labels, then "ID=Name | Description" per trophy.
pub fn trophy_texts(lang: &str) -> String {
    let mut lines = vec![format!(
        "# Written by the launcher on every start (language: {lang}); do not edit."
    )];
    for (key, en) in TROPHY_LABELS {
        let text = tr(lang, en);
        let collapsed = text.split_whitespace().collect::<Vec<_>>().join(" ");
        lines.push(format!("@{key}={collapsed}"));
    }
    for trophy in 0..TROPHY_COUNT {
        let (name, description) = trophy_text(lang, trophy);
        lines.push(format!("{trophy}={name} | {description}"));
    }
    lines.join("\n") + "\n"
}

/// `user/trophy_texts.txt`: the trophy names, descriptions and labels the game shows, in the
/// launcher's language, and the same in every language in `user/trophy_texts/<language>.txt`, for
/// the language chosen inside the game. A failure is harmless.
pub fn write_trophy_texts(folder: &Path, lang: &str) {
    let each = folder.join("trophy_texts");
    if fs::create_dir_all(&each).is_err() {
        return;
    }
    let _ = fs::write(folder.join("trophy_texts.txt"), trophy_texts(lang));
    for code in LANGS {
        let _ = fs::write(each.join(format!("{code}.txt")), trophy_texts(code));
    }
}

/// An environment as text, in its order (lossily where it is not Unicode): what the game starts
/// from is the launcher's whole environment, `environment_of(std::env::vars_os())`, as the
/// Python passes `dict(os.environ)`.
pub fn environment_of<K: AsRef<OsStr>, V: AsRef<OsStr>>(
    vars: impl IntoIterator<Item = (K, V)>,
) -> IndexMap<String, String> {
    vars.into_iter()
        .map(|(key, value)| {
            (
                key.as_ref().to_string_lossy().into_owned(),
                value.as_ref().to_string_lossy().into_owned(),
            )
        })
        .collect()
}

/// The `SPARTAN_*` name of a catalog row; empty when the row has none (a slip the contract test in
/// `tests/env_contract.rs` catches).
fn var(key: &str) -> &'static str {
    setting(key).and_then(|row| row.env).map_or("", |e| e.name)
}

/// The choices of a Choice row.
fn choices(key: &str) -> &'static [Choice] {
    match setting(key).map(|row| row.kind) {
        Some(Kind::Choice(list)) => list,
        _ => &[],
    }
}

/// The custom colours of the four face buttons as `cross=blue,circle=orange`: only the buttons that
/// are not gray, which is what an unpicked one is; a name outside the palette counts as gray.
fn custom_key_colors(settings: &Settings) -> String {
    ["cross", "circle", "square", "triangle"]
        .iter()
        .filter_map(|button| {
            let color = settings.get_str(&format!("glyph_color_{button}"));
            let named = crate::core::options::KEY_COLORS
                .iter()
                .any(|choice| choice.value == color);
            (named && color != "gray").then(|| format!("{button}={color}"))
        })
        .collect::<Vec<_>>()
        .join(",")
}

/// `1` or `0` for the flag `key`, always written.
fn put_switch(env: &mut IndexMap<String, String>, settings: &Settings, key: &str) {
    env.insert(var(key).into(), one_or_zero(settings.flag(key)));
}

/// `1` for the flag `key` when it is on, nothing otherwise.
fn put_if_on(env: &mut IndexMap<String, String>, settings: &Settings, key: &str) {
    if settings.flag(key) {
        env.insert(var(key).into(), "1".into());
    }
}

/// `base` (the launcher's own environment) plus everything the game reads from it, and the trophy
/// texts file the game reads with it.
pub fn game_environment(
    settings: &Settings,
    paths: &Paths,
    lang: &str,
    base: &IndexMap<String, String>,
    windows: bool,
) -> IndexMap<String, String> {
    write_trophy_texts(&paths.user_dir(&settings.get_str("user_dir")), lang);
    environment(settings, paths, lang, base, windows)
}

/// The game's environment: pure, it writes no file. The order of the keys is the Python's.
pub fn environment(
    settings: &Settings,
    paths: &Paths,
    lang: &str,
    base: &IndexMap<String, String>,
    windows: bool,
) -> IndexMap<String, String> {
    let mut env = base.clone();
    env.insert(var("game_dir").into(), settings.get_str("game_dir"));
    env.shift_remove(var("update_dir"));
    let update_dir = settings.get_str("update_dir");
    if !update_dir.is_empty() {
        env.insert(var("update_dir").into(), update_dir.clone());
    }
    if !windows {
        let backend = settings.text("video_backend");
        if backend == "wayland" || backend == "x11" {
            env.insert("SDL_VIDEO_DRIVER".into(), backend.clone());
            env.insert("SDL_VIDEODRIVER".into(), backend);
        }
        put_switch(&mut env, settings, "gamemode");
        put_switch(&mut env, settings, "mangohud");
    }
    // The launcher's patch selection is the whole list (derived: no 1:1 catalog row).
    let game_dir = settings.get_str("game_dir");
    let installation = Installation::read(&game_dir, &update_dir);
    let (title_id, profile) = (installation.title_id(), installation.profile());
    let chosen = title_id.and_then(|id| settings.get("game_patches")?.get(id)?.as_array());
    if let (Some(_), Some(chosen)) = (profile, chosen) {
        let names: Vec<&str> = chosen.iter().filter_map(Value::as_str).collect();
        env.insert("SPARTAN_PATCHES".into(), names.join(";"));
        env.insert("SPARTAN_PATCHES_ONLY".into(), "1".into());
    }
    // The port's own param.sfo has no APP_VER: the overlay's Game row shows the dump's.
    if let Some(info) = installation.info().filter(|info| info.version != "?") {
        env.insert("SPARTAN_GAME_VERSION".into(), info.version.clone());
    }
    let user_dir = settings.get_str("user_dir");
    if !user_dir.is_empty() {
        env.insert(var("user_dir").into(), user_dir);
    }
    if !windows {
        env.insert(
            "SPARTAN_FSR4_DIR".into(),
            paths.fsr4_folder().to_string_lossy().into_owned(),
        );
    }
    let path_text = |p: std::path::PathBuf| p.to_string_lossy().into_owned();
    env.insert(
        var("mods_dir").into(),
        path_text(paths.mods_dir(&settings.get_str("mods_dir"))),
    );
    env.insert("SPARTAN_MODS_CONFIG".into(), path_text(paths.mods_json()));
    put_switch(&mut env, settings, "mods_enabled");
    env.insert(
        var("patches_dir").into(),
        path_text(paths.patches_dir(&settings.get_str("patches_dir"))),
    );
    env.insert(
        "SPARTAN_PATCHES_CONFIG".into(),
        path_text(paths.patches_json()),
    );
    env.insert(var("language").into(), settings.get_str("language"));
    // Menu language is independent from the game's text and voice language.
    let ui_language = settings.get_str("ui_language");
    env.insert(
        var("ui_language").into(),
        if ui_language.is_empty() {
            lang.to_string()
        } else {
            ui_language
        },
    );
    // On by default (R91), also in a file without the key.
    put_switch(&mut env, settings, "discord_rpc");
    // Always written (#980): the runner copies it into the ini once, as `0` too.
    put_switch(&mut env, settings, "hdr");
    for key in ["draw_pipe", "readbacks", "no_msaa"] {
        if settings.flag(key) {
            env.insert(var(key).into(), settings.get_str(key));
        }
    }
    // The saved UI choice wins over inherited diagnostic overrides, including when reverting.
    let stream_memory = settings.text("stream_memory");
    let stream_memory = if choices("stream_memory")
        .iter()
        .any(|choice| choice.value == stream_memory)
    {
        stream_memory
    } else {
        run_default(var("stream_memory")).unwrap_or_default().into()
    };
    env.insert(var("stream_memory").into(), stream_memory);
    // Only ASCII digits: the game cannot read the other Unicode digits.
    let digits = |text: &str| !text.is_empty() && text.chars().all(|c| c.is_ascii_digit());
    let gpu_id = settings.get_str("gpu_id");
    env.shift_remove(var("gpu_id"));
    if digits(&gpu_id) {
        env.insert(var("gpu_id").into(), gpu_id);
    }
    // The monitor index the probe enumerated; an empty choice is the primary display.
    let monitor = settings.get_str("monitor");
    env.shift_remove(var("monitor"));
    if digits(&monitor) {
        env.insert(var("monitor").into(), monitor);
    }
    for key in [
        "background_warmup",
        "parallel_warmup",
        "pipeline_binary_cache",
        "perf_diag",
        "partial_height_views",
        "disk_shaders",
        "shader_precompile",
        "shader_prefetch",
        "shader_prefetch_wait",
        "shader_notes",
    ] {
        put_switch(&mut env, settings, key);
    }
    for key in [
        "frame_stats",
        "gpu_profile",
        "vk_validation",
        "frame_capture_key",
        "native_renderer",
    ] {
        put_if_on(&mut env, settings, key);
    }
    // The key and pad maps are derived from the saved bindings (no 1:1 catalog row).
    let no_controls = Value::Object(serde_json::Map::new());
    let controls = settings.get("controls").unwrap_or(&no_controls);
    let value = keyboard_map(controls, settings.flag("rage_one_input"));
    if !value.is_empty() {
        env.insert("SPARTAN_KEY_MAP".into(), value);
    }
    let value = control_map(controls, ControlKind::Pad);
    if !value.is_empty() {
        env.insert("SPARTAN_PAD_MAP".into(), value);
    }
    // 0 is the game's own stick, so only a real dead zone is sent.
    for (key, name) in [
        ("deadzone_left", "SPARTAN_DEADZONE_LEFT"),
        ("deadzone_right", "SPARTAN_DEADZONE_RIGHT"),
    ] {
        env.shift_remove(name);
        let percent = settings.get(key).and_then(Value::as_u64).unwrap_or(0);
        if percent > 0 && percent <= u64::from(MAX_DEADZONE) {
            env.insert(name.into(), percent.to_string());
        }
    }
    // The saved choice wins over an inherited variable, as in the Python.
    env.shift_remove(var("switch_attacks"));
    put_if_on(&mut env, settings, "switch_attacks");
    // A saved value that is not a choice, or is the runner's own default, is left out.
    let put_choice = |env: &mut IndexMap<String, String>, key: &str| {
        let name = var(key);
        let value = settings.get_str(key);
        env.shift_remove(name);
        let listed = choices(key).iter().any(|choice| choice.value == value);
        if listed && run_default(name) != Some(value.as_str()) {
            env.insert(name.into(), value);
        }
    };
    put_choice(&mut env, "stick_prompts");
    put_choice(&mut env, "glyph_style");
    put_choice(&mut env, "glyph_keys");
    put_choice(&mut env, "glyph_key_colors");
    // The four picks of a custom colouring travel together, only with that choice.
    env.shift_remove("SPARTAN_GLYPH_KEY_COLOR_MAP");
    if env.get("SPARTAN_GLYPH_KEY_COLORS").map(String::as_str) == Some("custom") {
        let custom = custom_key_colors(settings);
        if !custom.is_empty() {
            env.insert("SPARTAN_GLYPH_KEY_COLOR_MAP".into(), custom);
        }
    }
    env.shift_remove("SPARTAN_MENU_CONFIRM_SWAP");
    env.shift_remove("SPARTAN_MENU_CONFIRM");
    if let Some(val) = settings.get("menu_confirm_swap") {
        let is_swapped = match val {
            Value::String(s) => matches!(
                s.trim().to_ascii_lowercase().as_str(),
                "1" | "true" | "circle" | "swapped" | "yes" | "on"
            ),
            Value::Number(n) => n.as_i64() == Some(1),
            Value::Bool(b) => *b,
            _ => false,
        };
        if is_swapped {
            env.insert("SPARTAN_MENU_CONFIRM_SWAP".into(), "1".into());
        }
    }
    env.insert("PYTHONUNBUFFERED".into(), "1".into());
    env.insert("PYTHONIOENCODING".into(), "utf-8".into());
    env
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::core::settings::app_defaults;
    use serde_json::json;

    fn variables(pairs: &[(&str, &str)]) -> IndexMap<String, String> {
        pairs
            .iter()
            .map(|(key, value)| (key.to_string(), value.to_string()))
            .collect()
    }

    #[test]
    fn a_dead_zone_is_sent_only_when_it_is_set_and_sane() {
        let dir = tempfile::tempdir().unwrap();
        let mut settings = Settings(app_defaults(&|_| None));
        let paths = Paths::from_env(dir.path(), &|_| None);
        let run =
            |settings: &Settings| game_environment(settings, &paths, "en", &IndexMap::new(), true);
        let env = run(&settings);
        assert!(!env.contains_key("SPARTAN_DEADZONE_LEFT"));
        assert!(!env.contains_key("SPARTAN_DEADZONE_RIGHT"));
        settings.set("deadzone_left", json!(12));
        settings.set("deadzone_right", json!(99));
        let env = run(&settings);
        assert_eq!(env["SPARTAN_DEADZONE_LEFT"], "12");
        assert!(!env.contains_key("SPARTAN_DEADZONE_RIGHT"));
    }

    #[test]
    fn windows_hides_the_amd_switchable_layer() {
        let mut env = variables(&[]);
        start_up_environment(&mut env, true);
        assert_eq!(
            env.get("VK_LOADER_LAYERS_DISABLE").map(String::as_str),
            Some("VK_LAYER_AMD_switchable_graphics")
        );
        let mut env = IndexMap::new();
        start_up_environment(&mut env, false);
        assert!(!env.contains_key("VK_LOADER_LAYERS_DISABLE"));
    }

    #[test]
    fn the_old_gow3_names_are_not_forwarded() {
        for windows in [true, false] {
            let mut env = variables(&[("GOW3_DATA_DIR", "/old")]);
            start_up_environment(&mut env, windows);
            assert_eq!(env.get("SPARTAN_DATA_DIR"), None, "{windows}");
            assert_eq!(env.get("GOW3_DATA_DIR").map(String::as_str), Some("/old"));
        }
    }

    #[test]
    fn recomplauncher_data_is_the_data_folder_unless_one_is_set() {
        for windows in [true, false] {
            let mut env = variables(&[("RECOMPLAUNCHER_DATA", "/game/recompdata")]);
            start_up_environment(&mut env, windows);
            assert_eq!(env["SPARTAN_DATA_DIR"], "/game/recompdata", "{windows}");
            let mut env = variables(&[
                ("RECOMPLAUNCHER_DATA", "/game/recompdata"),
                ("SPARTAN_DATA_DIR", "/mine"),
            ]);
            start_up_environment(&mut env, windows);
            assert_eq!(env["SPARTAN_DATA_DIR"], "/mine", "{windows}");
            let mut env = variables(&[("RECOMPLAUNCHER_DATA", "")]);
            start_up_environment(&mut env, windows);
            assert_eq!(env.get("SPARTAN_DATA_DIR"), None, "{windows}");
        }
    }

    #[test]
    fn a_value_set_by_the_player_is_kept() {
        let mut env = variables(&[("VK_LOADER_LAYERS_DISABLE", "VK_LAYER_custom")]);
        start_up_environment(&mut env, true);
        assert_eq!(env["VK_LOADER_LAYERS_DISABLE"], "VK_LAYER_custom");
    }

    #[test]
    fn the_game_starts_from_the_whole_environment() {
        // Python `dict(os.environ)`: the variables a bundle sets for itself are passed too (a
        // newer Mesa through LD_LIBRARY_PATH reaches the game).
        let pairs = [
            ("LD_LIBRARY_PATH", "/opt/mesa"),
            ("PYTHONPATH", "/py"),
            ("TCL_LIBRARY", "/tcl"),
            ("PATH", "/bin"),
        ];
        let env = environment_of(pairs);
        assert_eq!(env, variables(&pairs));
    }

    #[test]
    fn the_game_gets_the_vulkan_layer_setting() {
        let (settings, paths, _dir) = setup(json!({}));
        let mut base = IndexMap::new();
        start_up_environment(&mut base, true);
        let env = game_environment(&settings, &paths, "en", &base, true);
        assert_eq!(
            env.get("VK_LOADER_LAYERS_DISABLE").map(String::as_str),
            Some("VK_LAYER_AMD_switchable_graphics")
        );
    }

    fn setup(edits: Value) -> (Settings, Paths, tempfile::TempDir) {
        let dir = tempfile::tempdir().unwrap();
        let data = dir.path().to_string_lossy().into_owned();
        let env = move |key: &str| (key == "SPARTAN_DATA_DIR").then(|| data.clone());
        let paths = Paths::from_env(dir.path(), &env);
        let mut settings = Settings(app_defaults(&|_| None));
        if let Value::Object(map) = edits {
            for (key, value) in map {
                settings.set(&key, value);
            }
        }
        (settings, paths, dir)
    }

    fn base(pairs: &[(&str, &str)]) -> IndexMap<String, String> {
        pairs
            .iter()
            .map(|(k, v)| (k.to_string(), v.to_string()))
            .collect()
    }

    #[test]
    fn inherited_gpu_id_and_monitor_are_dropped_when_not_digits() {
        let (settings, paths, _dir) = setup(json!({"gpu_id": "abc", "monitor": "-1"}));
        let inherited = base(&[("SPARTAN_GPU_ID", "7"), ("SPARTAN_MONITOR", "3")]);
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert!(!env.contains_key("SPARTAN_GPU_ID"));
        assert!(!env.contains_key("SPARTAN_MONITOR"));

        let (settings, paths, _dir) = setup(json!({"gpu_id": "2", "monitor": "1"}));
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert_eq!(env["SPARTAN_GPU_ID"], "2");
        assert_eq!(env["SPARTAN_MONITOR"], "1");
    }

    #[test]
    fn discord_rich_presence_is_on_by_default() {
        // R91: the default turns it on, and a file without the key (an older launcher's) too.
        let (settings, paths, _dir) = setup(json!({}));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_DISCORD"], "1");
        let mut without = settings.clone();
        without.0.shift_remove("discord_rpc");
        let env = game_environment(&without, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_DISCORD"], "1");
        let (off, paths, _dir) = setup(json!({"discord_rpc": false}));
        let env = game_environment(&off, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_DISCORD"], "0");
    }

    #[test]
    fn shader_notes_are_off_without_a_saved_choice() {
        let (settings, paths, _dir) = setup(json!({}));
        assert_eq!(settings.get("shader_notes"), Some(&json!(false)));
        let mut without = settings.clone();
        without.0.shift_remove("shader_notes");
        let env = game_environment(&without, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_SHADER_NOTES"], "0");
    }

    #[test]
    fn saved_shader_notes_choice_is_preserved() {
        for enabled in [true, false] {
            let dir = tempfile::tempdir().unwrap();
            let data = dir.path().to_string_lossy().into_owned();
            let env = move |key: &str| (key == "SPARTAN_DATA_DIR").then(|| data.clone());
            let paths = Paths::from_env(dir.path(), &env);
            std::fs::write(
                dir.path().join("settings.json"),
                format!(r#"{{"shader_notes": {enabled}}}"#),
            )
            .unwrap();
            let settings = crate::core::settings::load_app_settings(&paths);
            assert_eq!(settings.get("shader_notes"), Some(&json!(enabled)));
            let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
            assert_eq!(env["SPARTAN_SHADER_NOTES"], if enabled { "1" } else { "0" });
        }
    }

    #[test]
    fn shader_cache_switches_reach_the_game() {
        let (settings, paths, _dir) = setup(json!({}));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        assert_eq!(
            (
                env["SPARTAN_DISK_SHADERS"].as_str(),
                env["SPARTAN_SHADER_PRECOMPILE"].as_str(),
                env["SPARTAN_SHADER_PREFETCH"].as_str(),
                env["SPARTAN_SHADER_PREFETCH_WAIT"].as_str(),
                env["SPARTAN_SHADER_NOTES"].as_str()
            ),
            ("1", "1", "1", "0", "0")
        );
        // In the Python's order: right after the screen effects switch.
        let keys: Vec<&str> = env.keys().map(String::as_str).collect();
        let at = keys
            .iter()
            .position(|key| *key == "SPARTAN_PARTIAL_HEIGHT_VIEWS")
            .unwrap();
        assert_eq!(
            &keys[at + 1..at + 6],
            [
                "SPARTAN_DISK_SHADERS",
                "SPARTAN_SHADER_PRECOMPILE",
                "SPARTAN_SHADER_PREFETCH",
                "SPARTAN_SHADER_PREFETCH_WAIT",
                "SPARTAN_SHADER_NOTES"
            ]
        );
        let (off, paths, _dir) = setup(json!({
            "disk_shaders": false, "shader_precompile": false, "shader_prefetch": false, "shader_notes": false,
            "shader_prefetch_wait": true
        }));
        let env = game_environment(&off, &paths, "en", &IndexMap::new(), true);
        assert_eq!(
            (
                env["SPARTAN_DISK_SHADERS"].as_str(),
                env["SPARTAN_SHADER_PRECOMPILE"].as_str(),
                env["SPARTAN_SHADER_PREFETCH"].as_str(),
                env["SPARTAN_SHADER_PREFETCH_WAIT"].as_str(),
                env["SPARTAN_SHADER_NOTES"].as_str()
            ),
            ("0", "0", "0", "1", "0")
        );
    }

    #[test]
    fn stream_memory_falls_back_to_cached() {
        let (settings, paths, _dir) = setup(json!({"stream_memory": "weird"}));
        let inherited = base(&[("SPARTAN_STREAM_MEMORY", "device")]);
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert_eq!(env["SPARTAN_STREAM_MEMORY"], "cached");
        let (settings, paths, _dir) = setup(json!({"stream_memory": "host"}));
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert_eq!(env["SPARTAN_STREAM_MEMORY"], "host");
    }

    #[test]
    fn switch_attacks_follow_the_saved_choice() {
        // Off by default: no variable, also over an inherited one.
        let (settings, paths, _dir) = setup(json!({}));
        let inherited = base(&[("SPARTAN_SWITCH_ATTACKS", "1")]);
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert!(!env.contains_key("SPARTAN_SWITCH_ATTACKS"));
        let (on, paths, _dir) = setup(json!({"switch_attacks": true}));
        let env = game_environment(&on, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_SWITCH_ATTACKS"], "1");
        // In the Python's order: after the key and gamepad maps.
        let keys: Vec<&str> = env.keys().map(String::as_str).collect();
        let at = keys.iter().position(|key| *key == "SPARTAN_SWITCH_ATTACKS");
        let key_map = keys.iter().position(|key| *key == "SPARTAN_KEY_MAP");
        assert!(key_map.is_some() && key_map < at, "{keys:?}");
    }

    #[test]
    fn alternative_keys_reach_the_key_map() {
        let (settings, paths, _dir) = setup(json!({"controls": {
            "key": {"circle": "Left Ctrl"},
            "key_alt": {"cross": "K", "circle": "L", "square": "J", "triangle": "I"}
        }}));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        assert!(env["SPARTAN_KEY_MAP"].contains(
            "cross=Space|K,circle=Left Ctrl|L,square=Mouse Left|J,triangle=Mouse Right|I,"
        ));
        // Without alternatives the map has no `|`, and the gamepad map never has one.
        let (plain, paths, _dir) = setup(json!({}));
        let env = game_environment(&plain, &paths, "en", &IndexMap::new(), true);
        assert!(!env["SPARTAN_KEY_MAP"].contains('|'));
        assert!(!env.contains_key("SPARTAN_PAD_MAP"));
    }

    #[test]
    fn both_alternatives_reach_the_key_map() {
        let (settings, paths, _dir) = setup(json!({"controls": {
            "key": {"circle": "Left Ctrl"},
            "key_alt": {"cross": "9", "circle": "0", "square": "7", "triangle": "8"},
            "key_alt2": {"cross": "Keypad 2", "circle": "Keypad 6", "square": "Keypad 4", "triangle": "Keypad 8"}
        }}));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        assert!(env["SPARTAN_KEY_MAP"].contains(
            "cross=Space|9|Keypad 2,circle=Left Ctrl|0|Keypad 6,square=Mouse Left|7|Keypad 4,triangle=Mouse Right|8|Keypad 8,"
        ));
    }

    #[test]
    fn every_button_with_two_alternatives_reaches_the_key_map() {
        let rows = crate::core::controls::table_rows(crate::core::controls::Kind::Key);
        let alternatives: serde_json::Map<String, Value> = rows
            .iter()
            .map(|row| (row.button.to_string(), json!("Keypad Enter")))
            .collect();
        let second: serde_json::Map<String, Value> = rows
            .into_iter()
            .map(|row| (row.button.to_string(), json!("Keypad Period")))
            .collect();
        let keys: serde_json::Map<String, Value> =
            crate::core::controls::table_rows(crate::core::controls::Kind::Key)
                .into_iter()
                .map(|row| (row.button.to_string(), json!("Mouse Forward")))
                .collect();
        let (settings, paths, _dir) = setup(json!({
            "rage_one_input": false,
            "controls": {"key": keys, "key_alt": alternatives, "key_alt2": second}
        }));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        let bound: Vec<&str> = env["SPARTAN_KEY_MAP"]
            .split(',')
            .filter(|entry| entry.contains("Mouse Forward"))
            .collect();
        assert!(!bound.is_empty());
        assert!(
            bound
                .iter()
                .all(|entry| entry.ends_with("|Keypad Enter|Keypad Period")),
            "{bound:?}"
        );
    }

    #[test]
    fn the_icon_keys_choice_is_sent_only_when_it_is_not_the_main_key() {
        let inherited = base(&[("SPARTAN_GLYPH_KEYS", "alternative")]);
        let (settings, paths, _dir) = setup(json!({}));
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert!(
            !env.contains_key("SPARTAN_GLYPH_KEYS"),
            "the saved choice wins"
        );
        let (chosen, paths, _dir) = setup(json!({"glyph_keys": "alternative"}));
        let env = game_environment(&chosen, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_GLYPH_KEYS"], "alternative");
        let (lyre, paths, _dir) = setup(json!({"glyph_keys": "lyre"}));
        let env = game_environment(&lyre, &paths, "en", &IndexMap::new(), true);
        assert_eq!(env["SPARTAN_GLYPH_KEYS"], "lyre");
        let (unknown, paths, _dir) = setup(json!({"glyph_keys": "both"}));
        let env = game_environment(&unknown, &paths, "en", &IndexMap::new(), true);
        assert!(!env.contains_key("SPARTAN_GLYPH_KEYS"));
    }

    #[test]
    fn the_key_colors_are_sent_only_when_they_change_a_label() {
        // The style, and with Custom the picks of the four buttons.
        let colors = |edits: Value| {
            let (settings, paths, _dir) = setup(edits);
            let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
            (
                env.get("SPARTAN_GLYPH_KEY_COLORS").cloned(),
                env.get("SPARTAN_GLYPH_KEY_COLOR_MAP").cloned(),
            )
        };
        let style = |name: &str| (Some(name.to_string()), None);
        assert_eq!(colors(json!({})), (None, None));
        assert_eq!(colors(json!({"glyph_key_colors": "gray"})), (None, None));
        assert_eq!(
            colors(json!({"glyph_key_colors": "playstation"})),
            style("playstation")
        );
        // Custom joins the four picks, in the order of the buttons, leaving out the gray ones.
        let custom = json!({
            "glyph_key_colors": "custom",
            "glyph_color_square": "blue", "glyph_color_cross": "blue",
            "glyph_color_triangle": "orange", "glyph_color_circle": "orange"
        });
        assert_eq!(
            colors(custom),
            (
                Some("custom".to_string()),
                Some("cross=blue,circle=orange,square=blue,triangle=orange".to_string())
            )
        );
        assert_eq!(
            colors(json!({"glyph_key_colors": "custom", "glyph_color_circle": "red"})),
            (Some("custom".to_string()), Some("circle=red".to_string()))
        );
        // Custom with nothing picked, or a name outside the palette, has no picks to send; picks
        // while the style is not custom, and an unknown style, send nothing.
        assert_eq!(
            colors(json!({"glyph_key_colors": "custom"})),
            style("custom")
        );
        assert_eq!(
            colors(json!({"glyph_key_colors": "custom", "glyph_color_cross": "chartreuse"})),
            style("custom")
        );
        assert_eq!(colors(json!({"glyph_color_cross": "blue"})), (None, None));
        assert_eq!(colors(json!({"glyph_key_colors": "rainbow"})), (None, None));
        assert_eq!(
            colors(json!({"glyph_key_colors": "playstation", "glyph_color_cross": "blue"})),
            style("playstation")
        );
    }

    #[test]
    fn trophy_texts_file_has_35_rows_and_the_labels() {
        let dir = tempfile::tempdir().unwrap();
        let folder = dir.path().join("user");
        write_trophy_texts(&folder, "pt");
        let text = fs::read_to_string(folder.join("trophy_texts.txt")).unwrap();
        assert!(text.ends_with('\n'));
        let lines: Vec<&str> = text.lines().collect();
        assert_eq!(lines.len(), 56);
        assert!(lines[0].starts_with("# Written by the launcher on every start (language: pt)"));
        assert_eq!(lines[1], format!("@heading={}", tr("pt", "Trophies")));
        let (name, _) = trophy_text("pt", 0);
        assert!(lines[21].starts_with(&format!("0={name} | ")));
        assert!(lines[55].starts_with("34="));
    }

    #[test]
    fn trophy_texts_are_written_in_every_language() {
        let dir = tempfile::tempdir().unwrap();
        let folder = dir.path().join("user");
        write_trophy_texts(&folder, "pt");
        for code in LANGS {
            let text = fs::read_to_string(folder.join("trophy_texts").join(format!("{code}.txt")))
                .unwrap();
            let lines: Vec<&str> = text.lines().collect();
            let rows = lines
                .iter()
                .filter(|line| line.starts_with(|c: char| c.is_ascii_digit()));
            assert_eq!(rows.count(), TROPHY_COUNT, "{code}");
            let labels = lines.iter().filter(|line| line.starts_with('@')).count();
            assert_eq!(labels, TROPHY_LABELS.len(), "{code}");
        }
        let ru = fs::read_to_string(folder.join("trophy_texts").join("ru.txt")).unwrap();
        assert!(ru.contains("@heading=Трофеи"));
        assert!(ru.contains("@rarity={}% игроков"));
        let pt = fs::read_to_string(folder.join("trophy_texts").join("pt.txt")).unwrap();
        assert!(pt.contains("@order_rare=Mais raros primeiro"));
    }

    #[test]
    fn english_names_are_the_ps4_list() {
        let names: Vec<String> = [12, 23, 28]
            .iter()
            .map(|&id| trophy_text("en", id).0)
            .collect();
        assert_eq!(names, ["Torn Up", "Depths Below", "Horn of Plenty"]);
    }

    #[test]
    fn game_environment_honors_inherited_spartan_user_dir() {
        let dir = tempfile::tempdir().unwrap();
        let user_folder = dir.path().join("inherited_user");
        let user_str = user_folder.to_string_lossy().into_owned();
        let user_clone = user_str.clone();
        let env_fn = move |key: &str| (key == "SPARTAN_USER_DIR").then(|| user_clone.clone());
        let paths = Paths::from_env(dir.path(), &env_fn);
        let settings = Settings(app_defaults(&|_| None));
        let inherited = base(&[("SPARTAN_USER_DIR", &user_str)]);

        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert_eq!(
            env.get("SPARTAN_USER_DIR").map(String::as_str),
            Some(user_str.as_str())
        );
        assert!(user_folder.join("trophy_texts.txt").is_file());
    }

    #[test]
    fn game_environment_honors_explicit_user_dir_over_inherited_env() {
        let dir = tempfile::tempdir().unwrap();
        let inherited_folder = dir.path().join("inherited_user");
        let custom_folder = dir.path().join("custom_user");
        let inherited_str = inherited_folder.to_string_lossy().into_owned();
        let custom_str = custom_folder.to_string_lossy().into_owned();
        let inh_clone = inherited_str.clone();
        let env_fn = move |key: &str| (key == "SPARTAN_USER_DIR").then(|| inh_clone.clone());
        let paths = Paths::from_env(dir.path(), &env_fn);

        let (mut settings, _, _temp) = setup(json!({}));
        settings.set("user_dir", json!(custom_str));
        let inherited = base(&[("SPARTAN_USER_DIR", &inherited_str)]);

        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert_eq!(
            env.get("SPARTAN_USER_DIR").map(String::as_str),
            Some(custom_str.as_str())
        );
        assert!(custom_folder.join("trophy_texts.txt").is_file());
        assert!(!inherited_folder.join("trophy_texts.txt").exists());
    }

    #[test]
    fn inherited_menu_confirm_env_is_not_leaked() {
        let (settings, paths, _dir) = setup(json!({}));
        let inherited = base(&[
            ("SPARTAN_MENU_CONFIRM_SWAP", "1"),
            ("SPARTAN_MENU_CONFIRM", "circle"),
        ]);
        let env = game_environment(&settings, &paths, "en", &inherited, true);
        assert!(!env.contains_key("SPARTAN_MENU_CONFIRM_SWAP"));
        assert!(!env.contains_key("SPARTAN_MENU_CONFIRM"));
    }

    #[test]
    fn menu_confirm_swap_in_settings_is_forwarded() {
        let (settings, paths, _dir) = setup(json!({"menu_confirm_swap": "1"}));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        assert_eq!(
            env.get("SPARTAN_MENU_CONFIRM_SWAP").map(String::as_str),
            Some("1")
        );
        let (settings, paths, _dir) = setup(json!({"menu_confirm_swap": "0"}));
        let env = game_environment(&settings, &paths, "en", &IndexMap::new(), true);
        assert!(!env.contains_key("SPARTAN_MENU_CONFIRM_SWAP"));
    }
}
