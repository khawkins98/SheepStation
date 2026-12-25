//! Optional UnClassic Linux runtime manifest verification, download, and path discovery
//! modeled on `printer.rs` (`pdf-converter.json`): pinned HTTPS SHA-256 verification,
//! tar entry allowlisting, symlink-safe atomic staging, and GPLv2 attribution metadata.

use std::collections::HashMap;
use std::ffi::OsStr;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};

#[cfg(feature = "unclassic-dev")]
pub const UNCLASSIC_KIT_ENV: &str = "NS_UNCLASSIC_KIT";
const MAX_RUNTIME_ARCHIVE_BYTES_U64: u64 = 2 * 1024 * 1024 * 1024; // 2 GiB
const MAX_RUNTIME_ARCHIVE_BYTES: &str = "2147483648";
const BUNDLED_RUNTIME_MANIFEST_JSON: &str = include_str!("../../src-tauri/unclassic-runtime.json");

#[derive(Debug, Clone, serde::Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct RuntimeTarget {
    pub url: String,
    pub sha256: String,
    #[serde(default)]
    pub bytes: u64,
}

#[derive(Debug, Clone, serde::Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct RuntimeManifest {
    pub schema_version: u32,
    pub version: String,
    pub license: String,
    #[serde(default)]
    pub license_url: String,
    #[serde(default)]
    pub source_url: String,
    #[serde(default)]
    pub source_sha512: String,
    pub targets: HashMap<String, RuntimeTarget>,
}

#[derive(Debug, Clone, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "camelCase")]
struct RuntimeStamp {
    version: String,
    license: String,
    license_url: String,
    source_url: String,
    source_sha512: String,
    archive_sha256: String,
    supervisor_sha256: String,
    url: String,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RuntimeInstallProgress {
    pub phase: String,
    pub downloaded_bytes: u64,
    pub total_bytes: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RuntimeStatus {
    pub available: bool,
    pub managed_installed: bool,
    pub installer_available: bool,
    pub version: String,
    pub license: String,
    pub license_url: String,
    pub source_url: String,
    pub installer_bytes: u64,
    pub path: Option<String>,
    pub backend_krun_available: bool,
    #[serde(default)]
    pub active_unclassic_mac: bool,
}

fn current_runtime_target_key() -> Option<&'static str> {
    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    {
        Some("aarch64-macos")
    }
    #[cfg(not(all(target_os = "macos", target_arch = "aarch64")))]
    {
        None
    }
}

pub fn load_bundled_runtime_manifest() -> Result<RuntimeManifest, String> {
    let manifest: RuntimeManifest = serde_json::from_str(BUNDLED_RUNTIME_MANIFEST_JSON)
        .map_err(|e| format!("Invalid bundled UnClassic runtime manifest: {e}"))?;
    if manifest.schema_version != 1 {
        return Err(format!(
            "Unsupported UnClassic runtime manifest schema version: {}",
            manifest.schema_version
        ));
    }
    Ok(manifest)
}

fn is_valid_sha256_hex(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit())
}

fn target_is_pinned(target: &RuntimeTarget, allow_loopback_http: bool) -> bool {
    let url = target.url.trim();
    if url.is_empty() || url.bytes().any(|b| b <= 0x20 || b == 0x7f) {
        return false;
    }
    let scheme_ok = url.starts_with("https://")
        || (allow_loopback_http && url.starts_with("http://127.0.0.1:"));
    scheme_ok && is_valid_sha256_hex(target.sha256.trim())
}

/// Resolve the managed UnClassic runtime directory
/// (`~/Library/Application Support/SheepStation/tools/unclassic`), plus explicit override in dev builds.
pub fn managed_runtime_dir_from(env_val: Option<&OsStr>) -> Option<PathBuf> {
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
        // Foundation's CFFIXED_USER_HOME does not redirect dirs::data_dir(). Keep
        // acceptance and unit-test runs isolated inside the overridden library so
        // they neither read nor mutate the user's real Application Support runtime.
        if let Some(library) = crate::vm::overridden_library_dir() {
            return Some(library.join("tools").join("unclassic"));
        }
        dirs::data_dir().map(|d| d.join("SheepStation").join("tools").join("unclassic"))
    }
    #[cfg(not(target_os = "macos"))]
    {
        None
    }
}

pub fn managed_runtime_dir() -> Option<PathBuf> {
    #[cfg(any(test, feature = "test-support"))]
    if let Some(override_dir) = test_support::current_managed_runtime_override() {
        return override_dir;
    }
    #[cfg(feature = "unclassic-dev")]
    {
        return managed_runtime_dir_from(std::env::var_os(UNCLASSIC_KIT_ENV).as_deref());
    }
    #[cfg(not(feature = "unclassic-dev"))]
    {
        managed_runtime_dir_from(None)
    }
}

fn check_dir_no_symlink(path: &Path) -> bool {
    std::fs::symlink_metadata(path).is_ok_and(|meta| meta.file_type().is_dir())
}

fn check_regular_no_symlink(path: &Path, need_exec: bool) -> bool {
    let Ok(meta) = std::fs::symlink_metadata(path) else {
        return false;
    };
    if !meta.file_type().is_file() {
        return false;
    }
    if !need_exec {
        return true;
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        (meta.permissions().mode() & 0o111) != 0
    }
    #[cfg(not(unix))]
    {
        true
    }
}

/// Verify all required UnClassic runtime kit files exist as regular non-symlink files.
pub fn managed_runtime_valid_in(root: &Path) -> bool {
    if !check_dir_no_symlink(root) {
        return false;
    }
    let deb = root.join("debian");
    let qemu = root.join("qemu");
    let qemu_bin = qemu.join("bin");
    if !check_dir_no_symlink(&deb)
        || !check_dir_no_symlink(&qemu)
        || !check_dir_no_symlink(&qemu_bin)
    {
        return false;
    }
    check_regular_no_symlink(&root.join("uc-supervisor"), true)
        && check_regular_no_symlink(&root.join("uc-egress"), true)
        && check_regular_no_symlink(&root.join("UnClassic.dsk"), false)
        && check_regular_no_symlink(&deb.join("appliance.qcow2"), false)
        && check_regular_no_symlink(&deb.join("vmlinuz"), false)
        && check_regular_no_symlink(&deb.join("initrd.img"), false)
        && check_regular_no_symlink(&deb.join("metadata.json"), false)
        && check_regular_no_symlink(&qemu_bin.join("qemu-system-aarch64"), true)
}

/// Check whether optional libkrun 16 KiB + relocatable Venus ICD runtime files exist without symlinks.
pub fn krun_backend_valid_in(root: &Path) -> bool {
    let deb = root.join("debian");
    let krun_lib = root.join("krun").join("lib");
    let icd_dir = root.join("krun").join("share").join("vulkan").join("icd.d");
    let has_molten = check_regular_no_symlink(&icd_dir.join("MoltenVK_icd.json"), false)
        && check_regular_no_symlink(&krun_lib.join("libMoltenVK.dylib"), true);
    let has_kosmic =
        check_regular_no_symlink(&icd_dir.join("kosmickrisp_mesa_icd.aarch64.json"), false)
            && check_regular_no_symlink(&krun_lib.join("libvulkan_kosmickrisp.dylib"), true);
    check_regular_no_symlink(&root.join("uc-krun"), true)
        && check_regular_no_symlink(&deb.join("vmlinuz-16k"), false)
        && check_regular_no_symlink(&deb.join("initrd-16k.img"), false)
        && check_regular_no_symlink(&krun_lib.join("libkrun.1.dylib"), true)
        && check_regular_no_symlink(&krun_lib.join("libvulkan.1.dylib"), true)
        && (has_molten || has_kosmic)
}

/// Resolve an installed UnClassic kit root on macOS.
#[cfg(target_os = "macos")]
pub fn resolved_runtime_dir() -> Option<PathBuf> {
    let root = managed_runtime_dir()?;
    managed_runtime_valid_in(&root).then_some(root)
}

// The local stamp is display metadata. Never trust a URL from a writable
// kit, or let a damaged stamp consume unbounded memory on a settings refresh.
fn installed_version(root: &Path) -> Option<String> {
    use std::io::Read;
    let path = root.join("stamp.json");
    if !check_regular_no_symlink(&path, false) {
        return None;
    }
    let mut bytes = Vec::new();
    std::fs::File::open(path).ok()?.take(16385).read_to_end(&mut bytes).ok()?;
    if bytes.len() > 16384 {
        return None;
    }
    let version = serde_json::from_slice::<RuntimeStamp>(&bytes).ok()?.version;
    let valid = version.split('.').count() == 3 && version.split('.').all(|field| {
        !field.is_empty() && field.len() <= 10 && field.bytes().all(|b| b.is_ascii_digit())
    });
    valid.then_some(version)
}

pub fn runtime_status_with(
    managed_root: Option<&Path>,
    manifest: Option<&RuntimeManifest>,
) -> RuntimeStatus {
    let managed_installed = managed_root.is_some_and(managed_runtime_valid_in);
    let backend_krun_available = managed_root.is_some_and(krun_backend_valid_in);
    let target = manifest
        .and_then(|m| current_runtime_target_key().and_then(|k| m.targets.get(k)));
    let installer_available = managed_root.is_some()
        && target.is_some_and(|t| target_is_pinned(t, false));
    let version = if managed_installed {
        managed_root.and_then(installed_version).unwrap_or_default()
    } else {
        manifest.map(|m| m.version.clone()).unwrap_or_default()
    };
    let source_url = if managed_installed && !version.is_empty() {
        format!("https://github.com/khawkins98/SheepStation/releases/tag/unclassic-runtime-{version}")
    } else if managed_installed {
        String::new()
    } else {
        manifest.map(|m| m.source_url.clone()).unwrap_or_default()
    };
    RuntimeStatus {
        available: managed_installed,
        managed_installed,
        installer_available,
        version,
        license: manifest.map(|m| m.license.clone()).unwrap_or_default(),
        license_url: manifest.map(|m| m.license_url.clone()).unwrap_or_default(),
        source_url,
        installer_bytes: target.map(|t| t.bytes).unwrap_or(0),
        path: managed_root.map(|p| p.display().to_string()),
        backend_krun_available,
        active_unclassic_mac: false,
    }
}

pub fn runtime_status() -> RuntimeStatus {
    let manifest = load_bundled_runtime_manifest().ok();
    let root = managed_runtime_dir();
    runtime_status_with(root.as_deref(), manifest.as_ref())
}

fn runtime_install_lock() -> &'static Mutex<()> {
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
        .map_err(|e| format!("Could not read runtime file for checksum verification: {e}"))?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 65536];
    loop {
        let n = file
            .read(&mut buf)
            .map_err(|e| format!("Failed reading runtime file during SHA-256 verification: {e}"))?;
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

pub fn validate_runtime_tar_listing(listing: &str) -> Result<(), String> {
    let mut saw_supervisor = false;
    let mut saw_appliance = false;
    for raw_line in listing.lines() {
        let line = raw_line.trim_end_matches('\r');
        if line.is_empty() {
            continue;
        }
        if line.bytes().any(|b| b < 0x20 || b == 0x7f) || line.contains('\\') {
            return Err("UnClassic runtime archive contains invalid path characters.".into());
        }
        if line.starts_with('/') {
            return Err("UnClassic runtime archive contains an absolute path entry.".into());
        }
        let normalized = line.strip_prefix("./").unwrap_or(line);
        let trimmed = normalized.trim_end_matches('/');
        if trimmed.is_empty() || trimmed == "." {
            continue;
        }
        if trimmed.split('/').any(|part| part == ".." || part.is_empty()) {
            return Err(format!(
                "UnClassic runtime archive contains unsafe path entry: {line}"
            ));
        }
        match trimmed {
            "uc-supervisor" => saw_supervisor = true,
            "debian/appliance.qcow2" => saw_appliance = true,
            "uc-egress" | "uc-krun" | "UnClassic.dsk" | "debian" | "debian/vmlinuz"
            | "debian/initrd.img" | "debian/vmlinuz-16k" | "debian/initrd-16k.img"
            | "debian/metadata.json" | "LICENSE" | "COPYING" | "NOTICE" | "README"
            | "README.txt" => {}
            other
                if other == "Licenses"
                    || other.starts_with("Licenses/")
                    || other == "qemu"
                    || other.starts_with("qemu/")
                    || other == "krun"
                    || other.starts_with("krun/") => {}
            other => {
                return Err(format!(
                    "UnClassic runtime archive contains unexpected entry: {other}"
                ));
            }
        }
    }
    if !saw_supervisor || !saw_appliance {
        return Err(
            "UnClassic runtime archive is missing required uc-supervisor or debian/appliance.qcow2 entries."
                .into(),
        );
    }
    Ok(())
}

fn verify_extracted_runtime_tree(extracted_dir: &Path) -> Result<PathBuf, String> {
    fn visit(dir: &Path) -> Result<(), String> {
        let entries = std::fs::read_dir(dir)
            .map_err(|e| format!("Failed reading extracted runtime dir: {e}"))?;
        for entry in entries {
            let entry = entry.map_err(|e| format!("Failed reading extracted runtime entry: {e}"))?;
            let path = entry.path();
            let meta = std::fs::symlink_metadata(&path)
                .map_err(|e| format!("Failed inspecting extracted runtime entry: {e}"))?;
            let ft = meta.file_type();
            if ft.is_symlink() || (!ft.is_file() && !ft.is_dir()) {
                return Err(format!(
                    "UnClassic runtime archive contains unsupported entry type at {}",
                    path.display()
                ));
            }
            if ft.is_dir() {
                visit(&path)?;
            }
        }
        Ok(())
    }
    visit(extracted_dir)?;

    let sup = extracted_dir.join("uc-supervisor");
    let appliance = extracted_dir.join("debian").join("appliance.qcow2");
    if !sup.is_file() || !appliance.is_file() {
        return Err("Extracted UnClassic runtime is missing required files.".into());
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&sup, std::fs::Permissions::from_mode(0o755))
            .map_err(|e| format!("Could not mark uc-supervisor executable: {e}"))?;
        for rel in ["uc-egress", "uc-krun"] {
            let bin = extracted_dir.join(rel);
            if bin.is_file() {
                std::fs::set_permissions(&bin, std::fs::Permissions::from_mode(0o755))
                    .map_err(|e| format!("Could not mark {rel} executable: {e}"))?;
            }
        }
        let mut exec_dirs = vec![extracted_dir.join("qemu").join("bin")];
        exec_dirs.push(extracted_dir.join("qemu").join("lib"));
        exec_dirs.push(extracted_dir.join("krun").join("lib"));
        for dir in exec_dirs {
            if dir.is_dir() {
                if let Ok(entries) = std::fs::read_dir(&dir) {
                    for entry in entries.flatten() {
                        let p = entry.path();
                        if p.is_file() {
                            std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755))
                                .map_err(|e| format!("Could not mark {} executable: {e}", p.display()))?;
                        }
                    }
                }
            }
        }
    }
    if !managed_runtime_valid_in(extracted_dir) {
        return Err("Extracted UnClassic runtime is missing required runtime files.".into());
    }
    Ok(sup)
}

pub fn install_unclassic_runtime_with_progress<F: FnMut(RuntimeInstallProgress)>(
    manifest: &RuntimeManifest,
    install_root: &Path,
    allow_loopback_http: bool,
    has_active_unclassic_mac: impl FnOnce() -> bool,
    mut on_progress: F,
) -> Result<(), String> {
    let _guard = runtime_install_lock()
        .lock()
        .unwrap_or_else(|e| e.into_inner());

    let target_key = current_runtime_target_key()
        .ok_or_else(|| "UnClassic runtime install is only supported on Apple Silicon macOS.".to_string())?;
    let target = manifest
        .targets
        .get(target_key)
        .ok_or_else(|| format!("No UnClassic runtime download is configured for {target_key}."))?;
    if !target_is_pinned(target, allow_loopback_http) {
        return Err("UnClassic runtime download URL/SHA-256 is not pinned in this build yet.".into());
    }

    if let Ok(meta) = std::fs::symlink_metadata(install_root) {
        if meta.file_type().is_symlink() {
            return Err("Refusing to install UnClassic runtime into a symbolic link.".into());
        }
    }
    let parent = install_root
        .parent()
        .ok_or_else(|| "Invalid UnClassic runtime install directory.".to_string())?;
    if let Ok(meta) = std::fs::symlink_metadata(parent) {
        if meta.file_type().is_symlink() || !meta.file_type().is_dir() {
            return Err("Refusing to install UnClassic runtime under a non-directory or symbolic link.".into());
        }
    }
    std::fs::create_dir_all(parent)
        .map_err(|e| format!("Could not create SheepStation tools folder: {e}"))?;

    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let staging_dir = parent.join(format!(".unclassic-staging-{}-{nonce}", std::process::id()));
    {
        let mut builder = std::fs::DirBuilder::new();
        #[cfg(unix)]
        {
            use std::os::unix::fs::DirBuilderExt;
            builder.mode(0o700);
        }
        builder
            .create(&staging_dir)
            .map_err(|e| format!("Could not create UnClassic staging folder: {e}"))?;
    }
    let _staging_cleanup = StagingDirGuard(staging_dir.clone());

    let archive_path = staging_dir.join("runtime.tar.gz");
    on_progress(RuntimeInstallProgress {
        phase: "downloading".into(),
        downloaded_bytes: 0,
        total_bytes: target.bytes,
    });
    let mut curl = std::process::Command::new("/usr/bin/curl");
    curl.env_clear()
        .env("PATH", "/usr/bin:/bin")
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
            MAX_RUNTIME_ARCHIVE_BYTES,
            "--connect-timeout",
            "20",
            "--max-time",
            "1800",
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
        .map_err(|e| format!("Could not launch curl to download UnClassic runtime: {e}"))?;

    let (actual_sha, downloaded_bytes) = {
        use sha2::{Digest, Sha256};
        use std::io::{Read, Write};
        use std::time::{Duration, Instant};

        let mut stdout = curl_child
            .stdout
            .take()
            .ok_or_else(|| "Could not capture curl download stream.".to_string())?;
        let mut stderr_pipe = curl_child.stderr.take();
        let stderr_reader = std::thread::spawn(move || {
            let mut s = String::new();
            if let Some(mut pipe) = stderr_pipe.take() {
                let _ = pipe.read_to_string(&mut s);
            }
            s
        });
        let mut out_file = std::fs::File::create(&archive_path)
            .map_err(|e| format!("Could not create temporary runtime archive: {e}"))?;
        let mut hasher = Sha256::new();
        let mut total_bytes: u64 = 0;
        let mut last_reported_bytes: u64 = 0;
        let mut last_reported_at = Instant::now();
        let mut buf = [0u8; 65536];
        let mut overflowed = false;
        loop {
            let n = stdout
                .read(&mut buf)
                .map_err(|e| format!("Failed reading UnClassic runtime stream: {e}"))?;
            if n == 0 {
                break;
            }
            total_bytes = total_bytes.saturating_add(n as u64);
            if total_bytes > MAX_RUNTIME_ARCHIVE_BYTES_U64 {
                overflowed = true;
                let _ = curl_child.kill();
                break;
            }
            out_file
                .write_all(&buf[..n])
                .map_err(|e| format!("Failed writing UnClassic runtime archive: {e}"))?;
            hasher.update(&buf[..n]);
            if total_bytes.saturating_sub(last_reported_bytes) >= 2 * 1024 * 1024
                || last_reported_at.elapsed() >= Duration::from_millis(100)
            {
                on_progress(RuntimeInstallProgress {
                    phase: "downloading".into(),
                    downloaded_bytes: total_bytes,
                    total_bytes: target.bytes,
                });
                last_reported_bytes = total_bytes;
                last_reported_at = Instant::now();
            }
        }
        drop(out_file);
        drop(stdout);
        let status = curl_child
            .wait()
            .map_err(|e| format!("Failed waiting for runtime curl download: {e}"))?;
        let stderr_text = stderr_reader.join().unwrap_or_default();
        if overflowed {
            return Err("Downloaded UnClassic runtime archive exceeded size limit.".into());
        }
        if !status.success() {
            let detail = stderr_text.trim();
            return Err(if detail.is_empty() {
                "Could not download UnClassic runtime archive.".into()
            } else {
                format!("Could not download UnClassic runtime archive: {detail}")
            });
        }
        let digest = hasher.finalize();
        let mut hex = String::with_capacity(64);
        for byte in digest {
            use std::fmt::Write as _;
            let _ = write!(&mut hex, "{byte:02x}");
        }
        (hex, total_bytes)
    };
    let final_total = target.bytes.max(downloaded_bytes);
    on_progress(RuntimeInstallProgress {
        phase: "verifying".into(),
        downloaded_bytes,
        total_bytes: final_total,
    });
    if !actual_sha.eq_ignore_ascii_case(target.sha256.trim()) {
        return Err(format!(
            "Downloaded UnClassic runtime failed SHA-256 verification (expected {}, got {actual_sha}).",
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
        .map_err(|e| format!("Could not inspect UnClassic runtime archive: {e}"))?;
    if !list_out.status.success() {
        return Err("Downloaded UnClassic runtime archive is corrupted.".into());
    }
    validate_runtime_tar_listing(&String::from_utf8_lossy(&list_out.stdout))?;

    on_progress(RuntimeInstallProgress {
        phase: "extracting".into(),
        downloaded_bytes,
        total_bytes: final_total,
    });
    let extracted_dir = staging_dir.join("extracted");
    std::fs::create_dir_all(&extracted_dir)
        .map_err(|e| format!("Could not create UnClassic extract folder: {e}"))?;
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
        .map_err(|e| format!("Could not extract UnClassic runtime archive: {e}"))?;
    if !extract_out.status.success() {
        return Err("Failed to extract the downloaded UnClassic runtime archive.".into());
    }

    let sup_bin = verify_extracted_runtime_tree(&extracted_dir)?;
    let supervisor_sha256 = sha256_file_hex(&sup_bin)?;
    let stamp = RuntimeStamp {
        version: manifest.version.clone(),
        license: manifest.license.clone(),
        license_url: manifest.license_url.clone(),
        source_url: manifest.source_url.clone(),
        source_sha512: manifest.source_sha512.clone(),
        archive_sha256: actual_sha,
        supervisor_sha256,
        url: target.url.trim().to_string(),
    };
    let stamp_json = serde_json::to_string_pretty(&stamp)
        .map_err(|e| format!("Could not serialize UnClassic runtime metadata: {e}"))?;
    std::fs::write(extracted_dir.join("stamp.json"), stamp_json)
        .map_err(|e| format!("Could not write UnClassic runtime metadata: {e}"))?;

    // The Mac may have started while this request waited for another
    // installer or downloaded the archive. Keep the current drive in place.
    if has_active_unclassic_mac() {
        return Err("Shut down all running UnClassic Macs before replacing the runtime.".into());
    }
    activate_runtime(&extracted_dir, install_root)
}

// The appliance is a writable Linux system containing user homes, even when
// missing helpers make the kit look uninstalled. Keep the whole kit together
// outside the staging guard so cleanup can never erase it, even on rollback.
fn preserve_runtime(root: &Path) -> Result<Option<PathBuf>, String> {
    match std::fs::symlink_metadata(root) {
        Ok(meta) if !meta.is_dir() => {
            return Err("Refusing to move a symbolic link or non-directory runtime.".into());
        }
        Ok(_) => {}
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(format!("Could not inspect UnClassic runtime: {e}")),
    }
    let parent = root.parent().ok_or("Invalid UnClassic runtime path.")?;
    if !std::fs::symlink_metadata(parent).is_ok_and(|m| m.is_dir()) {
        return Err("Refusing to move UnClassic under a symbolic link or invalid folder.".into());
    }
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_nanos();
    let folder = parent.join(format!("UnClassic Recovery {nonce}-{}", std::process::id()));
    let mut builder = std::fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    builder.create(&folder)
        .map_err(|e| format!("Could not create UnClassic recovery folder: {e}"))?;
    let saved = folder.join("unclassic");
    std::fs::rename(root, &saved).map_err(|e| {
        let _ = std::fs::remove_dir(&folder);
        format!("Could not preserve the previous UnClassic runtime: {e}")
    })?;
    Ok(Some(saved))
}

fn activate_runtime(extracted: &Path, root: &Path) -> Result<(), String> {
    let saved = preserve_runtime(root)?;
    if let Err(e) = std::fs::rename(extracted, root) {
        if let Some(previous) = saved {
            if let Err(restore) = std::fs::rename(&previous, root) {
                return Err(format!("Install failed ({e}). Could not restore the previous runtime ({restore}). It is saved at {}", previous.display()));
            }
            if let Some(folder) = previous.parent() {
                let _ = std::fs::remove_dir(folder);
            }
        }
        return Err(format!("Could not finalize UnClassic runtime install: {e}"));
    }
    Ok(())
}

pub fn install_unclassic_runtime_with_reporter<F: FnMut(RuntimeInstallProgress)>(
    has_active_unclassic_mac: impl FnOnce() -> bool,
    on_progress: F,
) -> Result<(), String> {
    let manifest = load_bundled_runtime_manifest()?;
    let install_root = managed_runtime_dir()
        .ok_or_else(|| "Could not determine SheepStation's Application Support folder.".to_string())?;
    install_unclassic_runtime_with_progress(&manifest, &install_root, false, has_active_unclassic_mac, on_progress)
}

pub fn remove_unclassic_runtime_in_checked<F: FnOnce() -> bool>(
    install_root: &Path,
    has_active_unclassic_mac: F,
) -> Result<(), String> {
    let _guard = runtime_install_lock()
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    if has_active_unclassic_mac() {
        return Err(
            "Shut down all running UnClassic Macs before removing the UnClassic Linux Runtime."
                .into(),
        );
    }
    preserve_runtime(install_root).map(|_| ())
}

pub fn remove_unclassic_runtime_checked<F: FnOnce() -> bool>(
    has_active_unclassic_mac: F,
) -> Result<(), String> {
    let install_root = managed_runtime_dir()
        .ok_or_else(|| "Could not determine SheepStation's Application Support folder.".to_string())?;
    remove_unclassic_runtime_in_checked(&install_root, has_active_unclassic_mac)
}

#[cfg(any(test, feature = "test-support"))]
pub mod test_support {
    use super::*;
    use std::cell::RefCell;

    thread_local! {
        static TEST_MANAGED_RUNTIME_OVERRIDE: RefCell<Option<Option<PathBuf>>> = const { RefCell::new(None) };
    }

    pub(super) fn current_managed_runtime_override() -> Option<Option<PathBuf>> {
        TEST_MANAGED_RUNTIME_OVERRIDE.with(|cell| cell.borrow().clone())
    }

    pub fn test_with_managed_runtime_dir<R>(dir: Option<PathBuf>, f: impl FnOnce() -> R) -> R {
        struct Restore(Option<Option<PathBuf>>);
        impl Drop for Restore {
            fn drop(&mut self) {
                TEST_MANAGED_RUNTIME_OVERRIDE.with(|cell| {
                    *cell.borrow_mut() = self.0.take();
                });
            }
        }
        let prev = TEST_MANAGED_RUNTIME_OVERRIDE.with(|cell| cell.replace(Some(dir)));
        let _restore = Restore(prev);
        f()
    }

    pub fn write_valid_runtime_kit(root: &Path) {
        #[cfg(unix)]
        use std::os::unix::fs::PermissionsExt;

        std::fs::create_dir_all(root.join("debian")).unwrap();
        std::fs::create_dir_all(root.join("qemu/bin")).unwrap();
        for (rel, body, exec) in [
            ("uc-supervisor", b"#!/bin/sh\necho ok\n".as_slice(), true),
            ("uc-egress", b"#!/bin/sh\necho ok\n".as_slice(), true),
            ("UnClassic.dsk", b"HFSDSK".as_slice(), false),
            ("debian/appliance.qcow2", b"QCOW2TEST".as_slice(), false),
            ("debian/vmlinuz", b"VMLINUZ".as_slice(), false),
            ("debian/initrd.img", b"INITRD".as_slice(), false),
            ("debian/metadata.json", b"{}\n".as_slice(), false),
            ("qemu/bin/qemu-system-aarch64", b"#!/bin/sh\necho qemu\n".as_slice(), true),
        ] {
            let p = root.join(rel);
            std::fs::write(&p, body).unwrap();
            #[cfg(unix)]
            if exec {
                std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755)).unwrap();
            }
        }
    }

}
#[cfg(test)]
mod tests {
    use super::test_support::*;
    use super::*;
    use std::ffi::OsString;
    use std::io::{Read, Write};
    use std::net::TcpListener;

    #[test]
    fn bundled_manifest_parses_and_reports_gpl_metadata() {
        let m = load_bundled_runtime_manifest().unwrap();
        assert_eq!(m.schema_version, 1);
        assert_eq!(m.license, "GPL-2.0-or-later");
        assert!(m.source_url.starts_with("https://"));
        let arm_target = m.targets.get("aarch64-macos").expect("aarch64-macos target");
        assert!(target_is_pinned(arm_target, false));
        assert!(arm_target.bytes > 0);
        #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
        {
            let st = runtime_status_with(Some(Path::new("/tmp/x")), Some(&m));
            assert!(st.installer_available);
        }
    }

    #[test]
    fn tar_listing_validation_enforces_allowlist_and_blocks_traversal() {
        assert!(validate_runtime_tar_listing(
            "./uc-supervisor\n./uc-egress\n./uc-krun\n./UnClassic.dsk\n./debian/appliance.qcow2\n./debian/vmlinuz\n./debian/vmlinuz-16k\n./debian/initrd-16k.img\n./debian/metadata.json\n./qemu/bin/qemu-system-aarch64\n./krun/lib/libkrun.dylib\n./LICENSE\n./Licenses/\n./Licenses/qemu-1/COPYING\n"
        )
        .is_ok());
        assert!(validate_runtime_tar_listing("./uc-supervisor\n").is_err());
        for bad in [
            "../evil\nuc-supervisor\ndebian/appliance.qcow2\n",
            "/etc/passwd\nuc-supervisor\ndebian/appliance.qcow2\n",
            "uc-supervisor\ndebian/appliance.qcow2\nrandom/binary\n",
        ] {
            assert!(validate_runtime_tar_listing(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn managed_runtime_dir_honors_explicit_kit_or_rejects_disable_tokens() {
        for off in ["off", "0", "false", "none", "relative/path"] {
            assert_ne!(
                managed_runtime_dir_from(Some(&OsString::from(off))),
                Some(PathBuf::from(off))
            );
        }
        assert_eq!(
            managed_runtime_dir_from(Some(&OsString::from("/opt/uc-kit"))),
            Some(PathBuf::from("/opt/uc-kit"))
        );
    }

    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    #[test]
    fn loopback_http_download_verifies_sha256_stages_atomically_and_removes() {
        use std::os::unix::fs::PermissionsExt;

        let base = std::env::temp_dir().join(format!("uc-rt-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let src = base.join("src");
        write_valid_runtime_kit(&src);
        std::fs::write(src.join("COPYING"), b"GPLv2\n").unwrap();

        let tgz = base.join("rt.tar.gz");
        let st = std::process::Command::new("/usr/bin/tar")
            .args(["-czf"])
            .arg(&tgz)
            .args(["-C"])
            .arg(&src)
            .args([
                "uc-supervisor",
                "uc-egress",
                "UnClassic.dsk",
                "debian/appliance.qcow2",
                "debian/vmlinuz",
                "debian/initrd.img",
                "debian/metadata.json",
                "qemu/bin/qemu-system-aarch64",
                "COPYING",
            ])
            .status()
            .unwrap();
        assert!(st.success());

        let tgz_bytes = std::fs::read(&tgz).unwrap();
        let good_sha = sha256_file_hex(&tgz).unwrap();

        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let payload = tgz_bytes.clone();
        let srv = std::thread::spawn(move || {
            for _ in 0..3 {
                if let Ok((mut conn, _)) = listener.accept() {
                    let mut req = [0u8; 512];
                    let _ = conn.read(&mut req);
                    let hdr = format!(
                        "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                        payload.len()
                    );
                    let _ = conn.write_all(hdr.as_bytes());
                    let _ = conn.write_all(&payload);
                }
            }
        });

        let install_root = base.join("installed/unclassic");
        let mut manifest = load_bundled_runtime_manifest().unwrap();
        manifest.targets.insert(
            "aarch64-macos".into(),
            RuntimeTarget {
                url: format!("http://{addr}/rt.tar.gz"),
                sha256: "0".repeat(64),
                bytes: tgz_bytes.len() as u64,
            },
        );
        // 1. Wrong SHA-256 must fail closed and leave install_root absent.
        assert!(
            install_unclassic_runtime_with_progress(&manifest, &install_root, true, || false, |_| {}).is_err()
        );
        assert!(!managed_runtime_valid_in(&install_root));

        // 2. Correct SHA-256 installs cleanly with progress events, stamp.json, and GPL notice.
        manifest.targets.get_mut("aarch64-macos").unwrap().sha256 = good_sha;
        let mut seen = Vec::new();
        install_unclassic_runtime_with_progress(&manifest, &install_root, true, || false, |p| seen.push(p))
            .unwrap();
        let phases: Vec<&str> = seen.iter().map(|p| p.phase.as_str()).collect();
        assert!(phases.contains(&"downloading"));
        assert!(phases.contains(&"verifying"));
        assert!(phases.contains(&"extracting"));
        assert_eq!(seen.last().unwrap().downloaded_bytes, tgz_bytes.len() as u64);
        assert!(managed_runtime_valid_in(&install_root));
        assert!(install_root.join("stamp.json").is_file());
        let st_info = runtime_status_with(Some(&install_root), Some(&manifest));
        assert!(st_info.managed_installed);
        let mut newer = manifest.clone();
        newer.version = "future".into();
        newer.source_url = "https://example.com/future".into();
        let older = runtime_status_with(Some(&install_root), Some(&newer));
        assert_eq!(older.version, manifest.version);
        assert_eq!(older.source_url, manifest.source_url);

        let marker = install_root.join("existing-home");
        std::fs::write(&marker, b"saved").unwrap();
        let downloading = std::cell::Cell::new(false);
        let err = install_unclassic_runtime_with_progress(
            &manifest, &install_root, true, || downloading.get(),
            |p| downloading.set(p.downloaded_bytes > 0),
        ).unwrap_err();
        assert!(err.contains("Shut down"), "{err}");
        assert_eq!(std::fs::read(marker).unwrap(), b"saved");
        let stamp = install_root.join("stamp.json");
        let mut data = std::fs::read(&stamp).unwrap();
        data.resize(16385, b' ');
        std::fs::write(stamp, data).unwrap();
        let unknown = runtime_status_with(Some(&install_root), Some(&manifest));
        assert!(unknown.version.is_empty() && unknown.source_url.is_empty());
        assert_eq!(st_info.path.as_deref(), Some(install_root.to_string_lossy().as_ref()));
        assert!(!st_info.backend_krun_available);

        std::fs::write(install_root.join("uc-krun"), b"#!/bin/sh\n").unwrap();
        std::fs::set_permissions(install_root.join("uc-krun"), std::fs::Permissions::from_mode(0o755))
            .unwrap();
        std::fs::write(install_root.join("debian/vmlinuz-16k"), b"K16").unwrap();
        // Partial krun files (missing initrd-16k, libkrun, vulkan-loader, ICDs) must not advertise krun.
        assert!(!krun_backend_valid_in(&install_root));

        std::fs::write(install_root.join("debian/initrd-16k.img"), b"I16").unwrap();
        std::fs::create_dir_all(install_root.join("krun/lib")).unwrap();
        std::fs::create_dir_all(install_root.join("krun/share/vulkan/icd.d")).unwrap();
        for lib in ["libkrun.1.dylib", "libvulkan.1.dylib", "libMoltenVK.dylib"] {
            let p = install_root.join("krun/lib").join(lib);
            std::fs::write(&p, b"DYLIB").unwrap();
            std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        std::fs::write(install_root.join("krun/share/vulkan/icd.d/MoltenVK_icd.json"), b"{}").unwrap();
        let st_krun = runtime_status_with(Some(&install_root), Some(&manifest));
        assert!(st_krun.backend_krun_available);

        // 3. Removal cleans directory cleanly.
        remove_unclassic_runtime_in_checked(&install_root, || false).unwrap();
        assert!(!install_root.exists());

        let _ = srv.join();
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn managed_runtime_valid_in_requires_all_eight_files_and_rejects_symlinks() {
        #[cfg(unix)]
        use std::os::unix::fs::PermissionsExt;

        let base = std::env::temp_dir().join(format!("uc-rt-valid-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let required = [
            "uc-supervisor",
            "uc-egress",
            "UnClassic.dsk",
            "debian/appliance.qcow2",
            "debian/vmlinuz",
            "debian/initrd.img",
            "debian/metadata.json",
            "qemu/bin/qemu-system-aarch64",
        ];

        for missing in required {
            let kit = base.join("kit");
            let _ = std::fs::remove_dir_all(&kit);
            write_valid_runtime_kit(&kit);
            assert!(managed_runtime_valid_in(&kit), "complete kit must be valid");
            std::fs::remove_file(kit.join(missing)).unwrap();
            assert!(
                !managed_runtime_valid_in(&kit),
                "missing {missing} must invalidate runtime kit"
            );
        }

        #[cfg(unix)]
        {
            let kit = base.join("kit-symlink");
            write_valid_runtime_kit(&kit);
            let target = base.join("outside.bin");
            std::fs::write(&target, b"#!/bin/sh\n").unwrap();
            std::fs::set_permissions(&target, std::fs::Permissions::from_mode(0o755)).unwrap();
            std::fs::remove_file(kit.join("uc-egress")).unwrap();
            std::os::unix::fs::symlink(&target, kit.join("uc-egress")).unwrap();
            assert!(!managed_runtime_valid_in(&kit), "symlinked uc-egress must be rejected");

            let non_exec = base.join("kit-nonexec");
            write_valid_runtime_kit(&non_exec);
            std::fs::set_permissions(
                non_exec.join("qemu/bin/qemu-system-aarch64"),
                std::fs::Permissions::from_mode(0o644),
            )
            .unwrap();
            assert!(
                !managed_runtime_valid_in(&non_exec),
                "non-executable qemu-system-aarch64 must be rejected"
            );
        }

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn incomplete_repair_rollback_and_removal_keep_separate_linux_homes() {
        let base = std::env::temp_dir().join(format!("uc-recovery-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let root = base.join("unclassic");
        let next = base.join("next");
        let drive = "debian/appliance.qcow2";
        std::fs::create_dir_all(root.join("debian")).unwrap();
        std::fs::write(root.join(drive), b"first home").unwrap();
        assert!(activate_runtime(&next, &root).is_err());
        assert_eq!(std::fs::read(root.join(drive)).unwrap(), b"first home");
        write_valid_runtime_kit(&next);
        std::fs::write(next.join(drive), b"second home").unwrap();
        activate_runtime(&next, &root).unwrap();
        assert!(managed_runtime_valid_in(&root));
        remove_unclassic_runtime_in_checked(&root, || false).unwrap();
        let mut homes: Vec<_> = std::fs::read_dir(&base).unwrap().map(|entry| {
            let folder = entry.unwrap().path();
            assert!(folder.file_name().unwrap().to_string_lossy().starts_with("UnClassic Recovery "));
            std::fs::read(folder.join("unclassic").join(drive)).unwrap()
        }).collect();
        homes.sort();
        assert_eq!(homes, [b"first home".to_vec(), b"second home".to_vec()]);
        std::fs::remove_dir_all(base).unwrap();
    }

    #[test]
    fn remove_unclassic_runtime_blocked_while_unclassic_mac_is_active() {
        let base = std::env::temp_dir().join(format!("uc-rt-remove-guard-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let kit = base.join("unclassic");
        write_valid_runtime_kit(&kit);

        let err = remove_unclassic_runtime_in_checked(&kit, || true).unwrap_err();
        assert!(err.contains("Shut down all running UnClassic Macs"), "{err}");
        assert!(managed_runtime_valid_in(&kit), "blocked removal must leave runtime intact");

        remove_unclassic_runtime_in_checked(&kit, || false).unwrap();
        assert!(!kit.exists(), "removal must succeed once no UnClassic Macs are active");

        let _ = std::fs::remove_dir_all(&base);
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn isolated_library_owns_managed_runtime_dir() {
        let sandbox =
            std::env::temp_dir().join(format!("uc-rt-lib-override-{}", std::process::id()));
        crate::vm::test_with_library_root(&sandbox, || {
            assert_eq!(
                managed_runtime_dir_from(None),
                Some(sandbox.join("tools").join("unclassic"))
            );
            assert_eq!(
                managed_runtime_dir_from(Some(&OsString::from("/opt/uc-kit"))),
                Some(PathBuf::from("/opt/uc-kit"))
            );
        });
    }

    #[test]
    fn runtime_status_serializes_active_unclassic_mac() {
        let mut status = runtime_status_with(None, None);
        assert!(!status.active_unclassic_mac);
        let false_json = serde_json::to_value(&status).unwrap();
        assert_eq!(false_json["activeUnclassicMac"], false);
        status.active_unclassic_mac = true;
        let true_json = serde_json::to_value(&status).unwrap();
        assert_eq!(true_json["activeUnclassicMac"], true);
    }
}
