// SheepShaver prefs parser with round-trip comment and unknown-key preservation.
//
// SheepShaver's Unix/macOS prefs backend (`SheepShaver/src/Unix/prefs_unix.cpp`)
// does not rewrite the prefs file on emulator exit, and when `SavePrefs()` runs
// (only on first-run missing-file initialization or legacy prefs-editor calls) it
// calls `SavePrefsToStreamMerging()` (`SheepShaver/src/prefs.cpp`), which preserves
// `#`/`;` comments, blank lines, and unknown keys. (Only the unused Windows backend
// calls `SavePrefsToStream()`.)

use serde::{Deserialize, Serialize};
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};

static PREFS_TMP_SEQ: AtomicU64 = AtomicU64::new(0);

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PrefEntry {
    pub key: String,
    pub value: String,
    pub comment: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PrefsFile {
    pub entries: Vec<PrefEntry>,
    trailing_comments: Vec<String>,
}

impl PrefsFile {
    // Test-only since save_vm_prefs was removed (#814): that command was its sole production
    // caller and had no caller of its own. Kept because test_from_entries covers the
    // entries-without-comments construction path that parse() cannot produce.
    #[cfg(test)]
    pub fn from_entries(entries: Vec<PrefEntry>) -> Self {
        PrefsFile {
            entries,
            trailing_comments: Vec::new(),
        }
    }

    pub fn parse(content: &str) -> Self {
        let mut entries = Vec::new();
        let mut pending_comment: Option<String> = None;
        let mut trailing_comments = Vec::new();

        for line in content.lines() {
            let trimmed = line.trim();

            if trimmed.is_empty() {
                if let Some(ref mut c) = pending_comment {
                    c.push('\n');
                } else {
                    pending_comment = Some(String::new());
                }
                continue;
            }

            if trimmed.starts_with('#') || trimmed.starts_with(';') {
                if let Some(ref mut c) = pending_comment {
                    c.push('\n');
                    c.push_str(trimmed);
                } else {
                    pending_comment = Some(trimmed.to_string());
                }
                continue;
            }

            let (key, value) = if let Some(pos) = trimmed.find(|c: char| c.is_whitespace()) {
                (
                    trimmed[..pos].to_string(),
                    trimmed[pos..].trim().to_string(),
                )
            } else {
                (trimmed.to_string(), String::new())
            };

            entries.push(PrefEntry {
                key,
                value,
                comment: pending_comment.take(),
            });
        }

        if let Some(c) = pending_comment {
            trailing_comments.push(c);
        }

        PrefsFile {
            entries,
            trailing_comments,
        }
    }

    pub fn serialize(&self) -> String {
        let mut out = String::new();

        for entry in &self.entries {
            if let Some(ref comment) = entry.comment {
                if !comment.is_empty() {
                    out.push_str(comment);
                    out.push('\n');
                } else {
                    out.push('\n');
                }
            }
            out.push_str(&entry.key);
            if !entry.value.is_empty() {
                out.push(' ');
                out.push_str(&entry.value);
            }
            out.push('\n');
        }

        for comment in &self.trailing_comments {
            out.push_str(comment);
            out.push('\n');
        }

        out
    }

    pub fn get(&self, key: &str) -> Option<&str> {
        self.entries
            .iter()
            .find(|e| e.key == key)
            .map(|e| e.value.as_str())
    }

    pub fn get_all(&self, key: &str) -> Vec<&str> {
        self.entries
            .iter()
            .filter(|e| e.key == key)
            .map(|e| e.value.as_str())
            .collect()
    }

    pub fn set(&mut self, key: &str, value: &str) {
        if let Some(entry) = self.entries.iter_mut().find(|e| e.key == key) {
            entry.value = value.to_string();
        } else {
            self.entries.push(PrefEntry {
                key: key.to_string(),
                value: value.to_string(),
                comment: None,
            });
        }
    }

    pub fn remove(&mut self, key: &str) {
        self.entries.retain(|entry| entry.key != key);
    }

    pub fn get_int(&self, key: &str) -> Option<i64> {
        let val = self.get(key)?;
        parse_size_value(val)
    }

    pub fn add(&mut self, key: &str, value: &str) {
        self.entries.push(PrefEntry {
            key: key.to_string(),
            value: value.to_string(),
            comment: None,
        });
    }

    #[allow(dead_code)] // needed for multi-value pref editing (e.g. replacing all disk entries); tested, not yet wired to a command
    pub fn remove_all(&mut self, key: &str) {
        self.entries.retain(|e| e.key != key);
    }

    #[allow(dead_code)] // used in tests; will be needed when settings UI reads bool prefs directly
    pub fn get_bool(&self, key: &str) -> Option<bool> {
        let val = self.get(key)?;
        match val.to_lowercase().as_str() {
            "true" | "1" | "yes" => Some(true),
            "false" | "0" | "no" => Some(false),
            _ => None,
        }
    }
}

fn parse_size_value(s: &str) -> Option<i64> {
    let s = s.trim();
    if s.is_empty() {
        return None;
    }

    let (num_str, multiplier) = match s.chars().last() {
        Some('K') | Some('k') => (&s[..s.len() - 1], 1024i64),
        Some('M') | Some('m') => (&s[..s.len() - 1], 1024 * 1024),
        Some('G') | Some('g') => (&s[..s.len() - 1], 1024 * 1024 * 1024),
        _ => (s, 1i64),
    };

    num_str.trim().parse::<i64>().ok()?.checked_mul(multiplier)
}

pub fn load_prefs(path: &Path) -> Result<PrefsFile, String> {
    let content = fs::read_to_string(path).map_err(|e| format!("Cannot read prefs: {}", e))?;
    Ok(PrefsFile::parse(&content))
}

pub fn save_prefs(path: &Path, prefs: &PrefsFile) -> Result<(), String> {
    match fs::symlink_metadata(path) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.file_type().is_file() {
                return Err(format!(
                    "Refusing to write prefs to non-regular path: {}",
                    path.display()
                ));
            }
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => return Err(format!("Cannot inspect prefs path: {}", e)),
    }

    let parent = path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    let parent_meta = fs::symlink_metadata(parent)
        .map_err(|e| format!("Cannot inspect prefs directory: {}", e))?;
    if parent_meta.file_type().is_symlink() || !parent_meta.is_dir() {
        return Err(format!(
            "Refusing to write prefs inside non-directory or symlink parent: {}",
            parent.display()
        ));
    }

    let content = prefs.serialize();
    let seq = PREFS_TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp = parent.join(format!(".prefs.tmp.{}.{}", std::process::id(), seq));

    let mut opts = OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }

    let mut f = opts
        .open(&tmp)
        .map_err(|e| format!("Cannot stage prefs: {}", e))?;
    if let Err(e) = f.write_all(content.as_bytes()).and_then(|_| f.sync_all()) {
        drop(f);
        let _ = fs::remove_file(&tmp);
        return Err(format!("Write failed: {}", e));
    }
    drop(f);

    // Recheck target right before rename so a concurrent swap to a symlink/dir is rejected.
    match fs::symlink_metadata(path) {
        Ok(meta) if meta.file_type().is_symlink() || !meta.file_type().is_file() => {
            let _ = fs::remove_file(&tmp);
            return Err(format!(
                "Refusing to overwrite non-regular prefs path: {}",
                path.display()
            ));
        }
        Ok(_) => {}
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => {
            let _ = fs::remove_file(&tmp);
            return Err(format!("Cannot verify prefs path: {}", e));
        }
    }

    if let Err(e) = fs::rename(&tmp, path) {
        let _ = fs::remove_file(&tmp);
        return Err(format!("Cannot commit prefs: {}", e));
    }

    #[cfg(unix)]
    {
        use std::ffi::CString;
        if let Ok(c_parent) = CString::new(parent.as_os_str().as_encoded_bytes()) {
            let fd = unsafe {
                libc::open(
                    c_parent.as_ptr(),
                    libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
                )
            };
            if fd >= 0 {
                unsafe {
                    let _ = libc::fsync(fd);
                    libc::close(fd);
                }
            }
        }
    }

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_round_trip() {
        let input = "# ROM and disk\nrom /path/to/rom\nramsize 256M\n\n# Hardware\nscreen win/800/600\nnosound true\n";
        let prefs = PrefsFile::parse(input);
        assert_eq!(prefs.get("rom"), Some("/path/to/rom"));
        assert_eq!(prefs.get("ramsize"), Some("256M"));
        assert_eq!(prefs.get_int("ramsize"), Some(256 * 1024 * 1024));
        assert_eq!(prefs.get_bool("nosound"), Some(true));

        let output = prefs.serialize();
        assert!(output.contains("# ROM and disk"));
        assert!(output.contains("rom /path/to/rom"));
        assert!(output.contains("ramsize 256M"));
    }

    #[test]
    fn test_multi_value() {
        let input = "disk /path/one.dsk\ndisk /path/two.dsk\ncdrom /path/cd.iso\n";
        let prefs = PrefsFile::parse(input);
        let disks = prefs.get_all("disk");
        assert_eq!(disks.len(), 2);
        assert_eq!(disks[0], "/path/one.dsk");
        assert_eq!(disks[1], "/path/two.dsk");
    }

    #[test]
    fn test_size_parsing() {
        assert_eq!(parse_size_value("256M"), Some(268435456));
        assert_eq!(parse_size_value("1G"), Some(1073741824));
        assert_eq!(parse_size_value("512K"), Some(524288));
        assert_eq!(parse_size_value("1024"), Some(1024));
    }

    #[test]
    fn test_set_existing_key() {
        let input = "rom /old/path\nramsize 128M\n";
        let mut prefs = PrefsFile::parse(input);
        prefs.set("rom", "/new/path");
        assert_eq!(prefs.get("rom"), Some("/new/path"));
        let output = prefs.serialize();
        assert!(output.contains("rom /new/path"));
        assert!(!output.contains("/old/path"));
    }

    #[test]
    fn test_set_new_key() {
        let input = "rom /path\n";
        let mut prefs = PrefsFile::parse(input);
        prefs.set("nosound", "true");
        assert_eq!(prefs.get("nosound"), Some("true"));
        let output = prefs.serialize();
        assert!(output.contains("nosound true"));
    }

    #[test]
    fn test_bool_parsing() {
        let input = "nosound true\nnocdrom false\nignoresegv 1\nignoreillegal 0\n";
        let prefs = PrefsFile::parse(input);
        assert_eq!(prefs.get_bool("nosound"), Some(true));
        assert_eq!(prefs.get_bool("nocdrom"), Some(false));
        assert_eq!(prefs.get_bool("ignoresegv"), Some(true));
        assert_eq!(prefs.get_bool("ignoreillegal"), Some(false));
    }

    #[test]
    fn test_comment_preservation() {
        let input = "# Boot config\nrom /path/to/rom\n\n# Hardware\nramsize 256M\n";
        let prefs = PrefsFile::parse(input);
        let output = prefs.serialize();
        assert!(output.contains("# Boot config"));
        assert!(output.contains("# Hardware"));
    }

    #[test]
    fn test_from_entries() {
        let entries = vec![
            PrefEntry {
                key: "rom".to_string(),
                value: "/test/rom".to_string(),
                comment: None,
            },
            PrefEntry {
                key: "ramsize".to_string(),
                value: "512M".to_string(),
                comment: Some("# Memory".to_string()),
            },
        ];
        let pf = PrefsFile::from_entries(entries);
        assert_eq!(pf.get("rom"), Some("/test/rom"));
        assert_eq!(pf.get_int("ramsize"), Some(512 * 1024 * 1024));
    }

    #[test]
    fn remove_deletes_every_repeated_preference() {
        let mut prefs = PrefsFile::parse("extfs /tmp/one\nextfs /tmp/two\nframeskip 2\n");
        prefs.remove("extfs");
        assert!(prefs.get_all("extfs").is_empty());
        assert_eq!(prefs.get("frameskip"), Some("2"));
    }

    #[test]
    fn test_empty_input() {
        let prefs = PrefsFile::parse("");
        assert!(prefs.entries.is_empty());
        assert_eq!(prefs.serialize(), "");
    }

    #[test]
    fn test_sheepshaver_prefs_format() {
        let input = r#"# ROM and disk
rom /Users/Shared/macemu/1998-07-21 - Mac OS ROM 1.1.rom
disk /Users/Shared/macemu/macos86_fresh.dsk
extfs false

# Hardware
ramsize 256M
jitcachesize 256M
screen win/800/600
nosound true

# Boot
bootdriver 0
nocdrom true
"#;
        let prefs = PrefsFile::parse(input);
        assert_eq!(
            prefs.get("rom"),
            Some("/Users/Shared/macemu/1998-07-21 - Mac OS ROM 1.1.rom")
        );
        assert_eq!(
            prefs.get("disk"),
            Some("/Users/Shared/macemu/macos86_fresh.dsk")
        );
        assert_eq!(prefs.get("extfs"), Some("false"));
        assert_eq!(prefs.get_int("ramsize"), Some(268435456));
        assert_eq!(prefs.get_int("jitcachesize"), Some(268435456));
        assert_eq!(prefs.get("screen"), Some("win/800/600"));
        assert_eq!(prefs.get_bool("nosound"), Some(true));
        assert_eq!(prefs.get_int("bootdriver"), Some(0));
        assert_eq!(prefs.get_bool("nocdrom"), Some(true));

        let output = prefs.serialize();
        assert!(output.contains("# ROM and disk"));
        assert!(output.contains("# Hardware"));
        assert!(output.contains("# Boot"));
    }

    #[test]
    fn save_prefs_writes_atomically_0600_and_rejects_symlinks_and_dirs() {
        let base = std::env::temp_dir().join(format!("ss-prefs-atomic-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        fs::create_dir_all(&base).unwrap();

        let prefs_path = base.join("prefs");
        let mut pf = PrefsFile::parse("ramsize 256M\n");
        save_prefs(&prefs_path, &pf).expect("initial save_prefs");
        assert_eq!(load_prefs(&prefs_path).unwrap().get("ramsize"), Some("256M"));

        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = fs::metadata(&prefs_path).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
        }

        // Atomic overwrite updates content cleanly and leaves no .prefs.tmp.* files behind.
        pf.set("ramsize", "512M");
        save_prefs(&prefs_path, &pf).expect("overwrite save_prefs");
        assert_eq!(load_prefs(&prefs_path).unwrap().get("ramsize"), Some("512M"));
        let leftovers: Vec<_> = fs::read_dir(&base)
            .unwrap()
            .filter_map(|e| e.ok())
            .filter(|e| e.file_name().to_string_lossy().starts_with(".prefs.tmp."))
            .collect();
        assert!(leftovers.is_empty(), "temp files must be cleaned up");

        // Reject directory target.
        let dir_target = base.join("prefs_dir");
        fs::create_dir_all(&dir_target).unwrap();
        assert!(save_prefs(&dir_target, &pf).is_err());

        #[cfg(unix)]
        {
            // Reject symlink target without modifying its target file.
            let victim = base.join("victim");
            fs::write(&victim, b"original").unwrap();
            let link_target = base.join("prefs_link");
            std::os::unix::fs::symlink(&victim, &link_target).unwrap();
            assert!(save_prefs(&link_target, &pf).is_err());
            assert_eq!(fs::read(&victim).unwrap(), b"original");

            // Reject symlinked leaf parent directory.
            let real_dir = base.join("real_dir");
            fs::create_dir_all(&real_dir).unwrap();
            let link_dir = base.join("link_dir");
            std::os::unix::fs::symlink(&real_dir, &link_dir).unwrap();
            assert!(save_prefs(&link_dir.join("prefs"), &pf).is_err());
            assert!(!real_dir.join("prefs").exists());
        }

        let _ = fs::remove_dir_all(&base);
    }
}
