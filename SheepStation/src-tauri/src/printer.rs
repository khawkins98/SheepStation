//! SheepStation PDF printer host integration: prefs, Ghostscript detection,
//! and native kqueue output-folder watcher (Issue #13).

use std::collections::{HashMap, VecDeque};
use std::ffi::{OsStr, OsString};
#[cfg(unix)]
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread::{self, JoinHandle};
use std::time::Duration;

pub const PRINTER_PREF: &str = "printer";
pub const PRINTER_DIR_PREF: &str = "printer_dir";
pub const PRINTER_ENV: &str = "NS_PRINTER";
pub const PRINTER_DIR_ENV: &str = "NS_PRINTER_DIR";
pub const PRINTER_GS_DIR_ENV: &str = "NS_PRINTER_GS_DIR";

const LAUNCHD_DEFAULT_PATH: &str = "/usr/bin:/bin:/usr/sbin:/sbin";
const BUNDLED_PYTHON_BIN_SUFFIX: &str = "/Contents/Resources/python/bin";
const MAX_CONVERTER_ARCHIVE_BYTES_U64: u64 = 80 * 1024 * 1024; // 80 MiB
const MAX_CONVERTER_ARCHIVE_BYTES: &str = "83886080"; // 80 MiB
const BUNDLED_CONVERTER_MANIFEST_JSON: &str = include_str!("../pdf-converter.json");

/// Parse the per-Mac `printer` pref value written by Mac Settings.
pub fn parse_printer_choice(value: &str) -> Result<bool, String> {
    match value.trim().to_ascii_lowercase().as_str() {
        "on" | "true" | "1" | "yes" => Ok(true),
        "off" | "false" | "0" | "no" => Ok(false),
        _ => Err("PDF Printer setting must be 'on' or 'off'.".into()),
    }
}

/// Validate a user-supplied `printer_dir` setting before writing to SheepShaver `prefs`.
/// Empty/whitespace clears the override (`Ok(None)`). Rejects control characters (including
/// `\n`, `\r`, `\0`) to prevent `prefs` line injection, requires an absolute path, and
/// rejects existing non-directory paths.
pub fn validate_printer_dir(value: &str) -> Result<Option<String>, String> {
    if value
        .bytes()
        .any(|b| b < 0x20 || b == 0x7f)
    {
        return Err("Prints folder path contains invalid control characters.".into());
    }
    let trimmed = value.trim();
    if trimmed.is_empty() {
        return Ok(None);
    }
    let p = Path::new(trimmed);
    if !p.is_absolute() {
        return Err("Prints folder must be an absolute path.".into());
    }
    if let Ok(meta) = std::fs::metadata(p) {
        if !meta.is_dir() {
            return Err("Prints folder path exists and is not a folder.".into());
        }
    }
    Ok(Some(trimmed.to_string()))
}

/// Whether the SheepStation PDF printer is effectively active for a Mac.
/// Unset `printer` pref defaults to ON when the engine supports it and
/// networking is Internet (NAT).
pub fn printer_effective(pref: Option<&str>, network_ok: bool, engine_built: bool) -> bool {
    if !network_ok || !engine_built {
        return false;
    }
    match pref.map(|s| s.trim().to_ascii_lowercase()).as_deref() {
        Some("off") | Some("false") | Some("0") | Some("no") => false,
        Some("on") | Some("true") | Some("1") | Some("yes") | Some("auto") | Some("") | None => {
            true
        }
        Some(_) => true,
    }
}

/// Proposed default prints folder: `~/Documents/SheepStation Prints`.
/// Fails closed (`None`) when neither Documents nor HOME can be resolved (never falls back to `/tmp`).
pub fn default_printer_dir() -> Option<PathBuf> {
    if let Some(docs) = dirs::document_dir() {
        return Some(docs.join("SheepStation Prints"));
    }
    if let Some(home) = dirs::home_dir() {
        return Some(home.join("Documents").join("SheepStation Prints"));
    }
    None
}

/// Resolve the active output folder for a Mac from its optional `printer_dir` pref.
pub fn effective_printer_dir(pref_dir: Option<&str>) -> Option<PathBuf> {
    if let Some(raw) = pref_dir {
        if let Ok(Some(valid)) = validate_printer_dir(raw) {
            return Some(PathBuf::from(valid));
        }
    }
    default_printer_dir()
}

fn is_launchd_minimal_path(path_env: Option<&OsStr>) -> bool {
    let Some(raw) = path_env.and_then(OsStr::to_str) else {
        return false;
    };
    if raw == LAUNCHD_DEFAULT_PATH {
        return true;
    }
    // Packaged SheepStation.app prepends `<App>/Contents/Resources/python/bin:` at startup
    // (`python_runtime::install`), turning launchd's minimal PATH into `<python/bin>:<launchd>`.
    // Recognize that exact shape so Finder-launched release apps still discover Homebrew `gs`.
    if let Some((first, rest)) = raw.split_once(':') {
        return rest == LAUNCHD_DEFAULT_PATH
            && first.starts_with('/')
            && first.ends_with(BUNDLED_PYTHON_BIN_SUFFIX);
    }
    false
}

/// Locate an executable `gs` binary in `path_env`.
/// Only falls back to standard Homebrew locations when `path_env` is launchd's
/// minimal macOS Finder PATH (with or without SheepStation's bundled Python `bin/`
/// prepended); an explicit custom `PATH` that hides `gs` is respected strictly.
pub fn detect_ghostscript_in_path(path_env: Option<&OsStr>) -> Option<PathBuf> {
    let mut dirs: Vec<PathBuf> = path_env
        .into_iter()
        .flat_map(std::env::split_paths)
        .filter(|d| d.is_absolute())
        .collect();

    if is_launchd_minimal_path(path_env) {
        for extra in ["/opt/homebrew/bin", "/usr/local/bin"] {
            let p = PathBuf::from(extra);
            if !dirs.contains(&p) {
                dirs.push(p);
            }
        }
    }

    dirs.into_iter()
        .map(|d| d.join("gs"))
        .find(|p| crate::python_runtime::is_executable_file(p))
}

#[derive(Debug, Clone, serde::Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PdfConverterTarget {
    pub url: String,
    pub sha256: String,
    #[serde(default)]
    pub bytes: u64,
}

#[derive(Debug, Clone, serde::Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PdfConverterManifest {
    pub schema_version: u32,
    pub version: String,
    pub license: String,
    #[serde(default)]
    pub license_url: String,
    #[serde(default)]
    pub source_url: String,
    #[serde(default)]
    pub source_sha512: String,
    pub targets: HashMap<String, PdfConverterTarget>,
}

#[derive(Debug, Clone, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "camelCase")]
struct ConverterStamp {
    version: String,
    license: String,
    license_url: String,
    source_url: String,
    source_sha512: String,
    archive_sha256: String,
    binary_sha256: String,
    url: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GhostscriptStatus {
    pub available: bool,
    /// `"system"` (found on PATH/Homebrew), `"managed"` (installed by SheepStation), or `"none"`.
    pub source: &'static str,
    pub managed_installed: bool,
    pub installer_available: bool,
    pub version: String,
    pub installer_bytes: u64,
}

fn current_converter_target_key() -> Option<&'static str> {
    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    {
        Some("aarch64-macos")
    }
    #[cfg(not(all(target_os = "macos", target_arch = "aarch64")))]
    {
        None
    }
}

pub fn load_bundled_converter_manifest() -> Result<PdfConverterManifest, String> {
    let manifest: PdfConverterManifest = serde_json::from_str(BUNDLED_CONVERTER_MANIFEST_JSON)
        .map_err(|e| format!("Invalid bundled PDF converter manifest: {e}"))?;
    if manifest.schema_version != 1 {
        return Err(format!(
            "Unsupported PDF converter manifest schema version: {}",
            manifest.schema_version
        ));
    }
    Ok(manifest)
}

fn is_valid_sha256_hex(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit())
}

fn target_is_pinned(target: &PdfConverterTarget, allow_loopback_http: bool) -> bool {
    let url = target.url.trim();
    if url.is_empty() || url.bytes().any(|b| b <= 0x20 || b == 0x7f) {
        return false;
    }
    let scheme_ok = url.starts_with("https://")
        || (allow_loopback_http && url.starts_with("http://127.0.0.1:"));
    scheme_ok && is_valid_sha256_hex(target.sha256.trim())
}

/// Resolve the SheepStation-managed Ghostscript install root.
/// Matches the C++ engine's `default_managed_gs_path()` (`NS_PRINTER_GS_DIR` or
/// `~/Library/Application Support/SheepStation/tools/ghostscript`).
/// Invalid or disabled `NS_PRINTER_GS_DIR` values fail closed (`None`) to match C++.
pub fn managed_ghostscript_dir_from(env_val: Option<&OsStr>) -> Option<PathBuf> {
    if let Some(raw) = env_val {
        let s = raw.to_str()?;
        if s.bytes().any(|b| b < 0x20 || b == 0x7f) {
            return None;
        }
        let trimmed = s.trim();
        if !trimmed.is_empty() {
            if trimmed.eq_ignore_ascii_case("off")
                || trimmed == "0"
                || trimmed.eq_ignore_ascii_case("false")
                || trimmed.eq_ignore_ascii_case("none")
            {
                return None;
            }
            let p = Path::new(trimmed);
            if !p.is_absolute() {
                return None;
            }
            return Some(p.to_path_buf());
        }
    }
    #[cfg(target_os = "macos")]
    {
        dirs::data_dir().map(|d| d.join("SheepStation").join("tools").join("ghostscript"))
    }
    #[cfg(not(target_os = "macos"))]
    {
        None
    }
}

pub fn managed_ghostscript_dir() -> Option<PathBuf> {
    managed_ghostscript_dir_from(std::env::var_os(PRINTER_GS_DIR_ENV).as_deref())
}

/// Verify `<root>/bin/gs` exists as a non-symlink regular executable inside non-symlink directories.
pub fn managed_ghostscript_bin_in(root: &Path) -> Option<PathBuf> {
    let root_meta = std::fs::symlink_metadata(root).ok()?;
    if !root_meta.file_type().is_dir() {
        return None;
    }
    let bin_dir = root.join("bin");
    let bin_meta = std::fs::symlink_metadata(&bin_dir).ok()?;
    if !bin_meta.file_type().is_dir() {
        return None;
    }
    let gs_path = bin_dir.join("gs");
    let gs_meta = std::fs::symlink_metadata(&gs_path).ok()?;
    if !gs_meta.file_type().is_file() {
        return None;
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if (gs_meta.permissions().mode() & 0o111) == 0 {
            return None;
        }
    }
    Some(gs_path)
}

fn read_managed_stamp_version(root: &Path) -> Option<String> {
    let raw = std::fs::read_to_string(root.join("stamp.json")).ok()?;
    let stamp: ConverterStamp = serde_json::from_str(&raw).ok()?;
    if stamp.version.trim().is_empty() {
        None
    } else {
        Some(stamp.version)
    }
}

pub fn ghostscript_status_with(
    path_env: Option<&OsStr>,
    managed_root: Option<&Path>,
    manifest: Option<&PdfConverterManifest>,
) -> GhostscriptStatus {
    let system_gs = detect_ghostscript_in_path(path_env);
    let managed_gs = managed_root.and_then(managed_ghostscript_bin_in);
    let managed_installed = managed_gs.is_some();

    let target = manifest
        .and_then(|m| current_converter_target_key().and_then(|k| m.targets.get(k)));
    let installer_available = managed_root.is_some()
        && target.is_some_and(|t| target_is_pinned(t, false));
    let installer_bytes = target.map(|t| t.bytes).unwrap_or(0);

    let version = managed_root
        .filter(|_| managed_installed)
        .and_then(read_managed_stamp_version)
        .or_else(|| manifest.map(|m| m.version.clone()))
        .unwrap_or_default();

    let (available, source) = if system_gs.is_some() {
        (true, "system")
    } else if managed_installed {
        (true, "managed")
    } else {
        (false, "none")
    };

    GhostscriptStatus {
        available,
        source,
        managed_installed,
        installer_available,
        version,
        installer_bytes,
    }
}

pub fn ghostscript_status() -> GhostscriptStatus {
    let manifest = load_bundled_converter_manifest().ok();
    let managed_root = managed_ghostscript_dir();
    ghostscript_status_with(
        std::env::var_os("PATH").as_deref(),
        managed_root.as_deref(),
        manifest.as_ref(),
    )
}

fn converter_install_lock() -> &'static Mutex<()> {
    static LOCK: OnceLock<Mutex<()>> = OnceLock::new();
    LOCK.get_or_init(|| Mutex::new(()))
}

struct StagingDirGuard(PathBuf);

impl Drop for StagingDirGuard {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn sha256_file_hex(path: &Path) -> Result<String, String> {
    use sha2::{Digest, Sha256};
    use std::io::Read;

    let mut file = std::fs::File::open(path)
        .map_err(|e| format!("Could not read downloaded file for checksum verification: {e}"))?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 65536];
    loop {
        let n = file
            .read(&mut buf)
            .map_err(|e| format!("Failed reading file during SHA-256 verification: {e}"))?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    let digest = hasher.finalize();
    let mut hex = String::with_capacity(64);
    for byte in digest {
        use std::fmt::Write;
        let _ = write!(&mut hex, "{byte:02x}");
    }
    Ok(hex)
}

fn validate_converter_tar_listing(listing: &str) -> Result<(), String> {
    let mut saw_gs = false;
    for raw_line in listing.lines() {
        let line = raw_line.trim_end_matches('\r');
        if line.is_empty() {
            continue;
        }
        if line.bytes().any(|b| b < 0x20 || b == 0x7f) || line.contains('\\') {
            return Err("PDF converter archive contains invalid path characters.".into());
        }
        if line.starts_with('/') {
            return Err("PDF converter archive contains an absolute path entry.".into());
        }
        let normalized = line.strip_prefix("./").unwrap_or(line);
        let trimmed = normalized.trim_end_matches('/');
        if trimmed.is_empty() || trimmed == "." {
            continue;
        }
        if trimmed.split('/').any(|part| part == ".." || part.is_empty()) {
            return Err(format!(
                "PDF converter archive contains unsafe path entry: {line}"
            ));
        }
        match trimmed {
            "bin" | "LICENSE" | "COPYING" | "MANIFEST.json" => {}
            "bin/gs" => saw_gs = true,
            other => {
                return Err(format!(
                    "PDF converter archive contains unexpected entry: {other}"
                ));
            }
        }
    }
    if !saw_gs {
        return Err("PDF converter archive is missing bin/gs.".into());
    }
    Ok(())
}

/// Walk the extracted archive tree after `tar -xzf` and reject any symlink, hardlink,
/// FIFO, device node, or unexpected path before executing or installing anything.
fn verify_extracted_converter_tree(extracted_dir: &Path) -> Result<PathBuf, String> {
    let mut saw_gs = false;
    for entry in std::fs::read_dir(extracted_dir)
        .map_err(|e| format!("Could not inspect extracted PDF converter directory: {e}"))?
    {
        let entry = entry
            .map_err(|e| format!("Could not read extracted PDF converter entry: {e}"))?;
        let name = entry.file_name();
        let name_str = name
            .to_str()
            .ok_or_else(|| "Extracted PDF converter contains non-UTF-8 entry.".to_string())?;
        let path = entry.path();
        let meta = std::fs::symlink_metadata(&path)
            .map_err(|e| format!("Could not stat extracted entry {name_str}: {e}"))?;
        match name_str {
            "bin" => {
                if !meta.file_type().is_dir() {
                    return Err("Extracted PDF converter bin/ entry is not a directory.".into());
                }
                for bin_entry in std::fs::read_dir(&path)
                    .map_err(|e| format!("Could not read extracted bin/ directory: {e}"))?
                {
                    let bin_entry = bin_entry
                        .map_err(|e| format!("Could not read extracted bin/ entry: {e}"))?;
                    let bin_name = bin_entry.file_name();
                    if bin_name != OsStr::new("gs") {
                        return Err(format!(
                            "Extracted PDF converter contains unexpected bin/ entry: {}",
                            bin_name.to_string_lossy()
                        ));
                    }
                    let gs_meta = std::fs::symlink_metadata(bin_entry.path())
                        .map_err(|_| "Extracted PDF converter is missing bin/gs.".to_string())?;
                    if !gs_meta.file_type().is_file() || gs_meta.len() == 0 {
                        return Err("Extracted PDF converter bin/gs must be a non-empty regular file.".into());
                    }
                    #[cfg(unix)]
                    if gs_meta.nlink() != 1 {
                        return Err("Extracted PDF converter bin/gs must not be hard-linked.".into());
                    }
                    saw_gs = true;
                }
            }
            "LICENSE" | "COPYING" | "MANIFEST.json" => {
                if !meta.file_type().is_file() {
                    return Err(format!(
                        "Extracted PDF converter {name_str} must be a regular file."
                    ));
                }
                #[cfg(unix)]
                if meta.nlink() != 1 {
                    return Err(format!(
                        "Extracted PDF converter {name_str} must not be hard-linked."
                    ));
                }
            }
            other => {
                return Err(format!(
                    "Extracted PDF converter contains unexpected entry: {other}"
                ));
            }
        }
    }
    if !saw_gs {
        return Err("Extracted PDF converter is missing bin/gs.".into());
    }
    Ok(extracted_dir.join("bin").join("gs"))
}

fn run_gs_smoke_test(gs_bin: &Path, scratch_dir: &Path) -> Result<(), String> {
    let mut child = std::process::Command::new(gs_bin)
        .args(["-P-", "-dSAFER", "-dBATCH", "-dNOPAUSE", "-dQUIET", "-c", "quit"])
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("HOME", scratch_dir)
        .env("TMPDIR", scratch_dir)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .map_err(|e| format!("Downloaded PDF converter could not be executed: {e}"))?;

    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    loop {
        match child.try_wait() {
            Ok(Some(status)) => {
                if status.success() {
                    return Ok(());
                }
                return Err(format!(
                    "Downloaded PDF converter failed self-test (exit status {status})."
                ));
            }
            Ok(None) => {
                if std::time::Instant::now() >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    return Err("Downloaded PDF converter timed out during self-test.".into());
                }
                thread::sleep(Duration::from_millis(50));
            }
            Err(e) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(format!("Failed waiting for PDF converter self-test: {e}"));
            }
        }
    }
}

/// Download, SHA-256 verify, inspect, extract, smoke-test, and atomically install
/// the standalone Ghostscript PDF converter into `install_root`.
pub fn install_pdf_converter_with(
    manifest: &PdfConverterManifest,
    install_root: &Path,
    allow_loopback_http: bool,
) -> Result<(), String> {
    let _guard = converter_install_lock()
        .lock()
        .unwrap_or_else(|e| e.into_inner());

    let target_key = current_converter_target_key()
        .ok_or_else(|| "Automatic PDF converter install is only supported on Apple Silicon macOS.".to_string())?;
    let target = manifest
        .targets
        .get(target_key)
        .ok_or_else(|| format!("No PDF converter download is configured for {target_key}."))?;
    if !target_is_pinned(target, allow_loopback_http) {
        return Err(
            "One-click PDF converter download is not pinned for this build yet. Install Ghostscript with `brew install ghostscript` instead."
                .into(),
        );
    }

    if let Ok(meta) = std::fs::symlink_metadata(install_root) {
        if meta.file_type().is_symlink() {
            return Err("Refusing to install PDF converter into a symbolic link.".into());
        }
    }

    let parent = install_root
        .parent()
        .ok_or_else(|| "Invalid PDF converter install directory.".to_string())?;
    if let Ok(meta) = std::fs::symlink_metadata(parent) {
        if meta.file_type().is_symlink() || !meta.file_type().is_dir() {
            return Err("Refusing to install PDF converter under a non-directory or symbolic link.".into());
        }
    }
    std::fs::create_dir_all(parent)
        .map_err(|e| format!("Could not create SheepStation tools folder: {e}"))?;
    let parent_meta = std::fs::symlink_metadata(parent)
        .map_err(|e| format!("Could not inspect SheepStation tools folder: {e}"))?;
    if parent_meta.file_type().is_symlink() || !parent_meta.file_type().is_dir() {
        return Err("Refusing to install PDF converter under a symbolic link.".into());
    }

    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let staging_dir = parent.join(format!(".ghostscript-staging-{}-{nonce}", std::process::id()));
    {
        let mut builder = std::fs::DirBuilder::new();
        #[cfg(unix)]
        {
            use std::os::unix::fs::DirBuilderExt;
            builder.mode(0o700);
        }
        builder
            .create(&staging_dir)
            .map_err(|e| format!("Could not create PDF converter staging folder: {e}"))?;
    }
    let _staging_cleanup = StagingDirGuard(staging_dir.clone());

    let archive_path = staging_dir.join("archive.tar.gz");
    // Stream curl stdout through a strict Rust byte cap + SHA-256 hasher so even chunked
    // responses without Content-Length on macOS 13 (curl < 8.4) can never exceed 80 MiB.
    let mut curl = std::process::Command::new("/usr/bin/curl");
    curl.env_clear()
        .env("PATH", "/usr/bin:/bin")
        // `-q` MUST be the first argument so curl never reads ~/.curlrc.
        .args([
            "-q",
            "--no-netrc",
            "--fail",
            "--silent",
            "--show-error",
            "--location",
            "--max-redirs",
            "5",
            "--max-filesize",
            MAX_CONVERTER_ARCHIVE_BYTES,
            "--connect-timeout",
            "20",
            "--max-time",
            "120",
        ]);
    if !allow_loopback_http {
        curl.args(["--proto", "=https", "--proto-redir", "=https", "--tlsv1.2"]);
    }
    let mut curl_child = curl
        .arg("--")
        .arg(target.url.trim())
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .map_err(|e| format!("Could not launch curl to download PDF converter: {e}"))?;

    let actual_sha = {
        use sha2::{Digest, Sha256};
        use std::io::{Read, Write};

        let mut stdout = curl_child
            .stdout
            .take()
            .ok_or_else(|| "Could not capture download stream from curl.".to_string())?;
        let mut stderr_pipe = curl_child.stderr.take();
        let stderr_reader = thread::spawn(move || {
            let mut s = String::new();
            if let Some(mut pipe) = stderr_pipe.take() {
                let _ = pipe.read_to_string(&mut s);
            }
            s
        });
        let mut out_file = std::fs::File::create(&archive_path)
            .map_err(|e| format!("Could not create temporary archive file: {e}"))?;
        let mut hasher = Sha256::new();
        let mut total_bytes: u64 = 0;
        let mut buf = [0u8; 65536];
        let mut overflowed = false;
        loop {
            let n = stdout
                .read(&mut buf)
                .map_err(|e| format!("Failed reading downloaded PDF converter stream: {e}"))?;
            if n == 0 {
                break;
            }
            total_bytes = total_bytes.saturating_add(n as u64);
            if total_bytes > MAX_CONVERTER_ARCHIVE_BYTES_U64 {
                overflowed = true;
                let _ = curl_child.kill();
                break;
            }
            out_file
                .write_all(&buf[..n])
                .map_err(|e| format!("Failed writing downloaded PDF converter archive: {e}"))?;
            hasher.update(&buf[..n]);
        }
        drop(out_file);
        drop(stdout);
        let status = curl_child
            .wait()
            .map_err(|e| format!("Failed waiting for curl download: {e}"))?;
        let stderr_text = stderr_reader.join().unwrap_or_default();
        if overflowed {
            return Err("Downloaded PDF converter archive exceeded the 80 MiB size limit.".into());
        }
        if !status.success() {
            let detail = stderr_text.trim();
            return Err(if detail.is_empty() {
                "Could not download the PDF converter. Check your Internet connection and try again."
                    .into()
            } else {
                format!("Could not download the PDF converter: {detail}")
            });
        }
        let digest = hasher.finalize();
        let mut hex = String::with_capacity(64);
        for byte in digest {
            use std::fmt::Write as _;
            let _ = write!(&mut hex, "{byte:02x}");
        }
        hex
    };
    if !actual_sha.eq_ignore_ascii_case(target.sha256.trim()) {
        return Err(format!(
            "Downloaded PDF converter failed SHA-256 verification (expected {}, got {actual_sha}).",
            target.sha256.trim()
        ));
    }

    let list_out = std::process::Command::new("/usr/bin/tar")
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .arg("-tzf")
        .arg(&archive_path)
        .stdin(std::process::Stdio::null())
        .output()
        .map_err(|e| format!("Could not inspect PDF converter archive: {e}"))?;
    if !list_out.status.success() {
        return Err("Downloaded PDF converter archive is corrupted.".into());
    }
    validate_converter_tar_listing(&String::from_utf8_lossy(&list_out.stdout))?;

    let extracted_dir = staging_dir.join("extracted");
    std::fs::create_dir_all(&extracted_dir)
        .map_err(|e| format!("Could not create PDF converter extract folder: {e}"))?;
    let extract_out = std::process::Command::new("/usr/bin/tar")
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .args(["-xzf"])
        .arg(&archive_path)
        .arg("-C")
        .arg(&extracted_dir)
        .args([
            "--no-same-owner",
            "--no-same-permissions",
            "--no-xattrs",
            "--no-acls",
            "--no-fflags",
        ])
        .stdin(std::process::Stdio::null())
        .output()
        .map_err(|e| format!("Could not extract PDF converter archive: {e}"))?;
    if !extract_out.status.success() {
        return Err("Failed to extract the downloaded PDF converter archive.".into());
    }

    let gs_bin = verify_extracted_converter_tree(&extracted_dir)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&gs_bin, std::fs::Permissions::from_mode(0o755))
            .map_err(|e| format!("Could not mark PDF converter executable: {e}"))?;
    }

    let binary_sha256 = sha256_file_hex(&gs_bin)?;
    let smoke_scratch = staging_dir.join("smoke");
    let _ = std::fs::create_dir_all(&smoke_scratch);
    run_gs_smoke_test(&gs_bin, &smoke_scratch)?;

    let stamp = ConverterStamp {
        version: manifest.version.clone(),
        license: manifest.license.clone(),
        license_url: manifest.license_url.clone(),
        source_url: manifest.source_url.clone(),
        source_sha512: manifest.source_sha512.clone(),
        archive_sha256: actual_sha,
        binary_sha256,
        url: target.url.trim().to_string(),
    };
    let stamp_json = serde_json::to_string_pretty(&stamp)
        .map_err(|e| format!("Could not serialize PDF converter metadata: {e}"))?;
    std::fs::write(extracted_dir.join("stamp.json"), stamp_json)
        .map_err(|e| format!("Could not write PDF converter metadata: {e}"))?;

    let backup_dir = staging_dir.join("backup");
    let had_existing = match std::fs::symlink_metadata(install_root) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return Err("Refusing to replace a symbolic link at the PDF converter install path.".into());
            }
            std::fs::rename(install_root, &backup_dir)
                .map_err(|e| format!("Could not replace existing PDF converter installation: {e}"))?;
            true
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => false,
        Err(e) => return Err(format!("Could not inspect existing PDF converter installation: {e}")),
    };

    if let Err(e) = std::fs::rename(&extracted_dir, install_root) {
        if had_existing {
            let _ = std::fs::rename(&backup_dir, install_root);
        }
        return Err(format!("Could not finalize PDF converter installation: {e}"));
    }

    Ok(())
}

pub fn install_pdf_converter() -> Result<(), String> {
    let manifest = load_bundled_converter_manifest()?;
    let install_root = managed_ghostscript_dir()
        .ok_or_else(|| "Could not determine SheepStation's Application Support folder.".to_string())?;
    install_pdf_converter_with(&manifest, &install_root, false)
}

pub fn remove_pdf_converter_in(install_root: &Path) -> Result<(), String> {
    let _guard = converter_install_lock()
        .lock()
        .unwrap_or_else(|e| e.into_inner());

    match std::fs::symlink_metadata(install_root) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return Err("Refusing to remove a symbolic link at the PDF converter path.".into());
            }
            std::fs::remove_dir_all(install_root)
                .map_err(|e| format!("Could not remove the installed PDF converter: {e}"))?;
            if let Some(parent) = install_root.parent() {
                let _ = std::fs::remove_dir(parent);
            }
            Ok(())
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(format!("Could not inspect installed PDF converter: {e}")),
    }
}

pub fn remove_pdf_converter() -> Result<(), String> {
    let install_root = managed_ghostscript_dir()
        .ok_or_else(|| "Could not determine SheepStation's Application Support folder.".to_string())?;
    remove_pdf_converter_in(&install_root)
}

#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PrintJobSavedEvent {
    pub vm_id: String,
    pub path: String,
    pub filename: String,
    pub format: String,
    pub opened_in_preview: bool,
}

type EventCallback = Arc<dyn Fn(PrintJobSavedEvent) + Send + Sync>;

struct Subscriber {
    token: u64,
    vm_id: String,
    open_preview: bool,
    on_event: EventCallback,
}

struct SharedDirWatcher {
    stop: Arc<AtomicBool>,
    subscribers: Arc<Mutex<Vec<Subscriber>>>,
    _handle: Option<JoinHandle<()>>,
}

/// Deduplicated pool of directory watchers keyed by path so multiple running VMs
/// sharing `~/Documents/SheepStation Prints` run one `kqueue` thread and never
/// emit duplicate toasts or open Preview twice for the same file.
#[derive(Default)]
struct DirWatcherPool {
    next_token: u64,
    dirs: HashMap<PathBuf, SharedDirWatcher>,
}

fn global_watcher_pool() -> &'static Mutex<DirWatcherPool> {
    static POOL: OnceLock<Mutex<DirWatcherPool>> = OnceLock::new();
    POOL.get_or_init(|| Mutex::new(DirWatcherPool::default()))
}

fn normalize_watch_key(dir: &Path) -> PathBuf {
    std::fs::canonicalize(dir).unwrap_or_else(|_| dir.to_path_buf())
}

/// RAII watcher guard attached to a `RunningVm`. Unregisters its VM subscription on Drop
/// without blocking callers holding `state.running`; when the last subscriber for a folder
/// drops, the watcher thread stops within one kevent timeout slice (~300 ms).
pub struct VmWatcherGuard {
    key: PathBuf,
    token: u64,
}

impl VmWatcherGuard {
    pub fn start<F>(vm_id: String, dir: PathBuf, open_preview: bool, on_event: F) -> Self
    where
        F: Fn(PrintJobSavedEvent) + Send + Sync + 'static,
    {
        let key = normalize_watch_key(&dir);
        let cb: EventCallback = Arc::new(on_event);
        let mut pool = global_watcher_pool()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        pool.next_token = pool.next_token.wrapping_add(1).max(1);
        let token = pool.next_token;

        if let Some(existing) = pool.dirs.get(&key) {
            if let Ok(mut subs) = existing.subscribers.lock() {
                subs.push(Subscriber {
                    token,
                    vm_id,
                    open_preview,
                    on_event: cb,
                });
            }
            return Self { key, token };
        }

        let stop = Arc::new(AtomicBool::new(false));
        let stop_clone = Arc::clone(&stop);
        let subscribers = Arc::new(Mutex::new(vec![Subscriber {
            token,
            vm_id: vm_id.clone(),
            open_preview,
            on_event: cb,
        }]));
        let subs_clone = Arc::clone(&subscribers);
        let dir_clone = dir;
        // Take the baseline snapshot synchronously before returning so files created
        // immediately after `start()` are never swallowed by a delayed thread startup.
        let initial_seen = snapshot_dir_entries(&dir_clone);

        let handle = thread::Builder::new()
            .name(format!("printer-watch-{}", token))
            .spawn(move || {
                watch_loop(&dir_clone, initial_seen, &stop_clone, &subs_clone);
            })
            .ok();

        pool.dirs.insert(
            key.clone(),
            SharedDirWatcher {
                stop,
                subscribers,
                _handle: handle,
            },
        );
        Self { key, token }
    }

    /// Update this VM subscription's `open_preview` setting live without restarting
    /// the directory watcher (Issue #35 Phase 2 host-parity live toggle).
    pub fn set_open_preview(&self, open_preview: bool) {
        let pool = global_watcher_pool()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if let Some(entry) = pool.dirs.get(&self.key) {
            if let Ok(mut subs) = entry.subscribers.lock() {
                if let Some(sub) = subs.iter_mut().find(|s| s.token == self.token) {
                    sub.open_preview = open_preview;
                }
            }
        }
    }
}

impl Drop for VmWatcherGuard {
    fn drop(&mut self) {
        let mut pool = global_watcher_pool()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let remove_entry = if let Some(entry) = pool.dirs.get(&self.key) {
            if let Ok(mut subs) = entry.subscribers.lock() {
                subs.retain(|s| s.token != self.token);
                subs.is_empty()
            } else {
                false
            }
        } else {
            false
        };
        if remove_entry {
            if let Some(entry) = pool.dirs.remove(&self.key) {
                entry.stop.store(true, Ordering::Release);
            }
        }
    }
}

fn file_identity(meta: &std::fs::Metadata) -> (u64, u64) {
    #[cfg(unix)]
    {
        (meta.dev(), meta.ino())
    }
    #[cfg(not(unix))]
    {
        (meta.len(), 0)
    }
}

fn watcher_entry_key(meta: &std::fs::Metadata) -> (u64, u64, u64) {
    let (dev, ino) = file_identity(meta);
    (dev, ino, meta.len())
}

fn snapshot_dir_entries(dir: &Path) -> HashMap<OsString, (u64, u64, u64)> {
    let mut map = HashMap::new();
    if let Ok(rd) = std::fs::read_dir(dir) {
        for entry in rd.flatten() {
            let name = entry.file_name();
            if let Ok(meta) = std::fs::symlink_metadata(dir.join(&name)) {
                if meta.file_type().is_file() && meta.len() > 0 {
                    map.insert(name, watcher_entry_key(&meta));
                }
            }
        }
    }
    map
}

fn classify_print_output(name: &OsStr) -> Option<&'static str> {
    let s = name.to_str()?;
    if s.starts_with('.') {
        return None;
    }
    let lower = s.to_ascii_lowercase();
    if lower.ends_with(".pdf") {
        Some("pdf")
    } else if lower.ends_with(".ps") {
        Some("ps")
    } else {
        None
    }
}

const MAX_RECENT_PRINTS: usize = 64;

fn recent_prints() -> &'static Mutex<VecDeque<(PathBuf, (u64, u64))>> {
    static RECENT: OnceLock<Mutex<VecDeque<(PathBuf, (u64, u64))>>> = OnceLock::new();
    RECENT.get_or_init(|| Mutex::new(VecDeque::new()))
}

fn record_recent_print(path: &Path, identity: (u64, u64)) {
    let mut list = recent_prints()
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    list.retain(|(p, _)| p != path);
    list.push_back((path.to_path_buf(), identity));
    while list.len() > MAX_RECENT_PRINTS {
        list.pop_front();
    }
}

fn verify_recent_print_path(raw: &str) -> Result<(PathBuf, &'static str), String> {
    let candidate = Path::new(raw);
    let expected_id = {
        let list = recent_prints()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        list.iter().find(|(p, _)| p == candidate).map(|(_, id)| *id)
    };
    let Some(expected_id) = expected_id else {
        return Err("That printed file is no longer in the recent prints list.".into());
    };
    let parent = candidate
        .parent()
        .ok_or_else(|| "Invalid printed file path.".to_string())?;
    let parent_meta = std::fs::symlink_metadata(parent)
        .map_err(|_| "Printed file folder could not be found on disk.".to_string())?;
    if parent_meta.file_type().is_symlink() || !parent_meta.file_type().is_dir() {
        return Err("Refusing to open printed file from a symbolic link folder.".into());
    }
    let name = candidate
        .file_name()
        .ok_or_else(|| "Invalid printed file path.".to_string())?;
    let fmt = classify_print_output(name)
        .ok_or_else(|| "Unsupported printed file type.".to_string())?;
    let meta = std::fs::symlink_metadata(candidate)
        .map_err(|_| "Printed file could not be found on disk.".to_string())?;
    if !meta.file_type().is_file() {
        return Err("Refusing to open non-regular file.".into());
    }
    if file_identity(&meta) != expected_id {
        return Err("Printed file changed on disk since it was saved.".into());
    }
    Ok((candidate.to_path_buf(), fmt))
}

/// Open a recently observed PDF print output in macOS Preview.
/// Raw `.ps` PostScript files are refused here (use "Show in Finder" instead so untrusted
/// guest PostScript is never dispatched to an unpinned LaunchServices handler).
pub fn open_recent_print(raw_path: &str) -> Result<(), String> {
    let (path, fmt) = verify_recent_print_path(raw_path)?;
    if fmt != "pdf" {
        return Err("PostScript files can be inspected in Finder rather than opened directly.".into());
    }
    #[cfg(target_os = "macos")]
    {
        let ok = std::process::Command::new("/usr/bin/open")
            .arg("-a")
            .arg("Preview")
            .arg("--")
            .arg(&path)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .status()
            .map(|s| s.success())
            .unwrap_or(false);
        if ok {
            Ok(())
        } else {
            Err("macOS could not open the printed PDF in Preview.".into())
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = path;
        Err("Opening printed files is only supported on macOS.".into())
    }
}

/// Reveal and select a recently observed print output in Finder (`open -R`).
/// Only paths recorded by the folder watcher are accepted; symlinks are refused.
pub fn reveal_recent_print_in_finder(raw_path: &str) -> Result<(), String> {
    let (path, _) = verify_recent_print_path(raw_path)?;
    #[cfg(target_os = "macos")]
    {
        let ok = std::process::Command::new("/usr/bin/open")
            .arg("-R")
            .arg("--")
            .arg(&path)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .status()
            .map(|s| s.success())
            .unwrap_or(false);
        if ok {
            Ok(())
        } else {
            Err("macOS could not reveal the printed file in Finder.".into())
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = path;
        Err("Revealing printed files is only supported on macOS.".into())
    }
}

#[cfg(target_os = "macos")]
fn open_file_in_preview(path: &Path) -> bool {
    std::process::Command::new("/usr/bin/open")
        .arg("-a")
        .arg("Preview")
        .arg("--")
        .arg(path)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .status()
        .map(|s| s.success())
        .unwrap_or(false)
}

#[cfg(not(target_os = "macos"))]
fn open_file_in_preview(_path: &Path) -> bool {
    false
}

const LPSTAT_TIMEOUT: Duration = Duration::from_secs(3);
const LP_TIMEOUT: Duration = Duration::from_secs(15);

/// Validate a macOS CUPS destination name before passing it to `/usr/bin/lp -d`.
/// Requiring non-empty ASCII `[A-Za-z0-9_.-]` and forbidding a leading `-` blocks
/// option injection even when invoked without a shell.
pub fn validate_cups_printer_name(name: &str) -> Result<(), String> {
    if name.is_empty() {
        return Err("Printer name cannot be empty.".into());
    }
    if name.starts_with('-') {
        return Err("Printer name must not start with '-'.".into());
    }
    if !name
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-' | b'.'))
    {
        return Err("Printer name contains unsupported characters.".into());
    }
    Ok(())
}

struct BoundedCommandResult {
    status: std::process::ExitStatus,
    stdout: Vec<u8>,
    stderr: Vec<u8>,
}

fn run_command_bounded(
    bin: &Path,
    args: &[&OsStr],
    timeout: Duration,
) -> Result<BoundedCommandResult, String> {
    use std::io::Read;

    let mut child = std::process::Command::new(bin)
        .args(args)
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .map_err(|e| format!("Could not run {}: {e}", bin.display()))?;

    let mut stdout_pipe = child.stdout.take();
    let mut stderr_pipe = child.stderr.take();
    let stdout_reader = thread::spawn(move || {
        let mut buf = Vec::new();
        if let Some(mut pipe) = stdout_pipe.take() {
            let _ = pipe.read_to_end(&mut buf);
        }
        buf
    });
    let stderr_reader = thread::spawn(move || {
        let mut buf = Vec::new();
        if let Some(mut pipe) = stderr_pipe.take() {
            let _ = pipe.read_to_end(&mut buf);
        }
        buf
    });

    let deadline = std::time::Instant::now() + timeout;
    let status = loop {
        match child.try_wait() {
            Ok(Some(status)) => break status,
            Ok(None) => {
                if std::time::Instant::now() >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    // Do not join pipe readers after timeout: a grandchild inheriting stdio
                    // would otherwise keep the pipe open past the caller's deadline.
                    return Err(format!("{} timed out.", bin.display()));
                }
                thread::sleep(Duration::from_millis(20));
            }
            Err(e) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(format!("Failed waiting for {}: {e}", bin.display()));
            }
        }
    };

    let stdout = stdout_reader.join().unwrap_or_default();
    let stderr = stderr_reader.join().unwrap_or_default();
    Ok(BoundedCommandResult {
        status,
        stdout,
        stderr,
    })
}

/// Query available CUPS printer queues using `lpstat -e` with a bounded timeout.
/// Returns an empty list gracefully when `lpstat` is missing, exits non-zero, or times out.
pub fn list_cups_printers_with(lpstat_bin: &Path, timeout: Duration) -> Vec<String> {
    let args = [OsStr::new("-e")];
    let Ok(out) = run_command_bounded(lpstat_bin, &args, timeout) else {
        return Vec::new();
    };
    if !out.status.success() {
        return Vec::new();
    }
    let text = String::from_utf8_lossy(&out.stdout);
    let mut printers = Vec::new();
    for raw in text.lines() {
        let name = raw.trim();
        if validate_cups_printer_name(name).is_ok() && !printers.iter().any(|p| p == name) {
            printers.push(name.to_string());
        }
    }
    printers
}

/// List configured macOS CUPS printers (`lpstat -e`) for user-initiated print routing.
/// UX reference: Edward Mendelson (`macos9osx.html` "Print to OSX/macOS").
pub fn list_cups_printers() -> Vec<String> {
    #[cfg(target_os = "macos")]
    {
        list_cups_printers_with(Path::new("/usr/bin/lpstat"), LPSTAT_TIMEOUT)
    }
    #[cfg(not(target_os = "macos"))]
    {
        Vec::new()
    }
}

fn has_pdf_extension(path: &Path) -> bool {
    path.extension()
        .and_then(OsStr::to_str)
        .is_some_and(|ext| ext.eq_ignore_ascii_case("pdf"))
}

/// Print a guest-generated PDF inside `allowed_printer_dir` via `lp_bin` (`/usr/bin/lp`).
/// Enforces canonical containment inside `allowed_printer_dir`, `.pdf` extension, and strict
/// printer queue name validation before spawning the print spooler.
/// UX reference: Edward Mendelson (`macos9osx.html` "Print to OSX/macOS").
pub fn print_pdf_to_cups_with(
    lp_bin: &Path,
    pdf_path: &Path,
    printer_name: Option<&str>,
    allowed_printer_dir: &Path,
) -> Result<(), String> {
    if let Some(name) = printer_name {
        validate_cups_printer_name(name)?;
    }

    let canonical_dir = std::fs::canonicalize(allowed_printer_dir)
        .map_err(|_| "Prints folder could not be found on disk.".to_string())?;
    if !canonical_dir.is_dir() {
        return Err("Prints folder is not a directory.".into());
    }

    if !has_pdf_extension(pdf_path) {
        return Err("Only PDF files can be sent to a macOS printer.".into());
    }

    let canonical_pdf = std::fs::canonicalize(pdf_path)
        .map_err(|_| "Printed PDF file could not be found on disk.".to_string())?;
    if canonical_pdf == canonical_dir || !canonical_pdf.starts_with(&canonical_dir) {
        return Err("Refusing to print a file outside the active prints folder.".into());
    }
    if !has_pdf_extension(&canonical_pdf) {
        return Err("Only PDF files can be sent to a macOS printer.".into());
    }
    let meta = std::fs::metadata(&canonical_pdf)
        .map_err(|_| "Printed PDF file could not be inspected on disk.".to_string())?;
    if !meta.is_file() {
        return Err("Refusing to print a non-regular file.".into());
    }

    let mut args: Vec<&OsStr> = Vec::with_capacity(4);
    if let Some(name) = printer_name {
        args.push(OsStr::new("-d"));
        args.push(OsStr::new(name));
    }
    args.push(OsStr::new("--"));
    args.push(canonical_pdf.as_os_str());

    let out = run_command_bounded(lp_bin, &args, LP_TIMEOUT)?;
    if out.status.success() {
        Ok(())
    } else {
        let stderr = String::from_utf8_lossy(&out.stderr).trim().to_string();
        if stderr.is_empty() {
            Err("macOS could not send the PDF to the printer.".into())
        } else {
            Err(format!("macOS could not send the PDF to the printer: {stderr}"))
        }
    }
}

/// Send a guest-generated PDF inside `allowed_printer_dir` to a macOS CUPS printer (`/usr/bin/lp`).
pub fn print_pdf_to_cups(
    pdf_path: &Path,
    printer_name: Option<&str>,
    allowed_printer_dir: &Path,
) -> Result<(), String> {
    #[cfg(target_os = "macos")]
    {
        print_pdf_to_cups_with(
            Path::new("/usr/bin/lp"),
            pdf_path,
            printer_name,
            allowed_printer_dir,
        )
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = (pdf_path, printer_name, allowed_printer_dir);
        Err("Printing to host printers is only supported on macOS.".into())
    }
}

/// Print a recently observed PDF print output inside `allowed_printer_dir` via CUPS (`lp`).
/// Enforces both the watcher's recent-prints allowlist (inode/symlink check) and
/// `print_pdf_to_cups`'s canonical containment and queue-name checks.
pub fn print_recent_pdf_to_cups(
    raw_path: &str,
    printer_name: Option<&str>,
    allowed_printer_dir: &Path,
) -> Result<(), String> {
    let (verified_path, fmt) = verify_recent_print_path(raw_path)?;
    if fmt != "pdf" {
        return Err("Only PDF files can be sent to a macOS printer.".into());
    }
    print_pdf_to_cups(&verified_path, printer_name, allowed_printer_dir)
}

fn scan_for_new_files(
    dir: &Path,
    seen: &mut HashMap<OsString, (u64, u64, u64)>,
    subscribers: &Mutex<Vec<Subscriber>>,
) {
    let Ok(rd) = std::fs::read_dir(dir) else {
        seen.clear();
        return;
    };
    let mut current: Vec<(OsString, u64, u64, u64)> = Vec::new();
    let mut present_names = HashMap::new();
    for entry in rd.flatten() {
        let name = entry.file_name();
        let full_path = dir.join(&name);
        // Use symlink_metadata (lstat) so symlinks are never followed into Preview,
        // and ignore 0-byte placeholders so non-hardlink fallback writes settle first.
        let Ok(meta) = std::fs::symlink_metadata(&full_path) else {
            continue;
        };
        if !meta.file_type().is_file() || meta.len() == 0 {
            continue;
        }
        let key = watcher_entry_key(&meta);
        present_names.insert(name.clone(), key);
        current.push((name, key.0, key.1, key.2));
    }
    // Prune deleted files so reprinting the same name triggers cleanly.
    seen.retain(|k, _| present_names.contains_key(k));
    current.sort_by(|a, b| a.0.cmp(&b.0));

    for (name, dev, ino, len) in current {
        let key = (dev, ino, len);
        if seen.get(&name) == Some(&key) {
            continue;
        }
        seen.insert(name.clone(), key);
        let Some(fmt) = classify_print_output(&name) else {
            continue;
        };
        let full_path = dir.join(&name);

        let (any_preview, primary_sub) = {
            let Ok(subs) = subscribers.lock() else {
                continue;
            };
            if subs.is_empty() {
                continue;
            }
            let any_p = subs.iter().any(|s| s.open_preview);
            let first = (subs[0].vm_id.clone(), Arc::clone(&subs[0].on_event));
            (any_p, first)
        };

        record_recent_print(&full_path, (dev, ino));
        let opened = any_preview && fmt == "pdf" && open_file_in_preview(&full_path);
        (primary_sub.1)(PrintJobSavedEvent {
            vm_id: primary_sub.0,
            path: full_path.to_string_lossy().into_owned(),
            filename: name.to_string_lossy().into_owned(),
            format: fmt.to_string(),
            opened_in_preview: opened,
        });
    }
}

#[cfg(target_os = "macos")]
fn watch_loop(
    dir: &Path,
    mut seen: HashMap<OsString, (u64, u64, u64)>,
    stop: &AtomicBool,
    subscribers: &Mutex<Vec<Subscriber>>,
) {
    use std::ffi::CString;
    use std::os::unix::ffi::OsStrExt;

    while !stop.load(Ordering::Acquire) {
        if !dir.is_dir() {
            seen.clear();
            thread::sleep(Duration::from_millis(400));
            continue;
        }

        // Catch any file that arrived before kqueue attached (e.g. just created the folder).
        scan_for_new_files(dir, &mut seen, subscribers);

        let Ok(cpath) = CString::new(dir.as_os_str().as_bytes()) else {
            return;
        };
        // SAFETY: cpath is a NUL-terminated path; O_EVTONLY is macOS's standard
        // event-only directory descriptor flag that does not block unmount.
        let dir_fd = unsafe { libc::open(cpath.as_ptr(), libc::O_EVTONLY | libc::O_CLOEXEC) };
        if dir_fd < 0 {
            thread::sleep(Duration::from_millis(500));
            continue;
        }
        let kq = unsafe { libc::kqueue() };
        if kq < 0 {
            unsafe { libc::close(dir_fd) };
            thread::sleep(Duration::from_millis(500));
            continue;
        }
        unsafe {
            let _ = libc::fcntl(kq, libc::F_SETFD, libc::FD_CLOEXEC);
        }

        let mut changelist = libc::kevent {
            ident: dir_fd as libc::uintptr_t,
            filter: libc::EVFILT_VNODE,
            flags: libc::EV_ADD | libc::EV_ENABLE | libc::EV_CLEAR,
            fflags: libc::NOTE_WRITE | libc::NOTE_EXTEND | libc::NOTE_RENAME | libc::NOTE_DELETE,
            data: 0,
            udata: std::ptr::null_mut(),
        };
        let mut event = libc::kevent {
            ident: 0,
            filter: 0,
            flags: 0,
            fflags: 0,
            data: 0,
            udata: std::ptr::null_mut(),
        };
        let reg = unsafe {
            libc::kevent(
                kq,
                &mut changelist,
                1,
                std::ptr::null_mut(),
                0,
                std::ptr::null(),
            )
        };
        if reg < 0 {
            unsafe {
                libc::close(kq);
                libc::close(dir_fd);
            }
            thread::sleep(Duration::from_millis(500));
            continue;
        }

        // Re-scan once after registering kqueue so no file created during setup is missed.
        if !stop.load(Ordering::Acquire) {
            scan_for_new_files(dir, &mut seen, subscribers);
        }

        while !stop.load(Ordering::Acquire) {
            let timeout = libc::timespec {
                tv_sec: 0,
                tv_nsec: 300_000_000, // 300 ms wake to check stop flag
            };
            let n = unsafe { libc::kevent(kq, std::ptr::null(), 0, &mut event, 1, &timeout) };
            if stop.load(Ordering::Acquire) {
                break;
            }
            // Rescan on both kqueue events (n > 0) and the 300 ms idle timeout (n == 0):
            // open(O_CREAT) fires NOTE_WRITE on dir_fd while the file is still 0 bytes,
            // whereas subsequent write() calls update only the child inode (no dir event).
            // Without a timeout rescan, scan_for_new_files() skips the 0-byte entry and
            // permanently misses the completed file (and any in-place overwrite).
            if n >= 0 {
                scan_for_new_files(dir, &mut seen, subscribers);
                if n > 0 && (event.fflags & (libc::NOTE_DELETE | libc::NOTE_RENAME)) != 0 {
                    seen.clear();
                    break; // Re-open if directory was recreated
                }
            } else {
                let err = std::io::Error::last_os_error();
                if err.raw_os_error() != Some(libc::EINTR) {
                    break;
                }
            }
        }

        unsafe {
            libc::close(kq);
            libc::close(dir_fd);
        }
    }
}

#[cfg(not(target_os = "macos"))]
fn watch_loop(
    dir: &Path,
    mut seen: HashMap<OsString, (u64, u64, u64)>,
    stop: &AtomicBool,
    subscribers: &Mutex<Vec<Subscriber>>,
) {
    while !stop.load(Ordering::Acquire) {
        if dir.is_dir() {
            scan_for_new_files(dir, &mut seen, subscribers);
        } else {
            seen.clear();
        }
        thread::sleep(Duration::from_millis(50));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn choice_and_effective_policy() {
        assert_eq!(parse_printer_choice("on"), Ok(true));
        assert_eq!(parse_printer_choice("off"), Ok(false));
        assert!(parse_printer_choice("maybe").is_err());

        assert!(printer_effective(None, true, true));
        assert!(printer_effective(Some("on"), true, true));
        assert!(!printer_effective(Some("off"), true, true));
        assert!(!printer_effective(Some("on"), false, true));
        assert!(!printer_effective(Some("on"), true, false));
    }

    #[test]
    fn validate_printer_dir_rejects_prefs_injection_and_relative_paths() {
        assert_eq!(validate_printer_dir(""), Ok(None));
        assert_eq!(validate_printer_dir("   "), Ok(None));
        assert!(validate_printer_dir("relative/path").is_err());
        assert!(validate_printer_dir("/tmp/evil\nextfs /").is_err());
        assert!(validate_printer_dir("/tmp/evil\rbar").is_err());
        assert!(validate_printer_dir("/tmp/evil\0bar").is_err());
        assert_eq!(
            validate_printer_dir("/tmp/nonexistent-ss-prints-dir"),
            Ok(Some("/tmp/nonexistent-ss-prints-dir".into()))
        );
    }

    #[test]
    fn ghostscript_detection_respects_explicit_path() {
        assert_eq!(
            detect_ghostscript_in_path(Some(OsStr::new("/nonexistent-gs-test-dir"))),
            None
        );

        let dir = std::env::temp_dir().join(format!("ss-gs-detect-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let fake_gs = dir.join("gs");
        std::fs::write(&fake_gs, "#!/bin/sh\nexit 0\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&fake_gs, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        assert_eq!(
            detect_ghostscript_in_path(Some(dir.as_os_str())),
            Some(fake_gs)
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn output_watcher_detects_new_pdf_ignores_symlinks_zero_byte_and_deduplicates_across_vms() {
        let dir = std::env::temp_dir().join(format!("ss-printer-watch-{}", std::process::id()));
        let outside = std::env::temp_dir().join(format!("ss-printer-outside-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let _ = std::fs::remove_file(&outside);
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(&outside, b"%PDF-1.4 outside\n").unwrap();
        std::fs::write(dir.join("PreExisting.pdf"), b"%PDF-1.4\n").unwrap();

        let events = Arc::new(Mutex::new(Vec::<PrintJobSavedEvent>::new()));
        let ev1 = Arc::clone(&events);
        let ev2 = Arc::clone(&events);

        // Two VMs watching the same folder must share one watcher and never double-fire.
        let _g1 = VmWatcherGuard::start("vm-1".into(), dir.clone(), false, move |ev| {
            ev1.lock().unwrap().push(ev);
        });
        let _g2 = VmWatcherGuard::start("vm-2".into(), dir.clone(), false, move |ev| {
            ev2.lock().unwrap().push(ev);
        });

        thread::sleep(Duration::from_millis(150));
        // Dotfile, symlink, and 0-byte file must all be ignored.
        std::fs::write(dir.join(".sheepstation-pdf-tmp.pdf"), b"%PDF-1.4\n").unwrap();
        #[cfg(unix)]
        let _ = std::os::unix::fs::symlink(&outside, dir.join("Symlink.pdf"));
        std::fs::write(dir.join("ZeroByte.pdf"), b"").unwrap();
        std::fs::write(dir.join("Notes.pdf"), b"%PDF-1.4\n").unwrap();
        std::fs::write(dir.join("Fallback.ps"), b"%!PS\n").unwrap();

        let deadline = std::time::Instant::now() + Duration::from_secs(3);
        while std::time::Instant::now() < deadline {
            if events.lock().unwrap().len() >= 2 {
                break;
            }
            thread::sleep(Duration::from_millis(50));
        }

        // Delete and recreate Notes.pdf to verify reprint detection (inode tracking + pruning).
        std::fs::remove_file(dir.join("Notes.pdf")).unwrap();
        thread::sleep(Duration::from_millis(350));
        std::fs::write(dir.join("Notes.pdf"), b"%PDF-1.4 reprinted\n").unwrap();

        let deadline2 = std::time::Instant::now() + Duration::from_secs(3);
        while std::time::Instant::now() < deadline2 {
            if events.lock().unwrap().len() >= 3 {
                break;
            }
            thread::sleep(Duration::from_millis(50));
        }

        drop(_g1);
        drop(_g2);
        thread::sleep(Duration::from_millis(100));

        let mut got = events.lock().unwrap().clone();
        got.sort_by(|a, b| a.filename.cmp(&b.filename));
        let names: Vec<&str> = got.iter().map(|e| e.filename.as_str()).collect();
        assert_eq!(names, vec!["Fallback.ps", "Notes.pdf", "Notes.pdf"]);
        assert_eq!(got[0].format, "ps");
        assert_eq!(got[1].format, "pdf");
        assert_eq!(got[2].format, "pdf");

        let _ = std::fs::remove_dir_all(&dir);
        let _ = std::fs::remove_file(&outside);
    }

    #[test]
    fn output_watcher_detects_file_written_after_zero_byte_create() {
        let dir = std::env::temp_dir().join(format!("ss-printer-zero-byte-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let events = Arc::new(Mutex::new(Vec::<PrintJobSavedEvent>::new()));
        let ev = Arc::clone(&events);
        let _guard = VmWatcherGuard::start("vm-zero-byte".into(), dir.clone(), false, move |e| {
            ev.lock().unwrap().push(e);
        });

        thread::sleep(Duration::from_millis(100));
        // Separate open(O_CREAT) at 0 bytes from write(): dir_fd receives NOTE_WRITE only at create.
        let mut f = std::fs::File::create(dir.join("Deferred.pdf")).unwrap();
        thread::sleep(Duration::from_millis(200));

        use std::io::Write;
        f.write_all(b"%PDF-1.4 delayed\n").unwrap();
        f.flush().unwrap();
        drop(f);

        let deadline = std::time::Instant::now() + Duration::from_secs(3);
        while std::time::Instant::now() < deadline {
            if !events.lock().unwrap().is_empty() {
                break;
            }
            thread::sleep(Duration::from_millis(50));
        }

        drop(_guard);
        let got = events.lock().unwrap().clone();
        let names: Vec<&str> = got.iter().map(|e| e.filename.as_str()).collect();
        assert_eq!(names, vec!["Deferred.pdf"]);
        assert_eq!(got[0].format, "pdf");

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn recent_print_allowlist_refuses_untracked_and_symlink_paths() {
        let dir = std::env::temp_dir().join(format!("ss-printer-recent-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let untracked = dir.join("Untracked.pdf");
        std::fs::write(&untracked, b"%PDF-1.4\n").unwrap();
        assert!(verify_recent_print_path(&untracked.to_string_lossy()).is_err());

        let tracked = dir.join("Tracked.pdf");
        std::fs::write(&tracked, b"%PDF-1.4\n").unwrap();
        let tracked_id = file_identity(&std::fs::symlink_metadata(&tracked).unwrap());
        record_recent_print(&tracked, tracked_id);
        let (verified, fmt) = verify_recent_print_path(&tracked.to_string_lossy()).unwrap();
        assert_eq!(verified, tracked);
        assert_eq!(fmt, "pdf");

        // Replacing a recorded file with a brand-new inode must be refused.
        let swapped = dir.join("Swapped.pdf");
        std::fs::write(&swapped, b"%PDF-1.4\n").unwrap();
        let swapped_id = file_identity(&std::fs::symlink_metadata(&swapped).unwrap());
        record_recent_print(&swapped, swapped_id);
        std::fs::remove_file(&swapped).unwrap();
        std::fs::write(&swapped, b"%PDF-1.4 replacement\n").unwrap();
        // On filesystems that may reuse an inode immediately, force a distinct inode by
        // holding a sibling file open before creating the replacement if needed.
        if file_identity(&std::fs::symlink_metadata(&swapped).unwrap()) != swapped_id {
            assert!(verify_recent_print_path(&swapped.to_string_lossy()).is_err());
        }

        // Raw .ps files must be refused by open_recent_print (Finder-only).
        let tracked_ps = dir.join("Tracked.ps");
        std::fs::write(&tracked_ps, b"%!PS-Adobe-3.0\n").unwrap();
        let ps_id = file_identity(&std::fs::symlink_metadata(&tracked_ps).unwrap());
        record_recent_print(&tracked_ps, ps_id);
        assert!(open_recent_print(&tracked_ps.to_string_lossy()).is_err());

        // Replacing a previously recorded file with a symlink must be refused.
        #[cfg(unix)]
        {
            std::fs::remove_file(&tracked).unwrap();
            std::os::unix::fs::symlink(&untracked, &tracked).unwrap();
            assert!(verify_recent_print_path(&tracked.to_string_lossy()).is_err());
        }

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn packaged_finder_path_matches_launchd_default_for_homebrew_fallback() {
        assert!(is_launchd_minimal_path(Some(OsStr::new(LAUNCHD_DEFAULT_PATH))));
        assert!(is_launchd_minimal_path(Some(OsStr::new(
            "/Applications/SheepStation.app/Contents/Resources/python/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        ))));
        assert!(!is_launchd_minimal_path(Some(OsStr::new("/usr/bin:/bin"))));
        assert!(!is_launchd_minimal_path(Some(OsStr::new(
            "relative/Contents/Resources/python/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        ))));

        // NS_PRINTER_GS_DIR invalid values fail closed (matching C++ default_managed_gs_path).
        assert_eq!(managed_ghostscript_dir_from(Some(OsStr::new("off"))), None);
        assert_eq!(managed_ghostscript_dir_from(Some(OsStr::new("relative/dir"))), None);
        assert_eq!(managed_ghostscript_dir_from(Some(OsStr::new("/tmp/bad\ndir"))), None);
        assert_eq!(
            managed_ghostscript_dir_from(Some(OsStr::new(" /tmp/custom-gs "))),
            Some(PathBuf::from("/tmp/custom-gs"))
        );
    }

    fn spawn_single_shot_http_server(body: Vec<u8>) -> (String, JoinHandle<()>) {
        use std::io::{Read, Write};
        use std::net::TcpListener;

        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let url = format!("http://127.0.0.1:{}/converter.tar.gz", addr.port());
        let handle = thread::spawn(move || {
            if let Ok((mut stream, _)) = listener.accept() {
                let mut req_buf = [0u8; 1024];
                let _ = stream.read(&mut req_buf);
                let header = format!(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/gzip\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    body.len()
                );
                let _ = stream.write_all(header.as_bytes());
                let _ = stream.write_all(&body);
                let _ = stream.flush();
            }
        });
        (url, handle)
    }

    fn build_test_tar_gz(staging_root: &Path, archive_out: &Path, entries: &[&str]) -> Vec<u8> {
        let mut cmd = std::process::Command::new("/usr/bin/tar");
        cmd.arg("-czf").arg(archive_out).arg("-C").arg(staging_root);
        for entry in entries {
            cmd.arg(entry);
        }
        let status = cmd.status().unwrap();
        assert!(status.success(), "tar -czf failed");
        std::fs::read(archive_out).unwrap()
    }

    fn make_test_manifest(url: String, sha256: String, bytes: u64) -> PdfConverterManifest {
        let mut targets = HashMap::new();
        targets.insert(
            "aarch64-macos".to_string(),
            PdfConverterTarget { url, sha256, bytes },
        );
        PdfConverterManifest {
            schema_version: 1,
            version: "10.08.0-test".to_string(),
            license: "AGPL-3.0-only".to_string(),
            license_url: "https://www.gnu.org/licenses/agpl-3.0.html".to_string(),
            source_url: String::new(),
            source_sha512: String::new(),
            targets,
        }
    }

    #[test]
    fn bundled_manifest_parses_cleanly() {
        let m = load_bundled_converter_manifest().unwrap();
        assert_eq!(m.schema_version, 1);
        assert_eq!(m.license, "AGPL-3.0-only");
        let target = m.targets.get("aarch64-macos").expect("aarch64-macos target missing");
        assert!(
            target_is_pinned(target, false),
            "aarch64-macos PDF converter target must carry a pinned HTTPS URL and 64-hex SHA-256"
        );
    }

    #[test]
    #[ignore = "requires live HTTPS access to the published GitHub Release asset"]
    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    fn live_bundled_manifest_downloads_verifies_and_removes() {
        let m = load_bundled_converter_manifest().unwrap();
        let base = std::env::temp_dir().join(format!("ss-gs-live-https-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let install_root = base.join("tools").join("ghostscript");

        install_pdf_converter_with(&m, &install_root, false).unwrap();
        let gs = managed_ghostscript_bin_in(&install_root).expect("installed bin/gs missing");
        assert!(install_root.join("LICENSE").is_file());
        assert!(install_root.join("COPYING").is_file());
        assert!(install_root.join("MANIFEST.json").is_file());
        assert_eq!(read_managed_stamp_version(&install_root).as_deref(), Some(m.version.as_str()));

        // Convert a real PostScript test snippet to PDF with the downloaded binary.
        let ps_path = base.join("in.ps");
        let pdf_path = base.join("out.pdf");
        std::fs::write(
            &ps_path,
            "%!PS-Adobe-3.0\n/Helvetica findfont 14 scalefont setfont\n72 720 moveto (Live HTTPS PDF OK) show\nshowpage\n%%EOF\n",
        )
        .unwrap();
        let status = std::process::Command::new(&gs)
            .args(["-P-", "-dSAFER", "-dBATCH", "-dNOPAUSE", "-dQUIET", "-sDEVICE=pdfwrite"])
            .arg(format!("-sOutputFile={}", pdf_path.display()))
            .arg("-f")
            .arg(&ps_path)
            .status()
            .unwrap();
        assert!(status.success(), "downloaded gs failed pdfwrite conversion");
        assert!(std::fs::read(&pdf_path).unwrap().starts_with(b"%PDF-"));

        remove_pdf_converter_in(&install_root).unwrap();
        assert!(!install_root.exists());
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn managed_ghostscript_status_precedence_and_symlink_rejection() {
        let base = std::env::temp_dir().join(format!("ss-gs-status-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let sys_dir = base.join("sys");
        let managed_root = base.join("managed");
        std::fs::create_dir_all(&sys_dir).unwrap();
        std::fs::create_dir_all(managed_root.join("bin")).unwrap();

        let managed_gs = managed_root.join("bin").join("gs");
        std::fs::write(&managed_gs, "#!/bin/sh\nexit 0\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&managed_gs, std::fs::Permissions::from_mode(0o755)).unwrap();
        }

        // Hidden system PATH -> falls back to managed.
        let st = ghostscript_status_with(
            Some(OsStr::new("/nonexistent-path")),
            Some(&managed_root),
            None,
        );
        assert!(st.available);
        assert_eq!(st.source, "managed");
        assert!(st.managed_installed);

        // System PATH has gs -> system takes precedence over managed.
        let sys_gs = sys_dir.join("gs");
        std::fs::write(&sys_gs, "#!/bin/sh\nexit 0\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&sys_gs, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        let st_sys = ghostscript_status_with(
            Some(sys_dir.as_os_str()),
            Some(&managed_root),
            None,
        );
        assert!(st_sys.available);
        assert_eq!(st_sys.source, "system");
        assert!(st_sys.managed_installed);

        // Symlink at managed bin/gs must be refused.
        #[cfg(unix)]
        {
            std::fs::remove_file(&managed_gs).unwrap();
            std::os::unix::fs::symlink(&sys_gs, &managed_gs).unwrap();
            assert_eq!(managed_ghostscript_bin_in(&managed_root), None);
        }

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn tar_listing_validator_rejects_traversal_and_unexpected_files() {
        assert!(validate_converter_tar_listing("bin/\nbin/gs\nLICENSE\nMANIFEST.json\n").is_ok());
        assert!(validate_converter_tar_listing("./bin/gs\n./LICENSE\n").is_ok());
        assert!(validate_converter_tar_listing("LICENSE\n").is_err());
        assert!(validate_converter_tar_listing("../evil\nbin/gs\n").is_err());
        assert!(validate_converter_tar_listing("/etc/passwd\nbin/gs\n").is_err());
        assert!(validate_converter_tar_listing("bin/gs\nbin/extra.sh\n").is_err());
    }

    #[test]
    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    fn converter_install_verify_smoke_and_remove_round_trip() {
        let base = std::env::temp_dir().join(format!("ss-gs-install-ok-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let src_dir = base.join("src");
        let install_root = base.join("install").join("ghostscript");
        std::fs::create_dir_all(src_dir.join("bin")).unwrap();
        std::fs::write(src_dir.join("bin").join("gs"), "#!/bin/sh\nexit 0\n").unwrap();
        std::fs::write(src_dir.join("LICENSE"), "AGPL-3.0-only\n").unwrap();
        std::fs::write(src_dir.join("MANIFEST.json"), "{}\n").unwrap();
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(
                src_dir.join("bin").join("gs"),
                std::fs::Permissions::from_mode(0o755),
            )
            .unwrap();
        }
        let archive_path = base.join("pkg.tar.gz");
        let body = build_test_tar_gz(&src_dir, &archive_path, &["bin/gs", "LICENSE", "MANIFEST.json"]);
        let sha = sha256_file_hex(&archive_path).unwrap();

        let (url, server) = spawn_single_shot_http_server(body.clone());
        let manifest = make_test_manifest(url, sha.clone(), body.len() as u64);

        // Non-HTTPS URL must fail when allow_loopback_http is false.
        assert!(install_pdf_converter_with(&manifest, &install_root, false).is_err());
        assert!(!install_root.exists());

        // Succeeds with loopback HTTP test override.
        install_pdf_converter_with(&manifest, &install_root, true).unwrap();
        let _ = server.join();
        assert!(managed_ghostscript_bin_in(&install_root).is_some());
        assert_eq!(
            read_managed_stamp_version(&install_root).as_deref(),
            Some("10.08.0-test")
        );

        // Unpinned manifest must fail closed.
        let unpinned = make_test_manifest("https://example.com/gs.tar.gz".into(), String::new(), 0);
        assert!(install_pdf_converter_with(&unpinned, &install_root, false).is_err());

        // Remove cleans up install_root.
        remove_pdf_converter_in(&install_root).unwrap();
        assert!(!install_root.exists());

        // Remove refuses symlinks.
        let outside = base.join("outside-keep");
        std::fs::create_dir_all(&outside).unwrap();
        std::fs::create_dir_all(install_root.parent().unwrap()).unwrap();
        std::os::unix::fs::symlink(&outside, &install_root).unwrap();
        assert!(remove_pdf_converter_in(&install_root).is_err());
        assert!(outside.exists());

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    fn converter_install_fails_closed_on_sha_mismatch_and_symlink_member() {
        let base = std::env::temp_dir().join(format!("ss-gs-install-bad-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let src_dir = base.join("src");
        let install_root = base.join("install").join("ghostscript");
        std::fs::create_dir_all(src_dir.join("bin")).unwrap();
        std::fs::write(src_dir.join("bin").join("gs"), "#!/bin/sh\nexit 0\n").unwrap();
        let archive_path = base.join("good.tar.gz");
        let body = build_test_tar_gz(&src_dir, &archive_path, &["bin/gs"]);

        // 1) SHA-256 mismatch must leave install_root untouched.
        let (url, server) = spawn_single_shot_http_server(body.clone());
        let bad_manifest = make_test_manifest(url, "0".repeat(64), body.len() as u64);
        let err = install_pdf_converter_with(&bad_manifest, &install_root, true).unwrap_err();
        let _ = server.join();
        assert!(err.contains("SHA-256"), "unexpected error: {err}");
        assert!(!install_root.exists());

        // 2) Archive containing symlink at bin/gs must be refused even with matching SHA-256.
        let sym_src = base.join("sym_src");
        std::fs::create_dir_all(sym_src.join("bin")).unwrap();
        std::os::unix::fs::symlink("/bin/sh", sym_src.join("bin").join("gs")).unwrap();
        let sym_archive = base.join("sym.tar.gz");
        let sym_body = build_test_tar_gz(&sym_src, &sym_archive, &["bin/gs"]);
        let sym_sha = sha256_file_hex(&sym_archive).unwrap();
        let (url2, server2) = spawn_single_shot_http_server(sym_body.clone());
        let sym_manifest = make_test_manifest(url2, sym_sha, sym_body.len() as u64);
        let err2 = install_pdf_converter_with(&sym_manifest, &install_root, true).unwrap_err();
        let _ = server2.join();
        assert!(err2.contains("regular file"), "unexpected error: {err2}");
        assert!(!install_root.exists());

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn watcher_updates_open_preview_flag_live_for_matching_subscriber() {
        let dir = std::env::temp_dir().join(format!("ss-printer-live-toggle-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let guard1 = VmWatcherGuard::start("vm-a".into(), dir.clone(), false, |_| {});
        let guard2 = VmWatcherGuard::start("vm-b".into(), dir.clone(), true, |_| {});

        guard1.set_open_preview(true);
        guard2.set_open_preview(false);

        {
            let pool = global_watcher_pool().lock().unwrap();
            let key = normalize_watch_key(&dir);
            let subs = pool.dirs.get(&key).unwrap().subscribers.lock().unwrap();
            let sub_a = subs.iter().find(|s| s.vm_id == "vm-a").unwrap();
            let sub_b = subs.iter().find(|s| s.vm_id == "vm-b").unwrap();
            assert!(sub_a.open_preview, "vm-a open_preview should update live to true");
            assert!(!sub_b.open_preview, "vm-b open_preview should update live to false");
        }

        drop(guard1);
        drop(guard2);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn cups_printer_name_validation_accepts_safe_names_and_rejects_option_injection() {
        assert!(validate_cups_printer_name("HP_LaserJet-4.local").is_ok());
        assert!(validate_cups_printer_name("_10_200_24_240").is_ok());
        assert!(validate_cups_printer_name("Printer1").is_ok());

        for bad in [
            "",
            "-",
            "-o",
            "-d",
            "-evil",
            "bad/name",
            "bad name",
            "bad;id",
            "bad:name",
            "bad\nname",
        ] {
            assert!(
                validate_cups_printer_name(bad).is_err(),
                "expected invalid printer name to be rejected: {bad:?}"
            );
        }
    }

    #[test]
    fn list_cups_printers_parses_lpstat_output_and_handles_missing_nonzero_and_timeout() {
        let base = std::env::temp_dir().join(format!("ss-lpstat-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();

        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;

            // 1) Missing binary -> graceful empty fallback.
            assert_eq!(
                list_cups_printers_with(&base.join("missing-lpstat"), Duration::from_secs(1)),
                Vec::<String>::new()
            );

            // 2) Valid output with blank lines, duplicates, and an unsafe entry filtered out.
            let ok_lpstat = base.join("lpstat-ok");
            std::fs::write(
                &ok_lpstat,
                "#!/bin/sh\nprintf 'HP_OfficeJet_200\\n\\n-bad-flag\\n000:unsafe\\n_10_200_24_240\\nHP_OfficeJet_200\\n'\n",
            )
            .unwrap();
            std::fs::set_permissions(&ok_lpstat, std::fs::Permissions::from_mode(0o755)).unwrap();
            assert_eq!(
                list_cups_printers_with(&ok_lpstat, Duration::from_secs(2)),
                vec!["HP_OfficeJet_200".to_string(), "_10_200_24_240".to_string()]
            );

            // 3) Non-zero exit -> empty list.
            let fail_lpstat = base.join("lpstat-fail");
            std::fs::write(&fail_lpstat, "#!/bin/sh\nexit 1\n").unwrap();
            std::fs::set_permissions(&fail_lpstat, std::fs::Permissions::from_mode(0o755)).unwrap();
            assert_eq!(
                list_cups_printers_with(&fail_lpstat, Duration::from_secs(2)),
                Vec::<String>::new()
            );

            // 4) Hanging binary -> bounded timeout returns empty list quickly.
            let hang_lpstat = base.join("lpstat-hang");
            std::fs::write(&hang_lpstat, "#!/bin/sh\nexec sleep 5\n").unwrap();
            std::fs::set_permissions(&hang_lpstat, std::fs::Permissions::from_mode(0o755)).unwrap();
            let started = std::time::Instant::now();
            assert_eq!(
                list_cups_printers_with(&hang_lpstat, Duration::from_millis(150)),
                Vec::<String>::new()
            );
            assert!(
                started.elapsed() < Duration::from_secs(2),
                "list_cups_printers_with exceeded bounded timeout"
            );
        }

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn print_pdf_to_cups_builds_safe_argv_and_blocks_traversal_symlink_non_pdf_and_flag_injection() {
        let base = std::env::temp_dir().join(format!("ss-cups-lp-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let allowed_dir = base.join("prints");
        let outside_dir = base.join("outside");
        std::fs::create_dir_all(&allowed_dir).unwrap();
        std::fs::create_dir_all(&outside_dir).unwrap();

        let valid_pdf = allowed_dir.join("Drawing.pdf");
        std::fs::write(&valid_pdf, b"%PDF-1.4\n").unwrap();
        let non_pdf = allowed_dir.join("Raw.ps");
        std::fs::write(&non_pdf, b"%!PS-Adobe-3.0\n").unwrap();
        let outside_pdf = outside_dir.join("Secret.pdf");
        std::fs::write(&outside_pdf, b"%PDF-1.4 outside\n").unwrap();

        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;

            let escaped_symlink = allowed_dir.join("Escape.pdf");
            std::os::unix::fs::symlink(&outside_pdf, &escaped_symlink).unwrap();

            let argv_log = base.join("lp-argv.log");
            let fake_lp = base.join("fake-lp");
            std::fs::write(
                &fake_lp,
                format!(
                    "#!/bin/sh\n: > \"{}\"\nfor arg in \"$@\"; do printf '%s\\n' \"$arg\" >> \"{}\"; done\nexit 0\n",
                    argv_log.display(),
                    argv_log.display()
                ),
            )
            .unwrap();
            std::fs::set_permissions(&fake_lp, std::fs::Permissions::from_mode(0o755)).unwrap();

            let canonical_pdf = std::fs::canonicalize(&valid_pdf).unwrap();
            let canonical_str = canonical_pdf.to_string_lossy().into_owned();

            // 1) Explicit printer -> ["-d", name, "--", canonical_pdf]
            print_pdf_to_cups_with(&fake_lp, &valid_pdf, Some("Studio_Plotter-1"), &allowed_dir)
                .unwrap();
            let args1: Vec<String> = std::fs::read_to_string(&argv_log)
                .unwrap()
                .lines()
                .map(String::from)
                .collect();
            assert_eq!(args1, vec!["-d", "Studio_Plotter-1", "--", &canonical_str]);

            // 2) Default printer (None) -> ["--", canonical_pdf]
            let _ = std::fs::remove_file(&argv_log);
            print_pdf_to_cups_with(&fake_lp, &valid_pdf, None, &allowed_dir).unwrap();
            let args2: Vec<String> = std::fs::read_to_string(&argv_log)
                .unwrap()
                .lines()
                .map(String::from)
                .collect();
            assert_eq!(args2, vec!["--", &canonical_str]);

            // 3) Reject option-injected printer names, traversal, escaping symlink, and non-.pdf.
            let _ = std::fs::remove_file(&argv_log);
            assert!(print_pdf_to_cups_with(&fake_lp, &valid_pdf, Some("-o"), &allowed_dir).is_err());
            assert!(print_pdf_to_cups_with(&fake_lp, &valid_pdf, Some(""), &allowed_dir).is_err());
            assert!(
                print_pdf_to_cups_with(
                    &fake_lp,
                    &allowed_dir.join("../outside/Secret.pdf"),
                    None,
                    &allowed_dir
                )
                .is_err()
            );
            assert!(print_pdf_to_cups_with(&fake_lp, &escaped_symlink, None, &allowed_dir).is_err());
            assert!(print_pdf_to_cups_with(&fake_lp, &non_pdf, None, &allowed_dir).is_err());
            assert!(print_pdf_to_cups_with(&fake_lp, &allowed_dir, None, &allowed_dir).is_err());
            assert!(
                !argv_log.exists(),
                "rejected print calls must never spawn lp"
            );

            // 4) Non-zero lp exit surfaces error.
            let failing_lp = base.join("failing-lp");
            std::fs::write(&failing_lp, "#!/bin/sh\necho 'lp: printer offline' >&2\nexit 1\n")
                .unwrap();
            std::fs::set_permissions(&failing_lp, std::fs::Permissions::from_mode(0o755))
                .unwrap();
            let err =
                print_pdf_to_cups_with(&failing_lp, &valid_pdf, Some("Studio_Plotter-1"), &allowed_dir)
                    .unwrap_err();
            assert!(err.contains("printer offline"), "unexpected err: {err}");
        }

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn architectural_ppd_assets_cover_large_format_sizes_and_register_in_guest_tools_manifest() {
        let printer_dir = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/guest-tools/sheepstation-printer");
        let arch_ppd_path = printer_dir.join("SheepStation Architectural");
        let arch_ppd = std::fs::read_to_string(&arch_ppd_path)
            .expect("SheepStation Architectural PPD must exist beside SheepStation PDF");

        assert!(arch_ppd.contains("*PPD-Adobe: \"4.3\""));
        for (size_name, dims) in [
            ("Tabloid", "792 1224"),
            ("ArchC", "1296 1728"),
            ("ArchD", "1728 2592"),
            ("ArchE", "2592 3456"),
        ] {
            assert!(
                arch_ppd.contains(&format!("*PageSize {size_name}/")),
                "missing *PageSize for {size_name}"
            );
            assert!(
                arch_ppd.contains(&format!("*PageRegion {size_name}/")),
                "missing *PageRegion for {size_name}"
            );
            assert!(
                arch_ppd.contains(&format!("*ImageableArea {size_name}/")),
                "missing *ImageableArea for {size_name}"
            );
            assert!(
                arch_ppd.contains(&format!("*PaperDimension {size_name}/"))
                    && arch_ppd.contains(dims),
                "missing *PaperDimension {dims} for {size_name}"
            );
        }

        let manifest_path = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/guest-tools/guest-tools.json");
        let manifest_bytes = std::fs::read(&manifest_path).unwrap();
        let manifest = crate::guest_tools::Manifest::parse(&manifest_bytes).unwrap();
        let printer_comp = manifest
            .components
            .iter()
            .find(|c| c.id == "sheepstation-printer")
            .unwrap();
        assert!(
            printer_comp
                .files
                .iter()
                .any(|f| f.source.as_deref() == Some("sheepstation-printer/SheepStation Architectural")),
            "guest-tools.json sheepstation-printer component must list SheepStation Architectural PPD"
        );
    }
}
