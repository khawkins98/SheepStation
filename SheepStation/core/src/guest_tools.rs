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
//!
//! **Clean-room attribution (WC-3a, zero code copied):**
//! Behavioral/contract inspiration (Tier 2): Ptolemy `v1.0-gold` (`dadanobel/ptolemy`, commit
//! `0f2112f4686204bd01d5a381d0adaee706b013ab`, `GPL-2.0-or-later`), `product/InstallCore.swift`
//! (`classicVersion`, `installClassicATI`, `toolsDigest`, lines 814-836 and 1367-1387).
//! Implemented independently over SheepStation's read-only HFS/HFS+ inspection and Guest Tools
//! bundle lifecycle with zero `hdiutil attach` calls and zero proprietary ATI binaries.

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs;
use std::io::{Cursor, Read, Seek, SeekFrom};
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
pub const CHECK_HOSTED_OPENGL_DISPLAY: &str = "hosted-opengl-display";
/// Individually opted-in system-library or optional-agent components excluded from routine
/// Guest Tools update prompts so `OpenGLLibrary` and `SheepStation Agent` stay untouched
/// unless explicitly selected.
pub const OPT_IN_ONLY_COMPONENTS: [&str; 2] = ["hosted-opengl", "guest-agent"];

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

/// Deterministic SHA-256 over schema, disc_version, components, and artifact hashes.
/// Byte-for-byte identical to `make-guest-tools-disc.py` `compute_tools_digest()`.
pub fn compute_tools_digest(
    schema: &str,
    disc_version: u32,
    components: &BTreeMap<String, u32>,
    artifacts: &BTreeMap<String, String>,
) -> String {
    #[derive(Serialize)]
    struct Payload<'a> {
        artifacts: &'a BTreeMap<String, String>,
        components: &'a BTreeMap<String, u32>,
        disc_version: u32,
        schema: &'a str,
    }
    let bytes = serde_json::to_vec(&Payload {
        artifacts,
        components,
        disc_version,
        schema,
    })
    .expect("serializing tools digest payload");
    sha256_hex(&bytes)
}

impl Bundle {
    /// Deterministic tools digest for upgrade detection across disc versions and artifacts.
    pub fn tools_digest(&self) -> String {
        compute_tools_digest(
            &self.manifest.schema,
            self.manifest.disc_version,
            &self.record.components,
            &self.record.artifacts,
        )
    }

    /// Load and cross-check a bundle directory: the record must describe exactly this manifest.
    pub fn load(dir: &Path) -> Result<Bundle, String> {
        let manifest_bytes = fs::read(dir.join(BUNDLE_MANIFEST))
            .map_err(|e| format!("Guest Tools manifest missing in {}: {e}", dir.display()))?;
        let manifest = Manifest::parse(&manifest_bytes)?;
        let record_bytes = fs::read(dir.join(BUNDLE_RECORD))
            .map_err(|e| format!("Guest Tools bundle record missing in {}: {e}", dir.display()))?;
        let record: BundleRecord = serde_json::from_slice(&record_bytes)
            .map_err(|e| format!("Guest Tools bundle record is unreadable: {e}"))?;
        let raw_record: serde_json::Value = serde_json::from_slice(&record_bytes)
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
        let bundle = Bundle { dir: dir.to_path_buf(), manifest, record };
        if let Some(recorded_digest) = raw_record.get("tools_digest").and_then(|v| v.as_str()) {
            if recorded_digest != bundle.tools_digest() {
                return Err("Guest Tools bundle tools_digest does not match its manifest/artifacts".into());
            }
        }
        Ok(bundle)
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

/// Where the unified SheepStation Disc bundle lives. Release: `Contents/Resources/sheepstation-disc`
/// (package-release.py). `NS_GUEST_TOOLS_BUNDLE` overrides (tests and lanes). Development builds
/// (including release-profile `pnpm build` bundles run out of Cargo's `target/` directory before
/// `package-release.py` stages `Contents/Resources/sheepstation-disc`) fall back to the checkout's
/// `SheepShaver/tools/core/make-guest-tools-disc.py --release-bundle` output. Installed or relocated
/// release apps never fall back to the build checkout.
pub fn locate_bundle_dir() -> Option<PathBuf> {
    let explicit = std::env::var("NS_GUEST_TOOLS_BUNDLE").ok();
    let exe = std::env::current_exe().ok();
    let tauri_dir = crate::runtime_repo_root().map(|root| root.join("SheepStation/src-tauri"));
    locate_bundle_dir_with(
        explicit.as_deref(),
        exe.as_deref(),
        tauri_dir.as_deref(),
        cfg!(any(test, debug_assertions)),
    )
}

fn locate_bundle_dir_with(
    explicit: Option<&str>,
    exe: Option<&Path>,
    manifest_dir: Option<&Path>,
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
            candidates.push(dir.join("../Resources/sheepstation-disc"));
        }
    }
    if let Some(manifest_dir) = manifest_dir {
        let target_dir = manifest_dir.join("target");
        let in_checkout_target = exe.map(|p| exe_inside_dir(p, &target_dir)).unwrap_or(false);
        if allow_dev_fallback || in_checkout_target {
            candidates.push(manifest_dir.join("../../SheepShaver/build/sheepstation-disc"));
        }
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
    /// (latitude, longitude) of the zone's reference city in arc seconds, north and east positive.
    pub coordinates: Option<(i32, i32)>,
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

/// One ISO 6709 angle, `+DDMM` or `+DDMMSS` with `degree_digits` degrees, in arc seconds.
fn arc_seconds(text: &str, degree_digits: usize, max_degrees: i32) -> Option<i32> {
    let sign = match text.as_bytes().first()? {
        b'+' => 1,
        b'-' => -1,
        _ => return None,
    };
    let digits = &text[1..];
    if !digits.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let number = |range| digits.get(range).and_then(|d: &str| d.parse::<i32>().ok());
    let degrees = number(0..degree_digits)?;
    let minutes = number(degree_digits..degree_digits + 2)?;
    let seconds = match digits.len() - degree_digits {
        2 => 0,
        4 => number(degree_digits + 2..degree_digits + 4)?,
        _ => return None,
    };
    let total = degrees * 3600 + minutes * 60 + seconds;
    (minutes < 60 && seconds < 60 && total <= max_degrees * 3600).then_some(sign * total)
}

/// The reference city of an IANA zone, from the text of `zone.tab`. `tzdata.zi` names the zone an
/// alias stands for. Mirrors `make-guest-tools-disc.py` `zone_coordinates`.
fn zone_coordinates(zone: &str, zone_tab: &str, tzdata_zi: &str) -> Option<(i32, i32)> {
    let find = |name: &str| {
        zone_tab.lines().filter(|line| !line.starts_with('#')).find_map(|line| {
            let mut fields = line.split('\t').skip(1);
            let position = fields.next()?;
            (fields.next()? == name).then_some(position)
        })
    };
    let position = find(zone).or_else(|| {
        tzdata_zi.lines().find_map(|line| {
            let fields: Vec<&str> = line.split(' ').collect();
            (fields.len() == 3 && fields[0] == "L" && fields[2] == zone).then(|| find(fields[1]))?
        })
    })?;
    let split = position.rfind(['+', '-']).filter(|&at| at > 0)?;
    let (latitude, longitude) = position.split_at(split);
    // Both angles have seconds or neither does: a longitude has one more degree digit.
    if longitude.len() != latitude.len() + 1 {
        return None;
    }
    Some((arc_seconds(latitude, 2, 90)?, arc_seconds(longitude, 3, 180)?))
}

/// Coordinates for the zone that `localtime` (normally `/etc/localtime`) links to. The tables are
/// the ones beside that zone file, so nothing is looked up on a network or from the user's location.
fn localtime_coordinates(localtime: &Path) -> Option<(i32, i32)> {
    // components() drops "//", "/./" and a trailing slash, as Python's Path does.
    let target: PathBuf =
        localtime.parent()?.join(fs::read_link(localtime).ok()?).components().collect();
    let (root, zone) = target.to_str()?.rsplit_once("/zoneinfo/")?;
    let table = |name: &str| {
        fs::read(Path::new(root).join("zoneinfo").join(name))
            .map(|raw| String::from_utf8_lossy(&raw).into_owned())
    };
    zone_coordinates(zone, &table("zone.tab").ok()?, &table("tzdata.zi").unwrap_or_default())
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
                // TZ overrides the system zone, so its offset may not belong to that zone's city.
                coordinates: match std::env::var_os("TZ") {
                    Some(_) => None,
                    None => localtime_coordinates(Path::new("/etc/localtime")),
                },
            })
        }
    }
}

pub fn timezone_text(tz: Option<&HostTimezone>) -> Vec<u8> {
    let Some(tz) = tz else {
        return b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=0\rDST=0\rTZ_NAME=UTC\r".to_vec();
    };
    let mut text = format!(
        "SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS={}\rDST={}\rTZ_NAME={}\r",
        tz.gmt_offset_seconds,
        if tz.dst { 1 } else { 0 },
        sanitize_tz_name(&tz.tz_name),
    );
    if let Some((latitude, longitude)) = tz.coordinates {
        text += &format!("LATITUDE_SECONDS={latitude}\rLONGITUDE_SECONDS={longitude}\r");
    }
    text.into_bytes()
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
    Profile,
    Workshop,
}

const MAX_UNIFIED_DISC_BYTES: usize = 16 * 1024 * 1024;
const OPTICAL_SECTOR_BYTES: usize = 2048;

/// Validate a private or downloaded unified 16 MiB `SheepStation` CD image.
/// Rejects legacy `Sheep Updates` / `Start Setup` / non-zero AutoStart / `shlb` discs.
pub fn check_updates_disc(img: &[u8]) -> Result<(), String> {
    if img.is_empty()
        || img.len() > MAX_UNIFIED_DISC_BYTES
        || img.len() % OPTICAL_SECTOR_BYTES != 0
    {
        return Err("Unexpected unified disc size".into());
    }
    let hfs = HfsImage::open(img)?;
    let mdb = hfs.base + 1024;
    let label = b"\x0cSheepStation";
    if be16(img, 2)? != 512
        || be32(img, 4)? as usize * 512 != img.len()
        || be32(img, 516)? != 1
        || hfs.base != 64 * 512
        || be32(img, 524)? as usize * 512 + hfs.base != img.len()
        || img.get(mdb + 36..mdb + 36 + label.len()) != Some(label)
        || hfs.catalog_size > 512 * 1024
        || hfs.base + hfs.al_bl_st * 512 + hfs.num_blocks * hfs.al_blk_siz > img.len()
    {
        return Err("Unexpected unified SheepStation disc volume".into());
    }
    if img
        .get(hfs.base + 106..hfs.base + 122)
        .is_none_or(|s| s.iter().any(|&b| b != 0))
    {
        return Err("Unified SheepStation disc boot block AutoStart slot must be empty".into());
    }
    if be32(img, mdb + 0x64)? != 2 {
        return Err("Unified SheepStation disc MDB drFndrInfo[2] must target root CNID 2".into());
    }
    let records = hfs.leaf_records(img)?;
    for (_, name, _, rec) in &records {
        if rec.first() == Some(&2) && rec.len() >= 12 {
            if &rec[4..8] == b"shlb" || name.eq_ignore_ascii_case(b"opengllibrary") {
                return Err(
                    "Unified SheepStation disc must not contain shlb or OpenGLLibrary".into(),
                );
            }
        }
    }
    if records
        .iter()
        .any(|(p, n, _, _)| *p == 2 && n.eq_ignore_ascii_case(b"Start Setup"))
    {
        return Err("Unified SheepStation disc must not contain legacy Start Setup".into());
    }
    let child = |parent: u32, name: &[u8]| {
        let mut matches = records
            .iter()
            .filter(|(p, n, _, _)| *p == parent && n.eq_ignore_ascii_case(name));
        let (_, _, _, record) = matches.next().ok_or("Missing unified disc item")?;
        if matches.next().is_some() {
            return Err("Duplicate unified disc item");
        }
        Ok(record.as_slice())
    };
    let folder = |parent, name: &[u8]| -> Result<u32, String> {
        let r = child(parent, name)?;
        if r.first() != Some(&1) || be32(r, 6)? < 16 {
            return Err("Invalid unified disc folder".into());
        }
        be32(r, 6)
    };
    let index = child(2, b"Guest Tools Index")?;
    if index.len() < 102
        || index[0] != 2
        || &index[4..12] != b"TEXTttxt"
        || be32(index, 26)? == 0
    {
        return Err("Missing or invalid Guest Tools Index".into());
    }
    let setup = child(2, b"SheepStation Setup")?;
    if setup.len() < 102
        || setup[0] != 2
        || &setup[4..12] != b"APPLNSGT"
        || be16(setup, 12)? & 0x4000 != 0
        || be32(setup, 36)? == 0
    {
        return Err("Missing or invalid SheepStation Setup".into());
    }
    let os_upgrades = folder(2, b"OS Upgrades")?;
    let installer = child(os_upgrades, b"Install SheepStation OS")?;
    if os_upgrades == 2
        || installer.len() < 102
        || installer[0] != 2
        || &installer[4..12] != b"APPLSS93"
        || be32(installer, 26)? == 0
        || be32(installer, 36)? == 0
    {
        return Err("Missing or invalid OS Upgrades/Install SheepStation OS".into());
    }
    let apps = folder(2, b"Applications")?;
    let batch = child(apps, b"SheepBatchImage")?;
    if apps == 2
        || apps == os_upgrades
        || batch.len() < 102
        || batch[0] != 2
        || &batch[4..12] != b"APPLSbI1"
        || be32(batch, 26)? == 0
        || be32(batch, 36)? == 0
    {
        return Err("Missing or invalid Applications/SheepBatchImage".into());
    }
    Ok(())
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

/// Catalog structure prevents accidental selections. It cannot authenticate
/// executables or their payloads. Runtime forks are checked by SystemProfile.
fn check_private_disc(img: &[u8], layout: PrivateDisc) -> Result<(), String> {
    let label: &[u8] = match layout {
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
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tools_digest: Option<String>,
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
        tools_digest: Some(bundle.tools_digest()),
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
        && a.tools_digest == b.tools_digest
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

fn verify_unified_startup_disc(bundle: &Bundle, img: &[u8]) -> Result<(), String> {
    let wizard = bundle
        .manifest
        .wizard
        .as_ref()
        .ok_or("Guest Tools manifest declares no setup wizard")?;
    let hfs = HfsImage::open(img)?;
    let slot = img
        .get(hfs.base + 106..hfs.base + 122)
        .ok_or("short HFS boot block")?;
    if slot.iter().any(|&byte| byte != 0) {
        return Err("Guest Tools boot block AutoStart slot must be all zeros".into());
    }
    if be32(img, hfs.base + 1024 + 0x64)? != 2 {
        return Err("Guest Tools MDB drFndrInfo[2] must equal 2".into());
    }
    if hfs.find_file(img, "", "Start Setup").is_ok() {
        return Err("Unified SheepStation disc must not carry legacy Start Setup".into());
    }
    let target = hfs.find_file(img, "", &wizard.name)?;
    if target.file_type != wizard.file_type.as_bytes()
        || target.creator != wizard.creator.as_bytes()
        || be16(img, target.record_at + 12)? & 0x4000 != 0
        || be32(img, target.record_at + 36)? == 0
    {
        return Err("Guest Tools setup target is missing or invalid".into());
    }
    for (_, name, _, rec) in hfs.leaf_records(img)? {
        if rec.first() == Some(&2)
            && rec.len() >= 12
            && (&rec[4..8] == b"shlb" || name.eq_ignore_ascii_case(b"opengllibrary"))
        {
            return Err("Unified SheepStation disc must not contain shlb or OpenGLLibrary".into());
        }
    }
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
    if startup {
        verify_unified_startup_disc(bundle, &img)?;
    }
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

// A stale session image can already be missing. Match the names written by
// ensure_variant, so cleanup never claims another CD just for sharing a prefix.
fn is_cached_disc_name(path: &Path) -> bool {
    path.file_name().and_then(|n| n.to_str())
        .and_then(|n| n.strip_prefix(DISC_PREFIX))
        .and_then(|n| n.strip_suffix(".img"))
        .is_some_and(|digest| digest.len() == 16 && digest.bytes().all(|b| b.is_ascii_hexdigit()))
}

pub fn is_startup_disc(path: &Path, disc_dir: &Path) -> bool {
    path.parent() == Some(disc_dir.join(STARTUP_DIR).as_path()) && is_cached_disc_name(path)
}

pub fn is_guest_tools_disc_in(path: &Path, disc_dir: &Path) -> bool {
    (path.parent() == Some(disc_dir) && is_cached_disc_name(path)) || is_startup_disc(path, disc_dir)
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
            || stamp.tools_digest.as_deref() != Some(bundle.tools_digest().as_str())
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
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub tools_digest: String,
    #[serde(default)]
    pub unclassic_disk_attached: bool,
}

/// What the per-Mac applicability checks need to know.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct MacFacts {
    pub sheepssl_on: bool,
    pub printer_on: bool,
    pub hosted_opengl_display: bool,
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
            tools_digest: String::new(),
            unclassic_disk_attached: false,
        },
        Ok(bundle) => {
            let updated_components: Vec<String> = match seen {
                None => Vec::new(),
                Some(s) => bundle
                    .manifest
                    .components
                    .iter()
                    .filter(|c| !OPT_IN_ONLY_COMPONENTS.contains(&c.id.as_str()))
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
                            Some(CHECK_HOSTED_OPENGL_DISPLAY) => Some(facts.hosted_opengl_display),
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
                tools_digest: bundle.tools_digest(),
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

/// Detect whether Guest Tools needs an opt-in upgrade based on a previously recorded
/// `tools_digest` (when available) or seen/installed versions.
pub fn has_tools_digest_upgrade(
    previous_digest: Option<&str>,
    seen: Option<&SeenGuestTools>,
    installed: Option<&InstalledGuestTools>,
    bundle: &Bundle,
) -> bool {
    if let Some(prev) = previous_digest {
        return prev != bundle.tools_digest();
    }
    let inst_ver = installed.and_then(|i| i.disc_version);
    match (seen, inst_ver) {
        (Some(s), inst_opt) => {
            let comp_changed = bundle
                .manifest
                .components
                .iter()
                .filter(|c| !OPT_IN_ONLY_COMPONENTS.contains(&c.id.as_str()))
                .any(|c| match s.components.get(&c.id) {
                    None => true,
                    Some(&prev) => c.version > prev,
                });
            (bundle.manifest.disc_version > s.disc_version || comp_changed)
                && inst_opt.is_none_or(|v| bundle.manifest.disc_version > v)
        }
        (None, Some(v)) => bundle.manifest.disc_version > v,
        (None, None) => false,
    }
}

// ------------------------------------------------------------------ read-only ATI diagnostic (WC-3a)

/// Diagnostic status of `ATI Graphics Accelerator` on a guest disk image, matching Batch 3A
/// `sheeplib/hfs.py` and `preflight.py` (pure read-only inspection; never calls `hdiutil attach`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AtiExtensionState {
    Ok,
    Disabled,
    Missing,
    NotSystemDisk,
    Unreadable,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AtiVersInfo {
    pub major: u8,
    pub minor: u8,
    pub bug: u8,
    pub stage: u8,
    pub non_rel_rev: u8,
    pub country_code: u16,
    pub short_version: String,
    pub long_version: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AtiExtensionReport {
    pub status: AtiExtensionState,
    pub version: Option<String>,
    pub vers: Option<AtiVersInfo>,
    pub location: Option<String>,
    pub script_code: u16,
    pub detail: String,
}

impl AtiExtensionReport {
    fn simple(status: AtiExtensionState, detail: impl Into<String>) -> Self {
        Self {
            status,
            version: None,
            vers: None,
            location: None,
            script_code: 0,
            detail: detail.into(),
        }
    }
}

trait ReadSeek: Read + Seek {}
impl<T: Read + Seek> ReadSeek for T {}

fn read_exact_at<R: ReadSeek>(r: &mut R, offset: u64, len: usize) -> Result<Vec<u8>, String> {
    r.seek(SeekFrom::Start(offset))
        .map_err(|e| format!("seek failed at 0x{offset:x}: {e}"))?;
    let mut buf = vec![0u8; len];
    r.read_exact(&mut buf)
        .map_err(|e| format!("short read at 0x{offset:x} ({len} bytes): {e}"))?;
    Ok(buf)
}

fn be64(b: &[u8], o: usize) -> Result<u64, String> {
    b.get(o..o + 8)
        .map(|s| u64::from_be_bytes(s.try_into().unwrap()))
        .ok_or_else(|| "short HFS structure".into())
}

fn decode_mac_name(raw: &[u8], _script_code: u16) -> String {
    // Classic MacRoman high-byte table for common Latin characters; preserves ASCII cleanly
    // and maps arbitrary localized bytes losslessly enough for diagnostics.
    const MAC_ROMAN_HI: [char; 128] = [
        '\u{00C4}', '\u{00C5}', '\u{00C7}', '\u{00C9}', '\u{00D1}', '\u{00D6}', '\u{00DC}', '\u{00E1}',
        '\u{00E0}', '\u{00E2}', '\u{00E4}', '\u{00E3}', '\u{00E5}', '\u{00E7}', '\u{00E9}', '\u{00E8}',
        '\u{00EA}', '\u{00EB}', '\u{00ED}', '\u{00EC}', '\u{00EE}', '\u{00EF}', '\u{00F1}', '\u{00F3}',
        '\u{00F2}', '\u{00F4}', '\u{00F6}', '\u{00F5}', '\u{00FA}', '\u{00F9}', '\u{00FB}', '\u{00FC}',
        '\u{2020}', '\u{00B0}', '\u{00A2}', '\u{00A3}', '\u{00A7}', '\u{2022}', '\u{00B6}', '\u{00DF}',
        '\u{00AE}', '\u{00A9}', '\u{2122}', '\u{00B4}', '\u{00A8}', '\u{2260}', '\u{00C6}', '\u{00D8}',
        '\u{221E}', '\u{00B1}', '\u{2264}', '\u{2265}', '\u{00A5}', '\u{00B5}', '\u{2202}', '\u{2211}',
        '\u{220F}', '\u{03C0}', '\u{222B}', '\u{00AA}', '\u{00BA}', '\u{03A9}', '\u{00E6}', '\u{00F8}',
        '\u{00BF}', '\u{00A1}', '\u{00AC}', '\u{221A}', '\u{0192}', '\u{2248}', '\u{2206}', '\u{00AB}',
        '\u{00BB}', '\u{2026}', '\u{00A0}', '\u{00C0}', '\u{00C3}', '\u{00D5}', '\u{0152}', '\u{0153}',
        '\u{2013}', '\u{2014}', '\u{201C}', '\u{201D}', '\u{2018}', '\u{2019}', '\u{00F7}', '\u{25CA}',
        '\u{00FF}', '\u{0178}', '\u{2044}', '\u{20AC}', '\u{2039}', '\u{203A}', '\u{FB01}', '\u{FB02}',
        '\u{2021}', '\u{00B7}', '\u{201A}', '\u{201E}', '\u{2030}', '\u{00C2}', '\u{00CA}', '\u{00C1}',
        '\u{00CB}', '\u{00C8}', '\u{00CD}', '\u{00CE}', '\u{00CF}', '\u{00CC}', '\u{00D3}', '\u{00D4}',
        '\u{F8FF}', '\u{00D2}', '\u{00DA}', '\u{00DB}', '\u{00D9}', '\u{0131}', '\u{02C6}', '\u{02DC}',
        '\u{00AF}', '\u{02D8}', '\u{02D9}', '\u{02DA}', '\u{00B8}', '\u{02DD}', '\u{02DB}', '\u{02C7}',
    ];
    raw.iter()
        .map(|&b| if b < 0x80 { b as char } else { MAC_ROMAN_HI[(b - 0x80) as usize] })
        .collect()
}

/// Record that a type entry owns the reference-list bytes `start..end` of the resource map,
/// refusing a list that overlaps one already claimed by another type entry.
///
/// Nothing in the format stops many type entries from naming one reference list, and the
/// parser stores an entry per (type, reference). Without this a map of T types sharing R
/// references yields T x R entries (measured: 16 million from an 80 KB fork). With disjoint
/// lists the reference count is bounded by the map's own length / 12.
fn claim_ref_list(
    claimed: &mut std::collections::BTreeMap<usize, usize>,
    start: usize,
    end: usize,
) -> Result<(), String> {
    if let Some((_, &prev_end)) = claimed.range(..end).next_back() {
        if prev_end > start {
            return Err("resource type entries share a reference list".into());
        }
    }
    claimed.insert(start, end);
    Ok(())
}

fn parse_resource_fork(fork: &[u8]) -> Result<HashMap<([u8; 4], i16), Vec<u8>>, String> {
    if fork.len() < 16 {
        return Err("resource fork is empty or truncated".into());
    }
    let data_off = be32(fork, 0)? as usize;
    let map_off = be32(fork, 4)? as usize;
    let data_len = be32(fork, 8)? as usize;
    let map_len = be32(fork, 12)? as usize;
    if data_off.checked_add(data_len).is_none_or(|e| e > fork.len())
        || map_off.checked_add(map_len).is_none_or(|e| e > fork.len())
        || map_len < 30
    {
        return Err("resource fork header points outside fork".into());
    }
    let rmap = &fork[map_off..map_off + map_len];
    let type_list_off = be16(rmap, 24)? as usize;
    if type_list_off + 2 > rmap.len() {
        return Err("resource map type list extends past map".into());
    }
    let n_types = (be16(rmap, type_list_off)? as usize).wrapping_add(1) & 0xFFFF;
    let mut out = HashMap::new();
    // Each reference copies its body and several references may name the same one, so a
    // tiny crafted map could otherwise request tens of GiB. A well-formed fork never
    // references more body bytes than its data area holds; that length is the budget.
    let mut body_budget = data_len;
    let mut claimed_ref_lists = std::collections::BTreeMap::new();
    for i in 0..n_types {
        let off = type_list_off + 2 + 8 * i;
        if off + 8 > rmap.len() {
            return Err("truncated resource type entry".into());
        }
        let rtype: [u8; 4] = rmap[off..off + 4].try_into().unwrap();
        let count = be16(rmap, off + 4)? as usize + 1;
        let ref_off = be16(rmap, off + 6)? as usize;
        let refs_start = type_list_off + ref_off;
        claim_ref_list(&mut claimed_ref_lists, refs_start, refs_start + 12 * count)?;
        for j in 0..count {
            let roff = type_list_off + ref_off + 12 * j;
            if roff + 12 > rmap.len() {
                return Err("truncated resource reference entry".into());
            }
            let rid = be16(rmap, roff)? as i16;
            let attr_off = be32(rmap, roff + 4)? as usize;
            let body_at = data_off + (attr_off & 0x00FF_FFFF);
            let length = be32(fork, body_at)? as usize;
            let body_end = body_at
                .checked_add(4 + length)
                .ok_or_else(|| "resource body overflow".to_string())?;
            if body_end > data_off + data_len {
                return Err("resource body runs past data area".into());
            }
            // Charge the 4-byte length word as well: every stored resource occupies
            // 4 + length bytes of the data area, so an empty body is not free and the
            // number of references is bounded by the data length / 4.
            let cost = length
                .checked_add(4)
                .ok_or_else(|| "resource body overflow".to_string())?;
            body_budget = body_budget.checked_sub(cost).ok_or_else(|| {
                "resource map references more body bytes than the fork holds".to_string()
            })?;
            out.insert((rtype, rid), fork[body_at + 4..body_end].to_vec());
        }
    }
    Ok(out)
}

fn parse_fld_hash(data: &[u8]) -> Result<HashMap<[u8; 4], Vec<u8>>, String> {
    let mut out = HashMap::new();
    let mut off = 0usize;
    while off + 8 <= data.len() {
        let ftype: [u8; 4] = data[off..off + 4].try_into().unwrap();
        let nlen = be16(data, off + 6)? as usize;
        if off + 8 + nlen > data.len() {
            return Err("truncated 'fld#' entry".into());
        }
        out.entry(ftype).or_insert_with(|| data[off + 8..off + 8 + nlen].to_vec());
        off += 8 + nlen;
        if off & 1 != 0 {
            off += 1;
        }
    }
    Ok(out)
}

fn parse_nfd_hash(data: &[u8]) -> Result<Vec<([u8; 4], Vec<u8>)>, String> {
    if data.len() < 2 {
        return Err("truncated 'nfd#' resource".into());
    }
    let count = be16(data, 0)? as usize;
    let mut off = 2usize;
    let mut out = Vec::with_capacity(count.min(256));
    for _ in 0..count {
        if off + 33 > data.len() {
            return Err("truncated 'nfd#' entry header".into());
        }
        let ftype: [u8; 4] = data[off + 4..off + 8].try_into().unwrap();
        let nlen = data[off + 32] as usize;
        if off + 33 + nlen > data.len() {
            return Err("truncated 'nfd#' entry name".into());
        }
        out.push((ftype, data[off + 33..off + 33 + nlen].to_vec()));
        off += 33 + nlen;
        if off & 1 != 0 {
            off += 1;
        }
    }
    Ok(out)
}

fn bcd_byte(val: u8) -> u8 {
    let hi = (val >> 4) & 0xF;
    let lo = val & 0xF;
    if hi <= 9 && lo <= 9 {
        hi * 10 + lo
    } else {
        val
    }
}

fn parse_vers_resource(data: &[u8], script_code: u16) -> Result<AtiVersInfo, String> {
    if data.len() < 7 {
        return Err("truncated 'vers' resource".into());
    }
    let major = bcd_byte(data[0]);
    let minor = (data[1] >> 4) & 0xF;
    let bug = data[1] & 0xF;
    let stage = data[2];
    let non_rel_rev = data[3];
    let country_code = be16(data, 4)?;
    let short_len = data[6] as usize;
    if 7 + short_len > data.len() {
        return Err("truncated 'vers' short version".into());
    }
    let short_version = decode_mac_name(&data[7..7 + short_len], script_code);
    let long_off = 7 + short_len;
    let long_version = if long_off < data.len() {
        let long_len = data[long_off] as usize;
        if long_off + 1 + long_len <= data.len() {
            decode_mac_name(&data[long_off + 1..long_off + 1 + long_len], script_code)
        } else {
            String::new()
        }
    } else {
        String::new()
    };
    Ok(AtiVersInfo {
        major,
        minor,
        bug,
        stage,
        non_rel_rev,
        country_code,
        short_version,
        long_version,
    })
}

fn extract_system_folder_map(rsrc: &[u8]) -> (u16, HashMap<[u8; 4], Vec<u8>>) {
    let mut script_code = 0u16;
    let mut raw_map: HashMap<[u8; 4], Vec<u8>> = HashMap::new();
    let Ok(rf) = parse_resource_fork(rsrc) else {
        return (0, raw_map);
    };
    if let Some(itlc) = rf.get(&(*b"itlc", 0)) {
        if let Ok(sc) = be16(itlc, 0) {
            script_code = sc;
        }
    }
    if let Some(nfd) = rf.get(&(*b"nfd#", 0)) {
        if let Ok(entries) = parse_nfd_hash(nfd) {
            for (ft, raw_name) in entries {
                if !raw_name.is_empty() {
                    raw_map.entry(ft).or_insert(raw_name);
                }
            }
        }
    }
    if let Some(fld) = rf.get(&(*b"fld#", 0)) {
        if let Ok(entries) = parse_fld_hash(fld) {
            for (ft, raw_name) in entries {
                if !raw_name.is_empty() {
                    raw_map.entry(ft).or_insert(raw_name);
                }
            }
        }
    }
    (script_code, raw_map)
}

#[derive(Clone)]
struct ClassicCatFile {
    parent: u32,
    raw_name: Vec<u8>,
    cnid: u32,
    rlen: u32,
    rext: Vec<(u16, u16)>,
    ftype: [u8; 4],
    creator: [u8; 4],
}

#[derive(Clone)]
struct ClassicCatFolder {
    parent: u32,
    raw_name: Vec<u8>,
    dirid: u32,
}

fn hfs_extent_triples(buf: &[u8], off: usize) -> Result<Vec<(u16, u16)>, String> {
    let mut out = Vec::new();
    for i in 0..3 {
        let start = be16(buf, off + i * 4)?;
        let count = be16(buf, off + i * 4 + 2)?;
        if count > 0 {
            out.push((start, count));
        }
    }
    Ok(out)
}

fn read_classic_fork_range<R: ReadSeek>(
    r: &mut R,
    base: u64,
    al_bl_st: u64,
    al_blk_siz: u64,
    num_blocks: u64,
    extents: &[(u16, u16)],
    fork_size: usize,
    offset: usize,
    length: usize,
) -> Result<Vec<u8>, String> {
    if offset + length > fork_size {
        return Err("HFS B-tree fork range exceeds size".into());
    }
    for &(s, c) in extents {
        if c == 0 || (num_blocks > 0 && (s as u64 + c as u64) > num_blocks) {
            return Err("HFS extent outside volume".into());
        }
    }
    let mut logical = 0usize;
    let mut out = Vec::with_capacity(length);
    let wanted_end = offset + length;
    for &(s, c) in extents {
        let alloc = c as usize * al_blk_siz as usize;
        let run_start = logical;
        let run_end = logical + alloc;
        logical = run_end;
        let ov_start = offset.max(run_start);
        let ov_end = wanted_end.min(run_end);
        if ov_start >= ov_end {
            continue;
        }
        let img_off = base + al_bl_st * 512 + s as u64 * al_blk_siz + (ov_start - run_start) as u64;
        out.extend(read_exact_at(r, img_off, ov_end - ov_start)?);
        if out.len() == length {
            return Ok(out);
        }
    }
    Err("HFS extents do not cover requested range".into())
}

fn classic_btree_leaves<R: ReadSeek>(
    r: &mut R,
    base: u64,
    al_bl_st: u64,
    al_blk_siz: u64,
    num_blocks: u64,
    extents: &[(u16, u16)],
    file_size: usize,
) -> Result<Vec<Vec<u8>>, String> {
    if file_size == 0 {
        return Ok(Vec::new());
    }
    if file_size < 512 {
        return Err("HFS B-tree smaller than header node".into());
    }
    let hdr = read_classic_fork_range(r, base, al_bl_st, al_blk_siz, num_blocks, extents, file_size, 0, 512)?;
    let node_size = be16(&hdr, 14 + 18)? as usize;
    let first_leaf = be32(&hdr, 14 + 10)? as usize;
    let last_leaf = be32(&hdr, 14 + 14)? as usize;
    if node_size < 512 || node_size > 32768 || (node_size & (node_size - 1)) != 0 {
        return Err("unsafe HFS B-tree node size".into());
    }
    let node_count = file_size.div_ceil(node_size);
    let mut out = Vec::new();
    let mut node = first_leaf;
    let mut seen = HashSet::new();
    while node != 0 {
        if !seen.insert(node) || node >= node_count || node * node_size + node_size > file_size {
            return Err("invalid HFS B-tree leaf chain".into());
        }
        let nd = read_classic_fork_range(
            r, base, al_bl_st, al_blk_siz, num_blocks, extents, file_size, node * node_size, node_size,
        )?;
        let flink = be32(&nd, 0)? as usize;
        if nd[8] as i8 != -1 {
            return Err("HFS B-tree leaf chain points to non-leaf".into());
        }
        let nrec = be16(&nd, 10)? as usize;
        if nrec > (node_size - 14) / 2 {
            return Err("unsafe HFS B-tree record count".into());
        }
        let offsets: Vec<usize> = (0..=nrec)
            .map(|i| be16(&nd, node_size - 2 * (i + 1)).map(|v| v as usize))
            .collect::<Result<_, _>>()?;
        for pair in offsets.windows(2) {
            if pair[0] < 14 || pair[1] <= pair[0] || pair[1] > node_size - 2 * (nrec + 1) {
                return Err("invalid HFS B-tree offsets".into());
            }
            out.push(nd[pair[0]..pair[1]].to_vec());
        }
        if node == last_leaf {
            return Ok(out);
        }
        node = flink;
    }
    Ok(out)
}

type ClassicOverflowMap = HashMap<(u8, u32), Vec<(u16, Vec<(u16, u16)>)>>;

#[allow(clippy::too_many_arguments)]
fn complete_classic_extents<R: ReadSeek>(
    r: &mut R,
    base: u64,
    al_bl_st: u64,
    al_blk_siz: u64,
    num_blocks: u64,
    xt_ext: &[(u16, u16)],
    xt_fl_size: usize,
    overflow_cache: &mut Option<ClassicOverflowMap>,
    cnid: u32,
    fork_type: u8,
    init: &[(u16, u16)],
    size: usize,
) -> Result<Vec<(u16, u16)>, String> {
    if size == 0 {
        return Ok(Vec::new());
    }
    let required = size.div_ceil(al_blk_siz as usize);
    let mut exts = init.to_vec();
    let mut covered: usize = exts.iter().map(|&(_, c)| c as usize).sum();
    if covered < required {
        if overflow_cache.is_none() {
            let mut map: ClassicOverflowMap = HashMap::new();
            if xt_fl_size > 0 {
                for rec in classic_btree_leaves(r, base, al_bl_st, al_blk_siz, num_blocks, xt_ext, xt_fl_size)? {
                    if rec.len() >= 20 && rec[0] == 7 {
                        let ftype = rec[1];
                        let fcnid = be32(&rec, 2)?;
                        let fblk = be16(&rec, 6)?;
                        let more = hfs_extent_triples(&rec, 8)?;
                        if !more.is_empty() {
                            map.entry((ftype, fcnid)).or_default().push((fblk, more));
                        }
                    }
                }
                for v in map.values_mut() {
                    v.sort_by_key(|(b, _)| *b);
                }
            }
            *overflow_cache = Some(map);
        }
        if let Some(recs) = overflow_cache.as_ref().and_then(|m| m.get(&(fork_type, cnid))) {
            for (fblk, more) in recs {
                if covered >= required {
                    break;
                }
                if *fblk as usize != covered {
                    return Err("HFS overflow extent gap".into());
                }
                exts.extend(more);
                covered += more.iter().map(|&(_, c)| c as usize).sum::<usize>();
            }
        }
    }
    if covered < required {
        return Err("HFS fork extents incomplete".into());
    }
    Ok(exts)
}

#[allow(clippy::too_many_arguments)]
fn read_classic_ati_vers<R: ReadSeek>(
    r: &mut R,
    base: u64,
    al_bl_st: u64,
    al_blk_siz: u64,
    num_blocks: u64,
    xt_ext: &[(u16, u16)],
    xt_fl_size: usize,
    overflow_cache: &mut Option<ClassicOverflowMap>,
    rec: &ClassicCatFile,
    script_code: u16,
) -> Option<AtiVersInfo> {
    if rec.rlen == 0 || rec.rlen > 8 * 1024 * 1024 {
        return None;
    }
    let rext = complete_classic_extents(
        r, base, al_bl_st, al_blk_siz, num_blocks, xt_ext, xt_fl_size, overflow_cache,
        rec.cnid, 0xFF, &rec.rext, rec.rlen as usize,
    ).ok()?;
    let rsrc = read_classic_fork_range(
        r, base, al_bl_st, al_blk_siz, num_blocks, &rext, rec.rlen as usize, 0, rec.rlen as usize,
    ).ok()?;
    let rf = parse_resource_fork(&rsrc).ok()?;
    let body = rf.get(&(*b"vers", 1))?;
    parse_vers_resource(body, script_code).ok()
}

fn check_ati_classic_hfs<R: ReadSeek>(
    r: &mut R,
    base: u64,
    part_bytes: u64,
) -> Result<Option<AtiExtensionReport>, String> {
    if part_bytes < 1536 {
        return Ok(None);
    }
    let mdb = read_exact_at(r, base + 1024, 512)?;
    if be16(&mdb, 0)? != 0x4244 {
        return Ok(None);
    }
    let num_blocks = be16(&mdb, 18)? as u64;
    let al_blk_siz = be32(&mdb, 20)? as u64;
    let al_bl_st = be16(&mdb, 28)? as u64;
    if al_blk_siz == 0 || al_blk_siz % 512 != 0 {
        return Ok(None);
    }
    let blessed = be32(&mdb, 92)?;
    let xt_fl_size = be32(&mdb, 130)? as usize;
    let xt_ext = hfs_extent_triples(&mdb, 134)?;
    let ct_fl_size = be32(&mdb, 146)? as usize;
    let ct_ext = hfs_extent_triples(&mdb, 150)?;
    if ct_fl_size > 32 * 1024 * 1024 {
        return Err("HFS catalog too large".into());
    }

    let mut overflow_cache: Option<ClassicOverflowMap> = None;
    let cat_ext = complete_classic_extents(
        r, base, al_bl_st, al_blk_siz, num_blocks, &xt_ext, xt_fl_size, &mut overflow_cache,
        4, 0x00, &ct_ext, ct_fl_size,
    )?;
    let leaves = classic_btree_leaves(r, base, al_bl_st, al_blk_siz, num_blocks, &cat_ext, ct_fl_size)?;
    let mut files = Vec::new();
    let mut folders = Vec::new();
    for rec in leaves {
        if rec.len() < 8 || rec[0] == 0 {
            continue;
        }
        let key_len = rec[0] as usize;
        let key_end = 1 + key_len;
        if key_end > rec.len() {
            continue;
        }
        let parent = be32(&rec, 2)?;
        let nlen = rec[6] as usize;
        if 7 + nlen > key_end {
            continue;
        }
        let raw_name = rec[7..7 + nlen].to_vec();
        let dstart = key_end + (key_end & 1);
        if dstart >= rec.len() {
            continue;
        }
        if rec[dstart] == 1 && dstart + 10 <= rec.len() {
            folders.push(ClassicCatFolder {
                parent,
                raw_name,
                dirid: be32(&rec, dstart + 6)?,
            });
        } else if rec[dstart] == 2 && dstart + 98 <= rec.len() {
            files.push(ClassicCatFile {
                parent,
                raw_name,
                cnid: be32(&rec, dstart + 20)?,
                rlen: be32(&rec, dstart + 36)?,
                rext: hfs_extent_triples(&rec, dstart + 86)?,
                ftype: rec[dstart + 4..dstart + 8].try_into().unwrap(),
                creator: rec[dstart + 8..dstart + 12].try_into().unwrap(),
            });
        }
    }

    let sys_candidates: Vec<&ClassicCatFile> = files
        .iter()
        .filter(|f| &f.ftype == b"zsys" && &f.creator == b"MACS")
        .collect();
    if sys_candidates.is_empty() {
        return Ok(None);
    }
    let sys_file = if blessed != 0 {
        let blessed_hits: Vec<&ClassicCatFile> =
            sys_candidates.iter().copied().filter(|f| f.parent == blessed).collect();
        if blessed_hits.len() == 1 {
            blessed_hits[0]
        } else if sys_candidates.len() == 1 {
            sys_candidates[0]
        } else {
            return Ok(None);
        }
    } else if sys_candidates.len() == 1 {
        sys_candidates[0]
    } else {
        return Ok(None);
    };

    let sys_rsrc = if sys_file.rlen > 0 && sys_file.rlen <= 16 * 1024 * 1024 {
        let rext = complete_classic_extents(
            r, base, al_bl_st, al_blk_siz, num_blocks, &xt_ext, xt_fl_size, &mut overflow_cache,
            sys_file.cnid, 0xFF, &sys_file.rext, sys_file.rlen as usize,
        )?;
        read_classic_fork_range(
            r, base, al_bl_st, al_blk_siz, num_blocks, &rext, sys_file.rlen as usize, 0, sys_file.rlen as usize,
        )?
    } else {
        Vec::new()
    };
    let (script_code, raw_map) = extract_system_folder_map(&sys_rsrc);
    let sys_folder_cnid = sys_file.parent;
    let by_id: HashMap<u32, &ClassicCatFolder> = folders.iter().map(|f| (f.dirid, f)).collect();
    let find_child = |ftype: &[u8; 4]| -> Option<&ClassicCatFolder> {
        let raw_target = raw_map.get(ftype)?;
        let children: Vec<&ClassicCatFolder> =
            folders.iter().filter(|f| f.parent == sys_folder_cnid).collect();
        if let Some(ch) = children.iter().find(|f| &f.raw_name == raw_target) {
            return Some(*ch);
        }
        let target_str = decode_mac_name(raw_target, script_code);
        children
            .into_iter()
            .find(|f| decode_mac_name(&f.raw_name, script_code).eq_ignore_ascii_case(&target_str))
    };

    let ext_folder = find_child(b"extn");
    let ext_dis_folder = find_child(b"extD");
    if ext_folder.is_none() && ext_dis_folder.is_none() {
        return Ok(None);
    }

    let path_of = |mut parent: u32, raw_name: &[u8]| -> String {
        let mut parts = vec![decode_mac_name(raw_name, script_code)];
        let mut seen = HashSet::new();
        while parent != 0 && parent != 1 && parent != 2 && seen.insert(parent) {
            if let Some(f) = by_id.get(&parent) {
                parts.push(decode_mac_name(&f.raw_name, script_code));
                parent = f.parent;
            } else {
                break;
            }
        }
        parts.reverse();
        parts.join("/")
    };

    let match_ati = |folder_cnid: u32| -> Option<&ClassicCatFile> {
        let in_dir: Vec<&ClassicCatFile> = files.iter().filter(|f| f.parent == folder_cnid).collect();
        if let Some(hit) = in_dir.iter().find(|f| &f.ftype == b"INIT" && &f.creator == b"ATI ") {
            return Some(*hit);
        }
        in_dir.into_iter().find(|f| {
            (&f.ftype == b"\0\0\0\0") && decode_mac_name(&f.raw_name, script_code) == "ATI Graphics Accelerator"
        })
    };

    if let Some(ef) = ext_folder {
        if let Some(rec) = match_ati(ef.dirid) {
            let vers = read_classic_ati_vers(
                r, base, al_bl_st, al_blk_siz, num_blocks, &xt_ext, xt_fl_size, &mut overflow_cache,
                rec, script_code,
            );
            let loc = path_of(rec.parent, &rec.raw_name);
            let ver = vers.as_ref().map(|v| v.short_version.clone());
            let detail = format!(
                "ATI Graphics Accelerator {} active at {loc}",
                ver.as_deref().unwrap_or("(no vers 1)")
            );
            return Ok(Some(AtiExtensionReport {
                status: AtiExtensionState::Ok,
                version: ver,
                vers,
                location: Some(loc),
                script_code,
                detail,
            }));
        }
    }

    if let Some(edf) = ext_dis_folder {
        if let Some(rec) = match_ati(edf.dirid) {
            let vers = read_classic_ati_vers(
                r, base, al_bl_st, al_blk_siz, num_blocks, &xt_ext, xt_fl_size, &mut overflow_cache,
                rec, script_code,
            );
            let loc = path_of(rec.parent, &rec.raw_name);
            let ver = vers.as_ref().map(|v| v.short_version.clone());
            let detail = format!(
                "ATI Graphics Accelerator {} disabled at {loc}",
                ver.as_deref().unwrap_or("(no vers 1)")
            );
            return Ok(Some(AtiExtensionReport {
                status: AtiExtensionState::Disabled,
                version: ver,
                vers,
                location: Some(loc),
                script_code,
                detail,
            }));
        }
    }

    let ext_loc = if let Some(ef) = ext_folder {
        path_of(ef.parent, &ef.raw_name)
    } else if let Some(sf) = by_id.get(&sys_folder_cnid) {
        let s_path = path_of(sf.parent, &sf.raw_name);
        match raw_map.get(b"extn") {
            Some(name) => format!("{s_path}/{}", decode_mac_name(name, script_code)),
            None => s_path,
        }
    } else {
        "Extensions".to_string()
    };
    Ok(Some(AtiExtensionReport {
        status: AtiExtensionState::Missing,
        version: None,
        vers: None,
        location: Some(ext_loc.clone()),
        script_code,
        detail: format!("ATI Graphics Accelerator not found in {ext_loc}"),
    }))
}

#[derive(Clone)]
struct HfsPlusFork {
    logical_size: u64,
    total_blocks: u32,
    extents: Vec<(u32, u32)>,
}

fn parse_hfsplus_fork(buf: &[u8], off: usize) -> Result<HfsPlusFork, String> {
    let logical_size = be64(buf, off)?;
    let total_blocks = be32(buf, off + 12)?;
    let mut extents = Vec::new();
    let mut ended = false;
    for i in 0..8 {
        let s = be32(buf, off + 16 + i * 8)?;
        let c = be32(buf, off + 20 + i * 8)?;
        if c == 0 {
            if s != 0 {
                return Err("empty HFS+ extent with nonzero start".into());
            }
            ended = true;
        } else if ended {
            return Err("HFS+ extent after empty descriptor".into());
        } else {
            extents.push((s, c));
        }
    }
    Ok(HfsPlusFork {
        logical_size,
        total_blocks,
        extents,
    })
}

fn read_hfsplus_fork<R: ReadSeek>(
    r: &mut R,
    base: u64,
    block_size: u64,
    total_blocks: u32,
    fork: &HfsPlusFork,
    max_bytes: usize,
) -> Result<Vec<u8>, String> {
    if fork.logical_size > max_bytes as u64 {
        return Err("HFS+ fork exceeds safety cap".into());
    }
    let mut remain = fork.logical_size as usize;
    let mut out = Vec::with_capacity(remain);
    for &(s, c) in &fork.extents {
        if s.checked_add(c).is_none_or(|end| end > total_blocks) {
            return Err("HFS+ extent outside volume".into());
        }
        let ext_bytes = (c as u64)
            .checked_mul(block_size)
            .ok_or_else(|| "HFS+ extent byte size overflow".to_string())?;
        let off = (s as u64)
            .checked_mul(block_size)
            .and_then(|b| base.checked_add(b))
            .ok_or_else(|| "HFS+ extent offset overflow".to_string())?;
        let take = (remain as u64).min(ext_bytes) as usize;
        out.extend(read_exact_at(r, off, take)?);
        remain -= take;
        if remain == 0 {
            return Ok(out);
        }
    }
    if remain > 0 {
        return Err("HFS+ fork needs extents-overflow".into());
    }
    Ok(out)
}

fn resolve_hfsplus_fork(
    fork: &HfsPlusFork,
    cnid: u32,
    fork_type: u8,
    overflow: &HashMap<(u32, u8, u32), Vec<(u32, u32)>>,
) -> Result<HfsPlusFork, String> {
    let mut exts = fork.extents.clone();
    let mut covered = exts
        .iter()
        .try_fold(0u32, |acc, &(_, c)| acc.checked_add(c))
        .ok_or_else(|| "HFS+ extent count overflow".to_string())?;
    while covered < fork.total_blocks {
        let extra = overflow
            .get(&(cnid, fork_type, covered))
            .ok_or_else(|| "missing HFS+ extents-overflow record".to_string())?;
        let added = extra
            .iter()
            .try_fold(0u32, |acc, &(_, c)| acc.checked_add(c))
            .ok_or_else(|| "HFS+ extent count overflow".to_string())?;
        if added == 0 {
            return Err("empty HFS+ extents-overflow record".into());
        }
        exts.extend(extra);
        covered = covered
            .checked_add(added)
            .ok_or_else(|| "HFS+ extent count overflow".to_string())?;
    }
    Ok(HfsPlusFork {
        logical_size: fork.logical_size,
        total_blocks: fork.total_blocks,
        extents: exts,
    })
}

fn hfsplus_btree_records(data: &[u8]) -> Result<Vec<Vec<u8>>, String> {
    if data.len() < 512 {
        return Err("short HFS+ B-tree".into());
    }
    let node_size = be16(data, 14 + 18)? as usize;
    if node_size < 256 || node_size > 32768 || (node_size & (node_size - 1)) != 0 || data.len() % node_size != 0 {
        return Err("invalid HFS+ B-tree node size".into());
    }
    let first_leaf = be32(data, 14 + 10)? as usize;
    let last_leaf = be32(data, 14 + 14)? as usize;
    let total_nodes = data.len() / node_size;
    let mut out = Vec::new();
    let mut node = first_leaf;
    let mut seen = HashSet::new();
    while node != 0 {
        if !seen.insert(node) || node >= total_nodes {
            return Err("invalid HFS+ B-tree leaf chain".into());
        }
        let nd = &data[node * node_size..(node + 1) * node_size];
        let flink = be32(nd, 0)? as usize;
        if nd[8] as i8 != -1 {
            return Err("HFS+ leaf chain hit non-leaf".into());
        }
        let nrec = be16(nd, 10)? as usize;
        if nrec > (node_size - 14) / 2 {
            return Err("unsafe HFS+ record count".into());
        }
        let offsets: Vec<usize> = (0..=nrec)
            .map(|i| be16(nd, node_size - 2 * (i + 1)).map(|v| v as usize))
            .collect::<Result<_, _>>()?;
        for pair in offsets.windows(2) {
            if pair[0] < 14 || pair[1] <= pair[0] || pair[1] > node_size - 2 * (nrec + 1) {
                return Err("invalid HFS+ record offsets".into());
            }
            out.push(nd[pair[0]..pair[1]].to_vec());
        }
        if node == last_leaf {
            return Ok(out);
        }
        node = flink;
    }
    Ok(out)
}

struct PlusItem {
    cnid: u32,
    parent: u32,
    name: String,
    is_folder: bool,
    ftype: [u8; 4],
    creator: [u8; 4],
    data_fork: Option<[u8; 80]>,
    rsrc: Option<HfsPlusFork>,
}

struct HfsPlusCatalog {
    base: u64,
    block_size: u64,
    total_blocks: u32,
    blessed_cnid: u32,
    classic_system_folder_cnid: u32,
    overflow: HashMap<(u32, u8, u32), Vec<(u32, u32)>>,
    items: Vec<PlusItem>,
}

fn read_hfsplus_catalog<R: ReadSeek>(
    r: &mut R,
    part_base: u64,
    part_bytes: u64,
) -> Result<Option<HfsPlusCatalog>, String> {
    if part_bytes < 1536 {
        return Ok(None);
    }
    let mdb = read_exact_at(r, part_base + 1024, 512)?;
    let sig = be16(&mdb, 0)?;
    let base = if sig == 0x4244 && matches!(be16(&mdb, 124)?, 0x482b | 0x4858) {
        let alloc_size = be32(&mdb, 20)? as u64;
        let alloc_start = be16(&mdb, 28)? as u64;
        let embed_start = be16(&mdb, 126)? as u64;
        if alloc_size == 0 || alloc_size % 512 != 0 {
            return Ok(None);
        }
        part_base + alloc_start * 512 + embed_start * alloc_size
    } else if matches!(sig, 0x482b | 0x4858) {
        part_base
    } else {
        return Ok(None);
    };

    if base.checked_add(1536).is_none_or(|end| end > part_base + part_bytes) {
        return Ok(None);
    }
    let vh = read_exact_at(r, base + 1024, 512)?;
    if !matches!(be16(&vh, 0)?, 0x482b | 0x4858) {
        return Ok(None);
    }
    let block_size = be32(&vh, 40)? as u64;
    let total_blocks = be32(&vh, 44)?;
    if block_size < 512 || block_size % 512 != 0 {
        return Ok(None);
    }
    if block_size.checked_mul(u64::from(total_blocks))
        .and_then(|bytes| base.checked_add(bytes))
        .is_none_or(|end| end > part_base + part_bytes)
    {
        return Ok(None);
    }
    let blessed_cnid = be32(&vh, 80)?;
    // Keep Finder's selected startup folder separate from the Mac OS 8/9
    // System Folder used by NewWorld ROM discovery (finderInfo[3]).
    let classic_system_folder_cnid = be32(&vh, 92)?;
    let extents_fork = parse_hfsplus_fork(&vh, 192)?;
    let catalog_fork = parse_hfsplus_fork(&vh, 272)?;

    let mut overflow: HashMap<(u32, u8, u32), Vec<(u32, u32)>> = HashMap::new();
    if catalog_fork.extents.iter().map(|&(_, c)| u64::from(c)).sum::<u64>() < u64::from(catalog_fork.total_blocks)
        || extents_fork.logical_size > 0
    {
        if let Ok(ext_bytes) = read_hfsplus_fork(r, base, block_size, total_blocks, &extents_fork, 16 * 1024 * 1024) {
            if let Ok(recs) = hfsplus_btree_records(&ext_bytes) {
                for raw in recs {
                    if raw.len() == 76 && be16(&raw, 0)? == 10 {
                        let ftype = raw[2];
                        let cnid = be32(&raw, 4)?;
                        let start_blk = be32(&raw, 8)?;
                        let mut exts = Vec::new();
                        for i in 0..8 {
                            let s = be32(&raw, 12 + i * 8)?;
                            let c = be32(&raw, 16 + i * 8)?;
                            if c > 0 {
                                exts.push((s, c));
                            }
                        }
                        if !exts.is_empty() {
                            overflow.insert((cnid, ftype, start_blk), exts);
                        }
                    }
                }
            }
        }
    }

    let resolved_cat = resolve_hfsplus_fork(&catalog_fork, 4, 0x00, &overflow)?;
    let cat_bytes = read_hfsplus_fork(r, base, block_size, total_blocks, &resolved_cat, 64 * 1024 * 1024)?;

    let mut items = Vec::new();
    for rec in hfsplus_btree_records(&cat_bytes)? {
        if rec.len() < 10 {
            continue;
        }
        let key_len = be16(&rec, 0)? as usize;
        let parent = be32(&rec, 2)?;
        let chars = be16(&rec, 6)? as usize;
        if key_len < 6 || chars > (key_len - 6) / 2 || 8 + chars * 2 > rec.len() {
            continue;
        }
        let units: Vec<u16> = (0..chars)
            .map(|i| u16::from_be_bytes([rec[8 + i * 2], rec[9 + i * 2]]))
            .collect();
        let name = String::from_utf16_lossy(&units);
        let value_at = 2 + key_len + (key_len & 1);
        if value_at + 2 > rec.len() {
            continue;
        }
        let rtype = be16(&rec, value_at)?;
        if rtype == 1 && value_at + 88 <= rec.len() {
            items.push(PlusItem {
                cnid: be32(&rec, value_at + 8)?,
                parent,
                name,
                is_folder: true,
                ftype: [0; 4],
                creator: [0; 4],
                data_fork: None,
                rsrc: None,
            });
        } else if rtype == 2 && value_at + 248 <= rec.len() {
            items.push(PlusItem {
                cnid: be32(&rec, value_at + 8)?,
                parent,
                name,
                is_folder: false,
                ftype: rec[value_at + 48..value_at + 52].try_into().unwrap(),
                creator: rec[value_at + 52..value_at + 56].try_into().unwrap(),
                data_fork: rec[value_at + 88..value_at + 168].try_into().ok(),
                rsrc: Some(parse_hfsplus_fork(&rec, value_at + 168)?),
            });
        }
    }

    Ok(Some(HfsPlusCatalog { base, block_size, total_blocks, blessed_cnid, classic_system_folder_cnid, overflow, items }))
}

fn check_ati_hfsplus<R: ReadSeek>(
    r: &mut R,
    part_base: u64,
    part_bytes: u64,
) -> Result<Option<AtiExtensionReport>, String> {
    let Some(HfsPlusCatalog { base, block_size, total_blocks, blessed_cnid, overflow, items, .. }) =
        read_hfsplus_catalog(r, part_base, part_bytes)?
    else {
        return Ok(None);
    };
    let sys_candidates: Vec<&PlusItem> = items
        .iter()
        .filter(|it| !it.is_folder && &it.ftype == b"zsys" && &it.creator == b"MACS")
        .collect();
    if sys_candidates.is_empty() {
        return Ok(None);
    }
    let sys_item = if blessed_cnid != 0 {
        let blessed_hits: Vec<&PlusItem> =
            sys_candidates.iter().copied().filter(|it| it.parent == blessed_cnid).collect();
        if blessed_hits.len() == 1 {
            blessed_hits[0]
        } else if sys_candidates.len() == 1 {
            sys_candidates[0]
        } else {
            return Ok(None);
        }
    } else if sys_candidates.len() == 1 {
        sys_candidates[0]
    } else {
        return Ok(None);
    };

    let mut read_plus_rsrc = |item: &PlusItem| -> Vec<u8> {
        let Some(rf) = item.rsrc.as_ref() else {
            return Vec::new();
        };
        if rf.logical_size == 0 || rf.logical_size > 16 * 1024 * 1024 {
            return Vec::new();
        }
        let Ok(res) = resolve_hfsplus_fork(rf, item.cnid, 0xFF, &overflow) else {
            return Vec::new();
        };
        read_hfsplus_fork(r, base, block_size, total_blocks, &res, 16 * 1024 * 1024).unwrap_or_default()
    };

    let sys_rsrc = read_plus_rsrc(sys_item);
    let (script_code, raw_map) = extract_system_folder_map(&sys_rsrc);
    let sys_folder_cnid = sys_item.parent;
    let by_cnid: HashMap<u32, &PlusItem> = items.iter().filter(|it| it.is_folder).map(|it| (it.cnid, it)).collect();

    let find_folder = |ftype: &[u8; 4]| -> Option<&PlusItem> {
        let raw_target = raw_map.get(ftype)?;
        let target = decode_mac_name(raw_target, script_code);
        let children: Vec<&PlusItem> = items
            .iter()
            .filter(|it| it.is_folder && it.parent == sys_folder_cnid)
            .collect();
        children
            .iter()
            .copied()
            .find(|c| c.name == target)
            .or_else(|| children.into_iter().find(|c| c.name.eq_ignore_ascii_case(&target)))
    };

    let ext_folder = find_folder(b"extn");
    let ext_dis_folder = find_folder(b"extD");
    if ext_folder.is_none() && ext_dis_folder.is_none() {
        return Ok(None);
    }

    let path_of = |item: &PlusItem| -> String {
        let mut parts = vec![item.name.clone()];
        let mut cur = item.parent;
        let mut seen = HashSet::new();
        while cur != 0 && cur != 1 && cur != 2 && seen.insert(cur) {
            if let Some(p) = by_cnid.get(&cur) {
                parts.push(p.name.clone());
                cur = p.parent;
            } else {
                break;
            }
        }
        parts.reverse();
        parts.join("/")
    };

    let find_ati = |folder_cnid: u32| -> Option<&PlusItem> {
        let in_dir: Vec<&PlusItem> = items
            .iter()
            .filter(|it| !it.is_folder && it.parent == folder_cnid)
            .collect();
        if let Some(hit) = in_dir.iter().find(|it| &it.ftype == b"INIT" && &it.creator == b"ATI ") {
            return Some(*hit);
        }
        in_dir
            .into_iter()
            .find(|it| &it.ftype == b"\0\0\0\0" && it.name == "ATI Graphics Accelerator")
    };

    if let Some(ef) = ext_folder {
        if let Some(rec) = find_ati(ef.cnid) {
            let rsrc = read_plus_rsrc(rec);
            let vers = parse_resource_fork(&rsrc)
                .ok()
                .and_then(|rf| rf.get(&(*b"vers", 1)).cloned())
                .and_then(|b| parse_vers_resource(&b, script_code).ok());
            let loc = path_of(rec);
            let ver = vers.as_ref().map(|v| v.short_version.clone());
            let detail = format!(
                "ATI Graphics Accelerator {} active at {loc}",
                ver.as_deref().unwrap_or("(no vers 1)")
            );
            return Ok(Some(AtiExtensionReport {
                status: AtiExtensionState::Ok,
                version: ver,
                vers,
                location: Some(loc),
                script_code,
                detail,
            }));
        }
    }

    if let Some(edf) = ext_dis_folder {
        if let Some(rec) = find_ati(edf.cnid) {
            let rsrc = read_plus_rsrc(rec);
            let vers = parse_resource_fork(&rsrc)
                .ok()
                .and_then(|rf| rf.get(&(*b"vers", 1)).cloned())
                .and_then(|b| parse_vers_resource(&b, script_code).ok());
            let loc = path_of(rec);
            let ver = vers.as_ref().map(|v| v.short_version.clone());
            let detail = format!(
                "ATI Graphics Accelerator {} disabled at {loc}",
                ver.as_deref().unwrap_or("(no vers 1)")
            );
            return Ok(Some(AtiExtensionReport {
                status: AtiExtensionState::Disabled,
                version: ver,
                vers,
                location: Some(loc),
                script_code,
                detail,
            }));
        }
    }

    let ext_loc = if let Some(ef) = ext_folder {
        path_of(ef)
    } else if let Some(sf) = by_cnid.get(&sys_folder_cnid) {
        let sp = path_of(sf);
        match raw_map.get(b"extn") {
            Some(n) => format!("{sp}/{}", decode_mac_name(n, script_code)),
            None => sp,
        }
    } else {
        "Extensions".to_string()
    };
    Ok(Some(AtiExtensionReport {
        status: AtiExtensionState::Missing,
        version: None,
        vers: None,
        location: Some(ext_loc.clone()),
        script_code,
        detail: format!("ATI Graphics Accelerator not found in {ext_loc}"),
    }))
}

const SHEEPRAZOR_DATA_SHA256: &str =
    "e10697354ea82f4443c85149084af57be784689927fcac6cee8cbca7f35747ba";
const SHEEPRAZOR_RESOURCE_SHA256: &str =
    "f973402ae80bc6f4c9df68175a000c7dd961496061a78d6bc1b90f376eaeacec";

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum OpenGlStartupLibrary {
    Apple,
    Hosted,
}

// Apple revisions and localizations can have different bytes. Require a bounded
// PowerPC container and its fragment resource before treating it as restorable.
fn is_classic_opengl_library(data: &[u8], resource: &[u8]) -> bool {
    if data.len() < 40 || !data.starts_with(b"Joy!peffpwpc") || be32(data, 12) != Ok(1) {
        return false;
    }
    let sections = u16::from_be_bytes([data[32], data[33]]) as usize;
    let table_end = 40 + sections * 28;
    let Some(table) = data.get(40..table_end) else { return false };
    let mut code = false;
    for section in table.chunks_exact(28) {
        let packed = u32::from_be_bytes(section[16..20].try_into().unwrap()) as usize;
        let offset = u32::from_be_bytes(section[20..24].try_into().unwrap()) as usize;
        if packed != 0 && (offset < table_end || offset.checked_add(packed).is_none_or(|end| end > data.len())) {
            return false;
        }
        code |= section[24] == 0 && packed != 0;
    }
    code && parse_resource_fork(resource).ok().and_then(|mut map| map.remove(&(*b"cfrg", 0)))
        .is_some_and(|fragments| {
            fragments.len() >= 76 && be32(&fragments, 28).is_ok_and(|count| {
                count != 0 && count as usize <= (fragments.len() - 32) / 44
            })
        })
}

/// Read only the boot partition selected by the managed launcher. A second System
/// Folder elsewhere on the disk cannot satisfy the preview preflight.
pub fn open_gl_startup_library(path: &Path, partition: u32) -> Result<OpenGlStartupLibrary, String> {
    let mut file = fs::File::open(path).map_err(|e| format!("Cannot read the startup disk: {e}"))?;
    open_gl_startup_reader(&mut file, partition)
}

fn open_gl_startup_reader<R: ReadSeek>(
    r: &mut R,
    partition: u32,
) -> Result<OpenGlStartupLibrary, String> {
    let size = r.seek(SeekFrom::End(0)).map_err(|e| e.to_string())?;
    if !(1..=63).contains(&partition) || &read_exact_at(r, 0, 2)? != b"ER" {
        return Err("Hosted OpenGL requires an HFS+ startup partition on an Apple Partition Map disk.".into());
    }
    let entry = read_exact_at(r, u64::from(partition) * 512, 512)?;
    let kind = entry[48..80].split(|&byte| byte == 0).next().unwrap_or_default();
    if &entry[..2] != b"PM" || partition > be32(&entry, 4)? || !matches!(kind, b"Apple_HFS" | b"Apple_HFSX") {
        return Err("The selected startup partition is not an Apple HFS volume.".into());
    }
    let base = u64::from(be32(&entry, 8)?) * 512;
    let bytes = u64::from(be32(&entry, 12)?) * 512;
    if base + bytes > size {
        return Err("The startup partition exceeds the disk image.".into());
    }
    let cat = read_hfsplus_catalog(r, base, bytes)?
        .ok_or("Hosted OpenGL requires a readable HFS+ startup volume.")?;
    let mut system_files = cat.items.iter().filter(|item| {
        cat.classic_system_folder_cnid != 0 && item.parent == cat.classic_system_folder_cnid
            && &item.ftype == b"zsys" && &item.creator == b"MACS"
    });
    let system_folder = system_files.next()
        .ok_or("The startup volume has no blessed Mac OS System Folder.")?;
    if system_files.next().is_some() {
        return Err("The blessed Mac OS System Folder has more than one System file.".into());
    }
    let find_child = |parent, name: &str, folder| -> Result<Option<&PlusItem>, String> {
        let mut matches = cat.items.iter().filter(|item| {
            item.parent == parent && item.name.eq_ignore_ascii_case(name)
        });
        let first = matches.next();
        if matches.next().is_some() || first.is_some_and(|item| item.is_folder != folder) {
            return Err(format!("Unexpected item at {name} in the OpenGL setup paths."));
        }
        Ok(first)
    };
    let extensions_name = system_folder.rsrc.as_ref()
        .and_then(|fork| resolve_hfsplus_fork(fork, system_folder.cnid, 0xff, &cat.overflow).ok())
        .and_then(|fork| read_hfsplus_fork(r, cat.base, cat.block_size, cat.total_blocks, &fork, 16 * 1024 * 1024).ok())
        .and_then(|bytes| {
            let (script, names) = extract_system_folder_map(&bytes);
            names.get(b"extn").map(|name| decode_mac_name(name, script))
        })
        .unwrap_or_else(|| "Extensions".into());
    let extensions = find_child(system_folder.parent, &extensions_name, true)?
        .ok_or("The blessed System Folder needs an Extensions folder for Hosted OpenGL.")?;
    let active = find_child(extensions.cnid, "OpenGLLibrary", false)?
        .ok_or("The active OpenGLLibrary is missing from Extensions.")?;
    let backup_dir = find_child(system_folder.parent, "OpenGL Spike Backup", true)?;
    let backup = backup_dir
        .map(|dir| find_child(dir.cnid, "OpenGLLibrary", false))
        .transpose()?
        .flatten();

    let read_fork = |r: &mut R, item: &PlusItem, fork_type, fork: &HfsPlusFork| {
        let fork = resolve_hfsplus_fork(fork, item.cnid, fork_type, &cat.overflow)?;
        read_hfsplus_fork(r, cat.base, cat.block_size, cat.total_blocks, &fork, 4 * 1024 * 1024)
    };
    let identify = |r: &mut R, item: &PlusItem| -> Result<OpenGlStartupLibrary, String> {
        let fork = parse_hfsplus_fork(item.data_fork.as_ref().ok_or("Missing OpenGL data fork")?, 0)?;
        let data = read_fork(r, item, 0, &fork)?;
        let resource = read_fork(r, item, 0xff, item.rsrc.as_ref().ok_or("Missing OpenGL resource fork")?)?;
        let data_matches = sha256_hex(&data) == SHEEPRAZOR_DATA_SHA256;
        let resource_matches = sha256_hex(&resource) == SHEEPRAZOR_RESOURCE_SHA256;
        match (data_matches, resource_matches) {
            (true, true) => Ok(OpenGlStartupLibrary::Hosted),
            (false, false) if is_classic_opengl_library(&data, &resource) => Ok(OpenGlStartupLibrary::Apple),
            _ => Err("OpenGLLibrary contains incomplete or unrecognized forks.".into()),
        }
    };
    let active = identify(r, active)?;
    let backup = backup.map(|item| identify(r, item)).transpose()?;
    match (active, backup) {
        (OpenGlStartupLibrary::Hosted, Some(OpenGlStartupLibrary::Apple))
        | (OpenGlStartupLibrary::Apple, Some(OpenGlStartupLibrary::Hosted) | None) => Ok(active),
        (OpenGlStartupLibrary::Hosted, None) =>
            Err("Keep the Apple OpenGLLibrary backup before enabling Hosted OpenGL.".into()),
        _ => Err("The active and backup OpenGLLibrary must contain different releases.".into()),
    }
}

fn inspect_ati_reader<R: ReadSeek>(r: &mut R) -> AtiExtensionReport {
    let Ok(st_size) = r.seek(SeekFrom::End(0)) else {
        return AtiExtensionReport::simple(AtiExtensionState::Unreadable, "cannot seek media");
    };
    if st_size >= 512 {
        if let Ok(tail) = read_exact_at(r, st_size - 512, 4) {
            if &tail == b"koly" {
                return AtiExtensionReport::simple(AtiExtensionState::NotSystemDisk, "UDIF dmg");
            }
        }
    }
    if st_size < 1536 {
        return AtiExtensionReport::simple(
            AtiExtensionState::NotSystemDisk,
            "too small for HFS volume",
        );
    }
    let Ok(blk0) = read_exact_at(r, 0, 512) else {
        return AtiExtensionReport::simple(AtiExtensionState::Unreadable, "cannot read block 0");
    };
    let mut partitions: Vec<(u64, u64)> = Vec::new();
    if &blk0[..2] == b"ER" {
        let Ok(entry1) = read_exact_at(r, 512, 512) else {
            return AtiExtensionReport::simple(AtiExtensionState::Unreadable, "invalid APM entry 1");
        };
        if &entry1[..2] != b"PM" {
            return AtiExtensionReport::simple(AtiExtensionState::Unreadable, "invalid APM entry 1");
        }
        let Ok(map_count) = be32(&entry1, 4) else {
            return AtiExtensionReport::simple(AtiExtensionState::Unreadable, "invalid APM count");
        };
        for idx in 1..=(map_count as u64).min(63) {
            let Ok(entry) = read_exact_at(r, idx * 512, 512) else {
                return AtiExtensionReport::simple(
                    AtiExtensionState::Unreadable,
                    format!("truncated APM entry {idx}"),
                );
            };
            if &entry[..2] != b"PM" {
                continue;
            }
            let ptype = &entry[48..80];
            let end = ptype.iter().position(|&b| b == 0).unwrap_or(ptype.len());
            if matches!(&ptype[..end], b"Apple_HFS" | b"Apple_HFSX") {
                if let (Ok(ps), Ok(pc)) = (be32(&entry, 8), be32(&entry, 12)) {
                    let s = ps as u64;
                    let c = pc as u64;
                    if c > 0 && (s + c) * 512 <= st_size {
                        partitions.push((s, c));
                    } else {
                        return AtiExtensionReport::simple(
                            AtiExtensionState::Unreadable,
                            format!("APM partition {idx} exceeds file size"),
                        );
                    }
                }
            }
        }
    } else {
        partitions.push((0, st_size / 512));
    }

    for (start_blk, blk_cnt) in partitions {
        let start = start_blk * 512;
        let part_bytes = blk_cnt * 512;
        let Ok(hdr) = read_exact_at(r, start + 1024, 512) else {
            continue;
        };
        let Ok(sig) = be16(&hdr, 0) else {
            continue;
        };
        if matches!(sig, 0x482b | 0x4858) || (sig == 0x4244 && matches!(be16(&hdr, 124), Ok(0x482b | 0x4858))) {
            if let Ok(Some(report)) = check_ati_hfsplus(r, start, part_bytes) {
                return report;
            }
        } else if sig == 0x4244 {
            if let Ok(Some(report)) = check_ati_classic_hfs(r, start, part_bytes) {
                return report;
            }
        }
    }
    AtiExtensionReport::simple(
        AtiExtensionState::NotSystemDisk,
        "no OS 9 system volume found",
    )
}

/// Inspect a disk image path read-only for `ATI Graphics Accelerator` (`'vers'` 1) in
/// localized `Extensions` vs `Extensions (Disabled)`. Never mounts images or calls `hdiutil`.
pub fn inspect_ati_extension(path: &Path) -> AtiExtensionReport {
    match fs::File::open(path) {
        Ok(mut f) => inspect_ati_reader(&mut f),
        Err(e) => AtiExtensionReport::simple(
            AtiExtensionState::Unreadable,
            format!("cannot open {}: {e}", path.display()),
        ),
    }
}

/// In-memory variant of `inspect_ati_extension` for unit testing and buffer checks.
pub fn inspect_ati_extension_bytes(img: &[u8]) -> AtiExtensionReport {
    let mut cur = Cursor::new(img);
    inspect_ati_reader(&mut cur)
}

#[cfg(any(test, feature = "test-support"))]
pub fn synthetic_unclassic_disc() -> Vec<u8> {
    const AL: usize = 512;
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

#[cfg(test)]
mod tests {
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
        let path = crate::test_support::repo_root()
            .join("SheepShaver/tools/guest-tools/guest-tools.json");
        let manifest = Manifest::parse(&fs::read(path).unwrap()).unwrap();
        assert_eq!(manifest.disc_version, 21);
        assert!(manifest
            .components
            .iter()
            .flat_map(|c| &c.files)
            .all(|f| f.host.is_none()));
        let agent_comp = manifest.components.iter().find(|c| c.id == "guest-agent").unwrap();
        assert_eq!(agent_comp.folder, "SheepStation Agent");
        assert_eq!(agent_comp.wizard_order, Some(72));
        assert_eq!(agent_comp.wizard_default, Some(false));
        assert_eq!(agent_comp.wizard_entry.as_deref(), Some("Setup Agent"));
        assert_eq!(agent_comp.wizard_mode.as_deref(), Some("run"));
        assert!(agent_comp.files.iter().any(|f| {
            f.artifact.as_deref() == Some("sheepstation-agent") && f.creator == "NSGA"
        }));
        assert!(OPT_IN_ONLY_COMPONENTS.contains(&"guest-agent"));
        let dock_comp = manifest.components.iter().find(|c| c.id == "sheepstation-dock").unwrap();
        assert_eq!(dock_comp.folder, "SheepStation Dock");
        assert_eq!(dock_comp.wizard_order, Some(70));
        assert_eq!(dock_comp.wizard_default, Some(false));
        assert_eq!(dock_comp.wizard_entry.as_deref(), Some("SheepStation Dock"));
        assert_eq!(dock_comp.wizard_mode.as_deref(), Some("interactive"));
        assert!(dock_comp.files.iter().any(|f| f.artifact.as_deref() == Some("sheepstation-dock")));
        let gl_comp = manifest.components.iter().find(|c| c.id == "hosted-opengl").unwrap();
        assert_eq!(gl_comp.folder, "Hosted OpenGL");
        assert_eq!(gl_comp.applies_when.as_deref(), Some(CHECK_HOSTED_OPENGL_DISPLAY));
        assert_eq!(gl_comp.wizard_order, Some(75));
        assert_eq!(gl_comp.wizard_default, Some(false));
        assert_eq!(gl_comp.wizard_entry.as_deref(), Some("Install Hosted OpenGL"));
        assert_eq!(gl_comp.wizard_mode.as_deref(), Some("run"));
        assert!(gl_comp.description.contains("Isaac Braud"));
        assert!(gl_comp.description.contains("SheepRazor 0.2.2"));
        assert!(gl_comp.files.iter().any(|f| f.artifact.as_deref() == Some("install-hosted-opengl")));
        assert!(gl_comp.files.iter().any(|f| f.artifact.as_deref() == Some("restore-apple-opengl")));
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
        assert_eq!(manifest.volume_name, "SheepStation");
        assert_eq!(
            manifest.wizard,
            Some(WizardEntry {
                name: "SheepStation Setup".into(),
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
        let st = status(Ok(&bundle), MacFacts::default(), None, None, false);
        assert_eq!(st.components[1].applies, None);
    }

    #[test]
    fn host_timezone_matches_the_disc_builder() {
        // Golden SHA-256 shared with test_make_guest_tools_disc.py.
        let pst = timezone_text(Some(&HostTimezone {
            gmt_offset_seconds: -28800,
            dst: false,
            tz_name: "PST".into(),
            coordinates: None,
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
            coordinates: None,
        }));
        assert_eq!(cest, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=7200\rDST=1\rTZ_NAME=CEST\r");
        assert_eq!(
            sha256_hex(&cest),
            "c3ff2745e015bbf82c145188cf2abd3c2914c5d301df1da3f45705db3678ae38"
        );

        let berlin = timezone_text(Some(&HostTimezone {
            gmt_offset_seconds: 3600,
            dst: false,
            tz_name: "CET".into(),
            coordinates: Some((189000, 48120)),
        }));
        assert_eq!(
            berlin,
            b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=3600\rDST=0\rTZ_NAME=CET\r\
              LATITUDE_SECONDS=189000\rLONGITUDE_SECONDS=48120\r"
        );
        assert_eq!(sha256_hex(&berlin), "2a213543921a9007a34ead1cf37a985a3885fc00d99d4b25afa4d5f1dc843c6b");

        let fallback = timezone_text(None);
        assert_eq!(fallback, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=0\rDST=0\rTZ_NAME=UTC\r");
        assert_eq!(
            timezone_text(Some(&HostTimezone {
                gmt_offset_seconds: 0,
                dst: false,
                tz_name: "\r\n\u{2603} ".into(),
                coordinates: None,
            })),
            fallback
        );
        assert_eq!(
            HostInputs::default().fingerprint("host-timezone"),
            Some(sha256_hex(&fallback))
        );
    }

        #[test]
    fn zone_coordinates_match_the_disc_builder() {
        // Same table and cases as test_zone_coordinates in test_make_guest_tools_disc.py.
        let tab = "# comment\nDE\t+5230+01322\tEurope/Berlin\tmost of Germany\n\
                   US\t+404251-0740023\tAmerica/New_York\tEastern\nIN\t+2232+08822\tAsia/Kolkata\n\
                   AQ\t-720041+0023206\tAntarctica/Troll\tTroll\n\
                   XX\t+5230+0132200\tBad/Mixed\nXX\t+5260+01322\tBad/Minute\n\
                   XX\t+9001+00000\tBad/Latitude\nXX\t+0000+18001\tBad/Longitude\n\
                   XX\t5230+01322\tBad/Sign\nXX\t+52\u{0663}0+01322\tBad/Digit\nXX\tBad/Short\n";
        let zi = "# version\nZ Europe/Berlin 1 - CET\nL Asia/Kolkata Asia/Calcutta\nL Etc/UTC UTC\n";
        for (zone, expected) in [
            ("Europe/Berlin", Some((189000, 48120))),
            ("America/New_York", Some((146571, -266423))),
            ("Antarctica/Troll", Some((-259241, 9126))),
            ("Asia/Calcutta", Some((81120, 318120))),
            ("UTC", None),
            ("Etc/UTC", None),
            ("Mars/Olympus", None),
            ("", None),
            ("Bad/Mixed", None),
            ("Bad/Minute", None),
            ("Bad/Latitude", None),
            ("Bad/Longitude", None),
            ("Bad/Sign", None),
            ("Bad/Digit", None),
            ("Bad/Short", None),
        ] {
            assert_eq!(zone_coordinates(zone, tab, zi), expected, "{zone}");
        }

        let root = tempdir("zoneinfo");
        let zoneinfo = root.join("zoneinfo");
        fs::create_dir_all(&zoneinfo).unwrap();
        let link = root.join("localtime");
        assert_eq!(localtime_coordinates(&link), None); // no link
        std::os::unix::fs::symlink("zoneinfo/Europe/Berlin", &link).unwrap();
        assert_eq!(localtime_coordinates(&link), None); // no zone.tab
        fs::write(zoneinfo.join("zone.tab"), tab).unwrap();
        // No tzdata.zi is needed.
        for (target, expected) in [
            ("zoneinfo/Europe/Berlin", Some((189000, 48120))),
            ("zoneinfo//Europe/Berlin", Some((189000, 48120))),
            ("zoneinfo/./Europe/Berlin", Some((189000, 48120))),
            ("./zoneinfo/Europe//Berlin/", Some((189000, 48120))),
            ("zoneinfo/Europe/../Europe/Berlin", None),
            ("zoneinfo/", None),
            ("elsewhere/Europe/Berlin", None),
        ] {
            fs::remove_file(&link).unwrap();
            std::os::unix::fs::symlink(target, &link).unwrap();
            assert_eq!(localtime_coordinates(&link), expected, "{target}");
        }
        let _ = fs::remove_dir_all(&root);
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
        img[mdb + 0x64..mdb + 0x68].copy_from_slice(&2u32.to_be_bytes());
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
        if let Some(wizard) = &manifest.wizard {
            let mut wiz = vec![0u8; 102];
            wiz[0] = 2;
            wiz[4..8].copy_from_slice(wizard.file_type.as_bytes());
            wiz[8..12].copy_from_slice(wizard.creator.as_bytes());
            wiz[20..24].copy_from_slice(&next_id.to_be_bytes());
            next_id += 1;
            wiz[36..40].copy_from_slice(&256u32.to_be_bytes());
            records.push((2, wizard.name.clone(), wiz));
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
    fn startup_disc_verifies_immutable_boot_block_and_auto_open_mdb() {
        let root = tempdir("opt-in");
        let out = root.join("out");
        let mut json = manifest_json();
        json["disc_version"] = 21.into();
        json["wizard"] = serde_json::json!({
            "name": "SheepStation Setup", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"
        });
        let bundle = write_bundle(&root.join("b1"), &json);
        let inputs = HostInputs::default();
        let startup = ensure_startup_disc(&bundle, &out, &inputs, &HashSet::new()).unwrap();
        let manual = ensure_disc(&bundle, &out, &inputs, &HashSet::new()).unwrap();
        let mut image = fs::read(&startup.path).unwrap();
        let base = apm_hfs_base(&image).unwrap();
        let offset = base + 106;
        assert_eq!(&image[offset..offset + 16], &[0u8; 16]);
        assert_eq!(be32(&image, base + 1024 + 0x64).unwrap(), 2);
        assert_eq!(image, fs::read(&manual.path).unwrap());
        verify_unified_startup_disc(&bundle, &image).unwrap();
        // Legacy AutoStart slot, bad drFndrInfo[2], or missing wizard must fail closed.
        let mut with_autostart = image.clone();
        with_autostart[offset..offset + 16].copy_from_slice(b"\0jph\x0bStart Setup");
        assert!(verify_unified_startup_disc(&bundle, &with_autostart).is_err());
        image[base + 1024 + 0x64..base + 1024 + 0x68].copy_from_slice(&0u32.to_be_bytes());
        assert!(verify_unified_startup_disc(&bundle, &image).is_err());
        for disc in [startup, manual] {
            assert!(!holding_older_disc(Some(&disc.path.to_string_lossy()), &out, Some(&bundle)));
        }
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn check_updates_disc_validates_unified_16mib_layout_and_rejects_legacy_discs() {
        let hfs_blocks = 32704usize; // 16 MiB - 64*512
        let base = 64 * 512usize;
        let mut img = vec![0u8; 16 * 1024 * 1024];
        let total_blocks = (img.len() / 512) as u32;
        img[0..2].copy_from_slice(b"ER");
        img[2..4].copy_from_slice(&512u16.to_be_bytes());
        img[4..8].copy_from_slice(&total_blocks.to_be_bytes());
        img[512..514].copy_from_slice(b"PM");
        img[516..520].copy_from_slice(&1u32.to_be_bytes());
        img[520..524].copy_from_slice(&64u32.to_be_bytes());
        img[524..528].copy_from_slice(&(hfs_blocks as u32).to_be_bytes());
        img[512 + 48..512 + 57].copy_from_slice(b"Apple_HFS");
        let mdb = base + 1024;
        let al_bl_st = 4usize;
        img[mdb..mdb + 2].copy_from_slice(&0x4244u16.to_be_bytes());
        img[mdb + 18..mdb + 20].copy_from_slice(&((hfs_blocks - 8) as u16).to_be_bytes());
        img[mdb + 20..mdb + 24].copy_from_slice(&(AL as u32).to_be_bytes());
        img[mdb + 28..mdb + 30].copy_from_slice(&(al_bl_st as u16).to_be_bytes());
        img[mdb + 36..mdb + 49].copy_from_slice(b"\x0cSheepStation");
        img[mdb + 0x64..mdb + 0x68].copy_from_slice(&2u32.to_be_bytes());
        let cat_blocks = 8usize;
        img[mdb + 146..mdb + 150].copy_from_slice(&((cat_blocks * AL) as u32).to_be_bytes());
        img[mdb + 150..mdb + 152].copy_from_slice(&0u16.to_be_bytes());
        img[mdb + 152..mdb + 154].copy_from_slice(&(cat_blocks as u16).to_be_bytes());
        let cat = base + al_bl_st * 512;
        let folder_rec = |id: u32| {
            let mut d = vec![0u8; 70];
            d[0] = 1;
            d[6..10].copy_from_slice(&id.to_be_bytes());
            d
        };
        let file_rec = |kind: &[u8; 8], dlen: u32, rlen: u32| {
            let mut d = vec![0u8; 102];
            d[0] = 2;
            d[4..12].copy_from_slice(kind);
            d[26..30].copy_from_slice(&dlen.to_be_bytes());
            d[36..40].copy_from_slice(&rlen.to_be_bytes());
            d
        };
        let records: Vec<(u32, &str, Vec<u8>)> = vec![
            (1, "SheepStation", folder_rec(2)),
            (2, "Guest Tools Index", file_rec(b"TEXTttxt", 64, 0)),
            (2, "SheepStation Setup", file_rec(b"APPLNSGT", 128, 256)),
            (2, "OS Upgrades", folder_rec(16)),
            (16, "Install SheepStation OS", file_rec(b"APPLSS93", 128, 256)),
            (2, "Applications", folder_rec(17)),
            (17, "SheepBatchImage", file_rec(b"APPLSbI1", 128, 256)),
        ];
        img[cat + 8] = 1;
        img[cat + 14 + 10..cat + 14 + 14].copy_from_slice(&1u32.to_be_bytes());
        img[cat + 14 + 18..cat + 14 + 20].copy_from_slice(&512u16.to_be_bytes());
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
            img[node + 512 - 2 * (chunk.len() + 1)..node + 512 - 2 * chunk.len()]
                .copy_from_slice(&(off as u16).to_be_bytes());
        }
        check_updates_disc(&img).unwrap();

        let mut bad_autostart = img.clone();
        bad_autostart[base + 106] = 1;
        assert!(check_updates_disc(&bad_autostart).is_err());

        let mut bad_mdb = img.clone();
        bad_mdb[mdb + 0x64..mdb + 0x68].copy_from_slice(&0u32.to_be_bytes());
        assert!(check_updates_disc(&bad_mdb).is_err());

        let mut bad_size = img.clone();
        bad_size.push(0);
        assert!(check_updates_disc(&bad_size).is_err());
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

    /// Cross-check against the hfsutils-built unified 16 MiB SheepStation disc when it has been
    /// built (`make -C SheepShaver guest-tools-launcher`, then `make-guest-tools-disc.py
    /// --release-bundle`); the in-memory template above only mirrors the fields this writer uses.
    /// Skipped (and says so) otherwise.
    #[test]
    fn fills_the_real_hfsutils_template_when_built() {
        let dir = crate::test_support::repo_root()
            .join("SheepShaver/build/sheepstation-disc");
        let Ok(bundle) = Bundle::load(&dir) else {
            eprintln!("SKIPPED (not measured): no built SheepStation disc bundle at {}", dir.display());
            return;
        };
        let mut img = fs::read(bundle.verified_template_path().unwrap()).unwrap();
        assert_eq!(img.len(), MAX_UNIFIED_DISC_BYTES);
        let ca = fake_ca();
        fill_template(&bundle.manifest, &mut img, &HostInputs { ca_der: Some(ca), ..HostInputs::default() }).unwrap();
        verify_unified_startup_disc(&bundle, &img).unwrap();
        let hfs = HfsImage::open(&img).unwrap();
        assert_eq!(
            &img[hfs.base + 106..hfs.base + 122],
            &[0u8; 16],
            "unified disc AutoStart slot must be all zeros"
        );
        assert_eq!(
            be32(&img, hfs.base + 1024 + 0x64).unwrap(),
            2,
            "unified disc MDB drFndrInfo[2] must equal 2"
        );
        assert!(
            hfs.find_file(&img, "", "Start Setup").is_err(),
            "unified disc must not carry legacy Start Setup"
        );
        if hfs.find_file(&img, "OS Upgrades", "Install SheepStation OS").is_ok() {
            check_updates_disc(&img).unwrap();
        }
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
        let off = status(
            Ok(&bundle),
            MacFacts { sheepssl_on: false, printer_on: false, hosted_opengl_display: false },
            None,
            None,
            false,
        );
        assert!(off.available);
        assert!(!off.update_available);
        assert_eq!(off.seen_disc_version, None);
        assert!(off.updated_components.is_empty());
        assert!(!off.holding_older_disc);
        assert_eq!(off.components[0].applies, None);
        assert_eq!(off.components[1].applies, Some(false));
        assert_eq!(off.components[1].note.as_deref(), Some("Off."));
        let on = status(
            Ok(&bundle),
            MacFacts { sheepssl_on: true, printer_on: true, hosted_opengl_display: true },
            None,
            None,
            false,
        );
        assert_eq!(on.components[1].applies, Some(true));
        assert_eq!(on.components[1].note, None);

        let mut gl_m = manifest_json();
        gl_m["components"].as_array_mut().unwrap().push(serde_json::json!({
            "id": "hosted-opengl",
            "name": "Hosted OpenGL Preview",
            "version": 2,
            "description": "Opt-in SheepRazor 0.2.2 setup.",
            "folder": "Hosted OpenGL",
            "applies_when": CHECK_HOSTED_OPENGL_DISPLAY,
            "not_applicable_note": "Needs Standard Display or SheepStation Display.",
            "wizard_order": 75,
            "wizard_default": false,
            "wizard_entry": "Install Hosted OpenGL",
            "wizard_mode": "run",
            "files": [{"name": "Install Hosted OpenGL", "artifact": "install-hosted-opengl", "type": "APPL", "creator": "NSGT"}]
        }));
        let gl_bundle = fake_bundle_from(&parse(&gl_m).unwrap());
        let gl_ati = status(
            Ok(&gl_bundle),
            MacFacts { sheepssl_on: false, printer_on: false, hosted_opengl_display: false },
            None,
            None,
            false,
        );
        assert_eq!(gl_ati.components[2].applies, Some(false));
        assert_eq!(
            gl_ati.components[2].note.as_deref(),
            Some("Needs Standard Display or SheepStation Display.")
        );
        let gl_ss = status(
            Ok(&gl_bundle),
            MacFacts { sheepssl_on: false, printer_on: false, hosted_opengl_display: true },
            None,
            None,
            false,
        );
        assert_eq!(gl_ss.components[2].applies, Some(true));
        assert_eq!(gl_ss.components[2].note, None);

        // A seen disc at the same disc_version does NOT report a routine Guest Tools update
        // solely because the opt-in `hosted-opengl` component was added or bumped.
        let seen_without_gl = SeenGuestTools {
            disc_version: 2,
            components: BTreeMap::from([("alpha".into(), 1), ("beta".into(), 4)]),
        };
        let routine_st = status(Ok(&gl_bundle), MacFacts::default(), Some(&seen_without_gl), None, false);
        assert!(routine_st.updated_components.is_empty());
        assert!(!routine_st.update_available);
        assert!(!has_tools_digest_upgrade(None, Some(&seen_without_gl), None, &gl_bundle));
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
            timezone: Some(HostTimezone { gmt_offset_seconds: -28800, dst: false, tz_name: "PST".into(), coordinates: None }),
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
            timezone: Some(HostTimezone { gmt_offset_seconds: 7200, dst: true, tz_name: "CEST".into(), coordinates: None }),
        };
        let held: HashSet<PathBuf> = [d1.path.clone()].into_iter().collect();
        let d2 = ensure_disc(&tz_bundle, &out, &cest, &held).unwrap();
        assert!(d2.rebuilt);
        assert_ne!(d2.path, d1.path);
        assert!(holding_older_disc(Some(&d1.path.to_string_lossy()), &out, Some(&tz_bundle)));
        assert!(!holding_older_disc(Some(&d2.path.to_string_lossy()), &out, Some(&tz_bundle)));

        // The same offset with coordinates is a different disc, so discs made before them rebuild.
        let mut located = cest.clone();
        located.timezone.as_mut().unwrap().coordinates = Some((189000, 48120));
        let d3 = ensure_disc(&tz_bundle, &out, &located, &HashSet::new()).unwrap();
        assert!(d3.rebuilt);
        assert_ne!(d3.path, d2.path);
        assert!(!ensure_disc(&tz_bundle, &out, &located, &HashSet::new()).unwrap().rebuilt);
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn locate_bundle_dir_prefers_override_then_packaged_then_checkout_target_only() {
        let root = tempdir("locate-bundle");
        let manifest_dir = root.join("SheepStation/src-tauri");
        let checkout_bundle = root.join("SheepShaver/build/sheepstation-disc");
        fs::create_dir_all(&checkout_bundle).unwrap();
        fs::write(checkout_bundle.join(BUNDLE_RECORD), b"{}").unwrap();

        // 1. Explicit override wins even when nothing exists there.
        assert_eq!(
            locate_bundle_dir_with(Some("/custom/bundle"), None, Some(&manifest_dir), false),
            Some(PathBuf::from("/custom/bundle"))
        );

        // 2. Dev release bundle inside Cargo's target/ falls back to checkout bundle when
        //    Contents/Resources/sheepstation-disc has not been staged yet.
        let dev_app = manifest_dir.join("target/release/bundle/macos/SheepStation.app/Contents");
        let dev_exe = dev_app.join("MacOS/SheepStation");
        fs::create_dir_all(dev_exe.parent().unwrap()).unwrap();
        fs::write(&dev_exe, b"").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, Some(&dev_exe), Some(&manifest_dir), false),
            Some(manifest_dir.join("../../SheepShaver/build/sheepstation-disc"))
        );

        // 3. Packaged Contents/Resources/sheepstation-disc ALWAYS wins over the checkout fallback.
        let packaged = dev_app.join("Resources/sheepstation-disc");
        fs::create_dir_all(&packaged).unwrap();
        fs::write(packaged.join(BUNDLE_RECORD), b"{}").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, Some(&dev_exe), Some(&manifest_dir), false),
            Some(dev_exe.parent().unwrap().join("../Resources/sheepstation-disc"))
        );

        // 4. Installed / relocated release app outside target/ NEVER leaks the checkout bundle.
        let installed_exe = root.join("Applications/SheepStation.app/Contents/MacOS/SheepStation");
        fs::create_dir_all(installed_exe.parent().unwrap()).unwrap();
        fs::write(&installed_exe, b"").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, Some(&installed_exe), Some(&manifest_dir), false),
            None
        );

        // 5. Debug/test builds still fall back even when exe is outside target/.
        assert_eq!(
            locate_bundle_dir_with(None, Some(&installed_exe), Some(&manifest_dir), true),
            Some(manifest_dir.join("../../SheepShaver/build/sheepstation-disc"))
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

    #[test]
    fn tools_digest_is_deterministic_and_detects_upgrades() {
        let m10 = parse(&serde_json::json!({
            "schema": SCHEMA,
            "disc_version": 10,
            "volume_name": "Test Guest Tools",
            "components": [
                {"id": "alpha", "name": "Alpha", "version": 1, "description": "First.",
                 "folder": "Alpha Tool",
                 "files": [{"name": "Read Me", "source": "a.txt", "type": "TEXT", "creator": "ttxt"}]}
            ]
        })).unwrap();
        let b10 = fake_bundle_from(&m10);
        let d10 = b10.tools_digest();
        assert_eq!(d10.len(), 64);
        assert_eq!(d10, b10.tools_digest());

        // Golden SHA-256 over canonical JSON {"artifacts":{},"components":{"alpha":1},"disc_version":10,"schema":"sheepstation-guest-tools/1"}.
        let expected_d10 = sha256_hex(
            br#"{"artifacts":{},"components":{"alpha":1},"disc_version":10,"schema":"sheepstation-guest-tools/1"}"#,
        );
        assert_eq!(d10, expected_d10);

        // Disc bump v10 -> v11 changes digest and triggers upgrade detection.
        let mut v11_json = serde_json::json!({
            "schema": SCHEMA,
            "disc_version": 11,
            "volume_name": "Test Guest Tools",
            "components": [
                {"id": "alpha", "name": "Alpha", "version": 1, "description": "First.",
                 "folder": "Alpha Tool",
                 "files": [{"name": "Read Me", "source": "a.txt", "type": "TEXT", "creator": "ttxt"}]}
            ]
        });
        let b11 = fake_bundle_from(&parse(&v11_json).unwrap());
        let d11 = b11.tools_digest();
        assert_ne!(d10, d11);
        assert!(has_tools_digest_upgrade(Some(&d10), None, None, &b11));
        assert!(!has_tools_digest_upgrade(Some(&d11), None, None, &b11));

        // Artifact hash change within same disc_version also changes digest.
        let mut b11_art = b11.clone();
        b11_art.record.artifacts.insert("setup-guest-tools".into(), "deadbeef".into());
        assert_ne!(b11_art.tools_digest(), d11);
        assert!(has_tools_digest_upgrade(Some(&d11), None, None, &b11_art));

        // Bundle::load verifies recorded tools_digest when present and rejects tampering.
        let root = tempdir("digest-bundle");
        v11_json["disc_version"] = 11.into();
        let b_real = write_bundle(&root, &v11_json);
        let mut rec_val: serde_json::Value =
            serde_json::from_slice(&fs::read(root.join(BUNDLE_RECORD)).unwrap()).unwrap();
        rec_val["tools_digest"] = b_real.tools_digest().into();
        fs::write(root.join(BUNDLE_RECORD), serde_json::to_vec(&rec_val).unwrap()).unwrap();
        assert!(Bundle::load(&root).is_ok());

        rec_val["tools_digest"] = "0".repeat(64).into();
        fs::write(root.join(BUNDLE_RECORD), serde_json::to_vec(&rec_val).unwrap()).unwrap();
        let err = Bundle::load(&root).unwrap_err();
        assert!(err.contains("tools_digest"), "{err}");
        let _ = fs::remove_dir_all(&root);
    }

    // ---- synthetic read-only HFS / HFS+ fixtures for ATI diagnostic tests ----

    fn build_rsrc_fork(resources: &[([u8; 4], i16, &[u8])]) -> Vec<u8> {
        let mut data = Vec::new();
        let mut by_type: BTreeMap<[u8; 4], Vec<(i16, usize)>> = BTreeMap::new();
        for &(rtype, rid, body) in resources {
            let off = data.len();
            data.extend_from_slice(&(body.len() as u32).to_be_bytes());
            data.extend_from_slice(body);
            by_type.entry(rtype).or_default().push((rid, off));
        }
        let data_off = 256usize;
        let map_off = data_off + data.len();
        let n_types = by_type.len();
        let mut tlist = Vec::new();
        tlist.extend_from_slice(&((n_types as u16).wrapping_sub(1)).to_be_bytes());
        let mut ref_cursor = 2 + n_types * 8;
        let mut refs = Vec::new();
        for (rtype, entries) in &by_type {
            tlist.extend_from_slice(rtype);
            tlist.extend_from_slice(&((entries.len() as u16) - 1).to_be_bytes());
            tlist.extend_from_slice(&(ref_cursor as u16).to_be_bytes());
            for &(rid, doff) in entries {
                refs.extend_from_slice(&rid.to_be_bytes());
                refs.extend_from_slice(&0xFFFFu16.to_be_bytes());
                refs.extend_from_slice(&(doff as u32).to_be_bytes());
                refs.extend_from_slice(&0u32.to_be_bytes());
                ref_cursor += 12;
            }
        }
        tlist.extend_from_slice(&refs);
        let type_list_off = 28usize;
        let map_len = type_list_off + tlist.len();
        let mut rmap = vec![0u8; type_list_off];
        rmap[24..26].copy_from_slice(&(type_list_off as u16).to_be_bytes());
        rmap[26..28].copy_from_slice(&(map_len as u16).to_be_bytes());
        rmap.extend_from_slice(&tlist);

        let mut fork = vec![0u8; data_off];
        fork[0..4].copy_from_slice(&(data_off as u32).to_be_bytes());
        fork[4..8].copy_from_slice(&(map_off as u32).to_be_bytes());
        fork[8..12].copy_from_slice(&(data.len() as u32).to_be_bytes());
        fork[12..16].copy_from_slice(&(rmap.len() as u32).to_be_bytes());
        fork.extend_from_slice(&data);
        fork.extend_from_slice(&rmap);
        fork
    }

    #[test]
    fn resource_fork_rejects_references_exceeding_the_data_area() {
        let body = vec![0xAAu8; 1024];
        let mut fork = build_rsrc_fork(&[(*b"DATA", 1, &body), (*b"DATA", 2, &[])]);
        assert_eq!(parse_resource_fork(&fork).unwrap().len(), 2);
        // Point the second reference at the first body, so the map asks for twice the
        // bytes the data area holds.
        let map_off = u32::from_be_bytes(fork[4..8].try_into().unwrap()) as usize;
        let second_ref = map_off + 28 + 2 + 8 + 12;
        fork[second_ref + 4..second_ref + 8].copy_from_slice(&0u32.to_be_bytes());
        let err = parse_resource_fork(&fork).unwrap_err();
        assert!(err.contains("more body bytes"), "{err}");
    }

    #[test]
    fn resource_fork_rejects_two_references_to_one_empty_body() {
        let mut fork = build_rsrc_fork(&[(*b"DATA", 1, &[]), (*b"DATA", 2, &[])]);
        assert_eq!(parse_resource_fork(&fork).unwrap().len(), 2);
        // Shrink the data area to one empty body (a bare length word) and point the second
        // reference at it too: that word is then claimed twice.
        let map_off = u32::from_be_bytes(fork[4..8].try_into().unwrap()) as usize;
        let second_ref = map_off + 28 + 2 + 8 + 12;
        fork[second_ref + 4..second_ref + 8].copy_from_slice(&0u32.to_be_bytes());
        fork[8..12].copy_from_slice(&4u32.to_be_bytes());
        assert!(parse_resource_fork(&fork).is_err());
    }

    #[test]
    fn resource_fork_rejects_types_sharing_one_reference_list() {
        let mut fork = build_rsrc_fork(&[(*b"AAAA", 1, &[]), (*b"BBBB", 1, &[])]);
        assert_eq!(parse_resource_fork(&fork).unwrap().len(), 2);
        // Make the second type entry name the first type's reference list.
        let map_off = u32::from_be_bytes(fork[4..8].try_into().unwrap()) as usize;
        let tlist = map_off + 28;
        let first_ref_off = [fork[tlist + 2 + 6], fork[tlist + 2 + 7]];
        fork[tlist + 2 + 8 + 6..tlist + 2 + 8 + 8].copy_from_slice(&first_ref_off);
        let err = parse_resource_fork(&fork).unwrap_err();
        assert!(err.contains("share"), "{err}");
    }

    fn build_vers_body(major_bcd: u8, minor_bug: u8, short_ver: &str, long_ver: &str) -> Vec<u8> {
        let mut b = vec![major_bcd, minor_bug, 0x80, 0x00, 0x00, 0x00];
        b.push(short_ver.len() as u8);
        b.extend_from_slice(short_ver.as_bytes());
        b.push(long_ver.len() as u8);
        b.extend_from_slice(long_ver.as_bytes());
        b
    }

    fn build_fld_hash_body(entries: &[(&[u8; 4], &[u8])]) -> Vec<u8> {
        let mut out = Vec::new();
        for &(ftype, name) in entries {
            out.extend_from_slice(ftype);
            out.extend_from_slice(&0u16.to_be_bytes());
            out.extend_from_slice(&(name.len() as u16).to_be_bytes());
            out.extend_from_slice(name);
            if out.len() % 2 == 1 {
                out.push(0);
            }
        }
        out
    }

    fn build_classic_sys_disk(
        ext_name: &[u8],
        ext_dis_name: &[u8],
        ati_in_disabled: Option<&[u8]>,
        ati_in_active: Option<&[u8]>,
        script_code: u16,
    ) -> Vec<u8> {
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
        img[mdb..mdb + 2].copy_from_slice(&0x4244u16.to_be_bytes());
        img[mdb + 18..mdb + 20].copy_from_slice(&((hfs_blocks - 8) as u16).to_be_bytes());
        img[mdb + 20..mdb + 24].copy_from_slice(&(AL as u32).to_be_bytes());
        img[mdb + 28..mdb + 30].copy_from_slice(&(al_bl_st as u16).to_be_bytes());
        img[mdb + 92..mdb + 96].copy_from_slice(&16u32.to_be_bytes()); // blessed System Folder

        let cat_blocks = 12usize;
        img[mdb + 146..mdb + 150].copy_from_slice(&((cat_blocks * AL) as u32).to_be_bytes());
        img[mdb + 150..mdb + 152].copy_from_slice(&0u16.to_be_bytes());
        img[mdb + 152..mdb + 154].copy_from_slice(&(cat_blocks as u16).to_be_bytes());

        let alloc = |b: usize| base + al_bl_st * 512 + b * AL;
        let mut next_block = cat_blocks;
        let mut write_fork = |img: &mut Vec<u8>, bytes: &[u8]| -> (u16, u16) {
            if bytes.is_empty() {
                return (0, 0);
            }
            let blocks = bytes.len().div_ceil(AL);
            let start = next_block;
            next_block += blocks;
            img[alloc(start)..alloc(start) + bytes.len()].copy_from_slice(bytes);
            (start as u16, blocks as u16)
        };

        let folder_rec = |id: u32| {
            let mut d = vec![0u8; 70];
            d[0] = 1;
            d[6..10].copy_from_slice(&id.to_be_bytes());
            d
        };
        let file_rec = |cnid: u32, ft: &[u8; 4], cr: &[u8; 4], rlen: usize, rext: (u16, u16)| {
            let mut d = vec![0u8; 102];
            d[0] = 2;
            d[4..8].copy_from_slice(ft);
            d[8..12].copy_from_slice(cr);
            d[20..24].copy_from_slice(&cnid.to_be_bytes());
            d[36..40].copy_from_slice(&(rlen as u32).to_be_bytes());
            d[86..88].copy_from_slice(&rext.0.to_be_bytes());
            d[88..90].copy_from_slice(&rext.1.to_be_bytes());
            d
        };

        let fld_body = build_fld_hash_body(&[(b"extn", ext_name), (b"extD", ext_dis_name)]);
        let itlc_body = script_code.to_be_bytes();
        let sys_rsrc = build_rsrc_fork(&[(*b"itlc", 0, &itlc_body), (*b"fld#", 0, &fld_body)]);
        let sys_rext = write_fork(&mut img, &sys_rsrc);

        let mut records: Vec<(u32, Vec<u8>, Vec<u8>)> = vec![
            (1, b"Disk".to_vec(), folder_rec(2)),
            (2, b"System Folder".to_vec(), folder_rec(16)),
            (16, b"System".to_vec(), file_rec(17, b"zsys", b"MACS", sys_rsrc.len(), sys_rext)),
            (16, ext_name.to_vec(), folder_rec(18)),
            (16, ext_dis_name.to_vec(), folder_rec(19)),
        ];
        if let Some(vers_body) = ati_in_active {
            let rf = build_rsrc_fork(&[(*b"vers", 1, vers_body)]);
            let rext = write_fork(&mut img, &rf);
            records.push((18, b"ATI Graphics Accelerator".to_vec(), file_rec(20, b"INIT", b"ATI ", rf.len(), rext)));
        }
        if let Some(vers_body) = ati_in_disabled {
            let rf = build_rsrc_fork(&[(*b"vers", 1, vers_body)]);
            let rext = write_fork(&mut img, &rf);
            records.push((19, b"ATI Graphics Accelerator".to_vec(), file_rec(21, b"INIT", b"ATI ", rf.len(), rext)));
        }

        let cat = alloc(0);
        img[cat + 8] = 1;
        img[cat + 14 + 10..cat + 14 + 14].copy_from_slice(&1u32.to_be_bytes());
        img[cat + 14 + 14..cat + 14 + 18].copy_from_slice(&(records.chunks(2).len() as u32).to_be_bytes());
        img[cat + 14 + 18..cat + 14 + 20].copy_from_slice(&512u16.to_be_bytes());
        let chunks: Vec<_> = records.chunks(2).collect();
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
                rec.extend(name);
                if rec.len() % 2 == 1 {
                    rec.push(0);
                }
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

    #[test]
    fn hosted_opengl_rejects_wrong_partition_and_truncated_disk() {
        let mut bytes = vec![0; 4096];
        bytes[..2].copy_from_slice(b"ER");
        bytes[512..514].copy_from_slice(b"PM");
        bytes[516..520].copy_from_slice(&1u32.to_be_bytes());
        bytes[520..524].copy_from_slice(&4u32.to_be_bytes());
        bytes[524..528].copy_from_slice(&8u32.to_be_bytes());
        bytes[560..569].copy_from_slice(b"Apple_HFS");
        assert!(open_gl_startup_reader(&mut std::io::Cursor::new(&bytes), 2)
            .unwrap_err().contains("selected startup partition"));
        assert!(open_gl_startup_reader(&mut std::io::Cursor::new(&bytes), 1)
            .unwrap_err().contains("exceeds the disk image"));
    }

    #[test]
    fn hosted_opengl_uses_the_classic_blessing_on_a_dual_boot_volume() {
        let mut bytes = vec![0; 8 * 512];
        bytes[..2].copy_from_slice(b"ER");
        bytes[512..514].copy_from_slice(b"PM");
        bytes[516..520].copy_from_slice(&1u32.to_be_bytes());
        bytes[520..524].copy_from_slice(&2u32.to_be_bytes());
        bytes[524..528].copy_from_slice(&6u32.to_be_bytes());
        bytes[560..569].copy_from_slice(b"Apple_HFS");
        let header = &mut bytes[2048..2560];
        header[..2].copy_from_slice(b"H+");
        header[40..44].copy_from_slice(&512u32.to_be_bytes());
        header[44..48].copy_from_slice(&6u32.to_be_bytes());
        header[80..84].copy_from_slice(&24u32.to_be_bytes());
        header[92..96].copy_from_slice(&16u32.to_be_bytes());
        header[272..280].copy_from_slice(&1024u64.to_be_bytes());
        header[284..288].copy_from_slice(&2u32.to_be_bytes());
        header[288..292].copy_from_slice(&3u32.to_be_bytes());
        header[292..296].copy_from_slice(&2u32.to_be_bytes());
        let catalog = &mut bytes[2560..3584];
        catalog[24..28].copy_from_slice(&1u32.to_be_bytes());
        catalog[28..32].copy_from_slice(&1u32.to_be_bytes());
        catalog[32..34].copy_from_slice(&512u16.to_be_bytes());
        let leaf = &mut catalog[512..];
        leaf[8] = 0xff;
        leaf[10..12].copy_from_slice(&1u16.to_be_bytes());
        let record = &mut leaf[14..270];
        record[..2].copy_from_slice(&6u16.to_be_bytes());
        record[2..6].copy_from_slice(&16u32.to_be_bytes());
        record[8..10].copy_from_slice(&2u16.to_be_bytes());
        record[56..64].copy_from_slice(b"zsysMACS");
        leaf[510..512].copy_from_slice(&14u16.to_be_bytes());
        leaf[508..510].copy_from_slice(&270u16.to_be_bytes());

        // The classic System file is reached even when another startup folder is selected.
        assert!(open_gl_startup_reader(&mut std::io::Cursor::new(&bytes), 1)
            .unwrap_err().contains("needs an Extensions folder"));
        bytes[2048 + 92..2048 + 96].fill(0);
        assert!(open_gl_startup_reader(&mut std::io::Cursor::new(&bytes), 1)
            .unwrap_err().contains("no blessed Mac OS System Folder"));
    }

    #[test]
    fn hosted_opengl_classic_backup_needs_both_intact_fork_structures() {
        let mut pef = vec![0; 72];
        pef[..12].copy_from_slice(b"Joy!peffpwpc");
        pef[12..16].copy_from_slice(&1u32.to_be_bytes());
        pef[32..34].copy_from_slice(&1u16.to_be_bytes());
        pef[56..60].copy_from_slice(&4u32.to_be_bytes());
        pef[60..64].copy_from_slice(&68u32.to_be_bytes());
        let empty = build_rsrc_fork(&[(*b"cfrg", 0, &[0; 76])]);
        assert!(!is_classic_opengl_library(&pef, &empty));
        let mut fragments = vec![0; 76];
        fragments[28..32].copy_from_slice(&1u32.to_be_bytes());
        let resource = build_rsrc_fork(&[(*b"cfrg", 0, &fragments)]);
        assert!(is_classic_opengl_library(&pef, &resource));
        assert!(!is_classic_opengl_library(&pef[..71], &resource));
        assert!(!is_classic_opengl_library(&pef, &[]));
    }

    #[test]
    fn inspect_ati_extension_detects_active_disabled_missing_and_localized_folders() {
        let vers565 = build_vers_body(0x05, 0x65, "5.6.5", "ATI Graphics Accelerator 5.6.5");
        let active_img = build_classic_sys_disk(b"Extensions", b"Extensions (Disabled)", None, Some(&vers565), 0);
        let active = inspect_ati_extension_bytes(&active_img);
        assert_eq!(active.status, AtiExtensionState::Ok);
        assert_eq!(active.version.as_deref(), Some("5.6.5"));
        assert_eq!(active.vers.as_ref().map(|v| (v.major, v.minor, v.bug)), Some((5, 6, 5)));
        assert_eq!(active.location.as_deref(), Some("System Folder/Extensions/ATI Graphics Accelerator"));

        // Localized French folder names via 'fld#' / 'itlc' (no hardcoded English string!).
        let fr_ext = b"Extensions";
        let fr_dis = b"Extensions (d\x8esactiv\x8ees)";
        let vers558 = build_vers_body(0x05, 0x58, "5.5.8", "5.5.8");
        let disabled_img = build_classic_sys_disk(fr_ext, fr_dis, Some(&vers558), None, 0);
        let disabled = inspect_ati_extension_bytes(&disabled_img);
        assert_eq!(disabled.status, AtiExtensionState::Disabled);
        assert_eq!(disabled.version.as_deref(), Some("5.5.8"));
        assert!(disabled.location.as_deref().unwrap().contains("ATI Graphics Accelerator"));
        assert!(disabled.location.as_deref().unwrap().contains("désactivées"));

        // Missing ATI extension in active and disabled folders.
        let missing_img = build_classic_sys_disk(b"Extensions", b"Extensions (Disabled)", None, None, 0);
        let missing = inspect_ati_extension_bytes(&missing_img);
        assert_eq!(missing.status, AtiExtensionState::Missing);

        // UDIF .dmg and non-system disks fail closed cleanly.
        let mut dmg = vec![0u8; 2048];
        dmg[2048 - 512..2048 - 508].copy_from_slice(b"koly");
        assert_eq!(inspect_ati_extension_bytes(&dmg).status, AtiExtensionState::NotSystemDisk);
        assert_eq!(inspect_ati_extension_bytes(&[0u8; 512]).status, AtiExtensionState::NotSystemDisk);

        // File-path entry point exercises std::fs::File read-only inspection.
        let root = tempdir("ati-inspect");
        let disk_path = root.join("system.dsk");
        fs::write(&disk_path, &disabled_img).unwrap();
        let file_report = inspect_ati_extension(&disk_path);
        assert_eq!(file_report.status, AtiExtensionState::Disabled);
        assert_eq!(file_report.version.as_deref(), Some("5.5.8"));
        assert_eq!(
            inspect_ati_extension(&root.join("missing.dsk")).status,
            AtiExtensionState::Unreadable
        );
        let _ = fs::remove_dir_all(&root);

        // Crafted overflowing HFS+ extent counts/sizes fail closed without panic.
        let oob_fork = HfsPlusFork {
            logical_size: 4096,
            total_blocks: 16,
            extents: vec![(u32::MAX, 2)],
        };
        let mut zeros = std::io::Cursor::new(vec![0u8; 4096]);
        assert!(read_hfsplus_fork(&mut zeros, 0, 512, 16, &oob_fork, 8192).is_err());
        let overflow_fork = HfsPlusFork {
            logical_size: 4096,
            total_blocks: u32::MAX,
            extents: vec![(0, u32::MAX - 1)],
        };
        let mut overflow_map = HashMap::new();
        overflow_map.insert((10, 0, u32::MAX - 1), vec![(0, 2)]);
        assert!(resolve_hfsplus_fork(&overflow_fork, 10, 0, &overflow_map).is_err());
        let mut empty_map = HashMap::new();
        empty_map.insert((10, 0, u32::MAX - 1), vec![(0, 0)]);
        assert!(resolve_hfsplus_fork(&overflow_fork, 10, 0, &empty_map).is_err());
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
