//! Fixtures shared by core tests and the app's test binary.
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

pub struct TempDir(PathBuf);

impl TempDir {
    pub fn new(prefix: &str) -> Self {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        assert!(!prefix.is_empty() && !prefix.contains(['/', '\\']));
        let root = std::env::temp_dir();
        loop {
            let serial = NEXT.fetch_add(1, Ordering::Relaxed);
            let path = root.join(format!("{prefix}-{}-{serial}", std::process::id()));
            match Self::create(path) {
                Ok(dir) => return dir,
                Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(err) => panic!("cannot create test directory in {}: {err}", root.display()),
            }
        }
    }

    fn create(path: PathBuf) -> std::io::Result<Self> {
        // A previous run can leave a directory behind and the OS can reuse a PID.
        // Only a successful exclusive create gives this fixture ownership of cleanup.
        fs::create_dir(&path)?;
        Ok(Self(path))
    }

    pub fn path(&self) -> &Path {
        &self.0
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn refuses_existing_directory_and_cleans_up_only_its_own() {
        let dir = TempDir::new("ss-test-dir");
        let path = dir.path().to_owned();
        let marker = path.join("marker");
        fs::write(&marker, b"preserve").unwrap();
        assert_eq!(
            TempDir::create(path.clone()).err().unwrap().kind(),
            std::io::ErrorKind::AlreadyExists
        );
        let other = TempDir::new("ss-test-dir");
        assert_ne!(other.path(), path);
        drop(other);
        assert_eq!(fs::read(marker).unwrap(), b"preserve");
        drop(dir);
        assert!(!path.exists());
    }
}
