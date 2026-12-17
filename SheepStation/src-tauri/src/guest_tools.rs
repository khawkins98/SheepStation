//! SheepStation Guest Tools (#3757): the disc of things installed into the guest.
//!
//! Guest Tools is a general package. Its components are listed in a versioned manifest
//! (`SheepShaver/tools/guest-tools/guest-tools.json`, schema `sheepstation-guest-tools/1`); each
//! gets one folder on the disc. The first component is the Secure Web Certificate (SheepSSL's
//! CA plus #3755's "Install Certificate" program). How to add one: SheepStation/DEVELOPMENT.md,
//! "Add a Guest Tools component".
//!
//! **How the disc is assembled, and why this way.** The release builds a *template* disc from the
//! manifest with hfsutils (`make-guest-tools-disc.py --release-bundle`): every static file and
//! build artifact in place, and each host-generated file (the CA, its fingerprints) as a
//! zero-filled placeholder of the manifest's `reserve_bytes`, in one contiguous extent. The app
//! ships that template and, per host, copies it and writes each host file into its own
//! placeholder (`fill_file`): the bytes go inside the already-allocated extent and the catalog
//! record's logical length is set. That is the whole HFS writer. It never allocates, never
//! renames, never touches the B-tree structure, and refuses any file that is not exactly an
//! untouched placeholder. Alternatives rejected: bundling hfsutils (GPL C tools to build, sign
//! and source-offer for one file write); a from-scratch HFS writer (a B-tree builder whose
//! mistakes only show inside the guest); `sheep stage` of a folder (it attaches the image with
//! hdiutil, and this feature must never mount an image on the host).
//!
//! **Rebuild rule.** The stamp beside the disc records the disc version, every component
//! version, the template's SHA-256 and the SHA-256 of each host input. Any difference (a new
//! app release with a new component version, or a new CA) builds a new disc. Discs are
//! content-addressed and never rewritten in place: a running Mac may have the previous one in
//! its drive.
//!
//! **What is read from the SheepSSL state directory:** `sheepssl-ca.der` only. The private key
//! beside it is never opened.

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};

pub const SCHEMA: &str = "sheepstation-guest-tools/1";
pub const BUNDLE_SCHEMA: &str = "sheepstation-guest-tools-bundle/1";
const STAMP_SCHEMA: &str = "sheepstation-guest-tools-stamp/1";
const BUNDLE_RECORD: &str = "guest-tools-bundle.json";
const BUNDLE_MANIFEST: &str = "guest-tools.json";
const STAMP: &str = "current.json";
const DISC_PREFIX: &str = "sheepstation-guest-tools-";
const MAX_NAME: usize = 31;
const MAX_VOLUME_NAME: usize = 27;
const MAX_RESERVE: u32 = 64 * 1024;
const WIZARD_INDEX: &str = "Guest Tools Index";
/// Generators this app can fill. A manifest naming another is refused (the release and the app
/// would disagree about the disc), and adding one is the only Guest Tools change needing code.
pub const HOST_GENERATORS: [&str; 3] =
    ["sheepssl-ca-der", "sheepssl-ca-fingerprints", "host-timezone"];
pub const MAX_INSTALLED_DISC_VERSION: u32 = 65535;
pub const CHECK_SHEEPSSL_ON: &str = "sheepssl-on";
pub const CHECK_PRINTER_ON: &str = "printer-on";

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct WizardEntry {
    pub name: String,
    pub artifact: String,
    #[serde(rename = "type")]
    pub file_type: String,
    pub creator: String,
}

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct Manifest {
    pub schema: String,
    pub disc_version: u32,
    pub volume_name: String,
    #[serde(default)]
    pub wizard: Option<WizardEntry>,
    pub components: Vec<Component>,
}

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct Component {
    pub id: String,
    pub name: String,
    pub version: u32,
    pub description: String,
    pub folder: String,
    /// What the user does inside the Mac, shown under "Insert Guest Tools".
    #[serde(default)]
    pub instructions: Option<String>,
    /// An optional help page for the component (the certificate's is the bridge's guide).
    #[serde(default)]
    pub guide_url: Option<String>,
    #[serde(default)]
    pub applies_when: Option<String>,
    #[serde(default)]
    pub not_applicable_note: Option<String>,
    #[serde(default)]
    pub wizard_order: Option<u32>,
    #[serde(default)]
    pub wizard_default: Option<bool>,
    #[serde(default)]
    pub wizard_entry: Option<String>,
    #[serde(default)]
    pub wizard_mode: Option<String>,
    pub files: Vec<FileEntry>,
}

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct FileEntry {
    pub name: String,
    #[serde(rename = "type")]
    pub file_type: String,
    pub creator: String,
    #[serde(default)]
    pub source: Option<String>,
    #[serde(default)]
    pub line_endings: Option<String>,
    #[serde(default)]
    pub artifact: Option<String>,
    #[serde(default)]
    pub host: Option<String>,
    #[serde(default)]
    pub reserve_bytes: Option<u32>,
}

fn check_name(label: &str, name: &str, limit: usize) -> Result<(), String> {
    if name.is_empty() || name.contains(':') || !name.bytes().all(|b| (0x20..=0x7e).contains(&b)) {
        return Err(format!("{label}: {name:?} must be printable ASCII without ':'"));
    }
    if name.len() > limit {
        return Err(format!("{label}: {name:?} is longer than HFS's {limit} characters"));
    }
    Ok(())
}

impl Manifest {
    pub fn parse(bytes: &[u8]) -> Result<Manifest, String> {
        let manifest: Manifest = serde_json::from_slice(bytes)
            .map_err(|e| format!("Guest Tools manifest is unreadable: {e}"))?;
        manifest.validate()?;
        Ok(manifest)
    }

    /// The same rules as `make-guest-tools-disc.py` `validate_manifest`, except that an unknown
    /// `applies_when` is tolerated here (shown as applicable): a newer disc may carry a check this
    /// app cannot evaluate, and saying nothing is better than refusing the whole disc.
    pub fn validate(&self) -> Result<(), String> {
        if self.schema != SCHEMA {
            return Err(format!("Guest Tools manifest schema {:?} is not {SCHEMA}", self.schema));
        }
        if self.disc_version < 1 {
            return Err("Guest Tools disc_version must be at least 1".into());
        }
        check_name("volume_name", &self.volume_name, MAX_VOLUME_NAME)?;
        if self.components.is_empty() {
            return Err("Guest Tools manifest lists no components".into());
        }
        let mut ids = HashSet::new();
        let mut folders: HashSet<String> =
            ["read me".to_string(), WIZARD_INDEX.to_ascii_lowercase()].into_iter().collect();
        if let Some(w) = &self.wizard {
            check_name("wizard: name", &w.name, MAX_NAME)?;
            if !folders.insert(w.name.to_ascii_lowercase()) {
                return Err(format!("wizard: name {:?} is already used", w.name));
            }
            if w.artifact.trim().is_empty() {
                return Err("wizard: artifact is required".into());
            }
            if w.file_type.len() != 4 || w.creator.len() != 4 {
                return Err("wizard: type/creator must be 4 characters".into());
            }
        }
        for c in &self.components {
            if c.id.is_empty()
                || !c.id.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
            {
                return Err(format!("component id {:?} must be lowercase letters, digits and '-'", c.id));
            }
            if !ids.insert(c.id.clone()) {
                return Err(format!("duplicate component id {:?}", c.id));
            }
            if c.version < 1 || c.name.trim().is_empty() || c.description.trim().is_empty() {
                return Err(format!("{}: name, description and a version >= 1 are required", c.id));
            }
            check_name(&format!("{}: folder", c.id), &c.folder, MAX_NAME)?;
            if !folders.insert(c.folder.to_ascii_lowercase()) {
                return Err(format!("{}: folder {:?} is already used", c.id, c.folder));
            }
            if c.applies_when.is_some() && c.not_applicable_note.as_deref().unwrap_or("").is_empty() {
                return Err(format!("{}: applies_when needs a not_applicable_note", c.id));
            }
            if c.files.is_empty() {
                return Err(format!("{}: files must not be empty", c.id));
            }
            let mut names = HashSet::new();
            for f in &c.files {
                check_name(&format!("{}: file", c.id), &f.name, MAX_NAME)?;
                if !names.insert(f.name.to_ascii_lowercase()) {
                    return Err(format!("{}: duplicate file {:?}", c.id, f.name));
                }
                if f.file_type.len() != 4 || f.creator.len() != 4 {
                    return Err(format!("{}/{}: type/creator must be 4 characters", c.id, f.name));
                }
                let kinds = [f.source.is_some(), f.artifact.is_some(), f.host.is_some()];
                if kinds.iter().filter(|k| **k).count() != 1 {
                    return Err(format!("{}/{}: exactly one of source, artifact, host", c.id, f.name));
                }
                if let Some(host) = &f.host {
                    if !HOST_GENERATORS.contains(&host.as_str()) {
                        return Err(format!("{}/{}: unknown host generator {host:?}", c.id, f.name));
                    }
                    match f.reserve_bytes {
                        Some(r) if r > 0 && r <= MAX_RESERVE => {}
                        _ => return Err(format!("{}/{}: reserve_bytes must be 1..{MAX_RESERVE}", c.id, f.name)),
                    }
                }
            }
            let wizard_present = [
                c.wizard_order.is_some(),
                c.wizard_default.is_some(),
                c.wizard_entry.is_some(),
                c.wizard_mode.is_some(),
            ];
            if wizard_present.iter().any(|p| *p) {
                if !wizard_present.iter().all(|p| *p) {
                    return Err(format!(
                        "{}: wizard metadata requires wizard_order, wizard_default, wizard_entry, and wizard_mode",
                        c.id
                    ));
                }
                if c.wizard_order.unwrap() < 1 {
                    return Err(format!("{}: wizard_order must be >= 1", c.id));
                }
                let entry = c.wizard_entry.as_deref().unwrap();
                if !c.files.iter().any(|f| f.name == entry) {
                    return Err(format!("{}: wizard_entry {entry:?} must match a file name", c.id));
                }
                let mode = c.wizard_mode.as_deref().unwrap();
                if !matches!(mode, "run" | "interactive") {
                    return Err(format!("{}: wizard_mode {mode:?} must be 'run' or 'interactive'", c.id));
                }
                if [c.name.as_str(), c.folder.as_str(), entry]
                    .iter()
                    .any(|s| s.contains('|') || s.contains('\r') || s.contains('\n'))
                {
                    return Err(format!(
                        "{}: wizard fields must not contain '|', '\\r' or '\\n'",
                        c.id
                    ));
                }
            }
        }
        Ok(())
    }

    fn host_files(&self) -> impl Iterator<Item = (&Component, &FileEntry)> {
        self.components
            .iter()
            .flat_map(|c| c.files.iter().map(move |f| (c, f)))
            .filter(|(_, f)| f.host.is_some())
    }
}

/// `guest-tools-bundle.json`, written by `make-guest-tools-disc.py --template --bundle-dir`.
#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct BundleRecord {
    pub schema: String,
    pub disc_version: u32,
    pub components: BTreeMap<String, u32>,
    pub manifest_sha256: String,
    pub template: String,
    pub template_sha256: String,
    #[serde(default)]
    pub artifacts: BTreeMap<String, String>,
}

#[derive(Debug, Clone)]
pub struct Bundle {
    pub dir: PathBuf,
    pub manifest: Manifest,
    pub record: BundleRecord,
}

fn sha256_hex(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}

impl Bundle {
    /// Load and cross-check a bundle directory: the record must describe exactly this manifest.
    pub fn load(dir: &Path) -> Result<Bundle, String> {
        let manifest_bytes = fs::read(dir.join(BUNDLE_MANIFEST))
            .map_err(|e| format!("Guest Tools manifest missing in {}: {e}", dir.display()))?;
        let manifest = Manifest::parse(&manifest_bytes)?;
        let record: BundleRecord = serde_json::from_slice(
            &fs::read(dir.join(BUNDLE_RECORD))
                .map_err(|e| format!("Guest Tools bundle record missing in {}: {e}", dir.display()))?,
        )
        .map_err(|e| format!("Guest Tools bundle record is unreadable: {e}"))?;
        if record.schema != BUNDLE_SCHEMA {
            return Err(format!("Guest Tools bundle schema {:?} is not {BUNDLE_SCHEMA}", record.schema));
        }
        if record.manifest_sha256 != sha256_hex(&manifest_bytes) {
            return Err("Guest Tools bundle record does not match its manifest".into());
        }
        let versions: BTreeMap<String, u32> =
            manifest.components.iter().map(|c| (c.id.clone(), c.version)).collect();
        if record.disc_version != manifest.disc_version || record.components != versions {
            return Err("Guest Tools bundle record versions do not match its manifest".into());
        }
        if record.template.contains('/') || record.template.starts_with('.') {
            return Err("Guest Tools bundle names an unsafe template path".into());
        }
        Ok(Bundle { dir: dir.to_path_buf(), manifest, record })
    }

    fn template_path(&self) -> PathBuf {
        self.dir.join(&self.record.template)
    }

    /// Return the template image path after verifying it exists and matches the bundle's recorded
    /// SHA-256, so callers never hand a missing or tampered template to `sheep classic-software`.
    pub fn verified_template_path(&self) -> Result<PathBuf, String> {
        let path = self.template_path();
        let bytes = fs::read(&path)
            .map_err(|e| format!("Guest Tools template is missing: {e}"))?;
        if sha256_hex(&bytes) != self.record.template_sha256 {
            return Err(
                "Guest Tools template does not match its bundle record; reinstall SheepStation"
                    .into(),
            );
        }
        Ok(path)
    }
}

/// Locate the shipped Guest Tools template image (verified against its bundle record) so
/// `sheep classic-software stage` can embed the Classic Mac OS installer app onto the staged disc.
///
/// Returns `Ok(None)` only when no Guest Tools bundle directory exists (for example, an
/// unpackaged dev build). When a bundle directory is present, any manifest, bundle-record, or
/// template SHA-256 verification error is returned as `Err(...)` so callers fail closed rather
/// than falling back to an unverified template.
pub fn locate_template_image() -> Result<Option<PathBuf>, String> {
    locate_template_image_in(locate_bundle_dir().as_deref())
}

fn locate_template_image_in(dir: Option<&Path>) -> Result<Option<PathBuf>, String> {
    let Some(dir) = dir else {
        return Ok(None);
    };
    let bundle = Bundle::load(dir)?;
    Ok(Some(bundle.verified_template_path()?))
}

fn exe_inside_dir(exe: &Path, dir: &Path) -> bool {
    if exe.starts_with(dir) {
        return true;
    }
    match (fs::canonicalize(exe), fs::canonicalize(dir)) {
        (Ok(exe_canon), Ok(dir_canon)) => exe_canon.starts_with(dir_canon),
        _ => false,
    }
}

/// Where the bundle lives. Release: `Contents/Resources/guest-tools` (package-release.py).
/// `NS_GUEST_TOOLS_BUNDLE` overrides (tests and lanes). Development builds — including
/// release-profile `pnpm build` bundles run out of Cargo's `target/` directory before
/// `package-release.py` stages `Contents/Resources/guest-tools` — fall back to the checkout's
/// `SheepShaver/tools/make-guest-tools-disc.py --release-bundle` output. Installed or relocated
/// release apps never fall back to the build checkout.
pub fn locate_bundle_dir() -> Option<PathBuf> {
    let explicit = std::env::var("NS_GUEST_TOOLS_BUNDLE").ok();
    let exe = std::env::current_exe().ok();
    locate_bundle_dir_with(
        explicit.as_deref(),
        exe.as_deref(),
        Path::new(env!("CARGO_MANIFEST_DIR")),
        cfg!(any(test, debug_assertions)),
    )
}

fn locate_bundle_dir_with(
    explicit: Option<&str>,
    exe: Option<&Path>,
    manifest_dir: &Path,
    allow_dev_fallback: bool,
) -> Option<PathBuf> {
    if let Some(explicit) = explicit {
        if !explicit.is_empty() {
            return Some(PathBuf::from(explicit));
        }
    }
    let mut candidates = Vec::new();
    if let Some(exe) = exe {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("../Resources/guest-tools"));
        }
    }
    let target_dir = manifest_dir.join("target");
    let in_checkout_target = exe.map(|p| exe_inside_dir(p, &target_dir)).unwrap_or(false);
    if allow_dev_fallback || in_checkout_target {
        candidates.push(manifest_dir.join("../../SheepShaver/build/guest-tools/bundle"));
    }
    candidates.into_iter().find(|p| p.join(BUNDLE_RECORD).is_file())
}

// ------------------------------------------------------------------ host inputs

/// The bridge's state directory, by the bridge's own rule (`sheepssl_policy.cpp`
/// `state_dir_for`): `NS_SHEEPSSL_DIR`, else the account's home from the password database
/// (deliberately not `$HOME`), plus `Library/Application Support/SheepStation/sheepssl`.
pub fn sheepssl_state_dir() -> Option<PathBuf> {
    if let Ok(dir) = std::env::var("NS_SHEEPSSL_DIR") {
        if !dir.is_empty() {
            return Some(PathBuf::from(dir));
        }
    }
    account_home().map(|home| home.join("Library/Application Support/SheepStation/sheepssl"))
}

fn account_home() -> Option<PathBuf> {
    use std::ffi::CStr;
    let mut pwd: libc::passwd = unsafe { std::mem::zeroed() };
    let mut buf = vec![0 as libc::c_char; 4096];
    let mut result: *mut libc::passwd = std::ptr::null_mut();
    let rc = unsafe {
        libc::getpwuid_r(libc::getuid(), &mut pwd, buf.as_mut_ptr(), buf.len(), &mut result)
    };
    if rc != 0 || result.is_null() || pwd.pw_dir.is_null() {
        return None;
    }
    let dir = unsafe { CStr::from_ptr(pwd.pw_dir) }.to_string_lossy().into_owned();
    Some(PathBuf::from(dir))
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HostTimezone {
    pub gmt_offset_seconds: i32,
    pub dst: bool,
    pub tz_name: String,
}

fn sanitize_tz_name(raw: &str) -> String {
    let cleaned: String = raw.chars().filter(|c| (' '..='~').contains(c)).collect();
    let trimmed = cleaned.trim();
    if trimmed.is_empty() {
        "UTC".to_string()
    } else {
        trimmed.to_string()
    }
}

impl HostTimezone {
    pub fn current() -> Option<Self> {
        extern "C" {
            fn tzset();
        }
        unsafe {
            tzset();
            let now = libc::time(std::ptr::null_mut());
            if now == -1 {
                return None;
            }
            let mut tm: libc::tm = std::mem::zeroed();
            if libc::localtime_r(&now, &mut tm).is_null() {
                return None;
            }
            let tz_name = if tm.tm_zone.is_null() {
                "UTC".to_string()
            } else {
                let raw = std::ffi::CStr::from_ptr(tm.tm_zone).to_string_lossy();
                sanitize_tz_name(&raw)
            };
            Some(HostTimezone {
                gmt_offset_seconds: tm.tm_gmtoff as i32,
                dst: tm.tm_isdst > 0,
                tz_name,
            })
        }
    }
}

pub fn timezone_text(tz: Option<&HostTimezone>) -> Vec<u8> {
    match tz {
        None => "SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=0\rDST=0\rTZ_NAME=UTC\r"
            .as_bytes()
            .to_vec(),
        Some(tz) => format!(
            "SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS={}\rDST={}\rTZ_NAME={}\r",
            tz.gmt_offset_seconds,
            if tz.dst { 1 } else { 0 },
            sanitize_tz_name(&tz.tz_name),
        )
        .into_bytes(),
    }
}

/// Everything host-specific that goes on the disc: the CA certificate and host timezone.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct HostInputs {
    pub ca_der: Option<Vec<u8>>,
    pub timezone: Option<HostTimezone>,
}

impl HostInputs {
    /// Read `sheepssl-ca.der` (and nothing else) from the state directory, plus the host's
    /// local timezone. A missing or non-DER CA file is "no CA yet": the disc then says how to get
    /// one, and the next insert after the bridge has made the CA rebuilds it.
    pub fn read(state_dir: Option<&Path>) -> HostInputs {
        let ca_der = state_dir
            .and_then(|dir| fs::read(dir.join("sheepssl-ca.der")).ok())
            .filter(|der| der.len() > 4 && der.starts_with(&[0x30, 0x82]));
        let timezone = HostTimezone::current();
        HostInputs { ca_der, timezone }
    }

    fn generate(&self, generator: &str) -> Result<Vec<u8>, String> {
        match generator {
            "sheepssl-ca-der" => Ok(self.ca_der.clone().unwrap_or_default()),
            "sheepssl-ca-fingerprints" => Ok(fingerprints_text(self.ca_der.as_deref())),
            "host-timezone" => Ok(timezone_text(self.timezone.as_ref())),
            other => Err(format!("unknown Guest Tools host generator {other:?}")),
        }
    }

    fn fingerprint(&self, generator: &str) -> Option<String> {
        match generator {
            "sheepssl-ca-der" | "sheepssl-ca-fingerprints" => {
                self.ca_der.as_deref().map(sha256_hex)
            }
            "host-timezone" => Some(sha256_hex(&timezone_text(self.timezone.as_ref()))),
            _ => None,
        }
    }
}

/// (IE5 fingerprint, Navigator fingerprint) as each browser displays them. Measured on 9.2.2
/// (docs/dev/SHEEPSSL-BRIDGE-SPIKE.md, r5): IE5 shows the SHA-1 of the TBSCertificate, Navigator
/// the MD5 of the whole DER. Mirrors `make-guest-tools-disc.py` `fingerprints`.
pub fn fingerprints(der: &[u8]) -> Option<(String, String)> {
    use md5::Md5;
    use sha1::Sha1;
    let inner = match *der.get(1)? {
        0x82 => 4,
        0x81 => 3,
        _ => 2,
    };
    let first = *der.get(inner + 1)? as usize;
    let tbs_len = if first < 0x80 {
        2 + first
    } else {
        let n = first & 0x7f;
        let bytes = der.get(inner + 2..inner + 2 + n)?;
        2 + n + bytes.iter().fold(0usize, |acc, b| (acc << 8) | *b as usize)
    };
    let tbs = der.get(inner..inner + tbs_len)?;
    let colon = |bytes: &[u8]| {
        bytes.iter().map(|b| format!("{b:02X}")).collect::<Vec<_>>().join(":")
    };
    Some((colon(&Sha1::digest(tbs)), colon(&Md5::digest(der))))
}

/// The certificate component's "Fingerprints" file, byte-for-byte the same as
/// `make-guest-tools-disc.py` `fingerprints_text` (golden test on both sides).
pub fn fingerprints_text(der: Option<&[u8]>) -> Vec<u8> {
    match der.and_then(fingerprints) {
        None => "SheepStation certificate fingerprints\r\r\
                 This disc was made before this computer had a SheepStation certificate. In \
                 SheepStation, turn on SheepSSL for this Mac, start it, and insert Guest Tools \
                 again.\r"
            .as_bytes()
            .to_vec(),
        Some((sha1, md5)) => format!(
            "SheepStation certificate fingerprints\r\r\
             Compare these with what the browser shows.\r\r\
             Internet Explorer (Fingerprint):\r  {sha1}\r\r\
             Netscape (More Info, Certificate Fingerprint):\r  {md5}\r"
        )
        .into_bytes(),
    }
}

// ------------------------------------------------------------------ the minimal HFS writer

fn be16(b: &[u8], o: usize) -> Result<u16, String> {
    b.get(o..o + 2).map(|s| u16::from_be_bytes([s[0], s[1]])).ok_or_else(|| "short HFS structure".into())
}

fn be32(b: &[u8], o: usize) -> Result<u32, String> {
    b.get(o..o + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or_else(|| "short HFS structure".into())
}

/// Byte offset of the one `Apple_HFS` partition in an APM image (apm.wrap_hfs_data_only's shape).
pub fn apm_hfs_base(img: &[u8]) -> Result<usize, String> {
    const BS: usize = 512;
    if be16(img, 0)? != 0x4552 || be16(img, BS)? != 0x504d {
        return Err("Guest Tools template is not an Apple Partition Map disc".into());
    }
    let count = be32(img, BS + 4)? as usize;
    let mut found = Vec::new();
    for i in 1..=count.min(64) {
        let e = img.get(i * BS..(i + 1) * BS).ok_or("short partition map")?;
        if be16(e, 0)? != 0x504d {
            break;
        }
        let ptype = &e[48..80];
        let end = ptype.iter().position(|b| *b == 0).unwrap_or(ptype.len());
        if &ptype[..end] == b"Apple_HFS" {
            found.push(be32(e, 8)? as usize * BS);
        }
    }
    match found.as_slice() {
        [base] => Ok(*base),
        _ => Err(format!("Guest Tools template has {} Apple_HFS partitions, not 1", found.len())),
    }
}

enum PrivateDisc {
    Updates,
    Profile,
    Workshop,
}

/// The private builder emits either a standalone profile or a larger disc
/// with applications. The file picker accepts the owner's chosen basename.
pub fn check_runtime_disc(img: &[u8]) -> Result<(), String> {
    let layout = match img.len().checked_sub(64 * 512) {
        Some(size) if size == 16 << 20 => PrivateDisc::Profile,
        Some(size) if size == 32 << 20 => PrivateDisc::Workshop,
        _ => return Err("Unexpected runtime disc size".into()),
    };
    check_private_disc(img, layout)
}

pub fn check_updates_disc(img: &[u8]) -> Result<(), String> {
    check_private_disc(img, PrivateDisc::Updates)
}

/// Catalog structure prevents accidental selections. It cannot authenticate
/// executables or their payloads. Runtime forks are checked by SystemProfile.
fn check_private_disc(img: &[u8], layout: PrivateDisc) -> Result<(), String> {
    let label: &[u8] = match layout {
        PrivateDisc::Updates => b"\x0dSheep Updates",
        PrivateDisc::Profile => b"\x0eSystem Profile",
        PrivateDisc::Workshop => b"\x0eSheep Workshop",
    };
    let hfs = HfsImage::open(img)?;
    let mdb = hfs.base + 1024;
    if be16(img, 2)? != 512 || be32(img, 4)? as usize * 512 != img.len()
        || be32(img, 516)? != 1 || hfs.base != 64 * 512
        || be32(img, 524)? as usize * 512 + hfs.base != img.len()
        || img.get(mdb + 36..mdb + 36 + label.len()) != Some(label)
        || hfs.catalog_size > 512 * 1024
        || hfs.base + hfs.al_bl_st * 512 + hfs.num_blocks * hfs.al_blk_siz > img.len()
    {
        return Err("Unexpected private volume".into());
    }
    let records = hfs.leaf_records(img)?;
    let child = |parent: u32, name: &[u8]| {
        let mut matches = records.iter().filter(|(p, n, _, _)| *p == parent && n.eq_ignore_ascii_case(name));
        let (_, _, _, record) = matches.next().ok_or("Missing update item")?;
        if matches.next().is_some() { return Err("Duplicate update item"); }
        Ok(record.as_slice())
    };
    let folder = |parent, name: &[u8]| -> Result<u32, String> {
        let r = child(parent, name)?;
        if r.first() != Some(&1) || be32(r, 6)? < 16 { return Err("Invalid update folder".into()); }
        be32(r, 6)
    };
    if !matches!(layout, PrivateDisc::Updates) {
        let parent = if matches!(layout, PrivateDisc::Workshop) { folder(2, b"System Updates")? } else { 2 };
        for (name, kind) in [
            ("SystemProfile", b"APPLSyP1"),
            ("RuntimeLab", b"APPLRtL1"),
            ("Identity", b"APPLIC91"),
            ("CarbonLib", b"INITcbon"),
            ("AppleScript 1.8.3.smi", b"APPLoneb"),
        ] {
            let file = child(parent, name.as_bytes())?;
            if file.len() < 102 || file[0] != 2 || &file[4..12] != kind
                || be32(file, 26)? == 0 || be32(file, 36)? == 0
            {
                return Err(format!("Invalid runtime item {name}"));
            }
        }
        return Ok(());
    }
    let root = folder(2, b"Sheep Updates")?;
    let packages = folder(root, b"Packages")?;
    // The launcher delegates to its sibling. A legacy standalone disc
    // cannot be distinguished safely by the launcher creator alone.
    for (name, identity) in [
        (b"Sheep Update".as_slice(), b"APPLSUd1"),
        (b"SheepPkg".as_slice(), b"APPLShP1"),
    ] {
        let app = child(root, name)?;
        if root == packages || app.len() < 102 || app[0] != 2 || &app[4..12] != identity
            || be16(app, 12)? & 0x8000 != 0
            || be32(app, 26)? == 0 || be32(app, 36)? == 0
        {
            return Err("Missing or invalid updater or package manager".into());
        }
    }
    // These are layout witnesses. SheepPkg owns the full package and
    // receipt checks. A successful probe does not establish authenticity.
    for name in ["Monitor 1.shp", "Monitor 2.shp", "SheepDisk.shp", "SheepEdit.shp"] {
        let file = child(packages, name.as_bytes())?;
        if file.len() < 102 || file[0] != 2 || be32(file, 26)? == 0 {
            return Err("Missing update package".into());
        }
    }
    Ok(())
}

/// Structural check for `<kit>/UnClassic.dsk`: APM partition with a single writable
/// `Apple_HFS` volume labeled `UnClassic`, carrying `Software Center` (`APPL`/`UcSc`)
/// and hidden `UnclassicApp.bin` (`APPL`/`UcAp`) with nonempty forks.
/// Structural checks catch corrupt or wrong images; they cannot authenticate code.
pub fn check_unclassic_disc(img: &[u8]) -> Result<(), String> {
    let hfs = HfsImage::open(img)?;
    let mdb = hfs.base + 1024;
    let label = b"\x09UnClassic";
    if img.get(mdb + 36..mdb + 36 + label.len()) != Some(label)
        || hfs.catalog_size > 512 * 1024
        || hfs.base + hfs.al_bl_st * 512 + hfs.num_blocks * hfs.al_blk_siz > img.len()
    {
        return Err("Unexpected UnClassic volume".into());
    }
    let records = hfs.leaf_records(img)?;
    for (name, identity, require_hidden) in [
        ("Software Center", b"APPLUcSc", false),
        ("UnclassicApp.bin", b"APPLUcAp", true),
    ] {
        let mut matches = records
            .iter()
            .filter(|(p, n, _, _)| *p == 2 && n.eq_ignore_ascii_case(name.as_bytes()));
        let (_, _, _, file) = matches
            .next()
            .ok_or_else(|| format!("Missing UnClassic item {name}"))?;
        if matches.next().is_some() {
            return Err(format!("Duplicate UnClassic item {name}"));
        }
        let flags = be16(file, 12)?;
        if file.len() < 102
            || file[0] != 2
            || &file[4..12] != identity
            || (flags & 0x8000) != 0
            || (require_hidden && (flags & 0x4000) == 0)
            || be32(file, 26)? == 0
            || be32(file, 36)? == 0
        {
            return Err(format!("Invalid UnClassic item {name}"));
        }
    }
    Ok(())
}

/// One catalog file record located in the image: where its fields live, so they can be patched.
#[derive(Debug, Clone, PartialEq)]
struct CatalogFile {
    /// Absolute image offset of the record's data part (cdrType).
    record_at: usize,
    dlen: u32,
    dpylen: u32,
    dext: [(u16, u16); 3],
    file_type: [u8; 4],
    creator: [u8; 4],
}

struct HfsImage {
    base: usize,
    al_blk_siz: usize,
    al_bl_st: usize,
    num_blocks: usize,
    /// (catalog logical offset, image offset, length) for each catalog extent.
    catalog_runs: Vec<(usize, usize, usize)>,
    catalog_size: usize,
}

impl HfsImage {
    fn open(img: &[u8]) -> Result<HfsImage, String> {
        let base = apm_hfs_base(img)?;
        let mdb = base + 1024;
        if be16(img, mdb)? != 0x4244 {
            return Err("Guest Tools template has no HFS volume".into());
        }
        let num_blocks = be16(img, mdb + 18)? as usize;
        let al_blk_siz = be32(img, mdb + 20)? as usize;
        let al_bl_st = be16(img, mdb + 28)? as usize;
        if al_blk_siz == 0 || al_blk_siz % 512 != 0 {
            return Err("Guest Tools template has an invalid allocation-block size".into());
        }
        let catalog_size = be32(img, mdb + 146)? as usize;
        let mut catalog_runs = Vec::new();
        let mut logical = 0usize;
        for i in 0..3 {
            let start = be16(img, mdb + 150 + i * 4)? as usize;
            let count = be16(img, mdb + 152 + i * 4)? as usize;
            if count == 0 {
                continue;
            }
            if start + count > num_blocks {
                return Err("Guest Tools catalog extent lies outside the volume".into());
            }
            let at = base + al_bl_st * 512 + start * al_blk_siz;
            catalog_runs.push((logical, at, count * al_blk_siz));
            logical += count * al_blk_siz;
        }
        // A catalog spilling into the extents-overflow file is not something this writer reads;
        // the template is small and freshly formatted, so it never should.
        if logical < catalog_size {
            return Err("Guest Tools template catalog uses overflow extents".into());
        }
        Ok(HfsImage { base, al_blk_siz, al_bl_st, num_blocks, catalog_runs, catalog_size })
    }

    fn catalog_at(&self, logical: usize) -> Result<usize, String> {
        self.catalog_runs
            .iter()
            .find(|(start, _, len)| logical >= *start && logical < start + len)
            .map(|(start, at, _)| at + (logical - start))
            .ok_or_else(|| "catalog offset outside its extents".into())
    }

    fn node<'a>(&self, img: &'a [u8], index: usize, node_size: usize) -> Result<&'a [u8], String> {
        let logical = index * node_size;
        if logical + node_size > self.catalog_size {
            return Err("catalog node outside the catalog file".into());
        }
        let at = self.catalog_at(logical)?;
        // Nodes never straddle extents: extents are whole allocation blocks, a multiple of 512.
        if self.catalog_at(logical + node_size - 1)? != at + node_size - 1 {
            return Err("catalog node straddles extents".into());
        }
        img.get(at..at + node_size).ok_or_else(|| "catalog node outside the image".into())
    }

    /// Every leaf record as (key parent ID, name, absolute offset of its data, the record).
    fn leaf_records(&self, img: &[u8]) -> Result<Vec<(u32, Vec<u8>, usize, Vec<u8>)>, String> {
        let header = self.node(img, 0, 512)?;
        let first_leaf = be32(header, 14 + 10)? as usize;
        let node_size = be16(header, 14 + 18)? as usize;
        if node_size != 512 {
            return Err(format!("unexpected HFS catalog node size {node_size}"));
        }
        let mut out = Vec::new();
        let mut node_index = first_leaf;
        let mut seen = HashSet::new();
        while node_index != 0 {
            if !seen.insert(node_index) {
                return Err("cycle in the HFS catalog leaf chain".into());
            }
            let node = self.node(img, node_index, node_size)?;
            let node_at = self.catalog_at(node_index * node_size)?;
            if node[8] as i8 != -1 {
                return Err("HFS catalog leaf chain reaches a non-leaf node".into());
            }
            let nrec = be16(node, 10)? as usize;
            if nrec > (node_size - 14) / 2 {
                return Err("unsafe HFS catalog record count".into());
            }
            let offsets: Vec<usize> = (0..=nrec)
                .map(|i| be16(node, node_size - 2 * (i + 1)).map(|v| v as usize))
                .collect::<Result<_, _>>()?;
            for pair in offsets.windows(2) {
                let (start, end) = (pair[0], pair[1]);
                if start < 14 || end <= start || end > node_size {
                    return Err("invalid HFS catalog record offsets".into());
                }
                let rec = &node[start..end];
                let key_len = rec[0] as usize;
                if key_len < 6 || 1 + key_len > rec.len() {
                    continue; // a deleted or empty key
                }
                let parent = be32(rec, 2)?;
                let name_len = rec[6] as usize;
                let name = rec.get(7..7 + name_len).ok_or("catalog name past its key")?.to_vec();
                let data = 1 + key_len + ((1 + key_len) & 1);
                if data >= rec.len() {
                    continue;
                }
                out.push((parent, name, node_at + start + data, rec[data..].to_vec()));
            }
            node_index = be32(node, 0)? as usize;
        }
        Ok(out)
    }

    /// Find `folder:name` (folder may be empty for the root, CNID 2). Names compare ASCII
    /// case-insensitively, as HFS does for the ASCII names the manifest allows.
    fn find_file(&self, img: &[u8], folder: &str, name: &str) -> Result<CatalogFile, String> {
        let records = self.leaf_records(img)?;
        let eq = |a: &[u8], b: &str| a.eq_ignore_ascii_case(b.as_bytes());
        let parent = if folder.is_empty() {
            2
        } else {
            records
                .iter()
                .find(|(p, n, _, r)| *p == 2 && eq(n, folder) && r.first() == Some(&1))
                .map(|(_, _, _, r)| be32(r, 6))
                .transpose()?
                .ok_or_else(|| format!("Guest Tools template has no folder {folder:?}"))?
        };
        let (_, _, at, r) = records
            .iter()
            .find(|(p, n, _, r)| *p == parent && eq(n, name) && r.first() == Some(&2))
            .ok_or_else(|| format!("Guest Tools template has no file {folder}:{name}"))?;
        if r.len() < 102 {
            return Err("short HFS file record".into());
        }
        let ext = |i: usize| -> Result<(u16, u16), String> { Ok((be16(r, 74 + i * 4)?, be16(r, 76 + i * 4)?)) };
        Ok(CatalogFile {
            record_at: *at,
            dlen: be32(r, 26)?,
            dpylen: be32(r, 30)?,
            dext: [ext(0)?, ext(1)?, ext(2)?],
            file_type: r[4..8].try_into().unwrap(),
            creator: r[8..12].try_into().unwrap(),
        })
    }

    /// Write `data` into an untouched placeholder of exactly `reserve` bytes in one extent and
    /// set its logical length. Refuses anything else, so it can never write outside the file.
    fn fill_file(&self, img: &mut [u8], folder: &str, entry: &FileEntry, data: &[u8]) -> Result<(), String> {
        let reserve = entry.reserve_bytes.ok_or("host file without reserve_bytes")? as usize;
        let file = self.find_file(img, folder, &entry.name)?;
        let label = format!("{folder}:{}", entry.name);
        if file.file_type != entry.file_type.as_bytes() || file.creator != entry.creator.as_bytes() {
            return Err(format!("{label}: type/creator differ from the manifest"));
        }
        let (start, count) = file.dext[0];
        if file.dlen as usize != reserve || count == 0 || file.dext[1].1 != 0 || file.dext[2].1 != 0 {
            return Err(format!("{label}: not an untouched {reserve}-byte placeholder"));
        }
        let allocated = (count as usize * self.al_blk_siz).min(file.dpylen as usize);
        if (start as usize + count as usize) > self.num_blocks || allocated < reserve {
            return Err(format!("{label}: placeholder extent is invalid"));
        }
        if data.len() > reserve {
            return Err(format!("{label}: {} bytes exceed the {reserve}-byte reserve", data.len()));
        }
        let at = self.base + self.al_bl_st * 512 + start as usize * self.al_blk_siz;
        let region = img.get_mut(at..at + reserve).ok_or("placeholder outside the image")?;
        region.fill(0);
        region[..data.len()].copy_from_slice(data);
        let len_at = file.record_at + 26;
        img[len_at..len_at + 4].copy_from_slice(&(data.len() as u32).to_be_bytes());
        Ok(())
    }
}

/// Fill every host file of `manifest` in a template image.
pub fn fill_template(manifest: &Manifest, img: &mut [u8], inputs: &HostInputs) -> Result<(), String> {
    let hfs = HfsImage::open(img)?;
    for (component, entry) in manifest.host_files() {
        let data = inputs.generate(entry.host.as_deref().unwrap())?;
        hfs.fill_file(img, &component.folder, entry, &data)?;
    }
    Ok(())
}

/// Read one file's data fork (tests and the post-build self-check).
pub fn read_file(img: &[u8], folder: &str, name: &str) -> Result<Vec<u8>, String> {
    let hfs = HfsImage::open(img)?;
    let file = hfs.find_file(img, folder, name)?;
    let (start, count) = file.dext[0];
    if file.dext[1].1 != 0 || (file.dlen as usize) > count as usize * hfs.al_blk_siz {
        return Err("multi-extent files are not read here".into());
    }
    let at = hfs.base + hfs.al_bl_st * 512 + start as usize * hfs.al_blk_siz;
    img.get(at..at + file.dlen as usize).map(<[u8]>::to_vec).ok_or_else(|| "file outside image".into())
}

// ------------------------------------------------------------------ disc lifecycle

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct Stamp {
    pub schema: String,
    pub disc_version: u32,
    pub components: BTreeMap<String, u32>,
    pub template_sha256: String,
    /// Host generator -> SHA-256 of its input, or None when the input does not exist yet.
    pub host_inputs: BTreeMap<String, Option<String>>,
    pub image: String,
    pub image_sha256: String,
}

fn wanted_stamp(bundle: &Bundle, inputs: &HostInputs) -> Stamp {
    Stamp {
        schema: STAMP_SCHEMA.into(),
        disc_version: bundle.manifest.disc_version,
        components: bundle.record.components.clone(),
        template_sha256: bundle.record.template_sha256.clone(),
        host_inputs: bundle
            .manifest
            .host_files()
            .map(|(_, f)| {
                let g = f.host.clone().unwrap();
                let fp = inputs.fingerprint(&g);
                (g, fp)
            })
            .collect(),
        image: String::new(),
        image_sha256: String::new(),
    }
}

fn same_inputs(a: &Stamp, b: &Stamp) -> bool {
    a.schema == b.schema
        && a.disc_version == b.disc_version
        && a.components == b.components
        && a.template_sha256 == b.template_sha256
        && a.host_inputs == b.host_inputs
}

#[derive(Debug, Clone, PartialEq)]
pub struct EnsuredDisc {
    pub path: PathBuf,
    pub rebuilt: bool,
    pub stamp: Stamp,
}

/// Return this host's current Guest Tools disc in `out_dir`, building it when the stamp says
/// the bundle or a host input changed, or when the image is missing or altered. `in_use` are
/// paths some Mac has in its drive; only other old discs are removed.
pub fn ensure_disc(
    bundle: &Bundle,
    out_dir: &Path,
    inputs: &HostInputs,
    in_use: &HashSet<PathBuf>,
) -> Result<EnsuredDisc, String> {
    ensure_variant(bundle, out_dir, inputs, in_use, false)
}

// Keep the startup image and its stamp out of the manual disc cache. A
// subsequent ordinary insertion must never inherit an AutoStart request.
const STARTUP_DIR: &str = "first-start";

pub fn ensure_startup_disc(
    bundle: &Bundle,
    out_dir: &Path,
    inputs: &HostInputs,
    in_use: &HashSet<PathBuf>,
) -> Result<EnsuredDisc, String> {
    ensure_variant(bundle, &out_dir.join(STARTUP_DIR), inputs, in_use, true)
}

fn request_setup(img: &mut [u8]) -> Result<(), String> {
    let hfs = HfsImage::open(img)?;
    let target = hfs.find_file(img, "", "Start Setup")?;
    if &target.file_type != b"APPL" || &target.creator != b"NSGT"
        || be16(img, target.record_at + 12)? & 0x4000 == 0
    {
        return Err("Guest Tools setup target is not the hidden wizard".into());
    }
    // QuickTime CD AutoStart uses a four-byte signature and an eleven-byte
    // Pascal filename. Never change the guest's AutoPlay preference.
    let slot = img.get_mut(hfs.base + 106..hfs.base + 122).ok_or("short HFS boot block")?;
    if slot.iter().any(|&byte| byte != 0) {
        return Err("Guest Tools boot block is already in use".into());
    }
    slot.copy_from_slice(b"\0jph\x0bStart Setup");
    Ok(())
}

fn ensure_variant(
    bundle: &Bundle,
    out_dir: &Path,
    inputs: &HostInputs,
    in_use: &HashSet<PathBuf>,
    startup: bool,
) -> Result<EnsuredDisc, String> {
    let wanted = wanted_stamp(bundle, inputs);
    let stamp_path = out_dir.join(STAMP);
    if let Some(current) = fs::read(&stamp_path).ok().and_then(|b| serde_json::from_slice::<Stamp>(&b).ok()) {
        let path = out_dir.join(&current.image);
        // Re-derive auto-launch media from the verified template on every request.
        if !startup && same_inputs(&current, &wanted)
            && current.image.starts_with(DISC_PREFIX)
            && !current.image.contains('/')
            && fs::read(&path).map(|b| sha256_hex(&b) == current.image_sha256).unwrap_or(false)
        {
            return Ok(EnsuredDisc { path, rebuilt: false, stamp: current });
        }
    }
    let mut img = fs::read(bundle.template_path())
        .map_err(|e| format!("Guest Tools template is missing: {e}"))?;
    if sha256_hex(&img) != bundle.record.template_sha256 {
        return Err("Guest Tools template does not match its bundle record; reinstall SheepStation".into());
    }
    fill_template(&bundle.manifest, &mut img, inputs)?;
    if startup { request_setup(&mut img)?; }
    let image_sha256 = sha256_hex(&img);
    let name = format!("{DISC_PREFIX}{}.img", &image_sha256[..16]);
    fs::create_dir_all(out_dir).map_err(|e| format!("Could not create {}: {e}", out_dir.display()))?;
    let path = out_dir.join(&name);
    if !path.is_file() || fs::read(&path).map(|b| sha256_hex(&b) != image_sha256).unwrap_or(true) {
        let tmp = out_dir.join(format!(".{name}.part"));
        fs::write(&tmp, &img).map_err(|e| format!("Could not write the Guest Tools disc: {e}"))?;
        fs::rename(&tmp, &path).map_err(|e| format!("Could not write the Guest Tools disc: {e}"))?;
    }
    let stamp = Stamp { image: name, image_sha256, ..wanted };
    let tmp = out_dir.join(format!(".{STAMP}.part"));
    fs::write(&tmp, serde_json::to_vec_pretty(&stamp).unwrap())
        .and_then(|_| fs::rename(&tmp, &stamp_path))
        .map_err(|e| format!("Could not record the Guest Tools disc: {e}"))?;
    if let Ok(read) = fs::read_dir(out_dir) {
        for entry in read.flatten() {
            let p = entry.path();
            let file_name = entry.file_name().to_string_lossy().into_owned();
            if file_name.starts_with(DISC_PREFIX) && file_name.ends_with(".img") && p != path && !in_use.contains(&p) {
                let _ = fs::remove_file(&p);
            }
        }
    }
    Ok(EnsuredDisc { path, rebuilt: true, stamp })
}

// ------------------------------------------------------------------ status for the UI

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq, Eq)]
pub struct SeenGuestTools {
    pub disc_version: u32,
    #[serde(default)]
    pub components: BTreeMap<String, u32>,
}

impl SeenGuestTools {
    pub fn from_stamp(stamp: &Stamp) -> Self {
        SeenGuestTools {
            disc_version: stamp.disc_version,
            components: stamp.components.clone(),
        }
    }
}

/// Guest-reported installation state from the in-guest Guest Tools handshake
/// (`[SHEEPSTATION-SETTINGS]guest-tools-installed`), distinct from `SeenGuestTools`
/// which only records disc insertion. Optional on `VmProfile` for backward compatibility.
///
/// Design precedent: `utmapp/UTM` (`SPICE vdagent`), `insidegui/VirtualBuddy`
/// (`GuestAdditionsDiskImage.swift`), `mihaip/infinite-mac`.
#[derive(Debug, Clone, Default, Deserialize, Serialize, PartialEq, Eq)]
pub struct InstalledGuestTools {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub disc_version: Option<u32>,
    #[serde(default)]
    pub cert_installed: bool,
    #[serde(default)]
    pub tz_installed: bool,
}

impl InstalledGuestTools {
    pub fn merge_report(&mut self, disc: u32, cert: bool, tz: bool) {
        if disc > 0 {
            self.disc_version = Some(self.disc_version.map_or(disc, |prev| prev.max(disc)));
        }
        self.cert_installed |= cert;
        self.tz_installed |= tz;
    }
}

/// Validate a reverse-pushed `guest_tools_installed` event before persisting it.
/// Rejects out-of-range disc versions and empty no-op reports (`disc == 0 && !cert && !tz`).
pub fn validate_installed_report(disc: u32, cert: bool, tz: bool) -> Option<InstalledGuestTools> {
    if disc > MAX_INSTALLED_DISC_VERSION || (disc == 0 && !cert && !tz) {
        return None;
    }
    Some(InstalledGuestTools {
        disc_version: (disc > 0).then_some(disc),
        cert_installed: cert,
        tz_installed: tz,
    })
}

pub fn is_startup_disc(path: &Path, disc_dir: &Path) -> bool {
    path.parent() == Some(disc_dir.join(STARTUP_DIR).as_path())
        && path.file_name().and_then(|n| n.to_str())
            .and_then(|n| n.strip_prefix(DISC_PREFIX))
            .and_then(|n| n.strip_suffix(".img"))
            .is_some_and(|digest| digest.len() == 16 && digest.bytes().all(|b| b.is_ascii_hexdigit()))
}

pub fn is_guest_tools_disc_in(path: &Path, disc_dir: &Path) -> bool {
    (path.parent() == Some(disc_dir) || path.parent() == Some(disc_dir.join(STARTUP_DIR).as_path()))
        && path
            .file_name()
            .is_some_and(|name| name.to_string_lossy().starts_with(DISC_PREFIX))
}

pub fn current_stamp(out_dir: &Path) -> Option<Stamp> {
    let current = fs::read(out_dir.join(STAMP))
        .ok()
        .and_then(|b| serde_json::from_slice::<Stamp>(&b).ok())?;
    if current.schema != STAMP_SCHEMA
        || !current.image.starts_with(DISC_PREFIX)
        || current.image.contains('/')
    {
        return None;
    }
    Some(current)
}

/// Whether `runtime_optical_media` currently holds a Guest Tools disc path in `disc_dir` that
/// differs from the current stamp's image, without rebuilding the disc during a status check.
pub fn holding_older_disc(
    runtime_optical_media: Option<&str>,
    disc_dir: &Path,
    bundle: Option<&Bundle>,
) -> bool {
    let Some(path_str) = runtime_optical_media else {
        return false;
    };
    let path = Path::new(path_str);
    if !is_guest_tools_disc_in(path, disc_dir) {
        return false;
    }
    let Some(disc_dir) = path.parent() else { return false; };
    let Some(stamp) = current_stamp(disc_dir) else {
        return true;
    };
    if let Some(bundle) = bundle {
        if stamp.disc_version != bundle.manifest.disc_version
            || stamp.components != bundle.record.components
            || stamp.template_sha256 != bundle.record.template_sha256
        {
            return true;
        }
    }
    path != disc_dir.join(&stamp.image)
}

#[derive(Debug, Clone, Serialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct ComponentStatus {
    pub id: String,
    pub name: String,
    pub version: u32,
    pub description: String,
    pub folder: String,
    pub instructions: Option<String>,
    pub guide_url: Option<String>,
    /// None when the component has no check, or one this app cannot evaluate.
    pub applies: Option<bool>,
    pub note: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub wizard_order: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub wizard_default: Option<bool>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub wizard_entry: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub wizard_mode: Option<String>,
}

#[derive(Debug, Clone, Serialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct GuestToolsStatus {
    /// Whether this app has a usable Guest Tools bundle.
    pub available: bool,
    pub unavailable_reason: Option<String>,
    pub volume_name: String,
    pub disc_version: u32,
    pub components: Vec<ComponentStatus>,
    pub update_available: bool,
    pub seen_disc_version: Option<u32>,
    pub updated_components: Vec<String>,
    pub holding_older_disc: bool,
    pub installed_disc_version: Option<u32>,
    pub cert_installed: bool,
    pub tz_installed: bool,
    #[serde(default)]
    pub unclassic_disk_attached: bool,
}

/// What the per-Mac applicability checks need to know.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct MacFacts {
    pub sheepssl_on: bool,
    pub printer_on: bool,
}

pub fn status(
    bundle: Result<&Bundle, String>,
    facts: MacFacts,
    seen: Option<&SeenGuestTools>,
    installed: Option<&InstalledGuestTools>,
    holding_older_disc: bool,
) -> GuestToolsStatus {
    let seen_disc_version = seen.map(|s| s.disc_version);
    let installed_disc_version = installed.and_then(|i| i.disc_version);
    let cert_installed = installed.is_some_and(|i| i.cert_installed);
    let tz_installed = installed.is_some_and(|i| i.tz_installed);
    match bundle {
        Err(reason) => GuestToolsStatus {
            available: false,
            unavailable_reason: Some(reason),
            volume_name: String::new(),
            disc_version: 0,
            components: Vec::new(),
            update_available: false,
            seen_disc_version,
            updated_components: Vec::new(),
            holding_older_disc,
            installed_disc_version,
            cert_installed,
            tz_installed,
            unclassic_disk_attached: false,
        },
        Ok(bundle) => {
            let updated_components: Vec<String> = match seen {
                None => Vec::new(),
                Some(s) => bundle
                    .manifest
                    .components
                    .iter()
                    .filter(|c| match s.components.get(&c.id) {
                        None => true,
                        Some(&prev) => c.version > prev,
                    })
                    .map(|c| c.id.clone())
                    .collect(),
            };
            let update_available = match (seen, installed_disc_version) {
                (Some(s), inst_opt) => {
                    (bundle.manifest.disc_version > s.disc_version
                        || !updated_components.is_empty())
                        && inst_opt.is_none_or(|v| bundle.manifest.disc_version > v)
                }
                (None, Some(inst_ver)) => bundle.manifest.disc_version > inst_ver,
                (None, None) => false,
            };
            GuestToolsStatus {
                available: true,
                unavailable_reason: None,
                volume_name: bundle.manifest.volume_name.clone(),
                disc_version: bundle.manifest.disc_version,
                components: bundle
                    .manifest
                    .components
                    .iter()
                    .map(|c| {
                        let applies = match c.applies_when.as_deref() {
                            Some(CHECK_SHEEPSSL_ON) => Some(facts.sheepssl_on),
                            Some(CHECK_PRINTER_ON) => Some(facts.printer_on),
                            _ => None,
                        };
                        ComponentStatus {
                            id: c.id.clone(),
                            name: c.name.clone(),
                            version: c.version,
                            description: c.description.clone(),
                            folder: c.folder.clone(),
                            instructions: c.instructions.clone(),
                            guide_url: c.guide_url.clone(),
                            applies,
                            note: if applies == Some(false) {
                                c.not_applicable_note.clone()
                            } else {
                                None
                            },
                            wizard_order: c.wizard_order,
                            wizard_default: c.wizard_default,
                            wizard_entry: c.wizard_entry.clone(),
                            wizard_mode: c.wizard_mode.clone(),
                        }
                    })
                    .collect(),
                update_available,
                seen_disc_version,
                updated_components,
                holding_older_disc,
                installed_disc_version,
                cert_installed,
                tz_installed,
                unclassic_disk_attached: false,
            }
        }
    }
}

/// Whether SheepSSL runs for a Mac with these prefs: an explicit On (`true`, or `on` from the
/// three-state setting in #3754), Internet (NAT) networking, and an engine built with SheepSSL.
/// Automatic (no key, or `auto`) follows the engine's product default (on as of #3757);
/// `automatic_on` carries it when the caller knows it.
pub fn sheepssl_effective(pref: Option<&str>, network_ok: bool, engine_built: bool, automatic_on: bool) -> bool {
    let wanted = match pref {
        Some("true") | Some("on") => true,
        None | Some("auto") => automatic_on,
        _ => false,
    };
    wanted && network_ok && engine_built
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    // The same synthetic DER as SheepShaver/tools/test_make_guest_tools_disc.py (FAKE_CA): a
    // SEQUENCE holding a 300-byte "TBS" SEQUENCE and a trailer. Not a certificate.
    fn fake_ca() -> Vec<u8> {
        let mut tbs = vec![0x30, 0x82, 0x01, 0x2c];
        tbs.extend(0u8..=255);
        tbs.extend([0u8; 44]);
        let mut body = tbs;
        body.extend([0x30, 0x03, 0x02, 0x01, 0x00]);
        let mut der = vec![0x30, 0x82];
        der.extend((body.len() as u16).to_be_bytes());
        der.extend(body);
        der
    }

    #[test]
    fn fingerprints_text_matches_the_disc_builder() {
        // Golden SHA-256 shared with test_make_guest_tools_disc.py.
        assert_eq!(
            sha256_hex(&fingerprints_text(Some(&fake_ca()))),
            "c52a58cdb17dce12da9dab7fd2944b13d9ca2968f7219ecec6dc346683b5b25b"
        );
        let missing = String::from_utf8(fingerprints_text(None)).unwrap();
        assert!(missing.contains("insert Guest Tools again"));
        assert!(!missing.contains('\n'));
    }

    fn manifest_json() -> serde_json::Value {
        serde_json::json!({
            "schema": SCHEMA, "disc_version": 2, "volume_name": "Test Guest Tools",
            "components": [
                {"id": "alpha", "name": "Alpha", "version": 1, "description": "First.",
                 "folder": "Alpha Tool",
                 "files": [{"name": "Read Me", "source": "a.txt", "type": "TEXT", "creator": "ttxt"}]},
                {"id": "beta", "name": "Beta", "version": 4, "description": "Second.",
                 "folder": "Beta Tool", "applies_when": "sheepssl-on", "not_applicable_note": "Off.",
                 "files": [
                    {"name": "Cert", "host": "sheepssl-ca-der", "reserve_bytes": 4096, "type": "BINA", "creator": "????"},
                    {"name": "Fingerprints", "host": "sheepssl-ca-fingerprints", "reserve_bytes": 1024, "type": "TEXT", "creator": "ttxt"}
                 ]}
            ]
        })
    }

    fn parse(value: &serde_json::Value) -> Result<Manifest, String> {
        Manifest::parse(&serde_json::to_vec(value).unwrap())
    }

    #[test]
    #[ignore = "requires a private System Profile or Sheep Workshop image"]
    fn check_local_runtime_image() {
        use crate::guest_services::Disc;
        let path = PathBuf::from(std::env::var_os("SHEEP_RUNTIME_IMAGE").unwrap());
        let mut bytes = Disc::Runtime.read(&path).unwrap();
        assert!(Disc::Depot.read(&path).is_err());
        assert!(Disc::Updates.read(&path).is_err());
        let hfs = HfsImage::open(&bytes).unwrap();
        let folder = if bytes.len() > 32 << 20 { "System Updates" } else { "" };
        // A type can also appear in unused node space. Damage the active
        // record in memory so the negative test exercises catalog validation.
        for name in ["SystemProfile", "CarbonLib", "AppleScript 1.8.3.smi", "RuntimeLab", "Identity"] {
            let at = hfs.find_file(&bytes, folder, name).unwrap().record_at + 4;
            bytes[at] ^= 1;
            assert!(check_runtime_disc(&bytes).is_err(), "{name}");
            bytes[at] ^= 1;
        }
    }

    #[test]
    fn the_shipped_manifest_is_valid() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/guest-tools/guest-tools.json");
        let manifest = Manifest::parse(&fs::read(path).unwrap()).unwrap();
        assert_eq!(manifest.disc_version, 11);
        let settings_comp = manifest.components.iter().find(|c| c.id == "sheepstation-settings").unwrap();
        assert_eq!(settings_comp.folder, "SheepStation Settings");
        assert_eq!(settings_comp.wizard_order, Some(65));
        assert_eq!(settings_comp.wizard_entry.as_deref(), Some("SheepStation Settings"));
        let hib_comp = manifest.components.iter().find(|c| c.id == "hibernate").unwrap();
        assert_eq!(hib_comp.version, 2);
        let cam_comp = manifest.components.iter().find(|c| c.id == "webcam").unwrap();
        assert_eq!(cam_comp.version, 2);
        assert_eq!(cam_comp.folder, "Webcam");
        assert_eq!(cam_comp.wizard_order, Some(29));
        assert_eq!(cam_comp.wizard_entry.as_deref(), Some("Setup Webcam"));
        let printer_comp = manifest.components.iter().find(|c| c.id == "sheepstation-printer").unwrap();
        assert_eq!(printer_comp.folder, "SheepStation Printer");
        assert_eq!(printer_comp.applies_when.as_deref(), Some(CHECK_PRINTER_ON));
        assert_eq!(printer_comp.wizard_order, Some(25));
        assert_eq!(printer_comp.wizard_entry.as_deref(), Some("Setup Printer"));
        assert_eq!(manifest.volume_name, "SheepStation Guest Tools");
        assert_eq!(
            manifest.wizard,
            Some(WizardEntry {
                name: "Setup Guest Tools".into(),
                artifact: "setup-guest-tools".into(),
                file_type: "APPL".into(),
                creator: "NSGT".into(),
            })
        );
        let cert = manifest.components.iter().find(|c| c.id == "secure-web-certificate").unwrap();
        assert_eq!(cert.folder, "Secure Web Certificate");
        assert_eq!(cert.applies_when.as_deref(), Some(CHECK_SHEEPSSL_ON));
        assert_eq!(cert.wizard_order, Some(10));
        assert_eq!(cert.wizard_default, Some(true));
        assert_eq!(cert.wizard_entry.as_deref(), Some("Install Certificate"));
        assert_eq!(cert.wizard_mode.as_deref(), Some("interactive"));
        // The bridge's fallback guide page (sheepssl_guide.h) is linked beside the item.
        assert_eq!(cert.guide_url.as_deref(), Some("http://10.0.2.2:4430/"));
        assert!(cert.instructions.as_deref().unwrap().contains("Install Certificate"));
        // The program is one artifact among the files, not assumed to be the only one.
        assert!(cert.files.iter().any(|f| f.artifact.as_deref() == Some("install-certificate")));
        let desktop = manifest.components.iter().find(|c| c.id == "desktop-setup").unwrap();
        assert_eq!(desktop.folder, "Desktop Setup");
        assert_eq!(desktop.wizard_order, Some(45));
        assert_eq!(desktop.wizard_default, Some(false));
        assert_eq!(desktop.wizard_entry.as_deref(), Some("Desktop Setup"));
        assert_eq!(desktop.wizard_mode.as_deref(), Some("interactive"));
        assert!(desktop.files.iter().any(|f| f.artifact.as_deref() == Some("desktop-setup")));
        let preset = manifest.components.iter().find(|c| c.id == "system-preset").unwrap();
        assert_eq!(preset.folder, "System Preset");
        assert_eq!(preset.wizard_order, Some(55));
        assert_eq!(preset.wizard_default, Some(false));
        assert_eq!(preset.wizard_entry.as_deref(), Some("System Preset"));
        assert_eq!(preset.wizard_mode.as_deref(), Some("run"));
        assert!(preset.files.iter().any(|f| f.artifact.as_deref() == Some("system-preset")));
        let classic = manifest.components.iter().find(|c| c.id == "get-classic-software").unwrap();
        assert_eq!(classic.folder, "Get Classic Software");
        assert_eq!(classic.wizard_order, Some(60));
        assert_eq!(classic.wizard_default, Some(false));
        assert_eq!(classic.wizard_entry.as_deref(), Some("Get Classic Software"));
        assert_eq!(classic.wizard_mode.as_deref(), Some("run"));
        assert!(classic.files.iter().any(|f| f.artifact.as_deref() == Some("get-classic-software")));
    }

    #[test]
    fn invalid_manifests_are_refused() {
        let cases: Vec<(Box<dyn Fn(&mut serde_json::Value)>, &str)> = vec![
            (Box::new(|m| m["schema"] = "x/2".into()), "schema"),
            (Box::new(|m| m["disc_version"] = 0.into()), "disc_version"),
            (Box::new(|m| { let c = m["components"][0].clone(); m["components"].as_array_mut().unwrap().push(c) }), "duplicate component"),
            (Box::new(|m| m["components"][0]["folder"] = "x".repeat(32).into()), "31"),
            (Box::new(|m| m["components"][0]["folder"] = "a:b".into()), "':'"),
            (Box::new(|m| m["components"][0]["folder"] = "read me".into()), "already used"),
            (Box::new(|m| m["components"][0]["folder"] = "Guest Tools Index".into()), "already used"),
            (Box::new(|m| m["components"][1]["folder"] = "alpha tool".into()), "already used"),
            (Box::new(|m| m["components"][1]["files"][0]["host"] = "private-key".into()), "host generator"),
            (Box::new(|m| m["components"][1]["files"][0]["reserve_bytes"] = 0.into()), "reserve_bytes"),
            (Box::new(|m| m["components"][0]["files"][0]["artifact"] = "x".into()), "exactly one"),
            (Box::new(|m| m["components"][1]["not_applicable_note"] = serde_json::Value::Null), "not_applicable_note"),
            (Box::new(|m| m["components"][0]["wizard_order"] = 10.into()), "wizard metadata requires"),
            (Box::new(|m| {
                m["components"][0]["wizard_order"] = 0.into();
                m["components"][0]["wizard_default"] = true.into();
                m["components"][0]["wizard_entry"] = "Read Me".into();
                m["components"][0]["wizard_mode"] = "run".into();
            }), "wizard_order"),
            (Box::new(|m| {
                m["components"][0]["wizard_order"] = 10.into();
                m["components"][0]["wizard_default"] = true.into();
                m["components"][0]["wizard_entry"] = "Missing".into();
                m["components"][0]["wizard_mode"] = "run".into();
            }), "wizard_entry"),
            (Box::new(|m| {
                m["components"][0]["wizard_order"] = 10.into();
                m["components"][0]["wizard_default"] = true.into();
                m["components"][0]["wizard_entry"] = "Read Me".into();
                m["components"][0]["wizard_mode"] = "auto".into();
            }), "wizard_mode"),
            (Box::new(|m| {
                m["components"][0]["name"] = "Bad|Name".into();
                m["components"][0]["wizard_order"] = 10.into();
                m["components"][0]["wizard_default"] = true.into();
                m["components"][0]["wizard_entry"] = "Read Me".into();
                m["components"][0]["wizard_mode"] = "run".into();
            }), "must not contain"),
            (Box::new(|m| m["wizard"] = serde_json::json!({"name": "Guest Tools Index", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"})), "already used"),
            (Box::new(|m| m["wizard"] = serde_json::json!({"name": "Alpha Tool", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"})), "already used"),
            (Box::new(|m| m["wizard"] = serde_json::json!({"name": "Setup Guest Tools", "artifact": " ", "type": "APPL", "creator": "NSGT"})), "artifact"),
        ];
        for (mutate, needle) in cases {
            let mut m = manifest_json();
            mutate(&mut m);
            let err = parse(&m).unwrap_err();
            assert!(err.contains(needle), "{needle}: {err}");
        }
        // Valid optional wizard + per-component wizard metadata parses cleanly.
        let mut with_wizard = manifest_json();
        with_wizard["wizard"] = serde_json::json!({
            "name": "Setup Guest Tools",
            "artifact": "setup-guest-tools",
            "type": "APPL",
            "creator": "NSGT"
        });
        with_wizard["components"][0]["wizard_order"] = 5.into();
        with_wizard["components"][0]["wizard_default"] = true.into();
        with_wizard["components"][0]["wizard_entry"] = "Read Me".into();
        with_wizard["components"][0]["wizard_mode"] = "run".into();
        assert!(parse(&with_wizard).is_ok());

        // An applicability check this app does not know is tolerated, shown as applicable.
        let mut m = manifest_json();
        m["components"][1]["applies_when"] = "future-check".into();
        let manifest = parse(&m).unwrap();
        let bundle = fake_bundle_from(&manifest);
        let st = status(Ok(&bundle), MacFacts { sheepssl_on: false, printer_on: false }, None, None, false);
        assert_eq!(st.components[1].applies, None);
    }

    #[test]
    fn host_timezone_matches_the_disc_builder() {
        // Golden SHA-256 shared with test_make_guest_tools_disc.py.
        let pst = timezone_text(Some(&HostTimezone {
            gmt_offset_seconds: -28800,
            dst: false,
            tz_name: "PST".into(),
        }));
        assert_eq!(pst, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=-28800\rDST=0\rTZ_NAME=PST\r");
        assert_eq!(
            sha256_hex(&pst),
            "8f863272dd7c959d2726a76f9fbd73a1a55bbf54896b878f734aac03c2d84f90"
        );

        let cest = timezone_text(Some(&HostTimezone {
            gmt_offset_seconds: 7200,
            dst: true,
            tz_name: "CEST".into(),
        }));
        assert_eq!(cest, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=7200\rDST=1\rTZ_NAME=CEST\r");
        assert_eq!(
            sha256_hex(&cest),
            "c3ff2745e015bbf82c145188cf2abd3c2914c5d301df1da3f45705db3678ae38"
        );

        let fallback = timezone_text(None);
        assert_eq!(fallback, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=0\rDST=0\rTZ_NAME=UTC\r");
        assert_eq!(
            timezone_text(Some(&HostTimezone {
                gmt_offset_seconds: 0,
                dst: false,
                tz_name: "\r\n\u{2603} ".into(),
            })),
            fallback
        );
        assert_eq!(
            HostInputs::default().fingerprint("host-timezone"),
            Some(sha256_hex(&fallback))
        );
    }

    // ---- a tiny HFS template built in memory (the release builds it with hfsutils) ----

    const AL: usize = 512;

    /// Build an APM + HFS image with root (CNID 2), one folder per component and the given files,
    /// each file's data in one extent. Laid out like hformat output for the fields used here.
    fn build_template(manifest: &Manifest, placeholder: impl Fn(&FileEntry) -> Vec<u8>) -> Vec<u8> {
        let hfs_blocks = 2048usize; // 1 MiB of HFS
        let base = 64 * 512; // APM data partition start (apm.DATA_HFS_START is 64)
        let mut img = vec![0u8; base + hfs_blocks * 512];
        img[0..2].copy_from_slice(b"ER");
        img[512..514].copy_from_slice(b"PM");
        img[516..520].copy_from_slice(&1u32.to_be_bytes());
        img[520..524].copy_from_slice(&64u32.to_be_bytes());
        img[524..528].copy_from_slice(&(hfs_blocks as u32).to_be_bytes());
        img[512 + 48..512 + 57].copy_from_slice(b"Apple_HFS");
        let mdb = base + 1024;
        let al_bl_st = 4usize; // allocation blocks start at HFS sector 4
        img[mdb..mdb + 2].copy_from_slice(&0x4244u16.to_be_bytes());
        img[mdb + 18..mdb + 20].copy_from_slice(&((hfs_blocks - 8) as u16).to_be_bytes());
        img[mdb + 20..mdb + 24].copy_from_slice(&(AL as u32).to_be_bytes());
        img[mdb + 28..mdb + 30].copy_from_slice(&(al_bl_st as u16).to_be_bytes());
        // Catalog: allocation blocks 0..8 (header node 0, leaf nodes 1..), 4096 bytes.
        let cat_blocks = 8usize;
        img[mdb + 146..mdb + 150].copy_from_slice(&((cat_blocks * AL) as u32).to_be_bytes());
        img[mdb + 150..mdb + 152].copy_from_slice(&0u16.to_be_bytes());
        img[mdb + 152..mdb + 154].copy_from_slice(&(cat_blocks as u16).to_be_bytes());
        let alloc = |b: usize| base + al_bl_st * 512 + b * AL;
        let cat = alloc(0);
        // Records: (parent, name, data)
        let mut records: Vec<(u32, String, Vec<u8>)> = Vec::new();
        let mut next_block = cat_blocks;
        let mut next_id = 16u32;
        let folder_rec = |id: u32| { let mut d = vec![0u8; 70]; d[0] = 1; d[6..10].copy_from_slice(&id.to_be_bytes()); d };
        records.push((1, "Test".into(), folder_rec(2)));
        if manifest.wizard.is_some() {
            let mut hidden = vec![0u8; 102];
            hidden[0] = 2;
            hidden[4..12].copy_from_slice(b"APPLNSGT");
            hidden[12] = 0x40;
            records.push((2, "Start Setup".into(), hidden));
        }
        let mut file_rec = |img: &mut Vec<u8>, parent: u32, f: &FileEntry, data: Vec<u8>| {
            let blocks = data.len().div_ceil(AL).max(1);
            let start = next_block;
            next_block += blocks;
            img[alloc(start)..alloc(start) + data.len()].copy_from_slice(&data);
            let mut d = vec![0u8; 102];
            d[0] = 2;
            d[4..8].copy_from_slice(f.file_type.as_bytes());
            d[8..12].copy_from_slice(f.creator.as_bytes());
            d[20..24].copy_from_slice(&next_id.to_be_bytes());
            next_id += 1;
            d[26..30].copy_from_slice(&(data.len() as u32).to_be_bytes());
            d[30..34].copy_from_slice(&((blocks * AL) as u32).to_be_bytes());
            d[74..76].copy_from_slice(&(start as u16).to_be_bytes());
            d[76..78].copy_from_slice(&(blocks as u16).to_be_bytes());
            (parent, f.name.clone(), d)
        };
        for (i, c) in manifest.components.iter().enumerate() {
            let id = 100 + i as u32;
            records.push((2, c.folder.clone(), folder_rec(id)));
            for f in &c.files {
                let data = placeholder(f);
                let rec = file_rec(&mut img, id, f, data);
                records.push(rec);
            }
        }
        // Header node.
        img[cat + 8] = 1; // ndType header
        img[cat + 14 + 10..cat + 14 + 14].copy_from_slice(&1u32.to_be_bytes()); // first leaf
        img[cat + 14 + 18..cat + 14 + 20].copy_from_slice(&512u16.to_be_bytes());
        // Leaf nodes, chained, a few records each so the chain walk is exercised.
        let chunks: Vec<_> = records.chunks(3).collect();
        for (n, chunk) in chunks.iter().enumerate() {
            let node = cat + (n + 1) * 512;
            img[node + 8] = 0xff;
            img[node + 10..node + 12].copy_from_slice(&(chunk.len() as u16).to_be_bytes());
            if n + 1 < chunks.len() {
                img[node..node + 4].copy_from_slice(&((n + 2) as u32).to_be_bytes());
            }
            let mut off = 14usize;
            for (i, (parent, name, data)) in chunk.iter().enumerate() {
                let key_len = 6 + name.len();
                let mut rec = vec![key_len as u8, 0];
                rec.extend(parent.to_be_bytes());
                rec.push(name.len() as u8);
                rec.extend(name.as_bytes());
                if rec.len() % 2 == 1 { rec.push(0); }
                rec.extend(data);
                img[node + off..node + off + rec.len()].copy_from_slice(&rec);
                img[node + 512 - 2 * (i + 1)..node + 512 - 2 * i].copy_from_slice(&(off as u16).to_be_bytes());
                off += rec.len();
            }
            let i = chunk.len();
            img[node + 512 - 2 * (i + 1)..node + 512 - 2 * i].copy_from_slice(&(off as u16).to_be_bytes());
        }
        img
    }

    fn template_for(manifest: &Manifest) -> Vec<u8> {
        build_template(manifest, |f| match f.reserve_bytes {
            Some(r) => vec![0u8; r as usize],
            None => format!("static {}", f.name).into_bytes(),
        })
    }

    fn fake_bundle_from(manifest: &Manifest) -> Bundle {
        Bundle {
            dir: PathBuf::new(),
            manifest: manifest.clone(),
            record: BundleRecord {
                schema: BUNDLE_SCHEMA.into(),
                disc_version: manifest.disc_version,
                components: manifest.components.iter().map(|c| (c.id.clone(), c.version)).collect(),
                manifest_sha256: String::new(),
                template: "t.img".into(),
                template_sha256: String::new(),
                artifacts: BTreeMap::new(),
            },
        }
    }

    /// Write a real bundle directory for `manifest` + its in-memory template.
    fn write_bundle(dir: &Path, manifest_value: &serde_json::Value) -> Bundle {
        fs::create_dir_all(dir).unwrap();
        let manifest_bytes = serde_json::to_vec_pretty(manifest_value).unwrap();
        let manifest = Manifest::parse(&manifest_bytes).unwrap();
        let template = template_for(&manifest);
        fs::write(dir.join(BUNDLE_MANIFEST), &manifest_bytes).unwrap();
        fs::write(dir.join("t.img"), &template).unwrap();
        let record = BundleRecord {
            schema: BUNDLE_SCHEMA.into(),
            disc_version: manifest.disc_version,
            components: manifest.components.iter().map(|c| (c.id.clone(), c.version)).collect(),
            manifest_sha256: sha256_hex(&manifest_bytes),
            template: "t.img".into(),
            template_sha256: sha256_hex(&template),
            artifacts: BTreeMap::new(),
        };
        fs::write(dir.join(BUNDLE_RECORD), serde_json::to_vec(&record).unwrap()).unwrap();
        Bundle::load(dir).unwrap()
    }

    fn tempdir(tag: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "sheepssl-gtapp-{tag}-{}-{:?}",
            std::process::id(),
            std::thread::current().id()
        ));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn fill_writes_host_files_into_their_placeholders_only() {
        let manifest = parse(&manifest_json()).unwrap();
        let template = template_for(&manifest);
        let mut img = template.clone();
        let ca = fake_ca();
        fill_template(&manifest, &mut img, &HostInputs { ca_der: Some(ca.clone()), ..HostInputs::default() }).unwrap();
        assert_eq!(read_file(&img, "Beta Tool", "Cert").unwrap(), ca);
        assert_eq!(read_file(&img, "Beta Tool", "Fingerprints").unwrap(), fingerprints_text(Some(&ca)));
        assert_eq!(read_file(&img, "alpha tool", "read me").unwrap(), b"static Read Me");
        // Only bytes inside the two placeholders and the two length fields changed.
        let changed = template.iter().zip(&img).filter(|(a, b)| a != b).count();
        assert!(changed > 0 && changed <= ca.len() + 1024 + 8, "{changed}");
        // A filled disc is no longer a template: a second fill is refused, not stacked.
        let err = fill_template(&manifest, &mut img, &HostInputs::default()).unwrap_err();
        assert!(err.contains("untouched"), "{err}");
    }

    #[test]
    fn fill_refuses_oversize_data_and_mismatched_templates() {
        let manifest = parse(&manifest_json()).unwrap();
        let mut img = template_for(&manifest);
        let huge = vec![0x30, 0x82].into_iter().chain(std::iter::repeat(1).take(5000)).collect();
        let err = fill_template(&manifest, &mut img, &HostInputs { ca_der: Some(huge), ..HostInputs::default() }).unwrap_err();
        assert!(err.contains("exceed"), "{err}");
        // A manifest whose reserve differs from the template's placeholder is refused.
        let mut other = manifest_json();
        other["components"][1]["files"][0]["reserve_bytes"] = 2048.into();
        let other = parse(&other).unwrap();
        let mut img = template_for(&manifest);
        let err = fill_template(&other, &mut img, &HostInputs::default()).unwrap_err();
        assert!(err.contains("placeholder"), "{err}");
        assert!(apm_hfs_base(&[0u8; 2048]).is_err());
    }

    #[test]
    fn missing_ca_still_makes_a_disc_that_says_how_to_get_one() {
        let manifest = parse(&manifest_json()).unwrap();
        let mut img = template_for(&manifest);
        fill_template(&manifest, &mut img, &HostInputs::default()).unwrap();
        assert!(read_file(&img, "Beta Tool", "Cert").unwrap().is_empty());
        assert_eq!(read_file(&img, "Beta Tool", "Fingerprints").unwrap(), fingerprints_text(None));
    }

    #[test]
    fn autostart_only_marks_the_opted_in_copy() {
        let root = tempdir("opt-in");
        let out = root.join("out");
        let mut json = manifest_json();
        json["disc_version"] = 9.into();
        json["wizard"] = serde_json::json!({
            "name": "Setup Guest Tools", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"
        });
        let bundle = write_bundle(&root.join("b1"), &json);
        let inputs = HostInputs::default();
        let startup = ensure_startup_disc(&bundle, &out, &inputs, &HashSet::new()).unwrap();
        let manual = ensure_disc(&bundle, &out, &inputs, &HashSet::new()).unwrap();
        let mut image = fs::read(&startup.path).unwrap();
        let offset = apm_hfs_base(&image).unwrap() + 106;
        assert_eq!(&image[offset..offset+16], b"\0jph\x0bStart Setup");
        assert!(request_setup(&mut image).is_err());
        image[offset..offset+16].fill(0);
        assert_eq!(image, fs::read(&manual.path).unwrap());
        for disc in [startup, manual] {
            assert!(!holding_older_disc(Some(&disc.path.to_string_lossy()), &out, Some(&bundle)));
        }
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn startup_variant_rejects_missing_target_and_preserves_manual_media() {
        let root = tempdir("startup");
        let out = root.join("out");
        let bundle = write_bundle(&root.join("b1"), &manifest_json());
        let build = || ensure_disc(&bundle, &out, &HostInputs::default(), &HashSet::new()).unwrap();
        let disc = build();
        assert!(ensure_startup_disc(&bundle, &out, &HostInputs::default(), &HashSet::new()).is_err());
        assert!(!build().rebuilt);
        let path = out.join(STARTUP_DIR).join(&disc.stamp.image);
        assert!(is_guest_tools_disc_in(&path, &out));
        assert!(is_startup_disc(&path, &out));
        assert!(!is_startup_disc(&disc.path, &out));
        assert!(!is_startup_disc(&out.join(STARTUP_DIR).join("other.iso"), &out));
        assert!(holding_older_disc(Some(&path.to_string_lossy()), &out, Some(&bundle)));
        assert!(!is_guest_tools_disc_in(&out.join("other").join(&disc.stamp.image), &out));
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn ensure_disc_reuses_then_rebuilds_on_ca_or_component_change() {
        let root = tempdir("ensure");
        let out = root.join("out");
        let bundle = write_bundle(&root.join("b1"), &manifest_json());
        let ca = HostInputs { ca_der: Some(fake_ca()), ..HostInputs::default() };
        let none = HashSet::new();
        let first = ensure_disc(&bundle, &out, &ca, &none).unwrap();
        assert!(first.rebuilt);
        let again = ensure_disc(&bundle, &out, &ca, &none).unwrap();
        assert!(!again.rebuilt);
        assert_eq!(again.path, first.path);

        // A new CA (another fingerprint) rebuilds; the old disc is removed when no Mac holds it.
        let mut other = fake_ca();
        *other.last_mut().unwrap() = 7;
        let rotated = ensure_disc(&bundle, &out, &HostInputs { ca_der: Some(other.clone()), ..HostInputs::default() }, &none).unwrap();
        assert!(rotated.rebuilt);
        assert_ne!(rotated.path, first.path);
        assert!(!first.path.exists());
        assert_eq!(read_file(&fs::read(&rotated.path).unwrap(), "Beta Tool", "Cert").unwrap(), other);

        // A component version change (a new app release) rebuilds, and a disc a Mac has in its
        // drive is kept.
        let mut bumped = manifest_json();
        bumped["components"][0]["version"] = 2.into();
        let bundle2 = write_bundle(&root.join("b2"), &bumped);
        let held: HashSet<PathBuf> = [rotated.path.clone()].into_iter().collect();
        let after = ensure_disc(&bundle2, &out, &HostInputs { ca_der: Some(other), ..HostInputs::default() }, &held).unwrap();
        assert!(after.rebuilt);
        assert_eq!(after.stamp.components.get("alpha"), Some(&2));
        assert!(rotated.path.exists(), "a disc in a Mac's drive must not be deleted");

        // An altered image on disk is rebuilt rather than inserted.
        fs::write(&after.path, b"tampered").unwrap();
        let fixed = ensure_disc(&bundle2, &out, &HostInputs::default(), &held).unwrap();
        assert!(fixed.rebuilt);
        let _ = fs::remove_dir_all(&root);
    }

    /// Cross-check against the hfsutils-built release template when it has been built
    /// (`make -C SheepShaver guest-tools-launcher`, then `make-guest-tools-disc.py
    /// --release-bundle`); the in-memory template
    /// above only mirrors the fields this writer uses. Skipped (and says so) otherwise.
    #[test]
    fn fills_the_real_hfsutils_template_when_built() {
        let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/build/guest-tools/bundle");
        let Ok(bundle) = Bundle::load(&dir) else {
            eprintln!("SKIPPED (not measured): no built Guest Tools bundle at {}", dir.display());
            return;
        };
        let mut img = fs::read(bundle.template_path()).unwrap();
        let ca = fake_ca();
        fill_template(&bundle.manifest, &mut img, &HostInputs { ca_der: Some(ca.clone()), ..HostInputs::default() }).unwrap();
        assert_eq!(read_file(&img, "Secure Web Certificate", "SheepStation CA.crt").unwrap(), ca);
        assert_eq!(
            read_file(&img, "Secure Web Certificate", "Fingerprints").unwrap(),
            fingerprints_text(Some(&ca))
        );
        if let Ok(out) = std::env::var("NS_GUEST_TOOLS_TEST_DUMP") {
            fs::write(out, &img).unwrap();
        }
    }

    #[test]
    fn bundle_load_refuses_a_record_for_another_manifest() {
        let root = tempdir("bundle");
        write_bundle(&root, &manifest_json());
        let mut changed = manifest_json();
        changed["components"][0]["version"] = 9.into();
        fs::write(root.join(BUNDLE_MANIFEST), serde_json::to_vec_pretty(&changed).unwrap()).unwrap();
        assert!(Bundle::load(&root).unwrap_err().contains("does not match"));
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn template_tamper_is_refused() {
        let root = tempdir("tamper");
        let bundle = write_bundle(&root.join("b"), &manifest_json());
        assert_eq!(bundle.verified_template_path().unwrap(), root.join("b/t.img"));
        fs::write(root.join("b/t.img"), b"x").unwrap();
        let err = ensure_disc(&bundle, &root.join("out"), &HostInputs::default(), &HashSet::new()).unwrap_err();
        assert!(err.contains("does not match"), "{err}");
        let verify_err = bundle.verified_template_path().unwrap_err();
        assert!(verify_err.contains("does not match"), "{verify_err}");
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn locate_template_image_in_allows_absent_bundle_and_fails_closed_on_tamper() {
        // No bundle directory (unpackaged dev build) -> Ok(None).
        assert_eq!(locate_template_image_in(None).unwrap(), None);

        let root = tempdir("locate-template");
        let bundle_dir = root.join("bundle");
        write_bundle(&bundle_dir, &manifest_json());

        // Intact bundle -> Ok(Some(template_path)).
        assert_eq!(
            locate_template_image_in(Some(&bundle_dir)).unwrap(),
            Some(bundle_dir.join("t.img"))
        );

        // Tampered template bytes -> Err(...) (fail closed, never fall back to Ok(None)).
        fs::write(bundle_dir.join("t.img"), b"tampered-bytes").unwrap();
        let err = locate_template_image_in(Some(&bundle_dir)).unwrap_err();
        assert!(err.contains("does not match"), "{err}");

        // Corrupted/missing bundle directory passed explicitly -> Err(...).
        let missing_dir = root.join("missing");
        assert!(locate_template_image_in(Some(&missing_dir)).is_err());

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn host_inputs_read_only_the_certificate() {
        let root = tempdir("inputs");
        fs::write(root.join("sheepssl-ca.der"), fake_ca()).unwrap();
        fs::write(root.join("sheepssl-ca.key"), b"secret").unwrap();
        let inputs = HostInputs::read(Some(&root));
        assert_eq!(inputs.ca_der, Some(fake_ca()));
        assert!(inputs.timezone.is_some());
        fs::write(root.join("sheepssl-ca.der"), b"-----BEGIN").unwrap();
        assert_eq!(HostInputs::read(Some(&root)).ca_der, None);
        assert_eq!(HostInputs::read(None).ca_der, None);
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn applicability_and_effective_sheepssl() {
        let manifest = parse(&manifest_json()).unwrap();
        let bundle = fake_bundle_from(&manifest);
        let off = status(Ok(&bundle), MacFacts { sheepssl_on: false, printer_on: false }, None, None, false);
        assert!(off.available);
        assert!(!off.update_available);
        assert_eq!(off.seen_disc_version, None);
        assert!(off.updated_components.is_empty());
        assert!(!off.holding_older_disc);
        assert_eq!(off.components[0].applies, None);
        assert_eq!(off.components[1].applies, Some(false));
        assert_eq!(off.components[1].note.as_deref(), Some("Off."));
        let on = status(Ok(&bundle), MacFacts { sheepssl_on: true, printer_on: true }, None, None, false);
        assert_eq!(on.components[1].applies, Some(true));
        assert_eq!(on.components[1].note, None);
        let missing = status(Err("no bundle".into()), MacFacts::default(), None, None, false);
        assert!(!missing.available);

        assert!(sheepssl_effective(Some("true"), true, true, false));
        assert!(sheepssl_effective(Some("on"), true, true, false));
        assert!(!sheepssl_effective(Some("true"), false, true, false), "needs NAT");
        assert!(!sheepssl_effective(Some("true"), true, false, false), "needs the engine");
        assert!(!sheepssl_effective(None, true, true, false));
        assert!(sheepssl_effective(None, true, true, true), "Automatic follows the default");
        assert!(!sheepssl_effective(Some("auto"), true, true, false));
        assert!(sheepssl_effective(Some("auto"), true, true, true), "explicit auto follows the default");
        assert!(!sheepssl_effective(Some("auto"), false, true, true), "Automatic still needs NAT");
        assert!(!sheepssl_effective(Some("auto"), true, false, true), "Automatic still needs the engine");
        assert!(!sheepssl_effective(Some("false"), true, true, true));
        assert!(!sheepssl_effective(Some("off"), true, true, true));
    }

    #[test]
    fn update_detection_and_holding_older_disc() {
        let manifest = parse(&manifest_json()).unwrap(); // disc_version=2, alpha=1, beta=4
        let bundle = fake_bundle_from(&manifest);

        // Unseen Mac never reports update_available.
        let unseen = status(Ok(&bundle), MacFacts::default(), None, None, false);
        assert!(!unseen.update_available);
        assert_eq!(unseen.seen_disc_version, None);

        // Same disc_version and component versions -> no update.
        let same = SeenGuestTools {
            disc_version: 2,
            components: BTreeMap::from([("alpha".into(), 1), ("beta".into(), 4)]),
        };
        let up_to_date = status(Ok(&bundle), MacFacts::default(), Some(&same), None, false);
        assert!(!up_to_date.update_available);
        assert_eq!(up_to_date.seen_disc_version, Some(2));
        assert!(up_to_date.updated_components.is_empty());

        // Bumped disc_version alone triggers update_available (even if component versions stayed).
        let older_disc = SeenGuestTools {
            disc_version: 1,
            components: BTreeMap::from([("alpha".into(), 1), ("beta".into(), 4)]),
        };
        let disc_bump = status(Ok(&bundle), MacFacts::default(), Some(&older_disc), None, true);
        assert!(disc_bump.update_available);
        assert_eq!(disc_bump.seen_disc_version, Some(1));
        assert!(disc_bump.updated_components.is_empty());
        assert!(disc_bump.holding_older_disc);

        // New or upgraded component triggers update_available and populates updated_components.
        let older_comp = SeenGuestTools {
            disc_version: 2,
            components: BTreeMap::from([("alpha".into(), 1)]), // beta missing; or lower version
        };
        let comp_bump = status(Ok(&bundle), MacFacts::default(), Some(&older_comp), None, false);
        assert!(comp_bump.update_available);
        assert_eq!(comp_bump.updated_components, vec!["beta".to_string()]);

        // Ensure host-timezone template filling & rebuild on timezone change.
        let mut tz_m = manifest_json();
        tz_m["components"][1]["files"].as_array_mut().unwrap().push(serde_json::json!({
            "name": "Time Zone",
            "host": "host-timezone",
            "reserve_bytes": 256,
            "type": "TEXT",
            "creator": "ttxt"
        }));
        let root = tempdir("tz-ensure");
        let tz_bundle = write_bundle(&root.join("b"), &tz_m);
        let out = root.join("out");
        let pst = HostInputs {
            ca_der: Some(fake_ca()),
            timezone: Some(HostTimezone { gmt_offset_seconds: -28800, dst: false, tz_name: "PST".into() }),
        };
        let d1 = ensure_disc(&tz_bundle, &out, &pst, &HashSet::new()).unwrap();
        assert!(d1.rebuilt);
        assert_eq!(
            read_file(&fs::read(&d1.path).unwrap(), "Beta Tool", "Time Zone").unwrap(),
            b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=-28800\rDST=0\rTZ_NAME=PST\r"
        );
        // Current disc in drive -> holding_older_disc is false; different Guest Tools disc -> true.
        assert!(!holding_older_disc(Some(&d1.path.to_string_lossy()), &out, Some(&tz_bundle)));
        assert!(!holding_older_disc(Some("/tmp/other.iso"), &out, Some(&tz_bundle)));
        let old_path = out.join("sheepstation-guest-tools-0000000000000000.img");
        assert!(holding_older_disc(Some(&old_path.to_string_lossy()), &out, Some(&tz_bundle)));

        let cest = HostInputs {
            ca_der: Some(fake_ca()),
            timezone: Some(HostTimezone { gmt_offset_seconds: 7200, dst: true, tz_name: "CEST".into() }),
        };
        let held: HashSet<PathBuf> = [d1.path.clone()].into_iter().collect();
        let d2 = ensure_disc(&tz_bundle, &out, &cest, &held).unwrap();
        assert!(d2.rebuilt);
        assert_ne!(d2.path, d1.path);
        assert!(holding_older_disc(Some(&d1.path.to_string_lossy()), &out, Some(&tz_bundle)));
        assert!(!holding_older_disc(Some(&d2.path.to_string_lossy()), &out, Some(&tz_bundle)));
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn locate_bundle_dir_prefers_override_then_packaged_then_checkout_target_only() {
        let root = tempdir("locate-bundle");
        let manifest_dir = root.join("SheepStation/src-tauri");
        let checkout_bundle = root.join("SheepShaver/build/guest-tools/bundle");
        fs::create_dir_all(&checkout_bundle).unwrap();
        fs::write(checkout_bundle.join(BUNDLE_RECORD), b"{}").unwrap();

        // 1. Explicit override wins even when nothing exists there.
        assert_eq!(
            locate_bundle_dir_with(Some("/custom/bundle"), None, &manifest_dir, false),
            Some(PathBuf::from("/custom/bundle"))
        );

        // 2. Dev release bundle inside Cargo's target/ falls back to checkout bundle when
        //    Contents/Resources/guest-tools has not been staged yet.
        let dev_app = manifest_dir.join("target/release/bundle/macos/SheepStation.app/Contents");
        let dev_exe = dev_app.join("MacOS/SheepStation");
        fs::create_dir_all(dev_exe.parent().unwrap()).unwrap();
        fs::write(&dev_exe, b"").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, Some(&dev_exe), &manifest_dir, false),
            Some(manifest_dir.join("../../SheepShaver/build/guest-tools/bundle"))
        );

        // 3. Packaged Contents/Resources/guest-tools ALWAYS wins over the checkout fallback.
        let packaged = dev_app.join("Resources/guest-tools");
        fs::create_dir_all(&packaged).unwrap();
        fs::write(packaged.join(BUNDLE_RECORD), b"{}").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, Some(&dev_exe), &manifest_dir, false),
            Some(dev_exe.parent().unwrap().join("../Resources/guest-tools"))
        );

        // 4. Installed / relocated release app outside target/ NEVER leaks the checkout bundle.
        let installed_exe = root.join("Applications/SheepStation.app/Contents/MacOS/SheepStation");
        fs::create_dir_all(installed_exe.parent().unwrap()).unwrap();
        fs::write(&installed_exe, b"").unwrap();
        assert_eq!(locate_bundle_dir_with(None, Some(&installed_exe), &manifest_dir, false), None);

        // 5. Debug/test builds still fall back even when exe is outside target/.
        assert_eq!(
            locate_bundle_dir_with(None, Some(&installed_exe), &manifest_dir, true),
            Some(manifest_dir.join("../../SheepShaver/build/guest-tools/bundle"))
        );

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn installed_handshake_merges_and_surfaces_in_status() {
        assert_eq!(validate_installed_report(0, false, false), None);
        assert_eq!(validate_installed_report(65536, true, true), None);
        assert_eq!(
            validate_installed_report(7, true, false),
            Some(InstalledGuestTools {
                disc_version: Some(7),
                cert_installed: true,
                tz_installed: false,
            })
        );

        let mut acc = InstalledGuestTools::default();
        acc.merge_report(0, true, false);
        assert_eq!(acc.disc_version, None);
        assert!(acc.cert_installed);
        assert!(!acc.tz_installed);

        // Standalone tz report must preserve cert_installed and keep disc_version None.
        acc.merge_report(0, false, true);
        assert_eq!(acc.disc_version, None);
        assert!(acc.cert_installed);
        assert!(acc.tz_installed);

        // Wizard run with disc=7 but cert/tz skipped preserves prior cert/tz flags.
        acc.merge_report(7, false, false);
        assert_eq!(acc.disc_version, Some(7));
        assert!(acc.cert_installed);
        assert!(acc.tz_installed);

        // Older disc report does not regress installed disc_version.
        acc.merge_report(5, false, false);
        assert_eq!(acc.disc_version, Some(7));

        let manifest = parse(&manifest_json()).unwrap(); // disc_version=2
        let bundle = fake_bundle_from(&manifest);
        let seen = SeenGuestTools {
            disc_version: 2,
            components: BTreeMap::from([("alpha".into(), 1), ("beta".into(), 4)]),
        };
        let only_seen = status(Ok(&bundle), MacFacts::default(), Some(&seen), None, false);
        assert_eq!(only_seen.seen_disc_version, Some(2));
        assert_eq!(only_seen.installed_disc_version, None);
        assert!(!only_seen.cert_installed);
        assert!(!only_seen.tz_installed);

        let inst = InstalledGuestTools {
            disc_version: Some(1),
            cert_installed: true,
            tz_installed: false,
        };
        let with_inst = status(Ok(&bundle), MacFacts::default(), Some(&seen), Some(&inst), false);
        assert_eq!(with_inst.installed_disc_version, Some(1));
        assert!(with_inst.cert_installed);
        assert!(!with_inst.tz_installed);
        assert!(!with_inst.update_available);

        // Seen v1 & installed v1 against bundle v2 surfaces update_available.
        let older_seen = SeenGuestTools {
            disc_version: 1,
            components: BTreeMap::from([("alpha".into(), 1), ("beta".into(), 2)]),
        };
        let older_both = status(
            Ok(&bundle),
            MacFacts::default(),
            Some(&older_seen),
            Some(&inst),
            false,
        );
        assert!(older_both.update_available);

        // Seen v1 but already installed v2 against bundle v2 suppresses update_available.
        let inst_current = InstalledGuestTools {
            disc_version: Some(2),
            cert_installed: true,
            tz_installed: false,
        };
        let already_at_bundle = status(
            Ok(&bundle),
            MacFacts::default(),
            Some(&older_seen),
            Some(&inst_current),
            false,
        );
        assert!(!already_at_bundle.update_available);

        // Never seen on disc but installed v1 via standalone report still flags v2 update.
        let inst_only = status(Ok(&bundle), MacFacts::default(), None, Some(&inst), false);
        assert!(inst_only.update_available);
    }

    pub(crate) fn synthetic_unclassic_disc() -> Vec<u8> {
        let hfs_blocks = 2048usize;
        let base = 64 * 512;
        let mut img = vec![0u8; base + hfs_blocks * 512];
        img[0..2].copy_from_slice(b"ER");
        img[512..514].copy_from_slice(b"PM");
        img[516..520].copy_from_slice(&1u32.to_be_bytes());
        img[520..524].copy_from_slice(&64u32.to_be_bytes());
        img[524..528].copy_from_slice(&(hfs_blocks as u32).to_be_bytes());
        img[512 + 48..512 + 57].copy_from_slice(b"Apple_HFS");
        let mdb = base + 1024;
        let al_bl_st = 4usize;
        let cat_blocks = 8usize;
        img[mdb..mdb + 2].copy_from_slice(&0x4244u16.to_be_bytes());
        img[mdb + 18..mdb + 20].copy_from_slice(&((hfs_blocks - 8) as u16).to_be_bytes());
        img[mdb + 20..mdb + 24].copy_from_slice(&(AL as u32).to_be_bytes());
        img[mdb + 28..mdb + 30].copy_from_slice(&(al_bl_st as u16).to_be_bytes());
        img[mdb + 36..mdb + 46].copy_from_slice(b"\x09UnClassic");
        img[mdb + 146..mdb + 150].copy_from_slice(&((cat_blocks * AL) as u32).to_be_bytes());
        img[mdb + 150..mdb + 152].copy_from_slice(&0u16.to_be_bytes());
        img[mdb + 152..mdb + 154].copy_from_slice(&(cat_blocks as u16).to_be_bytes());
        let cat = base + al_bl_st * 512;
        img[cat + 8] = 1;
        img[cat + 14 + 10..cat + 14 + 14].copy_from_slice(&1u32.to_be_bytes());
        img[cat + 14 + 18..cat + 14 + 20].copy_from_slice(&512u16.to_be_bytes());

        let app_rec = |kind: &[u8; 8], hidden: bool| {
            let mut d = vec![0u8; 102];
            d[0] = 2;
            d[4..12].copy_from_slice(kind);
            if hidden {
                d[12] = 0x40;
            }
            d[26..30].copy_from_slice(&64u32.to_be_bytes());
            d[36..40].copy_from_slice(&128u32.to_be_bytes());
            d
        };
        let records = [
            (2u32, "Software Center", app_rec(b"APPLUcSc", false)),
            (2u32, "UnclassicApp.bin", app_rec(b"APPLUcAp", true)),
        ];
        let node = cat + 512;
        img[node + 8] = 0xff;
        img[node + 10..node + 12].copy_from_slice(&(records.len() as u16).to_be_bytes());
        let mut off = 14usize;
        for (i, (parent, name, data)) in records.iter().enumerate() {
            let mut rec = vec![(6 + name.len()) as u8, 0];
            rec.extend(parent.to_be_bytes());
            rec.push(name.len() as u8);
            rec.extend(name.as_bytes());
            if rec.len() % 2 == 1 {
                rec.push(0);
            }
            rec.extend(data);
            img[node + off..node + off + rec.len()].copy_from_slice(&rec);
            img[node + 512 - 2 * (i + 1)..node + 512 - 2 * i]
                .copy_from_slice(&(off as u16).to_be_bytes());
            off += rec.len();
        }
        img[node + 512 - 2 * (records.len() + 1)..node + 512 - 2 * records.len()]
            .copy_from_slice(&(off as u16).to_be_bytes());
        img
    }

    #[test]
    fn unclassic_disc_validator_accepts_valid_layout_and_rejects_tamper() {
        let valid = synthetic_unclassic_disc();
        check_unclassic_disc(&valid).unwrap();

        let hfs = HfsImage::open(&valid).unwrap();
        let mut bad_label = valid.clone();
        bad_label[hfs.base + 1024 + 37] = b'X';
        assert!(check_unclassic_disc(&bad_label).is_err());

        let sc_at = hfs.find_file(&valid, "", "Software Center").unwrap().record_at;
        let mut bad_creator = valid.clone();
        bad_creator[sc_at + 8] = b'X';
        assert!(check_unclassic_disc(&bad_creator).is_err());

        let ua_at = hfs.find_file(&valid, "", "UnclassicApp.bin").unwrap().record_at;
        let mut unhidden = valid.clone();
        unhidden[ua_at + 12] = 0;
        assert!(check_unclassic_disc(&unhidden).is_err());

        let mut zero_rsrc = valid.clone();
        zero_rsrc[ua_at + 36..ua_at + 40].fill(0);
        assert!(check_unclassic_disc(&zero_rsrc).is_err());
    }

    #[test]
    #[ignore = "requires a freshly built UnClassic.dsk"]
    fn check_local_unclassic_image() {
        let path = PathBuf::from(std::env::var_os("SHEEP_UNCLASSIC_IMAGE").unwrap());
        let bytes = fs::read(&path).unwrap();
        check_unclassic_disc(&bytes).unwrap();
        let hfs = HfsImage::open(&bytes).unwrap();
        for name in ["Software Center", "UnclassicApp.bin"] {
            let mut damaged = bytes.clone();
            let at = hfs.find_file(&bytes, "", name).unwrap().record_at + 4;
            damaged[at] ^= 1;
            assert!(check_unclassic_disc(&damaged).is_err(), "{name}");
        }
    }
}
