//! Pre-formatted Mac OS 9.2.2 system disk builder & ISO validator.
//!
//! Clean-room port of `SheepShaver/tools/sheeplib/preformat.py`. Contains zero
//! Apple-authored bytes: all driver/system/ROM resources are read and SHA-256 verified
//! at runtime from the user's own universal Mac OS 9.2.2 installer ISO.

use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashMap};
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

use crate::apm;
use crate::hfs_classic::{parse_resource_fork, FileRec, HfsClassicVolume};
use crate::hfs_receipt::FileDiskReader;
use crate::mac_roman;

pub const BS: usize = 512;
pub const PART_START: u64 = 1216;
pub const EXTRA_SECTORS: u64 = 17;
pub const WR_ALBLST: u64 = 24;
pub const EMBED_START: u64 = 5;
pub const SYSTEM_BLOCK: u64 = 4;
pub const MAX_WRAPPER_BLOCKS: u64 = 65516;
pub const WRAPPER_BLOCK_UNIT: u64 = 4096;

pub const MIN_BYTES: u64 = 2 * 1024 * 1024 * 1024;
pub const MAX_BYTES: u64 = 32 * 1024 * 1024 * 1024;
pub const SIZE_GRANULE: u64 = 1024 * 1024;
pub const MAX_FORK_BYTES: u32 = 64 * 1024 * 1024;
pub const DEFAULT_VOLUME_NAME: &str = "Macintosh HD";
pub const ROLLBACK_ENV: &str = "NS_PREFORMAT_SYSTEM_DISK";

struct PinnedPiece {
    source: &'static str,
    rtype: &'static str,
    rid: i16,
    size: usize,
    sha256: &'static str,
}

const PINNED: &[PinnedPiece] = &[
    PinnedPiece {
        source: "drive-setup",
        rtype: "ptDR",
        rid: 129,
        size: 10490,
        sha256: "f73de774c3d6a3f095f82bfb73b425c860ad598ff201ce1eb188dbce8446a8aa",
    },
    PinnedPiece {
        source: "drive-setup",
        rtype: "MDVR",
        rid: 200,
        size: 17052,
        sha256: "f0155183c595a231ad71cb1297e7d5b491ea4ae1e0db4ab4c10438b33ffcf581",
    },
    PinnedPiece {
        source: "drive-setup",
        rtype: "pDES",
        rid: 1001,
        size: 82,
        sha256: "40bdd0702806329d5730c517ac693db03b6c07b083de19b25144bb6b08442503",
    },
    PinnedPiece {
        source: "drive-setup",
        rtype: "pDES",
        rid: 1000,
        size: 82,
        sha256: "b3bfae3cf6b2ccf1a7edf9233f30b55a938a50b1cc74413b321f490800e2626f",
    },
    PinnedPiece {
        source: "drive-setup",
        rtype: "ptch",
        rid: 1025,
        size: 5946,
        sha256: "29679ba76351efef28d1108cd52437db354a9993af2b1219862b2af5aa9d3ccf",
    },
    PinnedPiece {
        source: "drive-setup",
        rtype: "ptch",
        rid: 1024,
        size: 4258,
        sha256: "8b21371bd5b9a9218a72d7346b5e58f70906ea5740ae291c97ec3d560a49dc1f",
    },
    PinnedPiece {
        source: "system",
        rtype: "boot",
        rid: 1,
        size: 1024,
        sha256: "6d03359c5438ac9306c619938704755c073a7bf0c2195716a74d48ac3ddb57ad",
    },
    PinnedPiece {
        source: "system",
        rtype: "vers",
        rid: 1,
        size: 60,
        sha256: "29d70e28d67cce51eac9347c63e6dd0c7ff2d2e433bd7317181d75290a293d22",
    },
    PinnedPiece {
        source: "system",
        rtype: "itlc",
        rid: 0,
        size: 48,
        sha256: "94ae00fbdde8a341f18ac9fa4e08a6b64a081a97b73893f5bc3f249184273db0",
    },
    PinnedPiece {
        source: "system",
        rtype: "itlb",
        rid: 0,
        size: 50,
        sha256: "e076c676e5dd9d648005f7212bf3db44e01354cf4e92a566dcaddc789d81ce14",
    },
    PinnedPiece {
        source: "system",
        rtype: "KCHR",
        rid: 0,
        size: 1422,
        sha256: "751132a9384b15dfc22a2303168247cd9517af6d66b8884358c4644aff09965a",
    },
    PinnedPiece {
        source: "system",
        rtype: "boot",
        rid: 22460,
        size: 16568,
        sha256: "1356803dd91e0035e2ef1157ba7134057ffe50174db3151fb0e2d4b8b748bcb2",
    },
    PinnedPiece {
        source: "rom",
        rtype: "vers",
        rid: 2,
        size: 34,
        sha256: "1cb0f1198f488dc05daef5de726359710331d7ad23a8664afccb38973ba63d78",
    },
];

fn source_label(s: &str) -> &'static str {
    match s {
        "drive-setup" => "Drive Setup",
        "system" => "System",
        "rom" => "Mac OS ROM",
        _ => "Unknown",
    }
}

fn sha256_hex(data: &[u8]) -> String {
    format!("{:x}", Sha256::digest(data))
}

/// Sanitize a Mac name into a legal <=27-byte MacRoman HFS volume name (#2653).
pub fn volume_name_for(mac_name: Option<&str>) -> String {
    let raw = mac_name.unwrap_or("").trim();
    let replaced = separators_to_dash(raw);
    let normalized = mac_roman::normalize_nfc(&replaced);
    let mut out = String::new();
    for ch in normalized.chars() {
        if ch.is_control() || ch.is_whitespace() {
            out.push(' ');
        } else if mac_roman::encode_char(ch).is_some() {
            out.push(ch);
        } else if let Some(base) = mac_roman::nfkd_macroman_fallback(ch) {
            out.push(base);
        }
    }
    let collapsed: String = out.split_whitespace().collect::<Vec<_>>().join(" ");
    let mut clipped = String::new();
    let mut bytes = 0usize;
    for ch in collapsed.chars() {
        if bytes + 1 > mac_roman::HFS_MAX_VOLNAME_BYTES {
            break;
        }
        clipped.push(ch);
        bytes += 1;
    }
    let trimmed = clipped.trim();
    if trimmed.is_empty() {
        DEFAULT_VOLUME_NAME.to_string()
    } else {
        trimmed.to_string()
    }
}

fn separators_to_dash(input: &str) -> String {
    let chars: Vec<char> = input.chars().collect();
    let mut out = String::with_capacity(input.len());
    let mut i = 0;
    while i < chars.len() {
        let c = chars[i];
        if c == ':' || c == '/' {
            let prev_ws = i > 0 && chars[i - 1].is_whitespace();
            let next_ws = i + 1 < chars.len() && chars[i + 1].is_whitespace();
            if prev_ws || next_ws {
                while out.ends_with(char::is_whitespace) {
                    out.pop();
                }
                if !out.is_empty() {
                    out.push(' ');
                }
                while i + 1 < chars.len() && chars[i + 1].is_whitespace() {
                    i += 1;
                }
            } else {
                out.push('-');
            }
        } else {
            out.push(c);
        }
        i += 1;
    }
    out
}

pub fn rollback_requested_with(val: Option<&str>) -> (bool, Option<String>) {
    match val {
        None | Some("1") => (false, None),
        Some("0") => (
            true,
            Some(format!("{ROLLBACK_ENV}=0 (rollback: blank disk forced)")),
        ),
        Some(other) => (
            false,
            Some(format!(
                "{ROLLBACK_ENV}={other:?} REFUSED (use 0 or 1); pre-formatting stays on"
            )),
        ),
    }
}

pub fn rollback_requested() -> (bool, Option<String>) {
    let val = std::env::var(ROLLBACK_ENV).ok();
    rollback_requested_with(val.as_deref())
}

fn stub_attr(rtype: &str, rid: i16) -> u8 {
    match (rtype, rid) {
        ("vers", 1) => 0xE0,
        ("vers", 2) => 0x20,
        ("itlc", 0) | ("itlb", 0) | ("KCHR", 0) => 0x60,
        ("boot", 2) => 0x50,
        _ => 0x00,
    }
}

/// Build a Resource Manager resource fork (256-byte header, data, then map).
pub fn build_resource_fork(items: &[(&str, i16, &[u8])]) -> Result<Vec<u8>, String> {
    if items.is_empty() {
        return Err("cannot build empty resource fork".into());
    }
    let mut data = Vec::new();
    let mut offsets = Vec::with_capacity(items.len());
    for &(_, _, body) in items {
        offsets.push(data.len() as u32);
        data.extend_from_slice(&(body.len() as u32).to_be_bytes());
        data.extend_from_slice(body);
    }

    let mut types: Vec<&str> = Vec::new();
    for &(t, _, _) in items {
        if !types.contains(&t) {
            types.push(t);
        }
    }
    let mut per_type: HashMap<&str, Vec<usize>> = HashMap::new();
    for (idx, &(t, _, _)) in items.iter().enumerate() {
        per_type.entry(t).or_default().push(idx);
    }

    let mut type_list = Vec::new();
    type_list.extend_from_slice(&((types.len() as u16).wrapping_sub(1)).to_be_bytes());
    let mut ref_at = 2u16 + 8 * types.len() as u16;
    for &t in &types {
        let tb = mac_roman::encode_strict(t)?;
        if tb.len() != 4 {
            return Err(format!("invalid 4-byte resource type {t:?}"));
        }
        let idxs = &per_type[t];
        type_list.extend_from_slice(&tb);
        type_list.extend_from_slice(&((idxs.len() as u16).wrapping_sub(1)).to_be_bytes());
        type_list.extend_from_slice(&ref_at.to_be_bytes());
        ref_at += 12 * idxs.len() as u16;
    }

    let mut refs = Vec::new();
    for &t in &types {
        for &k in &per_type[t] {
            let (_, rid, _) = items[k];
            let attr_off = ((stub_attr(t, rid) as u32) << 24) | (offsets[k] & 0xFF_FFFF);
            refs.extend_from_slice(&rid.to_be_bytes());
            refs.extend_from_slice(&(-1i16).to_be_bytes());
            refs.extend_from_slice(&attr_off.to_be_bytes());
            refs.extend_from_slice(&[0u8; 4]);
        }
    }

    let type_list_off = 28u16;
    let name_list_off = type_list_off + type_list.len() as u16 + refs.len() as u16;
    let mut rmap = vec![0u8; 22];
    rmap.extend_from_slice(&0u16.to_be_bytes());
    rmap.extend_from_slice(&type_list_off.to_be_bytes());
    rmap.extend_from_slice(&name_list_off.to_be_bytes());
    rmap.extend_from_slice(&type_list);
    rmap.extend_from_slice(&refs);

    let mut header = [0u8; 16];
    header[0..4].copy_from_slice(&256u32.to_be_bytes());
    header[4..8].copy_from_slice(&(256 + data.len() as u32).to_be_bytes());
    header[8..12].copy_from_slice(&(data.len() as u32).to_be_bytes());
    header[12..16].copy_from_slice(&(rmap.len() as u32).to_be_bytes());
    rmap[0..16].copy_from_slice(&header);

    let mut out = Vec::with_capacity(256 + data.len() + rmap.len());
    out.extend_from_slice(&header);
    out.resize(256, 0);
    out.extend_from_slice(&data);
    out.extend_from_slice(&rmap);
    Ok(out)
}

#[derive(Debug, Clone)]
pub struct IsoPieces {
    pub patch_chain: Vec<u8>,
    pub ata_driver: Vec<u8>,
    pub patch_descriptors: (Vec<u8>, Vec<u8>),
    pub patches: (Vec<u8>, Vec<u8>),
    pub boot_blocks: Vec<u8>,
    pub system_fork: Vec<u8>,
}

type ResourceForkMap = BTreeMap<(String, i16), (u8, Vec<u8>)>;

fn parse_fld_hash(data: &[u8]) -> Result<BTreeMap<[u8; 4], Vec<u8>>, String> {
    let mut out = BTreeMap::new();
    let mut off = 0usize;
    while off + 8 <= data.len() {
        let mut ftype = [0u8; 4];
        ftype.copy_from_slice(&data[off..off + 4]);
        let nlen = u16::from_be_bytes([data[off + 6], data[off + 7]]) as usize;
        if off + 8 + nlen > data.len() {
            return Err("truncated 'fld#' entry".into());
        }
        out.entry(ftype)
            .or_insert_with(|| data[off + 8..off + 8 + nlen].to_vec());
        off += 8 + nlen;
        if (off & 1) != 0 {
            off += 1;
        }
    }
    Ok(out)
}

fn parse_nfd_hash(data: &[u8]) -> Result<Vec<([u8; 4], Vec<u8>)>, String> {
    if data.len() < 2 {
        return Err("truncated 'nfd#' resource".into());
    }
    let count = u16::from_be_bytes([data[0], data[1]]) as usize;
    let mut off = 2usize;
    let mut entries = Vec::new();
    for _ in 0..count {
        if off + 33 > data.len() {
            return Err("truncated 'nfd#' entry header".into());
        }
        let mut ftype = [0u8; 4];
        ftype.copy_from_slice(&data[off + 4..off + 8]);
        let nlen = data[off + 32] as usize;
        if off + 33 + nlen > data.len() {
            return Err("truncated 'nfd#' entry name".into());
        }
        entries.push((ftype, data[off + 33..off + 33 + nlen].to_vec()));
        off += 33 + nlen;
        if (off & 1) != 0 {
            off += 1;
        }
    }
    Ok(entries)
}

fn discover_iso_sources(
    volume: &mut HfsClassicVolume,
    reader: &mut FileDiskReader,
) -> Result<HashMap<&'static str, ResourceForkMap>, String> {
    let (files, folders) = volume.catalog_records(reader)?;
    let mut selected: HashMap<&'static str, FileRec> = HashMap::new();
    let mut forks: HashMap<&'static str, ResourceForkMap> = HashMap::new();

    fn read_rsrc(
        volume: &mut HfsClassicVolume,
        reader: &mut FileDiskReader,
        rec: &FileRec,
        label: &str,
    ) -> Result<ResourceForkMap, String> {
        if rec.rlen == 0 || rec.rlen > MAX_FORK_BYTES {
            return Err(format!("{label} has no usable resource fork"));
        }
        let raw = volume.read_fork(reader, rec, true)?;
        parse_resource_fork(&raw)
    }

    // System file via 'zsys'/'MACS' (prefer blessed folder)
    let blessed_id = volume.blessed;
    let sys_cands: Vec<FileRec> = files
        .iter()
        .filter(|r| &r.ftype == b"zsys" && &r.creator == b"MACS")
        .cloned()
        .collect();
    let chosen_sys = if blessed_id != 0 {
        let blessed: Vec<FileRec> = sys_cands
            .iter()
            .filter(|r| r.parent == blessed_id)
            .cloned()
            .collect();
        if blessed.len() == 1 {
            Some(blessed[0].clone())
        } else if blessed.len() > 1 {
            return Err("the installer has multiple blessed System files".into());
        } else if sys_cands.len() == 1 {
            Some(sys_cands[0].clone())
        } else {
            None
        }
    } else if sys_cands.len() == 1 {
        Some(sys_cands[0].clone())
    } else {
        None
    };

    // Localized 'fld#' / 'nfd#' folder map from System resource fork (for localized Utilities)
    let mut folder_raw_map: BTreeMap<[u8; 4], Vec<u8>> = BTreeMap::new();
    if let Some(ref sys) = chosen_sys {
        let sys_rf = read_rsrc(volume, reader, sys, "System")?;
        if let Some((_, nfd_bytes)) = sys_rf.get(&("nfd#".to_string(), 0)) {
            if let Ok(entries) = parse_nfd_hash(nfd_bytes) {
                for (ftype, raw_name) in entries {
                    if !raw_name.is_empty() {
                        folder_raw_map.entry(ftype).or_insert(raw_name);
                    }
                }
            }
        }
        if let Some((_, fld_bytes)) = sys_rf.get(&("fld#".to_string(), 0)) {
            if let Ok(map) = parse_fld_hash(fld_bytes) {
                for (ftype, raw_name) in map {
                    if !raw_name.is_empty() {
                        folder_raw_map.entry(ftype).or_insert(raw_name);
                    }
                }
            }
        }
        forks.insert("system", sys_rf);
        selected.insert("system", sys.clone());
    }

    let find_child_folder = |parent_cnid: u32, ftypes: &[[u8; 4]]| -> Option<u32> {
        let children: Vec<_> = folders.iter().filter(|f| f.parent == parent_cnid).collect();
        for ft in ftypes {
            let Some(raw_target) = folder_raw_map.get(ft) else {
                continue;
            };
            if let Some(ch) = children.iter().find(|c| &c.raw_name == raw_target) {
                return Some(ch.dirid);
            }
            let target_str = mac_roman::decode(raw_target).to_lowercase();
            if let Some(ch) = children
                .iter()
                .find(|c| c.name.to_lowercase() == target_str)
            {
                return Some(ch.dirid);
            }
        }
        None
    };

    let utilities_dirid: Option<u32> = if !folder_raw_map.is_empty() {
        let util_types: &[[u8; 4]] = &[*b"\x9fti\xc4", *b"uti\xc4", *b"util"];
        let mut search_parents = vec![2u32];
        if let Some(apps) = find_child_folder(2, &[*b"apps"]) {
            search_parents.push(apps);
        }
        if let Some(sys) = selected.get("system") {
            search_parents.push(sys.parent);
        }
        search_parents
            .into_iter()
            .find_map(|pid| find_child_folder(pid, util_types))
            .or_else(|| {
                util_types.iter().find_map(|ft| {
                    let raw = folder_raw_map.get(ft)?;
                    folders.iter().find(|f| &f.raw_name == raw).map(|f| f.dirid)
                })
            })
    } else {
        None
    };

    // Mac OS ROM via 'tbxi'/'chrp' inside System Folder
    let mut rom_cands: Vec<FileRec> = files
        .iter()
        .filter(|r| &r.ftype == b"tbxi" && &r.creator == b"chrp")
        .cloned()
        .collect();
    if !rom_cands.is_empty() {
        let target_parent = selected
            .get("system")
            .map(|r| r.parent)
            .or(if blessed_id != 0 {
                Some(blessed_id)
            } else {
                None
            });
        if let Some(tp) = target_parent {
            let in_sys: Vec<FileRec> = rom_cands
                .iter()
                .filter(|r| r.parent == tp)
                .cloned()
                .collect();
            if !in_sys.is_empty() {
                rom_cands = in_sys;
            }
        }
        if rom_cands.len() > 1 {
            return Err("the installer has two System Folder:Mac OS ROM files".into());
        }
        forks.insert("rom", read_rsrc(volume, reader, &rom_cands[0], "Mac OS ROM")?);
        selected.insert("rom", rom_cands[0].clone());
    }

    // Drive Setup via 'APPL'/'drst', or 'APPL' inside localized Utilities carrying 'ptDR'+'MDVR'
    let mut ds_cands: Vec<FileRec> = files
        .iter()
        .filter(|r| &r.ftype == b"APPL" && &r.creator == b"drst")
        .cloned()
        .collect();
    if ds_cands.len() > 1 {
        if let Some(util_id) = utilities_dirid {
            let in_util: Vec<FileRec> = ds_cands
                .iter()
                .filter(|r| r.parent == util_id)
                .cloned()
                .collect();
            if !in_util.is_empty() {
                ds_cands = in_util;
            }
        }
    }
    if ds_cands.len() > 1 {
        return Err("the installer has two Utilities:Drive Setup files".into());
    }
    if ds_cands.len() == 1 {
        forks.insert("drive-setup", read_rsrc(volume, reader, &ds_cands[0], "Drive Setup")?);
        selected.insert("drive-setup", ds_cands[0].clone());
    } else if let Some(util_id) = utilities_dirid {
        for rec in &files {
            if rec.parent != util_id || &rec.ftype != b"APPL" || rec.rlen == 0 {
                continue;
            }
            if let Ok(rf) = read_rsrc(volume, reader, rec, "Drive Setup") {
                if rf.contains_key(&("ptDR".to_string(), 129))
                    && rf.contains_key(&("MDVR".to_string(), 200))
                {
                    if forks.contains_key("drive-setup") {
                        return Err("the installer has two Utilities:Drive Setup files".into());
                    }
                    forks.insert("drive-setup", rf);
                    selected.insert("drive-setup", rec.clone());
                }
            }
        }
    }

    // Fallback English catalog path lookup for synthetic test fixtures
    let mut fallback_seen: HashMap<&'static str, bool> = HashMap::new();
    for rec in &files {
        let path = volume.path_of(reader, rec.parent, &rec.name)?;
        let key: Option<&'static str> = match path.as_slice() {
            [a, b] if a == "Utilities" && b == "Drive Setup" => Some("drive-setup"),
            [a, b] if a == "System Folder" && b == "System" => Some("system"),
            [a, b] if a == "System Folder" && b == "Mac OS ROM" => Some("rom"),
            _ => None,
        };
        if let Some(src) = key {
            if fallback_seen.get(src) == Some(&true) {
                return Err(format!("the installer has two {} files", path.join(":")));
            }
            if !forks.contains_key(src) {
                forks.insert(src, read_rsrc(volume, reader, rec, &path.join(":"))?);
                fallback_seen.insert(src, true);
            }
        }
    }

    Ok(forks)
}

/// Read and SHA-256 verify all required installer pieces from `iso`.
pub fn read_iso(iso: &Path) -> Result<IsoPieces, String> {
    let mut reader = FileDiskReader::open(iso)
        .map_err(|e| format!("cannot open the installer: {e}"))?;
    let mut head_file = File::open(iso)
        .map_err(|e| format!("cannot open the installer: {e}"))?;
    let (_, parts) = apm::parse_reader(&mut head_file)
        .map_err(|e| format!("the installer has no Apple partition map: {e}"))?;
    let hfs_parts: Vec<_> = parts
        .into_iter()
        .filter(|p| p.ptype == "Apple_HFS")
        .collect();
    if hfs_parts.len() != 1 {
        return Err(format!(
            "the installer must have one Apple_HFS partition, found {}",
            hfs_parts.len()
        ));
    }
    let part = &hfs_parts[0];
    let mut volume = HfsClassicVolume::open(
        &mut reader,
        part.start as u64 * BS as u64,
        Some(part.count as u64 * BS as u64),
    )
    .map_err(|e| format!("cannot read the installer volume: {e}"))?;

    let forks = discover_iso_sources(&mut volume, &mut reader)
        .map_err(|e| format!("cannot read the installer volume: {e}"))?;

    let mut missing = Vec::new();
    for src in ["drive-setup", "system", "rom"] {
        if !forks.contains_key(src) {
            missing.push(source_label(src));
        }
    }
    if !missing.is_empty() {
        return Err(format!(
            "the installer has no {} where 9.2.2 keeps it",
            missing.join(", ")
        ));
    }

    let mut got: HashMap<(&'static str, &'static str, i16), Vec<u8>> = HashMap::new();
    for piece in PINNED {
        let label = format!("{} '{}' {}", source_label(piece.source), piece.rtype, piece.rid);
        let (_, body) = forks[piece.source]
            .get(&(piece.rtype.to_string(), piece.rid))
            .ok_or_else(|| {
                format!("{label} is missing; this is not the supported 9.2.2 universal installer")
            })?;
        let digest = sha256_hex(body);
        if body.len() != piece.size || digest != piece.sha256 {
            return Err(format!(
                "{label} does not match the supported 9.2.2 universal installer ({} bytes, sha256 {}...)",
                body.len(),
                &digest[..12]
            ));
        }
        got.insert((piece.source, piece.rtype, piece.rid), body.clone());
    }

    let zeros = [0u8; 4096];
    let system_fork = build_resource_fork(&[
        ("vers", 1, &got[&("system", "vers", 1)]),
        ("vers", 2, &got[&("rom", "vers", 2)]),
        ("itlc", 0, &got[&("system", "itlc", 0)]),
        ("itlb", 0, &got[&("system", "itlb", 0)]),
        ("KCHR", 0, &got[&("system", "KCHR", 0)]),
        ("boot", 2, &got[&("system", "boot", 22460)]),
        ("free", 0, &zeros),
    ])?;

    Ok(IsoPieces {
        patch_chain: got[&("drive-setup", "ptDR", 129)].clone(),
        ata_driver: got[&("drive-setup", "MDVR", 200)].clone(),
        patch_descriptors: (
            got[&("drive-setup", "pDES", 1001)].clone(),
            got[&("drive-setup", "pDES", 1000)].clone(),
        ),
        patches: (
            got[&("drive-setup", "ptch", 1025)].clone(),
            got[&("drive-setup", "ptch", 1024)].clone(),
        ),
        boot_blocks: got[&("system", "boot", 1)].clone(),
        system_fork,
    })
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Geometry {
    pub total_sectors: u64,
    pub part_start: u64,
    pub part_sectors: u64,
    pub alloc_bytes: u64,
    pub alloc_blocks: u64,
    pub embed_start: u64,
    pub embed_blocks: u64,
}

impl Geometry {
    pub fn embedded_first_sector(self) -> u64 {
        self.part_start + WR_ALBLST + self.embed_start * (self.alloc_bytes / BS as u64)
    }

    pub fn embedded_sectors(self) -> u64 {
        self.embed_blocks * (self.alloc_bytes / BS as u64)
    }
}

pub fn geometry(size_bytes: u64) -> Result<Geometry, String> {
    if !size_bytes.is_multiple_of(SIZE_GRANULE) || !(MIN_BYTES..=MAX_BYTES).contains(&size_bytes) {
        return Err("a pre-formatted system disk must be 2..32 GiB in whole MiB".into());
    }
    let total = size_bytes / BS as u64;
    let part = total - PART_START - EXTRA_SECTORS;
    let usable = part - WR_ALBLST - 2;
    let unit = WRAPPER_BLOCK_UNIT / BS as u64;
    let mut sectors = unit;
    while usable / sectors > MAX_WRAPPER_BLOCKS {
        sectors += unit;
    }
    let count = usable / sectors;
    Ok(Geometry {
        total_sectors: total,
        part_start: PART_START,
        part_sectors: part,
        alloc_bytes: sectors * BS as u64,
        alloc_blocks: count,
        embed_start: EMBED_START,
        embed_blocks: count - EMBED_START,
    })
}

fn put16(buf: &mut [u8], off: usize, v: u16) {
    buf[off..off + 2].copy_from_slice(&v.to_be_bytes());
}

fn put32(buf: &mut [u8], off: usize, v: u32) {
    buf[off..off + 4].copy_from_slice(&v.to_be_bytes());
}

fn btree_header(
    node_size: usize,
    total_nodes: u32,
    max_key: u16,
    leaf_records: u32,
    clump: u32,
) -> Vec<u8> {
    let mut node = vec![0u8; node_size];
    node[8] = 1; // kind = header
    put16(&mut node, 10, 3);
    let used = if leaf_records > 0 { 1u32 } else { 0u32 };
    let free_nodes = total_nodes - if leaf_records > 0 { 2 } else { 1 };
    put16(&mut node, 14, if leaf_records > 0 { 1 } else { 0 }); // treeDepth
    put32(&mut node, 16, used);
    put32(&mut node, 20, leaf_records);
    put32(&mut node, 24, used);
    put32(&mut node, 28, used);
    put16(&mut node, 32, node_size as u16);
    put16(&mut node, 34, max_key);
    put32(&mut node, 36, total_nodes);
    put32(&mut node, 40, free_nodes);
    put16(&mut node, 14 + 30, 0);
    put32(&mut node, 14 + 32, clump);
    let map_at = 14 + 106 + 128;
    node[map_at] = if leaf_records > 0 { 0xC0 } else { 0x80 };
    for (i, off) in [14usize, 14 + 106, map_at, node_size - 8].iter().enumerate() {
        put16(&mut node, node_size - 2 * (i + 1), *off as u16);
    }
    node
}

fn btree_leaf(node_size: usize, records: &[Vec<u8>]) -> Result<Vec<u8>, String> {
    let mut node = vec![0u8; node_size];
    node[8] = 0xFF; // -1
    node[9] = 1;
    put16(&mut node, 10, records.len() as u16);
    let mut off = 14usize;
    let mut offs = Vec::with_capacity(records.len() + 1);
    for r in records {
        offs.push(off);
        if off + r.len() > node_size {
            return Err("wrapper catalog leaf overflow".into());
        }
        node[off..off + r.len()].copy_from_slice(r);
        off += r.len();
    }
    offs.push(off);
    if off > node_size - 2 * offs.len() {
        return Err("wrapper catalog leaf overflow".into());
    }
    for (i, v) in offs.iter().enumerate() {
        put16(&mut node, node_size - 2 * (i + 1), *v as u16);
    }
    Ok(node)
}

fn cat_key(parent: u32, name: &[u8], pad_odd: bool) -> Vec<u8> {
    let mut length = 6 + name.len();
    if pad_odd && length.is_multiple_of(2) {
        length += 1;
    }
    let mut key = Vec::with_capacity(1 + length + 1);
    key.push(length as u8);
    key.push(0);
    key.extend_from_slice(&parent.to_be_bytes());
    key.push(name.len() as u8);
    key.extend_from_slice(name);
    key.resize(1 + length, 0);
    if !key.len().is_multiple_of(2) {
        key.push(0);
    }
    key
}

pub fn wrapper_sectors(
    name: &[u8],
    geo: Geometry,
    created: u32,
    fork: &[u8],
    boot_blocks: &[u8],
) -> Result<BTreeMap<u64, Vec<u8>>, String> {
    let ab = geo.alloc_bytes as usize;
    let count = geo.alloc_blocks as usize;
    let es = geo.embed_start as u16;
    if fork.len() > ab {
        return Err("the wrapper System fork does not fit one allocation block".into());
    }
    let mut out = BTreeMap::new();
    out.insert(0u64, boot_blocks.to_vec());

    let mut mdb = vec![0u8; BS];
    mdb[0..2].copy_from_slice(b"BD");
    put32(&mut mdb, 2, created);
    put32(&mut mdb, 6, created);
    put16(&mut mdb, 10, 0x8200);
    put16(&mut mdb, 12, 2); // drNmFls
    put16(&mut mdb, 14, 3); // drVBMSt
    put16(&mut mdb, 16, 0); // drAllocPtr
    put16(&mut mdb, 18, count as u16);
    put32(&mut mdb, 20, ab as u32);
    put32(&mut mdb, 24, ab as u32);
    put16(&mut mdb, 28, WR_ALBLST as u16);
    put32(&mut mdb, 30, 21); // drNxtCNID
    put16(&mut mdb, 34, (count - (2 + geo.embed_blocks as usize + 1)) as u16);
    mdb[0x24] = name.len() as u8;
    mdb[0x25..0x25 + name.len()].copy_from_slice(name);
    put32(&mut mdb, 0x40, 0);
    put16(&mut mdb, 0x44, 0);
    put32(&mut mdb, 0x46, 0);
    put32(&mut mdb, 0x4A, 0);
    put32(&mut mdb, 0x4E, ab as u32);
    put32(&mut mdb, 0x52, ab as u32);
    put16(&mut mdb, 0x56, 0);
    put32(&mut mdb, 0x58, 2);
    put32(&mut mdb, 0x5C, 2); // drFndrInfo[0] = blessed folder 2
    mdb[0x7C..0x7E].copy_from_slice(b"H+");
    put16(&mut mdb, 0x7E, es);
    put16(&mut mdb, 0x80, geo.embed_blocks as u16);
    // drXTFlSize / drXTExtRec
    put32(&mut mdb, 0x82, ab as u32);
    put16(&mut mdb, 0x86, 0);
    put16(&mut mdb, 0x88, 1);
    // drCTFlSize / drCTExtRec
    put32(&mut mdb, 0x92, ab as u32);
    put16(&mut mdb, 0x96, 1);
    put16(&mut mdb, 0x98, 1);

    out.insert(2, mdb.clone());
    out.insert(geo.part_sectors - 2, mdb);

    let bitmap_sectors = count.div_ceil(8 * BS);
    if 3 + bitmap_sectors as u64 > WR_ALBLST {
        return Err("wrapper bitmap would overlap the allocation area".into());
    }
    let mut bitmap = vec![0u8; bitmap_sectors * BS];
    let mut mark = |b: usize| {
        bitmap[b >> 3] |= 0x80 >> (b & 7);
    };
    mark(0);
    mark(1);
    mark(SYSTEM_BLOCK as usize);
    for b in (es as usize)..(es as usize + geo.embed_blocks as usize) {
        mark(b);
    }
    for (i, chunk) in bitmap.chunks(BS).enumerate() {
        out.insert(3 + i as u64, chunk.to_vec());
    }

    let nodes = (ab / BS) as u32;
    let mut bad = Vec::with_capacity(28);
    bad.push(7);
    bad.push(0);
    bad.extend_from_slice(&5u32.to_be_bytes());
    bad.extend_from_slice(&0u16.to_be_bytes());
    bad.extend_from_slice(&es.to_be_bytes());
    bad.extend_from_slice(&(geo.embed_blocks as u16).to_be_bytes());
    bad.resize(20, 0);

    let mut ext_tree = btree_header(BS, nodes, 7, 1, ab as u32);
    ext_tree.extend_from_slice(&btree_leaf(BS, &[bad])?);
    out.insert(WR_ALBLST, ext_tree);

    let mut root = vec![0u8; 70];
    root[0] = 1;
    put16(&mut root, 4, 2); // valence
    put32(&mut root, 6, 2); // dirID
    put32(&mut root, 10, created);
    put32(&mut root, 14, created);

    let mut thread = vec![0u8; 46];
    thread[0] = 3;
    put32(&mut thread, 10, 1); // parent = 1
    thread[14] = name.len() as u8;
    thread[15..15 + name.len()].copy_from_slice(name);

    let file_record = |ftype: &[u8; 4], cnid: u32, flags: u8, rlen: usize, rext: Option<(u16, u16)>| {
        let mut r = vec![0u8; 102];
        r[0] = 2;
        r[2] = flags;
        r[4..8].copy_from_slice(ftype);
        r[8..12].copy_from_slice(b"MACS");
        put16(&mut r, 12, 0x5100);
        put32(&mut r, 20, cnid);
        if rlen > 0 {
            put32(&mut r, 36, rlen as u32);
            put32(&mut r, 40, ab as u32);
            if let Some((st, cnt)) = rext {
                put16(&mut r, 86, st);
                put16(&mut r, 88, cnt);
            }
        }
        put32(&mut r, 44, created);
        put32(&mut r, 48, created);
        r
    };

    let mut rec0 = cat_key(1, name, true);
    rec0.extend_from_slice(&root);
    let mut rec1 = cat_key(2, b"", false);
    rec1.extend_from_slice(&thread);
    let mut rec2 = cat_key(2, b"Finder", false);
    rec2.extend_from_slice(&file_record(b"FNDR", 19, 0, 0, None));
    let mut rec3 = cat_key(2, b"System", false);
    rec3.extend_from_slice(&file_record(
        b"zsys",
        20,
        1,
        fork.len(),
        Some((SYSTEM_BLOCK as u16, 1)),
    ));

    let records = [rec0, rec1, rec2, rec3];
    let mut cat_tree = btree_header(BS, nodes, 37, records.len() as u32, ab as u32);
    cat_tree.extend_from_slice(&btree_leaf(BS, &records)?);
    let catalog_at = WR_ALBLST + (ab / BS) as u64;
    out.insert(catalog_at, cat_tree);
    out.insert(WR_ALBLST + SYSTEM_BLOCK * (ab / BS) as u64, fork.to_vec());

    Ok(out)
}

fn pm_entry(
    start: u32,
    count: u32,
    name: &[u8],
    ptype: &[u8],
    status: u32,
    boot_size: u32,
    cksum: u16,
    proc: &[u8],
    pad: &[u8],
) -> Vec<u8> {
    let mut e = vec![0u8; BS];
    e[0..2].copy_from_slice(b"PM");
    put32(&mut e, 4, 7);
    put32(&mut e, 8, start);
    put32(&mut e, 12, count);
    e[16..16 + name.len()].copy_from_slice(name);
    e[48..48 + ptype.len()].copy_from_slice(ptype);
    put32(&mut e, 84, count);
    put32(&mut e, 88, status);
    put32(&mut e, 96, boot_size);
    put32(&mut e, 116, cksum as u32);
    e[120..120 + proc.len()].copy_from_slice(proc);
    e[136..136 + pad.len()].copy_from_slice(pad);
    e
}

pub fn normalise_hfsplus(fp: &mut File, start: u64, sectors: u64) -> Result<u32, String> {
    let base = start * BS as u64;
    fp.seek(SeekFrom::Start(base + 1024))
        .map_err(|e| e.to_string())?;
    let mut h = [0u8; 512];
    fp.read_exact(&mut h).map_err(|e| e.to_string())?;
    if &h[..2] != b"H+" {
        return Err("newfs_hfs left no HFS+ volume header".into());
    }
    let block = u32::from_be_bytes([h[0x28], h[0x29], h[0x2A], h[0x2B]]) as u64;
    let attr = 0x70usize + 3 * 80;
    let a_start = u32::from_be_bytes([h[attr + 16], h[attr + 17], h[attr + 18], h[attr + 19]]) as u64;
    let a_count = u32::from_be_bytes([h[attr + 20], h[attr + 21], h[attr + 22], h[attr + 23]]) as u64;
    let al_start = u32::from_be_bytes([h[0x70 + 16], h[0x70 + 17], h[0x70 + 18], h[0x70 + 19]]) as u64;
    let al_count = u32::from_be_bytes([h[0x70 + 20], h[0x70 + 21], h[0x70 + 22], h[0x70 + 23]]) as u64;

    if a_count > 0 {
        fp.seek(SeekFrom::Start(base + al_start * block))
            .map_err(|e| e.to_string())?;
        let mut bm = vec![0u8; (al_count * block) as usize];
        fp.read_exact(&mut bm).map_err(|e| e.to_string())?;
        for b in a_start..(a_start + a_count) {
            let idx = (b >> 3) as usize;
            bm[idx] &= !(0x80 >> (b & 7));
        }
        fp.seek(SeekFrom::Start(base + al_start * block))
            .map_err(|e| e.to_string())?;
        fp.write_all(&bm).map_err(|e| e.to_string())?;
        fp.seek(SeekFrom::Start(base + a_start * block))
            .map_err(|e| e.to_string())?;
        fp.write_all(&vec![0u8; (a_count * block) as usize])
            .map_err(|e| e.to_string())?;
        h[attr..attr + 80].fill(0);
        let free = u32::from_be_bytes([h[0x30], h[0x31], h[0x32], h[0x33]]) + a_count as u32;
        h[0x30..0x34].copy_from_slice(&free.to_be_bytes());
    }
    h[4..8].copy_from_slice(&0x100u32.to_be_bytes());
    h[8..12].copy_from_slice(b"8.10");

    let cat_start = u32::from_be_bytes([
        h[0x70 + 2 * 80 + 16],
        h[0x70 + 2 * 80 + 17],
        h[0x70 + 2 * 80 + 18],
        h[0x70 + 2 * 80 + 19],
    ]) as u64;
    fp.seek(SeekFrom::Start(base + cat_start * block + 14 + 37))
        .map_err(|e| e.to_string())?;
    fp.write_all(&[0u8]).map_err(|e| e.to_string())?;

    for sec in [2u64, sectors - 2] {
        fp.seek(SeekFrom::Start(base + sec * BS as u64))
            .map_err(|e| e.to_string())?;
        fp.write_all(&h).map_err(|e| e.to_string())?;
    }
    Ok(u32::from_be_bytes([h[0x10], h[0x11], h[0x12], h[0x13]]))
}

#[cfg(target_os = "macos")]
fn format_embedded_macos(image: &Path, partition: u32, name: &str) -> Result<(), String> {
    use std::process::Command;
    let _lock = crate::media_ops::NativeBuildLock::acquire()?;
    let out = Command::new("/usr/bin/hdiutil")
        .args([
            "attach",
            "-nomount",
            "-imagekey",
            "diskimage-class=CRawDiskImage",
        ])
        .arg(image)
        .output()
        .map_err(|e| format!("hdiutil attach failed: {e}"))?;
    if !out.status.success() {
        let msg = String::from_utf8_lossy(&out.stderr);
        return Err(format!("hdiutil attach: {}", msg.trim()));
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let devs: Vec<&str> = stdout
        .lines()
        .filter_map(|l| l.split_whitespace().next())
        .filter(|d| d.starts_with("/dev/disk"))
        .collect();
    let Some(&whole) = devs.first() else {
        return Err("hdiutil attached no device".into());
    };
    let res = (|| -> Result<(), String> {
        let target = format!("{whole}s{partition}");
        if !devs.contains(&target.as_str()) {
            return Err(format!("hdiutil exposed no partition {partition}"));
        }
        let rdev = target.replacen("/dev/disk", "/dev/rdisk", 1);
        let fmt = Command::new("/sbin/newfs_hfs")
            .args(["-v", name, "-n", "c=4096,e=1024", &rdev])
            .output()
            .map_err(|e| format!("newfs_hfs failed: {e}"))?;
        if !fmt.status.success() {
            let msg = String::from_utf8_lossy(&fmt.stderr);
            return Err(format!("newfs_hfs: {}", msg.trim()));
        }
        Ok(())
    })();
    let detach = Command::new("/usr/bin/hdiutil")
        .args(["detach", whole])
        .output();
    if detach.is_err() || !detach.unwrap().status.success() {
        let _ = Command::new("/usr/bin/hdiutil")
            .args(["detach", "-force", whole])
            .output();
    }
    res
}

#[cfg(not(target_os = "macos"))]
fn format_embedded_macos(_image: &Path, _partition: u32, _name: &str) -> Result<(), String> {
    Err("pre-formatted HFS+ volume creation requires macOS newfs_hfs".into())
}

pub fn write_disk_with_formatter<F>(
    pieces: &IsoPieces,
    out: &Path,
    size_bytes: u64,
    name: &str,
    formatter: F,
) -> Result<(), String>
where
    F: FnOnce(&Path, u32, &str) -> Result<(), String>,
{
    let geo = geometry(size_bytes)?;
    let enc = mac_roman::encode_strict(name)?;
    if enc.is_empty() || enc.len() > mac_roman::HFS_MAX_VOLNAME_BYTES {
        return Err("volume name must be 1..27 Mac Roman bytes".into());
    }

    let mut d2 = pieces.patch_chain.clone();
    d2.resize(21 * BS, 0);
    let mut ata = pieces.ata_driver.clone();
    if ata.len() <= 24 {
        return Err("ATADriver resource too short".into());
    }
    ata[24] = 0x44;
    let mut d3 = ata;
    d3.resize(34 * BS, 0);

    let mut table = Vec::new();
    table.extend_from_slice(&1u16.to_be_bytes());
    table.extend_from_slice(&2u16.to_be_bytes());
    let mut blobs = Vec::new();
    for (desc, body, at) in [
        (&pieces.patch_descriptors.0, &pieces.patches.0, 500u32),
        (&pieces.patch_descriptors.1, &pieces.patches.1, 491u32),
    ] {
        let mut d = desc.clone();
        if d.len() < 28 {
            return Err("patch descriptor too short".into());
        }
        put32(&mut d, 12, at);
        put32(&mut d, 16, body.len() as u32);
        put32(&mut d, 20, apm::boot_cksum(body) as u32);
        put32(&mut d, 24, 82);
        table.extend_from_slice(&d);
        blobs.push((at, body.as_slice()));
    }

    let mut ddm = vec![0u8; BS];
    put16(&mut ddm, 0, apm::DDM_SIG);
    put16(&mut ddm, 2, BS as u16);
    put32(&mut ddm, 4, (geo.total_sectors - 1) as u32);
    put16(&mut ddm, 16, 2);
    put32(&mut ddm, 18, 64);
    put16(&mut ddm, 22, 21);
    put16(&mut ddm, 24, 0x0701);
    put32(&mut ddm, 26, 118);
    put16(&mut ddm, 30, 34);
    put16(&mut ddm, 32, 0xF8FF);

    let mdvr_pad: [u8; 24] = [
        0x77, 0x69, 0x6b, 0x69, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
    ];
    let entries = [
        pm_entry(1, 63, b"Apple", b"Apple_partition_map", 0, 0, 0, b"", b""),
        pm_entry(
            64,
            54,
            b"Macintosh",
            b"Apple_Driver_ATA",
            0x77F,
            d2.len() as u32,
            apm::boot_cksum(&d2),
            b"68000",
            b"ptDR",
        ),
        pm_entry(
            118,
            74,
            b"Macintosh",
            b"Apple_Driver_ATA",
            0x37F,
            d3.len() as u32,
            apm::boot_cksum(&d3),
            b"68000",
            &mdvr_pad,
        ),
        pm_entry(192, 512, b"Macintosh", b"Apple_Driver_IOKit", 0, 0, 0, b"", b""),
        pm_entry(704, 512, b"Patch Partition", b"Apple_Patches", 0, 0, 0, b"", b""),
        pm_entry(
            geo.embedded_first_sector() as u32,
            geo.embedded_sectors() as u32,
            &enc,
            b"Apple_HFS",
            0x4400_037F,
            0,
            0,
            b"",
            b"",
        ),
        pm_entry(
            (geo.total_sectors - EXTRA_SECTORS) as u32,
            EXTRA_SECTORS as u32,
            b"Extra",
            b"Apple_Free",
            0,
            0,
            0,
            b"",
            b"",
        ),
    ];

    {
        let mut fp = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(out)
            .map_err(|e| e.to_string())?;
        fp.set_len(geo.total_sectors * BS as u64)
            .map_err(|e| e.to_string())?;
        fp.write_all(&ddm).map_err(|e| e.to_string())?;
        for (i, e) in entries.iter().enumerate() {
            fp.seek(SeekFrom::Start(((1 + i) * BS) as u64))
                .map_err(|e| e.to_string())?;
            fp.write_all(e).map_err(|e| e.to_string())?;
        }
        for (at, blob) in [(64u64, d2.as_slice()), (118u64, d3.as_slice()), (704u64, table.as_slice())] {
            fp.seek(SeekFrom::Start(at * BS as u64))
                .map_err(|e| e.to_string())?;
            fp.write_all(blob).map_err(|e| e.to_string())?;
        }
        for (blk, body) in blobs {
            fp.seek(SeekFrom::Start((704 + blk as u64) * BS as u64))
                .map_err(|e| e.to_string())?;
            fp.write_all(body).map_err(|e| e.to_string())?;
        }
        fp.flush().map_err(|e| e.to_string())?;
    }

    formatter(out, 6, name)?;

    let mut fp = OpenOptions::new()
        .read(true)
        .write(true)
        .open(out)
        .map_err(|e| e.to_string())?;
    let created = normalise_hfsplus(&mut fp, geo.embedded_first_sector(), geo.embedded_sectors())?;
    let mut p6 = pm_entry(
        PART_START as u32,
        geo.part_sectors as u32,
        &enc,
        b"Apple_HFS",
        0x4400_037F,
        0,
        0,
        b"",
        b"",
    );
    p6[296..301].copy_from_slice(b"DSU1\x04");
    fp.seek(SeekFrom::Start(6 * BS as u64))
        .map_err(|e| e.to_string())?;
    fp.write_all(&p6).map_err(|e| e.to_string())?;
    for (sec, data) in wrapper_sectors(&enc, geo, created, &pieces.system_fork, &pieces.boot_blocks)? {
        fp.seek(SeekFrom::Start((PART_START + sec) * BS as u64))
            .map_err(|e| e.to_string())?;
        fp.write_all(&data).map_err(|e| e.to_string())?;
    }
    fp.sync_all().map_err(|e| e.to_string())?;
    Ok(())
}

pub fn build_preformatted(
    iso: &Path,
    output: &Path,
    size_bytes: u64,
    force: bool,
    name: &str,
) -> Result<PathBuf, String> {
    geometry(size_bytes)?;
    let destination = if output.is_absolute() {
        output.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .join(output)
    };
    if destination.exists() && !force {
        return Err(format!(
            "output exists: {} (pass --force to replace it)",
            destination.display()
        ));
    }
    let pieces = read_iso(iso)?;
    if let Some(parent) = destination.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    let fname = destination
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("disk");
    let staging = destination.with_file_name(format!(".{fname}.preformat-{}.dsk", std::process::id()));
    let _ = std::fs::remove_file(&staging);
    if let Err(err) = write_disk_with_formatter(&pieces, &staging, size_bytes, name, format_embedded_macos) {
        let _ = std::fs::remove_file(&staging);
        return Err(err);
    }
    if let Err(err) = std::fs::rename(&staging, &destination) {
        let _ = std::fs::remove_file(&staging);
        return Err(err.to_string());
    }
    Ok(destination)
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PreformatCheckOutcome {
    pub ready: bool,
    pub reason: Option<String>,
}

pub fn check_preformat(iso: &Path) -> PreformatCheckOutcome {
    let (forced_blank, receipt) = rollback_requested();
    if forced_blank {
        return PreformatCheckOutcome {
            ready: false,
            reason: receipt,
        };
    }
    match read_iso(iso) {
        Ok(_) => PreformatCheckOutcome {
            ready: true,
            reason: receipt,
        },
        Err(reason) => PreformatCheckOutcome {
            ready: false,
            reason: Some(reason),
        },
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn volume_name_for_handles_separators_and_27_byte_cap() {
        assert_eq!(volume_name_for(None), "Macintosh HD");
        assert_eq!(volume_name_for(Some("  ")), "Macintosh HD");
        assert_eq!(volume_name_for(Some("Ken's Test: Mac 9")), "Ken's Test Mac 9");
        assert_eq!(volume_name_for(Some("10:30/Mac")), "10-30-Mac");
        let long = format!("{}suffix", "é".repeat(27));
        assert_eq!(volume_name_for(Some(&long)).chars().count(), 27);
    }

    #[test]
    fn geometry_matches_drive_setup_2gb_and_4gb_measurements() {
        let g2 = geometry(2 * 1024 * 1024 * 1024).unwrap();
        assert_eq!(g2.alloc_bytes, 32768);
        assert_eq!(g2.alloc_blocks, 65516);
        let g4 = geometry(4 * 1024 * 1024 * 1024).unwrap();
        assert_eq!(g4.alloc_bytes, 69632);
        assert_eq!(g4.alloc_blocks, 61671);
        assert!(geometry(1024 * 1024 * 1024).is_err());
    }

    #[test]
    fn resource_fork_round_trips_through_classic_parser() {
        let items = vec![
            ("vers", 1i16, b"v1" as &[u8]),
            ("vers", 2i16, b"v2data" as &[u8]),
            ("boot", 2i16, b"LKbootcode" as &[u8]),
        ];
        let fork = build_resource_fork(&items).unwrap();
        let parsed = parse_resource_fork(&fork).unwrap();
        assert_eq!(parsed.get(&("vers".into(), 1)).unwrap().1, b"v1");
        assert_eq!(parsed.get(&("vers".into(), 2)).unwrap().1, b"v2data");
        assert_eq!(parsed.get(&("boot".into(), 2)).unwrap().1, b"LKbootcode");
        assert_eq!(parsed.get(&("vers".into(), 1)).unwrap().0, 0xE0);
    }

    #[test]
    fn wrapper_sectors_build_valid_mdb_and_catalog() {
        let geo = geometry(4 * 1024 * 1024 * 1024).unwrap();
        let sys_fork = build_resource_fork(&[("vers", 1, b"1234567")]).unwrap();
        let boot_blocks = vec![0x4C, 0x4B];
        let mut bb = vec![0u8; 1024];
        bb[..2].copy_from_slice(&boot_blocks);
        let secs = wrapper_sectors(b"Macintosh HD", geo, 0x12345678, &sys_fork, &bb).unwrap();
        let mdb = &secs[&2];
        assert_eq!(&mdb[0..2], b"BD");
        assert_eq!(mdb[0x24], 12);
        assert_eq!(&mdb[0x25..0x25 + 12], b"Macintosh HD");
        assert_eq!(&mdb[0x7C..0x7E], b"H+");
    }
}
