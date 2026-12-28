//! The game's `spartanport.ini`: defaults, tolerant reading and in-place rewriting.

use std::io;
use std::path::Path;
use std::sync::LazyLock;

use indexmap::IndexMap;

use super::catalog::{ini_rows, Kind};
use super::fs::atomic_write;

/// Keys that hold a `0`/`1` switch, from the catalog.
pub static INI_FLAGS: LazyLock<Vec<&'static str>> = LazyLock::new(|| {
    ini_rows()
        .into_iter()
        .filter(|row| matches!(row.kind, Kind::Flag))
        .map(|row| row.key)
        .collect()
});

/// Every ini key with its default, in the order a fresh file gets them, from the catalog.
pub static INI_DEFAULTS: LazyLock<Vec<(&'static str, &'static str)>> = LazyLock::new(|| {
    ini_rows()
        .into_iter()
        // Built once and kept for the whole run, so the text may be `'static`.
        .map(|row| (row.key, &*Box::leak(row.default.as_text().into_boxed_str())))
        .collect()
});

/// The first line of a file the launcher or the runner starts.
pub const HEADER: &str = "# spartanport settings (in-game menu: F1 / R3+L2)";

pub struct Ini {
    pub values: IndexMap<String, String>,
    pub lines: Vec<String>,
}

impl Ini {
    /// Whether one of the file's lines sets `key`.
    pub fn holds(&self, key: &str) -> bool {
        self.lines
            .iter()
            .filter(|line| is_assignment(line))
            .filter_map(|line| line.split_once('='))
            .any(|(name, _)| name.trim() == key)
    }
}

fn is_assignment(line: &str) -> bool {
    line.contains('=') && !line.trim_start().starts_with('#')
}

/// The defaults overlaid with the file's keys; see `read_ini`.
pub fn load_ini(path: &Path) -> Ini {
    read_ini(path).0
}

/// The defaults overlaid with the file's keys, and whether the file is there but could not be read
/// as UTF-8 text (spec §6 warns once). Text that is not UTF-8 is read lossily, so its comments and
/// other keys are still the lines a save rewrites around the edited ones.
pub fn read_ini(path: &Path) -> (Ini, bool) {
    let mut values: IndexMap<String, String> = INI_DEFAULTS
        .iter()
        .map(|(key, value)| ((*key).to_string(), (*value).to_string()))
        .collect();
    let (text, unreadable) = match std::fs::read(path) {
        Ok(bytes) => match String::from_utf8(bytes) {
            Ok(text) => (text, false),
            Err(error) => (String::from_utf8_lossy(error.as_bytes()).into_owned(), true),
        },
        Err(error) if error.kind() == io::ErrorKind::NotFound => (String::new(), false),
        Err(_) => (String::new(), true),
    };
    let lines: Vec<String> = text.lines().map(str::to_string).collect();
    for line in lines.iter().filter(|line| is_assignment(line)) {
        if let Some((key, value)) = line.split_once('=') {
            values.insert(key.trim().to_string(), value.trim().to_string());
        }
    }
    // Up to 3.3.0 the enemy health bar was always at the top: who had it on keeps it there, as the
    // game reads it (gpu/shim/spartanport_settings.cpp).
    let given = |key: &str| {
        lines
            .iter()
            .filter(|line| is_assignment(line))
            .filter_map(|line| line.split_once('='))
            .filter(|(name, _)| name.trim() == key)
            .map(|(_, value)| value.trim())
            .next_back()
    };
    if given("enemy_health_bar").is_some_and(|on| on != "0") && given("enemy_bar_place").is_none() {
        values.insert("enemy_bar_place".to_string(), "top".to_string());
    }
    let has_primary = lines
        .iter()
        .filter(|line| is_assignment(line))
        .filter_map(|line| line.split_once('='))
        .any(|(name, _)| name.trim() == "menu_confirm_swap");
    if !has_primary {
        if let Some(alias) = values.get("menu_confirm") {
            let swapped = matches!(
                alias.trim().to_ascii_lowercase().as_str(),
                "circle" | "swapped" | "1" | "true" | "yes" | "on"
            );
            values.insert(
                "menu_confirm_swap".to_string(),
                if swapped { "1" } else { "0" }.to_string(),
            );
        }
    } else if let Some(val) = values.get("menu_confirm_swap") {
        match val.trim().to_ascii_lowercase().as_str() {
            "circle" | "swapped" | "true" | "yes" | "on" => {
                values.insert("menu_confirm_swap".to_string(), "1".to_string());
            }
            "cross" | "false" | "no" | "off" => {
                values.insert("menu_confirm_swap".to_string(), "0".to_string());
            }
            _ => {}
        }
    }
    (Ini { values, lines }, unreadable)
}

/// Python launcher `save_ini`: `write_lines`, with the header in place of no lines at all (a file
/// that is missing, empty or could not be read).
pub fn save_ini(
    path: &Path,
    edited: &IndexMap<String, String>,
    lines: &[String],
) -> io::Result<()> {
    if lines.is_empty() {
        return write_lines(path, edited, &[HEADER.to_string()]);
    }
    write_lines(path, edited, lines)
}

/// Writes `lines` with the `edited` keys rewritten in place and the missing ones appended; every
/// other line, comment and key stays.
pub fn write_lines(
    path: &Path,
    edited: &IndexMap<String, String>,
    lines: &[String],
) -> io::Result<()> {
    let mut written: Vec<&str> = Vec::new();
    let mut out: Vec<String> = Vec::new();
    for line in lines {
        if is_assignment(line) {
            if let Some((raw_key, _)) = line.split_once('=') {
                let key = raw_key.trim();
                if let Some(value) = edited.get(key) {
                    out.push(format!("{key}={value}"));
                    written.push(key);
                    continue;
                }
            }
        }
        out.push(line.clone());
    }
    for (key, value) in edited {
        if !written.contains(&key.as_str()) {
            out.push(format!("{key}={value}"));
        }
    }
    let mut text = out.join("\n");
    text.push('\n');
    atomic_write(path, text.as_bytes())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn ini_file(text: &str) -> (tempfile::TempDir, std::path::PathBuf) {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("spartanport.ini");
        fs::write(&path, text).unwrap();
        (dir, path)
    }

    #[test]
    fn load_keeps_the_first_equals_only_and_trims() {
        let (_dir, path) = ini_file("extra=a=b\n fps_limit = 60 \n");
        let ini = load_ini(&path);
        assert_eq!(ini.values["extra"], "a=b");
        assert_eq!(ini.values["fps_limit"], "60");
        assert_eq!(ini.values["upscaler"], "off");
    }

    #[test]
    fn an_older_enemy_bar_stays_at_the_top() {
        for (text, place) in [
            ("enemy_health_bar=1\n", "top"),
            ("enemy_health_bar=0\n", "over"),
            ("show_fps=1\n", "over"),
            ("enemy_health_bar=1\nenemy_bar_place=over\n", "over"),
            ("#enemy_health_bar=1\n", "over"),
        ] {
            let (_dir, path) = ini_file(text);
            assert_eq!(load_ini(&path).values["enemy_bar_place"], place, "{text}");
        }
    }

    #[test]
    fn comments_are_not_keys() {
        let (_dir, path) = ini_file("  # vsync=0\nshow_fps=0\n");
        let ini = load_ini(&path);
        assert_eq!(ini.values["vsync"], "1");
        assert_eq!(ini.values["show_fps"], "0");
        assert_eq!(ini.lines.len(), 2);
    }

    #[test]
    fn save_rewrites_in_place_and_appends_new_keys() {
        let (_dir, path) = ini_file("# note\nfps_limit = 60\nkeep=1\n");
        let lines = load_ini(&path).lines;
        let mut edited = IndexMap::new();
        edited.insert("vsync".to_string(), "0".to_string());
        edited.insert("fps_limit".to_string(), "120".to_string());
        save_ini(&path, &edited, &lines).unwrap();
        assert_eq!(
            fs::read_to_string(&path).unwrap(),
            "# note\nfps_limit=120\nkeep=1\nvsync=0\n"
        );
    }

    #[test]
    fn a_file_that_is_not_utf8_keeps_its_lines() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("spartanport.ini");
        fs::write(
            &path,
            b"# caf\xe9 au lait\nupscaler=fsr4\nvsync=0\nmy_key=1\n".as_slice(),
        )
        .unwrap();
        let (ini, unreadable) = read_ini(&path);
        assert!(unreadable);
        assert_eq!(ini.values["vsync"], "0");
        assert_eq!(ini.values["upscaler"], "fsr4");
        assert_eq!(ini.lines.len(), 4);
        // A save rewrites only the edited key: the comment, the parked key and the player's own
        // key stay.
        let mut edited = IndexMap::new();
        edited.insert("vsync".to_string(), "1".to_string());
        save_ini(&path, &edited, &ini.lines).unwrap();
        assert_eq!(
            fs::read_to_string(&path).unwrap(),
            "# caf\u{fffd} au lait\nupscaler=fsr4\nvsync=1\nmy_key=1\n"
        );
    }

    #[test]
    fn only_a_file_that_is_there_can_be_unreadable() {
        let dir = tempfile::tempdir().unwrap();
        let (ini, unreadable) = read_ini(&dir.path().join("spartanport.ini"));
        assert!(!unreadable);
        assert!(ini.lines.is_empty());
        // A folder in its place cannot be read.
        let (ini, unreadable) = read_ini(dir.path());
        assert!(unreadable);
        assert_eq!(ini.values["vsync"], "1");
        let (_dir, path) = ini_file("vsync=0\n");
        assert!(!read_ini(&path).1);
    }

    #[test]
    fn save_writes_the_header_into_an_empty_file() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("spartanport.ini");
        let mut edited = IndexMap::new();
        edited.insert("vsync".to_string(), "0".to_string());
        save_ini(&path, &edited, &[]).unwrap();
        assert_eq!(
            fs::read_to_string(&path).unwrap(),
            "# spartanport settings (in-game menu: F1 / R3+L2)\nvsync=0\n"
        );
    }

    #[test]
    fn menu_confirm_swap_default_is_zero() {
        let dir = tempfile::tempdir().unwrap();
        let ini = load_ini(&dir.path().join("spartanport.ini"));
        assert_eq!(ini.values["menu_confirm_swap"], "0");
    }

    #[test]
    fn menu_confirm_swap_reads_explicit_value() {
        let (_dir, path) = ini_file("menu_confirm_swap=1\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
        let (_dir, path) = ini_file("menu_confirm_swap=0\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "0");
        let (_dir, path) = ini_file("menu_confirm_swap=circle\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
    }

    #[test]
    fn menu_confirm_alias_maps_when_primary_is_absent() {
        let (_dir, path) = ini_file("menu_confirm=circle\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
        let (_dir, path) = ini_file("menu_confirm=swapped\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
        let (_dir, path) = ini_file("menu_confirm=cross\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "0");
    }

    #[test]
    fn menu_confirm_swap_primary_overrides_alias() {
        let (_dir, path) = ini_file("menu_confirm_swap=0\nmenu_confirm=circle\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "0");
        let (_dir, path) = ini_file("menu_confirm=circle\nmenu_confirm_swap=0\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "0");
        let (_dir, path) = ini_file("menu_confirm_swap=1\nmenu_confirm=cross\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
        let (_dir, path) = ini_file("menu_confirm=cross\nmenu_confirm_swap=1\n");
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
    }

    #[test]
    fn menu_confirm_swap_persists_in_ini() {
        let (_dir, path) = ini_file("# settings\nmenu_confirm_swap=0\n");
        let lines = load_ini(&path).lines;
        let mut edited = IndexMap::new();
        edited.insert("menu_confirm_swap".to_string(), "1".to_string());
        save_ini(&path, &edited, &lines).unwrap();
        assert_eq!(load_ini(&path).values["menu_confirm_swap"], "1");
        assert!(fs::read_to_string(&path)
            .unwrap()
            .contains("menu_confirm_swap=1\n"));
    }
}
