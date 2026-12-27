//! Pure-Rust software catalog, staging pipeline, Classic Software bundler, and host run census.
//!
//! Clean-room port of `SheepShaver/tools/sheeplib/{catalog,software_stage,classic_software,runs}.py`.

use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashSet};
use std::fs::{File, OpenOptions};
use std::io::Read;
#[cfg(unix)]
use std::os::unix::io::AsRawFd;
#[cfg(unix)]
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use crate::apm;
use crate::staging::{
    claim_stage_child, release_stage_child, CatalogEntry, CatalogResolution, ClassicSoftwareEntry,
    StageOperations, StageProgress, StagedMedia,
};
use crate::hfs_classic::{self, HfsClassicVolume};
use crate::hfs_receipt::{FileDiskReader, Fork, HfsPlusVolume};
use crate::mac_roman;
use crate::media_ops;

const CATALOG_SEED_JSON: &str =
    include_str!("../../../SheepShaver/tools/sheeplib/catalog-seed.json");

const ARCHIVE_SUFFIXES: &[&str] = &[".sit", ".sitx", ".hqx", ".zip", ".sea", ".bin", ".cpt"];
const DISC_IMAGE_SUFFIXES: &[&str] = &[
    ".img", ".dsk", ".hfv", ".image", ".iso", ".toast", ".cdr", ".dmg",
];

const HEADROOM_BYTES: u64 = 512 * 1024;
const MIN_VOLUME_BYTES: u64 = 800 * 1024;
const IMAGE_ALIGN_BYTES: u64 = 2048;
const PER_FORK_OVERHEAD_BYTES: u64 = 8 * 1024;
const PER_ENTRY_OVERHEAD_BYTES: u64 = 1024;
const NORMALIZER_VERSION_NUM: u32 = 3;

#[derive(serde::Deserialize)]
struct CatalogSeedFile {
    entries: Vec<SeedEntry>,
}

#[derive(Clone, serde::Deserialize)]
struct SeedEntry {
    id: String,
    title: String,
    source: String,
    url: String,
    #[serde(default)]
    notes: String,
    #[serde(default)]
    ia_identifier: Option<String>,
    #[serde(default)]
    ia_file: Option<String>,
    #[serde(default)]
    sha256: Option<String>,
}

fn load_seed_entries() -> Result<Vec<SeedEntry>, String> {
    let parsed: CatalogSeedFile = serde_json::from_str(CATALOG_SEED_JSON)
        .map_err(|e| format!("malformed catalog-seed.json: {e}"))?;
    Ok(parsed.entries)
}

pub fn list_catalog() -> Result<Vec<CatalogEntry>, String> {
    let entries = load_seed_entries()?;
    Ok(entries
        .into_iter()
        .map(|e| CatalogEntry {
            id: e.id,
            title: e.title,
            source: e.source,
            url: e.url,
            notes: e.notes,
        })
        .collect())
}

pub type ProgressSink<'a> = &'a mut dyn FnMut(StageProgress);

fn sha256_file(path: &Path) -> Result<String, String> {
    let mut fp = File::open(path).map_err(|e| format!("cannot read {}: {e}", path.display()))?;
    let mut hasher = Sha256::new();
    let mut buf = vec![0u8; 256 * 1024];
    loop {
        let n = fp.read(&mut buf).map_err(|e| e.to_string())?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(format!("{:x}", hasher.finalize()))
}

fn spawn_cancellable_command(
    mut cmd: Command,
    ops: Option<&StageOperations>,
    op_id: Option<&str>,
    desc: &str,
) -> Result<std::process::Output, String> {
    cmd.stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    #[cfg(unix)]
    cmd.process_group(0);

    let child = cmd
        .spawn()
        .map_err(|e| format!("could not run {desc}: {e}"))?;
    let pgid = child.id() as i32;

    if let (Some(operations), Some(id)) = (ops, op_id) {
        match claim_stage_child(operations, id, pgid) {
            Ok(true) => {}
            Ok(false) => {
                #[cfg(unix)]
                unsafe {
                    libc::kill(-pgid, libc::SIGTERM);
                }
                let _ = child.wait_with_output();
                return Err("__SHEEP_CANCELLED__".into());
            }
            Err(err) => {
                #[cfg(unix)]
                unsafe {
                    libc::kill(-pgid, libc::SIGTERM);
                }
                let _ = child.wait_with_output();
                return Err(err);
            }
        }
    }

    let output = child
        .wait_with_output()
        .map_err(|e| format!("could not wait for {desc}: {e}"))?;

    if let (Some(operations), Some(id)) = (ops, op_id) {
        release_stage_child(operations, id, pgid)?;
        let cancelled = operations
            .0
            .lock()
            .map_err(|e| e.to_string())?
            .get(id)
            .is_some_and(|o| o.cancelled);
        if cancelled {
            return Err("__SHEEP_CANCELLED__".into());
        }
    }

    Ok(output)
}

/// Flags for catalogue downloads, ending with `-o` so the destination follows.
///
/// `-q` must come first to skip the user's `~/.curlrc`, and `--no-netrc` keeps stored
/// credentials out of a request to a mirror. Redirects are bounded and may only stay on
/// http or https: without `--proto-redir` a mirror could redirect to another scheme curl
/// supports. Plain http stays allowed on purpose because catalogue entries are verified by
/// SHA-256 after download and some mirrors of old software are http only; this is the one
/// deliberate difference from the UnClassic runtime download, which is https only.
const DOWNLOAD_CURL_ARGS: &[&str] = &[
    "-q",
    "--no-netrc",
    "-fL",
    "-sS",
    "--max-redirs",
    "5",
    "--proto",
    "=http,https",
    "--proto-redir",
    "=http,https",
    "--max-time",
    "300",
    "--connect-timeout",
    "30",
    "-A",
    "sheeplib-catalog/1",
    "-o",
];

fn download_curl_command(url: &str, dest: &Path) -> Command {
    let mut cmd = Command::new("/usr/bin/curl");
    // `--` ends option parsing, so a URL that starts with `-` cannot be read as a flag.
    cmd.args(DOWNLOAD_CURL_ARGS).arg(dest).arg("--").arg(url);
    cmd
}

fn download_url(
    url: &str,
    dest: &Path,
    ops: Option<&StageOperations>,
    op_id: Option<&str>,
    label: &str,
) -> Result<(), String> {
    let cmd = download_curl_command(url, dest);
    let out = spawn_cancellable_command(cmd, ops, op_id, &format!("curl {label}"))?;
    if !out.status.success() {
        let stderr = String::from_utf8_lossy(&out.stderr);
        return Err(format!("{label}: download failed: {}", stderr.trim()));
    }
    Ok(())
}

pub fn resolve_catalog_entry(
    id: &str,
    cache_dir: &Path,
    ops: Option<&StageOperations>,
    op_id: Option<&str>,
    progress: Option<ProgressSink<'_>>,
) -> Result<CatalogResolution, String> {
    let entries = load_seed_entries()?;
    let entry = entries
        .into_iter()
        .find(|e| e.id == id)
        .ok_or_else(|| format!("unknown catalog id {id:?}"))?;

    if entry.source == "macintosh-garden" {
        return Ok(CatalogResolution::Linkout {
            url: entry.url,
            reason: "Macintosh Garden has no public download API; open the page and drag the downloaded file in.".into(),
        });
    }
    if entry.source != "internet-archive" {
        return Err(format!("{}: unknown catalogue source {:?}", entry.id, entry.source));
    }

    let ia_id = entry
        .ia_identifier
        .as_deref()
        .filter(|s| !s.is_empty())
        .ok_or_else(|| format!("{}: missing ia_identifier", entry.id))?;
    let ia_file = entry
        .ia_file
        .as_deref()
        .filter(|s| !s.is_empty())
        .ok_or_else(|| format!("{}: missing ia_file", entry.id))?;
    let expected_sha = entry
        .sha256
        .as_deref()
        .filter(|s| !s.is_empty())
        .ok_or_else(|| format!("{}: missing sha256", entry.id))?;

    if ia_file.contains('/') || ia_file.contains('\\') || ia_file.starts_with('.') {
        return Err(format!(
            "{}: ia_file must be a plain filename, got {ia_file:?}",
            entry.id
        ));
    }

    let cat_cache = cache_dir.join("catalog");
    std::fs::create_dir_all(&cat_cache).map_err(|e| e.to_string())?;
    let destination = cat_cache.join(ia_file);
    if destination.is_file() && sha256_file(&destination)? == expected_sha {
        if let Some(sink) = progress {
            sink(StageProgress {
                version: 1,
                phase: "cache-hit".into(),
                completed: None,
                total: None,
                item: None,
                item_index: None,
                item_total: None,
            });
        }
        return Ok(CatalogResolution::Fetched {
            path: destination.to_string_lossy().into_owned(),
            cached: true,
        });
    }

    let url = format!("https://archive.org/download/{ia_id}/{ia_file}");
    let partial = cat_cache.join(format!(
        ".{ia_file}.{}-{}.partial",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0)
    ));

    if let Some(sink) = progress {
        sink(StageProgress {
            version: 1,
            phase: "fetch".into(),
            completed: Some(0),
            total: None,
            item: None,
            item_index: None,
            item_total: None,
        });
    }

    let res = (|| -> Result<(), String> {
        download_url(&url, &partial, ops, op_id, &entry.id)?;
        let actual = sha256_file(&partial)?;
        if actual != expected_sha {
            return Err(format!(
                "{}: checksum mismatch (expected {expected_sha}, got {actual})",
                entry.id
            ));
        }
        std::fs::rename(&partial, &destination).map_err(|e| e.to_string())?;
        Ok(())
    })();

    if res.is_err() {
        let _ = std::fs::remove_file(&partial);
    }
    res?;

    Ok(CatalogResolution::Fetched {
        path: destination.to_string_lossy().into_owned(),
        cached: false,
    })
}

/// Locate the `unar` binary (`Contents/MacOS/unar` in a packaged app, else PATH/Homebrew).
pub fn find_unar_binary() -> Option<PathBuf> {
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            let bundled = dir.join("unar");
            if is_executable_file(&bundled) {
                return Some(bundled);
            }
        }
    }
    let path_env = std::env::var_os("PATH");
    for dir in path_env
        .iter()
        .flat_map(std::env::split_paths)
        .chain(["/opt/homebrew/bin", "/usr/local/bin"].map(PathBuf::from))
    {
        let cand = dir.join("unar");
        if is_executable_file(&cand) {
            return Some(cand);
        }
    }
    None
}

pub fn is_executable_file(path: &Path) -> bool {
    let Ok(meta) = std::fs::metadata(path) else {
        return false;
    };
    if !meta.is_file() {
        return false;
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

fn classify_input(path: &Path, allow_file: bool) -> Result<&'static str, String> {
    if path.is_dir() {
        return Ok("directory");
    }
    if !path.is_file() {
        if std::fs::symlink_metadata(path).is_ok() {
            return Err(format!(
                "{} is not a regular file or folder (a pipe, socket, device or broken link cannot be staged)",
                path.file_name().and_then(|s| s.to_str()).unwrap_or("")
            ));
        }
        return Err(format!("no such file or directory: {}", path.display()));
    }
    let ext = path
        .extension()
        .and_then(|s| s.to_str())
        .map(|s| format!(".{}", s.to_ascii_lowercase()))
        .unwrap_or_default();
    if ext == ".dmg" {
        return Ok("disk-image");
    }
    if let Ok(info) = media_ops::inspect_media(path) {
        if matches!(info.kind.as_str(), "bare-hfs" | "bare-hfs-data") {
            return Ok("bare-hfs");
        }
        return Ok("media");
    }
    if ARCHIVE_SUFFIXES.contains(&ext.as_str()) {
        return Ok("archive");
    }
    if DISC_IMAGE_SUFFIXES.contains(&ext.as_str()) {
        let err = media_ops::inspect_media(path).err().unwrap_or_default();
        return Err(format!(
            "unsupported input: {} is not a disc image SheepStation can read ({err})",
            path.file_name().and_then(|s| s.to_str()).unwrap_or("")
        ));
    }
    if allow_file {
        if std::fs::symlink_metadata(path).is_ok_and(|m| m.file_type().is_symlink()) {
            return Err(format!(
                "a link cannot be staged on its own; choose the file it points to: {}",
                path.display()
            ));
        }
        return Ok("file");
    }
    Err(format!(
        "unsupported input: {} is neither mountable media, a supported archive, a DMG, nor a directory",
        path.file_name().and_then(|s| s.to_str()).unwrap_or("")
    ))
}

fn hfs_alloc_block_size(volume_bytes: u64) -> u64 {
    let sectors = volume_bytes.div_ceil(512);
    let blocks_needed = sectors.div_ceil(65535).max(1);
    512 * blocks_needed
}

fn walk_tree_no_symlinks(root: &Path) -> Result<Vec<(PathBuf, bool)>, String> {
    let mut entries = Vec::new();
    let mut stack = vec![root.to_path_buf()];
    while let Some(dir) = stack.pop() {
        let mut children: Vec<PathBuf> = std::fs::read_dir(&dir)
            .map_err(|e| e.to_string())?
            .filter_map(|e| e.ok().map(|x| x.path()))
            .collect();
        children.sort();
        for p in children {
            let meta = std::fs::symlink_metadata(&p).map_err(|e| e.to_string())?;
            if meta.file_type().is_symlink() {
                return Err(format!("refusing symlink in staged payload: {}", p.display()));
            }
            if meta.is_dir() {
                entries.push((p.clone(), true));
                stack.push(p);
            } else if meta.is_file() {
                entries.push((p, false));
            }
        }
    }
    entries.sort_by(|a, b| a.0.cmp(&b.0));
    Ok(entries)
}

fn resource_fork_size(path: &Path) -> u64 {
    #[cfg(target_os = "macos")]
    {
        std::fs::metadata(path.join("..namedfork/rsrc"))
            .map(|m| m.len())
            .unwrap_or(0)
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = path;
        0
    }
}

fn plan_volume_bytes(source: &Path) -> Result<u64, String> {
    if !source.is_dir() {
        return Err(format!(
            "source directory does not exist: {}",
            source.display()
        ));
    }
    let mut dir_count = 0u64;
    let mut forks: Vec<(u64, u64)> = Vec::new();
    for (p, is_dir) in walk_tree_no_symlinks(source)? {
        if is_dir {
            dir_count += 1;
        } else {
            let sz = std::fs::metadata(&p).map_err(|e| e.to_string())?.len();
            forks.push((sz, resource_fork_size(&p)));
        }
    }
    let estimate = |fork_overhead: u64| -> u64 {
        let mut total = dir_count * PER_ENTRY_OVERHEAD_BYTES;
        for &(dsz, rsz) in &forks {
            total += PER_ENTRY_OVERHEAD_BYTES + dsz + fork_overhead;
            if rsz > 0 {
                total += rsz + fork_overhead;
            }
        }
        total += HEADROOM_BYTES;
        let clamped = total.max(MIN_VOLUME_BYTES);
        clamped.div_ceil(IMAGE_ALIGN_BYTES) * IMAGE_ALIGN_BYTES
    };
    let first = estimate(PER_FORK_OVERHEAD_BYTES);
    let bs = hfs_alloc_block_size(first);
    Ok(estimate(PER_FORK_OVERHEAD_BYTES.max(bs)))
}

fn safe_volume_name(raw: &str, fallback: &str) -> String {
    mac_roman::sanitize_hfs_volume_name(raw, fallback)
}

fn effective_volume_name(source: &Path, volume_name: Option<&str>, kind: &str) -> Option<String> {
    match kind {
        "media" => None,
        "disk-image" => volume_name.map(str::to_string),
        "bare-hfs" => volume_name
            .map(str::to_string)
            .or_else(|| media_ops::inspect_media(source).ok().map(|i| i.volume)),
        "file" => volume_name.map(str::to_string).or_else(|| {
            let fname = source
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("Dropped File");
            Some(safe_volume_name(fname, "Dropped File"))
        }),
        "directory" => volume_name.map(str::to_string).or_else(|| {
            let stem = source
                .file_stem()
                .and_then(|s| s.to_str())
                .unwrap_or("Software");
            Some(safe_volume_name(stem, "Software"))
        }),
        _ => volume_name.map(str::to_string).or_else(|| {
            let stem = source
                .file_stem()
                .and_then(|s| s.to_str())
                .unwrap_or("Software");
            Some(safe_volume_name(stem, "Software"))
        }),
    }
}

fn hash_file_into(hasher: &mut Sha256, path: &Path) -> Result<(), String> {
    let mut fp = File::open(path).map_err(|e| format!("cannot read {}: {e}", path.display()))?;
    let mut buf = vec![0u8; 256 * 1024];
    loop {
        let n = fp.read(&mut buf).map_err(|e| e.to_string())?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(())
}

fn read_resource_fork_bytes(path: &Path) -> Vec<u8> {
    #[cfg(target_os = "macos")]
    {
        std::fs::read(path.join("..namedfork/rsrc")).unwrap_or_default()
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = path;
        Vec::new()
    }
}

fn file_mtime_secs(path: &Path) -> i64 {
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        std::fs::metadata(path).map(|m| m.mtime()).unwrap_or(0)
    }
    #[cfg(not(unix))]
    {
        std::fs::metadata(path)
            .and_then(|m| m.modified())
            .ok()
            .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
            .map(|d| d.as_secs() as i64)
            .unwrap_or(0)
    }
}

fn tool_version(bin: Option<PathBuf>, args: &[&str], label: &str) -> String {
    let Some(exe) = bin else {
        return format!("{label}:MISSING");
    };
    match Command::new(&exe)
        .args(args)
        .stdin(Stdio::null())
        .output()
    {
        Ok(out) => {
            let stdout = String::from_utf8_lossy(&out.stdout);
            let stderr = String::from_utf8_lossy(&out.stderr);
            format!("{label}:{}{}", stdout.trim(), stderr.trim())
        }
        Err(err) => format!("{label}:ERROR:{err}"),
    }
}

fn normalizer_fingerprint() -> String {
    let mut digest = Sha256::new();
    digest.update(format!("manual={NORMALIZER_VERSION_NUM}\0").as_bytes());
    digest.update(tool_version(find_unar_binary(), &["--version"], "unar").as_bytes());
    digest.update(b"\0");
    #[cfg(target_os = "macos")]
    {
        digest.update(
            tool_version(Some(PathBuf::from("/usr/bin/hdiutil")), &["help"], "hdiutil")
                .as_bytes(),
        );
        digest.update(b"\0");
    }
    format!("{:x}", digest.finalize())
}

struct LoneFileFacts {
    data_len: u64,
    rsrc_len: u64,
    rsrc_sha256: String,
    type_creator: [u8; 8],
}

fn collect_lone_file_facts(source: &Path) -> Result<LoneFileFacts, String> {
    let meta = std::fs::metadata(source).map_err(|e| e.to_string())?;
    let rsrc = read_resource_fork_bytes(source);
    let rsrc_len = rsrc.len() as u64;
    let rsrc_sha256 = format!("{:x}", Sha256::digest(&rsrc));
    let finfo = read_finder_info_32(source);
    let mut type_creator = [0u8; 8];
    type_creator.copy_from_slice(&finfo[..8]);
    Ok(LoneFileFacts {
        data_len: meta.len(),
        rsrc_len,
        rsrc_sha256,
        type_creator,
    })
}

fn verify_lone_file_image(image: &Path, name: &str, expected: &LoneFileFacts) -> Result<(), String> {
    let mut head_file = File::open(image)
        .map_err(|e| format!("{name}: could not read built disc back: {e}"))?;
    let (_, parts) = apm::parse_reader(&mut head_file)
        .map_err(|e| format!("{name}: built disc lacks valid APM: {e}"))?;
    let hfs_parts: Vec<_> = parts
        .into_iter()
        .filter(|p| p.ptype == "Apple_HFS")
        .collect();
    if hfs_parts.len() != 1 {
        return Err(format!(
            "{name}: built disc has {} Apple_HFS partitions",
            hfs_parts.len()
        ));
    }
    let part = &hfs_parts[0];
    let mut reader = FileDiskReader::open(image)?;
    let mut vol = HfsPlusVolume::open(&mut reader, part.start as u64, part.count as u64, true)?;
    let items = vol.catalog_inventory(&mut reader)?;
    let want = mac_roman::hfsplus_fold_name(name);
    let matches: Vec<_> = items
        .into_iter()
        .filter(|item| {
            !item.is_folder
                && item.parent_cnid == 2
                && mac_roman::hfsplus_fold_name(&item.name) == want
        })
        .collect();
    if matches.len() != 1 {
        return Err(format!(
            "{name}: expected one copy at the disc's root, found {}",
            matches.len()
        ));
    }
    let item = &matches[0];
    let data_len = item.data_fork.as_ref().map(|f| f.size).unwrap_or(0);
    let got_rsrc = if let Some(rf) = item.resource_fork.as_ref().filter(|f| f.size > 0) {
        let raw_fork = Fork {
            logical_size: rf.size,
            total_blocks: rf.total_blocks,
            extents: rf.extents.clone(),
        };
        let resolved = vol.resolve_fork(&mut reader, &raw_fork, item.cnid, 0xFF)?;
        vol.read_fork(&mut reader, &resolved, "lone file resource fork")?
    } else {
        Vec::new()
    };
    let mut got_type_creator = [0u8; 8];
    got_type_creator[..4].copy_from_slice(&item.file_type);
    got_type_creator[4..8].copy_from_slice(&item.file_creator);

    let mut problems = Vec::new();
    if data_len != expected.data_len {
        problems.push(format!(
            "data fork {data_len} bytes, expected {}",
            expected.data_len
        ));
    }
    let got_rsrc_sha = format!("{:x}", Sha256::digest(&got_rsrc));
    if got_rsrc.len() as u64 != expected.rsrc_len || got_rsrc_sha != expected.rsrc_sha256 {
        problems.push(format!(
            "resource fork {} bytes differs from original {}",
            got_rsrc.len(),
            expected.rsrc_len
        ));
    }
    if got_type_creator != expected.type_creator {
        problems.push(format!(
            "type/creator {:?}, expected {:?}",
            got_type_creator, expected.type_creator
        ));
    }
    if !problems.is_empty() {
        return Err(format!(
            "{name} did not arrive intact on the disc ({}), so it was not staged",
            problems.join("; ")
        ));
    }
    Ok(())
}

fn source_cache_key(source: &Path, volume_name: Option<&str>, allow_file: bool) -> Result<String, String> {
    let kind = classify_input(source, allow_file)?;
    let eff_name = effective_volume_name(source, volume_name, kind);
    let mut hasher = Sha256::new();
    hasher.update(format!("fingerprint={}\0", normalizer_fingerprint()).as_bytes());
    hasher.update(format!("kind={kind}\0").as_bytes());
    match &eff_name {
        Some(n) => hasher.update(format!("name={n:?}\0").as_bytes()),
        None => hasher.update(b"name=None\0"),
    }
    if kind == "directory" {
        for (p, is_dir) in walk_tree_no_symlinks(source)? {
            let rel = p.strip_prefix(source).unwrap_or(&p);
            if is_dir {
                hasher.update(b"dir\0");
                hasher.update(rel.to_string_lossy().as_bytes());
                hasher.update(b"\0");
            } else {
                hasher.update(b"file\0");
                hasher.update(rel.to_string_lossy().as_bytes());
                hasher.update(b"\0");
                hash_file_into(&mut hasher, &p)?;
                hasher.update(b"\0rsrc\0");
                hasher.update(&read_resource_fork_bytes(&p));
                hasher.update(b"\0finfo\0");
                hasher.update(read_finder_info_32(&p));
                hasher.update(b"\0mtime\0");
                hasher.update(file_mtime_secs(&p).to_be_bytes());
            }
        }
    } else if kind == "file" {
        let fname = source
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("");
        hasher.update(b"file\0");
        hasher.update(fname.as_bytes());
        hasher.update(b"\0");
        hash_file_into(&mut hasher, source)?;
        hasher.update(b"\0rsrc\0");
        hasher.update(&read_resource_fork_bytes(source));
        hasher.update(b"\0finfo\0");
        hasher.update(read_finder_info_32(source));
        hasher.update(b"\0mtime\0");
        hasher.update(file_mtime_secs(source).to_be_bytes());
    } else {
        hash_file_into(&mut hasher, source)?;
    }
    Ok(format!("{:x}", hasher.finalize()))
}

fn normalize_input(
    source: &Path,
    output: &Path,
    volume_name: Option<&str>,
    allow_file: bool,
    ops: Option<&StageOperations>,
    op_id: Option<&str>,
) -> Result<(), String> {
    let kind = classify_input(source, allow_file)?;
    let name = effective_volume_name(source, volume_name, kind)
        .unwrap_or_else(|| "Software".to_string());

    match kind {
        "media" => {
            if let Some(p) = output.parent() {
                std::fs::create_dir_all(p).map_err(|e| e.to_string())?;
            }
            std::fs::copy(source, output).map_err(|e| e.to_string())?;
            Ok(())
        }
        "bare-hfs" => {
            if let Some(p) = output.parent() {
                std::fs::create_dir_all(p).map_err(|e| e.to_string())?;
            }
            let hfs_bytes = std::fs::read(source).map_err(|e| e.to_string())?;
            let wrapped =
                apm::wrap_hfs_data_only(&hfs_bytes, Some(&mac_roman::encode_lossy(&name)))?;
            std::fs::write(output, &wrapped).map_err(|e| e.to_string())?;
            Ok(())
        }
        "directory" => {
            let size = plan_volume_bytes(source)?;
            mac_roman::validate_hfs_volume_name(&name)?;
            media_ops::build_native_hfsplus_from_dir(source, output, size, &name)
        }
        "file" => {
            let expected = collect_lone_file_facts(source)?;
            let tmp = output.parent().unwrap_or_else(|| Path::new(".")).join(format!(
                ".ss-file-holder-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .map(|d| d.as_nanos())
                    .unwrap_or(0)
            ));
            let holder = tmp.join("payload");
            std::fs::create_dir_all(&holder).map_err(|e| e.to_string())?;
            let fname = source
                .file_name()
                .ok_or_else(|| "invalid source file name".to_string())?;
            let fname_str = fname.to_string_lossy().into_owned();
            let dst = holder.join(fname);
            let res = (|| -> Result<(), String> {
                #[cfg(target_os = "macos")]
                {
                    let mut cmd = Command::new("/usr/bin/ditto");
                    cmd.args(["--rsrc", "--extattr"])
                        .arg(source)
                        .arg(&dst);
                    let out = spawn_cancellable_command(cmd, ops, op_id, "ditto lone file")?;
                    if !out.status.success() {
                        return Err(String::from_utf8_lossy(&out.stderr).trim().to_string());
                    }
                    if resource_fork_size(&dst) != expected.rsrc_len
                        || read_finder_info_32(&dst) != read_finder_info_32(source)
                    {
                        return Err(format!(
                            "{fname_str}: its resource fork or Finder information did not survive the copy, so it was not staged"
                        ));
                    }
                }
                #[cfg(not(target_os = "macos"))]
                {
                    std::fs::copy(source, &dst).map_err(|e| e.to_string())?;
                }
                let size = plan_volume_bytes(&holder)?;
                mac_roman::validate_hfs_volume_name(&name)?;
                media_ops::build_native_hfsplus_from_dir(&holder, output, size, &name)?;
                #[cfg(target_os = "macos")]
                if let Err(err) = verify_lone_file_image(output, &fname_str, &expected) {
                    let _ = std::fs::remove_file(output);
                    return Err(err);
                }
                Ok(())
            })();
            let _ = std::fs::remove_dir_all(&tmp);
            res
        }
        "disk-image" => {
            #[cfg(not(target_os = "macos"))]
            {
                let _ = (ops, op_id);
                Err("DMG disk image conversion requires macOS hdiutil".into())
            }
            #[cfg(target_os = "macos")]
            {
                let tmp = std::env::temp_dir().join(format!(
                    "ss-dmg-{}-{}",
                    std::process::id(),
                    std::time::SystemTime::now()
                        .duration_since(std::time::UNIX_EPOCH)
                        .map(|d| d.as_nanos())
                        .unwrap_or(0)
                ));
                std::fs::create_dir_all(&tmp).map_err(|e| e.to_string())?;
                let converted = tmp.join("disc.cdr");
                let res = (|| -> Result<(), String> {
                    let mut cmd = Command::new("/usr/bin/hdiutil");
                    cmd.args(["convert"])
                        .arg(source)
                        .args(["-format", "UDTO", "-o"])
                        .arg(&converted);
                    let out = spawn_cancellable_command(cmd, ops, op_id, "hdiutil convert")?;
                    if !out.status.success() {
                        return Err(format!(
                            "could not convert disk image {}: {}",
                            source.file_name().and_then(|s| s.to_str()).unwrap_or(""),
                            String::from_utf8_lossy(&out.stderr).trim()
                        ));
                    }
                    let ckind = classify_input(&converted, false)?;
                    if !matches!(ckind, "media" | "bare-hfs") {
                        return Err("DMG contains no supported classic Mac media".into());
                    }
                    normalize_input(&converted, output, volume_name, false, ops, op_id)
                })();
                let _ = std::fs::remove_dir_all(&tmp);
                res
            }
        }
        _ => {
            let unar = find_unar_binary()
                .ok_or_else(|| "required tool `unar` was not found".to_string())?;
            let tmp = std::env::temp_dir().join(format!(
                "ss-unpack-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .map(|d| d.as_nanos())
                    .unwrap_or(0)
            ));
            std::fs::create_dir_all(&tmp).map_err(|e| e.to_string())?;
            let res = (|| -> Result<(), String> {
                let mut cmd = Command::new(&unar);
                cmd.args(["-quiet", "-output-directory"])
                    .arg(&tmp)
                    .arg(source);
                let out = spawn_cancellable_command(cmd, ops, op_id, "unar")?;
                if !out.status.success() {
                    return Err(format!(
                        "unar failed on {}: {}",
                        source.file_name().and_then(|s| s.to_str()).unwrap_or(""),
                        String::from_utf8_lossy(&out.stderr).trim()
                    ));
                }
                let entries: Vec<PathBuf> = std::fs::read_dir(&tmp)
                    .map_err(|e| e.to_string())?
                    .filter_map(|e| e.ok().map(|x| x.path()))
                    .filter(|p| {
                        !p.file_name()
                            .and_then(|s| s.to_str())
                            .is_some_and(|n| n.starts_with('.'))
                    })
                    .collect();
                if entries.is_empty() {
                    return Err("archive unpacked to nothing".into());
                }
                let unpacked = if entries.len() == 1 && entries[0].is_dir() {
                    entries[0].clone()
                } else {
                    tmp.clone()
                };
                let size = plan_volume_bytes(&unpacked)?;
                mac_roman::validate_hfs_volume_name(&name)?;
                media_ops::build_native_hfsplus_from_dir(&unpacked, output, size, &name)
            })();
            let _ = std::fs::remove_dir_all(&tmp);
            res
        }
    }
}

pub fn stage_software(
    source: &Path,
    cache_dir: &Path,
    volume_name: Option<&str>,
    allow_file: bool,
    ops: Option<&StageOperations>,
    op_id: Option<&str>,
    mut progress: Option<ProgressSink<'_>>,
) -> Result<StagedMedia, String> {
    let key = source_cache_key(source, volume_name, allow_file)?;
    std::fs::create_dir_all(cache_dir).map_err(|e| e.to_string())?;
    let cached_img = cache_dir.join(format!("{key}.img"));
    let lock_path = cache_dir.join(format!(".{key}.lock"));
    let lock_file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(&lock_path)
        .map_err(|e| e.to_string())?;
    #[cfg(unix)]
    unsafe {
        libc::flock(lock_file.as_raw_fd(), libc::LOCK_EX);
    }

    let result = (|| -> Result<(PathBuf, bool), String> {
        if cached_img.is_file() {
            if let Some(sink) = progress.as_mut() {
                sink(StageProgress {
                    version: 1,
                    phase: "cache-hit".into(),
                    completed: None,
                    total: None,
                    item: None,
                    item_index: None,
                    item_total: None,
                });
            }
            return Ok((cached_img.clone(), true));
        }
        let partial = cache_dir.join(format!(
            ".{key}.{}.partial",
            std::process::id()
        ));
        let _ = std::fs::remove_file(&partial);
        if let Some(sink) = progress.as_mut() {
            sink(StageProgress {
                version: 1,
                phase: "prepare".into(),
                completed: None,
                total: None,
                item: None,
                item_index: None,
                item_total: None,
            });
        }
        if let Err(err) = normalize_input(source, &partial, volume_name, allow_file, ops, op_id) {
            let receipt = partial
                .parent()
                .unwrap_or_else(|| Path::new("."))
                .join(format!(".{}.native-mount.json", partial.file_name().and_then(|s| s.to_str()).unwrap_or("")));
            if std::fs::symlink_metadata(&receipt).is_err() {
                let _ = std::fs::remove_file(&partial);
            }
            return Err(err);
        }
        if let Some(sink) = progress.as_mut() {
            sink(StageProgress {
                version: 1,
                phase: "finalize".into(),
                completed: None,
                total: None,
                item: None,
                item_index: None,
                item_total: None,
            });
        }
        std::fs::rename(&partial, &cached_img).map_err(|e| {
            let _ = std::fs::remove_file(&partial);
            e.to_string()
        })?;
        Ok((cached_img.clone(), false))
    })();

    #[cfg(unix)]
    unsafe {
        libc::flock(lock_file.as_raw_fd(), libc::LOCK_UN);
    }
    drop(lock_file);

    let (staged_path, cached) = result?;
    let info = media_ops::inspect_media(&staged_path)?;
    Ok(StagedMedia {
        path: staged_path.to_string_lossy().into_owned(),
        volume: info.volume,
        cached,
        kind: info.kind,
        renamed: Vec::new(),
    })
}

// ------------------------------------------------------------------ Classic Software Catalog

struct ClassicPackage {
    id: &'static str,
    title: &'static str,
    kind: &'static str,
    credit: &'static str,
    description: &'static str,
    default_selected: bool,
    license: &'static str,
    size_bytes: Option<u64>,
    source: &'static str,
    url: &'static str,
    selectable: bool,
    sha256: Option<&'static str>,
    folder: Option<&'static str>,
    subpath: Option<&'static str>,
    publish_name: Option<&'static str>,
    app: Option<&'static str>,
    finder_identity: Option<&'static [u8; 8]>,
    support: Option<&'static [&'static str]>,
}

const CLASSIC_PACKAGES: &[ClassicPackage] = &[
    ClassicPackage {
        id: "graphicconverter",
        title: "GraphicConverter 5.9.5",
        kind: "app",
        credit: "Lemke Software",
        description: "Browse, edit, and convert images in Classic Mac OS.",
        default_selected: true,
        license: "Freeware (Classic)",
        size_bytes: Some(10810030),
        source: "publisher",
        url: "https://www.lemkesoft.org/files/old_gc/gc595usclassic.sit",
        selectable: true,
        sha256: Some("56005c56bfb01fd24ef0e67a9364f983c7380c89c567d81e8e9c10cebb1ff6a5"),
        folder: Some("GraphicConverter US Classic"),
        subpath: None,
        publish_name: None,
        app: Some("GraphicConverter Classic"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x47, 0x4b, 0x4f, 0x4e]),
        support: Some(&["Edges", "GC_Users_Guide.pdf", "Hagens GC Manual (Demo).pdf", "History.txt", "Icon\r", "Shortcuts E.pdf", "Troubleshooting.pdf"]),
    },
    ClassicPackage {
        id: "audion",
        title: "Audion 3.0.2",
        kind: "app",
        credit: "Panic",
        description: "Play audio CDs, MP3s, and other audio files.",
        default_selected: true,
        license: "Freeware",
        size_bytes: Some(2283648),
        source: "publisher",
        url: "https://download.panic.com/audion/Audion%203.0.2%209.sit.bin",
        selectable: true,
        sha256: Some("8e17da25a8e43372b074659392d12a050f61e9a3407e5aaa8d6e6a682e037264"),
        folder: Some("Audion 3.0.2a 9"),
        subpath: None,
        publish_name: None,
        app: Some("Audion 3"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x41, 0x75, 0x64, 0x6e]),
        support: Some(&["About Audion", "Audion Help", "Faces", "Playlists", "Plug-Ins", "help"]),
    },
    ClassicPackage {
        id: "maczip",
        title: "MacZip 1.06",
        kind: "app",
        credit: "Dirk Haase / Info-ZIP (via Internet Archive)",
        description: "Create and extract ZIP archives in Classic Mac OS.",
        default_selected: true,
        license: "Freeware (Info-ZIP)",
        size_bytes: Some(282906),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206993_MacZip/maczip.sit",
        selectable: true,
        sha256: Some("06c74b712c90788859219217d6e5b693222c6bf55bf4bc965021020d4b7020f7"),
        folder: Some("MacZip 1.06 final"),
        subpath: None,
        publish_name: None,
        app: Some("MacZip (FAT)"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x49, 0x5a, 0x69, 0x70]),
        support: Some(&["HISTORY.TXT", "LICENSE", "README.TXT", "ReadMe.1st", "do_cmd Example", "maczip.env"]),
    },
    ClassicPackage {
        id: "soundapp",
        title: "SoundApp 2.7.3",
        kind: "app",
        credit: "Norman Franke (via Internet Archive)",
        description: "Play and convert classic Mac audio formats (AIFF, WAV, MOD, MP3).",
        default_selected: true,
        license: "Freeware",
        size_bytes: Some(607872),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206360_SoundApp/soundappppc.sit",
        selectable: true,
        sha256: Some("e83f3fa16683b22a4bd06645d8111d792feb114d20e2b5038070f8ea2d9f8b16"),
        folder: Some("SoundAppPPC Folder"),
        subpath: None,
        publish_name: None,
        app: Some("SoundApp PPC"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x53, 0x43, 0x50, 0x4c]),
        support: Some(&["SoundApp Read Me"]),
    },
    ClassicPackage {
        id: "icab",
        title: "iCab 3.0.5",
        kind: "app",
        credit: "Alexander Clauss",
        description: "Native PowerPC web browser with HTML 4 and CSS support.",
        default_selected: false,
        license: "Shareware",
        size_bytes: Some(2406992),
        source: "publisher",
        url: "https://icab.clauss-net.de/icab/iCab305_PPC_E.sit",
        selectable: true,
        sha256: Some("268cdb76bd134666f4d104c14348bf971204f8bd7dfed804cbb776cd4c27ca5e"),
        folder: Some("iCab305_PPC_E"),
        subpath: None,
        publish_name: Some("iCab 3.0.5"),
        app: Some("iCab"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x69, 0x43, 0x41, 0x42]),
        support: Some(&["Contact", "iCab 3.0.5 (E).html"]),
    },
    ClassicPackage {
        id: "classilla",
        title: "Classilla 9.3.3",
        kind: "app",
        credit: "Cameron Kaiser / Floodgap (via Internet Archive)",
        description: "Open-source Mozilla-based web browser built for Mac OS 9.",
        default_selected: false,
        license: "Open Source (MPL/GPL/LGPL)",
        size_bytes: Some(24892003),
        source: "internet-archive",
        url: "https://archive.org/download/classilla-9.3.3/Classilla%209.3.3.sit",
        selectable: true,
        sha256: Some("ac5898c91efbec5d792d0740f4730926135926acc435f1c20c1168bf816ed1ad"),
        folder: Some("Classilla 9.3.3"),
        subpath: Some("Classilla"),
        publish_name: Some("Classilla"),
        app: Some("Classilla"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x4d, 0x4f, 0x5a, 0x5a]),
        support: None,
    },
    ClassicPackage {
        id: "resedit",
        title: "ResEdit 2.1.3",
        kind: "app",
        credit: "Apple (via Internet Archive)",
        description: "Classic Apple resource, icon, and Type/Creator editor.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(645965),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_207025_ResEdit/resedit.hqx",
        selectable: true,
        sha256: Some("ed1fd4ad22d07983857a64fee00f85cf9ce31473327320a03e3c5a7670438f10"),
        folder: Some("Apple ResEdit 2.1.3"),
        subpath: None,
        publish_name: None,
        app: Some("ResEdit 2.1.3"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x52, 0x53, 0x45, 0x44]),
        support: Some(&["About ResEdit 2.1.3", "Examples"]),
    },
    ClassicPackage {
        id: "tattletech",
        title: "TattleTech 2.84",
        kind: "app",
        credit: "John Mancino (via Internet Archive)",
        description: "Classic Mac hardware, memory, extension, and system profiler.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(385308),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_207028_TattleTech/tattletech.sit",
        selectable: true,
        sha256: Some("22844479951d7d39e9e1817ecd9fa91a2c429621a7bc72e949dffe87ba23ccd8"),
        folder: Some("TattleTech 2.84ƒ"),
        subpath: None,
        publish_name: Some("TattleTech 2.84"),
        app: Some("TattleTech 2.84"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x54, 0x74, 0x83, 0x6b]),
        support: Some(&["TattleTech 2.84 READ ME"]),
    },
    ClassicPackage {
        id: "fetch",
        title: "Fetch 4.0.3",
        kind: "app",
        credit: "Fetch Softworks (via Internet Archive)",
        description: "Classic Mac FTP client for transferring files.",
        default_selected: false,
        license: "Shareware ($25)",
        size_bytes: Some(1310958),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206633_Fetch/fetchftp.sit",
        selectable: true,
        sha256: Some("4ab5c3cb0138ffa04c14d160a487b4406c93f72fbd1c5ec8d2957c0b528e1c59"),
        folder: Some("Fetch 4.0.3 Folder"),
        subpath: None,
        publish_name: Some("Fetch 4.0.3"),
        app: Some("Fetch 4.0.3"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x46, 0x54, 0x43, 0x68]),
        support: Some(&["Fetch 4.0.3 ReadMe", "Fetch Example Scripts"]),
    },
    ClassicPackage {
        id: "tex-edit",
        title: "Tex-Edit 2.7.2",
        kind: "app",
        credit: "Tom Bender",
        description: "Lightweight classic styled-text editor for Mac OS 9.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(263703),
        source: "publisher",
        url: "https://www.tex-edit.com/software/tex-edit2.7.2.sit.hqx",
        selectable: true,
        sha256: Some("7c6d6e433b0abb38a5a527d9f2adba36ca078ff7c63259501d8b5f7d1efe20ff"),
        folder: Some("Tex-Edit 2.7.2"),
        subpath: None,
        publish_name: None,
        app: Some("Tex-Edit"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x4c, 0x54, 0x42, 0x42, 0x35]),
        support: Some(&["ASCII Fonts", "Revision History", "Tex-Edit Reference", "Welcome to Tex-Edit!"]),
    },
    ClassicPackage {
        id: "theme-glassworks-granite",
        title: "GlassWorks Granite 1.0",
        kind: "theme",
        credit: "Riverbed Software (via Internet Archive)",
        description: "Glossy graphite/granite native Appearance theme. No restart needed.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(727492),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204262_GlassWorks_Granite/gwgranite.hqx",
        selectable: true,
        sha256: Some("fb5218176af2fae1aa1e178ebdc8d6031b4bcd00a914e0aef622554cbef42ce0"),
        folder: Some("GlassWorks Granite"),
        subpath: None,
        publish_name: None,
        app: Some("GlassWorks Granite"),
        finder_identity: Some(&[0x74, 0x68, 0x6d, 0x65, 0x52, 0x42, 0x53, 0x57]),
        support: None,
    },
    ClassicPackage {
        id: "theme-aerial",
        title: "Aerial 1.1",
        kind: "theme",
        credit: "Aisys (via Internet Archive)",
        description: "Clean, crisp native Appearance Manager theme. No restart needed.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(1409657),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204260_Aerial/aerial.hqx",
        selectable: true,
        sha256: Some("3369ed80e323c2c6edaa7550e967bf400d5396c5d23368765b3e355d814c6b42"),
        folder: Some("aerial1.1 Folder"),
        subpath: Some("put in Themes folder"),
        publish_name: None,
        app: Some("Aerial"),
        finder_identity: Some(&[0x74, 0x68, 0x6d, 0x65, 0x61, 0x69, 0x73, 0x79]),
        support: None,
    },
    ClassicPackage {
        id: "theme-tubular-sky",
        title: "Tubular Sky Paper 1.0",
        kind: "theme",
        credit: "Laine D. Lee / Eric Lob (via Internet Archive)",
        description: "Paper native theme with OS X-style traffic-light window controls.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(451165),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204276_Tubular_Sky/TubularSky.hqx",
        selectable: true,
        sha256: Some("c1fdcacdcba4b580aa5a50a217c6627566bbb54904c550b7125e462ff7b79f87"),
        folder: Some("Tubular_Sky_Paper"),
        subpath: None,
        publish_name: None,
        app: Some("Tubular Sky Paper"),
        finder_identity: Some(&[0x74, 0x68, 0x6d, 0x65, 0x6a, 0x74, 0x68, 0x6d]),
        support: None,
    },
    ClassicPackage {
        id: "theme-blueberry-paper",
        title: "Blueberry Paper 1.0",
        kind: "theme",
        credit: "Laine D. Lee / Eric Lob (via Internet Archive)",
        description: "iMac Blueberry Paper native Appearance theme. No restart needed.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(211798),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204270_Blueberry_Paper/blueberry.hqx",
        selectable: true,
        sha256: Some("ffb6f8eadc1d3f535eb37dcc23fb7a3e8f49f2bcec4846db0f0b552345156860"),
        folder: Some("blueberry_paper Folder"),
        subpath: None,
        publish_name: None,
        app: Some("Blueberry Paper"),
        finder_identity: Some(&[0x74, 0x68, 0x6d, 0x65, 0x6a, 0x74, 0x68, 0x6d]),
        support: None,
    },
    ClassicPackage {
        id: "theme-canditech",
        title: "CandiTech 1.0",
        kind: "theme",
        credit: "Dennis Norrgard / MacThemes (via Internet Archive)",
        description: "High-contrast purple-tech native theme with multiple variations.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(258765),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204268_CandiTech/CandiTech.hqx",
        selectable: true,
        sha256: Some("e35dd5a2633b72ca23625e3294e0054d40371607cf6970e5f22fd20c1f8c88c6"),
        folder: Some("CandiTech"),
        subpath: None,
        publish_name: None,
        app: Some("CandiTech"),
        finder_identity: Some(&[0x74, 0x68, 0x6d, 0x65, 0x54, 0x48, 0x45, 0x4d]),
        support: None,
    },
    ClassicPackage {
        id: "theme-dsg",
        title: "DSG Theme 1.0",
        kind: "theme",
        credit: "DS Group (via Internet Archive)",
        description: "Dark futuristic metallic chrome native Appearance theme.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(192189),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204259_DSGTheme/DSGTheme.hqx",
        selectable: true,
        sha256: Some("ed4a79c6aa67724420a2217ce0a765a180e75797202f729020a4c1ae91d2822e"),
        folder: Some("DSGTheme"),
        subpath: None,
        publish_name: None,
        app: Some("DSG Theme"),
        finder_identity: Some(&[0x74, 0x68, 0x6d, 0x65, 0x44, 0x53, 0x47, 0x74]),
        support: None,
    },
    ClassicPackage {
        id: "finderpop",
        title: "FinderPop 1.9.2",
        kind: "control-panel",
        credit: "Turlough O'Connor (via Internet Archive)",
        description: "Adds contextual menu shortcuts and a click-and-hold launcher. Restart required.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(549879),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206891_FinderPop/finderpop.hqx",
        selectable: true,
        sha256: Some("a42ab23c46dabbcce975cabcecdf631e1bcd92e8a87a2a2a855804785e2c11b3"),
        folder: Some("FinderPop192"),
        subpath: None,
        publish_name: None,
        app: Some("FinderPop"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x63, 0x73, 0x70, 0x58]),
        support: None,
    },
    ClassicPackage {
        id: "power-windows",
        title: "Power Windows 2.4.5",
        kind: "control-panel",
        credit: "Gregory D. Landweber (via Internet Archive)",
        description: "Drag live window contents with translucent window dragging. Restart required.",
        default_selected: false,
        license: "Shareware ($10)",
        size_bytes: Some(114538),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206915_Power_Windows/powerwindows.hqx",
        selectable: true,
        sha256: Some("5b9674bee86e4bf872444dc2ca0838710e058fc0faec1b97040d5fb4afd5bc64"),
        folder: Some("Power Windows 2.4.5"),
        subpath: None,
        publish_name: None,
        app: Some("Power Windows"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x70, 0x57, 0x69, 0x6e]),
        support: None,
    },
    ClassicPackage {
        id: "smoothtype",
        title: "SmoothType 2.3.1",
        kind: "control-panel",
        credit: "Gregory D. Landweber (via Internet Archive)",
        description: "Anti-aliased text rendering for TrueType and Type 1 fonts. Restart required.",
        default_selected: false,
        license: "Shareware ($10)",
        size_bytes: Some(81750),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204300_SmoothType/smoothtype.sit",
        selectable: true,
        sha256: Some("de13b873fd22aa2229705e4a325e7fa623e1924eb7117a0123b2f14f05ba787c"),
        folder: Some("SmoothType 2.3.1"),
        subpath: None,
        publish_name: None,
        app: Some("SmoothType"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x67, 0x72, 0x65, 0x67]),
        support: None,
    },
    ClassicPackage {
        id: "smart-scroll",
        title: "Smart Scroll 3.7.3",
        kind: "control-panel",
        credit: "Marc Moini (via Internet Archive)",
        description: "Proportional thumbs, live scrolling, double arrows, and scroll speed control for legacy and OS 9 apps. Restart required.",
        default_selected: false,
        license: "Shareware",
        size_bytes: Some(205423),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206900_Smart_Scroll/smartscroll.hqx",
        selectable: true,
        sha256: Some("a87f8907da0b97d8b905f0a9fcd8fada4ea19f3ee7f074194ceb8246793adce2"),
        folder: Some("Smart Scroll 3.7.3"),
        subpath: None,
        publish_name: None,
        app: Some("Smart Scroll"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x4d, 0x4d, 0x42, 0x32]),
        support: None,
    },
    ClassicPackage {
        id: "window-monkey",
        title: "Window Monkey 1.3.1",
        kind: "control-panel",
        credit: "Tiger Technologies (via Internet Archive)",
        description: "Adds a universal Window menu to every app and custom Finder window backgrounds. Restart required.",
        default_selected: false,
        license: "Shareware ($19.95)",
        size_bytes: Some(635865),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_204229_Window_Monkey/windowmonkey.sit",
        selectable: true,
        sha256: Some("2287f48a33304f7a1ffcd648d73f5e1780a5fa6f572a30877460f66b1cba9eeb"),
        folder: Some("Window Monkey 1.3.1"),
        subpath: None,
        publish_name: None,
        app: Some("Window Monkey"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x50, 0x6f, 0x63, 0x6f]),
        support: None,
    },
    ClassicPackage {
        id: "behierarchic",
        title: "BeHierarchic 4.2",
        kind: "control-panel",
        credit: "Fabien Octave (via Internet Archive)",
        description: "Supercharges the Apple Menu with deep hierarchical browsing and recent items. Restart required.",
        default_selected: false,
        license: "Shareware ($10)",
        size_bytes: Some(424469),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_207287_BeHierarchic/behierarchic.hqx",
        selectable: true,
        sha256: Some("0c26bec996945ea51a09c4a0209d269082be36010d346a3c48e3a1279d6744b4"),
        folder: Some("BeHierarchic4.2"),
        subpath: None,
        publish_name: None,
        app: Some("BeHierarchic"),
        finder_identity: Some(&[0x41, 0x50, 0x50, 0x43, 0x42, 0x65, 0x48, 0x72]),
        support: None,
    },
    ClassicPackage {
        id: "dialog-view",
        title: "Dialog View 2.3.3",
        kind: "control-panel",
        credit: "James W. Walker (via Internet Archive)",
        description: "Resizes and customizes legacy System 7 Standard File Open/Save dialogs. Restart required.",
        default_selected: false,
        license: "Shareware ($10)",
        size_bytes: Some(144691),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206912_Dialog_View/dialogview.sit",
        selectable: true,
        sha256: Some("63a38e6092f9b0abe6390bef1e0378f73e42fdf0dd90dc8184f0abcf9af30917"),
        folder: Some("Dialog View 2.3.3 ƒ"),
        subpath: None,
        publish_name: None,
        app: Some("Dialog View"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x44, 0x6c, 0x67, 0x56]),
        support: None,
    },
    ClassicPackage {
        id: "okey-dokey-pro",
        title: "Okey Dokey Pro 2.0.3",
        kind: "control-panel",
        credit: "Dan Walkowski (via Internet Archive)",
        description: "Automatically presses the default button in modal dialogs after a short delay. Restart required.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(29873),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206895_Okey_Dokey_Pro/okeydokeypro.sit",
        selectable: true,
        sha256: Some("c90dfd710625e6c5fe42165d5246ae8ef72b96a26a1b9198d9a741776ac78340"),
        folder: Some("Okey Dokey Pro 2 Folder"),
        subpath: None,
        publish_name: None,
        app: Some("Okey Dokey Pro"),
        finder_identity: Some(&[0x63, 0x64, 0x65, 0x76, 0x4f, 0x4b, 0x45, 0x59]),
        support: None,
    },
    ClassicPackage {
        id: "smaller-font-smoothing",
        title: "SmallerFontSmoothing 1.0.1",
        kind: "extension",
        credit: "Steven Bytnar (via Internet Archive)",
        description: "Freeware patch allowing Mac OS 9's native font smoothing below 12 pt. Restart required.",
        default_selected: false,
        license: "Freeware",
        size_bytes: Some(57147),
        source: "internet-archive",
        url: "https://archive.org/download/tucows_206979_SmallerFontSmoothing/smallerfontsmoothing.sit",
        selectable: true,
        sha256: Some("100e123315d41804bd9d4599a0472b2908bfde1b43ee50deaa14135982bee509"),
        folder: Some("SmallerFontSmoothing"),
        subpath: None,
        publish_name: None,
        app: Some("SmallerFontSmoothing"),
        finder_identity: Some(&[0x49, 0x4e, 0x49, 0x54, 0x46, 0x6e, 0x74, 0x48]),
        support: None,
    },
    ClassicPackage {
        id: "carbonlib",
        title: "CarbonLib 1.6.1",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Latest Carbon compatibility library for Mac OS 9. Download manually to update System Folder:Extensions.",
        default_selected: false,
        license: "Freeware (Apple)",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/carbonlib",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "liteswitch",
        title: "LiteSwitch 1.6",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Alt-Tab / Command-Tab style graphical application switcher for Mac OS 9.",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/liteswitch",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "bbedit-lite",
        title: "BBEdit Lite 6.1.2",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Classic programmer and plain-text editor (ships as a self-mounting image).",
        default_selected: false,
        license: "Freeware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/bbedit-lite-612",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "snitch",
        title: "Snitch 2.6.5",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Edit file Type, Creator, and Finder flags directly inside Finder's Get Info window (installer).",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/snitch",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "default-folder",
        title: "Default Folder 3.1.5",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Enhances legacy and Navigation Services Open/Save dialogs with Favorites and Recent folders (installer).",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/default-folder",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "kaleidoscope",
        title: "Kaleidoscope 2.3.1",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Classic full UI theme engine with thousands of community schemes (installer).",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/kaleidoscope",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "dragthing",
        title: "DragThing",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Beloved classic Mac dock and launcher. DragThing 2.9 installs on stock Mac OS 9; DragThing 4.6.1 requires CarbonLib 1.6+.",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/dragthing",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "action-files",
        title: "ACTION Files 1.5.4",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Replaces legacy System 7 Open/Save dialogs with resizable Platinum file browsers (installer).",
        default_selected: false,
        license: "Commercial",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/action-files",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "action-menus",
        title: "ACTION Menus 1.0.3",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Customizable menus, color-coded items, and hierarchical Apple menu tools (installer).",
        default_selected: false,
        license: "Commercial",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/action-menus",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "scrollability",
        title: "Scrollability",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Adds Photoshop-style grabber-hand scrolling to classic Mac OS 8/9 applications.",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/scrollability",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "popchar",
        title: "PopChar",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Quick menu-bar corner palette for inserting special MacRoman characters and symbols.",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/popchar",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
    ClassicPackage {
        id: "snapz-pro-2",
        title: "Snapz Pro 2",
        kind: "link-out",
        credit: "Hosted by Macintosh Garden",
        description: "Classic Mac OS screenshot and QuickTime screen recording utility.",
        default_selected: false,
        license: "Shareware",
        size_bytes: None,
        source: "macintosh-garden",
        url: "http://macintoshgarden.org/apps/snapz-pro-2",
        selectable: false,
        sha256: None,
        folder: None,
        subpath: None,
        publish_name: None,
        app: None,
        finder_identity: None,
        support: None,
    },
];

pub fn list_classic_software() -> Vec<ClassicSoftwareEntry> {
    CLASSIC_PACKAGES
        .iter()
        .map(|p| ClassicSoftwareEntry {
            id: p.id.to_string(),
            title: p.title.to_string(),
            kind: p.kind.to_string(),
            credit: p.credit.to_string(),
            description: p.description.to_string(),
            default_selected: p.default_selected,
            license: p.license.to_string(),
            size_bytes: p.size_bytes,
            source: p.source.to_string(),
            url: p.url.to_string(),
            selectable: p.selectable,
        })
        .collect()
}

fn validate_classic_basename(name: &str, label: &str) -> Result<String, String> {
    if name.is_empty()
        || name == "."
        || name == ".."
        || name.chars().any(|c| matches!(c, '/' | ':' | '\\' | '|'))
    {
        return Err(format!("{label}: invalid classic Mac basename {name:?}"));
    }
    let encoded = mac_roman::encode_strict(name)
        .map_err(|e| format!("{label}: basename {name:?} cannot be represented in MacRoman: {e}"))?;
    if encoded.is_empty() || encoded.len() > 31 {
        return Err(format!(
            "{label}: basename {name:?} exceeds 31 MacRoman bytes"
        ));
    }
    if encoded.iter().any(|&b| b < 0x20 || b == 0x7F) {
        return Err(format!(
            "{label}: basename {name:?} contains control characters"
        ));
    }
    Ok(name.to_string())
}

#[cfg(target_os = "macos")]
fn read_finder_info_32(path: &Path) -> [u8; 32] {
    use std::ffi::CString;
    use std::os::unix::ffi::OsStrExt;
    let mut buf = [0u8; 32];
    if let Ok(c_path) = CString::new(path.as_os_str().as_bytes()) {
        let name = CString::new("com.apple.FinderInfo").unwrap();
        let n = unsafe {
            libc::getxattr(
                c_path.as_ptr(),
                name.as_ptr(),
                buf.as_mut_ptr() as *mut libc::c_void,
                buf.len(),
                0,
                0,
            )
        };
        if n < 0 {
            buf.fill(0);
        }
    }
    buf
}

#[cfg(not(target_os = "macos"))]
fn read_finder_info_32(_path: &Path) -> [u8; 32] {
    [0u8; 32]
}

#[cfg(target_os = "macos")]
fn write_classic_file(
    dest: &Path,
    data_fork: &[u8],
    rsrc_fork: &[u8],
    finder_info: &[u8; 32],
) -> Result<(), String> {
    std::fs::write(dest, data_fork).map_err(|e| e.to_string())?;
    if !rsrc_fork.is_empty() {
        std::fs::write(dest.join("..namedfork/rsrc"), rsrc_fork).map_err(|e| e.to_string())?;
    }
    let hex_str: String = finder_info.iter().map(|b| format!("{b:02x}")).collect();
    let out = Command::new("/usr/bin/xattr")
        .args(["-wx", "com.apple.FinderInfo", &hex_str])
        .arg(dest)
        .output()
        .map_err(|e| format!("xattr failed: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "could not set FinderInfo on {}: {}",
            dest.display(),
            String::from_utf8_lossy(&out.stderr).trim()
        ));
    }
    Ok(())
}

#[cfg(not(target_os = "macos"))]
fn write_classic_file(
    dest: &Path,
    data_fork: &[u8],
    _rsrc_fork: &[u8],
    _finder_info: &[u8; 32],
) -> Result<(), String> {
    std::fs::write(dest, data_fork).map_err(|e| e.to_string())
}

fn resource_fork_finder_flags_hi(rsrc_fork: &[u8]) -> u8 {
    let Ok(parsed) = hfs_classic::parse_resource_fork(rsrc_fork) else {
        return 0;
    };
    let mut flags_hi = 0u8;
    if parsed.keys().any(|(t, _)| t == "BNDL") {
        flags_hi |= 0x20;
    }
    if parsed.contains_key(&("ICN#".to_string(), -16455)) {
        flags_hi |= 0x04;
    }
    flags_hi
}

fn write_macbinary_app(macbinary: &[u8], dest: &Path) -> Result<(), String> {
    if macbinary.len() < 128 || macbinary[0] != 0 || !(1..=63).contains(&macbinary[1]) {
        return Err("launcher is not a valid MacBinary file".into());
    }
    let ftype = &macbinary[65..69];
    let creator = &macbinary[69..73];
    if ftype != b"APPL" {
        return Err(format!("launcher MacBinary must have type APPL"));
    }
    let dlen = u32::from_be_bytes([macbinary[83], macbinary[84], macbinary[85], macbinary[86]]) as usize;
    let rlen = u32::from_be_bytes([macbinary[87], macbinary[88], macbinary[89], macbinary[90]]) as usize;
    let sec_len = if macbinary[122] >= 129 {
        u16::from_be_bytes([macbinary[120], macbinary[121]]) as usize
    } else {
        0
    };
    let data_off = 128 + sec_len.div_ceil(128) * 128;
    let rsrc_off = data_off + dlen.div_ceil(128) * 128;
    if data_off + dlen > macbinary.len() || rsrc_off + rlen > macbinary.len() {
        return Err("launcher MacBinary is truncated".into());
    }
    let data_fork = &macbinary[data_off..data_off + dlen];
    let rsrc_fork = &macbinary[rsrc_off..rsrc_off + rlen];
    if rsrc_fork.is_empty() {
        return Err("launcher MacBinary has an empty resource fork".into());
    }
    let flags_hi = macbinary[73] | resource_fork_finder_flags_hi(rsrc_fork);
    let flags_lo = if macbinary[122] >= 129 { macbinary[101] } else { 0 };
    let mut finder_info = [0u8; 32];
    finder_info[0..4].copy_from_slice(ftype);
    finder_info[4..8].copy_from_slice(creator);
    finder_info[8] = flags_hi;
    finder_info[9] = flags_lo;
    write_classic_file(dest, data_fork, rsrc_fork, &finder_info)
}

fn extract_launcher_from_template(template_img: &Path, dest: &Path) -> Result<(), String> {
    let mut file = File::open(template_img)
        .map_err(|e| format!("guest-tools template not found {}: {e}", template_img.display()))?;
    let (_, parts) = apm::parse_reader(&mut file)
        .map_err(|e| format!("invalid guest-tools template {}: {e}", template_img.display()))?;
    let hfs_parts: Vec<_> = parts.into_iter().filter(|p| p.ptype == "Apple_HFS").collect();
    if hfs_parts.len() != 1 {
        return Err(format!(
            "expected 1 Apple_HFS partition in {}, found {}",
            template_img.display(),
            hfs_parts.len()
        ));
    }
    let part = &hfs_parts[0];
    let mut reader = FileDiskReader::open(template_img)?;
    let mut vol = HfsClassicVolume::open(
        &mut reader,
        part.start as u64 * 512,
        Some(part.count as u64 * 512),
    )?;
    let (files, _) = vol.catalog_records(&mut reader)?;
    let mut found = None;
    for rec in files {
        let path = vol.path_of(&mut reader, rec.parent, &rec.name)?;
        if path == ["Get Classic Software", "Get Classic Software"] {
            found = Some(rec);
            break;
        }
    }
    let rec = found.ok_or_else(|| {
        format!(
            "Get Classic Software not found in guest-tools template {}",
            template_img.display()
        )
    })?;
    let data_fork = vol.read_fork(&mut reader, &rec, false)?;
    let rsrc_fork = vol.read_fork(&mut reader, &rec, true)?;
    if &rec.ftype != b"APPL" || rsrc_fork.is_empty() {
        return Err(format!(
            "invalid Get Classic Software metadata in {}",
            template_img.display()
        ));
    }
    let mut finder_info = [0u8; 32];
    finder_info[0..4].copy_from_slice(&rec.ftype);
    finder_info[4..8].copy_from_slice(&rec.creator);
    finder_info[8..10].copy_from_slice(&rec.fd_flags.to_be_bytes());
    write_classic_file(dest, &data_fork, &rsrc_fork, &finder_info)
}

fn find_dev_classic_launcher() -> Option<PathBuf> {
    #[cfg(any(test, debug_assertions))]
    {
        if let Some(root) = crate::runtime_repo_root() {
            let cand = root.join("SheepShaver/build/guest-tools/launcher/GetClassicSoftware.bin");
            if cand.is_file() {
                return Some(cand);
            }
        }
    }
    None
}

pub fn stage_classic_software(
    ids: &[String],
    cache_dir: &Path,
    template: Option<&Path>,
    ops: Option<&StageOperations>,
    op_id: Option<&str>,
    mut progress: Option<ProgressSink<'_>>,
) -> Result<StagedMedia, String> {
    if !cfg!(target_os = "macos") {
        return Err("preparing Classic Software requires macOS".into());
    }
    if ids.is_empty() {
        return Err("no Classic Software packages selected".into());
    }
    let mut selected = Vec::new();
    let mut seen = HashSet::new();
    for id in ids {
        let pkg = CLASSIC_PACKAGES
            .iter()
            .find(|p| p.id == id)
            .ok_or_else(|| format!("unknown Classic Software package id: {id:?}"))?;
        if !pkg.selectable || pkg.kind == "link-out" {
            return Err(format!(
                "{}: link-out entry cannot be downloaded automatically ({})",
                pkg.id, pkg.url
            ));
        }
        if seen.insert(pkg.id) {
            selected.push(pkg);
        }
    }
    let unar = find_unar_binary()
        .ok_or_else(|| "required tool `unar` was not found".to_string())?;
    std::fs::create_dir_all(cache_dir).map_err(|e| e.to_string())?;

    let downloads_dir = cache_dir.join("classic-software-downloads");
    std::fs::create_dir_all(&downloads_dir).map_err(|e| e.to_string())?;

    let tmp_root = cache_dir.join(format!(
        ".classic-stage-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0)
    ));
    let disc_root = tmp_root.join("Classic Software");
    let payload = disc_root.join("Classic Software Payload");
    std::fs::create_dir_all(&payload).map_err(|e| e.to_string())?;

    let res = (|| -> Result<StagedMedia, String> {
        let launcher_dest = disc_root.join("Get Classic Software");
        if let Some(tpl) = template {
            extract_launcher_from_template(tpl, &launcher_dest)?;
        } else if let Some(dev_bin) = find_dev_classic_launcher() {
            let bytes = std::fs::read(&dev_bin).map_err(|e| e.to_string())?;
            write_macbinary_app(&bytes, &launcher_dest)?;
        } else {
            return Err(
                "Get Classic Software launcher not found; guest-tools template is missing".into(),
            );
        }

        let mut readme_lines = vec![
            "SheepStation Classic Software".to_string(),
            String::new(),
            "Double-click \"Get Classic Software\" to install the selected software".to_string(),
            "onto your Mac OS 9 startup disk.".to_string(),
            String::new(),
            "Control panels and extensions require a restart after installation.".to_string(),
            String::new(),
            "Included on this disc:".to_string(),
        ];
        for pkg in &selected {
            readme_lines.push(format!(
                "- {} ({}) - {} [{}]",
                pkg.title, pkg.kind, pkg.credit, pkg.license
            ));
            readme_lines.push(format!("  {}", pkg.description));
        }
        readme_lines.push(String::new());
        readme_lines.push("Prepared by SheepStation on your host Mac.".to_string());
        let readme_bytes = mac_roman::encode_lossy(&(readme_lines.join("\r") + "\r"));
        let mut text_finfo = [0u8; 32];
        text_finfo[0..8].copy_from_slice(b"TEXTttxt");
        write_classic_file(&disc_root.join("Read Me"), &readme_bytes, &[], &text_finfo)?;

        let mut rows = vec!["SHEEPSTATION-CLASSIC-SOFTWARE/1".to_string()];
        let total_pkgs = selected.len() as u64;
        for (idx, pkg) in selected.iter().enumerate() {
            let item_no = (idx + 1) as u64;
            let expected_sha = pkg
                .sha256
                .ok_or_else(|| format!("{}: missing sha256", pkg.title))?;
            let folder_name = pkg
                .folder
                .ok_or_else(|| format!("{}: missing folder", pkg.title))?;
            let app_name = pkg
                .app
                .ok_or_else(|| format!("{}: missing app", pkg.title))?;
            let finder_id = pkg
                .finder_identity
                .ok_or_else(|| format!("{}: missing finder_identity", pkg.title))?;

            let archive_name = pkg.url.rsplit('/').next().unwrap_or("archive.sit");
            let cached = downloads_dir.join(format!("{}-{}-{archive_name}", pkg.id, &expected_sha[..12]));
            if !(cached.is_file() && sha256_file(&cached)? == expected_sha) {
                if let Some(sink) = progress.as_mut() {
                    sink(StageProgress {
                        version: 1,
                        phase: "fetch".into(),
                        completed: Some(0),
                        total: pkg.size_bytes,
                        item: Some(pkg.title.to_string()),
                        item_index: Some(item_no),
                        item_total: Some(total_pkgs),
                    });
                }
                let partial = downloads_dir.join(format!(
                    ".{}.{}.partial",
                    pkg.id,
                    std::process::id()
                ));
                let _ = std::fs::remove_file(&partial);
                if let Err(err) = download_url(pkg.url, &partial, ops, op_id, pkg.title) {
                    let _ = std::fs::remove_file(&partial);
                    return Err(err);
                }
                let got_sha = sha256_file(&partial)?;
                if got_sha != expected_sha {
                    let _ = std::fs::remove_file(&partial);
                    return Err(format!(
                        "{}: checksum mismatch (expected {expected_sha}, got {got_sha})",
                        pkg.title
                    ));
                }
                std::fs::rename(&partial, &cached).map_err(|e| e.to_string())?;
            }

            if let Some(sink) = progress.as_mut() {
                sink(StageProgress {
                    version: 1,
                    phase: "prepare".into(),
                    completed: None,
                    total: None,
                    item: Some(pkg.title.to_string()),
                    item_index: Some(item_no),
                    item_total: Some(total_pkgs),
                });
            }

            let pkg_work = tmp_root.join(format!("pkg-{idx}"));
            let extracted = pkg_work.join("extracted");
            std::fs::create_dir_all(&extracted).map_err(|e| e.to_string())?;
            let unpack_input = pkg_work.join(archive_name);
            if std::fs::hard_link(&cached, &unpack_input).is_err() {
                std::fs::copy(&cached, &unpack_input).map_err(|e| e.to_string())?;
            }
            let mut cmd = Command::new(&unar);
            cmd.args(["-quiet", "-output-directory"])
                .arg(&extracted)
                .arg(&unpack_input);
            let out = spawn_cancellable_command(cmd, ops, op_id, &format!("unar {}", pkg.title))?;
            if !out.status.success() {
                return Err(format!(
                    "{}: unar failed: {}",
                    pkg.title,
                    String::from_utf8_lossy(&out.stderr).trim()
                ));
            }
            let folder = extracted.join(folder_name);
            let folder_meta = std::fs::symlink_metadata(&folder)
                .map_err(|_| format!("{}: unexpected archive layout", pkg.title))?;
            if folder_meta.file_type().is_symlink() || !folder_meta.is_dir() {
                return Err(format!("{}: unexpected archive layout", pkg.title));
            }
            let target_dir = if let Some(sub) = pkg.subpath {
                let candidate = folder.join(sub);
                let sub_meta = std::fs::symlink_metadata(&candidate)
                    .map_err(|_| format!("{}: missing subfolder", pkg.title))?;
                if sub_meta.file_type().is_symlink() || !sub_meta.is_dir() {
                    return Err(format!("{}: missing subfolder", pkg.title));
                }
                candidate
            } else {
                folder.clone()
            };
            let _ = std::fs::remove_file(target_dir.join(".DS_Store"));

            if matches!(pkg.kind, "control-panel" | "extension" | "theme") {
                let item = target_dir.join(app_name);
                if !item.is_file() {
                    return Err(format!("{}: missing {} {app_name:?}", pkg.title, pkg.kind));
                }
                let finfo = read_finder_info_32(&item);
                if &finfo[..8] != finder_id || resource_fork_size(&item) == 0 {
                    return Err(format!(
                        "{}: missing {} Finder info or resource fork",
                        pkg.title, pkg.kind
                    ));
                }
                let tname = validate_classic_basename(pkg.publish_name.unwrap_or(app_name), pkg.title)?;
                std::fs::rename(&item, payload.join(&tname)).map_err(|e| e.to_string())?;
                rows.push(format!(
                    "1|{}|{tname}|{}|{}|{}",
                    pkg.kind, pkg.title, pkg.credit, pkg.description
                ));
            } else {
                let app = target_dir.join(app_name);
                if !app.is_file() {
                    return Err(format!("{}: missing application {app_name:?}", pkg.title));
                }
                let finfo = read_finder_info_32(&app);
                if &finfo[..8] != finder_id || resource_fork_size(&app) == 0 {
                    return Err(format!(
                        "{}: missing application Finder info or resource fork",
                        pkg.title
                    ));
                }
                if let Some(sup) = pkg.support {
                    for req in sup {
                        if std::fs::symlink_metadata(target_dir.join(req)).is_err() {
                            return Err(format!(
                                "{}: missing expected support item {req:?}",
                                pkg.title
                            ));
                        }
                    }
                    let keep: HashSet<&str> =
                        std::iter::once(app_name).chain(sup.iter().copied()).collect();
                    for entry in std::fs::read_dir(&target_dir).map_err(|e| e.to_string())?.flatten() {
                        let name = entry.file_name();
                        let name_s = name.to_string_lossy();
                        if !keep.contains(name_s.as_ref()) {
                            let p = entry.path();
                            if p.is_dir() {
                                let _ = std::fs::remove_dir_all(&p);
                            } else {
                                let _ = std::fs::remove_file(&p);
                            }
                        }
                    }
                }
                let _ = std::fs::remove_file(target_dir.join(".DS_Store"));
                let tname = validate_classic_basename(
                    pkg.publish_name.unwrap_or(
                        target_dir
                            .file_name()
                            .and_then(|s| s.to_str())
                            .unwrap_or(app_name),
                    ),
                    pkg.title,
                )?;
                std::fs::rename(&target_dir, payload.join(&tname)).map_err(|e| e.to_string())?;
                rows.push(format!(
                    "1|app|{tname}|{}|{}|{}",
                    pkg.title, pkg.credit, pkg.description
                ));
            }
        }

        let idx_bytes = mac_roman::encode_lossy(&(rows.join("\r") + "\r"));
        std::fs::write(payload.join("Classic Software Index"), &idx_bytes)
            .map_err(|e| e.to_string())?;

        stage_software(
            &disc_root,
            cache_dir,
            Some("Classic Software"),
            false,
            ops,
            op_id,
            progress,
        )
    })();

    let _ = std::fs::remove_dir_all(&tmp_root);
    res
}

// ------------------------------------------------------------------ Host Runs Census

fn read_kv_file(path: &Path) -> BTreeMap<String, String> {
    let mut map = BTreeMap::new();
    let Ok(text) = std::fs::read_to_string(path) else {
        return map;
    };
    for line in text.lines() {
        if let Some((k, v)) = line.split_once('=') {
            map.insert(k.to_string(), v.to_string());
        }
    }
    map
}

#[cfg(unix)]
fn pid_alive_not_zombie(pid: u32) -> bool {
    if pid == 0 {
        return false;
    }
    let alive = unsafe { libc::kill(pid as libc::pid_t, 0) } == 0
        || std::io::Error::last_os_error().raw_os_error() == Some(libc::EPERM);
    if !alive {
        return false;
    }
    let Ok(out) = Command::new("ps")
        .args(["-p", &pid.to_string(), "-o", "stat="])
        .output()
    else {
        return true;
    };
    let stat = String::from_utf8_lossy(&out.stdout);
    !stat.trim_start().starts_with('Z')
}

#[cfg(not(unix))]
fn pid_alive_not_zombie(_pid: u32) -> bool {
    false
}

fn env_value_from_record(record: &str, key: &str) -> Option<String> {
    let needle = format!("{key}=");
    let mut best: Option<String> = None;
    let bytes = record.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        let at_token_start = i == 0 || bytes[i - 1] == b' ';
        if at_token_start && record[i..].starts_with(&needle) {
            let val_start = i + needle.len();
            let mut j = val_start;
            while j < bytes.len() {
                if bytes[j] == b' ' {
                    // Check if next token starts with `[A-Za-z_][A-Za-z0-9_]*=`
                    let rest = &record[j + 1..];
                    if let Some(eq) = rest.find('=') {
                        let cand = &rest[..eq];
                        let valid = !cand.is_empty()
                            && cand
                                .bytes()
                                .enumerate()
                                .all(|(idx, b)| {
                                    if idx == 0 {
                                        b.is_ascii_alphabetic() || b == b'_'
                                    } else {
                                        b.is_ascii_alphanumeric() || b == b'_'
                                    }
                                });
                        if valid {
                            break;
                        }
                    }
                }
                j += 1;
            }
            best = Some(record[val_start..j].to_string());
        }
        i += 1;
    }
    best
}

fn read_last_log_line(path: &Path, width: usize) -> String {
    use std::io::{Seek, SeekFrom};
    let Ok(mut fp) = File::open(path) else {
        return String::new();
    };
    let Ok(size) = fp.metadata().map(|m| m.len()) else {
        return String::new();
    };
    let start = size.saturating_sub(8192);
    if fp.seek(SeekFrom::Start(start)).is_err() {
        return String::new();
    }
    let mut buf = Vec::new();
    if fp.read_to_end(&mut buf).is_err() {
        return String::new();
    }
    let text = String::from_utf8_lossy(&buf);
    for line in text.lines().rev() {
        let trimmed = line.trim();
        if !trimmed.is_empty() {
            return trimmed.chars().take(width).collect();
        }
    }
    String::new()
}

fn unix_mtime_secs(path: &Path) -> Option<u64> {
    std::fs::metadata(path)
        .ok()
        .and_then(|m| m.modified().ok())
        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
        .map(|d| d.as_secs())
}

/// Observe running and recently ended emulators across `/tmp/ss-slots` and
/// SheepStation managed receipts, matching the `sheep-runs/1` schema (`sheeplib/runs.py`).
pub fn list_host_runs() -> serde_json::Value {
    const ENDED_WINDOW_S: u64 = 15 * 60;
    let now_s = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let mut running = Vec::new();
    let mut ended = Vec::new();
    let mut seen_pids = HashSet::new();
    let slots_root = std::env::var("NS_SLOTS_ROOT").unwrap_or_else(|_| "/tmp/ss-slots".into());
    if let Ok(entries) = std::fs::read_dir(&slots_root) {
        let mut slot_dirs: Vec<PathBuf> = entries.flatten().map(|e| e.path()).collect();
        slot_dirs.sort();
        for dir in slot_dirs {
            let slot_name = dir
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("slot")
                .to_string();
            let lease_path = dir.join("lease");
            let kv = if lease_path.is_file() {
                read_kv_file(&lease_path)
            } else {
                BTreeMap::new()
            };
            let live_wrapper_pid = kv.get("wrapper_pid").and_then(|s| s.parse::<u32>().ok());
            let live_rundir = if live_wrapper_pid.is_some_and(pid_alive_not_zombie) {
                kv.get("rundir")
                    .map(|s| s.trim_end_matches('/').to_string())
            } else {
                None
            };

            if let Some(emu_pid) = kv.get("emu_pid").and_then(|s| s.parse::<u32>().ok()) {
                if pid_alive_not_zombie(emu_pid) {
                    seen_pids.insert(emu_pid);
                    let elapsed_s = kv
                        .get("start")
                        .and_then(|s| s.parse::<u64>().ok())
                        .map(|s| now_s.saturating_sub(s));
                    let title = kv
                        .get("env")
                        .and_then(|e| env_value_from_record(e, "NS_WINDOW_TITLE"))
                        .filter(|s| !s.is_empty())
                        .unwrap_or_else(|| {
                            let label = kv.get("label").map(String::as_str).unwrap_or("?");
                            format!("{slot_name} · {label}")
                        });
                    let run_dir = kv.get("rundir").map(PathBuf::from);
                    let boot_log = run_dir.as_ref().map(|d| d.join("boot.log"));
                    let last_line = boot_log
                        .as_deref()
                        .map(|p| read_last_log_line(p, 400))
                        .unwrap_or_default();
                    running.push(serde_json::json!({
                        "kind": "slot",
                        "where": slot_name,
                        "emu_pid": emu_pid,
                        "title": title,
                        "elapsed_s": elapsed_s,
                        "timeout_s": kv.get("timeout").and_then(|s| s.parse::<u64>().ok()),
                        "launcher": "",
                        "launcher_cwd": kv.get("cwd").cloned().unwrap_or_default(),
                        "boot_log": boot_log.map(|p| p.to_string_lossy().into_owned()),
                        "last_line": last_line,
                        "af0": "",
                    }));
                }
            }

            if let Ok(run_entries) = std::fs::read_dir(dir.join("runs")) {
                for run_ent in run_entries.flatten() {
                    let rdir = run_ent.path();
                    if !rdir.is_dir() {
                        continue;
                    }
                    let rdir_str = rdir.to_string_lossy();
                    if live_rundir
                        .as_deref()
                        .is_some_and(|live| live == rdir_str.trim_end_matches('/'))
                    {
                        continue;
                    }
                    let verdict_file = rdir.join("verdict");
                    let has_verdict = verdict_file.is_file();
                    let stamp_path = if has_verdict {
                        verdict_file.clone()
                    } else {
                        rdir.join("boot.log")
                    };
                    let Some(ended_at) = unix_mtime_secs(&stamp_path) else {
                        continue;
                    };
                    let ended_ago_s = now_s.saturating_sub(ended_at);
                    if ended_ago_s > ENDED_WINDOW_S {
                        continue;
                    }
                    let launch = read_kv_file(&rdir.join("launch"));
                    let title = launch
                        .get("env")
                        .and_then(|e| env_value_from_record(e, "NS_WINDOW_TITLE"))
                        .filter(|s| !s.is_empty())
                        .unwrap_or_else(|| {
                            let label = launch.get("label").map(String::as_str).unwrap_or("?");
                            format!("{slot_name} · {label}")
                        });
                    let outcome = if has_verdict {
                        let vkv = read_kv_file(&verdict_file);
                        let v = vkv.get("verdict").map(String::as_str).unwrap_or("?");
                        if v == "NONE" {
                            let code = vkv.get("exit").map(String::as_str).unwrap_or("?");
                            format!("emulator exit {code} · boot verdict NONE (no --expect)")
                        } else {
                            format!("boot verdict {v}")
                        }
                    } else {
                        "no verdict: interrupted or killed (see ss-reap.sh --list)".to_string()
                    };
                    ended.push((
                        ended_ago_s,
                        serde_json::json!({
                            "where": slot_name,
                            "ended_ago_s": ended_ago_s,
                            "title": title,
                            "outcome": outcome,
                            "af0": "",
                        }),
                    ));
                }
            }
        }
    }
    ended.sort_by_key(|(ago, _)| *ago);
    let ended_rows: Vec<serde_json::Value> = ended.into_iter().map(|(_, row)| row).collect();

    // Also include active SheepStation direct Rust launches via <vm_dir>/launch-receipt.json
    if let Ok(entries) = std::fs::read_dir(crate::vm::vm_library_dir()) {
        for entry in entries.flatten() {
            let receipt_path = entry.path().join("launch-receipt.json");
            let Ok(bytes) = std::fs::read(&receipt_path) else {
                continue;
            };
            let Ok(val) = serde_json::from_slice::<serde_json::Value>(&bytes) else {
                continue;
            };
            let Some(emu_pid) = val.get("emulatorPid").and_then(|v| v.as_u64()).map(|p| p as u32) else {
                continue;
            };
            if seen_pids.contains(&emu_pid) || !pid_alive_not_zombie(emu_pid) {
                continue;
            }
            seen_pids.insert(emu_pid);
            let title = val
                .get("macName")
                .and_then(|v| v.as_str())
                .unwrap_or("SheepStation")
                .to_string();
            let elapsed_s = val
                .get("startedUnixMs")
                .and_then(|v| v.as_u64())
                .map(|ms| now_s.saturating_sub(ms / 1000));
            let boot_log = entry.path().join("last_run.log");
            let last_line = read_last_log_line(&boot_log, 400);
            running.push(serde_json::json!({
                "kind": "sheepstation",
                "where": val.get("vmId").and_then(|v| v.as_str()).unwrap_or(""),
                "emu_pid": emu_pid,
                "title": title,
                "elapsed_s": elapsed_s,
                "timeout_s": serde_json::Value::Null,
                "launcher": "SheepStation",
                "launcher_cwd": "",
                "boot_log": boot_log.to_string_lossy().into_owned(),
                "last_line": last_line,
                "af0": "",
            }));
        }
    }

    serde_json::json!({
        "schema": "sheep-runs/1",
        "generated_at": now_s,
        "ended_window_s": ENDED_WINDOW_S,
        "running": running,
        "ended": ended_rows,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn catalogue_curl_command_places_dest_and_url_safely() {
        // Checks the argument vector the download really passes, not the flag constant.
        let cmd = download_curl_command("-K/etc/evil", Path::new("/tmp/out.partial"));
        assert_eq!(cmd.get_program(), "/usr/bin/curl");
        let args: Vec<String> = cmd
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        assert_eq!(args.first().map(String::as_str), Some("-q"), "-q only works first");
        let n = args.len();
        // ... -o <dest> -- <url>: the destination follows -o and the URL follows `--`.
        assert_eq!(&args[n - 4..], ["-o", "/tmp/out.partial", "--", "-K/etc/evil"]);
        let value_after = |flag: &str| {
            let at = args.iter().position(|a| a == flag).unwrap();
            args[at + 1].clone()
        };
        assert_eq!(value_after("--proto"), "=http,https");
        assert_eq!(value_after("--proto-redir"), "=http,https");
        assert_eq!(value_after("--max-redirs"), "5");
        assert!(args.iter().any(|a| a == "--no-netrc"));
    }

    #[test]
    fn lists_seeded_catalog_and_classic_software_entries() {
        let cat = list_catalog().unwrap();
        assert!(!cat.is_empty());
        assert!(cat.iter().any(|e| e.id == "bugdom-demo"));
        let classic = list_classic_software();
        assert_eq!(classic.len(), 37);
        assert!(classic.iter().any(|c| c.id == "graphicconverter" && c.default_selected));
    }

    #[test]
    fn resolve_catalog_returns_linkout_without_network_for_garden() {
        let tmp = std::env::temp_dir().join(format!("ss-cat-linkout-{}", std::process::id()));
        let res = resolve_catalog_entry("simcity-classic", &tmp, None, None, None).unwrap();
        assert!(matches!(res, CatalogResolution::Linkout { .. }));
    }

    #[test]
    fn plan_volume_bytes_handles_nested_files() {
        let dir = std::env::temp_dir().join(format!(
            "ss-plan-bytes-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(dir.join("Sub")).unwrap();
        std::fs::write(dir.join("Sub/Item"), vec![0u8; 1024]).unwrap();
        let planned = plan_volume_bytes(&dir).unwrap();
        assert!(planned >= MIN_VOLUME_BYTES);
        assert_eq!(planned % IMAGE_ALIGN_BYTES, 0);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn source_cache_key_tracks_lone_file_name_mtime_and_resource_fork() {
        let dir = std::env::temp_dir().join(format!(
            "ss-cache-key-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let file_a = dir.join("Alpha.txt");
        let file_b = dir.join("Beta.txt");
        std::fs::write(&file_a, b"payload-bytes").unwrap();
        std::fs::write(&file_b, b"payload-bytes").unwrap();

        let key_a = source_cache_key(&file_a, Some("SharedLabel"), true).unwrap();
        let key_b = source_cache_key(&file_b, Some("SharedLabel"), true).unwrap();
        assert_ne!(
            key_a, key_b,
            "cache key for lone file must track filename even with same content & volume label"
        );

        #[cfg(target_os = "macos")]
        {
            std::fs::write(file_a.join("..namedfork/rsrc"), b"rsrc-bytes").unwrap();
            let key_a_rsrc = source_cache_key(&file_a, Some("SharedLabel"), true).unwrap();
            assert_ne!(
                key_a, key_a_rsrc,
                "cache key must track resource fork mutations"
            );
        }

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn list_host_runs_emits_sheep_runs_v1_board_with_running_and_ended() {
        let root = std::env::temp_dir().join(format!(
            "ss-runs-board-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&root);
        let slots = root.join("slots");
        let ended_dir = slots.join("slot0/runs/r-ended");
        std::fs::create_dir_all(&ended_dir).unwrap();
        std::fs::write(
            ended_dir.join("launch"),
            "label=ended-smoke\nenv=NS_WINDOW_TITLE=Ended Mac 9.2.2 NS_UI_AUTH=0\n",
        )
        .unwrap();
        std::fs::write(ended_dir.join("verdict"), "verdict=PASS\nexit=0\n").unwrap();

        let lib = root.join("library");
        let vm_dir = lib.join("LiveMac.sheepvm");
        std::fs::create_dir_all(&vm_dir).unwrap();
        let now_ms = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_millis() as u64;
        std::fs::write(vm_dir.join("last_run.log"), "booting...\n[READY] desktop settled\n").unwrap();
        std::fs::write(
            vm_dir.join("launch-receipt.json"),
            serde_json::to_vec(&serde_json::json!({
                "schema": 1,
                "vmId": "LiveMac.sheepvm",
                "macName": "Live Mac",
                "profile": "newworld-native-product-v0228",
                "launcherPid": std::process::id(),
                "launcherUid": 0,
                "launcherBirth": 0,
                "emulatorPid": std::process::id(),
                "emulatorPath": "/bin/SheepShaver",
                "startedUnixMs": now_ms,
            }))
            .unwrap(),
        )
        .unwrap();

        let mut board = serde_json::Value::Null;
        crate::vm::test_with_library_root(&lib, || {
            let prev_slots = std::env::var_os("NS_SLOTS_ROOT");
            struct RestoreSlots(Option<std::ffi::OsString>);
            impl Drop for RestoreSlots {
                fn drop(&mut self) {
                    match self.0.take() {
                        Some(v) => std::env::set_var("NS_SLOTS_ROOT", v),
                        None => std::env::remove_var("NS_SLOTS_ROOT"),
                    }
                }
            }
            let _restore = RestoreSlots(prev_slots);
            std::env::set_var("NS_SLOTS_ROOT", &slots);
            board = list_host_runs();
        });

        assert_eq!(board.get("schema").and_then(|v| v.as_str()), Some("sheep-runs/1"));
        assert!(board.get("generated_at").and_then(|v| v.as_u64()).is_some());
        assert_eq!(
            board.get("ended_window_s").and_then(|v| v.as_u64()),
            Some(900)
        );
        let running = board["running"].as_array().expect("running array required");
        let row = running
            .iter()
            .find(|r| r["where"] == "LiveMac.sheepvm")
            .expect("live receipt row missing");
        assert_eq!(row["kind"], "sheepstation");
        assert_eq!(row["title"], "Live Mac");
        assert_eq!(row["last_line"], "[READY] desktop settled");
        assert!(row.get("elapsed_s").is_some());
        assert!(row.get("timeout_s").is_some());
        assert!(row.get("launcher").is_some());
        assert!(row.get("launcher_cwd").is_some());
        assert!(row.get("boot_log").is_some());
        assert!(row.get("af0").is_some());

        let ended = board["ended"].as_array().expect("ended array required");
        assert_eq!(ended.len(), 1);
        assert_eq!(ended[0]["where"], "slot0");
        assert_eq!(ended[0]["title"], "Ended Mac 9.2.2");
        assert_eq!(ended[0]["outcome"], "boot verdict PASS");
        assert!(ended[0].get("ended_ago_s").and_then(|v| v.as_u64()).is_some());
        assert!(ended[0].get("af0").is_some());

        let _ = std::fs::remove_dir_all(&root);
    }
}
