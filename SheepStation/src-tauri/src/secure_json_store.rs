//! Shared secure JSON file helpers for host-owned configuration and policy stores.
//!
//! Enforces absolute paths, non-symlinked parent directories and nearest
//! existing ancestors, `0700` directory creation, `O_NOFOLLOW | O_CLOEXEC` opens,
//! `fstat` ownership/permission/size checks, bounded reads, and atomic `0600`
//! temp-file replacement with file and parent-directory `fsync`.

use std::fs::{self, DirBuilder, OpenOptions};
use std::io::{Read, Write};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt, PermissionsExt};
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};

static TMP_SEQ: AtomicU64 = AtomicU64::new(0);

/// Run `f` under a per-store mutation mutex so concurrent read-modify-write
/// updates never clobber one another.
pub fn with_lock<T>(
    lock: &'static OnceLock<Mutex<()>>,
    label: &str,
    f: impl FnOnce() -> Result<T, String>,
) -> Result<T, String> {
    let mutex = lock.get_or_init(|| Mutex::new(()));
    let _guard = mutex
        .lock()
        .map_err(|_| format!("{label} mutation lock poisoned"))?;
    f()
}

/// Verify `path` is absolute and its parent directory exists (creating missing
/// directories with `0700` mode) without traversing a symlinked parent or
/// nearest existing ancestor.
pub fn ensure_safe_parent_dir<'a>(path: &'a Path, label: &str) -> Result<&'a Path, String> {
    if path.as_os_str().is_empty() || !path.is_absolute() {
        return Err(format!("{label} path must be an absolute path"));
    }
    let parent = path
        .parent()
        .ok_or_else(|| format!("{label} path has no parent directory"))?;
    if parent.as_os_str().is_empty() {
        return Err(format!("{label} parent directory is empty"));
    }

    // Refuse symlinked parent directory; do not walk OS root symlinks like macOS /var -> /private/var.
    match fs::symlink_metadata(parent) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return Err(format!("{label} parent directory must not be a symlink"));
            }
            if !meta.file_type().is_dir() {
                return Err(format!("{label} parent path is not a directory"));
            }
        }
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => {
            let mut cur = parent;
            while !cur.exists() && fs::symlink_metadata(cur).is_err() {
                match cur.parent() {
                    Some(p) if !p.as_os_str().is_empty() => cur = p,
                    _ => break,
                }
            }
            if let Ok(meta) = fs::symlink_metadata(cur) {
                if meta.file_type().is_symlink() {
                    return Err(format!("{label} ancestor directory must not be a symlink"));
                }
                if !meta.file_type().is_dir() {
                    return Err(format!("{label} ancestor path is not a directory"));
                }
            }
            DirBuilder::new()
                .recursive(true)
                .mode(0o700)
                .create(parent)
                .map_err(|e| format!("failed to create {label} directory: {e}"))?;
            let meta = fs::symlink_metadata(parent)
                .map_err(|e| format!("failed to inspect {label} directory: {e}"))?;
            if meta.file_type().is_symlink() || !meta.file_type().is_dir() {
                return Err(format!("{label} parent directory is unsafe"));
            }
        }
        Err(err) => {
            return Err(format!("failed to inspect {label} directory: {err}"));
        }
    }
    Ok(parent)
}

/// Inspect `path` via `symlink_metadata`, refusing symlinks and non-regular
/// files. Returns `Ok(true)` if present and regular, `Ok(false)` if absent.
pub fn check_target_not_symlink(path: &Path, label: &str) -> Result<bool, String> {
    match fs::symlink_metadata(path) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return Err(format!("{label} path must not be a symlink"));
            }
            if !meta.file_type().is_file() {
                return Err(format!("{label} path must be a regular file"));
            }
            Ok(true)
        }
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => Ok(false),
        Err(err) => Err(format!("failed to inspect {label}: {err}")),
    }
}

/// Read a host-owned JSON file strictly: absolute path, non-symlinked parent
/// and target, `O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK`, `fstat` regular file /
/// owner (`euid` or root) / non-group-or-world-writable / size bound, and
/// bounded read. Returns `Ok(None)` when the file does not exist.
pub fn read_secure_json_string(
    path: &Path,
    max_bytes: u64,
    label: &str,
) -> Result<Option<String>, String> {
    if !path.is_absolute() {
        return Err(format!("{label} path must be an absolute path"));
    }
    if let Some(parent) = path.parent() {
        if let Ok(meta) = fs::symlink_metadata(parent) {
            if meta.file_type().is_symlink() {
                return Err(format!("{label} parent directory must not be a symlink"));
            }
            if !meta.file_type().is_dir() {
                return Err(format!("{label} parent path is not a directory"));
            }
        }
    }
    if !check_target_not_symlink(path, label)? {
        return Ok(None);
    }

    let mut file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK)
        .open(path)
        .map_err(|e| format!("failed to open {label}: {e}"))?;
    let meta = file
        .metadata()
        .map_err(|e| format!("failed to stat {label}: {e}"))?;
    if !meta.file_type().is_file() {
        return Err(format!("{label} is not a regular file"));
    }
    let euid = unsafe { libc::geteuid() };
    if meta.uid() != euid && meta.uid() != 0 {
        return Err(format!("{label} must be owned by the current user or root"));
    }
    if (meta.mode() & 0o022) != 0 {
        return Err(format!("{label} must not be group- or world-writable"));
    }
    if meta.len() > max_bytes {
        return Err(format!("{label} exceeds maximum allowed size"));
    }

    let mut content = String::new();
    std::io::Read::by_ref(&mut file)
        .take(max_bytes + 1)
        .read_to_string(&mut content)
        .map_err(|e| format!("failed to read {label}: {e}"))?;
    if content.len() as u64 > max_bytes {
        return Err(format!("{label} grew past maximum allowed size"));
    }

    Ok(Some(content))
}

/// Atomically write `bytes` to `path` via a unique same-directory `0600` temp
/// file (`create_new`, `O_NOFOLLOW | O_CLOEXEC`, `sync_all`, atomic `rename`,
/// and parent directory `sync_all` with `O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC`).
pub fn write_secure_json_atomic(
    path: &Path,
    tmp_prefix: &str,
    bytes: &[u8],
    max_bytes: u64,
    label: &str,
) -> Result<(), String> {
    if bytes.len() as u64 > max_bytes {
        return Err(format!("serialized {label} exceeds maximum allowed size"));
    }
    let parent = ensure_safe_parent_dir(path, label)?;
    let _ = check_target_not_symlink(path, label)?;

    let seq = TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp_name = format!(".{tmp_prefix}.tmp.{}.{}", std::process::id(), seq);
    let tmp_path = parent.join(tmp_name);

    let mut tmp_file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(&tmp_path)
        .map_err(|e| format!("failed to create temporary {label} file: {e}"))?;

    let write_res = (|| -> Result<(), String> {
        tmp_file
            .write_all(bytes)
            .map_err(|e| format!("failed to write temporary {label} file: {e}"))?;
        tmp_file
            .set_permissions(fs::Permissions::from_mode(0o600))
            .map_err(|e| format!("failed to set permissions on temporary {label} file: {e}"))?;
        tmp_file
            .sync_all()
            .map_err(|e| format!("failed to sync temporary {label} file: {e}"))?;
        Ok(())
    })();
    drop(tmp_file);
    if let Err(err) = write_res {
        let _ = fs::remove_file(&tmp_path);
        return Err(err);
    }

    if let Err(err) = fs::rename(&tmp_path, path) {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("failed to replace {label} atomically: {err}"));
    }

    if let Ok(dir_file) = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(parent)
    {
        let _ = dir_file.sync_all();
    }

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;
    use std::path::PathBuf;

    fn make_temp_dir(label: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "sheepstation-secure-json-test-{label}-{}-{}",
            std::process::id(),
            TMP_SEQ.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn rejects_relative_paths_and_missing_returns_none() {
        assert!(read_secure_json_string(Path::new("rel.json"), 1024, "test store").is_err());
        assert!(
            write_secure_json_atomic(Path::new("rel.json"), "t", b"{}", 1024, "test store")
                .is_err()
        );
        let dir = make_temp_dir("missing");
        let path = dir.join("absent.json");
        assert_eq!(
            read_secure_json_string(&path, 1024, "test store").unwrap(),
            None
        );
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn creates_0700_dir_writes_0600_file_and_reads_back() {
        let dir = make_temp_dir("roundtrip");
        let nested = dir.join("a").join("b").join("store.json");
        write_secure_json_atomic(&nested, "store", b"{\"ok\":true}\n", 1024, "test store")
            .unwrap();
        let dir_mode = fs::metadata(dir.join("a").join("b"))
            .unwrap()
            .permissions()
            .mode()
            & 0o777;
        assert_eq!(dir_mode, 0o700);
        let file_mode = fs::metadata(&nested).unwrap().permissions().mode() & 0o777;
        assert_eq!(file_mode, 0o600);
        assert_eq!(
            read_secure_json_string(&nested, 1024, "test store").unwrap(),
            Some("{\"ok\":true}\n".to_string())
        );
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn refuses_symlinks_group_writable_and_oversized_files() {
        let dir = make_temp_dir("guards");
        let real = dir.join("real.json");
        fs::write(&real, "{}").unwrap();
        let link = dir.join("link.json");
        symlink(&real, &link).unwrap();
        assert!(read_secure_json_string(&link, 1024, "test store").is_err());
        assert!(write_secure_json_atomic(&link, "t", b"{}", 1024, "test store").is_err());

        let real_dir = dir.join("real_dir");
        fs::create_dir_all(&real_dir).unwrap();
        let link_dir = dir.join("link_dir");
        symlink(&real_dir, &link_dir).unwrap();
        assert!(write_secure_json_atomic(
            &link_dir.join("nested").join("s.json"),
            "t",
            b"{}",
            1024,
            "test store"
        )
        .is_err());

        let writable = dir.join("writable.json");
        fs::write(&writable, "{}").unwrap();
        fs::set_permissions(&writable, fs::Permissions::from_mode(0o660)).unwrap();
        assert!(read_secure_json_string(&writable, 1024, "test store").is_err());
        fs::set_permissions(&writable, fs::Permissions::from_mode(0o642)).unwrap();
        assert!(read_secure_json_string(&writable, 1024, "test store").is_err());

        let big = dir.join("big.json");
        fs::write(&big, "0123456789abcdef").unwrap();
        assert!(read_secure_json_string(&big, 8, "test store").is_err());
        assert!(write_secure_json_atomic(&big, "t", b"0123456789abcdef", 8, "test store").is_err());

        let _ = fs::remove_dir_all(&dir);
    }
}
