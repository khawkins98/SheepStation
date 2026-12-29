//! Saves pictures of a Mac's screen where the user will look for them.
//!
//! The Screenshot button used to refresh only the small picture in the Mac list, so nobody could
//! find the result. Like prints (`Documents/SheepStation Prints`), pictures get one fixed folder
//! the app can name in its message.

use std::io::{self, Write};
use std::path::{Path, PathBuf};

/// Shown to the user too: keep it in step with the message in `library-actions.ts`.
pub const FOLDER_NAME: &str = "SheepStation Screenshots";

/// `~/Pictures/SheepStation Screenshots`, or None when there is no home folder.
pub fn default_dir() -> Option<PathBuf> {
    Some(dirs::picture_dir()?.join(FOLDER_NAME))
}

/// Local time in the form macOS uses for its own screenshots. No colon: Finder shows it as `/`.
pub fn local_stamp() -> String {
    // SAFETY: `tm` is plain data that localtime_r fills; both pointers are valid for the call.
    let tm = unsafe {
        let now = libc::time(std::ptr::null_mut());
        let mut tm: libc::tm = std::mem::zeroed();
        libc::localtime_r(&now, &mut tm);
        tm
    };
    format!(
        "{:04}-{:02}-{:02} at {:02}.{:02}.{:02}",
        tm.tm_year + 1900,
        tm.tm_mon + 1,
        tm.tm_mday,
        tm.tm_hour,
        tm.tm_min,
        tm.tm_sec
    )
}

/// A Mac's name as the start of a file name: no separators, hidden files or over-long names.
fn file_stem(mac_name: &str) -> String {
    let clean: String = mac_name
        .chars()
        .map(|c| if c.is_control() || matches!(c, '/' | ':' | '\\') { '-' } else { c })
        .take(60)
        .collect();
    let clean = clean.trim_start_matches(|c: char| c == '.' || c.is_whitespace()).trim_end();
    if clean.is_empty() { "Mac".into() } else { clean.into() }
}

/// Write `png` as a new file in `dir`, creating the folder. Never replaces a file: two pictures in
/// one second get numbered names.
pub fn save(dir: &Path, mac_name: &str, stamp: &str, png: &[u8]) -> Result<PathBuf, String> {
    let failed = |e: io::Error| format!("Could not save in {}: {e}", dir.display());
    std::fs::create_dir_all(dir).map_err(failed)?;
    let stem = file_stem(mac_name);
    for n in 1..=99 {
        let suffix = if n == 1 { String::new() } else { format!(" {n}") };
        let path = dir.join(format!("{stem} {stamp}{suffix}.png"));
        let mut file = match std::fs::File::options().write(true).create_new(true).open(&path) {
            Ok(file) => file,
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(failed(e)),
        };
        if let Err(e) = file.write_all(png) {
            drop(file);
            let _ = std::fs::remove_file(&path);
            return Err(failed(e));
        }
        return Ok(path);
    }
    Err(failed(io::ErrorKind::AlreadyExists.into()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pictures_are_new_files_named_after_the_mac() {
        let dir = std::env::temp_dir().join(format!("ss-shots-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let save = |name: &str, png: &[u8]| {
            save(&dir, name, "2026-12-29 at 06.33.12", png).unwrap()
        };
        let first = save("My Mac", b"one");
        let second = save("My Mac", b"two");
        assert_eq!(first, dir.join("My Mac 2026-12-29 at 06.33.12.png"));
        assert_eq!(second, dir.join("My Mac 2026-12-29 at 06.33.12 2.png"));
        assert_eq!(std::fs::read(&first).unwrap(), b"one");

        // A name typed by the user must stay one visible file inside the folder.
        for name in ["../../etc/x", ".hidden", ". .work", "a:b\n", "  ", &"é".repeat(300)] {
            let path = save(name, b"png");
            assert_eq!(path.parent(), Some(dir.as_path()), "{name:?}");
            assert!(!path.file_name().unwrap().to_str().unwrap().starts_with('.'), "{name:?}");
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_stamp_is_a_plain_local_date_and_time() {
        let stamp = local_stamp();
        assert_eq!(stamp.len(), "2026-12-29 at 06.33.12".len(), "{stamp}");
        assert!(stamp.starts_with("20") && !stamp.contains([':', '/']), "{stamp}");
    }
}
