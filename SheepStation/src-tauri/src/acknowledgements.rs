//! Third-Party Acknowledgements loader for `Help -> Third-Party Acknowledgements...` (#2).
//!
//! Reads the packaged `Contents/Resources/Licenses/{NewSheep/COPYRIGHT,README.txt,third-party.json}` written by
//! `SheepStation/tools/package-release.py` (`install_app_dependency_notices`), and falls back
//! cleanly when running an unpackaged development build where `Resources/Licenses` does not exist.

use serde::{Deserialize, Serialize};
use std::io::Read;
use std::path::{Path, PathBuf};
use tauri::Manager;

const MAX_NOTICE_BYTES: usize = 4 * 1024 * 1024;
const FALLBACK_MESSAGE: &str = "Third-party licence notices are packaged into Contents/Resources/Licenses in release builds of SheepStation. In development builds, see COPYING, COPYRIGHT, and SheepStation/DEVELOPMENT.md in the source repository.";

#[derive(Debug, Clone, Deserialize)]
struct RawThirdPartyPackage {
    name: String,
    version: String,
    #[serde(default)]
    licence: Option<String>,
    #[serde(default)]
    dir: Option<String>,
    #[serde(default)]
    files: Vec<String>,
    #[serde(default, rename = "override")]
    override_licence: Option<String>,
}

#[derive(Debug, Clone, Deserialize)]
struct RawThirdPartyManifest {
    #[serde(default)]
    schema: Option<u32>,
    #[serde(default)]
    cargo_target: Option<String>,
    #[serde(default)]
    cargo: Vec<RawThirdPartyPackage>,
    #[serde(default)]
    npm: Vec<RawThirdPartyPackage>,
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct ThirdPartyPackage {
    pub name: String,
    pub version: String,
    pub licence: Option<String>,
    pub dir: Option<String>,
    pub files: Vec<String>,
    pub override_licence: Option<String>,
}

impl From<RawThirdPartyPackage> for ThirdPartyPackage {
    fn from(raw: RawThirdPartyPackage) -> Self {
        Self {
            name: raw.name,
            version: raw.version,
            licence: raw.licence,
            dir: raw.dir,
            files: raw.files,
            override_licence: raw.override_licence,
        }
    }
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct ThirdPartyManifest {
    pub schema: Option<u32>,
    pub cargo_target: Option<String>,
    pub cargo: Vec<ThirdPartyPackage>,
    pub npm: Vec<ThirdPartyPackage>,
}

impl From<RawThirdPartyManifest> for ThirdPartyManifest {
    fn from(raw: RawThirdPartyManifest) -> Self {
        Self {
            schema: raw.schema,
            cargo_target: raw.cargo_target,
            cargo: raw.cargo.into_iter().map(Into::into).collect(),
            npm: raw.npm.into_iter().map(Into::into).collect(),
        }
    }
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct ThirdPartyAcknowledgements {
    pub packaged: bool,
    pub copyright: Option<String>,
    pub readme: Option<String>,
    pub manifest: Option<ThirdPartyManifest>,
    pub warnings: Vec<String>,
    pub fallback_message: Option<String>,
}

/// Locate `Contents/Resources/Licenses` from Tauri's `resource_dir` first, falling back to
/// `<exe_dir>/../Resources/Licenses` for direct bundle invocations.
/// Prefer a directory that actually holds `README.txt` or `third-party.json` so an empty
/// placeholder directory does not shadow a populated bundle copy.
pub fn find_licenses_dir(resource_dir: Option<&Path>, exe_path: Option<&Path>) -> Option<PathBuf> {
    let mut candidates = Vec::new();
    if let Some(dir) = resource_dir {
        candidates.push(dir.join("Licenses"));
    }
    if let Some(contents_dir) = exe_path.and_then(|p| p.parent()).and_then(|d| d.parent()) {
        candidates.push(contents_dir.join("Resources/Licenses"));
    }
    if let Some(populated) = candidates.iter().find(|p| {
        p.is_dir() && (p.join("README.txt").is_file() || p.join("third-party.json").is_file())
    }) {
        return Some(populated.clone());
    }
    candidates.into_iter().find(|p| p.is_dir())
}

fn read_bounded_file(path: &Path, limit: usize) -> std::io::Result<(Vec<u8>, bool)> {
    let file = std::fs::File::open(path)?;
    let mut buf = Vec::new();
    let mut handle = file.take((limit as u64).saturating_add(1));
    handle.read_to_end(&mut buf)?;
    let truncated = buf.len() > limit;
    if truncated {
        buf.truncate(limit);
    }
    Ok((buf, truncated))
}

/// Read one optional notice as text. A missing file is `None`; a read error or truncation warns.
fn read_notice_text(path: &Path, max_bytes: usize, warnings: &mut Vec<String>) -> Option<String> {
    if !path.is_file() {
        return None;
    }
    match read_bounded_file(path, max_bytes) {
        Ok((bytes, truncated)) => {
            if truncated {
                warnings.push(format!(
                    "Truncated {} to {} bytes for display.",
                    path.display(),
                    max_bytes
                ));
            }
            Some(String::from_utf8_lossy(&bytes).into_owned())
        }
        Err(err) => {
            warnings.push(format!("Could not read {}: {}", path.display(), err));
            None
        }
    }
}

pub fn load_third_party_acknowledgements_from_dir(
    licenses_dir: Option<&Path>,
) -> ThirdPartyAcknowledgements {
    load_third_party_acknowledgements_from_dir_with_limit(licenses_dir, MAX_NOTICE_BYTES)
}

pub fn load_third_party_acknowledgements_from_dir_with_limit(
    licenses_dir: Option<&Path>,
    max_bytes: usize,
) -> ThirdPartyAcknowledgements {
    let Some(dir) = licenses_dir.filter(|p| p.is_dir()) else {
        return ThirdPartyAcknowledgements {
            packaged: false,
            copyright: None,
            readme: None,
            manifest: None,
            warnings: Vec::new(),
            fallback_message: Some(FALLBACK_MESSAGE.to_string()),
        };
    };

    let mut warnings = Vec::new();

    // People first: COPYRIGHT names whose code SheepStation adapted. The packager stages it here
    // (`package-release.py`, `stage_licences`); an older bundle without it still loads.
    let copyright = read_notice_text(&dir.join("NewSheep/COPYRIGHT"), max_bytes, &mut warnings);
    let readme = read_notice_text(&dir.join("README.txt"), max_bytes, &mut warnings);

    let manifest_path = dir.join("third-party.json");
    let manifest = if manifest_path.is_file() {
        match read_bounded_file(&manifest_path, max_bytes) {
            Ok((bytes, true)) => {
                let _ = bytes;
                warnings.push(format!(
                    "Skipped {}: exceeds {} byte limit.",
                    manifest_path.display(),
                    max_bytes
                ));
                None
            }
            Ok((bytes, false)) => match serde_json::from_slice::<RawThirdPartyManifest>(&bytes) {
                Ok(parsed) => Some(parsed.into()),
                Err(err) => {
                    warnings.push(format!(
                        "Could not parse {}: {}",
                        manifest_path.display(),
                        err
                    ));
                    None
                }
            },
            Err(err) => {
                warnings.push(format!(
                    "Could not read {}: {}",
                    manifest_path.display(),
                    err
                ));
                None
            }
        }
    } else {
        None
    };

    let packaged = copyright.is_some() || readme.is_some() || manifest.is_some();
    let fallback_message = if packaged {
        None
    } else {
        Some(FALLBACK_MESSAGE.to_string())
    };

    ThirdPartyAcknowledgements {
        packaged,
        copyright,
        readme,
        manifest,
        warnings,
        fallback_message,
    }
}

#[tauri::command]
pub fn get_third_party_acknowledgements(app: tauri::AppHandle) -> ThirdPartyAcknowledgements {
    let resource_dir = app.path().resource_dir().ok();
    let exe_path = std::env::current_exe().ok();
    let licenses_dir = find_licenses_dir(resource_dir.as_deref(), exe_path.as_deref());
    load_third_party_acknowledgements_from_dir(licenses_dir.as_deref())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};

    static NEXT_TEMP: AtomicU64 = AtomicU64::new(0);

    struct TempDir {
        path: PathBuf,
    }

    impl TempDir {
        fn new(label: &str) -> Self {
            let stamp = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default()
                .as_nanos();
            let path = std::env::temp_dir().join(format!(
                "sheepstation-ack-{label}-{}-{stamp}-{}",
                std::process::id(),
                NEXT_TEMP.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::create_dir_all(&path).unwrap();
            Self { path }
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.path);
        }
    }

    #[test]
    fn packaged_notices_parse_readme_and_third_party_json() {
        let dir = TempDir::new("packaged");
        std::fs::write(
            dir.path.join("README.txt"),
            "SheepStation bundled third-party notices\n",
        )
        .unwrap();
        std::fs::write(
            dir.path.join("third-party.json"),
            r##"{
  "schema": 1,
  "issue": "#2549",
  "cargo_target": "aarch64-apple-darwin",
  "cargo": [
    {
      "name": "serde",
      "version": "1.0.228",
      "licence": "MIT OR Apache-2.0",
      "dir": "rust/serde-1.0.228",
      "files": ["LICENSE-MIT", "LICENSE-APACHE"],
      "override": null
    }
  ],
  "npm": [
    {
      "name": "html2canvas",
      "version": "1.4.1",
      "licence": "MIT",
      "dir": "npm/html2canvas-1.4.1",
      "files": ["LICENSE"],
      "override": "MIT"
    }
  ],
  "npm_not_bundled": []
}"##,
        )
        .unwrap();

        let result = load_third_party_acknowledgements_from_dir(Some(&dir.path));
        assert!(result.packaged);
        assert_eq!(result.fallback_message, None);
        assert!(result.warnings.is_empty());
        assert_eq!(
            result.readme.as_deref(),
            Some("SheepStation bundled third-party notices\n")
        );

        let manifest = result.manifest.expect("manifest should parse");
        assert_eq!(manifest.schema, Some(1));
        assert_eq!(manifest.cargo_target.as_deref(), Some("aarch64-apple-darwin"));
        assert_eq!(manifest.cargo.len(), 1);
        assert_eq!(manifest.cargo[0].name, "serde");
        assert_eq!(manifest.cargo[0].override_licence, None);
        assert_eq!(manifest.npm.len(), 1);
        assert_eq!(manifest.npm[0].name, "html2canvas");
        assert_eq!(manifest.npm[0].override_licence.as_deref(), Some("MIT"));
    }

    #[test]
    fn copyright_loads_with_accented_names_and_is_optional() {
        let dir = TempDir::new("copyright");
        std::fs::write(dir.path.join("README.txt"), "Bundled notices").unwrap();
        let without = load_third_party_acknowledgements_from_dir(Some(&dir.path));
        assert_eq!(without.copyright, None);
        assert!(without.warnings.is_empty());

        std::fs::create_dir(dir.path.join("NewSheep")).unwrap();
        std::fs::write(dir.path.join("NewSheep/COPYRIGHT"), "Jesús A. Álvarez\n").unwrap();
        let with = load_third_party_acknowledgements_from_dir(Some(&dir.path));
        assert!(with.packaged);
        assert_eq!(with.copyright.as_deref(), Some("Jesús A. Álvarez\n"));
        assert_eq!(with.readme.as_deref(), Some("Bundled notices"));
        assert!(with.warnings.is_empty());
    }

    #[test]
    fn missing_or_empty_resources_dir_returns_dev_fallback() {
        let missing = load_third_party_acknowledgements_from_dir(None);
        assert!(!missing.packaged);
        assert_eq!(missing.readme, None);
        assert_eq!(missing.manifest, None);
        assert!(missing.warnings.is_empty());
        let fallback = missing.fallback_message.as_deref().unwrap();
        assert!(fallback.contains("Contents/Resources/Licenses"));
        assert!(fallback.contains("COPYING"));

        let empty = TempDir::new("empty");
        let empty_res = load_third_party_acknowledgements_from_dir(Some(&empty.path));
        assert!(!empty_res.packaged);
        assert!(empty_res.fallback_message.is_some());
        assert!(empty_res.warnings.is_empty());
    }

    #[test]
    fn malformed_manifest_keeps_readme_and_records_warning() {
        let dir = TempDir::new("malformed");
        std::fs::write(dir.path.join("README.txt"), "Bundled notices").unwrap();
        std::fs::write(dir.path.join("third-party.json"), "{not-valid-json").unwrap();

        let result = load_third_party_acknowledgements_from_dir(Some(&dir.path));
        assert!(result.packaged);
        assert_eq!(result.readme.as_deref(), Some("Bundled notices"));
        assert_eq!(result.manifest, None);
        assert_eq!(result.fallback_message, None);
        assert_eq!(result.warnings.len(), 1);
        assert!(result.warnings[0].contains("Could not parse"));
    }

    #[test]
    fn find_licenses_dir_prefers_resource_dir_then_bundle_fallback() {
        let root = TempDir::new("locate");
        let res_dir = root.path.join("res");
        let res_licenses = res_dir.join("Licenses");
        let app_macos = root.path.join("App.app/Contents/MacOS");
        let app_licenses = root.path.join("App.app/Contents/Resources/Licenses");
        std::fs::create_dir_all(&app_macos).unwrap();
        std::fs::create_dir_all(&app_licenses).unwrap();
        let exe_path = app_macos.join("SheepStation");

        // Before res/Licenses exists, falls back to ../Resources/Licenses.
        assert_eq!(
            find_licenses_dir(Some(&res_dir), Some(&exe_path)).as_deref(),
            Some(app_licenses.as_path())
        );

        // Once resource_dir/Licenses exists, it wins if neither has notices.
        std::fs::create_dir_all(&res_licenses).unwrap();
        assert_eq!(
            find_licenses_dir(Some(&res_dir), Some(&exe_path)).as_deref(),
            Some(res_licenses.as_path())
        );
    }

    #[test]
    fn find_licenses_dir_skips_empty_resource_dir_for_populated_bundle_fallback() {
        let root = TempDir::new("empty-res");
        let res_dir = root.path.join("res");
        let empty_res_licenses = res_dir.join("Licenses");
        let exe_path = root.path.join("Contents/MacOS/SheepStation");
        let bundle_licenses = root.path.join("Contents/Resources/Licenses");
        std::fs::create_dir_all(&empty_res_licenses).unwrap();
        std::fs::create_dir_all(&bundle_licenses).unwrap();
        std::fs::write(bundle_licenses.join("README.txt"), "Populated\n").unwrap();

        assert_eq!(
            find_licenses_dir(Some(&res_dir), Some(&exe_path)).as_deref(),
            Some(bundle_licenses.as_path())
        );
    }

    #[test]
    fn readme_with_non_utf8_latin1_bytes_loads_lossily() {
        let dir = TempDir::new("latin1");
        // Latin-1 copyright byte fails strict std::fs::read_to_string; lossy decoding keeps notices readable.
        std::fs::write(dir.path.join("README.txt"), b"Copyright \xa9 Author").unwrap();

        let ack = load_third_party_acknowledgements_from_dir(Some(&dir.path));
        assert!(ack.packaged);
        assert!(ack.warnings.is_empty());
        assert_eq!(
            ack.readme.as_deref(),
            Some("Copyright \u{FFFD} Author")
        );
    }

    #[test]
    fn oversize_readme_is_bounded_and_records_warning() {
        let dir = TempDir::new("oversize");
        std::fs::write(dir.path.join("README.txt"), b"0123456789abcdef").unwrap();

        let ack = load_third_party_acknowledgements_from_dir_with_limit(Some(&dir.path), 8);
        assert!(ack.packaged);
        assert_eq!(ack.readme.as_deref(), Some("01234567"));
        assert_eq!(ack.warnings.len(), 1);
        assert!(ack.warnings[0].contains("Truncated"));
    }
}
