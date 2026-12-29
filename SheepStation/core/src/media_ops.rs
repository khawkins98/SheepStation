//! Media inspection, wrapping, grafting, ROM discovery, and native HFS+ operations.
//!
//! Clean-room port of `SheepShaver/tools/sheeplib/media.py`,
//! `SheepShaver/tools/sheeplib/rom_media.py`, and `SheepShaver/tools/native-hfsplus.py`.

use md5::Md5;
use sha2::{Digest, Sha256};
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
#[cfg(unix)]
use std::os::unix::fs::MetadataExt;
#[cfg(unix)]
use std::os::unix::io::AsRawFd;
use std::path::{Path, PathBuf};

use crate::apm;
use crate::ata_driver;
use crate::hfs_classic::HfsClassicVolume;
use crate::hfs_receipt::{be16, be32, checked_span, DiskReader, FileDiskReader, HfsPlusVolume};
use crate::mac_roman;
use crate::preformat;

pub const BS: usize = apm::BS;
pub const MAX_MAP_ENTRIES: u32 = 256;
pub const MIN_BLANK_BYTES: u64 = 800 * 1024;
pub const MAX_BLANK_BYTES: u64 = 32 * 1024 * 1024 * 1024;
pub const DEFAULT_BLANK_BYTES: u64 = 256 * 1024 * 1024;
pub const MAX_ROM_BYTES: u64 = 4 * 1024 * 1024;
pub const MAX_CATALOG_BYTES: u64 = 64 * 1024 * 1024;

const INERT_PARTITION_TYPES: &[&str] = &["Apple_Void", "Apple_Extra", "Apple_Free"];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MediaInfo {
    pub path: PathBuf,
    pub kind: String,
    pub size: u64,
    pub hfs_start: u32,
    pub hfs_blocks: u32,
    pub volume: String,
    pub blessed_dir: u32,
    pub partition_index: Option<usize>,
    pub partition_locked: Option<bool>,
    pub has_ata_driver: bool,
}

impl MediaInfo {
    pub fn is_cd(&self) -> bool {
        self.kind == "apm-cd"
    }

    pub fn is_data_volume(&self) -> bool {
        matches!(
            self.kind.as_str(),
            "apm-hfs-data" | "bare-hfs-data" | "apm-hfsplus-data" | "apm-hfsplus-ata"
        )
    }

    pub fn is_bootable(&self) -> bool {
        !self.is_data_volume()
    }

    pub fn ata_ready(&self) -> bool {
        self.kind == "apm-ata"
    }

    pub fn exchange_ready(&self) -> bool {
        self.ata_ready() || (self.kind == "apm-hfsplus-ata" && self.has_ata_driver)
    }

    pub fn profile_ready(&self) -> bool {
        self.ata_ready() && self.partition_index == Some(6) && self.partition_locked == Some(true)
    }
}

fn read_at_exact_or_short(fp: &mut File, offset: u64, len: usize) -> Result<Vec<u8>, String> {
    fp.seek(SeekFrom::Start(offset))
        .map_err(|e| format!("seek failed: {e}"))?;
    let mut buf = vec![0u8; len];
    let mut got = 0;
    while got < len {
        let n = fp.read(&mut buf[got..]).map_err(|e| format!("read failed: {e}"))?;
        if n == 0 {
            break;
        }
        got += n;
    }
    buf.truncate(got);
    Ok(buf)
}

fn hfs_metadata(fp: &mut File, start: u32, require_boot_block: bool) -> Option<(String, u32)> {
    let boot = read_at_exact_or_short(fp, start as u64 * BS as u64, BS).ok()?;
    let mdb = read_at_exact_or_short(fp, (start as u64 + 2) * BS as u64, BS).ok()?;
    if be16(&mdb, 0).ok()? != apm::BD_SIG {
        return None;
    }
    if require_boot_block && be16(&boot, 0).ok()? != apm::LK_SIG {
        return None;
    }
    let name_len = (mdb[0x24] as usize).min(27);
    let volume = mac_roman::decode(&mdb[0x25..0x25 + name_len]);
    let blessed = be32(&mdb, 0x5C).unwrap_or(0);
    Some((
        if volume.is_empty() {
            "Untitled".to_string()
        } else {
            volume
        },
        blessed,
    ))
}

pub fn inspect_media(path: &Path) -> Result<MediaInfo, String> {
    let source = path
        .canonicalize()
        .map_err(|e| format!("cannot read media '{}': {e}", path.display()))?;
    let meta = std::fs::metadata(&source)
        .map_err(|e| format!("cannot read media '{}': {e}", source.display()))?;
    if !meta.is_file() {
        return Err(format!("media is not a regular file: {}", source.display()));
    }
    let size = meta.len();
    if size < (3 * BS) as u64 {
        return Err(format!("media is too small ({size} bytes)"));
    }
    let mut fp = File::open(&source)
        .map_err(|e| format!("cannot read media '{}': {e}", source.display()))?;

    let first = read_at_exact_or_short(&mut fp, 0, BS)?;
    if let Some((volume, blessed)) = hfs_metadata(&mut fp, 0, true) {
        return Ok(MediaInfo {
            path: source,
            kind: "bare-hfs".into(),
            size,
            hfs_start: 0,
            hfs_blocks: size.div_ceil(BS as u64) as u32,
            volume,
            blessed_dir: blessed,
            partition_index: None,
            partition_locked: None,
            has_ata_driver: false,
        });
    }
    if let Some((volume, blessed)) = hfs_metadata(&mut fp, 0, false) {
        return Ok(MediaInfo {
            path: source,
            kind: "bare-hfs-data".into(),
            size,
            hfs_start: 0,
            hfs_blocks: size.div_ceil(BS as u64) as u32,
            volume,
            blessed_dir: blessed,
            partition_index: None,
            partition_locked: None,
            has_ata_driver: false,
        });
    }

    if be16(&first, 0).ok() != Some(apm::DDM_SIG) {
        return Err("not a bare bootable HFS volume or an Apple Partition Map".into());
    }
    let ddm_block_size = be16(&first, apm::DDM_BLK_SIZE)? as usize;
    let ddm_block_count = be32(&first, apm::DDM_BLK_COUNT)? as u64;
    let entry1 = read_at_exact_or_short(&mut fp, BS as u64, BS)?;
    if be16(&entry1, 0).ok() != Some(apm::PM_SIG) {
        return Err("block 0 is an Apple driver descriptor, but block 1 is not APM".into());
    }
    let map_count = be32(&entry1, apm::PM_MAP_CNT)?;
    if !(1..=MAX_MAP_ENTRIES).contains(&map_count) {
        return Err(format!("unsafe APM entry count: {map_count}"));
    }

    let media_sectors = size / BS as u64;
    let mut parts = Vec::with_capacity(map_count as usize);
    for idx in 1..=map_count as usize {
        let entry = read_at_exact_or_short(&mut fp, (idx * BS) as u64, BS)?;
        if be16(&entry, 0).ok() != Some(apm::PM_SIG) {
            return Err(format!("invalid APM entry {idx}"));
        }
        let start = be32(&entry, apm::PM_PY_START)?;
        let count = be32(&entry, apm::PM_BLK_CNT)?;
        let name = mac_roman::decode_cstr_latin1(&entry[apm::PM_NAME..apm::PM_NAME + apm::NAME_LEN]);
        let ptype = mac_roman::decode_cstr_latin1(&entry[apm::PM_TYPE..apm::PM_TYPE + apm::NAME_LEN]);
        let status = be32(&entry, apm::PM_STATUS)?;
        if be32(&entry, apm::PM_MAP_CNT)? != map_count {
            return Err(format!("APM entry {idx} disagrees about the map size"));
        }
        if count > 0
            && !INERT_PARTITION_TYPES.contains(&ptype.as_str())
            && (start as u64 >= media_sectors || count as u64 > media_sectors - start as u64)
        {
            return Err(format!("APM entry {idx} is empty or outside the media"));
        }
        parts.push((idx, start, count, name, ptype, status));
    }

    let has_ata = parts.iter().any(|p| p.4 == "Apple_Driver_ATA");
    let has_atapi = parts.iter().any(|p| p.4 == "Apple_Driver_ATAPI");
    let cd_probe = read_at_exact_or_short(&mut fp, 0x8001, 5)?;
    let iso9660 = cd_probe == b"CD001";

    let candidates: Vec<(usize, u32, u32, u32)> = parts
        .iter()
        .filter(|p| {
            p.4 == "Apple_HFS"
                && p.2 >= 3
                && (p.1 as u64 * BS as u64) + (p.2 as u64 * BS as u64) <= size
        })
        .map(|p| (p.0, p.1, p.2, p.5))
        .collect();

    for &(idx, start, count, status) in &candidates {
        if let Some((volume, blessed)) = hfs_metadata(&mut fp, start, true) {
            let kind = if has_ata {
                "apm-ata"
            } else if has_atapi || iso9660 {
                "apm-cd"
            } else {
                "apm-hfs"
            };
            return Ok(MediaInfo {
                path: source,
                kind: kind.into(),
                size,
                hfs_start: start,
                hfs_blocks: count,
                volume,
                blessed_dir: blessed,
                partition_index: Some(idx),
                partition_locked: Some((status & apm::STATUS_WRITABLE_BIT) == 0),
                has_ata_driver: has_ata,
            });
        }
    }

    for &(idx, start, count, status) in &candidates {
        if let Some((volume, blessed)) = hfs_metadata(&mut fp, start, false) {
            return Ok(MediaInfo {
                path: source,
                kind: "apm-hfs-data".into(),
                size,
                hfs_start: start,
                hfs_blocks: count,
                volume,
                blessed_dir: blessed,
                partition_index: Some(idx),
                partition_locked: Some((status & apm::STATUS_WRITABLE_BIT) == 0),
                has_ata_driver: false,
            });
        }
    }

    for &(idx, start, count, status) in &candidates {
        let sig = read_at_exact_or_short(&mut fp, (start as u64 + 2) * BS as u64, 2)?;
        if sig == b"HX" {
            return Err("HFSX is not an accepted writable product volume".into());
        }
        if sig == b"H+" {
            if parts.iter().any(|p| p.2 == 0) {
                return Err("writable product APM contains an empty entry".into());
            }
            if ddm_block_size != BS || ddm_block_count != media_sectors {
                return Err("DDM does not describe the complete 512-byte-block media".into());
            }
            if candidates.len() != 1 {
                return Err("writable product media must contain exactly one Apple_HFS partition".into());
            }
            if (status & apm::STATUS_WRITABLE_BIT) == 0 {
                return Err("writable product Apple_HFS partition is locked".into());
            }
            let first_part = &parts[0];
            if first_part.1 != 1
                || first_part.2 < map_count
                || first_part.4 != "Apple_partition_map"
            {
                return Err("APM entry 1 is not the complete partition-map self-entry".into());
            }
            for (left, p1) in parts.iter().enumerate() {
                let a0 = p1.1 as u64;
                let a1 = a0 + p1.2 as u64;
                for p2 in &parts[left + 1..] {
                    let b0 = p2.1 as u64;
                    let b1 = b0 + p2.2 as u64;
                    if a0.max(b0) < a1.min(b1) {
                        return Err(format!("APM entries {} and {} overlap", p1.0, p2.0));
                    }
                }
            }
            let vh = read_at_exact_or_short(&mut fp, (start as u64 + 2) * BS as u64, BS)?;
            let attrs = be32(&vh, 4)?;
            if (attrs & 0x0000_2000) != 0 {
                return Err("journaled HFS+ is not accepted writable product media".into());
            }
            let part_name = parts
                .iter()
                .find(|p| p.0 == idx)
                .map(|p| p.3.clone())
                .filter(|n| !n.is_empty())
                .unwrap_or_else(|| "Untitled".to_string());
            return Ok(MediaInfo {
                path: source,
                kind: if has_ata {
                    "apm-hfsplus-ata"
                } else {
                    "apm-hfsplus-data"
                }
                .into(),
                size,
                hfs_start: start,
                hfs_blocks: count,
                volume: part_name,
                blessed_dir: 0,
                partition_index: Some(idx),
                partition_locked: Some((status & apm::STATUS_WRITABLE_BIT) == 0),
                has_ata_driver: has_ata,
            });
        }
    }

    Err("APM contains no bootable Apple_HFS partition ('LK' + 'BD')".into())
}

// ------------------------------------------------------------------ Driver identity & refresh

fn generated_driver_location(source: &Path) -> Result<(usize, usize, usize, Vec<u8>), String> {
    let mut fp = File::open(source)
        .map_err(|e| format!("cannot read media '{}': {e}", source.display()))?;
    let mut header = vec![0u8; apm::SYNTH_HFS_START as usize * BS];
    let n = fp.read(&mut header).map_err(|e| e.to_string())?;
    header.truncate(n);
    let (_, parts) =
        apm::parse(&header).map_err(|e| format!("driver refresh requires a valid generated APM disk: {e}"))?;
    let drivers = apm::parse_drivers(&header);
    let driver_parts: Vec<_> = parts
        .iter()
        .filter(|p| p.ptype == "Apple_Driver_ATA")
        .collect();
    if drivers.len() != 1 || driver_parts.len() != 1 {
        return Err("driver refresh requires exactly one generated Apple_Driver_ATA".into());
    }
    let desc = drivers[0];
    let part = driver_parts[0];
    if desc.block != part.start
        || desc.dtype != 0x0701
        || part.count != apm::SYNTH_DRIVER_PART_BLOCKS
    {
        return Err("driver refresh refuses an unknown ATA driver layout".into());
    }
    let fields = apm::driver_boot_fields(&header, part.idx)?;
    let loaded_size = desc.size_bytes();
    if fields.boot_size as usize != loaded_size
        || fields.lg_boot_start != 0
        || fields.boot_addr != 0
        || fields.boot_entry != 0
        || fields.processor != "68000"
    {
        return Err("driver refresh refuses non-generated boot metadata".into());
    }
    let offset = desc.block as usize * BS;
    if offset + loaded_size > header.len() {
        return Err("driver refresh refuses a truncated or checksum-invalid driver".into());
    }
    let loaded = header[offset..offset + loaded_size].to_vec();
    if apm::boot_cksum(&loaded) as u32 != fields.boot_cksum {
        return Err("driver refresh refuses a truncated or checksum-invalid driver".into());
    }
    const PROVENANCE: &[u8] = b"NewSheep clean-room ATA driver";
    if !loaded.windows(PROVENANCE.len()).any(|w| w == PROVENANCE) {
        return Err("driver refresh refuses a driver without NewSheep provenance".into());
    }
    Ok((part.idx, offset, loaded_size, loaded))
}

pub fn generated_driver_identity(source: &Path) -> Result<(String, Option<String>), String> {
    let source_path = source
        .canonicalize()
        .map_err(|e| format!("cannot read media '{}': {e}", source.display()))?;
    let meta = std::fs::metadata(&source_path)
        .map_err(|e| format!("cannot read media '{}': {e}", source_path.display()))?;
    if !meta.is_file() {
        return Err(format!("cannot read media '{}'", source_path.display()));
    }
    let loaded = match generated_driver_location(&source_path) {
        Ok((_, _, _, bytes)) => bytes,
        Err(_) => return Ok(("unmanaged".into(), None)),
    };
    let source_hash = format!("{:x}", Sha256::digest(&loaded));
    let target_hash = ata_driver::padded_driver_digest();
    let state = if source_hash == target_hash {
        "current"
    } else if ata_driver::PADDED_IDENTITIES
        .iter()
        .take(ata_driver::PADDED_IDENTITIES.len().saturating_sub(1))
        .any(|&h| h == source_hash)
    {
        "stale"
    } else {
        "unknown-generated"
    };
    Ok((state.into(), Some(source_hash)))
}

/// Check a known stale disk against the Unix ATA view before admitting it with
/// `NS_ATA_DRIVER_OVERLAY=1` (clean-room port of `sheeplib/media.py::overlay_eligible`).
pub fn overlay_eligible(source: &Path, stale_hash: &str) -> bool {
    if ata_driver::COPY_ONLY_IDENTITIES.contains(&stale_hash) {
        return false;
    }
    let Ok(mut fp) = File::open(source) else {
        return false;
    };
    let Ok(meta) = fp.metadata() else {
        return false;
    };
    let file_len = meta.len();
    if !file_len.is_multiple_of(BS as u64) {
        return false;
    }
    let sectors = file_len / BS as u64;
    let prefix_len = apm::SYNTH_HFS_START as usize * BS;
    let mut prefix = vec![0u8; prefix_len];
    if fp.read_exact(&mut prefix).is_err() {
        return false;
    }
    let blocks = u32::from_be_bytes([prefix[4], prefix[5], prefix[6], prefix[7]]) as u64;
    let n = u16::from_be_bytes([prefix[22], prefix[23]]) as usize;
    if (blocks != sectors && blocks != sectors.saturating_sub(1))
        || !(1..=apm::SYNTH_DRIVER_PART_BLOCKS as usize).contains(&n)
    {
        return false;
    }
    let start = apm::SYNTH_DRIVER_START as usize * BS;
    let old_len = n * BS;
    let current_padded_len = ata_driver::padded_driver_image().len();
    if start + old_len > prefix.len() || start + current_padded_len > prefix.len() {
        return false;
    }
    let old = &prefix[start..start + old_len];
    let old_hash = format!("{:x}", Sha256::digest(old));
    if old_hash != stale_hash {
        return false;
    }
    if prefix[start + old_len..start + current_padded_len]
        .iter()
        .any(|&b| b != 0)
    {
        return false;
    }
    let Ok(template) = apm::synthetic_apm_prefix(3, old, false, b"", false) else {
        return false;
    };
    if prefix[..4] != template[..4] || prefix[8..6 * BS] != template[8..6 * BS] {
        return false;
    }
    let entry = |index: usize| -> (&[u8], u32, u32, u32, &[u8]) {
        let base = index * BS;
        let sig = &prefix[base..base + 2];
        let entries = u32::from_be_bytes([
            prefix[base + 4],
            prefix[base + 5],
            prefix[base + 6],
            prefix[base + 7],
        ]);
        let offset = u32::from_be_bytes([
            prefix[base + 8],
            prefix[base + 9],
            prefix[base + 10],
            prefix[base + 11],
        ]);
        let count = u32::from_be_bytes([
            prefix[base + 12],
            prefix[base + 13],
            prefix[base + 14],
            prefix[base + 15],
        ]);
        let kind = &prefix[base + 48..base + 59];
        (sig, entries, offset, count, kind)
    };
    let (sig6, entries6, off6, count6, kind6) = entry(6);
    if sig6 != b"PM"
        || entries6 != 7
        || off6 != 128
        || !kind6.starts_with(b"Apple_HFS\0")
        || count6 < 3
    {
        return false;
    }
    let (sig7, entries7, off7, size7, kind7) = entry(7);
    if sig7 != b"PM" || entries7 != 7 || (off7 as u64 + size7 as u64) != sectors {
        return false;
    }
    if kind7.starts_with(b"Apple_HFS\0") {
        blocks == sectors.saturating_sub(1) && off7 == 144 + count6 && size7 > 0
    } else {
        kind7 == b"Apple_Free\0" && off7 == 128 + count6 && size7 == 16
    }
}

pub fn create_blank(output: &Path, size_bytes: u64, force: bool) -> Result<PathBuf, String> {
    if !(MIN_BLANK_BYTES..=MAX_BLANK_BYTES).contains(&size_bytes) {
        return Err(format!(
            "size must be between 800K and {}G for an HFS+ hardfile",
            MAX_BLANK_BYTES >> 30
        ));
    }
    let destination = if output.is_absolute() {
        output.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .join(output)
    };
    if let Some(parent) = destination.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    if destination.exists() && !force {
        return Err(format!(
            "output exists: {} (pass --force to replace it)",
            destination.display()
        ));
    }
    let mut fp = OpenOptions::new()
        .write(true)
        .create(force)
        .truncate(force)
        .create_new(!force)
        .open(&destination)
        .map_err(|e| e.to_string())?;
    fp.seek(SeekFrom::Start(size_bytes - 1))
        .map_err(|e| e.to_string())?;
    fp.write_all(&[0u8]).map_err(|e| e.to_string())?;
    fp.sync_all().map_err(|e| e.to_string())?;
    Ok(destination)
}

#[derive(Debug, Clone)]
pub struct CreateSystemDiskResult {
    pub path: PathBuf,
    pub size: u64,
    pub format: String,
    pub fallback_reason: Option<String>,
    pub volume_name: Option<String>,
}

/// Create a system disk (preformatted if `preformat_from` verifies, else sparse blank fallback).
pub fn create_system_disk(
    output: &Path,
    size_bytes: u64,
    volume_name: Option<&str>,
    preformat_from: Option<&Path>,
    force: bool,
) -> Result<CreateSystemDiskResult, String> {
    if !(MIN_BLANK_BYTES..=MAX_BLANK_BYTES).contains(&size_bytes) {
        return Err(format!(
            "size must be between 800K and {}G for an HFS+ hardfile",
            MAX_BLANK_BYTES >> 30
        ));
    }
    let mut disk_format = "blank".to_string();
    let mut fallback_reason = None;
    let mut out_vol_name = None;
    let mut result_path = None;

    if let Some(iso) = preformat_from {
        let (forced_blank, receipt) = preformat::rollback_requested();
        if forced_blank {
            fallback_reason = receipt;
        } else {
            let name = preformat::volume_name_for(volume_name);
            match preformat::build_preformatted(iso, output, size_bytes, force, &name) {
                Ok(dest) => {
                    disk_format = "preformatted".to_string();
                    out_vol_name = Some(name);
                    result_path = Some(dest);
                }
                Err(err) => {
                    fallback_reason = Some(err);
                }
            }
        }
    }
    let final_path = match result_path {
        Some(p) => p,
        None => create_blank(output, size_bytes, force)?,
    };
    Ok(CreateSystemDiskResult {
        path: final_path,
        size: size_bytes,
        format: disk_format,
        fallback_reason,
        volume_name: out_vol_name,
    })
}

/// Stream a bootable HFS or HFS+ data volume into a clean-room APM ATA container.
pub fn wrap_media(
    source: &Path,
    output: &Path,
    writable: bool,
    force: bool,
) -> Result<(MediaInfo, PathBuf), String> {
    let info = inspect_media(source)?;
    let destination = if output.is_absolute() {
        output.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .join(output)
    };
    if destination == info.path {
        return Err("output must differ from the source (the source is never modified)".into());
    }
    if let Some(parent) = destination.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    if destination.exists() && !force {
        return Err(format!(
            "output exists: {} (pass --force to replace it)",
            destination.display()
        ));
    }

    let name_bytes = mac_roman::encode_lossy(&info.volume);
    let prefix = apm::synthetic_apm_prefix(
        info.hfs_blocks,
        &ata_driver::driver_image(),
        writable,
        &name_bytes,
        info.kind == "apm-hfsplus-data",
    )?;

    let mut remaining = info.hfs_blocks as u64 * BS as u64;
    let available = info.size.saturating_sub(info.hfs_start as u64 * BS as u64);
    let mut source_remaining = remaining.min(available);

    let mut src = File::open(&info.path).map_err(|e| e.to_string())?;
    src.seek(SeekFrom::Start(info.hfs_start as u64 * BS as u64))
        .map_err(|e| e.to_string())?;

    let mut dst = OpenOptions::new()
        .write(true)
        .create(force)
        .truncate(force)
        .create_new(!force)
        .open(&destination)
        .map_err(|e| e.to_string())?;

    let write_res = (|| -> Result<(), String> {
        dst.write_all(&prefix).map_err(|e| e.to_string())?;
        let mut buf = vec![0u8; 1024 * 1024];
        while source_remaining > 0 {
            let want = (source_remaining as usize).min(buf.len());
            let n = src.read(&mut buf[..want]).map_err(|e| e.to_string())?;
            if n == 0 {
                return Err("source ended inside its declared HFS partition".into());
            }
            dst.write_all(&buf[..n]).map_err(|e| e.to_string())?;
            source_remaining -= n as u64;
            remaining -= n as u64;
        }
        if remaining > 0 {
            let zeros = vec![0u8; remaining as usize];
            dst.write_all(&zeros).map_err(|e| e.to_string())?;
        }
        dst.write_all(&vec![0u8; 16 * BS])
            .map_err(|e| e.to_string())?;
        dst.sync_all().map_err(|e| e.to_string())?;
        Ok(())
    })();

    if let Err(err) = write_res {
        drop(dst);
        let _ = std::fs::remove_file(&destination);
        return Err(err);
    }

    Ok((info, destination))
}

#[derive(Debug, Clone)]
pub struct GraftResult {
    pub output: PathBuf,
    pub source_kind: String,
    pub source_volume: String,
    pub source_partition: usize,
    pub target_partition: usize,
}

/// Wrap `media` (unless already profile-ready) and graft a blank `target_size` target volume.
pub fn graft_media(
    media: &Path,
    target_size: u64,
    target_name: Option<&str>,
    output: &Path,
    force: bool,
) -> Result<GraftResult, String> {
    graft_media_inner(media, None, Some(target_size), target_name, output, force)
}

/// Wrap `media` (unless already profile-ready) and graft an existing target HFS/blank image.
pub fn graft_existing_target(
    media: &Path,
    target_path: &Path,
    target_name: Option<&str>,
    output: &Path,
    force: bool,
) -> Result<GraftResult, String> {
    graft_media_inner(media, Some(target_path), None, target_name, output, force)
}

fn graft_media_inner(
    media: &Path,
    existing_target: Option<&Path>,
    target_size: Option<u64>,
    target_name: Option<&str>,
    output: &Path,
    force: bool,
) -> Result<GraftResult, String> {
    let info = inspect_media(media)?;
    let destination = if output.is_absolute() {
        output.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .join(output)
    };
    if destination == info.path {
        return Err("output must differ from the source media".into());
    }
    if destination.exists() && !force {
        return Err(format!(
            "output exists: {} (pass --force to replace it)",
            destination.display()
        ));
    }

    let tmp_dir = std::env::temp_dir().join(format!(
        "ss-graft-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0)
    ));
    std::fs::create_dir_all(&tmp_dir).map_err(|e| e.to_string())?;

    let result = (|| -> Result<GraftResult, String> {
        let base_path = if info.profile_ready() {
            info.path.clone()
        } else {
            let base = tmp_dir.join("base.dsk");
            wrap_media(&info.path, &base, false, true)?;
            base
        };
        let target_path = if let Some(existing) = existing_target {
            let resolved = existing
                .canonicalize()
                .map_err(|e| format!("target disk unreadable ({}): {e}", existing.display()))?;
            if resolved == destination {
                return Err("output must differ from the target disk".into());
            }
            resolved
        } else {
            let tp = tmp_dir.join("target.dsk");
            create_blank(&tp, target_size.unwrap_or(DEFAULT_BLANK_BYTES), true)?;
            tp
        };
        let target_idx =
            apm::graft_hfs_files(&base_path, &target_path, &destination, true, target_name, true)?;
        let source_idx = if info.profile_ready() {
            info.partition_index.unwrap_or(6)
        } else {
            6
        };
        Ok(GraftResult {
            output: destination,
            source_kind: info.kind,
            source_volume: info.volume,
            source_partition: source_idx,
            target_partition: target_idx,
        })
    })();

    let _ = std::fs::remove_dir_all(&tmp_dir);
    result
}

pub fn clone_or_wrap_for_boot(
    source: &Path,
    output: &Path,
    preserve_ata6: bool,
) -> Result<(MediaInfo, String), String> {
    let info = inspect_media(source)?;
    if preserve_ata6 && (!info.ata_ready() || info.partition_index != Some(6)) {
        return Err("preserve_ata6 requires a prepared ATA image at partition 6".into());
    }
    if info.profile_ready() || preserve_ata6 {
        std::fs::copy(&info.path, output).map_err(|e| e.to_string())?;
        let note = if preserve_ata6 {
            "copied prepared ATA6 image without changing guest lock metadata"
        } else {
            "copied profile-ready ATA image"
        };
        return Ok((info, note.into()));
    }
    wrap_media(&info.path, output, false, true)?;
    let note = if info.ata_ready() {
        "normalized ATA image to locked HFS partition 6"
    } else {
        "generated locked ATA wrapper"
    };
    Ok((info, note.into()))
}

// ------------------------------------------------------------------ ROM Discovery & Cache

#[derive(Debug, Clone, Copy)]
pub struct SupportedRomSpec {
    pub asset: &'static str,
    pub family: &'static str,
    pub size: u64,
    pub md5: &'static str,
}

pub const SUPPORTED_ROM_SPECS: &[SupportedRomSpec] = &[
    SupportedRomSpec {
        asset: "rom-newworld-921",
        family: "v02.24",
        size: 2552522,
        md5: "f97d43821fea307578697a64b1705f8b",
    },
    SupportedRomSpec {
        asset: "rom-newworld",
        family: "v02.27",
        size: 2763530,
        md5: "66210b4f71df8a580eb175f52b9d0f88",
    },
    SupportedRomSpec {
        asset: "rom-newworld-881",
        family: "v02.27",
        size: 2762586,
        md5: "fed4f785146d859d3c1b7fca42c07d9a",
    },
    SupportedRomSpec {
        asset: "rom-newworld-922",
        family: "v02.28",
        size: 2782462,
        md5: "d69b40cf8fe0fa00c98c75dd41e888d4",
    },
    SupportedRomSpec {
        asset: "rom-newworld-922-1021",
        family: "v02.28",
        size: 2796822,
        md5: "9dfbd3d5e43706ae44dfde03dd4ad6a0",
    },
];

#[derive(Debug, Clone, serde::Serialize, serde::Deserialize)]
pub struct ResolvedRom {
    pub path: String,
    pub source_path: String,
    pub source_size: u64,
    pub source_mtime_ns: i64,
    pub filesystem: String,
    pub catalog_path: String,
    pub partition_index: Option<u32>,
    pub partition_offset_bytes: Option<u64>,
    pub partition_size_bytes: Option<u64>,
    pub source_device: Option<u64>,
    pub source_inode: Option<u64>,
    pub source_ctime_ns: Option<i64>,
    pub sha256: String,
    pub md5: String,
    pub family: String,
    pub asset: String,
}

fn default_rom_cache_dir() -> PathBuf {
    if let Ok(override_dir) = std::env::var("NS_SHEEP_ROM_CACHE") {
        if !override_dir.trim().is_empty() {
            return PathBuf::from(override_dir);
        }
    }
    dirs::home_dir()
        .unwrap_or_else(std::env::temp_dir)
        .join("Library/Caches/SheepStation/roms")
}

#[cfg(unix)]
fn file_snapshot(meta: &std::fs::Metadata) -> (u64, u64, u64, i64, i64) {
    (
        meta.dev(),
        meta.ino(),
        meta.size(),
        meta.mtime()
            .saturating_mul(1_000_000_000)
            .saturating_add(meta.mtime_nsec()),
        meta.ctime()
            .saturating_mul(1_000_000_000)
            .saturating_add(meta.ctime_nsec()),
    )
}

#[cfg(not(unix))]
fn file_snapshot(meta: &std::fs::Metadata) -> (u64, u64, u64, i64, i64) {
    (0, 0, meta.len(), 0, 0)
}

fn detect_archive_format(fp: &mut File, size: u64) -> Option<&'static str> {
    let head = read_at_exact_or_short(fp, 0, 512).ok()?;
    let sigs: &[(&[&[u8]], &str)] = &[
        (
            &[b"PK\x03\x04", b"PK\x05\x06", b"PK\x07\x08"],
            "compressed ZIP archive",
        ),
        (&[b"7z\xbc\xaf\x27\x1c"], "compressed 7z archive"),
        (&[b"Rar!\x1a\x07"], "compressed RAR archive"),
        (&[b"StuffIt!"], "compressed StuffIt X archive"),
        (&[b"SIT!", b"StuffIt "], "compressed StuffIt archive"),
        (&[b"\x1f\x8b\x08"], "compressed gzip archive"),
        (&[b"\xfd7zXZ\x00"], "compressed XZ archive"),
    ];
    for &(prefixes, label) in sigs {
        if prefixes.iter().any(|p| head.starts_with(p)) {
            return Some(label);
        }
    }
    if head.starts_with(b"BZh") && head.len() >= 4 && (b'1'..=b'9').contains(&head[3]) {
        if size >= 512 {
            if let Ok(tail) = read_at_exact_or_short(fp, size - 512, 4) {
                if tail == b"koly" {
                    return None;
                }
            }
        }
        return Some("compressed bzip2 archive");
    }
    if head.len() >= 263
        && &head[..2] != b"ER"
        && &head[..2] != b"LK"
        && (&head[257..263] == b"ustar\0" || &head[257..263] == b"ustar ")
    {
        return Some("tar archive");
    }
    None
}

fn match_rom_identity(data: &[u8]) -> Result<(&'static SupportedRomSpec, String, String), String> {
    let sha256 = format!("{:x}", Sha256::digest(data));
    let md5 = format!("{:x}", Md5::digest(data));
    let matches: Vec<&SupportedRomSpec> = SUPPORTED_ROM_SPECS
        .iter()
        .filter(|spec| data.len() as u64 == spec.size && md5 == spec.md5)
        .collect();
    if matches.len() != 1 {
        return Err(format!(
            "Unsupported or ambiguous NewWorld ROM (MD5 {md5}). Use Mac OS 9.2.2 media with its v02.28 ROM, or explicitly supply an admitted v02.24, v02.27 or v02.28 ROM. No separately staged ROM was substituted."
        ));
    }
    Ok((matches[0], sha256, md5))
}

fn cache_rom_bytes(data: &[u8], sha256: &str, cache_dir: Option<&Path>) -> Result<PathBuf, String> {
    let dir = cache_dir
        .map(PathBuf::from)
        .unwrap_or_else(default_rom_cache_dir);
    std::fs::create_dir_all(&dir)
        .map_err(|e| format!("Cannot cache the boot media's ROM: {e}"))?;
    let dest = dir.join(format!("{sha256}.rom"));
    if let Ok(meta) = std::fs::symlink_metadata(&dest) {
        if meta.file_type().is_symlink() || meta.len() != data.len() as u64 {
            return Err(format!(
                "Invalid ROM cache entry: {}; remove it and retry.",
                dest.display()
            ));
        }
        let existing = std::fs::read(&dest)
            .map_err(|e| format!("Cannot read ROM cache entry {}: {e}", dest.display()))?;
        if format!("{:x}", Sha256::digest(&existing)) != sha256 {
            return Err(format!(
                "Corrupt ROM cache entry: {}; remove it and retry.",
                dest.display()
            ));
        }
        return Ok(dest);
    }
    let tmp = dir.join(format!(
        ".rom-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0)
    ));
    let mut fp = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&tmp)
        .map_err(|e| format!("Cannot cache the boot media's ROM: {e}"))?;
    if let Err(err) = fp.write_all(data).and_then(|()| fp.sync_all()) {
        drop(fp);
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("Cannot cache the boot media's ROM: {err}"));
    }
    drop(fp);
    std::fs::rename(&tmp, &dest).map_err(|e| {
        let _ = std::fs::remove_file(&tmp);
        format!("Cannot cache the boot media's ROM: {e}")
    })?;
    Ok(dest)
}

pub fn resolve_rom_from_file(source: &Path, cache_dir: Option<&Path>) -> Result<ResolvedRom, String> {
    let source = source
        .canonicalize()
        .map_err(|e| format!("Cannot read the ROM override: {e}"))?;
    let before = std::fs::metadata(&source)
        .map_err(|e| format!("Cannot read the ROM override: {e}"))?;
    if !before.is_file() || before.len() == 0 || before.len() > MAX_ROM_BYTES {
        return Err("The ROM override must be a regular file of at most 4 MiB.".into());
    }
    let mut fp = File::open(&source).map_err(|e| format!("Cannot read the ROM override: {e}"))?;
    let fmeta = fp.metadata().map_err(|e| e.to_string())?;
    let before_snap = file_snapshot(&before);
    if file_snapshot(&fmeta) != before_snap {
        return Err("The ROM override changed before reading.".into());
    }
    let mut data = Vec::with_capacity(before.len() as usize);
    Read::by_ref(&mut fp)
        .take(MAX_ROM_BYTES + 1)
        .read_to_end(&mut data)
        .map_err(|e| format!("Cannot read the ROM override: {e}"))?;
    let after_snap = file_snapshot(&fp.metadata().map_err(|e| e.to_string())?);
    let path_snap = file_snapshot(&std::fs::metadata(&source).map_err(|e| e.to_string())?);
    if after_snap != before_snap || path_snap != before_snap {
        return Err("The ROM override changed during reading; retry while stopped.".into());
    }
    let (spec, sha256, md5) = match_rom_identity(&data)?;
    let cached = cache_rom_bytes(&data, &sha256, cache_dir)?;
    Ok(ResolvedRom {
        path: cached.to_string_lossy().into_owned(),
        source_path: source.to_string_lossy().into_owned(),
        source_size: before.len(),
        source_mtime_ns: before_snap.3,
        filesystem: "rom-file".into(),
        catalog_path: String::new(),
        partition_index: None,
        partition_offset_bytes: None,
        partition_size_bytes: None,
        source_device: Some(before_snap.0),
        source_inode: Some(before_snap.1),
        source_ctime_ns: Some(before_snap.4),
        sha256,
        md5,
        family: spec.family.into(),
        asset: spec.asset.into(),
    })
}

pub fn resolve_rom_from_media(
    source: &Path,
    partition: Option<u32>,
    cache_dir: Option<&Path>,
    allowed_assets: Option<&[&str]>,
) -> Result<ResolvedRom, String> {
    let source = source
        .canonicalize()
        .map_err(|e| format!("Cannot read the boot media's ROM: {e}"))?;
    let before = std::fs::metadata(&source)
        .map_err(|e| format!("Cannot read the boot media's ROM: {e}"))?;
    if !before.is_file() {
        return Err("ROM discovery needs a whole-sector regular disk image.".into());
    }
    let before_snap = file_snapshot(&before);
    let mut fp = File::open(&source).map_err(|e| format!("Cannot read the boot media's ROM: {e}"))?;
    if file_snapshot(&fp.metadata().map_err(|e| e.to_string())?) != before_snap {
        return Err("The source media changed before ROM discovery.".into());
    }
    if let Some(archive) = detect_archive_format(&mut fp, before.len()) {
        return Err(format!(
            "The selected file is a {archive}, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg)."
        ));
    }
    if before.len() < 1536 || !before.len().is_multiple_of(512) {
        return Err("ROM discovery needs a whole-sector regular disk image.".into());
    }

    let mut reader = FileDiskReader::open(&source)?;
    let sig0 = reader.read_at(0, 2, "media signature")?;
    let (part_idx, part_start, part_blocks) = if sig0 == b"ER" {
        let first = reader.read_at(512, 512, "partition map")?;
        if &first[..2] != b"PM" {
            return Err("Invalid Apple partition map.".into());
        }
        let count = be32(&first, 4)?;
        let max_count = 4096u32.min((before.len() / 512).saturating_sub(1) as u32);
        if count == 0 || count > max_count {
            return Err("Invalid Apple partition map.".into());
        }
        let mut hfs_parts = Vec::new();
        let mut spans: Vec<(u64, u64, u32, bool)> = Vec::new();
        for index in 1..=count {
            let entry = reader.read_at(index as u64 * 512, 512, "partition map entry")?;
            if &entry[..2] != b"PM" || be32(&entry, 4)? != count {
                return Err("Inconsistent Apple partition map.".into());
            }
            let start = be32(&entry, 8)?;
            let blocks = be32(&entry, 12)?;
            let kind = mac_roman::decode_cstr_latin1(&entry[48..80]);
            if kind == "Apple_HFS" || kind == "Apple_partition_map" {
                checked_span(start as u64, blocks as u64, before.len() / 512, "APM partition")?;
                if blocks == 0 {
                    return Err("Empty boot or map partition entry.".into());
                }
            }
            if index == 1 && (kind != "Apple_partition_map" || start != 1 || blocks < count) {
                return Err("Invalid Apple partition map self-entry.".into());
            }
            if index != 1 && kind == "Apple_partition_map" {
                return Err("Duplicate Apple partition map self-entry.".into());
            }
            if blocks > 0 {
                spans.push((
                    start as u64,
                    start as u64 + blocks as u64,
                    index,
                    kind == "Apple_HFS" || kind == "Apple_partition_map",
                ));
            }
            if kind == "Apple_HFS" {
                hfs_parts.push((Some(index), start as u64, blocks as u64));
            }
        }
        spans.sort_unstable();
        let mut furthest_any = (0u64, 0u32);
        let mut furthest_auth = (0u64, 0u32);
        for (start, end, index, authority) in spans {
            let (prev_end, prev_idx) = if authority {
                furthest_any
            } else {
                furthest_auth
            };
            if start < prev_end {
                return Err(format!(
                    "Overlapping Apple partition map entries {prev_idx} and {index}."
                ));
            }
            if end > furthest_any.0 {
                furthest_any = (end, index);
            }
            if authority && end > furthest_auth.0 {
                furthest_auth = (end, index);
            }
        }
        let matching: Vec<_> = if let Some(req) = partition {
            hfs_parts
                .into_iter()
                .filter(|(idx, _, _)| *idx == Some(req))
                .collect()
        } else {
            hfs_parts
        };
        if matching.len() != 1 {
            return Err(
                "ROM discovery requires one unambiguous Apple_HFS boot partition. Select its partition or explicitly supply a supported ROM.".into(),
            );
        }
        matching[0]
    } else {
        if partition.is_some() {
            return Err("A boot partition was selected on media without an Apple partition map.".into());
        }
        (None, 0u64, before.len() / 512)
    };

    let base = part_start * 512;
    let head = reader.read_at(base + 1024, 512, "volume header")?;
    let is_plus = &head[..2] == b"H+"
        || &head[..2] == b"HX"
        || (&head[..2] == b"BD" && (&head[124..126] == b"H+" || &head[124..126] == b"HX"));

    let (data, catalog_path, filesystem) = if is_plus {
        let mut vol = HfsPlusVolume::open(&mut reader, part_start, part_blocks, true)
            .map_err(|e| format!("Cannot read the boot media's HFS+ ROM: {e}"))?;
        if vol.catalog.logical_size > MAX_CATALOG_BYTES {
            return Err("The HFS+ catalog exceeds the bounded ROM discovery limit.".into());
        }
        let blessed = vol.finder_osx_system_cnid;
        if blessed == 0 {
            return Err("The volume has no blessed System Folder; choose bootable NewWorld media.".into());
        }
        let items = vol.catalog_inventory(&mut reader)?;
        let matches: Vec<_> = items
            .into_iter()
            .filter(|i| {
                !i.is_folder
                    && i.parent_cnid == blessed
                    && &i.file_type == b"tbxi"
                    && &i.file_creator == b"chrp"
            })
            .collect();
        if matches.len() != 1 {
            return Err(format!(
                "Expected one tbxi/chrp ROM in the blessed System Folder, found {}. Choose bootable supported media or explicitly supply a supported ROM.",
                matches.len()
            ));
        }
        let node = &matches[0];
        let df = node
            .data_fork
            .as_ref()
            .ok_or_else(|| "ROM catalog entry lacks a data fork".to_string())?;
        if df.size == 0 || df.size > MAX_ROM_BYTES {
            return Err("The ROM data fork has an invalid or unsupported size.".into());
        }
        let raw_fork = crate::hfs_receipt::Fork {
            logical_size: df.size,
            total_blocks: df.total_blocks,
            extents: df.extents.clone(),
        };
        let resolved_fork = vol.resolve_fork(&mut reader, &raw_fork, node.cnid, 0)?;
        let bytes = vol.read_fork(&mut reader, &resolved_fork, "ROM data fork")?;
        (bytes, node.path.clone(), "hfsplus".to_string())
    } else {
        let mut vol = HfsClassicVolume::open(&mut reader, base, Some(part_blocks * 512))
            .map_err(|e| format!("Cannot read the boot media's ROM: {e}"))?;
        if (vol.ct_fl_size as u64).max(vol.xt_fl_size as u64) > MAX_CATALOG_BYTES {
            return Err("The HFS catalog exceeds the bounded ROM discovery limit.".into());
        }
        if vol.blessed == 0 {
            return Err("The volume has no blessed System Folder; choose bootable NewWorld media.".into());
        }
        let candidates = vol.find_files(&mut reader, Some(b"tbxi"), Some(b"chrp"))?;
        let selected: Vec<_> = candidates
            .into_iter()
            .filter(|f| f.parent == vol.blessed)
            .collect();
        if selected.len() != 1 {
            return Err(format!(
                "Expected one tbxi/chrp ROM in the blessed System Folder, found {}. Choose bootable supported media or explicitly supply a supported ROM.",
                selected.len()
            ));
        }
        let node = &selected[0];
        if node.dlen == 0 || node.dlen as u64 > MAX_ROM_BYTES {
            return Err("The ROM data fork has an invalid or unsupported size.".into());
        }
        let bytes = vol.read_fork(&mut reader, node, false)?;
        let rel_path = vol.path_of(&mut reader, node.parent, &node.name)?;
        (bytes, rel_path.join(":"), "hfs".to_string())
    };

    let after_snap = file_snapshot(&std::fs::metadata(&source).map_err(|e| e.to_string())?);
    if after_snap != before_snap {
        return Err("The source media changed during ROM discovery; retry while stopped.".into());
    }

    let (spec, sha256, md5) = match_rom_identity(&data)?;
    if let Some(allowed) = allowed_assets {
        if !allowed.contains(&spec.asset) {
            return Err(format!(
                "Automatic boot-media ROM selection for this consumer is not yet qualified for {}. Use supported boot media or a validated manual ROM override.",
                spec.family
            ));
        }
    }
    let cached = cache_rom_bytes(&data, &sha256, cache_dir)?;
    Ok(ResolvedRom {
        path: cached.to_string_lossy().into_owned(),
        source_path: source.to_string_lossy().into_owned(),
        source_size: before.len(),
        source_mtime_ns: before_snap.3,
        filesystem,
        catalog_path,
        partition_index: part_idx,
        partition_offset_bytes: Some(part_start * 512),
        partition_size_bytes: Some(part_blocks * 512),
        source_device: Some(before_snap.0),
        source_inode: Some(before_snap.1),
        source_ctime_ns: Some(before_snap.4),
        sha256,
        md5,
        family: spec.family.into(),
        asset: spec.asset.into(),
    })
}

// ------------------------------------------------------------------ Native HFS+ (hdiutil boundary)

/// Cross-platform verification of native writable HFS+ APM container contract (`native-hfsplus.py verify`).
pub fn verify_native_hfsplus(image: &Path) -> Result<(), String> {
    let meta = std::fs::metadata(image)
        .map_err(|e| format!("cannot stat {}: {e}", image.display()))?;
    let size = meta.len();
    if size < 3 * 512 || !size.is_multiple_of(512) {
        return Err("created media is not complete 512-byte blocks".into());
    }
    let media_blocks = size / 512;
    let mut fp = File::open(image).map_err(|e| e.to_string())?;
    let block0 = read_at_exact_or_short(&mut fp, 0, 512)?;
    let first = read_at_exact_or_short(&mut fp, 512, 512)?;
    if &block0[..2] != b"ER" || &first[..2] != b"PM" {
        return Err("created media lacks a DDM or Apple Partition Map".into());
    }
    let block_size = be16(&block0, 2)? as u64;
    let block_count = be32(&block0, 4)? as u64;
    if block_size != 512 || block_count != media_blocks {
        return Err("DDM does not describe the complete 512-byte-block media".into());
    }
    let count = be32(&first, 4)?;
    if !(1..=256).contains(&count) {
        return Err(format!("unsafe APM entry count: {count}"));
    }
    let mut entries = Vec::with_capacity(count as usize);
    for idx in 1..=count as usize {
        let entry = read_at_exact_or_short(&mut fp, idx as u64 * 512, 512)?;
        if &entry[..2] != b"PM" {
            return Err(format!("invalid APM entry {idx}"));
        }
        if be32(&entry, 4)? != count {
            return Err(format!("APM entry {idx} disagrees about the map size"));
        }
        let start = be32(&entry, 8)? as u64;
        let blocks = be32(&entry, 12)? as u64;
        let ptype = mac_roman::decode_cstr_latin1(&entry[48..80]);
        let status = be32(&entry, 0x58)?;
        if blocks == 0 || start >= media_blocks || blocks > media_blocks - start {
            return Err(format!("APM entry {idx} is empty or outside the media"));
        }
        entries.push((idx, ptype, start, blocks, status));
    }
    let (_, map_type, map_start, map_blocks, _) = &entries[0];
    if map_type != "Apple_partition_map" || *map_start != 1 || *map_blocks < count as u64 {
        return Err("APM entry 1 is not an exact Apple_partition_map self-entry".into());
    }
    for (left, e1) in entries.iter().enumerate() {
        let a0 = e1.2;
        let a1 = a0 + e1.3;
        for e2 in &entries[left + 1..] {
            let b0 = e2.2;
            let b1 = b0 + e2.3;
            if a0.max(b0) < a1.min(b1) {
                return Err(format!("APM entries {} and {} overlap", e1.0, e2.0));
            }
        }
    }
    let hfs: Vec<_> = entries
        .iter()
        .filter(|e| e.1 == "Apple_HFS")
        .collect();
    if hfs.len() != 1 {
        return Err("APM must contain exactly one Apple_HFS partition".into());
    }
    let start = hfs[0].2;
    let status = hfs[0].4;
    if (status & 0x20) == 0 {
        return Err("writable product Apple_HFS partition is locked".into());
    }
    let header = read_at_exact_or_short(&mut fp, (start + 2) * 512, 512)?;
    if &header[..2] == b"HX" {
        return Err("HFSX is not an accepted product filesystem".into());
    }
    if &header[..2] != b"H+" {
        return Err("Apple_HFS partition is not HFS+".into());
    }
    let attrs = be32(&header, 4)?;
    if (attrs & 0x0000_2000) != 0 {
        return Err("journaled HFS+ is not accepted product media".into());
    }
    Ok(())
}

// Serialize macOS `hdiutil` device creation, attachment, and teardown across both
// in-process threads and isolated child processes (`native-hfsplus.py` contract).
// Thread-reentrant so composite builders (`build_native_hfsplus_from_dir`) can
// hold the lock across `create_native_hfsplus` + `attach_native_hfsplus` +
// `detach_native_hfsplus` without self-deadlock, and explicitly unlocks `flock`
// (`LOCK_UN`) on outer Drop so concurrent fork-before-exec descriptors in sibling
// test threads cannot extend the kernel lease lifetime.
static NATIVE_BUILD_PROCESS_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
std::thread_local! {
    static NATIVE_BUILD_LOCK_DEPTH: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}

pub struct NativeBuildLock {
    creator_pid: u32,
    file: Option<File>,
    _guard: Option<std::sync::MutexGuard<'static, ()>>,
}

impl NativeBuildLock {
    pub fn acquire() -> Result<Self, String> {
        let pid = std::process::id();
        let depth = NATIVE_BUILD_LOCK_DEPTH.with(|d| d.get());
        if depth > 0 {
            NATIVE_BUILD_LOCK_DEPTH.with(|d| d.set(depth + 1));
            return Ok(Self {
                creator_pid: pid,
                file: None,
                _guard: None,
            });
        }
        let guard = NATIVE_BUILD_PROCESS_LOCK
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let lock_path = std::env::temp_dir().join("newsheep-native-hfsplus-build.lock");
        if let Some(parent) = lock_path.parent() {
            let _ = std::fs::create_dir_all(parent);
        }
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .open(&lock_path)
            .map_err(|e| format!("cannot open native-hfsplus build lock: {e}"))?;
        #[cfg(unix)]
        {
            loop {
                let rc = unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX) };
                if rc == 0 {
                    break;
                }
                let err = std::io::Error::last_os_error();
                if err.kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(format!(
                    "cannot acquire native-hfsplus build lock: {err}"
                ));
            }
        }
        NATIVE_BUILD_LOCK_DEPTH.with(|d| d.set(1));
        Ok(Self {
            creator_pid: pid,
            file: Some(file),
            _guard: Some(guard),
        })
    }
}

impl Drop for NativeBuildLock {
    fn drop(&mut self) {
        let remaining = NATIVE_BUILD_LOCK_DEPTH.with(|d| {
            let cur = d.get();
            let next = cur.saturating_sub(1);
            d.set(next);
            next
        });
        if self.file.is_some() {
            debug_assert_eq!(
                remaining, 0,
                "outer NativeBuildLock dropped before nested reentrant guard"
            );
        }
        #[cfg(unix)]
        if self.creator_pid == std::process::id() {
            if let Some(ref file) = self.file {
                unsafe {
                    libc::flock(file.as_raw_fd(), libc::LOCK_UN);
                }
            }
        }
    }
}

#[cfg(target_os = "macos")]
pub fn create_native_hfsplus(image: &Path, size_bytes: u64, name: &str) -> Result<(), String> {
    use std::process::Command;
    let _lock = NativeBuildLock::acquire()?;
    if let Ok(meta) = std::fs::metadata(image) {
        if meta.len() != 0 {
            return Err(format!(
                "refusing to replace existing image: {}",
                image.display()
            ));
        }
        std::fs::remove_file(image).map_err(|e| e.to_string())?;
    }
    if let Some(parent) = image.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    let is_dmg = image.extension().and_then(|s| s.to_str()) == Some("dmg");
    let generated = if is_dmg {
        image.to_path_buf()
    } else {
        let fname = image
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("image");
        image.with_file_name(format!("{fname}.dmg"))
    };

    const TRANSIENT_ERR: &str = "create failed - error 0xf8da0001";
    let mut last_err = String::new();
    for attempt in 1..=3u64 {
        let existed = generated.exists();
        let out = Command::new("/usr/bin/hdiutil")
            .args([
                "create",
                "-size",
                &size_bytes.to_string(),
                "-fs",
                "HFS+",
                "-volname",
                name,
                "-layout",
                "SPUD",
                "-type",
                "UDIF",
            ])
            .arg(&generated)
            .output()
            .map_err(|e| format!("hdiutil create failed: {e}"))?;
        if out.status.success() {
            last_err.clear();
            break;
        }
        let msg = format!(
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        )
        .trim()
        .to_string();
        if !msg.contains(TRANSIENT_ERR) || attempt == 3 {
            return Err(format!("hdiutil create failed: {msg}"));
        }
        last_err = msg;
        if !existed {
            let _ = std::fs::remove_file(&generated);
        }
        std::thread::sleep(std::time::Duration::from_secs(attempt));
    }
    if !last_err.is_empty() {
        return Err(last_err);
    }

    if generated != image {
        std::fs::rename(&generated, image).map_err(|e| e.to_string())?;
    }

    // Label Apple_HFS partition name in MacRoman (matching native-hfsplus.py)
    let mut fp = OpenOptions::new()
        .read(true)
        .write(true)
        .open(image)
        .map_err(|e| e.to_string())?;
    let first = read_at_exact_or_short(&mut fp, 512, 512)?;
    let count = be32(&first, 4)?;
    let encoded = mac_roman::encode_lossy(name);
    let len = encoded.len().min(31);
    for idx in 1..=count {
        let mut entry = read_at_exact_or_short(&mut fp, idx as u64 * 512, 512)?;
        if mac_roman::decode_cstr_latin1(&entry[48..80]) == "Apple_HFS" {
            entry[16..48].fill(0);
            entry[16..16 + len].copy_from_slice(&encoded[..len]);
            fp.seek(SeekFrom::Start(idx as u64 * 512))
                .map_err(|e| e.to_string())?;
            fp.write_all(&entry).map_err(|e| e.to_string())?;
        }
    }
    fp.sync_all().map_err(|e| e.to_string())?;
    verify_native_hfsplus(image)
}

#[cfg(not(target_os = "macos"))]
pub fn create_native_hfsplus(_image: &Path, _size_bytes: u64, _name: &str) -> Result<(), String> {
    Err("Writable HFS+ product media requires native macOS disk-image support; nothing was created or mounted.".into())
}

#[cfg(target_os = "macos")]
fn run_host_tool(program: &str, args: &[&str]) -> Result<Vec<u8>, String> {
    let out = std::process::Command::new(program)
        .args(args)
        .output()
        .map_err(|e| format!("{program} failed: {e}"))?;
    if out.status.success() {
        return Ok(out.stdout);
    }
    let detail = [out.stdout, out.stderr].concat();
    Err(format!("{program} failed: {}", String::from_utf8_lossy(&detail).trim()))
}

/// What macOS reports about the image and private mountpoint named by a mount record.
#[cfg(any(target_os = "macos", test))]
#[derive(Debug, PartialEq)]
enum HostAttachment {
    /// Proven: neither the image nor the mountpoint is attached.
    Absent,
    /// Exactly one attachment has both; this is its whole-disk device.
    Exact(String),
    /// Not provable either way, with the reason. Callers must fail closed.
    Uncertain(String),
}

#[cfg(any(target_os = "macos", test))]
const UNCERTAIN_OWNERSHIP: &str =
    "ownership is uncertain and the image must not be returned to the guest";

/// Read `hdiutil info -plist` output against `record`. Pure, so fixtures can cover it.
#[cfg(any(target_os = "macos", test))]
fn attachment_from_info(record: &serde_json::Value, info: Result<&[u8], String>) -> HostAttachment {
    use HostAttachment::{Absent, Exact, Uncertain};
    // hdiutil reports the path it was given, so compare resolved paths; a file that is gone can
    // only be compared as written.
    let resolve = |path: &str| Path::new(path).canonicalize().unwrap_or_else(|_| path.into());
    let named = |key: &str| record[key].as_str().filter(|p| !p.is_empty()).map(resolve);
    let (Some(image), Some(mountpoint)) = (named("image"), named("mountpoint")) else {
        return Uncertain("the mount record does not name its image and mountpoint".into());
    };
    let info = match info.map(plist::from_bytes::<plist::Value>) {
        Ok(Ok(info)) => info,
        Ok(Err(e)) => return Uncertain(format!("hdiutil info was unreadable: {e}")),
        Err(e) => return Uncertain(e),
    };
    let Some(images) = info
        .as_dictionary()
        .and_then(|d| d.get("images"))
        .and_then(|v| v.as_array())
    else {
        return Uncertain("hdiutil info listed no images".into());
    };
    let recorded = record["device"].as_str().unwrap_or("");
    let (mut related, mut unnamed) = (0, false);
    let mut exact = None;
    for attached in images {
        let field = |key: &str| attached.as_dictionary().and_then(|d| d.get(key));
        // A plain string, never a list: the RC3 helper iterated it and compared characters.
        let Some(path) = field("image-path").and_then(|v| v.as_string()) else {
            // It could be ours, so it rules out proof of absence.
            unnamed = true;
            continue;
        };
        let entities = field("system-entities").and_then(|v| v.as_array());
        let values = |key: &'static str| {
            entities
                .into_iter()
                .flatten()
                .filter_map(move |e| e.as_dictionary()?.get(key)?.as_string())
        };
        let is_image = resolve(path) == image;
        let mounts = values("mount-point").filter(|m| resolve(m) == mountpoint).count();
        // Without a mount, our image path and the recorded device together still prove ownership.
        let unmounted = values("mount-point").next().is_none();
        if !is_image && mounts == 0 {
            continue;
        }
        related += 1;
        // The whole disk is the detach identity; its mounted slice only proves ownership.
        let mut disks = values("dev-entry").filter(|dev| {
            dev.strip_prefix("/dev/disk")
                .is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))
        });
        if let (true, Some(disk), None) = (is_image, disks.next(), disks.next()) {
            if mounts == 1 || (unmounted && disk == recorded) {
                exact = Some(disk.to_string());
            }
        }
    }
    match (related, exact) {
        (0, _) if unnamed => {
            Uncertain("hdiutil info listed an attachment without its image".into())
        }
        (0, _) => Absent,
        (1, Some(disk)) => Exact(disk),
        _ => Uncertain("could not resolve one exact device for the image and mountpoint".into()),
    }
}

/// Whether a `ps` command listing shows an `hdiutil attach` that has not finished.
#[cfg(any(target_os = "macos", test))]
fn attach_in_progress(processes: &str) -> bool {
    processes.lines().any(|line| {
        let mut words = line.split_whitespace();
        words.next().is_some_and(|w| w.rsplit('/').next() == Some("hdiutil"))
            && words.any(|w| w == "attach")
    })
}

/// One look at the host: `hdiutil info -plist`, and why absence cannot be concluded from it.
#[cfg(any(target_os = "macos", test))]
struct HostProbe {
    info: Result<Vec<u8>, String>,
    absence_blocked: Option<String>,
}

#[cfg(any(target_os = "macos", test))]
impl HostProbe {
    fn attachment(&self, record: &serde_json::Value) -> HostAttachment {
        let info = self.info.as_deref().map_err(Clone::clone);
        match (attachment_from_info(record, info), &self.absence_blocked) {
            (HostAttachment::Absent, Some(why)) => HostAttachment::Uncertain(why.clone()),
            (attachment, _) => attachment,
        }
    }
}

/// Detach the device that holds `record`'s image and retire the record, or keep it and fail
/// closed.
///
/// The recorded device number is never trusted by itself: after an eject or a host restart macOS
/// gives the same number to another image, and forcing that one out would lose someone's data.
#[cfg(any(target_os = "macos", test))]
fn detach_recorded(
    state_path: &Path,
    record: &serde_json::Value,
    probe: impl Fn() -> HostProbe,
    run: impl Fn(&str, &[&str]) -> Result<(), String>,
) -> Result<(), String> {
    const HDIUTIL: &str = "/usr/bin/hdiutil";
    let uncertain = |why: String| Err(format!("{why}; {UNCERTAIN_OWNERSHIP}"));
    let retire = || std::fs::remove_file(state_path).map_err(|e| e.to_string());
    let device = match probe().attachment(record) {
        HostAttachment::Absent => return retire(),
        HostAttachment::Exact(device) => device,
        HostAttachment::Uncertain(why) => {
            return uncertain(format!("could not prove which device holds the image ({why})"))
        }
    };
    // From here on, look for the image on the device it was just proven to hold.
    let mut proven = record.clone();
    proven["device"] = device.as_str().into();
    // Escalate only the measured busy case. macOS once kept the exact device but dropped its
    // mountpoint; diskutil released its filesystems, after which a plain detach ejected it.
    let steps: [(&str, &[&str]); 4] = [
        (HDIUTIL, &["detach", &device]),
        (HDIUTIL, &["detach", "-force", &device]),
        ("/usr/sbin/diskutil", &["unmountDisk", "force", &device]),
        (HDIUTIL, &["detach", &device]),
    ];
    for (index, (program, args)) in steps.iter().enumerate() {
        // A step that reported failure can still have released the device, so prove ownership
        // again before each next one.
        if index > 0 {
            match probe().attachment(&proven) {
                HostAttachment::Exact(now) if now == device => {}
                HostAttachment::Absent => return retire(),
                _ => return uncertain(format!("{device} may no longer hold the image")),
            }
        }
        match run(program, args) {
            Ok(()) if *program == HDIUTIL => return retire(),
            Ok(()) => {}
            Err(e) if index < 2 && e.contains("Resource busy") => {}
            Err(e) => return uncertain(e),
        }
    }
    unreachable!("the last step is a detach, which returns either way")
}

/// Settle the record of an attach that failed, and return the error to report.
#[cfg(any(target_os = "macos", test))]
fn settle_failed_attach(state_path: &Path, attachment: HostAttachment, detail: String) -> String {
    if attachment == HostAttachment::Absent {
        // Nothing is attached, so a leftover record would only quarantine a free image.
        let _ = std::fs::remove_file(state_path);
        return detail;
    }
    format!("{detail}; macOS may still have the image attached, so {UNCERTAIN_OWNERSHIP}")
}

/// Ask macOS who owns the image and mountpoint in `record`.
#[cfg(target_os = "macos")]
fn probe_host(record: &serde_json::Value) -> HostProbe {
    use std::os::unix::fs::MetadataExt;
    // An app that died during attach leaves its hdiutil child running, and `hdiutil info` does not
    // list that image until the child finishes. Look for the child FIRST: in the other order it
    // could finish between the two checks and be missed by both. Any attach counts, because `ps`
    // cannot tie one to this record reliably; an unrelated one only delays the answer.
    let attaching = match run_host_tool("/bin/ps", &["-axo", "command="]) {
        Ok(list) => attach_in_progress(&String::from_utf8_lossy(&list))
            .then(|| "an hdiutil attach is still running".to_string()),
        Err(e) => Some(e),
    };
    let info = run_host_tool("/usr/bin/hdiutil", &["info", "-plist"]);
    // Callers delete the mountpoint's folder once the record is gone. Never let that reach a live
    // volume that hdiutil did not list.
    let mountpoint = Path::new(record["mountpoint"].as_str().unwrap_or(""));
    let device = |path: &Path| std::fs::symlink_metadata(path).map(|m| m.dev());
    let unmounted = match (device(mountpoint), mountpoint.parent().map(device)) {
        (Err(e), _) => e.kind() == std::io::ErrorKind::NotFound,
        (Ok(own), Some(Ok(parent))) => own == parent,
        _ => false,
    };
    HostProbe {
        info,
        absence_blocked: attaching
            .or_else(|| (!unmounted).then(|| "the private mountpoint may still be mounted".into())),
    }
}

#[cfg(target_os = "macos")]
pub fn attach_native_hfsplus(image: &Path, state_path: &Path) -> Result<(), String> {
    use std::process::Command;
    let _lock = NativeBuildLock::acquire()?;
    verify_native_hfsplus(image)?;
    if state_path.exists() {
        return Err(format!(
            "private mount state already exists: {}",
            state_path.display()
        ));
    }
    let mountpoint = state_path
        .parent()
        .ok_or_else(|| "invalid mount state path".to_string())?
        .join("volume");
    std::fs::create_dir_all(&mountpoint).map_err(|e| e.to_string())?;
    let canonical_img = image.canonicalize().map_err(|e| e.to_string())?;
    let canonical_mp = mountpoint.canonicalize().map_err(|e| e.to_string())?;
    let mut record = serde_json::json!({
        "version": 1,
        "image": canonical_img,
        "mountpoint": canonical_mp,
        "device": "",
        "phase": "attaching",
    });
    write_mount_state(state_path, &record)?;

    let out = Command::new("/usr/bin/hdiutil")
        .args([
            "attach",
            "-imagekey",
            "diskimage-class=CRawDiskImage",
            "-readwrite",
            "-nobrowse",
            "-noverify",
            "-owners",
            "on",
            "-mountpoint",
        ])
        .arg(&mountpoint)
        .arg(image)
        .output();
    let out = match out {
        Ok(out) if out.status.success() => out,
        // hdiutil can fail, or be killed, after macOS attached the image.
        failed => {
            let detail = match failed {
                Ok(out) => format!(
                    "{}{}",
                    String::from_utf8_lossy(&out.stdout),
                    String::from_utf8_lossy(&out.stderr)
                ),
                Err(e) => e.to_string(),
            };
            return Err(settle_failed_attach(
                state_path,
                probe_host(&record).attachment(&record),
                format!("hdiutil attach failed: {}", detail.trim()),
            ));
        }
    };
    let stdout = String::from_utf8_lossy(&out.stdout);
    let device = stdout
        .split_whitespace()
        .find(|w| w.starts_with("/dev/disk"))
        .map(str::to_string)
        .ok_or_else(|| {
            format!(
                "macOS mounted the image but did not identify its device; ownership is uncertain and the image must not be returned to the guest: {stdout}"
            )
        })?;
    record["device"] = serde_json::Value::String(device);
    record["phase"] = serde_json::Value::String("mounted".into());
    if let Err(err) = write_mount_state(state_path, &record) {
        // The pre-attach record is still on disk, and stays there if the detach fails: it is the
        // only evidence that macOS owns the image.
        return Err(match detach_native_record(state_path, &record) {
            Ok(()) => format!("could not record private mount state: {err}"),
            Err(detach) => format!("could not record private mount state ({err}); {detach}"),
        });
    }
    Ok(())
}

#[cfg(not(target_os = "macos"))]
pub fn attach_native_hfsplus(_image: &Path, _state_path: &Path) -> Result<(), String> {
    Err("Writable HFS+ product media requires native macOS disk-image support; nothing was created or mounted.".into())
}

#[cfg(target_os = "macos")]
pub fn detach_native_hfsplus(state_path: &Path) -> Result<(), String> {
    let _lock = NativeBuildLock::acquire()?;
    if !state_path.exists() {
        return Ok(());
    }
    let text = std::fs::read_to_string(state_path).map_err(|e| e.to_string())?;
    let record: serde_json::Value = serde_json::from_str(&text).map_err(|e| e.to_string())?;
    // The shell recovery test links core as a dependency, without its cfg(test).
    #[cfg(any(test, feature = "test-support"))]
    if std::env::var("NS_NATIVE_HFSPLUS_FAULT").as_deref() == Ok("detach") {
        return Err("simulated detach failure".into());
    }
    detach_native_record(state_path, &record)
}

#[cfg(target_os = "macos")]
fn detach_native_record(state_path: &Path, record: &serde_json::Value) -> Result<(), String> {
    detach_recorded(
        state_path,
        record,
        || probe_host(record),
        |program, args| run_host_tool(program, args).map(drop),
    )
}

#[cfg(not(target_os = "macos"))]
pub fn detach_native_hfsplus(_state_path: &Path) -> Result<(), String> {
    Err("Writable HFS+ product media requires native macOS disk-image support; nothing was created or mounted.".into())
}

#[cfg(target_os = "macos")]
pub fn build_native_hfsplus_from_dir(
    source_dir: &Path,
    image: &Path,
    size_bytes: u64,
    name: &str,
) -> Result<(), String> {
    use std::process::Command;
    let _lock = NativeBuildLock::acquire()?;
    create_native_hfsplus(image, size_bytes, name)?;
    let fname = image
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("image");
    let state_path = image
        .parent()
        .unwrap_or_else(|| Path::new("."))
        .join(format!(".{fname}.native-mount.json"));
    let res = (|| -> Result<(), String> {
        attach_native_hfsplus(image, &state_path)?;
        let mp = state_path.parent().unwrap().join("volume");
        let ditto = Command::new("/usr/bin/ditto")
            .args(["--rsrc", "--extattr"])
            .arg(source_dir)
            .arg(&mp)
            .output()
            .map_err(|e| e.to_string())?;
        if !ditto.status.success() {
            return Err(String::from_utf8_lossy(&ditto.stderr).trim().to_string());
        }
        Ok(())
    })();
    if let Err(err) = res {
        let cleanup = detach_native_hfsplus(&state_path);
        if let Err(ce) = cleanup {
            return Err(ce);
        }
        if !err.contains("ownership is uncertain") {
            let _ = std::fs::remove_file(image);
        }
        return Err(err);
    }
    detach_native_hfsplus(&state_path)
}

#[cfg(not(target_os = "macos"))]
pub fn build_native_hfsplus_from_dir(
    _source_dir: &Path,
    _image: &Path,
    _size_bytes: u64,
    _name: &str,
) -> Result<(), String> {
    Err("Building HFS+ image from folder requires macOS hdiutil/ditto".into())
}

fn write_mount_state(state_path: &Path, record: &serde_json::Value) -> Result<(), String> {
    if let Some(parent) = state_path.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    let tmp = state_path.with_file_name(format!(
        "{}.tmp",
        state_path
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("state")
    ));
    std::fs::write(&tmp, serde_json::to_string(record).map_err(|e| e.to_string())?)
        .map_err(|e| e.to_string())?;
    std::fs::rename(&tmp, state_path).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_dir(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!(
            "ss-media-ops-{tag}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn inspects_and_verifies_synthetic_hfsplus_apm_container() {
        let dir = temp_dir("hfsplus");
        let img = dir.join("work.dsk");
        let total_blocks = 128u32;
        let part_start = 64u32;
        let part_blocks = 64u32;
        let mut bytes = vec![0u8; total_blocks as usize * BS];
        apm::write_be16(&mut bytes, 0, apm::DDM_SIG);
        apm::write_be16(&mut bytes, apm::DDM_BLK_SIZE, BS as u16);
        apm::write_be32(&mut bytes, apm::DDM_BLK_COUNT, total_blocks);
        apm::set_pm_entry(
            &mut bytes,
            1,
            2,
            1,
            2,
            b"Apple",
            "Apple_partition_map",
            0x3F,
            0,
            None,
        );
        apm::set_pm_entry(
            &mut bytes,
            2,
            2,
            part_start,
            part_blocks,
            b"WorkVol",
            "Apple_HFS",
            apm::STATUS_WRITABLE,
            0,
            None,
        );
        let vh = (part_start as usize + 2) * BS;
        bytes[vh..vh + 2].copy_from_slice(b"H+");
        std::fs::write(&img, &bytes).unwrap();

        verify_native_hfsplus(&img).unwrap();
        let info = inspect_media(&img).unwrap();
        assert_eq!(info.kind, "apm-hfsplus-data");
        assert_eq!(info.volume, "WorkVol");
        assert_eq!(info.partition_index, Some(2));
        assert_eq!(info.partition_locked, Some(false));

        std::fs::remove_dir_all(&dir).unwrap();
    }

    const INFO_IMAGE: &str = "/ss-no-such-dir/x.dsk";
    const INFO_MOUNT: &str = "/ss-no-such-dir/volume";

    fn mount_record(device: &str) -> serde_json::Value {
        serde_json::json!({
            "version": 1, "image": INFO_IMAGE, "mountpoint": INFO_MOUNT,
            "device": device, "phase": if device.is_empty() { "attaching" } else { "mounted" },
        })
    }

    /// One `images` entry shaped like macOS 27 output for our own attach flags.
    fn info_entry(image: &str, disk: &str, mount: Option<&str>) -> String {
        let mount = mount
            .map(|m| format!("<key>mount-point</key><string>{m}</string>"))
            .unwrap_or_default();
        format!(
            "<dict><key>diskimages2</key><false/><key>hdid-pid</key><integer>10746</integer>\
             <key>image-path</key><string>{image}</string><key>system-entities</key><array>\
             <dict><key>content-hint</key><string>Apple_partition_scheme</string>\
             <key>dev-entry</key><string>{disk}</string></dict>\
             <dict><key>dev-entry</key><string>{disk}s1</string></dict>\
             <dict><key>dev-entry</key><string>{disk}s2</string>{mount}</dict></array></dict>"
        )
    }

    fn info_plist(entries: &[String]) -> Vec<u8> {
        format!(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict>\
             <key>framework</key><string>704</string><key>images</key><array>{}</array>\
             </dict></plist>",
            entries.concat()
        )
        .into_bytes()
    }

    #[test]
    fn hdiutil_info_proves_absent_exact_or_uncertain_ownership() {
        let read = |entries: &[String]| {
            attachment_from_info(&mount_record(""), Ok(&info_plist(entries)))
        };
        let other = info_entry("/ss-other/y.dmg", "/dev/disk9", Some("/Volumes/Y"));
        let ours = info_entry(INFO_IMAGE, "/dev/disk13", Some(INFO_MOUNT));

        assert_eq!(read(&[]), HostAttachment::Absent);
        assert_eq!(read(&[other.clone()]), HostAttachment::Absent);
        assert_eq!(
            read(&[other.clone(), ours.clone()]),
            HostAttachment::Exact("/dev/disk13".into())
        );

        let pathless = "<dict><key>system-entities</key><array/></dict>".to_string();
        for (why, entries) in [
            ("attached but not mounted", vec![info_entry(INFO_IMAGE, "/dev/disk13", None)]),
            (
                "attached and mounted elsewhere",
                vec![info_entry(INFO_IMAGE, "/dev/disk13", Some("/Volumes/X"))],
            ),
            (
                "another image at our mountpoint",
                vec![info_entry("/ss-other/y.dmg", "/dev/disk9", Some(INFO_MOUNT))],
            ),
            ("attached twice", vec![ours.clone(), info_entry(INFO_IMAGE, "/dev/disk14", None)]),
            ("an attachment without a path", vec![other, pathless]),
        ] {
            assert!(matches!(read(&entries), HostAttachment::Uncertain(_)), "{why}");
        }

        for (why, info) in [
            ("hdiutil failed", Err("hdiutil info failed".to_string())),
            ("not a plist", Ok(&b"hdiutil: Resource temporarily unavailable"[..])),
            ("no images list", Ok(&b"<plist version=\"1.0\"><dict/></plist>"[..])),
        ] {
            let read = attachment_from_info(&mount_record(""), info);
            assert!(matches!(read, HostAttachment::Uncertain(_)), "{why}");
        }
        let nameless = serde_json::json!({"device": ""});
        assert!(matches!(
            attachment_from_info(&nameless, Ok(&info_plist(&[]))),
            HostAttachment::Uncertain(_)
        ));
    }

    #[test]
    fn an_orphaned_hdiutil_attach_is_seen_in_the_process_list() {
        assert!(attach_in_progress("/sbin/launchd\n/usr/bin/hdiutil attach -readwrite /x.dsk\n"));
        assert!(!attach_in_progress("/usr/bin/hdiutil info -plist\nvim hdiutil attach\n"));
    }

    /// Runs `detach_recorded` against successive `hdiutil info` replies, the last one repeating.
    /// Each command it issues is logged as `program args`; `busy` of them fail as busy.
    fn run_detach(
        device: &str,
        replies: &[Result<Vec<u8>, String>],
        busy: usize,
    ) -> (Result<(), String>, Vec<String>, bool) {
        use std::cell::{Cell, RefCell};
        let dir = temp_dir("detach-recorded");
        let state = dir.join("mount.json");
        let record = mount_record(device);
        write_mount_state(&state, &record).unwrap();
        let (asked, issued) = (Cell::new(0), RefCell::new(Vec::new()));
        let result = detach_recorded(
            &state,
            &record,
            || {
                let reply = &replies[asked.get().min(replies.len() - 1)];
                asked.set(asked.get() + 1);
                HostProbe {
                    info: reply.clone(),
                    absence_blocked: None,
                }
            },
            |program, args| {
                issued.borrow_mut().push(format!("{program} {}", args.join(" ")));
                if issued.borrow().len() <= busy {
                    Err("hdiutil: couldn't eject: Resource busy".into())
                } else {
                    Ok(())
                }
            },
        );
        let kept = state.exists();
        std::fs::remove_dir_all(&dir).unwrap();
        (result, issued.into_inner(), kept)
    }

    fn ours_at(disk: &str) -> Result<Vec<u8>, String> {
        Ok(info_plist(&[info_entry(INFO_IMAGE, disk, Some(INFO_MOUNT))]))
    }

    fn other_at(disk: &str) -> String {
        info_entry("/ss-other/y.dmg", disk, Some("/Volumes/Y"))
    }

    #[test]
    fn detach_touches_only_the_device_that_holds_our_image_now() {
        // The recorded number is right, missing, or stale because the image was attached again.
        for recorded in ["/dev/disk13", "", "/dev/disk4"] {
            assert_eq!(
                run_detach(recorded, &[ours_at("/dev/disk13")], 0),
                (Ok(()), vec!["/usr/bin/hdiutil detach /dev/disk13".into()], false),
                "recorded {recorded:?}"
            );
        }
        // Another image now has the recorded number, and ours is attached elsewhere or not at all.
        let both = info_plist(&[
            other_at("/dev/disk4"),
            info_entry(INFO_IMAGE, "/dev/disk13", Some(INFO_MOUNT)),
        ]);
        assert_eq!(
            run_detach("/dev/disk4", &[Ok(both)], 0),
            (Ok(()), vec!["/usr/bin/hdiutil detach /dev/disk13".into()], false)
        );
        let reused = info_plist(&[other_at("/dev/disk4")]);
        assert_eq!(run_detach("/dev/disk4", &[Ok(reused)], 0), (Ok(()), vec![], false));
        assert_eq!(run_detach("", &[Ok(info_plist(&[]))], 0), (Ok(()), vec![], false));

        // Our image on the recorded device, with its volume already unmounted, is still ours.
        let unmounted = info_plist(&[info_entry(INFO_IMAGE, "/dev/disk13", None)]);
        assert_eq!(
            run_detach("/dev/disk13", &[Ok(unmounted.clone())], 0),
            (Ok(()), vec!["/usr/bin/hdiutil detach /dev/disk13".into()], false)
        );

        for (why, recorded, reply) in [
            ("info failed", "/dev/disk4", Err("hdiutil info failed".to_string())),
            ("info failed, no device", "", Err("hdiutil info failed".to_string())),
            ("unmounted, on another device", "/dev/disk4", Ok(unmounted)),
        ] {
            let (result, issued, kept) = run_detach(recorded, &[reply], 0);
            assert!(result.unwrap_err().contains("ownership is uncertain"), "{why}");
            assert!(issued.is_empty() && kept, "{why}: {issued:?}");
        }
    }

    #[test]
    fn a_busy_detach_escalates_only_while_our_image_still_holds_the_device() {
        let ours = ours_at("/dev/disk13");
        // hdiutil was measured to drop the mountpoint while it kept the busy device.
        let unmounted = Ok(info_plist(&[info_entry(INFO_IMAGE, "/dev/disk13", None)]));
        let steps: Vec<String> = [
            "/usr/bin/hdiutil detach /dev/disk13",
            "/usr/bin/hdiutil detach -force /dev/disk13",
            "/usr/sbin/diskutil unmountDisk force /dev/disk13",
            "/usr/bin/hdiutil detach /dev/disk13",
        ]
        .map(String::from)
        .to_vec();
        for recorded in ["/dev/disk13", ""] {
            assert_eq!(
                run_detach(recorded, &[ours.clone(), unmounted.clone()], 2),
                (Ok(()), steps.clone(), false)
            );
        }
        // Before each later step our image can be gone, with its number reused, or be unknowable.
        let reused = Ok(info_plist(&[other_at("/dev/disk13")]));
        let moved = ours_at("/dev/disk14");
        for (lost, gone) in [
            (reused, true),
            (moved, false),
            (Err("hdiutil info failed".to_string()), false),
        ] {
            for held in 1..=3 {
                let mut replies = vec![ours.clone(); held];
                replies.push(lost.clone());
                let (result, issued, kept) = run_detach("/dev/disk13", &replies, 2);
                assert_eq!(issued, steps[..held], "a step ran without proof of ownership");
                assert_eq!(result.is_ok(), gone, "{result:?}");
                assert_eq!(kept, !gone);
            }
        }
        // diskutil failing too ends the escalation.
        let (result, issued, kept) = run_detach("/dev/disk13", &[ours], 3);
        assert!(result.unwrap_err().contains("ownership is uncertain") && kept);
        assert_eq!(issued, steps[..3]);
    }

    #[test]
    fn an_unfinished_attach_blocks_proof_of_absence_but_not_of_ownership() {
        let read = |entries: &[String]| {
            HostProbe {
                info: Ok(info_plist(entries)),
                absence_blocked: Some("an hdiutil attach is still running".into()),
            }
            .attachment(&mount_record(""))
        };
        assert!(matches!(read(&[]), HostAttachment::Uncertain(_)));
        assert_eq!(
            read(&[info_entry(INFO_IMAGE, "/dev/disk13", Some(INFO_MOUNT))]),
            HostAttachment::Exact("/dev/disk13".into())
        );
    }

    #[test]
    fn a_failed_attach_keeps_its_record_unless_nothing_is_attached() {
        let dir = temp_dir("failed-attach");
        let state = dir.join("mount.json");
        for (attachment, keep) in [
            (HostAttachment::Absent, false),
            (HostAttachment::Exact("/dev/disk13".into()), true),
            (HostAttachment::Uncertain("hdiutil info failed".into()), true),
        ] {
            write_mount_state(&state, &mount_record("")).unwrap();
            let error = settle_failed_attach(&state, attachment, "hdiutil attach failed".into());
            assert!(error.starts_with("hdiutil attach failed"));
            assert_eq!(state.exists(), keep);
            // `hfs_mount` keys its recovery on this phrase.
            assert_eq!(error.contains("ownership is uncertain"), keep, "{error}");
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn live_hdiutil_detach_recovers_a_record_interrupted_before_its_device_was_saved() {
        let dir = temp_dir("interrupted-attach");
        let image = dir.join("work.dsk");
        let state = dir.join("home").join("mount.json");
        create_native_hfsplus(&image, 33_554_432, "Interrupted").unwrap();

        attach_native_hfsplus(&image, &state).unwrap();
        let mut record: serde_json::Value =
            serde_json::from_str(&std::fs::read_to_string(&state).unwrap()).unwrap();
        let device = record["device"].as_str().unwrap().to_string();
        record["device"] = "".into();
        record["phase"] = "attaching".into();
        write_mount_state(&state, &record).unwrap();
        let recovered = detach_native_hfsplus(&state);
        if recovered.is_err() {
            let _ = std::process::Command::new("/usr/bin/hdiutil")
                .args(["detach", &device])
                .status();
        }
        recovered.unwrap();
        assert!(!state.exists());

        // Nothing is attached any more, so the same record must not block the Mac.
        write_mount_state(&state, &record).unwrap();
        detach_native_hfsplus(&state).unwrap();
        assert!(!state.exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn wrap_and_graft_create_profile_ready_bootable_ata_container() {
        let dir = temp_dir("wrap-graft");
        let bare = dir.join("bare.dsk");
        let mut hfs = vec![0u8; 16 * BS];
        apm::write_be16(&mut hfs, 0, apm::LK_SIG);
        apm::write_be16(&mut hfs, 2 * BS, apm::BD_SIG);
        apm::write_be32(&mut hfs, 2 * BS + 20, BS as u32);
        hfs[2 * BS + 0x24] = 6;
        hfs[2 * BS + 0x25..2 * BS + 0x25 + 6].copy_from_slice(b"BootOS");
        std::fs::write(&bare, &hfs).unwrap();

        let wrapped = dir.join("wrapped.dsk");
        let (winfo, _) = wrap_media(&bare, &wrapped, false, false).unwrap();
        assert_eq!(winfo.kind, "bare-hfs");
        let w2 = inspect_media(&wrapped).unwrap();
        assert!(w2.profile_ready());
        assert_eq!(w2.partition_index, Some(6));
        assert_eq!(w2.partition_locked, Some(true));
        let (state, digest) = generated_driver_identity(&wrapped).unwrap();
        assert_eq!(state, "current");
        assert_eq!(digest.as_deref(), Some(ata_driver::padded_driver_digest().as_str()));

        let grafted = dir.join("grafted.dsk");
        let gr = graft_media(&bare, MIN_BLANK_BYTES, Some("Target9"), &grafted, false).unwrap();
        assert_eq!(gr.source_partition, 6);
        assert_eq!(gr.target_partition, 7);

        use crate::hfs_classic::{validate_image_bounds, validate_install_bounds};
        assert!(validate_image_bounds(&grafted).is_err());
        assert!(validate_install_bounds(&grafted, Some(6)).is_err());
        validate_install_bounds(&grafted, Some(7)).unwrap();

        // A missing MDB on a nonempty or truncated target is still corruption.
        let mut disk = std::fs::read(&grafted).unwrap();
        let entry = 7 * BS;
        let blocks = apm::read_be32(&disk, entry + apm::PM_BLK_CNT).unwrap();
        for (field, invalid) in [
            (apm::PM_MAP_CNT, 6),
            (apm::PM_LG_DATA, 1),
            (apm::PM_DATA_CNT, blocks + 1),
        ] {
            let at = entry + field;
            let original = apm::read_be32(&disk, at).unwrap();
            apm::write_be32(&mut disk, at, invalid);
            std::fs::write(&grafted, &disk).unwrap();
            assert!(validate_install_bounds(&grafted, Some(7)).is_err(), "field {field}");
            apm::write_be32(&mut disk, at, original);
        }
        *disk.last_mut().unwrap() = 1;
        std::fs::write(&grafted, &disk).unwrap();
        assert!(validate_install_bounds(&grafted, Some(7)).is_err());
        disk.pop();
        std::fs::write(&grafted, &disk).unwrap();
        assert!(validate_install_bounds(&grafted, Some(7)).is_err());

        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn file_snapshot_records_full_epoch_nanoseconds() {
        let dir = temp_dir("mtime-ns");
        let file = dir.join("sample.rom");
        std::fs::write(&file, b"abcd").unwrap();
        let meta = std::fs::metadata(&file).unwrap();
        let (_, _, size, mtime_ns, ctime_ns) = file_snapshot(&meta);
        assert_eq!(size, 4);
        let expected_mtime = meta
            .mtime()
            .saturating_mul(1_000_000_000)
            .saturating_add(meta.mtime_nsec());
        let expected_ctime = meta
            .ctime()
            .saturating_mul(1_000_000_000)
            .saturating_add(meta.ctime_nsec());
        assert_eq!(mtime_ns, expected_mtime);
        assert_eq!(ctime_ns, expected_ctime);
        assert!(mtime_ns >= 1_000_000_000_000_000_000 || meta.mtime() < 1_000_000_000);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn native_build_lock_is_reentrant_on_same_thread_and_serializes_other_threads() {
        use std::sync::atomic::{AtomicBool, Ordering};
        use std::sync::Arc;

        let outer = NativeBuildLock::acquire().unwrap();
        let inner = NativeBuildLock::acquire().unwrap();
        drop(inner);

        let outer_released = Arc::new(AtomicBool::new(false));
        let worker_entered_while_held = Arc::new(AtomicBool::new(false));
        let (ready_tx, ready_rx) = std::sync::mpsc::channel();

        let released_flag = Arc::clone(&outer_released);
        let overlap_flag = Arc::clone(&worker_entered_while_held);
        let worker = std::thread::spawn(move || {
            ready_tx.send(()).unwrap();
            let _guard = NativeBuildLock::acquire().unwrap();
            if !released_flag.load(Ordering::Acquire) {
                overlap_flag.store(true, Ordering::Release);
            }
        });

        ready_rx.recv().unwrap();
        std::thread::sleep(std::time::Duration::from_millis(25));
        outer_released.store(true, Ordering::Release);
        drop(outer);
        worker.join().unwrap();
        assert!(
            !worker_entered_while_held.load(Ordering::Acquire),
            "another thread acquired NativeBuildLock while outer holder was still active"
        );
    }
}
