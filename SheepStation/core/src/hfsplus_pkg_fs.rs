//! Clean-room offline HFS+ file installer & remover for SheepPkg v2 (#330).
//!
//! Operates strictly on unmounted, stopped disk images (bare HFS+, APM+HFS+, or
//! HFS-wrapped HFS+ such as `macos922-import-source.dsk`) per Apple TN1150, without
//! calling `hdiutil attach`. Always re-verifies the mutated volume read-only through
//! `hfs_receipt::HfsPlusVolume` before returning.

use sha2::{Digest, Sha256};
use std::collections::HashSet;
use std::fs::OpenOptions;
use std::io::{Read, Seek, SeekFrom, Write};
#[cfg(unix)]
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;

use crate::apm;
use crate::hfs_receipt::{be16, be32, DiskReader, FileDiskReader, Fork, HfsPlusVolume, SECTOR};
use crate::mac_roman;

const MAC_EPOCH_DELTA: u32 = 2_082_844_800;
const HFSPLUS_SIG: u16 = 0x482B;
const HFSPLUS_VERSION: u16 = 4;
const HFSPLUS_ATTR_UNMOUNTED: u32 = 1 << 8;
const HFSPLUS_ATTR_JOURNALED: u32 = 1 << 13;

const BT_NODE_LEAF: i8 = -1;
const BT_NODE_INDEX: i8 = 0;
const BT_NODE_HEADER: i8 = 1;
const BT_NODE_MAP: i8 = 2;

const CAT_FOLDER_RECORD: u16 = 1;
const CAT_FILE_RECORD: u16 = 2;
const CAT_FOLDER_THREAD_RECORD: u16 = 3;
const CAT_FILE_THREAD_RECORD: u16 = 4;

const MAX_ALLOC_BYTES: u64 = 16 * 1024 * 1024;
const MAX_CATALOG_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, Clone)]
pub struct HfsPlusFileSpec<'a> {
    pub install_path: &'a str,
    pub data_fork: &'a [u8],
    pub resource_fork: &'a [u8],
    pub file_type: [u8; 4],
    pub file_creator: [u8; 4],
    pub fd_flags: u16,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HfsPlusInstalledResult {
    pub cnid: u32,
    pub parent_cnid: u32,
    pub path: String,
    pub data_fork_bytes: u64,
    pub resource_fork_bytes: u64,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HfsPlusExpectedRemoval {
    pub install_path: String,
    pub expected_data_sha256: String,
    pub expected_resource_sha256: String,
    pub expected_file_type: [u8; 4],
    pub expected_file_creator: [u8; 4],
    pub expected_fd_flags: u16,
}

fn sha256_hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

fn put_be16(buf: &mut [u8], off: usize, v: u16) {
    buf[off..off + 2].copy_from_slice(&v.to_be_bytes());
}

fn put_be32(buf: &mut [u8], off: usize, v: u32) {
    buf[off..off + 4].copy_from_slice(&v.to_be_bytes());
}

fn put_be64(buf: &mut [u8], off: usize, v: u64) {
    buf[off..off + 8].copy_from_slice(&v.to_be_bytes());
}

fn now_mac_time() -> u32 {
    let unix = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as u32)
        .unwrap_or(0);
    unix.saturating_add(MAC_EPOCH_DELTA)
}

/// Returns `true` only for `/System Folder/StartupScreen`, the two bundled
/// OS 9.3 desktop wallpapers under `/System Folder/Appearance/Desktop Pictures`,
/// and `/System Folder/Apple Menu Items/About SheepStation OS 9.3` (HFS+
/// case-folded). All other paths inside `/System Folder` remain strictly forbidden.
fn is_allowed_system_folder_payload_segments(segments: &[String]) -> bool {
    if segments.is_empty() || mac_roman::hfsplus_fold_name(&segments[0]) != "system folder" {
        return false;
    }
    if segments.len() == 2 {
        return mac_roman::hfsplus_fold_name(&segments[1]) == "startupscreen";
    }
    if segments.len() == 3
        && mac_roman::hfsplus_fold_name(&segments[1]) == "apple menu items"
    {
        return mac_roman::hfsplus_fold_name(&segments[2]) == "about sheepstation os 9.3";
    }
    if segments.len() == 4
        && mac_roman::hfsplus_fold_name(&segments[1]) == "appearance"
        && mac_roman::hfsplus_fold_name(&segments[2]) == "desktop pictures"
    {
        let leaf = mac_roman::hfsplus_fold_name(&segments[3]);
        return leaf == "sheepstation 9.3" || leaf == "sheepstation 9.3 classic";
    }
    false
}

/// Public crate helper checking whether a full install path (e.g.
/// `"/System Folder/Apple Menu Items/About SheepStation OS 9.3"`) is one of the
/// explicitly allowlisted OS 9.3 payloads inside `/System Folder`.
/// Keeps callers such as `package_install` in sync with `validate_install_target_path`
/// without duplicating the allowlist.
pub(crate) fn is_allowlisted_system_folder_payload_path(path: &str) -> bool {
    if !path.starts_with('/') {
        return false;
    }
    let segments: Vec<String> = path[1..].split('/').map(str::to_string).collect();
    if segments.is_empty() || segments.iter().any(|s| s.is_empty()) {
        return false;
    }
    is_allowed_system_folder_payload_segments(&segments)
}

/// Validates and splits an HFS+ destination path like `"/Applications (Mac OS 9)/SheepCount"`.
/// Refuses protected Apple system folders and special volume metadata files, except
/// `/System Folder/StartupScreen`, the two allowlisted OS 9.3 Desktop Pictures,
/// and `/System Folder/Apple Menu Items/About SheepStation OS 9.3`.
pub fn validate_install_target_path(path: &str) -> Result<Vec<String>, String> {
    if !path.starts_with('/') {
        return Err(format!(
            "Package install path {path:?} must start with '/'."
        ));
    }
    let segments: Vec<String> = path[1..].split('/').map(str::to_string).collect();
    if segments.is_empty() || segments.iter().any(|s| s.is_empty()) {
        return Err(format!(
            "Package install path {path:?} contains empty path segments."
        ));
    }
    for seg in &segments {
        if seg == "." || seg == ".." || seg.contains(':') || seg.contains('\0') {
            return Err(format!(
                "Package install path {path:?} contains forbidden component {seg:?}."
            ));
        }
        let utf16_len = seg.encode_utf16().count();
        if utf16_len == 0 || utf16_len > 255 {
            return Err(format!(
                "Package path component {seg:?} exceeds HFS+ 255-character limit."
            ));
        }
    }
    let first_folded = mac_roman::hfsplus_fold_name(&segments[0]);
    const PROTECTED_TOP_LEVEL: &[&str] = &[
        "system folder",
        "system",
        "finder",
        "mac os rom",
        "desktop db",
        "desktop df",
        "thevolumesettingsfolder",
        "trash",
        "sheepstation receipts",
    ];
    if PROTECTED_TOP_LEVEL.contains(&first_folded.as_str())
        && !is_allowed_system_folder_payload_segments(&segments)
    {
        return Err(format!(
            "Refusing to modify protected Apple system path {path:?}."
        ));
    }
    Ok(segments)
}

/// Locate an HFS+ catalog file by case-folded component traversal (`(parent_cnid, folded_name)`).
pub(crate) fn find_hfsplus_file_folded<R: DiskReader>(
    vol: &mut HfsPlusVolume,
    reader: &mut R,
    target_path: &str,
) -> Result<Option<crate::hfs_receipt::CatalogItem>, String> {
    if !target_path.starts_with('/') || target_path.len() < 2 {
        return Ok(None);
    }
    let segments: Vec<&str> = target_path[1..].split('/').collect();
    if segments.is_empty() || segments.iter().any(|s| s.is_empty()) {
        return Ok(None);
    }
    let items = vol.catalog_inventory(reader)?;
    let mut parent_cnid = 2u32;
    for seg in &segments[..segments.len() - 1] {
        let folded = mac_roman::hfsplus_fold_name(seg);
        let Some(found) = items.iter().find(|i| {
            i.parent_cnid == parent_cnid
                && i.is_folder
                && mac_roman::hfsplus_fold_name(&i.name) == folded
        }) else {
            return Ok(None);
        };
        parent_cnid = found.cnid;
    }
    let target_folded = mac_roman::hfsplus_fold_name(segments[segments.len() - 1]);
    Ok(items.into_iter().find(|i| {
        i.parent_cnid == parent_cnid
            && !i.is_folder
            && mac_roman::hfsplus_fold_name(&i.name) == target_folded
    }))
}

/// Locate the single HFS+ partition `[part_start_sector, part_sector_count]` in `image`.
pub(crate) fn locate_hfsplus_partition<R: DiskReader>(reader: &mut R) -> Result<(u64, u64), String> {
    let size = reader.size();
    if size < 3 * SECTOR {
        return Err("disk image too small for HFS+ volume".into());
    }
    let head_len = (64 * SECTOR as usize).min(size as usize);
    let head = reader.read_at(0, head_len, "APM header")?;
    if head.len() >= 2 && &head[0..2] == b"ER" {
        let (_, parts) = apm::parse(&head)?;
        let hfs_parts: Vec<_> = parts
            .into_iter()
            .filter(|p| p.ptype == "Apple_HFS" || p.ptype == "Apple_HFSX")
            .collect();
        if hfs_parts.len() != 1 {
            return Err(format!(
                "expected exactly one Apple_HFS partition, found {}",
                hfs_parts.len()
            ));
        }
        let part = &hfs_parts[0];
        if part.ptype == "Apple_HFSX" {
            return Err("HFSX case-sensitive volumes are unsupported".into());
        }
        Ok((part.start as u64, part.count as u64))
    } else {
        Ok((0, size / SECTOR))
    }
}

/// TN1150 `FastUnicodeCompare` character folding for case-insensitive HFS+ (`0x482B`).
fn hfsplus_fold_unit(u: u16) -> Option<u16> {
    // Ignorable formatting/directionality characters per TN1150.
    if matches!(u, 0x200C..=0x200F | 0x202A..=0x202E | 0x206A..=0x206F | 0xFEFF) {
        return None;
    }
    let folded = match u {
        0x0041..=0x005A => u + 0x20,
        0x00C0..=0x00D6 => u + 0x20,
        0x00D8..=0x00DE => u + 0x20,
        0x0100..=0x0136 if u % 2 == 0 => u + 1,
        0x0139..=0x0147 if u % 2 == 1 => u + 1,
        0x014A..=0x0176 if u % 2 == 0 => u + 1,
        0x0178 => 0x00FF,
        0x0179..=0x017D if u % 2 == 1 => u + 1,
        0x0181 => 0x0253,
        0x0182 => 0x0183,
        0x0184 => 0x0185,
        0x0186 => 0x0254,
        0x0187 => 0x0188,
        0x0189 => 0x0256,
        0x018A => 0x0257,
        0x018B => 0x018C,
        0x018E => 0x01DD,
        0x018F => 0x0259,
        0x0190 => 0x025B,
        0x0191 => 0x0192,
        0x0193 => 0x0260,
        0x0194 => 0x0263,
        0x0196 => 0x0269,
        0x0197 => 0x0268,
        0x0198 => 0x0199,
        0x019C => 0x026F,
        0x019D => 0x0272,
        0x019F => 0x0275,
        0x01A0..=0x01A4 if u % 2 == 0 => u + 1,
        0x01A7 => 0x01A8,
        0x01A9 => 0x0283,
        0x01AC => 0x01AD,
        0x01AE => 0x0288,
        0x01AF => 0x01B0,
        0x01B1 => 0x028A,
        0x01B2 => 0x028B,
        0x01B3 => 0x01B4,
        0x01B5 => 0x01B6,
        0x01B7 => 0x0292,
        0x01B8 => 0x01B9,
        0x01BC => 0x01BD,
        0x01CD..=0x01DB if u % 2 == 1 => u + 1,
        0x01DE..=0x01EE if u % 2 == 0 => u + 1,
        0x01F4 => 0x01F5,
        0x01FA..=0x0216 if u % 2 == 0 => u + 1,
        0x0386 => 0x03AC,
        0x0388..=0x038A => u + 0x25,
        0x038C => 0x03CC,
        0x038E..=0x038F => u + 0x3F,
        0x0391..=0x03A1 => u + 0x20,
        0x03A3..=0x03AB => u + 0x20,
        0x0401..=0x040C => u + 0x50,
        0x040E..=0x040F => u + 0x50,
        0x0410..=0x042F => u + 0x20,
        0x0531..=0x0556 => u + 0x30,
        0x10A0..=0x10C5 => u + 0x30,
        0xFF21..=0xFF3A => u + 0x20,
        _ => u,
    };
    Some(folded)
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct CatalogKey {
    parent_id: u32,
    name_units: Vec<u16>,
}

impl CatalogKey {
    fn from_record(rec: &[u8]) -> Result<(Self, usize), String> {
        if rec.len() < 8 {
            return Err("short catalog key".into());
        }
        let key_len = be16(rec, 0)? as usize;
        if key_len < 6 || 2 + key_len > rec.len() {
            return Err("invalid catalog keyLength".into());
        }
        let parent_id = be32(rec, 2)?;
        let nchars = be16(rec, 6)? as usize;
        if 6 + nchars * 2 > key_len {
            return Err("catalog key name exceeds keyLength".into());
        }
        let mut name_units = Vec::with_capacity(nchars);
        for i in 0..nchars {
            name_units.push(be16(rec, 8 + i * 2)?);
        }
        let data_off = 2 + key_len + (key_len & 1);
        Ok((
            Self {
                parent_id,
                name_units,
            },
            data_off,
        ))
    }

    fn encode(&self) -> Vec<u8> {
        let key_len = 6 + self.name_units.len() * 2;
        let pad = key_len & 1;
        let mut out = vec![0u8; 2 + key_len + pad];
        put_be16(&mut out, 0, key_len as u16);
        put_be32(&mut out, 2, self.parent_id);
        put_be16(&mut out, 6, self.name_units.len() as u16);
        for (i, &u) in self.name_units.iter().enumerate() {
            put_be16(&mut out, 8 + i * 2, u);
        }
        out
    }

    fn cmp_hfsplus(&self, other: &Self) -> std::cmp::Ordering {
        match self.parent_id.cmp(&other.parent_id) {
            std::cmp::Ordering::Equal => {
                let mut it_a = self.name_units.iter().copied().filter_map(hfsplus_fold_unit);
                let mut it_b = other.name_units.iter().copied().filter_map(hfsplus_fold_unit);
                loop {
                    match (it_a.next(), it_b.next()) {
                        (None, None) => return std::cmp::Ordering::Equal,
                        (None, Some(_)) => return std::cmp::Ordering::Less,
                        (Some(_), None) => return std::cmp::Ordering::Greater,
                        (Some(a), Some(b)) if a != b => return a.cmp(&b),
                        (Some(_), Some(_)) => {}
                    }
                }
            }
            ord => ord,
        }
    }
}

#[derive(Debug, Clone)]
struct BTreeNode {
    flink: u32,
    blink: u32,
    kind: i8,
    height: u8,
    records: Vec<Vec<u8>>,
}

impl BTreeNode {
    fn parse(raw: &[u8]) -> Result<Self, String> {
        let ns = raw.len();
        if ns < 512 {
            return Err("short B-tree node".into());
        }
        let flink = be32(raw, 0)?;
        let blink = be32(raw, 4)?;
        let kind = raw[8] as i8;
        let height = raw[9];
        let count = be16(raw, 10)? as usize;
        if count > (ns - 14) / 2 {
            return Err("invalid B-tree record count".into());
        }
        let mut offsets = Vec::with_capacity(count + 1);
        for i in 0..=count {
            let off = be16(raw, ns - 2 * (i + 1))? as usize;
            if off < 14 || off > ns {
                return Err("invalid B-tree record offset".into());
            }
            offsets.push(off);
        }
        if offsets[0] != 14 || *offsets.last().unwrap() > ns - 2 * (count + 1) {
            return Err("invalid B-tree node layout".into());
        }
        if offsets.windows(2).any(|w| w[0] >= w[1]) {
            return Err("overlapping B-tree records".into());
        }
        let mut records = Vec::with_capacity(count);
        for w in offsets.windows(2) {
            records.push(raw[w[0]..w[1]].to_vec());
        }
        Ok(Self {
            flink,
            blink,
            kind,
            height,
            records,
        })
    }

    fn used_bytes_for(records: &[Vec<u8>]) -> usize {
        14 + records.iter().map(|r| r.len() + 2).sum::<usize>() + 2
    }

    fn can_fit(&self, node_size: usize, extra_rec_len: usize) -> bool {
        Self::used_bytes_for(&self.records) + extra_rec_len + 2 <= node_size
    }

    fn serialize(&self, node_size: usize) -> Result<Vec<u8>, String> {
        if Self::used_bytes_for(&self.records) > node_size {
            return Err("B-tree node overflow".into());
        }
        let mut out = vec![0u8; node_size];
        put_be32(&mut out, 0, self.flink);
        put_be32(&mut out, 4, self.blink);
        out[8] = self.kind as u8;
        out[9] = self.height;
        put_be16(&mut out, 10, self.records.len() as u16);
        let mut pos = 14usize;
        let mut offsets = Vec::with_capacity(self.records.len() + 1);
        offsets.push(pos);
        for rec in &self.records {
            out[pos..pos + rec.len()].copy_from_slice(rec);
            pos += rec.len();
            offsets.push(pos);
        }
        for (i, off) in offsets.into_iter().enumerate() {
            put_be16(&mut out, node_size - 2 * (i + 1), off as u16);
        }
        Ok(out)
    }
}

struct CatalogBTree {
    node_size: usize,
    tree_depth: u16,
    root_node: u32,
    leaf_records: u32,
    first_leaf: u32,
    last_leaf: u32,
    total_nodes: u32,
    free_nodes: u32,
    nodes: Vec<Vec<u8>>,
    dirty_nodes: HashSet<u32>,
}

impl CatalogBTree {
    fn from_bytes(raw: &[u8]) -> Result<Self, String> {
        if raw.len() < 512 {
            return Err("short catalog B-tree".into());
        }
        let node_size = be16(raw, 14 + 18)? as usize;
        if !(512..=32768).contains(&node_size) || !node_size.is_power_of_two() {
            return Err("invalid catalog B-tree node size".into());
        }
        if raw.len() % node_size != 0 {
            return Err("catalog B-tree size is not a multiple of nodeSize".into());
        }
        let total_nodes = be32(raw, 14 + 22)?;
        let available = (raw.len() / node_size) as u32;
        if total_nodes == 0 || total_nodes > available {
            return Err("invalid catalog B-tree totalNodes".into());
        }
        let tree_depth = be16(raw, 14)?;
        let root_node = be32(raw, 14 + 2)?;
        let leaf_records = be32(raw, 14 + 6)?;
        let first_leaf = be32(raw, 14 + 10)?;
        let last_leaf = be32(raw, 14 + 14)?;
        let free_nodes = be32(raw, 14 + 26)?;

        let mut nodes = Vec::with_capacity(total_nodes as usize);
        for i in 0..total_nodes as usize {
            nodes.push(raw[i * node_size..(i + 1) * node_size].to_vec());
        }
        Ok(Self {
            node_size,
            tree_depth,
            root_node,
            leaf_records,
            first_leaf,
            last_leaf,
            total_nodes,
            free_nodes,
            nodes,
            dirty_nodes: HashSet::new(),
        })
    }

    fn read_node(&self, idx: u32) -> Result<BTreeNode, String> {
        let raw = self
            .nodes
            .get(idx as usize)
            .ok_or_else(|| format!("catalog B-tree node {idx} out of range"))?;
        BTreeNode::parse(raw)
    }

    fn write_node(&mut self, idx: u32, node: &BTreeNode) -> Result<(), String> {
        let serialized = node.serialize(self.node_size)?;
        let slot = self
            .nodes
            .get_mut(idx as usize)
            .ok_or_else(|| format!("catalog B-tree node {idx} out of range"))?;
        *slot = serialized;
        self.dirty_nodes.insert(idx);
        Ok(())
    }

    fn sync_header(&mut self) -> Result<(), String> {
        let mut hdr_node = self.read_node(0)?;
        if hdr_node.kind != BT_NODE_HEADER || hdr_node.records.len() != 3 {
            return Err("invalid catalog B-tree header node".into());
        }
        let hdr = &mut hdr_node.records[0];
        if hdr.len() != 106 {
            return Err("invalid catalog B-tree header record length".into());
        }
        put_be16(hdr, 0, self.tree_depth);
        put_be32(hdr, 2, self.root_node);
        put_be32(hdr, 6, self.leaf_records);
        put_be32(hdr, 10, self.first_leaf);
        put_be32(hdr, 14, self.last_leaf);
        put_be32(hdr, 22, self.total_nodes);
        put_be32(hdr, 26, self.free_nodes);
        self.write_node(0, &hdr_node)
    }

    /// Locate a free node in the B-tree map bitmap (header node record 2 + optional map nodes).
    fn alloc_node(&mut self) -> Result<u32, String> {
        if self.free_nodes == 0 {
            return Err(
                "catalog B-tree has no free nodes left; growing catalog fork is unsupported"
                    .into(),
            );
        }
        let mut hdr_node = self.read_node(0)?;
        let hdr_map_len = hdr_node.records[2].len();
        for bit in 0..self.total_nodes as usize {
            let byte_idx = bit / 8;
            let mask = 0x80u8 >> (bit % 8);
            if byte_idx < hdr_map_len {
                if (hdr_node.records[2][byte_idx] & mask) == 0 {
                    hdr_node.records[2][byte_idx] |= mask;
                    self.free_nodes -= 1;
                    self.write_node(0, &hdr_node)?;
                    self.sync_header()?;
                    return Ok(bit as u32);
                }
            } else {
                // Walk map node chain if catalog > ~30k nodes.
                let mut rel_byte = byte_idx - hdr_map_len;
                let mut map_idx = hdr_node.flink;
                while map_idx != 0 {
                    let mut map_node = self.read_node(map_idx)?;
                    if map_node.kind != BT_NODE_MAP || map_node.records.len() != 1 {
                        return Err("invalid catalog B-tree map node".into());
                    }
                    let mlen = map_node.records[0].len();
                    if rel_byte < mlen {
                        if (map_node.records[0][rel_byte] & mask) == 0 {
                            map_node.records[0][rel_byte] |= mask;
                            self.free_nodes -= 1;
                            self.write_node(map_idx, &map_node)?;
                            self.sync_header()?;
                            return Ok(bit as u32);
                        }
                        break;
                    }
                    rel_byte -= mlen;
                    map_idx = map_node.flink;
                }
            }
        }
        Err("catalog B-tree freeNodes inconsistent with bitmap".into())
    }

    fn free_node(&mut self, idx: u32) -> Result<(), String> {
        if idx == 0 || idx >= self.total_nodes {
            return Err(format!("cannot free catalog B-tree node {idx}"));
        }
        let bit = idx as usize;
        let byte_idx = bit / 8;
        let mask = 0x80u8 >> (bit % 8);
        let mut hdr_node = self.read_node(0)?;
        let hdr_map_len = hdr_node.records[2].len();
        if byte_idx < hdr_map_len {
            if (hdr_node.records[2][byte_idx] & mask) == 0 {
                return Err(format!("catalog B-tree node {idx} already marked free"));
            }
            hdr_node.records[2][byte_idx] &= !mask;
            self.free_nodes += 1;
            self.write_node(0, &hdr_node)?;
        } else {
            let mut rel_byte = byte_idx - hdr_map_len;
            let mut map_idx = hdr_node.flink;
            let mut cleared = false;
            while map_idx != 0 {
                let mut map_node = self.read_node(map_idx)?;
                let mlen = map_node.records[0].len();
                if rel_byte < mlen {
                    if (map_node.records[0][rel_byte] & mask) == 0 {
                        return Err(format!("catalog B-tree node {idx} already marked free"));
                    }
                    map_node.records[0][rel_byte] &= !mask;
                    self.free_nodes += 1;
                    self.write_node(map_idx, &map_node)?;
                    cleared = true;
                    break;
                }
                rel_byte -= mlen;
                map_idx = map_node.flink;
            }
            if !cleared {
                return Err(format!("catalog B-tree node {idx} outside map chain"));
            }
        }
        let empty = vec![0u8; self.node_size];
        self.nodes[idx as usize] = empty;
        self.dirty_nodes.insert(idx);
        self.sync_header()
    }

    fn make_index_record(key: &CatalogKey, child_node: u32) -> Vec<u8> {
        let mut rec = key.encode();
        rec.extend_from_slice(&child_node.to_be_bytes());
        rec
    }

    fn index_record_child(rec: &[u8]) -> Result<(CatalogKey, u32), String> {
        let (key, data_off) = CatalogKey::from_record(rec)?;
        if data_off + 4 > rec.len() {
            return Err("truncated B-tree index record".into());
        }
        let child = be32(rec, data_off)?;
        Ok((key, child))
    }

    /// Descend from `root_node` to the target leaf node, returning the path `(node_idx, chosen_rec_idx)`.
    fn search_path(&self, target: &CatalogKey) -> Result<(Vec<(u32, usize)>, u32), String> {
        if self.root_node == 0 {
            return Err("empty catalog B-tree has no root node".into());
        }
        let mut path = Vec::new();
        let mut cur = self.root_node;
        for _ in 0..=self.tree_depth {
            let node = self.read_node(cur)?;
            if node.kind == BT_NODE_LEAF {
                return Ok((path, cur));
            }
            if node.kind != BT_NODE_INDEX || node.records.is_empty() {
                return Err(format!("corrupt catalog B-tree index node {cur}"));
            }
            let mut chosen = 0usize;
            for (i, rec) in node.records.iter().enumerate() {
                let (k, _) = Self::index_record_child(rec)?;
                if k.cmp_hfsplus(target) != std::cmp::Ordering::Greater {
                    chosen = i;
                } else {
                    break;
                }
            }
            let (_, child) = Self::index_record_child(&node.records[chosen])?;
            path.push((cur, chosen));
            cur = child;
        }
        Err("catalog B-tree depth exceeded".into())
    }

    /// Update the separator key pointing to `child_rec_idx` in `parent_node_idx` (and propagate
    /// upward if `child_rec_idx == 0`). May split an index node if the updated key is longer.
    fn update_parent_first_key(
        &mut self,
        path: &[(u32, usize)],
        new_first_key: CatalogKey,
    ) -> Result<(), String> {
        let mut cur_key = new_first_key;
        for depth_pos in (0..path.len()).rev() {
            let (parent_idx, rec_idx) = path[depth_pos];
            let mut pnode = self.read_node(parent_idx)?;
            let (_, child_id) = Self::index_record_child(&pnode.records[rec_idx])?;
            let replacement = Self::make_index_record(&cur_key, child_id);
            let old_len = pnode.records[rec_idx].len();
            let extra = replacement.len().saturating_sub(old_len);
            if pnode.can_fit(self.node_size, extra) {
                pnode.records[rec_idx] = replacement;
                self.write_node(parent_idx, &pnode)?;
                if rec_idx != 0 {
                    break;
                }
                let (first_k, _) = Self::index_record_child(&pnode.records[0])?;
                cur_key = first_k;
            } else {
                pnode.records[rec_idx] = replacement;
                self.split_and_propagate(&path[..depth_pos], parent_idx, pnode)?;
                break;
            }
        }
        Ok(())
    }

    /// Split an overfull node (leaf or index) and propagate the promoted key up `ancestors`.
    fn split_and_propagate(
        &mut self,
        ancestors: &[(u32, usize)],
        mut node_idx: u32,
        mut node: BTreeNode,
    ) -> Result<(), String> {
        let mut depth_pos = ancestors.len();
        loop {
            let total = node.records.len();
            if total < 2 {
                return Err("single B-tree record exceeds node size".into());
            }
            // Find split point keeping both halves <= node_size.
            let mut split = total / 2;
            while split > 1 && BTreeNode::used_bytes_for(&node.records[..split]) > self.node_size {
                split -= 1;
            }
            if BTreeNode::used_bytes_for(&node.records[..split]) > self.node_size
                || BTreeNode::used_bytes_for(&node.records[split..]) > self.node_size
            {
                // Try scanning for any valid split point.
                let mut found = None;
                for s in 1..total {
                    if BTreeNode::used_bytes_for(&node.records[..s]) <= self.node_size
                        && BTreeNode::used_bytes_for(&node.records[s..]) <= self.node_size
                    {
                        found = Some(s);
                        break;
                    }
                }
                split = found.ok_or_else(|| "cannot split overfull B-tree node".to_string())?;
            }

            let right_records = node.records.split_off(split);
            let right_idx = self.alloc_node()?;
            let right_node = BTreeNode {
                flink: node.flink,
                blink: node_idx,
                kind: node.kind,
                height: node.height,
                records: right_records,
            };
            let old_flink = node.flink;
            node.flink = right_idx;
            self.write_node(node_idx, &node)?;
            self.write_node(right_idx, &right_node)?;

            if old_flink != 0 {
                let mut next_node = self.read_node(old_flink)?;
                next_node.blink = right_idx;
                self.write_node(old_flink, &next_node)?;
            } else if node.kind == BT_NODE_LEAF && self.last_leaf == node_idx {
                self.last_leaf = right_idx;
            }

            let (left_first_key, _) = CatalogKey::from_record(&node.records[0])?;
            let (right_first_key, _) = CatalogKey::from_record(&right_node.records[0])?;

            if depth_pos == 0 {
                // Root split -> create new root index node above node_idx and right_idx.
                let new_root_idx = self.alloc_node()?;
                let new_root = BTreeNode {
                    flink: 0,
                    blink: 0,
                    kind: BT_NODE_INDEX,
                    height: node.height + 1,
                    records: vec![
                        Self::make_index_record(&left_first_key, node_idx),
                        Self::make_index_record(&right_first_key, right_idx),
                    ],
                };
                self.write_node(new_root_idx, &new_root)?;
                self.root_node = new_root_idx;
                self.tree_depth += 1;
                self.sync_header()?;
                return Ok(());
            }

            depth_pos -= 1;
            let (parent_idx, rec_idx) = ancestors[depth_pos];
            let mut pnode = self.read_node(parent_idx)?;
            pnode.records[rec_idx] = Self::make_index_record(&left_first_key, node_idx);
            let new_idx_rec = Self::make_index_record(&right_first_key, right_idx);
            pnode.records.insert(rec_idx + 1, new_idx_rec);

            if BTreeNode::used_bytes_for(&pnode.records) <= self.node_size {
                self.write_node(parent_idx, &pnode)?;
                if rec_idx == 0 {
                    self.update_parent_first_key(&ancestors[..depth_pos], left_first_key)?;
                }
                self.sync_header()?;
                return Ok(());
            }

            node_idx = parent_idx;
            node = pnode;
        }
    }

    fn insert_record(&mut self, rec: Vec<u8>) -> Result<(), String> {
        let (key, _) = CatalogKey::from_record(&rec)?;
        let (path, leaf_idx) = self.search_path(&key)?;
        let mut leaf = self.read_node(leaf_idx)?;
        let mut pos = leaf.records.len();
        for (i, existing) in leaf.records.iter().enumerate() {
            let (ek, _) = CatalogKey::from_record(existing)?;
            match ek.cmp_hfsplus(&key) {
                std::cmp::Ordering::Equal => {
                    return Err(format!(
                        "catalog key collision under parent {}",
                        key.parent_id
                    ));
                }
                std::cmp::Ordering::Greater => {
                    pos = i;
                    break;
                }
                std::cmp::Ordering::Less => {}
            }
        }
        leaf.records.insert(pos, rec);
        self.leaf_records += 1;

        if BTreeNode::used_bytes_for(&leaf.records) <= self.node_size {
            self.write_node(leaf_idx, &leaf)?;
            if pos == 0 {
                self.update_parent_first_key(&path, key)?;
            }
            self.sync_header()?;
            return Ok(());
        }
        self.split_and_propagate(&path, leaf_idx, leaf)
    }

    fn delete_record(&mut self, target: &CatalogKey) -> Result<(), String> {
        let (path, leaf_idx) = self.search_path(target)?;
        let mut leaf = self.read_node(leaf_idx)?;
        let Some(pos) = leaf.records.iter().position(|rec| {
            CatalogKey::from_record(rec)
                .map(|(k, _)| k.cmp_hfsplus(target) == std::cmp::Ordering::Equal)
                .unwrap_or(false)
        }) else {
            return Err("catalog record not found for deletion".into());
        };
        leaf.records.remove(pos);
        self.leaf_records = self
            .leaf_records
            .checked_sub(1)
            .ok_or_else(|| "catalog leafRecords underflow".to_string())?;

        if !leaf.records.is_empty() {
            self.write_node(leaf_idx, &leaf)?;
            if pos == 0 {
                let (new_first, _) = CatalogKey::from_record(&leaf.records[0])?;
                self.update_parent_first_key(&path, new_first)?;
            }
            self.sync_header()?;
            return Ok(());
        }

        // Leaf became empty. If it is the sole root leaf, keep it empty.
        if path.is_empty() {
            self.write_node(leaf_idx, &leaf)?;
            self.sync_header()?;
            return Ok(());
        }

        // Unlink empty leaf from doubly-linked leaf list.
        if leaf.blink != 0 {
            let mut prev = self.read_node(leaf.blink)?;
            prev.flink = leaf.flink;
            self.write_node(leaf.blink, &prev)?;
        } else if self.first_leaf == leaf_idx {
            self.first_leaf = leaf.flink;
        }
        if leaf.flink != 0 {
            let mut next = self.read_node(leaf.flink)?;
            next.blink = leaf.blink;
            self.write_node(leaf.flink, &next)?;
        } else if self.last_leaf == leaf_idx {
            self.last_leaf = leaf.blink;
        }
        self.free_node(leaf_idx)?;

        // Remove empty child entry from ancestor index nodes up to root.
        let mut depth_pos = path.len();
        while depth_pos > 0 {
            depth_pos -= 1;
            let (parent_idx, rec_idx) = path[depth_pos];
            let mut pnode = self.read_node(parent_idx)?;
            pnode.records.remove(rec_idx);
            if !pnode.records.is_empty() {
                self.write_node(parent_idx, &pnode)?;
                if rec_idx == 0 {
                    let (new_first, _) = Self::index_record_child(&pnode.records[0])?;
                    self.update_parent_first_key(&path[..depth_pos], new_first)?;
                }
                break;
            }
            if depth_pos == 0 {
                // Root index became empty (unlikely unless tree became empty).
                self.write_node(parent_idx, &pnode)?;
                break;
            }
            if pnode.blink != 0 {
                let mut prev = self.read_node(pnode.blink)?;
                prev.flink = pnode.flink;
                self.write_node(pnode.blink, &prev)?;
            }
            if pnode.flink != 0 {
                let mut next = self.read_node(pnode.flink)?;
                next.blink = pnode.blink;
                self.write_node(pnode.flink, &next)?;
            }
            self.free_node(parent_idx)?;
        }
        self.sync_header()
    }

    fn adjust_folder_valence(&mut self, parent_cnid: u32, delta: i32) -> Result<(), String> {
        // Locate folder record by scanning leaf nodes (guaranteed exact regardless of parent's parent).
        let mut cur = self.first_leaf;
        let mut seen = HashSet::new();
        while cur != 0 {
            if !seen.insert(cur) {
                return Err("cycle in catalog leaf chain".into());
            }
            let mut leaf = self.read_node(cur)?;
            for rec in &mut leaf.records {
                let (_, data_off) = CatalogKey::from_record(rec)?;
                if data_off + 88 <= rec.len() && be16(rec, data_off)? == CAT_FOLDER_RECORD {
                    let folder_id = be32(rec, data_off + 8)?;
                    if folder_id == parent_cnid {
                        let old_val = be32(rec, data_off + 4)?;
                        let new_val = if delta >= 0 {
                            old_val
                                .checked_add(delta as u32)
                                .ok_or_else(|| "folder valence overflow".to_string())?
                        } else {
                            old_val
                                .checked_sub((-delta) as u32)
                                .ok_or_else(|| "folder valence underflow".to_string())?
                        };
                        put_be32(rec, data_off + 4, new_val);
                        put_be32(rec, data_off + 16, now_mac_time());
                        self.write_node(cur, &leaf)?;
                        return Ok(());
                    }
                }
            }
            cur = leaf.flink;
        }
        Err(format!("parent folder CNID {parent_cnid} not found in catalog"))
    }
}

fn build_file_record(
    parent_cnid: u32,
    name: &str,
    cnid: u32,
    spec: &HfsPlusFileSpec<'_>,
    data_extents: &[(u32, u32)],
    data_total_blocks: u32,
    rsrc_extents: &[(u32, u32)],
    rsrc_total_blocks: u32,
    now: u32,
) -> Result<Vec<u8>, String> {
    if data_extents.len() > 8 || rsrc_extents.len() > 8 {
        return Err("file requires >8 extents per fork (extents overflow write unsupported)".into());
    }
    let key = CatalogKey {
        parent_id: parent_cnid,
        name_units: name.encode_utf16().collect(),
    };
    let mut rec = key.encode();
    let v = rec.len();
    rec.resize(v + 248, 0);
    put_be16(&mut rec, v, CAT_FILE_RECORD);
    put_be16(&mut rec, v + 2, 0x0002); // kHFSThreadExistsMask
    put_be32(&mut rec, v + 8, cnid);
    put_be32(&mut rec, v + 12, now); // createDate
    put_be32(&mut rec, v + 16, now); // contentModDate
    put_be32(&mut rec, v + 20, now); // attributeModDate
    put_be32(&mut rec, v + 24, now); // accessDate
    rec[v + 48..v + 52].copy_from_slice(&spec.file_type);
    rec[v + 52..v + 56].copy_from_slice(&spec.file_creator);
    put_be16(&mut rec, v + 56, spec.fd_flags);

    let write_fork = |buf: &mut [u8], off: usize, size: u64, total_blks: u32, exts: &[(u32, u32)]| {
        put_be64(buf, off, size);
        put_be32(buf, off + 12, total_blks);
        for (i, &(s, c)) in exts.iter().enumerate() {
            put_be32(buf, off + 16 + i * 8, s);
            put_be32(buf, off + 16 + i * 8 + 4, c);
        }
    };
    write_fork(
        &mut rec,
        v + 88,
        spec.data_fork.len() as u64,
        data_total_blocks,
        data_extents,
    );
    write_fork(
        &mut rec,
        v + 168,
        spec.resource_fork.len() as u64,
        rsrc_total_blocks,
        rsrc_extents,
    );
    Ok(rec)
}

fn build_thread_record(
    record_type: u16,
    cnid: u32,
    parent_cnid: u32,
    name: &str,
) -> Vec<u8> {
    let key = CatalogKey {
        parent_id: cnid,
        name_units: Vec::new(),
    };
    let mut rec = key.encode();
    let v = rec.len();
    let units: Vec<u16> = name.encode_utf16().collect();
    rec.resize(v + 10 + units.len() * 2, 0);
    put_be16(&mut rec, v, record_type);
    put_be16(&mut rec, v + 2, 0);
    put_be32(&mut rec, v + 4, parent_cnid);
    put_be16(&mut rec, v + 8, units.len() as u16);
    for (i, &u) in units.iter().enumerate() {
        put_be16(&mut rec, v + 10 + i * 2, u);
    }
    rec
}

fn build_folder_record(parent_cnid: u32, name: &str, cnid: u32, now: u32) -> Vec<u8> {
    let key = CatalogKey {
        parent_id: parent_cnid,
        name_units: name.encode_utf16().collect(),
    };
    let mut rec = key.encode();
    let v = rec.len();
    rec.resize(v + 88, 0);
    put_be16(&mut rec, v, CAT_FOLDER_RECORD);
    put_be16(&mut rec, v + 2, 0x0000);
    put_be32(&mut rec, v + 4, 0); // valence
    put_be32(&mut rec, v + 8, cnid);
    put_be32(&mut rec, v + 12, now); // createDate
    put_be32(&mut rec, v + 16, now); // contentModDate
    put_be32(&mut rec, v + 20, now); // attributeModDate
    put_be32(&mut rec, v + 24, now); // accessDate
    rec
}

fn build_file_thread_record(cnid: u32, parent_cnid: u32, name: &str) -> Vec<u8> {
    build_thread_record(CAT_FILE_THREAD_RECORD, cnid, parent_cnid, name)
}

fn write_fork_bytes(
    file: &mut std::fs::File,
    vol_base: u64,
    block_size: u32,
    fork: &Fork,
    data: &[u8],
    dirty_offsets: Option<&HashSet<u32>>,
    node_size: usize,
) -> Result<(), String> {
    if let Some(dirty) = dirty_offsets {
        for &node_idx in dirty {
            let log_start = node_idx as u64 * node_size as u64;
            let log_end = log_start + node_size as u64;
            let mut written = 0usize;
            let mut pos = log_start;
            let mut ext_log = 0u64;
            for ext in &fork.extents {
                let ext_bytes = ext.count as u64 * block_size as u64;
                let ext_end = ext_log + ext_bytes;
                if pos < ext_end && log_end > ext_log {
                    let s = pos.max(ext_log);
                    let e = log_end.min(ext_end);
                    let phys = vol_base + ext.start as u64 * block_size as u64 + (s - ext_log);
                    let len = (e - s) as usize;
                    file.seek(SeekFrom::Start(phys)).map_err(|err| err.to_string())?;
                    file.write_all(&data[s as usize..s as usize + len])
                        .map_err(|err| err.to_string())?;
                    written += len;
                    pos = e;
                }
                ext_log = ext_end;
            }
            if written != node_size {
                return Err("failed writing full B-tree node across fork extents".into());
            }
        }
        return Ok(());
    }

    let mut offset = 0usize;
    for ext in &fork.extents {
        if offset >= data.len() {
            break;
        }
        let ext_bytes = ext.count as usize * block_size as usize;
        let take = ext_bytes.min(data.len() - offset);
        let phys = vol_base + ext.start as u64 * block_size as u64;
        file.seek(SeekFrom::Start(phys)).map_err(|e| e.to_string())?;
        file.write_all(&data[offset..offset + take])
            .map_err(|e| e.to_string())?;
        offset += take;
    }
    Ok(())
}

fn allocate_blocks(
    bitmap: &mut [u8],
    total_blocks: u32,
    hint: u32,
    needed: u32,
) -> Result<(Vec<(u32, u32)>, u32), String> {
    if needed == 0 {
        return Ok((Vec::new(), hint));
    }
    if (bitmap.len() * 8) < total_blocks as usize {
        return Err("allocation bitmap smaller than volume totalBlocks".into());
    }
    let is_free = |bm: &[u8], blk: u32| -> bool {
        let b = blk as usize;
        (bm[b / 8] & (0x80 >> (b % 8))) == 0
    };
    let mark_used = |bm: &mut [u8], blk: u32| {
        let b = blk as usize;
        bm[b / 8] |= 0x80 >> (b % 8);
    };

    // First pass: look for one contiguous run starting from hint (or block 1) so forks stay single-extent.
    let start_hint = hint.max(1).min(total_blocks.saturating_sub(1));
    let search_ranges = [start_hint..total_blocks, 1..start_hint];
    for range in search_ranges {
        let mut run_start = 0u32;
        let mut run_len = 0u32;
        for blk in range {
            if is_free(bitmap, blk) {
                if run_len == 0 {
                    run_start = blk;
                }
                run_len += 1;
                if run_len == needed {
                    for b in run_start..run_start + run_len {
                        mark_used(bitmap, b);
                    }
                    let next_alloc = (run_start + run_len) % total_blocks;
                    return Ok((vec![(run_start, run_len)], next_alloc));
                }
            } else {
                run_len = 0;
            }
        }
    }

    // Fallback: collect up to 8 runs.
    let mut extents = Vec::new();
    let mut remaining = needed;
    let mut blk = 1u32;
    let mut last_alloc = hint;
    while blk < total_blocks && remaining > 0 {
        if is_free(bitmap, blk) {
            let s = blk;
            let mut c = 0u32;
            while blk < total_blocks && remaining > 0 && is_free(bitmap, blk) {
                mark_used(bitmap, blk);
                blk += 1;
                c += 1;
                remaining -= 1;
            }
            extents.push((s, c));
            last_alloc = blk % total_blocks;
            if extents.len() == 8 && remaining > 0 {
                return Err("volume too fragmented (>8 extents needed for fork)".into());
            }
        } else {
            blk += 1;
        }
    }
    if remaining > 0 {
        return Err("insufficient free space on HFS+ volume".into());
    }
    Ok((extents, last_alloc))
}

fn free_blocks_in_bitmap(
    bitmap: &mut [u8],
    total_blocks: u32,
    extents: &[crate::hfs_receipt::Extent],
) -> Result<u32, String> {
    let mut freed = 0u32;
    for ext in extents {
        if ext.start as u64 + ext.count as u64 > total_blocks as u64 {
            return Err("extent out of volume bounds during free".into());
        }
        for blk in ext.start..ext.start + ext.count {
            let b = blk as usize;
            let mask = 0x80u8 >> (b % 8);
            if (bitmap[b / 8] & mask) == 0 {
                return Err(format!("block {blk} already marked free in allocation bitmap"));
            }
            bitmap[b / 8] &= !mask;
            freed += 1;
        }
    }
    Ok(freed)
}

fn open_rw_volume(image: &Path) -> Result<std::fs::File, String> {
    let mut opts = OpenOptions::new();
    opts.read(true).write(true);
    #[cfg(unix)]
    opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    let file = opts
        .open(image)
        .map_err(|e| format!("cannot open disk image {}: {e}", image.display()))?;
    let meta = file.metadata().map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err("disk image is not a regular file".into());
    }
    Ok(file)
}

fn sync_volume_headers(rw: &mut std::fs::File, vol: &HfsPlusVolume, vh: &[u8]) -> Result<(), String> {
    rw.seek(SeekFrom::Start(vol.base + 2 * SECTOR))
        .map_err(|e| e.to_string())?;
    rw.write_all(vh).map_err(|e| e.to_string())?;

    // Sync alternate Volume Header (`altVH`) at `volume_end - 1024` per TN1150 when present.
    if let Some(alt_off) = vol.volume_end.checked_sub(2 * SECTOR) {
        if alt_off >= vol.base + 3 * SECTOR {
            let mut alt_hdr = [0u8; 4];
            rw.seek(SeekFrom::Start(alt_off)).map_err(|e| e.to_string())?;
            if rw.read_exact(&mut alt_hdr).is_ok()
                && be16(&alt_hdr, 0)? == HFSPLUS_SIG
                && be16(&alt_hdr, 2)? == HFSPLUS_VERSION
            {
                rw.seek(SeekFrom::Start(alt_off)).map_err(|e| e.to_string())?;
                rw.write_all(vh).map_err(|e| e.to_string())?;
            }
        }
    }
    Ok(())
}

fn check_volume_writable_header(
    reader: &mut FileDiskReader,
    part_start: u64,
    part_count: u64,
) -> Result<(HfsPlusVolume, Vec<u8>), String> {
    let mut vol = HfsPlusVolume::open(reader, part_start, part_count, true)?;
    let vh_off = vol.base + 2 * SECTOR;
    let vh = reader.read_at(vh_off, SECTOR as usize, "HFS+ volume header")?;
    let sig = be16(&vh, 0)?;
    let ver = be16(&vh, 2)?;
    let attrs = be32(&vh, 4)?;
    if sig != HFSPLUS_SIG || ver != HFSPLUS_VERSION {
        return Err("offline package installer requires standard HFS+ (0x482B v4)".into());
    }
    if (attrs & HFSPLUS_ATTR_JOURNALED) != 0 {
        return Err("refusing journaled HFS+ volume".into());
    }
    if (attrs & HFSPLUS_ATTR_UNMOUNTED) == 0 {
        return Err("refusing HFS+ volume that was not cleanly unmounted".into());
    }
    if vol.allocation.logical_size > MAX_ALLOC_BYTES
        || vol.catalog.logical_size > MAX_CATALOG_BYTES
    {
        return Err("HFS+ allocation or catalog fork exceeds safety bound".into());
    }
    let resolved_alloc = vol.resolve_fork(reader, &vol.allocation.clone(), 6, 0)?;
    vol.allocation = resolved_alloc;
    Ok((vol, vh))
}

/// Ensure a non-protected HFS+ folder exists at `folder_path` (creating missing leaf or
/// intermediate folders cleanly without mounting). Refuses system paths and file collisions.
pub fn ensure_folder(image: &Path, folder_path: &str) -> Result<u32, String> {
    let segments = validate_install_target_path(folder_path)?;
    if is_allowed_system_folder_payload_segments(&segments) {
        return Err(format!(
            "Refusing to create folder inside protected Apple system path {folder_path:?}."
        ));
    }
    let (part_start, part_count, vol, mut vh, cat_bytes) = {
        let mut reader = FileDiskReader::open(image)?;
        let (ps, pc) = locate_hfsplus_partition(&mut reader)?;
        let (vol, vh) = check_volume_writable_header(&mut reader, ps, pc)?;
        let cat_bytes = vol.read_fork(&mut reader, &vol.catalog, "catalog")?;
        (ps, pc, vol, vh, cat_bytes)
    };

    let items = {
        let mut reader = FileDiskReader::open(image)?;
        HfsPlusVolume::open(&mut reader, part_start, part_count, true)?.catalog_inventory(&mut reader)?
    };

    let mut parent_cnid = 2u32;
    let mut existing_cnids: HashSet<u32> = items.iter().map(|i| i.cnid).collect();
    let mut next_cnid = be32(&vh, 64)?.max(16);
    let mut folder_count = be32(&vh, 36)?;
    let mut btree = CatalogBTree::from_bytes(&cat_bytes)?;
    let mut created_any = false;
    let now = now_mac_time();

    for (idx, seg) in segments.iter().enumerate() {
        let folded = mac_roman::hfsplus_fold_name(seg);
        if let Some(found) = items.iter().find(|i| {
            i.parent_cnid == parent_cnid && mac_roman::hfsplus_fold_name(&i.name) == folded
        }) {
            if !found.is_folder {
                return Err(format!(
                    "cannot create folder {folder_path:?}: component {seg:?} is a file"
                ));
            }
            if (vol.finder_system_cnid >= 2 && found.cnid == vol.finder_system_cnid)
                || (vol.finder_osx_system_cnid >= 2 && found.cnid == vol.finder_osx_system_cnid)
            {
                return Err(format!(
                    "refusing to create subfolder inside blessed System Folder ({:?})",
                    found.path
                ));
            }
            parent_cnid = found.cnid;
            if idx + 1 == segments.len() && !created_any {
                return Ok(parent_cnid);
            }
            continue;
        }

        while existing_cnids.contains(&next_cnid) {
            next_cnid = next_cnid
                .checked_add(1)
                .ok_or_else(|| "nextCatalogID overflow".to_string())?;
        }
        let new_cnid = next_cnid;
        existing_cnids.insert(new_cnid);
        next_cnid = next_cnid
            .checked_add(1)
            .ok_or_else(|| "nextCatalogID overflow".to_string())?;

        let folder_rec = build_folder_record(parent_cnid, seg, new_cnid, now);
        let thread_rec = build_thread_record(CAT_FOLDER_THREAD_RECORD, new_cnid, parent_cnid, seg);
        btree.insert_record(folder_rec)?;
        btree.insert_record(thread_rec)?;
        btree.adjust_folder_valence(parent_cnid, 1)?;
        folder_count = folder_count
            .checked_add(1)
            .ok_or_else(|| "folderCount overflow".to_string())?;
        parent_cnid = new_cnid;
        created_any = true;
    }

    if created_any {
        let mut rw = open_rw_volume(image)?;
        let mut flat_cat = Vec::with_capacity(btree.nodes.len() * btree.node_size);
        for n in &btree.nodes {
            flat_cat.extend_from_slice(n);
        }
        write_fork_bytes(
            &mut rw,
            vol.base,
            vol.block_size,
            &vol.catalog,
            &flat_cat,
            Some(&btree.dirty_nodes),
            btree.node_size,
        )?;
        put_be32(&mut vh, 20, now);
        put_be32(&mut vh, 36, folder_count);
        put_be32(&mut vh, 64, next_cnid);
        sync_volume_headers(&mut rw, &vol, &vh)?;
        rw.sync_all().map_err(|e| e.to_string())?;
    }

    Ok(parent_cnid)
}

/// Install one verified payload onto a stopped HFS+ disk image without mounting.
/// Refuses system paths (except allowlisted OS 9.3 system payloads), collisions,
/// fragmented/dirty/journaled volumes, and reads back both forks + Finder metadata
/// after syncing to verify persistence.
pub fn install_file(image: &Path, spec: &HfsPlusFileSpec<'_>) -> Result<HfsPlusInstalledResult, String> {
    let segments = validate_install_target_path(spec.install_path)?;
    let allow_system_payload = is_allowed_system_folder_payload_segments(&segments);
    let (part_start, part_count, mut vol, vh, alloc_bytes, cat_bytes) = {
        let mut reader = FileDiskReader::open(image)?;
        let (ps, pc) = locate_hfsplus_partition(&mut reader)?;
        let (vol, vh) = check_volume_writable_header(&mut reader, ps, pc)?;
        let alloc_bytes = vol.read_fork(&mut reader, &vol.allocation, "allocation bitmap")?;
        let cat_bytes = vol.read_fork(&mut reader, &vol.catalog, "catalog")?;
        (ps, pc, vol, vh, alloc_bytes, cat_bytes)
    };

    let items = {
        let mut reader = FileDiskReader::open(image)?;
        vol.catalog_inventory(&mut reader)?
    };

    // Resolve parent directory path (parent folders must already exist and never be OS X System
    // Folder, or blessed System Folder except for allowlisted OS 9.3 payloads).
    let (parent_segments, file_name) = (&segments[..segments.len() - 1], &segments[segments.len() - 1]);
    let mut parent_cnid = 2u32;
    for seg in parent_segments {
        let folded = mac_roman::hfsplus_fold_name(seg);
        let found = items
            .iter()
            .find(|i| {
                i.parent_cnid == parent_cnid
                    && i.is_folder
                    && mac_roman::hfsplus_fold_name(&i.name) == folded
            })
            .ok_or_else(|| {
                format!(
                    "destination parent folder {:?} does not exist on volume",
                    parent_segments.join("/")
                )
            })?;
        if vol.finder_osx_system_cnid >= 2
            && found.cnid == vol.finder_osx_system_cnid
            && vol.finder_osx_system_cnid != vol.finder_system_cnid
        {
            return Err(format!(
                "refusing to install inside OS X System Folder ({:?})",
                found.path
            ));
        }
        if vol.finder_system_cnid >= 2
            && found.cnid == vol.finder_system_cnid
            && !allow_system_payload
        {
            return Err(format!(
                "refusing to install inside blessed System Folder ({:?})",
                found.path
            ));
        }
        parent_cnid = found.cnid;
    }

    let canonical_path = format!("/{}", segments.join("/"));
    install_file_in_parent(
        image,
        part_start,
        part_count,
        vol,
        vh,
        alloc_bytes,
        cat_bytes,
        &items,
        parent_cnid,
        file_name,
        &canonical_path,
        spec,
    )
}

#[allow(clippy::too_many_arguments)]
fn install_file_in_parent(
    image: &Path,
    part_start: u64,
    part_count: u64,
    vol: HfsPlusVolume,
    mut vh: Vec<u8>,
    mut alloc_bytes: Vec<u8>,
    cat_bytes: Vec<u8>,
    items: &[crate::hfs_receipt::CatalogItem],
    parent_cnid: u32,
    file_name: &str,
    canonical_path: &str,
    spec: &HfsPlusFileSpec<'_>,
) -> Result<HfsPlusInstalledResult, String> {
    // Refuse collision if any existing file or folder matches folded name under parent.
    let target_folded = mac_roman::hfsplus_fold_name(file_name);
    if items
        .iter()
        .any(|i| i.parent_cnid == parent_cnid && mac_roman::hfsplus_fold_name(&i.name) == target_folded)
    {
        return Err(format!(
            "destination {:?} already exists on volume (refusing collision)",
            spec.install_path
        ));
    }

    let existing_cnids: HashSet<u32> = items.iter().map(|i| i.cnid).collect();
    let mut new_cnid = be32(&vh, 64)?.max(16);
    while existing_cnids.contains(&new_cnid) {
        new_cnid = new_cnid
            .checked_add(1)
            .ok_or_else(|| "nextCatalogID overflow".to_string())?;
    }

    let bs = vol.block_size as usize;
    let data_blocks = if spec.data_fork.is_empty() {
        0
    } else {
        u32::try_from((spec.data_fork.len() as u64).div_ceil(bs as u64))
            .map_err(|_| "data fork block count overflow".to_string())?
    };
    let rsrc_blocks = if spec.resource_fork.is_empty() {
        0
    } else {
        u32::try_from((spec.resource_fork.len() as u64).div_ceil(bs as u64))
            .map_err(|_| "resource fork block count overflow".to_string())?
    };

    let free_blocks_before = be32(&vh, 48)?;
    let total_needed = data_blocks
        .checked_add(rsrc_blocks)
        .ok_or_else(|| "total needed block count overflow".to_string())?;
    let free_blocks = free_blocks_before
        .checked_sub(total_needed)
        .ok_or_else(|| "insufficient freeBlocks in HFS+ volume header".to_string())?;
    let next_alloc_hint = be32(&vh, 52)?;
    let (data_extents, hint_after_data) =
        allocate_blocks(&mut alloc_bytes, vol.total_blocks, next_alloc_hint, data_blocks)?;
    let (rsrc_extents, hint_after_rsrc) =
        allocate_blocks(&mut alloc_bytes, vol.total_blocks, hint_after_data, rsrc_blocks)?;

    let now = now_mac_time();
    let file_rec = build_file_record(
        parent_cnid,
        file_name,
        new_cnid,
        spec,
        &data_extents,
        data_blocks,
        &rsrc_extents,
        rsrc_blocks,
        now,
    )?;
    let thread_rec = build_file_thread_record(new_cnid, parent_cnid, file_name);

    let mut btree = CatalogBTree::from_bytes(&cat_bytes)?;
    btree.insert_record(file_rec)?;
    btree.insert_record(thread_rec)?;
    btree.adjust_folder_valence(parent_cnid, 1)?;

    // Write back fork payloads, allocation bitmap, dirty catalog B-tree nodes, and volume header.
    {
        let mut rw = open_rw_volume(image)?;
        let write_padded = |f: &mut std::fs::File, exts: &[(u32, u32)], payload: &[u8]| -> Result<(), String> {
            let mut off = 0usize;
            for &(start_blk, blk_cnt) in exts {
                let cap = blk_cnt as usize * bs;
                let phys = vol.base + start_blk as u64 * bs as u64;
                let mut chunk = vec![0u8; cap];
                let take = cap.min(payload.len().saturating_sub(off));
                if take > 0 {
                    chunk[..take].copy_from_slice(&payload[off..off + take]);
                    off += take;
                }
                f.seek(SeekFrom::Start(phys)).map_err(|e| e.to_string())?;
                f.write_all(&chunk).map_err(|e| e.to_string())?;
            }
            Ok(())
        };
        write_padded(&mut rw, &data_extents, spec.data_fork)?;
        write_padded(&mut rw, &rsrc_extents, spec.resource_fork)?;

        write_fork_bytes(
            &mut rw,
            vol.base,
            vol.block_size,
            &vol.allocation,
            &alloc_bytes,
            None,
            btree.node_size,
        )?;

        let mut flat_cat = Vec::with_capacity(btree.nodes.len() * btree.node_size);
        for n in &btree.nodes {
            flat_cat.extend_from_slice(n);
        }
        write_fork_bytes(
            &mut rw,
            vol.base,
            vol.block_size,
            &vol.catalog,
            &flat_cat,
            Some(&btree.dirty_nodes),
            btree.node_size,
        )?;

        let file_count = be32(&vh, 32)?
            .checked_add(1)
            .ok_or_else(|| "fileCount overflow".to_string())?;
        let next_cnid_after = new_cnid
            .checked_add(1)
            .ok_or_else(|| "nextCatalogID overflow".to_string())?;
        put_be32(&mut vh, 20, now); // modifyDate
        put_be32(&mut vh, 32, file_count);
        put_be32(&mut vh, 48, free_blocks);
        put_be32(&mut vh, 52, hint_after_rsrc);
        put_be32(&mut vh, 64, next_cnid_after);
        sync_volume_headers(&mut rw, &vol, &vh)?;
        rw.sync_all().map_err(|e| e.to_string())?;
    }

    // Re-open read-only and verify both forks + Finder metadata match byte-for-byte.
    let mut verify_reader = FileDiskReader::open(image)?;
    let mut verify_vol = HfsPlusVolume::open(&mut verify_reader, part_start, part_count, true)?;
    let item = find_hfsplus_file_folded(&mut verify_vol, &mut verify_reader, &canonical_path)?
        .ok_or_else(|| "post-install readback could not locate installed file".to_string())?;
    if item.file_type != spec.file_type
        || item.file_creator != spec.file_creator
        || item.fd_flags != spec.fd_flags
    {
        return Err("post-install Finder metadata verification failed".into());
    }
    let df = item
        .data_fork
        .as_ref()
        .ok_or_else(|| "missing data fork after install".to_string())?;
    let rf = item
        .resource_fork
        .as_ref()
        .ok_or_else(|| "missing resource fork after install".to_string())?;
    let read_df = verify_vol.read_fork_fact(&mut verify_reader, item.cnid, 0, df, "verify data fork")?;
    let read_rf = verify_vol.read_fork_fact(&mut verify_reader, item.cnid, 255, rf, "verify resource fork")?;
    if read_df != spec.data_fork || read_rf != spec.resource_fork {
        return Err("post-install fork readback bytes differ from verified payload".into());
    }

    Ok(HfsPlusInstalledResult {
        cnid: item.cnid,
        parent_cnid: item.parent_cnid,
        path: item.path,
        data_fork_bytes: read_df.len() as u64,
        resource_fork_bytes: read_rf.len() as u64,
    })
}

/// Remove an exact package-owned file from a stopped HFS+ disk image without mounting.
/// Refuses if target is missing, system-protected, or modified in either fork or Finder metadata.
pub fn remove_file(image: &Path, expected: &HfsPlusExpectedRemoval) -> Result<(), String> {
    let segments = validate_install_target_path(&expected.install_path)?;
    let allow_system_payload = is_allowed_system_folder_payload_segments(&segments);
    let (part_start, part_count, vol, mut vh, mut alloc_bytes, cat_bytes, item, df_resolved, rf_resolved) = {
        let mut reader = FileDiskReader::open(image)?;
        let (ps, pc) = locate_hfsplus_partition(&mut reader)?;
        let (mut vol, vh) = check_volume_writable_header(&mut reader, ps, pc)?;
        let item = find_hfsplus_file_folded(&mut vol, &mut reader, &expected.install_path)?
            .ok_or_else(|| {
                format!(
                    "target file {:?} is absent; refusing ambiguous removal",
                    expected.install_path
                )
            })?;
        if vol.finder_osx_system_cnid >= 2
            && item.parent_cnid == vol.finder_osx_system_cnid
            && vol.finder_osx_system_cnid != vol.finder_system_cnid
        {
            return Err("refusing removal inside OS X System Folder".into());
        }
        if vol.finder_system_cnid >= 2
            && item.parent_cnid == vol.finder_system_cnid
            && !allow_system_payload
        {
            return Err("refusing removal inside blessed System Folder".into());
        }
        // Mac OS refuses to delete a locked file, and so does this.
        if item.locked {
            return Err(format!(
                "target {:?} is locked. Unlock it in the Finder first (File > Get Info)",
                expected.install_path
            ));
        }
        // Mac OS Finder sets kHasBeenInited (0x0100) in fd_flags the first time a folder is displayed.
        // Permit only that 0->1 bit transition during removal while preserving files whose type,
        // creator, fork digests, or any other Finder flag bit changed after install.
        const K_HAS_BEEN_INITED: u16 = 0x0100;
        let fd_flags_match = item.fd_flags == expected.expected_fd_flags
            || item.fd_flags == (expected.expected_fd_flags | K_HAS_BEEN_INITED);
        if item.file_type != expected.expected_file_type
            || item.file_creator != expected.expected_file_creator
            || !fd_flags_match
        {
            return Err(format!(
                "target {:?} Finder metadata changed after install; preserving modified destination",
                expected.install_path
            ));
        }
        let df_fact = item
            .data_fork
            .as_ref()
            .ok_or_else(|| "target missing data fork".to_string())?;
        let rf_fact = item
            .resource_fork
            .as_ref()
            .ok_or_else(|| "target missing resource fork".to_string())?;
        let df_resolved = vol.resolve_fork(
            &mut reader,
            &Fork {
                logical_size: df_fact.size,
                total_blocks: df_fact.total_blocks,
                extents: df_fact.extents.clone(),
            },
            item.cnid,
            0,
        )?;
        let rf_resolved = vol.resolve_fork(
            &mut reader,
            &Fork {
                logical_size: rf_fact.size,
                total_blocks: rf_fact.total_blocks,
                extents: rf_fact.extents.clone(),
            },
            item.cnid,
            255,
        )?;
        let df_bytes = vol.read_fork(&mut reader, &df_resolved, "verify removal data fork")?;
        let rf_bytes = vol.read_fork(&mut reader, &rf_resolved, "verify removal resource fork")?;
        if sha256_hex(&df_bytes) != expected.expected_data_sha256
            || sha256_hex(&rf_bytes) != expected.expected_resource_sha256
        {
            return Err(format!(
                "target {:?} contents were modified after install; preserving modified destination",
                expected.install_path
            ));
        }
        let alloc_bytes = vol.read_fork(&mut reader, &vol.allocation, "allocation bitmap")?;
        let cat_bytes = vol.read_fork(&mut reader, &vol.catalog, "catalog")?;
        (ps, pc, vol, vh, alloc_bytes, cat_bytes, item, df_resolved, rf_resolved)
    };

    if !vol.extents.extents.is_empty() {
        // Ensure target had no extents overflow records (if resolved > 8 extents, refuse cleanly).
        if df_resolved.extents.len() > 8 || rf_resolved.extents.len() > 8 {
            return Err("removing files with extents overflow records is unsupported".into());
        }
    }

    let freed_data = free_blocks_in_bitmap(&mut alloc_bytes, vol.total_blocks, &df_resolved.extents)?;
    let freed_rsrc = free_blocks_in_bitmap(&mut alloc_bytes, vol.total_blocks, &rf_resolved.extents)?;
    let free_blocks = be32(&vh, 48)?
        .checked_add(freed_data)
        .and_then(|v| v.checked_add(freed_rsrc))
        .ok_or_else(|| "freeBlocks overflow".to_string())?;

    let mut btree = CatalogBTree::from_bytes(&cat_bytes)?;
    let file_key = CatalogKey {
        parent_id: item.parent_cnid,
        name_units: item.name.encode_utf16().collect(),
    };
    let thread_key = CatalogKey {
        parent_id: item.cnid,
        name_units: Vec::new(),
    };
    btree.delete_record(&file_key)?;
    btree.delete_record(&thread_key)?;
    btree.adjust_folder_valence(item.parent_cnid, -1)?;

    {
        let mut rw = open_rw_volume(image)?;
        write_fork_bytes(
            &mut rw,
            vol.base,
            vol.block_size,
            &vol.allocation,
            &alloc_bytes,
            None,
            btree.node_size,
        )?;
        let mut flat_cat = Vec::with_capacity(btree.nodes.len() * btree.node_size);
        for n in &btree.nodes {
            flat_cat.extend_from_slice(n);
        }
        write_fork_bytes(
            &mut rw,
            vol.base,
            vol.block_size,
            &vol.catalog,
            &flat_cat,
            Some(&btree.dirty_nodes),
            btree.node_size,
        )?;
        let file_count = be32(&vh, 32)?
            .checked_sub(1)
            .ok_or_else(|| "fileCount underflow".to_string())?;
        put_be32(&mut vh, 20, now_mac_time());
        put_be32(&mut vh, 32, file_count);
        put_be32(&mut vh, 48, free_blocks);
        sync_volume_headers(&mut rw, &vol, &vh)?;
        rw.sync_all().map_err(|e| e.to_string())?;
    }

    let mut verify_reader = FileDiskReader::open(image)?;
    let mut verify_vol = HfsPlusVolume::open(&mut verify_reader, part_start, part_count, true)?;
    if find_hfsplus_file_folded(&mut verify_vol, &mut verify_reader, &expected.install_path)?
        .is_some()
    {
        return Err("post-removal verification found file still present".into());
    }
    Ok(())
}


#[cfg(test)]
fn find_classic_resource(fork: &[u8], target_type: [u8; 4], target_id: i16) -> Result<Option<Vec<u8>>, String> {
    Ok(find_all_classic_resources(fork, target_type)?
        .into_iter()
        .find(|(rid, _)| *rid == target_id)
        .map(|(_, data)| data))
}

fn find_all_classic_resources(fork: &[u8], target_type: [u8; 4]) -> Result<Vec<(i16, Vec<u8>)>, String> {
    const MAX_MATCHING_RESOURCES: usize = 2048;
    if fork.len() < 16 {
        return Err("resource fork shorter than its header".into());
    }
    let doff = be32(fork, 0)? as usize;
    let moff = be32(fork, 4)? as usize;
    let dlen = be32(fork, 8)? as usize;
    let mlen = be32(fork, 12)? as usize;
    if doff.checked_add(dlen).is_none_or(|e| e > fork.len())
        || moff.checked_add(mlen).is_none_or(|e| e > fork.len())
        || mlen < 30
    {
        return Err("resource fork map or data exceeds bounds".into());
    }
    let rmap = &fork[moff..moff + mlen];
    let tl_off = be16(rmap, 24)? as usize;
    if tl_off + 2 > rmap.len() {
        return Err("resource map type list truncated".into());
    }
    let types = &rmap[tl_off..];
    let count = (be16(types, 0)? as usize).wrapping_add(1) & 0xFFFF;
    if 2 + 8 * count > types.len() {
        return Err("resource type list count exceeds map bounds".into());
    }
    let mut out = Vec::new();
    for k in 0..count {
        let off = 2 + 8 * k;
        if types[off..off + 4] != target_type {
            continue;
        }
        let n = be16(types, off + 4)? as usize;
        let ref_off = be16(types, off + 6)? as usize;
        if n.saturating_add(1) > MAX_MATCHING_RESOURCES {
            return Err("resource reference count exceeds safety bound".into());
        }
        for j in 0..=n {
            let roff = ref_off + 12 * j;
            if roff + 12 > types.len() {
                return Err("resource reference list truncated".into());
            }
            let rid = i16::from_be_bytes([types[roff], types[roff + 1]]);
            let attrs = be32(types, roff + 4)?;
            let at = doff + (attrs & 0x00FF_FFFF) as usize;
            if at + 4 > doff + dlen {
                return Err("resource data length exceeds data area".into());
            }
            let length = be32(fork, at)? as usize;
            if at.checked_add(4 + length).is_none_or(|e| e > doff + dlen) {
                return Err("resource data payload exceeds data area".into());
            }
            out.push((rid, fork[at + 4..at + 4 + length].to_vec()));
        }
    }
    Ok(out)
}

fn parse_coln_desktop_pattern_name(coln: &[u8]) -> Result<Option<String>, String> {
    if coln.len() < 12 {
        return Err("'coln' resource too short".into());
    }
    let version = be32(coln, 0)?;
    if version != 0x0001_0000 {
        return Err(format!("unexpected 'coln' version 0x{version:08x}"));
    }
    let count = be32(coln, 8)? as usize;
    // Empty Mac OS 9 Collection Manager 'coln' resources (observed in real 9.2.2
    // Mac OS Preferences) omit the trailing data-length word and are exactly 12 bytes.
    if count == 0 && coln.len() == 12 {
        return Ok(None);
    }
    if coln.len() < 16 {
        return Err("'coln' resource too short".into());
    }
    if count > 1024 {
        return Err("'coln' item count exceeds safety bound".into());
    }
    let end_off_pos = 12usize
        .checked_add(count.saturating_mul(16))
        .ok_or_else(|| "'coln' table overflow".to_string())?;
    let data_base = end_off_pos
        .checked_add(4)
        .ok_or_else(|| "'coln' header overflow".to_string())?;
    if data_base > coln.len() {
        return Err("'coln' header exceeds resource bounds".into());
    }
    let total_data_len = be32(coln, end_off_pos)? as usize;
    if data_base
        .checked_add(total_data_len)
        .is_none_or(|e| e > coln.len())
    {
        return Err("'coln' data section exceeds resource bounds".into());
    }
    for i in 0..count {
        let entry_off = 12 + i * 16;
        if &coln[entry_off..entry_off + 4] != b"dtpn" {
            continue;
        }
        let item_off = be32(coln, entry_off + 12)? as usize;
        if item_off < 4 {
            return Err("'dtpn' offset precedes length prefix".into());
        }
        let abs_data = data_base + item_off;
        if abs_data > coln.len() {
            return Err("'dtpn' offset exceeds bounds".into());
        }
        let item_len = be32(coln, abs_data - 4)? as usize;
        if item_len == 0
            || abs_data
                .checked_add(item_len)
                .is_none_or(|e| e > data_base + total_data_len)
        {
            return Err("'dtpn' payload exceeds bounds".into());
        }
        let payload = &coln[abs_data..abs_data + item_len];
        let pstr_len = payload[0] as usize;
        if 1 + pstr_len > payload.len() {
            return Err("'dtpn' Pascal string exceeds item length".into());
        }
        return Ok(Some(mac_roman::decode(&payload[1..1 + pstr_len])));
    }
    Ok(None)
}

fn build_classic_resource_fork(entries: &[([u8; 4], i16, Vec<u8>)]) -> Result<Vec<u8>, String> {
    if entries.is_empty() {
        return Err("classic resource fork requires at least one entry".into());
    }
    let mut data_sec = Vec::new();
    let mut grouped: std::collections::BTreeMap<[u8; 4], Vec<(i16, u32)>> =
        std::collections::BTreeMap::new();
    for (rtype, rid, payload) in entries {
        let off_in_data = data_sec.len();
        if off_in_data > 0x00FF_FFFF {
            return Err("classic resource fork data section exceeds 24-bit offset limit".into());
        }
        let len_u32 = u32::try_from(payload.len())
            .map_err(|_| "classic resource entry exceeds u32 size".to_string())?;
        data_sec.extend_from_slice(&len_u32.to_be_bytes());
        data_sec.extend_from_slice(payload);
        grouped.entry(*rtype).or_default().push((*rid, off_in_data as u32));
    }

    let type_count_minus_1 = u16::try_from(grouped.len().saturating_sub(1))
        .map_err(|_| "classic resource type count overflow".to_string())?;
    let type_header_bytes = 2 + grouped.len() * 8;
    let mut type_list = Vec::with_capacity(type_header_bytes);
    type_list.extend_from_slice(&type_count_minus_1.to_be_bytes());
    let mut ref_lists = Vec::new();

    for (rtype, refs) in &grouped {
        let ref_count_minus_1 = u16::try_from(refs.len().saturating_sub(1))
            .map_err(|_| "classic resource ref count overflow".to_string())?;
        let ref_off = u16::try_from(type_header_bytes + ref_lists.len())
            .map_err(|_| "classic resource ref offset overflow".to_string())?;
        type_list.extend_from_slice(rtype);
        type_list.extend_from_slice(&ref_count_minus_1.to_be_bytes());
        type_list.extend_from_slice(&ref_off.to_be_bytes());

        for &(rid, off_in_data) in refs {
            ref_lists.extend_from_slice(&rid.to_be_bytes());
            ref_lists.extend_from_slice(&(-1i16).to_be_bytes());
            let off_bytes = off_in_data.to_be_bytes();
            ref_lists.push(0);
            ref_lists.extend_from_slice(&off_bytes[1..4]);
            ref_lists.extend_from_slice(&0u32.to_be_bytes());
        }
    }
    type_list.extend_from_slice(&ref_lists);

    let type_list_offset = 28u16;
    let name_list_offset = u16::try_from(28 + type_list.len())
        .map_err(|_| "classic resource name list offset overflow".to_string())?;
    let mut map_sec = vec![0u8; 28];
    map_sec[24..26].copy_from_slice(&type_list_offset.to_be_bytes());
    map_sec[26..28].copy_from_slice(&name_list_offset.to_be_bytes());
    map_sec.extend_from_slice(&type_list);

    let data_offset = 256u32;
    let map_offset = data_offset
        .checked_add(u32::try_from(data_sec.len()).map_err(|_| "resource fork overflow".to_string())?)
        .ok_or_else(|| "resource fork map offset overflow".to_string())?;
    let data_len = data_sec.len() as u32;
    let map_len = u32::try_from(map_sec.len())
        .map_err(|_| "classic resource map exceeds u32 size".to_string())?;

    let mut fork = vec![0u8; 256 + data_sec.len() + map_sec.len()];
    put_be32(&mut fork, 0, data_offset);
    put_be32(&mut fork, 4, map_offset);
    put_be32(&mut fork, 8, data_len);
    put_be32(&mut fork, 12, map_len);
    fork[256..256 + data_sec.len()].copy_from_slice(&data_sec);
    fork[256 + data_sec.len()..].copy_from_slice(&map_sec);
    Ok(fork)
}

fn push_alias_tag(buf: &mut Vec<u8>, tag: i16, payload: &[u8]) -> Result<(), String> {
    let tlen = u16::try_from(payload.len())
        .map_err(|_| "alias extra tag exceeds u16 length".to_string())?;
    buf.extend_from_slice(&tag.to_be_bytes());
    buf.extend_from_slice(&tlen.to_be_bytes());
    buf.extend_from_slice(payload);
    if payload.len() % 2 == 1 {
        buf.push(0);
    }
    Ok(())
}

#[allow(clippy::too_many_arguments)]
fn build_clean_room_wallpaper_alias(
    vol_name: &str,
    vol_create_date: u32,
    sys_name: &str,
    sys_cnid: u32,
    appearance_name: &str,
    appearance_cnid: u32,
    dp_name: &str,
    dp_cnid: u32,
    pic_name: &str,
    pic_cnid: u32,
) -> Result<Vec<u8>, String> {
    let vol_mr = mac_roman::encode_strict(vol_name)?;
    if vol_mr.is_empty() || vol_mr.len() > 27 {
        return Err("volume name length invalid for Classic Mac OS Alias Record".into());
    }
    let pic_mr = mac_roman::encode_strict(pic_name)?;
    if pic_mr.is_empty() || pic_mr.len() > 63 {
        return Err("picture name length invalid for Classic Mac OS Alias Record".into());
    }
    let dp_mr = mac_roman::encode_strict(dp_name)?;
    let colon_path = format!("{vol_name}:{sys_name}:{appearance_name}:{dp_name}:{pic_name}");
    let colon_mr = mac_roman::encode_strict(&colon_path)?;

    let mut alis = vec![0u8; 150];
    put_be16(&mut alis, 6, 2); // version = 2
    put_be16(&mut alis, 8, 0); // aliasKind = file (0)
    alis[0x0a] = vol_mr.len() as u8;
    alis[0x0b..0x0b + vol_mr.len()].copy_from_slice(&vol_mr);
    put_be32(&mut alis, 0x26, vol_create_date);
    put_be16(&mut alis, 0x2a, 0x4244); // HFS/HFS+ 'BD' volSig
    put_be16(&mut alis, 0x2c, 0);
    put_be32(&mut alis, 0x2e, dp_cnid);
    alis[0x32] = pic_mr.len() as u8;
    alis[0x33..0x33 + pic_mr.len()].copy_from_slice(&pic_mr);
    put_be32(&mut alis, 0x72, pic_cnid);
    put_be32(&mut alis, 0x76, 0); // fileCreateDate
    alis[0x7a..0x7e].copy_from_slice(b"JPEG");
    alis[0x7e..0x82].copy_from_slice(b"apcp");
    alis[0x82..0x84].copy_from_slice(&(-1i16).to_be_bytes());
    alis[0x84..0x86].copy_from_slice(&(-1i16).to_be_bytes());

    push_alias_tag(&mut alis, 0, &dp_mr)?;
    let mut ancestors = Vec::with_capacity(12);
    ancestors.extend_from_slice(&dp_cnid.to_be_bytes());
    ancestors.extend_from_slice(&appearance_cnid.to_be_bytes());
    ancestors.extend_from_slice(&sys_cnid.to_be_bytes());
    push_alias_tag(&mut alis, 1, &ancestors)?;
    push_alias_tag(&mut alis, 2, &colon_mr)?;
    push_alias_tag(&mut alis, -1, &[])?;

    let total_len = u16::try_from(alis.len())
        .map_err(|_| "Alias Record exceeds u16 length".to_string())?;
    put_be16(&mut alis, 4, total_len);
    Ok(alis)
}

fn build_clean_room_dkp_resource(pic_name: &str) -> Result<Vec<u8>, String> {
    let pic_mr = mac_roman::encode_strict(pic_name)?;
    if pic_mr.is_empty() || pic_mr.len() > 63 {
        return Err("picture name length invalid for Appearance desktop picture pref".into());
    }
    let mut dkp = vec![0u8; 380];
    put_be32(&mut dkp, 0x00, 1); // version = 1
    put_be32(&mut dkp, 0x04, 372); // 0x174
    put_be32(&mut dkp, 0x08, 128); // 'alis' ID 128
    dkp[0x0c..0x10].copy_from_slice(b"JPEG");
    put_be32(&mut dkp, 0x10, 0); // main monitor
    put_be32(&mut dkp, 0x14, 1); // 1 = Tile on Screen
    put_be32(&mut dkp, 0x18, 1); // enabled
    put_be32(&mut dkp, 0x1c, 0x0100); // 256
    dkp[0x30..0x34].copy_from_slice(&[0x03, 0x00, 0x04, 0x00]);
    dkp[0x34..0x38].copy_from_slice(b"JPEG");
    dkp[0x38] = pic_mr.len() as u8;
    dkp[0x39..0x39 + pic_mr.len()].copy_from_slice(&pic_mr);
    Ok(dkp)
}

/// Apply the OS 9.3 Beta 1 default desktop wallpaper (`/System Folder/Preferences/Desktop Pictures Prefs`)
/// on a stopped, non-journaled HFS+ system disk **only if** the user's Mac OS 9 desktop background
/// appears untouched (still on stock `Mac OS Default` pattern with no Appearance/Desktop Pictures
/// customization files present). Fails closed by returning `Ok(false)` whenever any customization or
/// ambiguity is detected so existing user desktop preferences are never overwritten.
pub fn apply_default_desktop_wallpaper_if_untouched(
    image: &Path,
    picture_install_path: &str,
) -> Result<bool, String> {
    if mac_roman::hfsplus_fold_name(picture_install_path)
        != "/system folder/appearance/desktop pictures/sheepstation 9.3"
    {
        return Err(format!(
            "Refusing default wallpaper target path {picture_install_path:?}."
        ));
    }

    let (part_start, part_count, vol, vh, alloc_bytes, cat_bytes, items, mac_os_prefs_rsrc) = {
        let mut reader = FileDiskReader::open(image)?;
        let (ps, pc) = locate_hfsplus_partition(&mut reader)?;
        let (mut vol, vh) = check_volume_writable_header(&mut reader, ps, pc)?;
        let items = vol.catalog_inventory(&mut reader)?;

        let sys_item = if vol.finder_system_cnid >= 2 {
            items
                .iter()
                .find(|i| i.is_folder && i.cnid == vol.finder_system_cnid)
        } else {
            items.iter().find(|i| {
                i.is_folder
                    && i.parent_cnid == 2
                    && mac_roman::hfsplus_fold_name(&i.name) == "system folder"
            })
        };
        let Some(sys_item) = sys_item else {
            return Ok(false);
        };
        if vol.finder_osx_system_cnid >= 2
            && sys_item.cnid == vol.finder_osx_system_cnid
            && vol.finder_osx_system_cnid != vol.finder_system_cnid
        {
            return Err("refusing to modify OS X System Folder".into());
        }

        let Some(prefs_item) = items.iter().find(|i| {
            i.is_folder
                && i.parent_cnid == sys_item.cnid
                && mac_roman::hfsplus_fold_name(&i.name) == "preferences"
        }) else {
            return Ok(false);
        };

        let mut mac_os_prefs_item = None;
        for item in items.iter().filter(|i| i.parent_cnid == prefs_item.cnid) {
            let folded = mac_roman::hfsplus_fold_name(&item.name);
            if matches!(
                folded.as_str(),
                "desktop pictures prefs"
                    | "appearance preferences"
                    | "appearance prefs"
                    | "custom desktop patterns"
            ) {
                return Ok(false);
            }
            if folded == "mac os preferences" {
                mac_os_prefs_item = Some(item);
            }
        }

        let mac_os_prefs_rsrc = if let Some(mop) = mac_os_prefs_item {
            if mop.is_folder {
                return Ok(false);
            }
            let Some(rf_fact) = mop.resource_fork.as_ref() else {
                return Ok(false);
            };
            if rf_fact.size == 0 || rf_fact.size > 4 * 1024 * 1024 {
                return Ok(false);
            }
            let rf_resolved = match vol.resolve_fork(
                &mut reader,
                &Fork {
                    logical_size: rf_fact.size,
                    total_blocks: rf_fact.total_blocks,
                    extents: rf_fact.extents.clone(),
                },
                mop.cnid,
                255,
            ) {
                Ok(r) => r,
                Err(_) => return Ok(false),
            };
            match vol.read_fork(&mut reader, &rf_resolved, "Mac OS Preferences resource fork") {
                Ok(bytes) => Some(bytes),
                Err(_) => return Ok(false),
            }
        } else {
            None
        };

        let alloc_bytes = vol.read_fork(&mut reader, &vol.allocation, "allocation bitmap")?;
        let cat_bytes = vol.read_fork(&mut reader, &vol.catalog, "catalog")?;
        (ps, pc, vol, vh, alloc_bytes, cat_bytes, items, mac_os_prefs_rsrc)
    };

    // Mac OS 9 assigns a dynamic UniqueID to the 'coln' collection containing 'dtpn'
    // (e.g., 27733 on the reference image vs 5631 on a fresh 9.2.2 install), so scan
    // every 'coln' resource and require exactly one 'dtpn' matching "Mac OS Default".
    if let Some(rsrc_bytes) = mac_os_prefs_rsrc {
        let Ok(colns) = find_all_classic_resources(&rsrc_bytes, *b"coln") else {
            return Ok(false);
        };
        let mut dtpn_names = Vec::new();
        for (_rid, coln) in &colns {
            match parse_coln_desktop_pattern_name(coln) {
                Ok(Some(name)) => dtpn_names.push(name),
                Ok(None) => {}
                Err(_) => return Ok(false),
            }
        }
        match dtpn_names.as_slice() {
            [name] if name == "Mac OS Default" => {}
            _ => return Ok(false),
        }
    }

    let Some(root_item) = items
        .iter()
        .find(|i| i.is_folder && i.parent_cnid == 1 && i.cnid == 2)
    else {
        return Ok(false);
    };
    let sys_item = if vol.finder_system_cnid >= 2 {
        items
            .iter()
            .find(|i| i.is_folder && i.cnid == vol.finder_system_cnid)
    } else {
        items.iter().find(|i| {
            i.is_folder
                && i.parent_cnid == 2
                && mac_roman::hfsplus_fold_name(&i.name) == "system folder"
        })
    };
    let Some(sys_item) = sys_item else {
        return Ok(false);
    };
    let Some(prefs_item) = items.iter().find(|i| {
        i.is_folder
            && i.parent_cnid == sys_item.cnid
            && mac_roman::hfsplus_fold_name(&i.name) == "preferences"
    }) else {
        return Ok(false);
    };
    let Some(appearance_item) = items.iter().find(|i| {
        i.is_folder
            && i.parent_cnid == sys_item.cnid
            && mac_roman::hfsplus_fold_name(&i.name) == "appearance"
    }) else {
        return Ok(false);
    };
    let Some(dp_item) = items.iter().find(|i| {
        i.is_folder
            && i.parent_cnid == appearance_item.cnid
            && mac_roman::hfsplus_fold_name(&i.name) == "desktop pictures"
    }) else {
        return Ok(false);
    };
    let Some(pic_item) = items.iter().find(|i| {
        !i.is_folder
            && i.parent_cnid == dp_item.cnid
            && mac_roman::hfsplus_fold_name(&i.name) == "sheepstation 9.3"
    }) else {
        return Ok(false);
    };

    let vol_create_date = be32(&vh, 16)?;
    let Ok(alis) = build_clean_room_wallpaper_alias(
        &root_item.name,
        vol_create_date,
        &sys_item.name,
        sys_item.cnid,
        &appearance_item.name,
        appearance_item.cnid,
        &dp_item.name,
        dp_item.cnid,
        &pic_item.name,
        pic_item.cnid,
    ) else {
        return Ok(false);
    };
    let Ok(dkp) = build_clean_room_dkp_resource(&pic_item.name) else {
        return Ok(false);
    };
    let rsrc_fork = build_classic_resource_fork(&[
        (*b"alis", 128, alis),
        ([0x64, 0x6b, 0x70, 0xc5], 0, dkp),
    ])?;

    let canonical_path = format!("/{}/{}/Desktop Pictures Prefs", sys_item.name, prefs_item.name);
    install_file_in_parent(
        image,
        part_start,
        part_count,
        vol,
        vh,
        alloc_bytes,
        cat_bytes,
        &items,
        prefs_item.cnid,
        "Desktop Pictures Prefs",
        &canonical_path,
        &HfsPlusFileSpec {
            install_path: "/System Folder/Preferences/Desktop Pictures Prefs",
            data_fork: &[],
            resource_fork: &rsrc_fork,
            file_type: *b"PREF",
            file_creator: *b"dkpx",
            fd_flags: 0,
        },
    )?;
    Ok(true)
}

#[cfg(any(test, feature = "test-support"))]
pub mod test_support {
    use super::*;

    fn build_node(node_size: usize, flink: u32, blink: u32, kind: i8, height: u8, recs: &[Vec<u8>]) -> Vec<u8> {
        let mut node = vec![0u8; node_size];
        put_be32(&mut node, 0, flink);
        put_be32(&mut node, 4, blink);
        node[8] = kind as u8;
        node[9] = height;
        put_be16(&mut node, 10, recs.len() as u16);
        let mut pos = 14usize;
        let mut offs = vec![pos];
        for r in recs {
            node[pos..pos + r.len()].copy_from_slice(r);
            pos += r.len();
            offs.push(pos);
        }
        for (i, o) in offs.into_iter().enumerate() {
            put_be16(&mut node, node_size - 2 * (i + 1), o as u16);
        }
        node
    }

    pub fn cat_folder_rec(cnid: u32, parent: u32, name: &str, valence: u32) -> Vec<u8> {
        let u16b = mac_roman::encode_utf16be(name);
        let klen = 6 + u16b.len();
        let pad = klen & 1;
        let mut r = vec![0u8; 2 + klen + pad + 88];
        put_be16(&mut r, 0, klen as u16);
        put_be32(&mut r, 2, parent);
        put_be16(&mut r, 6, name.encode_utf16().count() as u16);
        r[8..8 + u16b.len()].copy_from_slice(&u16b);
        let v = 2 + klen + pad;
        put_be16(&mut r, v, 1);
        put_be32(&mut r, v + 4, valence);
        put_be32(&mut r, v + 8, cnid);
        r
    }

    /// Build a clean, unmounted synthetic APM + HFS-wrapped HFS+ volume image with a root,
    /// `Applications (Mac OS 9)`, and `System Folder` (CNID 10), sized to `total_blocks`
    /// 4 KiB allocation blocks.
    pub fn write_synthetic_hfsplus_system_image_sized(path: &Path, total_blocks: u32) {
        let bs = 4096usize; // 8 sectors per allocation block
        let apm_sectors = 64u64;
        let total_blocks = total_blocks.max(256);
        let part_sectors = (total_blocks as u64) * 8;
        let total_sectors = apm_sectors + part_sectors;
        let mut img = vec![0u8; total_sectors as usize * SECTOR as usize];

        // DDM + APM
        put_be16(&mut img, 0, apm::DDM_SIG);
        put_be16(&mut img, 2, SECTOR as u16);
        put_be32(&mut img, 4, total_sectors as u32);
        apm::set_pm_entry(&mut img, 1, 2, 1, 2, b"Apple", "Apple_partition_map", 0x3F, 0, None);
        apm::set_pm_entry(
            &mut img,
            2,
            2,
            apm_sectors as u32,
            part_sectors as u32,
            b"MacHD",
            "Apple_HFS",
            apm::STATUS_WRITABLE,
            0,
            None,
        );

        let base = apm_sectors as usize * SECTOR as usize;
        // HFS+ VolumeHeader at base + 1024
        let vh = base + 1024;
        put_be16(&mut img, vh, HFSPLUS_SIG);
        put_be16(&mut img, vh + 2, HFSPLUS_VERSION);
        put_be32(&mut img, vh + 4, HFSPLUS_ATTR_UNMOUNTED);
        put_be32(&mut img, vh + 32, 0); // fileCount
        put_be32(&mut img, vh + 36, 5); // folderCount (excluding root)
        put_be32(&mut img, vh + 40, bs as u32);
        put_be32(&mut img, vh + 44, total_blocks);
        // Reserve blocks 0..16 for system/allocation/extents/catalog
        put_be32(&mut img, vh + 48, total_blocks - 16); // freeBlocks
        put_be32(&mut img, vh + 52, 16); // nextAllocation
        put_be32(&mut img, vh + 64, 100); // nextCatalogID
        put_be32(&mut img, vh + 80, 10); // finderInfo[0] = blessed System Folder CNID

        // Allocation fork @ block 1 (1 block = 4096 bytes)
        put_be64(&mut img, vh + 112, bs as u64);
        put_be32(&mut img, vh + 112 + 12, 1);
        put_be32(&mut img, vh + 112 + 16, 1);
        put_be32(&mut img, vh + 112 + 20, 1);
        // Mark blocks 0..16 used (0xFF, 0xFF)
        img[base + bs] = 0xFF;
        img[base + bs + 1] = 0xFF;

        // Extents fork @ block 2 (1 block, 1 empty header node of 512 bytes)
        put_be64(&mut img, vh + 192, 512);
        put_be32(&mut img, vh + 192 + 12, 1);
        put_be32(&mut img, vh + 192 + 16, 2);
        put_be32(&mut img, vh + 192 + 20, 1);
        let mut ext_hdr = vec![0u8; 106];
        put_be16(&mut ext_hdr, 18, 512);
        put_be32(&mut ext_hdr, 22, 1);
        put_be32(&mut ext_hdr, 26, 0);
        let mut ext_map = vec![0u8; 512 - 256];
        ext_map[0] = 0x80;
        let ext_n0 = build_node(512, 0, 0, BT_NODE_HEADER, 0, &[ext_hdr, vec![0u8; 128], ext_map]);
        img[base + 2 * bs..base + 2 * bs + 512].copy_from_slice(&ext_n0);

        // Catalog fork @ block 4 (8 blocks = 32768 bytes = 16 nodes of 2048 bytes? Use node_size=1024 -> 32 nodes)
        let cat_node_size = 1024usize;
        let cat_blocks = 8u32;
        let total_cat_nodes = (cat_blocks as usize * bs / cat_node_size) as u32; // 32 nodes
        put_be64(&mut img, vh + 272, cat_blocks as u64 * bs as u64);
        put_be32(&mut img, vh + 272 + 12, cat_blocks);
        put_be32(&mut img, vh + 272 + 16, 4);
        put_be32(&mut img, vh + 272 + 20, cat_blocks);

        let mut cat_hdr = vec![0u8; 106];
        put_be16(&mut cat_hdr, 0, 1); // treeDepth
        put_be32(&mut cat_hdr, 2, 1); // rootNode
        put_be32(&mut cat_hdr, 6, 6); // leafRecords
        put_be32(&mut cat_hdr, 10, 1); // firstLeafNode
        put_be32(&mut cat_hdr, 14, 1); // lastLeafNode
        put_be16(&mut cat_hdr, 18, cat_node_size as u16);
        put_be16(&mut cat_hdr, 20, 516);
        put_be32(&mut cat_hdr, 22, total_cat_nodes);
        put_be32(&mut cat_hdr, 26, total_cat_nodes - 2);
        put_be32(&mut cat_hdr, 38, 6); // kBTBigKeysMask | kBTVariableIndexKeysMask

        let mut cat_map = vec![0u8; cat_node_size - 256];
        cat_map[0] = 0xC0; // node 0 & node 1 allocated
        let cat_n0 = build_node(
            cat_node_size,
            0,
            0,
            BT_NODE_HEADER,
            0,
            &[cat_hdr, vec![0u8; 128], cat_map],
        );

        let r_root = cat_folder_rec(2, 1, "MacHD", 2);
        let r_sys = cat_folder_rec(10, 2, "System Folder", 3);
        let r_appearance = cat_folder_rec(11, 10, "Appearance", 1);
        let r_ami = cat_folder_rec(14, 10, "Apple Menu Items", 0);
        let r_prefs = cat_folder_rec(12, 10, "Preferences", 0);
        let r_dp = cat_folder_rec(13, 11, "Desktop Pictures", 0);
        let r_apps = cat_folder_rec(20, 2, "Applications (Mac OS 9)", 0);
        // Sorted by (parent, folded_name):
        // (1, "MacHD"), (2, "Applications (Mac OS 9)"), (2, "System Folder"),
        // (10, "Appearance"), (10, "Apple Menu Items"), (10, "Preferences"),
        // (11, "Desktop Pictures")
        let cat_n1 = build_node(
            cat_node_size,
            0,
            0,
            BT_NODE_LEAF,
            1,
            &[r_root, r_apps, r_sys, r_appearance, r_ami, r_prefs, r_dp],
        );

        let cat_base = base + 4 * bs;
        img[cat_base..cat_base + cat_node_size].copy_from_slice(&cat_n0);
        img[cat_base + cat_node_size..cat_base + 2 * cat_node_size].copy_from_slice(&cat_n1);

        // Mirror VH to altVH at volume_end - 1024 per TN1150.
        let alt_vh = img.len() - 1024;
        let vh_copy = img[vh..vh + 512].to_vec();
        img[alt_vh..alt_vh + 512].copy_from_slice(&vh_copy);

        std::fs::write(path, img).unwrap();
    }

    pub fn write_synthetic_hfsplus_system_image(path: &Path) {
        write_synthetic_hfsplus_system_image_sized(path, 256);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn install_and_remove_preserves_user_files_and_triggers_btree_splits() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-rw");
        let img = dir.path().join("sys.dsk");
        test_support::write_synthetic_hfsplus_system_image(&img);

        // Install a user file first that must remain untouched when package is removed.
        let user_spec = HfsPlusFileSpec {
            install_path: "/Applications (Mac OS 9)/UserNotes",
            data_fork: b"User notes kept safe",
            resource_fork: b"",
            file_type: *b"TEXT",
            file_creator: *b"ttxt",
            fd_flags: 0x0000,
        };
        install_file(&img, &user_spec).unwrap();

        // Install 12 files (enough to force B-tree leaf + index node splits with 1024B nodes!).
        for idx in 0..12 {
            let path = format!("/Applications (Mac OS 9)/PkgApp_{idx:02}");
            let data = format!("data-payload-{idx:02}-{}", "x".repeat(512));
            let rsrc = format!("rsrc-payload-{idx:02}-{}", "y".repeat(64));
            let spec = HfsPlusFileSpec {
                install_path: &path,
                data_fork: data.as_bytes(),
                resource_fork: rsrc.as_bytes(),
                file_type: *b"APPL",
                file_creator: *b"Sct1",
                fd_flags: 0x0100,
            };
            install_file(&img, &spec).unwrap();
        }

        // Protected System paths and collisions must fail closed.
        assert!(install_file(
            &img,
            &HfsPlusFileSpec {
                install_path: "/System Folder/EvilInit",
                data_fork: b"x",
                resource_fork: b"",
                file_type: *b"INIT",
                file_creator: *b"evil",
                fd_flags: 0,
            }
        )
        .is_err());
        assert!(install_file(
            &img,
            &HfsPlusFileSpec {
                install_path: "/Applications (Mac OS 9)/PkgApp_00",
                data_fork: b"dup",
                resource_fork: b"",
                file_type: *b"APPL",
                file_creator: *b"Sct1",
                fd_flags: 0,
            }
        )
        .is_err());

        // Modified target (fork bytes or non-kHasBeenInited Finder flag bit) must refuse removal.
        let data0 = format!("data-payload-00-{}", "x".repeat(512));
        let rsrc0 = format!("rsrc-payload-00-{}", "y".repeat(64));
        assert!(remove_file(
            &img,
            &HfsPlusExpectedRemoval {
                install_path: "/Applications (Mac OS 9)/PkgApp_00".into(),
                expected_data_sha256: sha256_hex(b"wrong-data"),
                expected_resource_sha256: sha256_hex(rsrc0.as_bytes()),
                expected_file_type: *b"APPL",
                expected_file_creator: *b"Sct1",
                expected_fd_flags: 0x0100,
            }
        )
        .is_err());
        assert!(remove_file(
            &img,
            &HfsPlusExpectedRemoval {
                install_path: "/Applications (Mac OS 9)/PkgApp_00".into(),
                expected_data_sha256: sha256_hex(data0.as_bytes()),
                expected_resource_sha256: sha256_hex(rsrc0.as_bytes()),
                expected_file_type: *b"APPL",
                expected_file_creator: *b"Sct1",
                expected_fd_flags: 0x0400,
            }
        )
        .is_err());
        // If expected fd_flags was 0x0000 and Mac OS Finder set kHasBeenInited (0x0100), removal
        // must still succeed when forks, type, creator, and all other bits match.
        remove_file(
            &img,
            &HfsPlusExpectedRemoval {
                install_path: "/Applications (Mac OS 9)/PkgApp_00".into(),
                expected_data_sha256: sha256_hex(data0.as_bytes()),
                expected_resource_sha256: sha256_hex(rsrc0.as_bytes()),
                expected_file_type: *b"APPL",
                expected_file_creator: *b"Sct1",
                expected_fd_flags: 0x0000,
            },
        )
        .unwrap();

        // Remove the remaining 11 package files cleanly.
        for idx in 1..12 {
            let path = format!("/Applications (Mac OS 9)/PkgApp_{idx:02}");
            let data = format!("data-payload-{idx:02}-{}", "x".repeat(512));
            let rsrc = format!("rsrc-payload-{idx:02}-{}", "y".repeat(64));
            remove_file(
                &img,
                &HfsPlusExpectedRemoval {
                    install_path: path,
                    expected_data_sha256: sha256_hex(data.as_bytes()),
                    expected_resource_sha256: sha256_hex(rsrc.as_bytes()),
                    expected_file_type: *b"APPL",
                    expected_file_creator: *b"Sct1",
                    expected_fd_flags: 0x0100,
                },
            )
            .unwrap();
        }

        // User file must remain byte-identical.
        let mut reader = FileDiskReader::open(&img).unwrap();
        let mut vol = HfsPlusVolume::open(&mut reader, 64, 256 * 8, true).unwrap();
        let user_item = vol
            .find_file_by_path(&mut reader, "/Applications (Mac OS 9)/UserNotes")
            .unwrap()
            .unwrap();
        let df = user_item.data_fork.unwrap();
        let read_user = vol
            .read_fork_fact(&mut reader, user_item.cnid, 0, &df, "user")
            .unwrap();
        assert_eq!(read_user, b"User notes kept safe");

        // Primary VH and alternate VH must stay identical after install + removal.
        let raw_img = std::fs::read(&img).unwrap();
        let vh_off = 64 * SECTOR as usize + 1024;
        let alt_off = raw_img.len() - 1024;
        assert_eq!(
            &raw_img[vh_off..vh_off + 512],
            &raw_img[alt_off..alt_off + 512],
            "altVH must stay synchronized with primary VH"
        );
    }

    #[test]
    fn ensure_folder_creates_nested_folders_and_refuses_protected_or_file_paths() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-folder");
        let img = dir.path().join("sys.dsk");
        test_support::write_synthetic_hfsplus_system_image(&img);

        let cnid1 = ensure_folder(&img, "/Applications (Mac OS 9)/BatchInput").unwrap();
        let cnid2 = ensure_folder(&img, "/Applications (Mac OS 9)/BatchInput").unwrap();
        assert_eq!(cnid1, cnid2);

        ensure_folder(&img, "/Applications (Mac OS 9)/BatchOutput/Sub").unwrap();
        install_file(
            &img,
            &HfsPlusFileSpec {
                install_path: "/Applications (Mac OS 9)/BatchInput/sample.bmp",
                data_fork: b"BMtest",
                resource_fork: b"",
                file_type: *b"BMP ",
                file_creator: *b"SbI1",
                fd_flags: 0,
            },
        )
        .unwrap();

        // Refuses protected paths and colliding file paths.
        assert!(ensure_folder(&img, "/System Folder/BadSub").is_err());
        assert!(ensure_folder(&img, "/Applications (Mac OS 9)/BatchInput/sample.bmp").is_err());

        let mut reader = FileDiskReader::open(&img).unwrap();
        let mut vol = HfsPlusVolume::open(&mut reader, 64, 256 * 8, true).unwrap();
        let item = vol
            .find_file_by_path(&mut reader, "/Applications (Mac OS 9)/BatchInput/sample.bmp")
            .unwrap()
            .unwrap();
        assert_eq!(item.parent_cnid, cnid1);
    }

    #[test]
    fn startup_screen_allowlist_permits_only_startup_screen_and_handles_folded_lookup() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-startupscreen");
        let img = dir.path().join("sys.dsk");
        test_support::write_synthetic_hfsplus_system_image(&img);

        // Protected System Folder paths and malformed StartupScreen paths remain refused.
        for bad in [
            "/System Folder/System",
            "/System Folder/Finder",
            "/System Folder/EvilInit",
            "/System Folder/Extensions/SomeInit",
            "/Mac OS ROM",
            "/System Folder/StartupScreen/",
            "/System Folder/../System Folder/StartupScreen",
            "/System Folder/StartupScreen/sub",
            "/System/Library/CoreServices/StartupScreen",
        ] {
            assert!(validate_install_target_path(bad).is_err(), "{bad} must fail");
            assert!(
                install_file(
                    &img,
                    &HfsPlusFileSpec {
                        install_path: bad,
                        data_fork: b"x",
                        resource_fork: b"",
                        file_type: *b"INIT",
                        file_creator: *b"evil",
                        fd_flags: 0,
                    },
                )
                .is_err(),
                "{bad} install must fail"
            );
            assert!(ensure_folder(&img, bad).is_err(), "{bad} ensure_folder must fail");
        }

        // ensure_folder still refuses System Folder unconditionally, including StartupScreen.
        assert!(ensure_folder(&img, "/System Folder").is_err());
        assert!(ensure_folder(&img, "/System Folder/StartupScreen").is_err());
        assert!(ensure_folder(&img, "/System Folder/Sub").is_err());

        // Rename System Folder -> "System folder" (mixed case) in a fresh synthetic catalog
        // to prove folded HFS+ lookup works for install_file and remove_file.
        let mixed_img = dir.path().join("sys-mixed.dsk");
        let bs = 4096usize;
        let apm_sectors = 64u64;
        let total_blocks = 256u32;
        let mut raw = vec![0u8; (apm_sectors as usize + total_blocks as usize * 8) * SECTOR as usize];
        put_be16(&mut raw, 0, apm::DDM_SIG);
        put_be16(&mut raw, 2, SECTOR as u16);
        put_be32(&mut raw, 4, apm_sectors as u32 + total_blocks * 8);
        apm::set_pm_entry(&mut raw, 1, 2, 1, 2, b"Apple", "Apple_partition_map", 0x3F, 0, None);
        apm::set_pm_entry(
            &mut raw,
            2,
            2,
            apm_sectors as u32,
            total_blocks * 8,
            b"MacHD",
            "Apple_HFS",
            apm::STATUS_WRITABLE,
            0,
            None,
        );
        let base = apm_sectors as usize * SECTOR as usize;
        let vh = base + 1024;
        put_be16(&mut raw, vh, HFSPLUS_SIG);
        put_be16(&mut raw, vh + 2, HFSPLUS_VERSION);
        put_be32(&mut raw, vh + 4, HFSPLUS_ATTR_UNMOUNTED);
        put_be32(&mut raw, vh + 36, 1);
        put_be32(&mut raw, vh + 40, bs as u32);
        put_be32(&mut raw, vh + 44, total_blocks);
        put_be32(&mut raw, vh + 48, total_blocks - 16);
        put_be32(&mut raw, vh + 52, 16);
        put_be32(&mut raw, vh + 64, 100);
        put_be32(&mut raw, vh + 80, 10); // finder_system_cnid = 10
        put_be64(&mut raw, vh + 112, bs as u64);
        put_be32(&mut raw, vh + 112 + 12, 1);
        put_be32(&mut raw, vh + 112 + 16, 1);
        put_be32(&mut raw, vh + 112 + 20, 1);
        raw[base + bs] = 0xFF;
        raw[base + bs + 1] = 0xFF;
        put_be64(&mut raw, vh + 192, 512);
        put_be32(&mut raw, vh + 192 + 12, 1);
        put_be32(&mut raw, vh + 192 + 16, 2);
        put_be32(&mut raw, vh + 192 + 20, 1);
        let mut ext_hdr = vec![0u8; 106];
        put_be16(&mut ext_hdr, 18, 512);
        put_be32(&mut ext_hdr, 22, 1);
        let mut ext_map = vec![0u8; 512 - 256];
        ext_map[0] = 0x80;
        let mut ext_n0 = vec![0u8; 512];
        put_be16(&mut ext_n0, 8, BT_NODE_HEADER as u16);
        ext_n0[8] = BT_NODE_HEADER as u8;
        put_be16(&mut ext_n0, 10, 3);
        let empty_rec = vec![0u8; 128];
        let mut pos = 14usize;
        let mut offs = vec![pos];
        for r in [&ext_hdr, &empty_rec, &ext_map] {
            ext_n0[pos..pos + r.len()].copy_from_slice(r);
            pos += r.len();
            offs.push(pos);
        }
        for (i, o) in offs.into_iter().enumerate() {
            put_be16(&mut ext_n0, 512 - 2 * (i + 1), o as u16);
        }
        raw[base + 2 * bs..base + 2 * bs + 512].copy_from_slice(&ext_n0);

        let cat_node_size = 1024usize;
        let cat_blocks = 8u32;
        let total_cat_nodes = (cat_blocks as usize * bs / cat_node_size) as u32;
        put_be64(&mut raw, vh + 272, cat_blocks as u64 * bs as u64);
        put_be32(&mut raw, vh + 272 + 12, cat_blocks);
        put_be32(&mut raw, vh + 272 + 16, 4);
        put_be32(&mut raw, vh + 272 + 20, cat_blocks);
        let mut cat_hdr = vec![0u8; 106];
        put_be16(&mut cat_hdr, 0, 1);
        put_be32(&mut cat_hdr, 2, 1);
        put_be32(&mut cat_hdr, 6, 2);
        put_be32(&mut cat_hdr, 10, 1);
        put_be32(&mut cat_hdr, 14, 1);
        put_be16(&mut cat_hdr, 18, cat_node_size as u16);
        put_be16(&mut cat_hdr, 20, 516);
        put_be32(&mut cat_hdr, 22, total_cat_nodes);
        put_be32(&mut cat_hdr, 26, total_cat_nodes - 2);
        put_be32(&mut cat_hdr, 38, 6);
        let mut cat_map = vec![0u8; cat_node_size - 256];
        cat_map[0] = 0xC0;
        let build_cat_node = |kind: i8, height: u8, recs: &[Vec<u8>]| -> Vec<u8> {
            let mut n = vec![0u8; cat_node_size];
            n[8] = kind as u8;
            n[9] = height;
            put_be16(&mut n, 10, recs.len() as u16);
            let mut p = 14usize;
            let mut o = vec![p];
            for r in recs {
                n[p..p + r.len()].copy_from_slice(r);
                p += r.len();
                o.push(p);
            }
            for (i, off) in o.into_iter().enumerate() {
                put_be16(&mut n, cat_node_size - 2 * (i + 1), off as u16);
            }
            n
        };
        let cat_n0 = build_cat_node(BT_NODE_HEADER, 0, &[cat_hdr, vec![0u8; 128], cat_map]);
        let r_root = test_support::cat_folder_rec(2, 1, "MacHD", 1);
        let r_sys = test_support::cat_folder_rec(10, 2, "System folder", 0);
        let cat_n1 = build_cat_node(BT_NODE_LEAF, 1, &[r_root, r_sys]);
        let cat_base = base + 4 * bs;
        raw[cat_base..cat_base + cat_node_size].copy_from_slice(&cat_n0);
        raw[cat_base + cat_node_size..cat_base + 2 * cat_node_size].copy_from_slice(&cat_n1);
        let alt_vh = raw.len() - 1024;
        let vh_copy = raw[vh..vh + 512].to_vec();
        raw[alt_vh..alt_vh + 512].copy_from_slice(&vh_copy);
        std::fs::write(&mixed_img, &raw).unwrap();

        // Install /System Folder/StartupScreen into mixed-case "System folder"
        let rsrc_payload = b"synthetic-pict-resource-fork";
        let installed = install_file(
            &mixed_img,
            &HfsPlusFileSpec {
                install_path: "/System Folder/StartupScreen",
                data_fork: b"",
                resource_fork: rsrc_payload,
                file_type: *b"PICT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )
        .unwrap();
        assert_eq!(installed.parent_cnid, 10);
        assert_eq!(installed.resource_fork_bytes, rsrc_payload.len() as u64);

        // Collision on existing /System Folder/StartupScreen must fail closed.
        let dup_err = install_file(
            &mixed_img,
            &HfsPlusFileSpec {
                install_path: "/System Folder/StartupScreen",
                data_fork: b"",
                resource_fork: b"overwrite",
                file_type: *b"PICT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )
        .unwrap_err();
        assert!(dup_err.contains("already exists"), "{dup_err}");

        // Removal via folded path works when hashes/metadata match.
        remove_file(
            &mixed_img,
            &HfsPlusExpectedRemoval {
                install_path: "/System Folder/StartupScreen".into(),
                expected_data_sha256: sha256_hex(b""),
                expected_resource_sha256: sha256_hex(rsrc_payload),
                expected_file_type: *b"PICT",
                expected_file_creator: *b"ttxt",
                expected_fd_flags: 0,
            },
        )
        .unwrap();

        // OS X System Folder (finder_osx_system_cnid != finder_system_cnid) must always refuse,
        // even if named "System Folder".
        let osx_img = dir.path().join("sys-osx.dsk");
        let mut osx_raw = raw.clone();
        put_be32(&mut osx_raw, vh + 80, 0); // finder_system_cnid = 0
        put_be32(&mut osx_raw, vh + 92, 10); // finder_osx_system_cnid = 10
        let osx_vh_copy = osx_raw[vh..vh + 512].to_vec();
        osx_raw[alt_vh..alt_vh + 512].copy_from_slice(&osx_vh_copy);
        std::fs::write(&osx_img, &osx_raw).unwrap();
        let osx_err = install_file(
            &osx_img,
            &HfsPlusFileSpec {
                install_path: "/System Folder/StartupScreen",
                data_fork: b"",
                resource_fork: rsrc_payload,
                file_type: *b"PICT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )
        .unwrap_err();
        assert!(osx_err.contains("OS X System Folder"), "{osx_err}");
    }

    fn build_test_coln_27733(pattern_name: &str) -> Vec<u8> {
        let pstr_payload = mac_roman::encode_strict(pattern_name).unwrap();
        let mut dtpn_bytes = Vec::with_capacity(1 + pstr_payload.len());
        dtpn_bytes.push(pstr_payload.len() as u8);
        dtpn_bytes.extend_from_slice(&pstr_payload);

        let dtpt_bytes = vec![0xAAu8, 0x55, 0xAA, 0x55];
        let mut data_sec = Vec::new();
        data_sec.extend_from_slice(&(dtpt_bytes.len() as u32).to_be_bytes());
        let dtpt_off = data_sec.len() as u32;
        data_sec.extend_from_slice(&dtpt_bytes);
        data_sec.extend_from_slice(&(dtpn_bytes.len() as u32).to_be_bytes());
        let dtpn_off = data_sec.len() as u32;
        data_sec.extend_from_slice(&dtpn_bytes);
        if data_sec.len() % 2 == 1 {
            data_sec.push(0);
        }

        let count = 2u32;
        let mut coln = Vec::new();
        coln.extend_from_slice(&0x0001_0000u32.to_be_bytes());
        coln.extend_from_slice(&0x4000_0000u32.to_be_bytes());
        coln.extend_from_slice(&count.to_be_bytes());
        coln.extend_from_slice(b"dtpn");
        coln.extend_from_slice(&0u32.to_be_bytes());
        coln.extend_from_slice(&0x4000_0000u32.to_be_bytes());
        coln.extend_from_slice(&dtpn_off.to_be_bytes());
        coln.extend_from_slice(b"dtpt");
        coln.extend_from_slice(&0u32.to_be_bytes());
        coln.extend_from_slice(&0x4000_0000u32.to_be_bytes());
        coln.extend_from_slice(&dtpt_off.to_be_bytes());
        coln.extend_from_slice(&(data_sec.len() as u32).to_be_bytes());
        coln.extend_from_slice(&data_sec);
        coln
    }

    fn write_pref_file_for_test(
        img: &Path,
        file_name: &str,
        data_fork: &[u8],
        resource_fork: &[u8],
        file_type: [u8; 4],
        file_creator: [u8; 4],
    ) {
        let mut reader = FileDiskReader::open(img).unwrap();
        let (ps, pc) = locate_hfsplus_partition(&mut reader).unwrap();
        let (mut vol, vh) = check_volume_writable_header(&mut reader, ps, pc).unwrap();
        let alloc_bytes = vol.read_fork(&mut reader, &vol.allocation, "alloc").unwrap();
        let cat_bytes = vol.read_fork(&mut reader, &vol.catalog, "cat").unwrap();
        let items = vol.catalog_inventory(&mut reader).unwrap();
        let prefs = items
            .iter()
            .find(|i| i.is_folder && i.parent_cnid == 10 && i.name == "Preferences")
            .unwrap();
        let canonical = format!("/System Folder/Preferences/{file_name}");
        drop(reader);
        install_file_in_parent(
            img,
            ps,
            pc,
            vol,
            vh,
            alloc_bytes,
            cat_bytes,
            &items,
            prefs.cnid,
            file_name,
            &canonical,
            &HfsPlusFileSpec {
                install_path: &canonical,
                data_fork,
                resource_fork,
                file_type,
                file_creator,
                fd_flags: 0,
            },
        )
        .unwrap();
    }

    #[test]
    fn desktop_pictures_allowlist_permits_only_os93_wallpapers() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-dp-allow");
        let img = dir.path().join("sys.dsk");
        test_support::write_synthetic_hfsplus_system_image(&img);

        for bad in [
            "/System Folder/Appearance/Desktop Pictures/Other",
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3/sub",
            "/System Folder/Appearance/SomethingElse",
            "/System Folder/Preferences/Desktop Pictures Prefs",
            "/System Folder/Preferences/Appearance Preferences",
            "/System Folder/Preferences/Mac OS Preferences",
        ] {
            assert!(validate_install_target_path(bad).is_err(), "{bad} must fail");
            assert!(
                install_file(
                    &img,
                    &HfsPlusFileSpec {
                        install_path: bad,
                        data_fork: b"x",
                        resource_fork: b"",
                        file_type: *b"JPEG",
                        file_creator: *b"apcp",
                        fd_flags: 0,
                    },
                )
                .is_err(),
                "{bad} install must fail"
            );
        }
        assert!(ensure_folder(&img, "/System Folder/Appearance/Desktop Pictures").is_err());

        for good in [
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3 Classic",
        ] {
            let res = install_file(
                &img,
                &HfsPlusFileSpec {
                    install_path: good,
                    data_fork: b"\xff\xd8\xff\xd9",
                    resource_fork: b"",
                    file_type: *b"JPEG",
                    file_creator: *b"apcp",
                    fd_flags: 0,
                },
            )
            .unwrap();
            assert_eq!(res.data_fork_bytes, 4);
            remove_file(
                &img,
                &HfsPlusExpectedRemoval {
                    install_path: good.into(),
                    expected_data_sha256: sha256_hex(b"\xff\xd8\xff\xd9"),
                    expected_resource_sha256: sha256_hex(b""),
                    expected_file_type: *b"JPEG",
                    expected_file_creator: *b"apcp",
                    expected_fd_flags: 0,
                },
            )
            .unwrap();
        }
    }

    #[test]
    fn apply_default_desktop_wallpaper_only_when_stock_untouched_and_fails_closed() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-default-wp");

        let setup_base = |name: &str| {
            let img = dir.path().join(name);
            test_support::write_synthetic_hfsplus_system_image(&img);
            install_file(
                &img,
                &HfsPlusFileSpec {
                    install_path: "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
                    data_fork: b"\xff\xd8\xff\xe0jpeg-data",
                    resource_fork: b"",
                    file_type: *b"JPEG",
                    file_creator: *b"apcp",
                    fd_flags: 0,
                },
            )
            .unwrap();
            img
        };

        // 1. Untouched stock volume with Mac OS Preferences ('coln' 27733 == "Mac OS Default") -> applies cleanly!
        let stock_img = setup_base("stock.dsk");
        let coln_default = build_test_coln_27733("Mac OS Default");
        let mop_rsrc = build_classic_resource_fork(&[(*b"coln", 27733, coln_default)]).unwrap();
        write_pref_file_for_test(
            &stock_img,
            "Mac OS Preferences",
            b"",
            &mop_rsrc,
            *b"pref",
            *b"MACS",
        );

        let applied = apply_default_desktop_wallpaper_if_untouched(
            &stock_img,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap();
        assert!(applied);

        let mut reader = FileDiskReader::open(&stock_img).unwrap();
        let (ps, pc) = locate_hfsplus_partition(&mut reader).unwrap();
        let mut vol = HfsPlusVolume::open(&mut reader, ps, pc, true).unwrap();
        let dp_prefs = find_hfsplus_file_folded(
            &mut vol,
            &mut reader,
            "/System Folder/Preferences/Desktop Pictures Prefs",
        )
        .unwrap()
        .expect("Desktop Pictures Prefs should exist");
        assert_eq!(dp_prefs.file_type, *b"PREF");
        assert_eq!(dp_prefs.file_creator, *b"dkpx");
        assert_eq!(dp_prefs.fd_flags, 0);
        let rf_fact = dp_prefs.resource_fork.as_ref().unwrap();
        let rf_res = vol
            .resolve_fork(
                &mut reader,
                &Fork {
                    logical_size: rf_fact.size,
                    total_blocks: rf_fact.total_blocks,
                    extents: rf_fact.extents.clone(),
                },
                dp_prefs.cnid,
                255,
            )
            .unwrap();
        let rf_bytes = vol.read_fork(&mut reader, &rf_res, "verify dpp").unwrap();

        let alis = find_classic_resource(&rf_bytes, *b"alis", 128)
            .unwrap()
            .expect("alis 128");
        assert_eq!(be16(&alis, 4).unwrap() as usize, alis.len());
        assert_eq!(be16(&alis, 6).unwrap(), 2);
        assert_eq!(be16(&alis, 0x2a).unwrap(), 0x4244);
        assert_eq!(mac_roman::decode_pstring(&alis[0x0a..0x26]), "MacHD");
        assert_eq!(be32(&alis, 0x2e).unwrap(), 13);
        assert_eq!(mac_roman::decode_pstring(&alis[0x32..0x72]), "SheepStation 9.3");
        assert_eq!(&alis[0x7a..0x7e], b"JPEG");
        assert_eq!(&alis[0x7e..0x82], b"apcp");
        let alis_colon = b"MacHD:System Folder:Appearance:Desktop Pictures:SheepStation 9.3";
        assert!(alis.windows(alis_colon.len()).any(|w| w == alis_colon));

        let dkp = find_classic_resource(&rf_bytes, [0x64, 0x6b, 0x70, 0xc5], 0)
            .unwrap()
            .expect("dkp 0");
        assert_eq!(dkp.len(), 380);
        assert_eq!(be32(&dkp, 0x00).unwrap(), 1);
        assert_eq!(be32(&dkp, 0x04).unwrap(), 372);
        assert_eq!(be32(&dkp, 0x08).unwrap(), 128);
        assert_eq!(&dkp[0x0c..0x10], b"JPEG");
        assert_eq!(be32(&dkp, 0x14).unwrap(), 1);
        assert_eq!(be32(&dkp, 0x18).unwrap(), 1);
        assert_eq!(be32(&dkp, 0x1c).unwrap(), 0x0100);
        assert_eq!(&dkp[0x34..0x38], b"JPEG");
        assert_eq!(mac_roman::decode_pstring(&dkp[0x38..0x78]), "SheepStation 9.3");
        assert!(dkp[0x39 + 16..].iter().all(|&b| b == 0));

        // Second invocation when Desktop Pictures Prefs already exists must return Ok(false) and leave bytes identical!
        let pre_existing_sha = sha256_hex(&rf_bytes);
        let applied_again = apply_default_desktop_wallpaper_if_untouched(
            &stock_img,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap();
        assert!(!applied_again);
        let mut r2 = FileDiskReader::open(&stock_img).unwrap();
        let mut v2 = HfsPlusVolume::open(&mut r2, ps, pc, true).unwrap();
        let dp2 = find_hfsplus_file_folded(
            &mut v2,
            &mut r2,
            "/System Folder/Preferences/Desktop Pictures Prefs",
        )
        .unwrap()
        .unwrap();
        let rf2_fact = dp2.resource_fork.as_ref().unwrap();
        let rf2_res = v2
            .resolve_fork(
                &mut r2,
                &Fork {
                    logical_size: rf2_fact.size,
                    total_blocks: rf2_fact.total_blocks,
                    extents: rf2_fact.extents.clone(),
                },
                dp2.cnid,
                255,
            )
            .unwrap();
        let rf2_bytes = v2.read_fork(&mut r2, &rf2_res, "re-verify").unwrap();
        assert_eq!(sha256_hex(&rf2_bytes), pre_existing_sha);

        // 2. Existing Desktop Pictures Prefs (user customized) stays untouched.
        let custom_dpp_img = setup_base("custom-dpp.dsk");
        write_pref_file_for_test(
            &custom_dpp_img,
            "Desktop Pictures Prefs",
            b"custom-user-data",
            b"custom-user-rsrc",
            *b"PREF",
            *b"dkpx",
        );
        assert!(!apply_default_desktop_wallpaper_if_untouched(
            &custom_dpp_img,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap());
        let mut rd = FileDiskReader::open(&custom_dpp_img).unwrap();
        let mut vd = HfsPlusVolume::open(&mut rd, ps, pc, true).unwrap();
        let existing_dpp = find_hfsplus_file_folded(
            &mut vd,
            &mut rd,
            "/System Folder/Preferences/Desktop Pictures Prefs",
        )
        .unwrap()
        .unwrap();
        assert_eq!(existing_dpp.data_fork.as_ref().unwrap().size, 16);

        // 3. Appearance Preferences, Appearance Prefs, and Custom Desktop Patterns refuse cleanly.
        for marker_file in [
            "Appearance Preferences",
            "Appearance Prefs",
            "Custom Desktop Patterns",
        ] {
            let marker_img = setup_base(&format!("{}.dsk", marker_file.replace(' ', "_")));
            write_pref_file_for_test(
                &marker_img,
                marker_file,
                b"user-pref",
                b"",
                *b"pref",
                *b"apcp",
            );
            assert!(
                !apply_default_desktop_wallpaper_if_untouched(
                    &marker_img,
                    "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
                )
                .unwrap(),
                "{marker_file} should fail closed"
            );
            let mut rm = FileDiskReader::open(&marker_img).unwrap();
            let mut vm = HfsPlusVolume::open(&mut rm, ps, pc, true).unwrap();
            assert!(find_hfsplus_file_folded(
                &mut vm,
                &mut rm,
                "/System Folder/Preferences/Desktop Pictures Prefs",
            )
            .unwrap()
            .is_none());
        }

        // 4. Mac OS Preferences with non-default pattern name fails closed.
        let custom_pat_img = setup_base("custom-pattern.dsk");
        let coln_custom = build_test_coln_27733("Periwinkle");
        let mop_custom = build_classic_resource_fork(&[(*b"coln", 27733, coln_custom)]).unwrap();
        write_pref_file_for_test(
            &custom_pat_img,
            "Mac OS Preferences",
            b"",
            &mop_custom,
            *b"pref",
            *b"MACS",
        );
        assert!(!apply_default_desktop_wallpaper_if_untouched(
            &custom_pat_img,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap());
        let mut rc = FileDiskReader::open(&custom_pat_img).unwrap();
        let mut vc = HfsPlusVolume::open(&mut rc, ps, pc, true).unwrap();
        assert!(find_hfsplus_file_folded(
            &mut vc,
            &mut rc,
            "/System Folder/Preferences/Desktop Pictures Prefs",
        )
        .unwrap()
        .is_none());
    }

    #[test]
    fn apple_menu_about_os93_allowlist_is_exact_and_rejects_neighbors() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-about-os93");
        let img = dir.path().join("sys.dsk");
        test_support::write_synthetic_hfsplus_system_image(&img);

        for bad in [
            "/System Folder/Apple Menu Items/Other",
            "/System Folder/Apple Menu Items/About SheepStation OS 9.3/sub",
            "/System Folder/Apple Menu Items/About This Computer",
        ] {
            assert!(validate_install_target_path(bad).is_err(), "{bad} must fail");
        }
        assert!(ensure_folder(&img, "/System Folder/Apple Menu Items").is_err());

        let good = "/System Folder/Apple Menu Items/About SheepStation OS 9.3";
        let payload = b"About SheepStation OS 9.3\r";
        let res = install_file(
            &img,
            &HfsPlusFileSpec {
                install_path: good,
                data_fork: payload,
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )
        .unwrap();
        assert_eq!(res.data_fork_bytes, payload.len() as u64);
        remove_file(
            &img,
            &HfsPlusExpectedRemoval {
                install_path: good.into(),
                expected_data_sha256: sha256_hex(payload),
                expected_resource_sha256: sha256_hex(b""),
                expected_file_type: *b"TEXT",
                expected_file_creator: *b"ttxt",
                expected_fd_flags: 0,
            },
        )
        .unwrap();
    }

    #[test]
    fn dynamic_coln_ids_apply_only_for_single_mac_os_default_dtpn() {
        let dir = crate::test_support::TempDir::new("ss-hfsplus-coln-dynamic");

        let setup_base = |name: &str| {
            let img = dir.path().join(name);
            test_support::write_synthetic_hfsplus_system_image(&img);
            install_file(
                &img,
                &HfsPlusFileSpec {
                    install_path: "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
                    data_fork: b"\xff\xd8\xff\xe0test-jpeg",
                    resource_fork: b"",
                    file_type: *b"JPEG",
                    file_creator: *b"apcp",
                    fd_flags: 0,
                },
            )
            .unwrap();
            img
        };

        let build_non_dtpn_coln = || {
            let mut coln = vec![0u8; 20];
            put_be32(&mut coln, 0, 0x0001_0000);
            put_be32(&mut coln, 8, 0);
            put_be32(&mut coln, 12, 4);
            coln
        };

        // 1. Dynamic ID 5631 (observed on fresh Mac OS 9.2.2) + 12-byte empty coln + unrelated coln succeeds.
        let mut empty_coln_12 = vec![0u8; 12];
        put_be32(&mut empty_coln_12, 0, 0x0001_0000);
        put_be32(&mut empty_coln_12, 8, 0);
        let img_ok = setup_base("coln-5631.dsk");
        let mop_ok = build_classic_resource_fork(&[
            (*b"coln", 11349, empty_coln_12),
            (*b"coln", 5376, build_non_dtpn_coln()),
            (*b"coln", 5631, build_test_coln_27733("Mac OS Default")),
        ])
        .unwrap();
        write_pref_file_for_test(&img_ok, "Mac OS Preferences", b"", &mop_ok, *b"pref", *b"MACS");
        assert!(apply_default_desktop_wallpaper_if_untouched(
            &img_ok,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap());
        let mut r = FileDiskReader::open(&img_ok).unwrap();
        let (ps, pc) = locate_hfsplus_partition(&mut r).unwrap();
        let mut v = HfsPlusVolume::open(&mut r, ps, pc, true).unwrap();
        assert!(find_hfsplus_file_folded(
            &mut v,
            &mut r,
            "/System Folder/Preferences/Desktop Pictures Prefs",
        )
        .unwrap()
        .is_some());

        // 2. Dynamic ID 5631 with non-default pattern fails closed.
        let img_custom = setup_base("coln-5631-custom.dsk");
        let mop_custom = build_classic_resource_fork(&[
            (*b"coln", 5631, build_test_coln_27733("Periwinkle")),
        ])
        .unwrap();
        write_pref_file_for_test(&img_custom, "Mac OS Preferences", b"", &mop_custom, *b"pref", *b"MACS");
        assert!(!apply_default_desktop_wallpaper_if_untouched(
            &img_custom,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap());

        // 3. Zero 'dtpn' entries fails closed.
        let img_zero = setup_base("coln-zero.dsk");
        let mop_zero = build_classic_resource_fork(&[(*b"coln", 5376, build_non_dtpn_coln())]).unwrap();
        write_pref_file_for_test(&img_zero, "Mac OS Preferences", b"", &mop_zero, *b"pref", *b"MACS");
        assert!(!apply_default_desktop_wallpaper_if_untouched(
            &img_zero,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap());

        // 4. Two 'dtpn' entries (ambiguous) fails closed.
        let img_two = setup_base("coln-two.dsk");
        let mop_two = build_classic_resource_fork(&[
            (*b"coln", 5631, build_test_coln_27733("Mac OS Default")),
            (*b"coln", 27733, build_test_coln_27733("Mac OS Default")),
        ])
        .unwrap();
        write_pref_file_for_test(&img_two, "Mac OS Preferences", b"", &mop_two, *b"pref", *b"MACS");
        assert!(!apply_default_desktop_wallpaper_if_untouched(
            &img_two,
            "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
        )
        .unwrap());
    }
}
