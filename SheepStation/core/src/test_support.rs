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

pub fn repo_root() -> PathBuf {
    crate::runtime_repo_root()
        .expect("cannot locate repository root from NS_SHEEP_CLI, current_exe, or cwd")
}

#[cfg(test)]
const NVRAM_PRODUCER_SOURCES: [&str; 9] = [
    "machine/nvram_full_state_fixture.cpp",
    "Unix/nvram_recovery_owner.cpp",
    "Unix/nvram_launch_owner.cpp",
    "Unix/nvram_store_unix.cpp",
    "Unix/nvram_durable_flash.cpp",
    "machine/nvram_image.cpp",
    "machine/nvram_micron_flash.cpp",
    "machine/nvram_firmware_format.cpp",
    "machine/nvram_firmware_transaction.cpp",
];

// Compile the 9-TU C++ NVRAM fixture binary once per content digest across both
// `full_state` and `nvram_reset` plus their `test_run_isolated_fork_control`
// self-exec child processes. Publishing via `hard_link` (never unlinking or
// overwriting an existing content-addressed path) lets concurrent processes
// race a cold build without ever replacing a live executable inode.
#[cfg(test)]
pub(crate) fn nvram_full_state_producer() -> &'static Path {
    use sha2::{Digest, Sha256};
    use std::process::Command;
    use std::sync::OnceLock;

    static PRODUCER: OnceLock<PathBuf> = OnceLock::new();
    PRODUCER.get_or_init(|| {
        let source = repo_root().join("SheepShaver/src");
        let mut hasher = Sha256::new();
        hasher.update(b"nvram-full-state-producer-v1\0");
        hasher.update(std::env::consts::OS.as_bytes());
        hasher.update(b"\0");
        hasher.update(std::env::consts::ARCH.as_bytes());
        hasher.update(b"\0-std=c++17\0-pthread\0");
        for rel in NVRAM_PRODUCER_SOURCES {
            let bytes = fs::read(source.join(rel))
                .unwrap_or_else(|e| panic!("cannot read producer source {rel}: {e}"));
            hasher.update(rel.as_bytes());
            hasher.update(b"\0");
            hasher.update((bytes.len() as u64).to_le_bytes());
            hasher.update(&bytes);
        }
        fn collect_headers(dir: &Path, out: &mut Vec<PathBuf>) {
            let entries = fs::read_dir(dir)
                .unwrap_or_else(|e| panic!("cannot read producer header dir {}: {e}", dir.display()));
            for entry in entries {
                let entry = entry
                    .unwrap_or_else(|e| panic!("cannot inspect header entry in {}: {e}", dir.display()));
                let path = entry.path();
                let ty = entry
                    .file_type()
                    .unwrap_or_else(|e| panic!("cannot stat {}: {e}", path.display()));
                if ty.is_dir() {
                    collect_headers(&path, out);
                } else {
                    let is_header = path
                        .extension()
                        .and_then(|ext| ext.to_str())
                        .is_some_and(|ext| matches!(ext, "h" | "hpp" | "inc"));
                    if is_header && path.is_file() {
                        out.push(path);
                    }
                }
            }
        }
        for dir in ["include", "machine", "Unix"] {
            let mut headers = Vec::new();
            collect_headers(&source.join(dir), &mut headers);
            headers.sort();
            for header in headers {
                let rel = header.strip_prefix(&source).unwrap_or(&header);
                let bytes = fs::read(&header)
                    .unwrap_or_else(|e| panic!("cannot read producer header {}: {e}", header.display()));
                hasher.update(rel.to_string_lossy().as_bytes());
                hasher.update(b"\0");
                hasher.update((bytes.len() as u64).to_le_bytes());
                hasher.update(&bytes);
            }
        }
        let digest = format!("{:x}", hasher.finalize());
        let target_dir = std::env::current_exe()
            .expect("current_exe")
            .parent()
            .expect("current_exe parent")
            .to_path_buf();
        let cached = target_dir.join(format!("nvram-full-state-producer-{}", &digest[..24]));
        if cached.is_file() {
            return cached;
        }

        static BUILD_SERIAL: AtomicU64 = AtomicU64::new(0);
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let build_dir = loop {
            let n = BUILD_SERIAL.fetch_add(1, Ordering::Relaxed);
            let candidate = target_dir.join(format!(
                "nvram-producer-build-{}-{stamp}-{n}",
                std::process::id()
            ));
            match fs::create_dir(&candidate) {
                Ok(()) => break candidate,
                Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(err) => panic!("cannot create producer build dir {}: {err}", candidate.display()),
            }
        };
        struct CleanDir(PathBuf);
        impl Drop for CleanDir {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _clean = CleanDir(build_dir.clone());
        let temp_output = build_dir.join("producer");
        let mut command = Command::new("c++");
        command
            .args(["-std=c++17", "-pthread", "-I"])
            .arg(source.join("include"));
        for file in NVRAM_PRODUCER_SOURCES {
            command.arg(source.join(file));
        }
        let result = command.arg("-o").arg(&temp_output).output().unwrap();
        assert!(
            result.status.success(),
            "producer {}: {}",
            temp_output.display(),
            String::from_utf8_lossy(&result.stderr)
        );
        match fs::hard_link(&temp_output, &cached) {
            Ok(()) => {}
            Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists && cached.is_file() => {}
            Err(err) => panic!(
                "cannot publish nvram producer via hard_link {} -> {}: {err}",
                temp_output.display(),
                cached.display()
            ),
        }
        assert!(
            cached.is_file(),
            "published producer missing at {}",
            cached.display()
        );
        cached
    })
}

#[cfg(test)]
const NVRAM_PRODUCER_SOURCES: [&str; 9] = [
    "machine/nvram_full_state_fixture.cpp",
    "Unix/nvram_recovery_owner.cpp",
    "Unix/nvram_launch_owner.cpp",
    "Unix/nvram_store_unix.cpp",
    "Unix/nvram_durable_flash.cpp",
    "machine/nvram_image.cpp",
    "machine/nvram_micron_flash.cpp",
    "machine/nvram_firmware_format.cpp",
    "machine/nvram_firmware_transaction.cpp",
];

// Compile the 9-TU C++ NVRAM fixture binary once per content digest across both
// `full_state` and `nvram_reset` plus their `test_run_isolated_fork_control`
// self-exec child processes. Publishing via `hard_link` (never unlinking or
// overwriting an existing content-addressed path) lets concurrent processes
// race a cold build without ever replacing a live executable inode.
#[cfg(test)]
pub(crate) fn nvram_full_state_producer() -> &'static Path {
    use sha2::{Digest, Sha256};
    use std::process::Command;
    use std::sync::OnceLock;

    static PRODUCER: OnceLock<PathBuf> = OnceLock::new();
    PRODUCER.get_or_init(|| {
        let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/src");
        let mut hasher = Sha256::new();
        hasher.update(b"nvram-full-state-producer-v1\0");
        hasher.update(std::env::consts::OS.as_bytes());
        hasher.update(b"\0");
        hasher.update(std::env::consts::ARCH.as_bytes());
        hasher.update(b"\0-std=c++17\0-pthread\0");
        for rel in NVRAM_PRODUCER_SOURCES {
            let bytes = fs::read(source.join(rel))
                .unwrap_or_else(|e| panic!("cannot read producer source {rel}: {e}"));
            hasher.update(rel.as_bytes());
            hasher.update(b"\0");
            hasher.update((bytes.len() as u64).to_le_bytes());
            hasher.update(&bytes);
        }
        fn collect_headers(dir: &Path, out: &mut Vec<PathBuf>) {
            let entries = fs::read_dir(dir)
                .unwrap_or_else(|e| panic!("cannot read producer header dir {}: {e}", dir.display()));
            for entry in entries {
                let entry = entry
                    .unwrap_or_else(|e| panic!("cannot inspect header entry in {}: {e}", dir.display()));
                let path = entry.path();
                let ty = entry
                    .file_type()
                    .unwrap_or_else(|e| panic!("cannot stat {}: {e}", path.display()));
                if ty.is_dir() {
                    collect_headers(&path, out);
                } else {
                    let is_header = path
                        .extension()
                        .and_then(|ext| ext.to_str())
                        .is_some_and(|ext| matches!(ext, "h" | "hpp" | "inc"));
                    if is_header && path.is_file() {
                        out.push(path);
                    }
                }
            }
        }
        for dir in ["include", "machine", "Unix"] {
            let mut headers = Vec::new();
            collect_headers(&source.join(dir), &mut headers);
            headers.sort();
            for header in headers {
                let rel = header.strip_prefix(&source).unwrap_or(&header);
                let bytes = fs::read(&header)
                    .unwrap_or_else(|e| panic!("cannot read producer header {}: {e}", header.display()));
                hasher.update(rel.to_string_lossy().as_bytes());
                hasher.update(b"\0");
                hasher.update((bytes.len() as u64).to_le_bytes());
                hasher.update(&bytes);
            }
        }
        let digest = format!("{:x}", hasher.finalize());
        let target_dir = std::env::current_exe()
            .expect("current_exe")
            .parent()
            .expect("current_exe parent")
            .to_path_buf();
        let cached = target_dir.join(format!("nvram-full-state-producer-{}", &digest[..24]));
        if cached.is_file() {
            return cached;
        }

        static BUILD_SERIAL: AtomicU64 = AtomicU64::new(0);
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let build_dir = loop {
            let n = BUILD_SERIAL.fetch_add(1, Ordering::Relaxed);
            let candidate = target_dir.join(format!(
                "nvram-producer-build-{}-{stamp}-{n}",
                std::process::id()
            ));
            match fs::create_dir(&candidate) {
                Ok(()) => break candidate,
                Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(err) => panic!("cannot create producer build dir {}: {err}", candidate.display()),
            }
        };
        struct CleanDir(PathBuf);
        impl Drop for CleanDir {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _clean = CleanDir(build_dir.clone());
        let temp_output = build_dir.join("producer");
        let mut command = Command::new("c++");
        command
            .args(["-std=c++17", "-pthread", "-I"])
            .arg(source.join("include"));
        for file in NVRAM_PRODUCER_SOURCES {
            command.arg(source.join(file));
        }
        let result = command.arg("-o").arg(&temp_output).output().unwrap();
        assert!(
            result.status.success(),
            "producer {}: {}",
            temp_output.display(),
            String::from_utf8_lossy(&result.stderr)
        );
        match fs::hard_link(&temp_output, &cached) {
            Ok(()) => {}
            Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists && cached.is_file() => {}
            Err(err) => panic!(
                "cannot publish nvram producer via hard_link {} -> {}: {err}",
                temp_output.display(),
                cached.display()
            ),
        }
        assert!(
            cached.is_file(),
            "published producer missing at {}",
            cached.display()
        );
        cached
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nvram_producer_reuses_content_addressed_binary() {
        let first = nvram_full_state_producer();
        let second = nvram_full_state_producer();
        assert_eq!(first, second);
        assert!(first.is_file());
    }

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
