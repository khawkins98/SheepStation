//! Upstream SheepShaver `.sheepvm` package bundle import.
//!
//! An upstream `.sheepvm` bundle on macOS is a directory (`LSTypeIsPackage: true`)
//! containing a `prefs` text file and optionally disk images, ROMs, and legacy
//! `nvram`. Opening or dropping a `.sheepvm` bundle routes to this import /
//! convert-to-profile flow (never JSON pointer lookup or raw disk staging, and
//! never auto-booting), preserving foreign-bundle, in-use, quarantine, and
//! media/HFS safety checks.
//!
//! Credits:
//! - Em Adespoton (`adespoton`, `dadanobel/ptolemy#14`): macOS document/bundle
//!   open routing without auto-booting.
//! - Christian Bauer (Frodo 4.5 / SheepShaver): `.sheepvm` bundle and `prefs`
//!   file format precedent.

use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs;
use std::path::{Component, Path, PathBuf};

const ARCHIVE_EXTENSIONS: &[&str] = &[
    "zip", "sit", "sitx", "hqx", "bin", "7z", "rar", "tar", "gz", "bz2", "xz", "tgz", "tbz2",
];

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct SheepvmInspectResult {
    pub path: String,
    pub suggested_name: String,
    pub already_in_library: bool,
    pub existing_id: Option<String>,
    pub existing_name: Option<String>,
    pub machine_target: String,
    pub quarantined: bool,
    pub quarantine_warning: Option<String>,
    pub in_bundle_files: Vec<String>,
    pub external_files: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SheepvmImportResult {
    pub already_in_library: bool,
    pub profile: crate::vm::VmProfile,
    pub quarantined: bool,
    pub copied_files: usize,
}

fn has_sheepvm_extension(path: &Path) -> bool {
    path.extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("sheepvm"))
}

fn suggested_name_from_bundle(path: &Path) -> String {
    let stem = path
        .file_stem()
        .and_then(|s| s.to_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .unwrap_or("Imported Mac");
    format!("Imported: {stem}")
}

fn resolve_bundle_reference(bundle_dir: &Path, raw: &str) -> Result<Option<(PathBuf, bool)>, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed.starts_with("@asset:") {
        return Ok(None);
    }
    let candidate = Path::new(trimmed);
    if candidate.is_absolute() {
        let canonical_bundle = bundle_dir
            .canonicalize()
            .map_err(|e| format!("Could not resolve bundle {}: {}", bundle_dir.display(), e))?;
        let inside = candidate
            .canonicalize()
            .ok()
            .is_some_and(|resolved| resolved.starts_with(&canonical_bundle))
            || candidate.starts_with(bundle_dir);
        return Ok(Some((candidate.to_path_buf(), inside)));
    }
    // Relative reference inside the `.sheepvm` package bundle: refuse `..` traversal.
    for comp in candidate.components() {
        match comp {
            Component::CurDir | Component::Normal(_) => {}
            Component::ParentDir | Component::RootDir | Component::Prefix(_) => {
                return Err(format!(
                    "Refusing unsafe relative path {:?} in .sheepvm prefs.",
                    trimmed
                ));
            }
        }
    }
    Ok(Some((bundle_dir.join(candidate), true)))
}

fn ensure_no_symlink_escape(bundle_dir: &Path, target: &Path) -> Result<(), String> {
    let meta = fs::symlink_metadata(target)
        .map_err(|e| format!("Missing or unreadable bundle file {}: {}", target.display(), e))?;
    if meta.file_type().is_symlink() {
        return Err(format!(
            "Refusing symlink inside .sheepvm bundle: {}",
            target.display()
        ));
    }
    let canonical_bundle = bundle_dir
        .canonicalize()
        .map_err(|e| format!("Could not resolve bundle {}: {}", bundle_dir.display(), e))?;
    let canonical_target = target
        .canonicalize()
        .map_err(|e| format!("Could not resolve {}: {}", target.display(), e))?;
    if !canonical_target.starts_with(&canonical_bundle) {
        return Err(format!(
            "Bundle reference {} escapes the .sheepvm folder.",
            target.display()
        ));
    }
    Ok(())
}

fn validate_media_reference(path: &Path, is_disk_or_cd: bool, inside_bundle: bool) -> Result<(), String> {
    if let Some(ext) = path.extension().and_then(|e| e.to_str()).map(str::to_ascii_lowercase) {
        if is_disk_or_cd && ARCHIVE_EXTENSIONS.contains(&ext.as_str()) {
            return Err(format!(
                "“{}” is a compressed archive (.{}), not a disk image. Extract it first before importing.",
                path.file_name().and_then(|n| n.to_str()).unwrap_or("file"),
                ext
            ));
        }
    }
    if inside_bundle || path.exists() {
        let meta = fs::symlink_metadata(path)
            .map_err(|e| format!("Cannot read referenced media {}: {}", path.display(), e))?;
        if meta.file_type().is_symlink() {
            return Err(format!(
                "Refusing symlinked media file {}: use a regular image file.",
                path.display()
            ));
        }
        if !meta.is_file() {
            return Err(format!(
                "Referenced media {} is not a regular file.",
                path.display()
            ));
        }
        if is_disk_or_cd && meta.len() < 512 {
            return Err(format!(
                "Referenced disk image {} is too small ({} bytes) to hold an HFS/APM volume.",
                path.display(),
                meta.len()
            ));
        }
    }
    Ok(())
}

pub(crate) fn check_paths_not_in_use(
    candidate_paths: &[PathBuf],
    running_vm_disks: &[(String, Vec<String>)],
) -> Result<(), String> {
    if running_vm_disks.is_empty() || candidate_paths.is_empty() {
        return Ok(());
    }
    let candidate_canonical: Vec<PathBuf> = candidate_paths
        .iter()
        .map(|p| p.canonicalize().unwrap_or_else(|_| p.clone()))
        .collect();
    for (vm_name, disks) in running_vm_disks {
        for disk in disks {
            let disk_path = Path::new(disk);
            let disk_canonical = disk_path
                .canonicalize()
                .unwrap_or_else(|_| disk_path.to_path_buf());
            if candidate_canonical.iter().any(|c| c == &disk_canonical) {
                let file_label = disk_path
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or(disk);
                return Err(format!(
                    "Cannot import: disk '{}' is currently in use by running Mac '{}'.",
                    file_label, vm_name
                ));
            }
        }
    }
    Ok(())
}

struct PreparedBundle {
    inspect: SheepvmInspectResult,
    prefs: crate::prefs::PrefsFile,
    resolved_rom: Option<(PathBuf, bool)>,
    resolved_disks: Vec<(PathBuf, bool)>,
    resolved_cd: Option<(PathBuf, bool)>,
    resolved_nvram: Option<PathBuf>,
}

fn prepare_sheepvm_bundle(
    bundle_path: &Path,
    running_vm_disks: &[(String, Vec<String>)],
) -> Result<PreparedBundle, String> {
    if !has_sheepvm_extension(bundle_path) {
        return Err(format!(
            "{} is not a .sheepvm package bundle.",
            bundle_path.display()
        ));
    }
    let meta = fs::symlink_metadata(bundle_path)
        .map_err(|e| format!("Could not open {}: {}", bundle_path.display(), e))?;
    if meta.file_type().is_symlink() {
        return Err(format!(
            "Refusing symlink {}: open the real .sheepvm package folder.",
            bundle_path.display()
        ));
    }
    if !meta.is_dir() {
        return Err(format!(
            "“{}” is a file, not a .sheepvm package folder.",
            bundle_path.file_name().and_then(|n| n.to_str()).unwrap_or("bundle")
        ));
    }

    // Check whether this `.sheepvm` folder is already one of SheepStation's own Library bundles.
    let canonical_bundle = bundle_path
        .canonicalize()
        .map_err(|e| format!("Could not resolve {}: {}", bundle_path.display(), e))?;
    let lib_dir = crate::vm::vm_library_dir();
    if let Ok(canonical_lib) = lib_dir.canonicalize() {
        if canonical_bundle.starts_with(&canonical_lib) && canonical_bundle != canonical_lib {
            let folder_id = bundle_path
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or("");
            let manifest = crate::vm::load_manifest();
            if let Some(existing) = manifest.iter().find(|vm| vm.id == folder_id) {
                return Ok(PreparedBundle {
                    inspect: SheepvmInspectResult {
                        path: bundle_path.to_string_lossy().into_owned(),
                        suggested_name: existing.name.clone(),
                        already_in_library: true,
                        existing_id: Some(existing.id.clone()),
                        existing_name: Some(existing.name.clone()),
                        machine_target: existing.machine_target.clone(),
                        quarantined: false,
                        quarantine_warning: None,
                        in_bundle_files: Vec::new(),
                        external_files: Vec::new(),
                    },
                    prefs: crate::prefs::PrefsFile::parse(""),
                    resolved_rom: None,
                    resolved_disks: Vec::new(),
                    resolved_cd: None,
                    resolved_nvram: None,
                });
            }
            return Err(
                "This .sheepvm folder lives inside your SheepStation Library directory and is not linked to a known Mac."
                    .into(),
            );
        }
    }

    let prefs_path = bundle_path.join("prefs");
    let prefs_meta = fs::symlink_metadata(&prefs_path).map_err(|_| {
        format!(
            "“{}” is not a valid SheepShaver .sheepvm bundle (missing prefs file).",
            bundle_path
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or("bundle")
        )
    })?;
    if prefs_meta.file_type().is_symlink() || !prefs_meta.is_file() {
        return Err("This .sheepvm bundle's prefs entry is not a regular file.".into());
    }
    ensure_no_symlink_escape(bundle_path, &prefs_path)?;

    let pf = crate::prefs::load_prefs(&prefs_path)?;
    let is_newworld = pf.get("machine") == Some("newworld");

    let mut quarantined = crate::mac_pointer::has_quarantine_xattr(bundle_path)?
        || crate::mac_pointer::has_quarantine_xattr(&prefs_path)?;

    let mut in_bundle_files = Vec::new();
    let mut external_files = Vec::new();
    let mut all_media_paths = Vec::new();

    let resolved_rom = if let Some(rom) = pf.get("rom") {
        resolve_bundle_reference(bundle_path, rom)?
    } else {
        None
    };
    if let Some((ref path, inside)) = resolved_rom {
        if inside {
            ensure_no_symlink_escape(bundle_path, path)?;
            in_bundle_files.push(path.to_string_lossy().into_owned());
        } else {
            external_files.push(path.to_string_lossy().into_owned());
        }
        crate::vm::require_reference_not_foreign("", path)?;
        validate_media_reference(path, false, inside)?;
        if path.exists() && crate::mac_pointer::has_quarantine_xattr(path)? {
            quarantined = true;
        }
    }

    let mut resolved_disks = Vec::new();
    for raw_disk in pf.get_all("disk") {
        if let Some((path, inside)) = resolve_bundle_reference(bundle_path, raw_disk)? {
            if inside {
                ensure_no_symlink_escape(bundle_path, &path)?;
                in_bundle_files.push(path.to_string_lossy().into_owned());
            } else {
                external_files.push(path.to_string_lossy().into_owned());
            }
            crate::vm::require_reference_not_foreign("", &path)?;
            validate_media_reference(&path, true, inside)?;
            if path.exists() && crate::mac_pointer::has_quarantine_xattr(&path)? {
                quarantined = true;
            }
            all_media_paths.push(path.clone());
            resolved_disks.push((path, inside));
        }
    }

    let resolved_cd = if let Some(raw_cd) = pf.get("cdrom") {
        resolve_bundle_reference(bundle_path, raw_cd)?
    } else {
        None
    };
    if let Some((ref path, inside)) = resolved_cd {
        if inside {
            ensure_no_symlink_escape(bundle_path, path)?;
            in_bundle_files.push(path.to_string_lossy().into_owned());
        } else {
            external_files.push(path.to_string_lossy().into_owned());
        }
        crate::vm::require_reference_not_foreign("", path)?;
        validate_media_reference(path, true, inside)?;
        if path.exists() && crate::mac_pointer::has_quarantine_xattr(path)? {
            quarantined = true;
        }
        all_media_paths.push(path.clone());
    }

    for key in ["floppy", "scsi", "ata"] {
        for raw_dev in pf.get_all(key) {
            if let Some((path, inside)) = resolve_bundle_reference(bundle_path, raw_dev)? {
                if inside {
                    ensure_no_symlink_escape(bundle_path, &path)?;
                }
                crate::vm::require_reference_not_foreign("", &path)?;
                validate_media_reference(&path, true, inside)?;
                all_media_paths.push(path);
            }
        }
    }

    check_paths_not_in_use(&all_media_paths, running_vm_disks)?;

    let mut resolved_nvram = None;
    let nvram_candidate = bundle_path.join("nvram");
    if let Ok(nvram_meta) = fs::symlink_metadata(&nvram_candidate) {
        if nvram_meta.is_file() && !nvram_meta.file_type().is_symlink() {
            ensure_no_symlink_escape(bundle_path, &nvram_candidate)?;
            if crate::mac_pointer::has_quarantine_xattr(&nvram_candidate)? {
                quarantined = true;
            }
            resolved_nvram = Some(nvram_candidate);
        }
    }

    let bundle_name = bundle_path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("bundle.sheepvm");
    let quarantine_warning = quarantined.then(|| {
        format!(
            "macOS marked “{}” as downloaded from the internet (com.apple.quarantine). Importing it copies its settings into your Library without starting it.",
            bundle_name
        )
    });

    Ok(PreparedBundle {
        inspect: SheepvmInspectResult {
            path: bundle_path.to_string_lossy().into_owned(),
            suggested_name: suggested_name_from_bundle(bundle_path),
            already_in_library: false,
            existing_id: None,
            existing_name: None,
            machine_target: if is_newworld { "newworld" } else { "oldworld" }.to_string(),
            quarantined,
            quarantine_warning,
            in_bundle_files,
            external_files,
        },
        prefs: pf,
        resolved_rom,
        resolved_disks,
        resolved_cd,
        resolved_nvram,
    })
}

pub(crate) fn inspect_sheepvm_bundle(
    bundle_path: &Path,
    running_vm_disks: &[(String, Vec<String>)],
) -> Result<SheepvmInspectResult, String> {
    Ok(prepare_sheepvm_bundle(bundle_path, running_vm_disks)?.inspect)
}

fn unique_dest_name(used: &mut HashSet<String>, source: &Path, fallback: &str) -> String {
    let base = source
        .file_name()
        .and_then(|n| n.to_str())
        .filter(|s| !s.is_empty())
        .unwrap_or(fallback);
    if used.insert(base.to_string()) {
        return base.to_string();
    }
    let stem = source
        .file_stem()
        .and_then(|s| s.to_str())
        .filter(|s| !s.is_empty())
        .unwrap_or(fallback);
    let ext = source.extension().and_then(|s| s.to_str()).unwrap_or("");
    for idx in 2..=999 {
        let candidate = if ext.is_empty() {
            format!("{stem}-{idx}")
        } else {
            format!("{stem}-{idx}.{ext}")
        };
        if used.insert(candidate.clone()) {
            return candidate;
        }
    }
    format!("{fallback}-{}", used.len())
}

pub(crate) fn import_sheepvm_bundle(
    bundle_path: &Path,
    name_override: Option<&str>,
    allow_quarantined: bool,
    running_vm_disks: &[(String, Vec<String>)],
) -> Result<SheepvmImportResult, String> {
    let prepared = prepare_sheepvm_bundle(bundle_path, running_vm_disks)?;
    if prepared.inspect.already_in_library {
        let existing_id = prepared
            .inspect
            .existing_id
            .as_deref()
            .ok_or_else(|| "Existing Library Mac ID missing".to_string())?;
        let profile = crate::vm::get_profile(existing_id)?;
        return Ok(SheepvmImportResult {
            already_in_library: true,
            profile,
            quarantined: false,
            copied_files: 0,
        });
    }

    if prepared.inspect.quarantined && !allow_quarantined {
        return Err(prepared.inspect.quarantine_warning.unwrap_or_else(|| {
            "This .sheepvm bundle is marked with com.apple.quarantine.".to_string()
        }));
    }

    let name = name_override
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string)
        .unwrap_or_else(|| prepared.inspect.suggested_name.clone());

    let mut pf = prepared.prefs;
    let is_newworld = pf.get("machine") == Some("newworld");

    let mut vms = crate::vm::load_manifest();
    let id = crate::vm::make_vm_id(&name);
    let vm_dir = crate::vm::vm_library_dir().join(&id);
    fs::create_dir_all(&vm_dir)
        .map_err(|e| format!("Failed to create Mac directory {}: {}", vm_dir.display(), e))?;

    let mut copied_files = 0usize;
    let mut used_names: HashSet<String> = HashSet::from([
        "prefs".to_string(),
        "nvram".to_string(),
        "nvram-state".to_string(),
    ]);

    let result: Result<SheepvmImportResult, String> = (|| {
        let rom_path = match prepared.resolved_rom {
            Some((src, true)) => {
                let filename = unique_dest_name(&mut used_names, &src, "rom");
                let dst = vm_dir.join(&filename);
                fs::copy(&src, &dst).map_err(|e| {
                    format!("Could not copy ROM {}: {}", src.display(), e)
                })?;
                copied_files += 1;
                let dst_str = dst.to_string_lossy().into_owned();
                pf.set("rom", &dst_str);
                dst_str
            }
            Some((src, false)) => {
                let src_str = src.to_string_lossy().into_owned();
                pf.set("rom", &src_str);
                src_str
            }
            None => pf.get("rom").unwrap_or("").to_string(),
        };

        let mut disk_paths = Vec::new();
        for (src, inside) in prepared.resolved_disks {
            if inside {
                let filename = unique_dest_name(&mut used_names, &src, "disk.dsk");
                let dst = vm_dir.join(&filename);
                fs::copy(&src, &dst).map_err(|e| {
                    format!("Could not copy disk {}: {}", src.display(), e)
                })?;
                copied_files += 1;
                disk_paths.push(dst.to_string_lossy().into_owned());
            } else {
                disk_paths.push(src.to_string_lossy().into_owned());
            }
        }

        let mut cd_path = match prepared.resolved_cd {
            Some((src, true)) => {
                let filename = unique_dest_name(&mut used_names, &src, "cdrom.iso");
                let dst = vm_dir.join(&filename);
                fs::copy(&src, &dst).map_err(|e| {
                    format!("Could not copy disc image {}: {}", src.display(), e)
                })?;
                copied_files += 1;
                dst.to_string_lossy().into_owned()
            }
            Some((src, false)) => src.to_string_lossy().into_owned(),
            None => String::new(),
        };

        if let Some(nvram_src) = prepared.resolved_nvram {
            if !is_newworld {
                fs::copy(&nvram_src, vm_dir.join("nvram")).map_err(|e| {
                    format!("Could not copy legacy nvram {}: {}", nvram_src.display(), e)
                })?;
                copied_files += 1;
            }
        }

        pf.remove("disk");
        pf.remove("cdrom");
        if is_newworld {
            let source = disk_paths
                .first()
                .cloned()
                .or_else(|| (!cd_path.is_empty()).then(|| cd_path.clone()));
            disk_paths = source.into_iter().collect();
            cd_path.clear();
            crate::vm::normalize_newworld_prefs(&mut pf);
            pf.set("dynamic_resize", "false");
        } else {
            for d in &disk_paths {
                pf.add("disk", d);
            }
            if !cd_path.is_empty() {
                pf.set("cdrom", &cd_path);
            }
        }

        let import_transport = crate::vm::ConsoleTransport::resolve(
            std::env::var("NS_CONSOLE_TRANSPORT").ok().as_deref(),
            None,
        );
        crate::vm::apply_console_transport_prefs(&mut pf, import_transport);
        pf.set("title", &crate::vm::display_title(&name));

        let ram_mb = pf
            .get_int("ramsize")
            .map(|v| (v / (1024 * 1024)) as u32)
            .unwrap_or(256);
        let raw_screen = pf.get("screen").unwrap_or("win/800/600").to_string();
        let screen = crate::vm::validate_screen_for_adapter(
            crate::vm::GraphicsAdapter::Default,
            &raw_screen,
        )
        .unwrap_or_else(|_| {
            let safe = crate::vm::SAFE_MODE_SCREEN.to_string();
            pf.set("screen", &safe);
            safe
        });

        crate::prefs::save_prefs(&vm_dir.join("prefs"), &pf)?;

        let profile = crate::vm::VmProfile {
            id: id.clone(),
            name: name.clone(),
            rom_override: (is_newworld && !rom_path.is_empty() && !rom_path.starts_with("@asset:"))
                .then(|| rom_path.clone()),
            rom_path,
            media_rom: None,
            ram_mb,
            disk_paths,
            cd_path,
            screen,
            shared_disk_warning: None,
            os_version: None,
            os_target: None,
            machine_target: if is_newworld {
                "newworld".to_string()
            } else {
                "oldworld".to_string()
            },
            ati_graphics: is_newworld,
            graphics_adapter: None,
            graphics_choice_remembered: false,
            r100_graphics: false,
            graphics_policy_version: 1,
            graphics_adapter_screens: std::collections::BTreeMap::new(),
            seamless: false,
            microphone_enabled: false,
            microphone_device: None,
            camera_enabled: false,
            camera_device: None,
            allow_mcp_automation: false,
            hosted_opengl: false,
            host_3d_backend: None,
            disk_transfer_mode: None,
            auto_confirm_repair: None,
            printer_open_preview: None,
            guest_virtual_memory: None,
            system_architecture: None,
            machine_type: None,
            newclassic_snapshot: None,
            description: None,
            created_at: Some(crate::vm::now_timestamp()),
            last_booted: None,
            last_modified: Some(crate::vm::now_timestamp()),
            installer_partition: None,
            installed_partition: None,
            active_boot_partition: None,
            storage_topology: None,
            installer_media: None,
            system_disk: None,
            runtime_optical_media: None,
            exchange_disk: None,
            exchange_disk_kind: None,
            exchange_disk_import: None,
            newworld_boot_role: None,
            newworld_boot_detail: None,
            system_disk_import: None,
            system_disk_format: None,
            unclassic: None,
            system_disk_bytes: None,
            startup_sound: None,
            startup_sound_name: None,
            writable_volumes: Vec::new(),
            native_nvram_device: None,
            native_nvram_disabled: false,
            guest_tools_seen: None,
            guest_tools_installed: None,
            guest_tools_prompt_dismissed: false,
            console_transport: None,
        };

        vms.push(profile.clone());
        crate::vm::save_manifest_checked(&vms)
            .map_err(|e| e.to_string())?;

        Ok(SheepvmImportResult {
            already_in_library: false,
            profile,
            quarantined: prepared.inspect.quarantined,
            copied_files,
        })
    })();

    if result.is_err() {
        let _ = fs::remove_dir_all(&vm_dir);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    struct TempDir(PathBuf);
    impl TempDir {
        fn new(prefix: &str) -> Self {
            let dir = std::env::temp_dir().join(format!(
                "{}-{}-{}",
                prefix,
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos()
            ));
            fs::create_dir_all(&dir).unwrap();
            Self(dir)
        }
    }
    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn with_temp_lib(f: impl FnOnce(&Path, &Path)) {
        let tmp = TempDir::new("ss-sheepvm-import");
        let lib = tmp.0.join("library");
        fs::create_dir_all(&lib).unwrap();
        crate::vm::test_with_library_root(&lib, || f(&tmp.0, &lib));
    }

    fn create_sample_bundle(root: &Path, name: &str, prefs_body: &str) -> PathBuf {
        let bundle = root.join(name);
        fs::create_dir_all(&bundle).unwrap();
        fs::write(bundle.join("prefs"), prefs_body).unwrap();
        bundle
    }

    #[test]
    fn imports_upstream_sheepvm_bundle_with_relative_media_and_rewrites_to_library() {
        with_temp_lib(|root, lib| {
            let bundle = create_sample_bundle(
                root,
                "Classic OS 9.sheepvm",
                "rom Mac OS ROM\ndisk MacOS9.dsk\nramsize 256M\nscreen win/1024/768\n",
            );
            fs::write(bundle.join("Mac OS ROM"), vec![0u8; 4096]).unwrap();
            fs::write(bundle.join("MacOS9.dsk"), vec![0u8; 4096]).unwrap();
            fs::write(bundle.join("nvram"), vec![1u8; 8192]).unwrap();

            let insp = inspect_sheepvm_bundle(&bundle, &[]).unwrap();
            assert!(!insp.already_in_library);
            assert!(!insp.quarantined);
            assert_eq!(insp.suggested_name, "Imported: Classic OS 9");
            assert_eq!(insp.in_bundle_files.len(), 2);

            let imported = import_sheepvm_bundle(&bundle, None, false, &[]).unwrap();
            assert!(!imported.already_in_library);
            assert_eq!(imported.copied_files, 3);
            assert_eq!(imported.profile.name, "Imported: Classic OS 9");
            assert_eq!(imported.profile.ram_mb, 256);
            assert_eq!(imported.profile.machine_target, "oldworld");

            let new_bundle = lib.join(&imported.profile.id);
            assert!(new_bundle.join("Mac OS ROM").is_file());
            assert!(new_bundle.join("MacOS9.dsk").is_file());
            assert!(new_bundle.join("nvram").is_file());
            assert!(imported.profile.disk_paths[0].starts_with(new_bundle.to_str().unwrap()));

            let saved_prefs = crate::prefs::load_prefs(&new_bundle.join("prefs")).unwrap();
            assert_eq!(
                saved_prefs.get("disk"),
                Some(new_bundle.join("MacOS9.dsk").to_string_lossy().as_ref())
            );
        });
    }

    #[test]
    fn rejects_sheepvm_referencing_foreign_library_bundle_or_in_use_disk() {
        with_temp_lib(|root, lib| {
            let existing = crate::vm::create_profile(&crate::vm::CreateVmRequest {
                name: "Existing Mac".into(),
                rom_path: "/tmp/rom".into(),
                ram_mb: 256,
                os_target: "8.6".into(),
                machine_target: "oldworld".into(),
                rom_override: String::new(),
                media_rom: None,
                disk_mode: "existing".into(),
                disk_size_gb: 2.0,
                disk_path: root.join("shared.dsk").to_string_lossy().into_owned(),
                cd_path: String::new(),
                screen: "win/800/600".into(),
                target_disk_mode: String::new(),
                target_disk_size_gb: 0.0,
                target_disk_path: String::new(),
                storage_topology: String::new(),
                confirmed_full_copy: false,
                install_unclassic: false,
                system_disk_gib: None,
                native_nvram: None,
                sheepssl: None,
                machine_type: None,
            })
            .unwrap();
            let foreign_disk = lib.join(&existing.id).join("owned.dsk");
            fs::write(&foreign_disk, vec![0u8; 2048]).unwrap();

            let foreign_bundle = create_sample_bundle(
                root,
                "Foreign.sheepvm",
                &format!("disk {}\n", foreign_disk.display()),
            );
            let err = import_sheepvm_bundle(&foreign_bundle, None, false, &[]).unwrap_err();
            assert!(err.contains("belongs to Mac"), "{err}");

            let shared_disk = root.join("shared.dsk");
            fs::write(&shared_disk, vec![0u8; 2048]).unwrap();
            let busy_bundle = create_sample_bundle(
                root,
                "Busy.sheepvm",
                &format!("disk {}\n", shared_disk.display()),
            );
            let running = vec![(
                "Existing Mac".to_string(),
                vec![shared_disk.to_string_lossy().into_owned()],
            )];
            let in_use_err = import_sheepvm_bundle(&busy_bundle, None, false, &running).unwrap_err();
            assert!(in_use_err.contains("currently in use"), "{in_use_err}");
        });
    }

    #[test]
    fn rejects_non_bundle_files_symlinks_traversal_and_compressed_archives() {
        with_temp_lib(|root, _lib| {
            let file_not_dir = root.join("fake.sheepvm");
            fs::write(&file_not_dir, b"{}").unwrap();
            assert!(inspect_sheepvm_bundle(&file_not_dir, &[])
                .unwrap_err()
                .contains("not a .sheepvm package folder"));

            let missing_prefs = root.join("empty.sheepvm");
            fs::create_dir_all(&missing_prefs).unwrap();
            assert!(inspect_sheepvm_bundle(&missing_prefs, &[])
                .unwrap_err()
                .contains("missing prefs file"));

            let traversal = create_sample_bundle(root, "escape.sheepvm", "disk ../outside.dsk\n");
            assert!(inspect_sheepvm_bundle(&traversal, &[])
                .unwrap_err()
                .contains("unsafe relative path"));

            let archive = create_sample_bundle(root, "zipped.sheepvm", "disk game.sit\n");
            fs::write(archive.join("game.sit"), vec![0u8; 2048]).unwrap();
            assert!(inspect_sheepvm_bundle(&archive, &[])
                .unwrap_err()
                .contains("compressed archive"));

            let tiny = create_sample_bundle(root, "tiny.sheepvm", "disk not_a_disk.dsk\n");
            fs::write(tiny.join("not_a_disk.dsk"), b"hello").unwrap();
            assert!(inspect_sheepvm_bundle(&tiny, &[])
                .unwrap_err()
                .contains("too small"));
        });
    }

    #[test]
    fn existing_library_sheepvm_folder_selects_without_duplicating() {
        with_temp_lib(|_root, lib| {
            let existing = crate::vm::create_profile(&crate::vm::CreateVmRequest {
                name: "Library Mac".into(),
                rom_path: "/tmp/rom".into(),
                ram_mb: 256,
                os_target: "8.6".into(),
                machine_target: "oldworld".into(),
                rom_override: String::new(),
                media_rom: None,
                disk_mode: "existing".into(),
                disk_size_gb: 2.0,
                disk_path: "/tmp/disk.dsk".into(),
                cd_path: String::new(),
                screen: "win/800/600".into(),
                target_disk_mode: String::new(),
                target_disk_size_gb: 0.0,
                target_disk_path: String::new(),
                storage_topology: String::new(),
                confirmed_full_copy: false,
                install_unclassic: false,
                system_disk_gib: None,
                native_nvram: None,
                sheepssl: None,
                machine_type: None,
            })
            .unwrap();
            let existing_dir = lib.join(&existing.id);
            let insp = inspect_sheepvm_bundle(&existing_dir, &[]).unwrap();
            assert!(insp.already_in_library);
            assert_eq!(insp.existing_id.as_deref(), Some(existing.id.as_str()));

            let res = import_sheepvm_bundle(&existing_dir, None, false, &[]).unwrap();
            assert!(res.already_in_library);
            assert_eq!(res.profile.id, existing.id);
            assert_eq!(crate::vm::load_manifest().len(), 1);
        });
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn quarantined_sheepvm_requires_confirmation_before_importing() {
        use std::ffi::CString;
        use std::os::unix::ffi::OsStrExt;

        with_temp_lib(|root, _lib| {
            let bundle = create_sample_bundle(root, "Downloaded.sheepvm", "ramsize 256M\n");
            let c_path = CString::new(bundle.as_os_str().as_bytes()).unwrap();
            let c_attr = CString::new("com.apple.quarantine").unwrap();
            let val = b"0081;67500000;Safari;00000000-0000-0000-0000-000000000000";
            let rc = unsafe {
                libc::setxattr(
                    c_path.as_ptr(),
                    c_attr.as_ptr(),
                    val.as_ptr() as *const libc::c_void,
                    val.len(),
                    0,
                    0,
                )
            };
            assert_eq!(rc, 0);

            let insp = inspect_sheepvm_bundle(&bundle, &[]).unwrap();
            assert!(insp.quarantined);
            assert!(insp.quarantine_warning.is_some());

            let refused = import_sheepvm_bundle(&bundle, None, false, &[]).unwrap_err();
            assert!(refused.contains("com.apple.quarantine"), "{refused}");

            let imported = import_sheepvm_bundle(&bundle, None, true, &[]).unwrap();
            assert!(imported.quarantined);
            assert_eq!(imported.profile.name, "Imported: Downloaded");
        });
    }

    #[test]
    fn sheepvm_import_never_infers_sheepstation_and_falls_back_on_oversized_geometry() {
        with_temp_lib(|root, lib| {
            let nw_bundle = create_sample_bundle(
                root,
                "NewWorld Import.sheepvm",
                "machine newworld\ndisk MacOS922.dsk\nramsize 256M\nscreen win/3840/2160\n",
            );
            fs::write(nw_bundle.join("MacOS922.dsk"), vec![0u8; 4096]).unwrap();

            let imported_nw = import_sheepvm_bundle(&nw_bundle, None, false, &[]).unwrap();
            assert_eq!(imported_nw.profile.machine_target, "newworld");
            assert_eq!(imported_nw.profile.graphics_adapter, None);
            assert!(imported_nw.profile.ati_graphics);
            assert!(!imported_nw.profile.r100_graphics);
            assert_eq!(imported_nw.profile.graphics_policy_version, 1);
            assert_eq!(
                crate::vm::resolve_graphics_adapter(&imported_nw.profile).unwrap(),
                crate::vm::GraphicsAdapter::Rage128
            );
            assert_eq!(imported_nw.profile.screen, crate::vm::SAFE_MODE_SCREEN);
            let nw_prefs =
                crate::prefs::load_prefs(&lib.join(&imported_nw.profile.id).join("prefs")).unwrap();
            assert_eq!(nw_prefs.get("screen"), Some(crate::vm::SAFE_MODE_SCREEN));

            let ow_bundle = create_sample_bundle(
                root,
                "OldWorld Import.sheepvm",
                "rom MacROM\ndisk MacOS86.dsk\nramsize 128M\nscreen win/1024/768\n",
            );
            fs::write(ow_bundle.join("MacROM"), vec![0u8; 4096]).unwrap();
            fs::write(ow_bundle.join("MacOS86.dsk"), vec![0u8; 4096]).unwrap();

            let imported_ow = import_sheepvm_bundle(&ow_bundle, None, false, &[]).unwrap();
            assert_eq!(imported_ow.profile.graphics_adapter, None);
            assert!(!imported_ow.profile.ati_graphics);
            assert!(!imported_ow.profile.r100_graphics);
            assert_eq!(
                crate::vm::resolve_graphics_adapter(&imported_ow.profile).unwrap(),
                crate::vm::GraphicsAdapter::Default
            );
            assert_eq!(imported_ow.profile.screen, "win/1024/768");
        });
    }
}
