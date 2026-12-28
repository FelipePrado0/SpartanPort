//! Backups of the game's saves: `<user>/savedata` copied to `<user>/savedata_backups/<time>`.
//!
//! The game start makes one before a run when the saves changed since the last one; the launcher
//! lists them and restores one. A restore first backs up the current saves, so it can always be
//! undone.

use std::collections::BTreeSet;
use std::ffi::OsString;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use chrono::{DateTime, Local};
use thiserror::Error;

/// How many backups stay after a new one is made.
pub const KEEP: usize = 10;
const STAMP: &str = "%Y%m%d-%H%M%S";
/// Starts the name of a copy still being made: never listed, removed by the next backup.
const PENDING: &str = ".pending-";

#[derive(Debug, Error)]
pub enum BackupError {
    #[error("No save backup named {0:?}")]
    Unknown(String),
    #[error(transparent)]
    Io(#[from] io::Error),
}

pub fn backups_dir(user_dir: &Path) -> PathBuf {
    user_dir.join("savedata_backups")
}

/// `(YYYYMMDD-HHMMSS, n)` of `YYYYMMDD-HHMMSS[-n]`; any other name sorts by itself, before them.
fn backup_order(name: &str) -> (String, u64) {
    // Only ASCII digits and '-' can match, so byte-wise checks are exact and never split a
    // multibyte character; anything else keeps its own name as the key.
    let bytes = name.as_bytes();
    let digits = |part: Option<&[u8]>| part.is_some_and(|p| p.iter().all(u8::is_ascii_digit));
    let stamp_ok =
        bytes.len() >= 15 && digits(bytes.get(..8)) && bytes[8] == b'-' && digits(bytes.get(9..15));
    if stamp_ok {
        let stamp = name[..15].to_string();
        match &bytes[15..] {
            [] => return (stamp, 1),
            [b'-', n @ ..] if !n.is_empty() && n.iter().all(u8::is_ascii_digit) => {
                let number = std::str::from_utf8(n).ok().and_then(|t| t.parse().ok());
                return (stamp, number.unwrap_or(u64::MAX));
            }
            _ => {}
        }
    }
    (name.to_string(), 0)
}

/// Backup names, newest first.
pub fn list_backups(user_dir: &Path) -> Vec<String> {
    let Ok(entries) = fs::read_dir(backups_dir(user_dir)) else {
        return Vec::new();
    };
    let mut names: Vec<String> = entries
        .flatten()
        .filter(|e| e.path().is_dir())
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|name| !name.starts_with(PENDING))
        .collect();
    names.sort_by_key(|n| std::cmp::Reverse(backup_order(n)));
    names
}

pub(crate) fn has_saves(folder: &Path) -> bool {
    let Ok(entries) = fs::read_dir(folder) else {
        return false;
    };
    entries.flatten().any(|e| {
        let path = e.path();
        if e.file_type().is_ok_and(|t| t.is_dir()) {
            has_saves(&path)
        } else {
            path.is_file()
        }
    })
}

fn prune(user_dir: &Path, keep: usize) {
    for name in list_backups(user_dir).into_iter().skip(keep) {
        let _ = fs::remove_dir_all(backups_dir(user_dir).join(name));
    }
}

pub(crate) fn copy_tree(from: &Path, to: &Path) -> io::Result<()> {
    fs::create_dir(to)?;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let target = to.join(entry.file_name());
        if entry.path().is_dir() {
            copy_tree(&entry.path(), &target)?;
        } else {
            fs::copy(entry.path(), &target)?;
        }
    }
    Ok(())
}

/// Whether both folders hold the same files with the same bytes, links followed as `copy_tree` does.
fn same_tree(a: &Path, b: &Path) -> io::Result<bool> {
    let names = |folder: &Path| -> io::Result<BTreeSet<OsString>> {
        fs::read_dir(folder)?
            .map(|entry| Ok(entry?.file_name()))
            .collect()
    };
    let entries = names(a)?;
    if entries != names(b)? {
        return Ok(false);
    }
    for name in entries {
        let (a, b) = (a.join(&name), b.join(&name));
        let (a_meta, b_meta) = (fs::metadata(&a)?, fs::metadata(&b)?);
        let same = if a_meta.is_dir() && b_meta.is_dir() {
            same_tree(&a, &b)?
        } else {
            a_meta.is_file()
                && b_meta.is_file()
                && a_meta.len() == b_meta.len()
                && fs::read(&a)? == fs::read(&b)?
        };
        if !same {
            return Ok(false);
        }
    }
    Ok(true)
}

/// Renames a finished copy into place. On Windows an antivirus reading the new files holds the
/// folder for a moment.
fn publish(from: &Path, to: &Path) -> io::Result<()> {
    let mut result = fs::rename(from, to);
    for _ in 0..10 {
        if result.is_ok() || !cfg!(windows) {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
        result = fs::rename(from, to);
    }
    result
}

/// Copies savedata into a fresh, uniquely named folder without pruning. The folder gets its name
/// only once the copy is whole.
fn copy_backup(user_dir: &Path, now: Option<SystemTime>) -> io::Result<Option<PathBuf>> {
    let savedata = user_dir.join("savedata");
    if !has_saves(&savedata) {
        return Ok(None);
    }
    let root = backups_dir(user_dir);
    fs::create_dir_all(&root)?;
    let moment: DateTime<Local> = now.map_or_else(Local::now, DateTime::from);
    let base = moment.format(STAMP).to_string();
    // Pruning may have removed the unsuffixed folder or left gaps. Keep the sequence
    // increasing so a fresh backup cannot sort behind older ones.
    let mut n = 1;
    for entry in fs::read_dir(&root)?.flatten() {
        let (stamp, sequence) = backup_order(&entry.file_name().to_string_lossy());
        if stamp == base {
            n = n.max(sequence.saturating_add(1));
        }
    }
    let target = root.join(if n == 1 { base } else { format!("{base}-{n}") });
    let pending = tempfile::Builder::new().prefix(PENDING).tempdir_in(&root)?;
    let copy = pending.path().join("savedata");
    copy_tree(&savedata, &copy)?;
    publish(&copy, &target)?;
    Ok(Some(target))
}

/// Copies savedata; returns the new folder, or `None` when there is nothing to save or the newest
/// backup already holds the same saves (a start without a change must not push out an older one).
pub fn backup(user_dir: &Path, now: Option<SystemTime>) -> io::Result<Option<PathBuf>> {
    let _lock = super::save_restore::lock(user_dir)?;
    let root = backups_dir(user_dir);
    for entry in fs::read_dir(&root).into_iter().flatten().flatten() {
        if entry.file_name().to_string_lossy().starts_with(PENDING) {
            let _ = fs::remove_dir_all(entry.path());
        }
    }
    let newest = list_backups(user_dir)
        .into_iter()
        .find(|name| backup_order(name).1 > 0);
    // Files that cannot be compared are copied, as a change is.
    if newest.is_some_and(|name| {
        same_tree(&user_dir.join("savedata"), &root.join(name)).unwrap_or(false)
    }) {
        return Ok(None);
    }
    let made = copy_backup(user_dir, now)?;
    if made.is_some() {
        prune(user_dir, KEEP);
    }
    Ok(made)
}

/// Replaces savedata with backup `name`; returns the backup of the saves it replaced.
pub fn restore(
    user_dir: &Path,
    name: &str,
    now: Option<SystemTime>,
) -> Result<Option<PathBuf>, BackupError> {
    if name.is_empty() || !list_backups(user_dir).iter().any(|n| n == name) {
        return Err(BackupError::Unknown(name.to_string()));
    }
    // Keep the public automatic-backup API, with the same verified transaction as the UI.
    super::save_restore::restore(user_dir, user_dir, name, now).map_err(BackupError::Io)
}

#[cfg(test)]
mod tests {
    use super::*;
    use chrono::{Duration, Local, TimeZone};
    use std::fs;
    use std::path::Path;
    use std::time::SystemTime;

    struct Fixture {
        _temp: tempfile::TempDir,
        user: PathBuf,
        save: PathBuf,
        clock: chrono::DateTime<Local>,
    }

    fn write(path: &Path, text: &str) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, text).unwrap();
    }

    fn fixture() -> Fixture {
        let temp = tempfile::tempdir().unwrap();
        let user = temp.path().to_path_buf();
        let save = user.join("savedata/1/CUSA01623/AUTOSAVE/data.bin");
        let clock = Local.with_ymd_and_hms(2026, 10, 9, 18, 0, 0).unwrap();
        Fixture {
            _temp: temp,
            user,
            save,
            clock,
        }
    }

    impl Fixture {
        fn tick(&mut self) -> Option<SystemTime> {
            self.clock += Duration::minutes(1);
            Some(self.clock.into())
        }
        fn now(&self) -> Option<SystemTime> {
            Some(self.clock.into())
        }
        fn relative(&self) -> PathBuf {
            self.save
                .strip_prefix(self.user.join("savedata"))
                .unwrap()
                .to_path_buf()
        }
        fn names(&self) -> Vec<String> {
            list_backups(&self.user)
        }
    }

    fn name_of(path: &Path) -> String {
        path.file_name().unwrap().to_string_lossy().into_owned()
    }

    #[test]
    fn copies_savedata() {
        let mut f = fixture();
        write(&f.save, "v1");
        let at = f.tick();
        let made = backup(&f.user, at).unwrap().unwrap();
        assert_eq!(name_of(&made), "20261009-180100");
        assert_eq!(fs::read_to_string(made.join(f.relative())).unwrap(), "v1");
    }

    #[test]
    fn no_backup_without_saves() {
        let mut f = fixture();
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_none());
        fs::create_dir(f.user.join("savedata")).unwrap();
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_none());
        assert!(list_backups(&f.user).is_empty());
    }

    #[test]
    fn repeated_starts_never_push_out_an_older_good_backup() {
        let mut f = fixture();
        write(&f.save, "good");
        let at = f.tick();
        let good = backup(&f.user, at).unwrap().unwrap();
        // The same size as the good one: only the content tells them apart.
        write(&f.save, "evil");
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_some());
        for _ in 0..KEEP + 5 {
            let at = f.tick();
            assert!(backup(&f.user, at).unwrap().is_none());
        }
        assert_eq!(f.names().len(), 2);
        assert_eq!(fs::read_to_string(good.join(f.relative())).unwrap(), "good");
        // Back to older content, or one more file: a change from the newest backup, so a new one.
        write(&f.save, "good");
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_some());
        write(&f.save.with_file_name("extra.bin"), "x");
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_some());
        assert_eq!(f.names().len(), 4);
    }

    #[test]
    fn a_folder_the_player_named_is_not_taken_for_the_newest_backup() {
        let mut f = fixture();
        write(&f.save, "v");
        let at = f.tick();
        backup(&f.user, at).unwrap().unwrap();
        fs::create_dir(backups_dir(&f.user).join("my own copy")).unwrap();
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_none());
    }

    #[test]
    fn a_copy_that_fails_midway_leaves_no_backup() {
        let mut f = fixture();
        write(&f.save, "v1");
        let at = f.tick();
        let made = backup(&f.user, at).unwrap().unwrap();
        write(&f.save, "v2");
        let blocked = f.save.with_file_name("zz.bin");
        // Another program keeps this save to itself, so its copy fails.
        #[cfg(windows)]
        let _held = {
            use std::os::windows::fs::OpenOptionsExt;
            fs::OpenOptions::new()
                .write(true)
                .create(true)
                .truncate(true)
                .share_mode(0)
                .open(&blocked)
                .unwrap()
        };
        #[cfg(unix)]
        std::os::unix::fs::symlink("missing", &blocked).unwrap();
        let at = f.tick();
        assert!(backup(&f.user, at).is_err());
        assert_eq!(f.names(), [name_of(&made)]);
        assert_eq!(fs::read_dir(backups_dir(&f.user)).unwrap().count(), 1);
    }

    #[test]
    fn a_copy_cut_by_a_crash_is_hidden_then_removed() {
        let mut f = fixture();
        write(&f.save, "v1");
        let at = f.tick();
        let made = name_of(&backup(&f.user, at).unwrap().unwrap());
        let root = backups_dir(&f.user);
        let cut = root.join(".pending-abc123");
        write(&cut.join("savedata/1/CUSA01623/AUTOSAVE/data.bin"), "v");
        write(&root.join(".mine/note"), "keep");
        assert!(!f.names().contains(&".pending-abc123".to_string()));
        assert!(f.names().contains(&made));
        assert!(super::super::save_restore::list(&f.user, &f.user)
            .iter()
            .all(|s| s.key == made));
        let at = f.tick();
        assert!(matches!(
            restore(&f.user, ".pending-abc123", at),
            Err(BackupError::Unknown(_))
        ));
        // Even a start that needs no new backup cleans up, and only what carries our name.
        let at = f.tick();
        assert!(backup(&f.user, at).unwrap().is_none());
        assert!(!cut.exists());
        assert!(root.join(".mine/note").is_file());
        assert!(root.join(&made).is_dir());
    }

    #[test]
    fn same_second_gets_unique_name() {
        let f = fixture();
        write(&f.save, "v1");
        let first = backup(&f.user, f.now()).unwrap().unwrap();
        write(&f.save, "v2");
        let second = backup(&f.user, f.now()).unwrap().unwrap();
        assert_ne!(first, second);
        assert_eq!(f.names().len(), 2);
    }

    #[test]
    fn same_second_backups_sort_by_creation_sequence() {
        let f = fixture();
        write(&f.save, "v1");
        let made: Vec<String> = (0..12)
            .map(|_| name_of(&copy_backup(&f.user, f.now()).unwrap().unwrap()))
            .collect();
        let mut newest_first = made.clone();
        newest_first.reverse();
        assert_eq!(f.names(), newest_first);
    }

    #[test]
    fn same_second_retention_keeps_latest_contents_and_unique_names() {
        let f = fixture();
        let mut made = Vec::new();
        for index in 0..14 {
            write(&f.save, &format!("version {index}"));
            let path = backup(&f.user, f.now()).unwrap().unwrap();
            assert!(
                path.is_dir(),
                "the backup just created must survive pruning"
            );
            made.push(path);
        }
        let unique: std::collections::HashSet<_> = made.iter().collect();
        assert_eq!(unique.len(), made.len());
        let expected: Vec<&PathBuf> = made[made.len() - KEEP..].iter().rev().collect();
        let names: Vec<String> = expected.iter().map(|p| name_of(p)).collect();
        assert_eq!(f.names(), names);
        let relative = f.relative();
        let contents: Vec<String> = expected
            .iter()
            .map(|p| fs::read_to_string(p.join(&relative)).unwrap())
            .collect();
        let want: Vec<String> = (4..14).rev().map(|i| format!("version {i}")).collect();
        assert_eq!(contents, want);
    }

    #[test]
    fn keeps_newest_ten() {
        let mut f = fixture();
        let made: Vec<PathBuf> = (0..12)
            .map(|n| {
                write(&f.save, &format!("v{n}"));
                let at = f.tick();
                backup(&f.user, at).unwrap().unwrap()
            })
            .collect();
        let kept = f.names();
        assert_eq!(kept.len(), KEEP);
        assert_eq!(kept[0], name_of(&made[11]));
        assert!(!made[0].exists());
        assert!(!made[1].exists());
    }

    #[test]
    fn same_second_restore_keeps_the_safety_backup() {
        let f = fixture();
        for index in 0..12 {
            write(&f.save, &format!("version {index}"));
            backup(&f.user, f.now()).unwrap();
        }
        let oldest = f.names().pop().unwrap();
        write(&f.save, "current progress");
        let safety = restore(&f.user, &oldest, f.now()).unwrap().unwrap();
        assert_eq!(fs::read_to_string(&f.save).unwrap(), "version 2");
        assert_eq!(
            fs::read_to_string(safety.join(f.relative())).unwrap(),
            "current progress"
        );
        assert!(safety.starts_with(f.user.join("save-restore-safety")));
        assert!(backups_dir(&f.user).join(&oldest).exists());
        assert_eq!(f.names().len(), KEEP);
    }

    #[test]
    fn restore_backs_up_current_first() {
        let mut f = fixture();
        write(&f.save, "old");
        let at = f.tick();
        let old = backup(&f.user, at).unwrap().unwrap();
        write(&f.save, "new");
        write(&f.save.parent().unwrap().join("extra.bin"), "x");
        let at = f.tick();
        let safety = restore(&f.user, &name_of(&old), at).unwrap().unwrap();
        assert_eq!(fs::read_to_string(&f.save).unwrap(), "old");
        assert!(!f.save.parent().unwrap().join("extra.bin").exists());
        assert_eq!(
            fs::read_to_string(safety.join(f.relative())).unwrap(),
            "new"
        );
    }

    #[test]
    fn restore_oldest_when_full() {
        let mut f = fixture();
        write(&f.save, "oldest");
        let at = f.tick();
        let oldest = backup(&f.user, at).unwrap().unwrap();
        for n in 0..KEEP - 1 {
            write(&f.save, &format!("later {n}"));
            let at = f.tick();
            backup(&f.user, at).unwrap();
        }
        let at = f.tick();
        restore(&f.user, &name_of(&oldest), at).unwrap();
        assert_eq!(fs::read_to_string(&f.save).unwrap(), "oldest");
        assert_eq!(f.names().len(), KEEP);
    }

    #[test]
    fn restore_rejects_unknown_or_unsafe_names() {
        let mut f = fixture();
        write(&f.save, "v");
        for name in ["missing", "..", "../savedata", ""] {
            let at = f.tick();
            assert!(matches!(
                restore(&f.user, name, at),
                Err(BackupError::Unknown(_))
            ));
        }
        assert_eq!(fs::read_to_string(&f.save).unwrap(), "v");
    }

    #[test]
    fn multibyte_folder_names_do_not_panic_and_are_not_timestamps() {
        let f = fixture();
        write(&f.save, "v");
        let root = backups_dir(&f.user);
        let odd = [
            "abc\u{421}\u{43e}\u{445}\u{440}\u{430}\u{43d}\u{435}\u{43d}\u{438}\u{435}",
            "aaaaaaa\u{1F600}bbbb",
            "aaaaaaa\u{e9}bbbbbbbb",
        ];
        for name in odd {
            assert!(name.len() >= 15);
            fs::create_dir_all(root.join(name)).unwrap();
            assert_eq!(backup_order(name), (name.to_string(), 0));
        }
        let made = backup(&f.user, f.now()).unwrap().unwrap();
        let names = f.names();
        // Odd names sort by themselves, as in the Python; only their presence is the contract.
        assert!(names.contains(&name_of(&made)));
        for name in odd {
            assert!(names.iter().any(|n| n == name));
        }
    }

    #[test]
    fn a_maximal_sequence_suffix_does_not_overflow() {
        let f = fixture();
        write(&f.save, "v");
        let huge = "20261009-180000-18446744073709551615";
        fs::create_dir_all(backups_dir(&f.user).join(huge)).unwrap();
        assert_eq!(backup_order(huge).1, u64::MAX);
        // The name cannot be incremented: it may fail or pick a name, but never panic.
        let _ = backup(&f.user, f.now());
    }
}
