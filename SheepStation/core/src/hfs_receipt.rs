//! Read-only HFS+ volume & B-tree receipt reader with overflow extent support.
//!
//! Clean-room port of `SheepShaver/tools/ns_hfs_disk_receipt.py` and
//! `SheepShaver/tools/sheeplib/hfsplus_rom.py`.

use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use crate::mac_roman;

pub const SECTOR: u64 = 512;
pub const MAX_CATALOG_BYTES: u64 = 64 * 1024 * 1024;
pub const MAX_OVERFLOW_BYTES: u64 = 16 * 1024 * 1024;
pub const MAX_OVERFLOW_RECORDS: usize = 65536;
pub const CATALOG_CNID: u32 = 4;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Extent {
    pub start: u32,
    pub count: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Fork {
    pub logical_size: u64,
    pub total_blocks: u32,
    pub extents: Vec<Extent>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PhysicalSpan {
    pub start: u64,
    pub end: u64,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BTreeRecordSpan {
    pub node_number: u32,
    pub node_kind: i8,
    pub record_index: usize,
    pub local_start: usize,
    pub local_end: usize,
    pub fork_logical_start: u64,
    pub fork_logical_end: u64,
    pub raw: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BTreeDetail {
    pub node_size: usize,
    pub records: Vec<BTreeRecordSpan>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ForkFact {
    pub size: u64,
    pub total_blocks: u32,
    pub extents: Vec<Extent>,
    pub extent_coverage_full: bool,
    pub primary_extent_blocks: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CatalogItem {
    pub cnid: u32,
    pub parent_cnid: u32,
    pub name: String,
    pub is_folder: bool,
    pub path: String,
    pub file_type: [u8; 4],
    pub file_creator: [u8; 4],
    pub fd_flags: u16,
    /// Locked in the Finder's Get Info window. Mac OS keeps this outside the Finder flags.
    pub locked: bool,
    pub data_fork: Option<ForkFact>,
    pub resource_fork: Option<ForkFact>,
    pub record_span: BTreeRecordSpan,
    pub record_physical_spans: Vec<PhysicalSpan>,
}

#[inline]
pub fn be16(buf: &[u8], off: usize) -> Result<u16, String> {
    buf.get(off..off + 2)
        .map(|s| u16::from_be_bytes([s[0], s[1]]))
        .ok_or_else(|| format!("short HFS+ read for u16 at {off}"))
}

#[inline]
pub fn be32(buf: &[u8], off: usize) -> Result<u32, String> {
    buf.get(off..off + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or_else(|| format!("short HFS+ read for u32 at {off}"))
}

#[inline]
pub fn be64(buf: &[u8], off: usize) -> Result<u64, String> {
    buf.get(off..off + 8)
        .map(|s| u64::from_be_bytes([s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7]]))
        .ok_or_else(|| format!("short HFS+ read for u64 at {off}"))
}

pub fn checked_span(start: u64, count: u64, limit: u64, what: &str) -> Result<(u64, u64), String> {
    let end = start
        .checked_add(count)
        .ok_or_else(|| format!("overflow in {what} range"))?;
    if end > limit {
        return Err(format!("{what} range outside image"));
    }
    Ok((start, end))
}

pub fn parse_fork(buf: &[u8], off: usize, strict_gaps: bool) -> Result<Fork, String> {
    let logical_size = be64(buf, off)?;
    let total_blocks = be32(buf, off + 12)?;
    let mut extents = Vec::new();
    let mut ended = false;
    for i in 0..8 {
        let start = be32(buf, off + 16 + i * 8)?;
        let count = be32(buf, off + 16 + i * 8 + 4)?;
        if count == 0 {
            if start != 0 {
                return Err("zero-length fork extent has a nonzero start".into());
            }
            ended = true;
        } else if strict_gaps && ended {
            return Err("fork has an extent after an empty descriptor".into());
        } else {
            extents.push(Extent { start, count });
        }
    }
    let sum_blocks: u64 = extents.iter().map(|e| e.count as u64).sum();
    if sum_blocks > total_blocks as u64 {
        return Err("fork extents exceed totalBlocks".into());
    }
    Ok(Fork {
        logical_size,
        total_blocks,
        extents,
    })
}

pub trait DiskReader {
    fn size(&self) -> u64;
    fn read_at(&mut self, offset: u64, length: usize, what: &str) -> Result<Vec<u8>, String>;
}

pub struct FileDiskReader {
    file: File,
    size: u64,
}

impl FileDiskReader {
    pub fn open(path: &Path) -> Result<Self, String> {
        let file = File::open(path).map_err(|e| format!("failed to open {}: {e}", path.display()))?;
        let size = file.metadata().map_err(|e| e.to_string())?.len();
        Ok(Self { file, size })
    }
}

impl DiskReader for FileDiskReader {
    fn size(&self) -> u64 {
        self.size
    }

    fn read_at(&mut self, offset: u64, length: usize, what: &str) -> Result<Vec<u8>, String> {
        checked_span(offset, length as u64, self.size, what)?;
        self.file
            .seek(SeekFrom::Start(offset))
            .map_err(|e| format!("seek failed for {what}: {e}"))?;
        let mut buf = vec![0u8; length];
        self.file
            .read_exact(&mut buf)
            .map_err(|e| format!("truncated {what}: {e}"))?;
        Ok(buf)
    }
}

pub struct BytesDiskReader<'a> {
    data: &'a [u8],
}

impl<'a> BytesDiskReader<'a> {
    pub fn new(data: &'a [u8]) -> Self {
        Self { data }
    }
}

impl<'a> DiskReader for BytesDiskReader<'a> {
    fn size(&self) -> u64 {
        self.data.len() as u64
    }

    fn read_at(&mut self, offset: u64, length: usize, what: &str) -> Result<Vec<u8>, String> {
        let (start, end) = checked_span(offset, length as u64, self.data.len() as u64, what)?;
        Ok(self.data[start as usize..end as usize].to_vec())
    }
}

pub struct HfsPlusVolume {
    pub wrapper: bool,
    pub base: u64,
    pub volume_end: u64,
    pub hfs_end: u64,
    pub block_size: u32,
    pub total_blocks: u32,
    pub finder_system_cnid: u32,
    pub finder_osx_system_cnid: u32,
    pub allocation: Fork,
    pub extents: Fork,
    pub catalog: Fork,
    catalog_offsets: Vec<u64>,
    overflow_records: Option<BTreeMap<(u32, u8, u32), Vec<Extent>>>,
    catalog_cache: Option<Vec<CatalogItem>>,
}

impl HfsPlusVolume {
    /// Open an HFS+ (or HFS-wrapped HFS+) partition at `[part_start..part_start+part_count]` sectors.
    ///
    /// When `resolve_overflow` is true (`RomVolume` mode), catalog & file forks can span into the
    /// extents overflow B-tree; otherwise only primary extents are permitted on system trees.
    pub fn open<R: DiskReader>(
        reader: &mut R,
        part_start: u64,
        part_count: u64,
        resolve_overflow: bool,
    ) -> Result<Self, String> {
        let part_byte = part_start
            .checked_mul(SECTOR)
            .ok_or_else(|| "overflow in partition start offset".to_string())?;
        let part_bytes = part_count
            .checked_mul(SECTOR)
            .ok_or_else(|| "overflow in partition byte length".to_string())?;
        let (_, part_end) = checked_span(part_byte, part_bytes, reader.size(), "partition")?;

        let mdb_off = part_byte
            .checked_add(2 * SECTOR)
            .ok_or_else(|| "overflow in wrapper MDB offset".to_string())?;
        checked_span(mdb_off, SECTOR, part_end, "wrapper MDB")?;
        let mdb = reader.read_at(mdb_off, SECTOR as usize, "wrapper MDB")?;
        let wrapper = be16(&mdb, 0)? == 0x4244;
        let (base, volume_end) = if wrapper {
            if be16(&mdb, 124)? != 0x482B {
                return Err("HFS wrapper has no embedded HFS+ volume".into());
            }
            let alloc_size = be32(&mdb, 20)? as u64;
            let alloc_start = be16(&mdb, 28)? as u64;
            let embed_start = be16(&mdb, 126)? as u64;
            let embed_count = be16(&mdb, 128)? as u64;
            if alloc_size == 0 || !alloc_size.is_multiple_of(SECTOR) {
                return Err("invalid wrapper allocation block size".into());
            }
            let base = part_byte
                .checked_add(alloc_start * SECTOR)
                .and_then(|v| v.checked_add(embed_start * alloc_size))
                .ok_or_else(|| "overflow in embedded HFS+ base offset".to_string())?;
            let embedded_bytes = embed_count * alloc_size;
            let (_, end) = checked_span(
                base,
                embedded_bytes,
                part_end,
                "embedded HFS+ volume",
            )?;
            (base, end)
        } else {
            (part_byte, part_end)
        };

        let vh_off = base
            .checked_add(2 * SECTOR)
            .ok_or_else(|| "overflow in HFS+ volume header offset".to_string())?;
        checked_span(vh_off, SECTOR, volume_end, "HFS+ volume header")?;
        let vh = reader.read_at(vh_off, SECTOR as usize, "HFS+ volume header")?;
        let sig = be16(&vh, 0)?;
        let ver = be16(&vh, 2)?;
        if (sig != 0x482B && sig != 0x4858) || ver < 4 {
            return Err("invalid HFS+ volume header".into());
        }
        let block_size = be32(&vh, 40)?;
        let total_blocks = be32(&vh, 44)?;
        if block_size < SECTOR as u32
            || !block_size.is_multiple_of(SECTOR as u32)
            || !block_size.is_power_of_two()
        {
            return Err("invalid HFS+ allocation block size".into());
        }
        let (_, hfs_end) = checked_span(
            base,
            total_blocks as u64 * block_size as u64,
            volume_end,
            "HFS+ allocation blocks",
        )?;

        let finder_system_cnid = be32(&vh, 80)?;
        let finder_osx_system_cnid = be32(&vh, 92)?;

        let allocation = parse_fork(&vh, 112, resolve_overflow)?;
        let extents = parse_fork(&vh, 192, resolve_overflow)?;
        let mut catalog = parse_fork(&vh, 272, resolve_overflow)?;

        let mut vol = Self {
            wrapper,
            base,
            volume_end,
            hfs_end,
            block_size,
            total_blocks,
            finder_system_cnid,
            finder_osx_system_cnid,
            allocation,
            extents,
            catalog: catalog.clone(),
            catalog_offsets: Vec::new(),
            overflow_records: None,
            catalog_cache: None,
        };

        vol.validate_special_fork(&vol.allocation, "allocation bitmap", resolve_overflow)?;
        vol.validate_special_fork(&vol.extents, "extents overflow", resolve_overflow)?;
        vol.validate_special_fork(&catalog, "catalog", resolve_overflow)?;

        if resolve_overflow {
            catalog = vol.resolve_fork(reader, &catalog, CATALOG_CNID, 0)?;
        }
        vol.catalog = catalog;
        let mut offsets = Vec::with_capacity(vol.catalog.extents.len() + 1);
        offsets.push(0);
        for ext in &vol.catalog.extents {
            let next = *offsets.last().unwrap() + ext.count as u64 * vol.block_size as u64;
            offsets.push(next);
        }
        vol.catalog_offsets = offsets;
        Ok(vol)
    }

    fn validate_special_fork(
        &self,
        fork: &Fork,
        what: &str,
        allow_catalog_overflow: bool,
    ) -> Result<(), String> {
        if fork.logical_size == 0 || fork.total_blocks == 0 {
            return Err(format!("empty required {what} fork"));
        }
        self.validate_file_fork(fork, what)?;
        if allow_catalog_overflow {
            if what == "catalog" && fork.logical_size > MAX_CATALOG_BYTES {
                return Err("The HFS+ catalog exceeds the bounded ROM discovery limit".into());
            }
            if what == "extents overflow" {
                if fork.logical_size > MAX_OVERFLOW_BYTES {
                    return Err(
                        "The HFS+ extents overflow tree exceeds the discovery limit".into(),
                    );
                }
                let sum: u32 = fork.extents.iter().map(|x| x.count).sum();
                if sum != fork.total_blocks {
                    return Err("extents overflow primary extents are incomplete".into());
                }
            }
        } else {
            let sum: u32 = fork.extents.iter().map(|x| x.count).sum();
            if sum != fork.total_blocks {
                return Err(format!("{what} primary extents are incomplete (unsupported)"));
            }
        }
        Ok(())
    }

    fn validate_file_fork(&self, fork: &Fork, what: &str) -> Result<(), String> {
        let mut spans = Vec::with_capacity(fork.extents.len());
        for ext in &fork.extents {
            spans.push(checked_span(
                ext.start as u64,
                ext.count as u64,
                self.total_blocks as u64,
                what,
            )?);
        }
        spans.sort_unstable();
        for pair in spans.windows(2) {
            if pair[1].0 < pair[0].1 {
                return Err(format!("overlapping {what} extents"));
            }
        }
        if fork.total_blocks > self.total_blocks {
            return Err(format!("{what} totalBlocks exceeds the volume"));
        }
        if fork.logical_size > fork.total_blocks as u64 * self.block_size as u64 {
            return Err(format!("{what} logical size exceeds totalBlocks"));
        }
        let sum: u64 = fork.extents.iter().map(|x| x.count as u64).sum();
        if sum > fork.total_blocks as u64 {
            return Err(format!("{what} extents exceed totalBlocks"));
        }
        Ok(())
    }

    pub fn read_fork<R: DiskReader>(
        &self,
        reader: &mut R,
        fork: &Fork,
        what: &str,
    ) -> Result<Vec<u8>, String> {
        let mut remain = fork.logical_size as usize;
        let mut out = Vec::with_capacity(remain);
        for ext in &fork.extents {
            if remain == 0 {
                break;
            }
            let avail = ext.count as usize * self.block_size as usize;
            let take = remain.min(avail);
            let off = self.base + ext.start as u64 * self.block_size as u64;
            let chunk = reader.read_at(off, take, what)?;
            out.extend_from_slice(&chunk);
            remain -= take;
        }
        if remain > 0 {
            return Err(format!("{what} needs extents-overflow records"));
        }
        Ok(out)
    }

    fn load_overflow_records<R: DiskReader>(
        &mut self,
        reader: &mut R,
    ) -> Result<&BTreeMap<(u32, u8, u32), Vec<Extent>>, String> {
        if self.overflow_records.is_some() {
            return Ok(self.overflow_records.as_ref().unwrap());
        }
        let raw = self.read_fork(reader, &self.extents, "extents overflow")?;
        let tree = btree_record_spans(&raw, "extents overflow")?;
        if tree.records.len() > MAX_OVERFLOW_RECORDS {
            return Err("Too many HFS+ extents overflow records for ROM discovery".into());
        }
        let mut lookup = BTreeMap::new();
        let mut previous: Option<(u32, u8, u32)> = None;
        for span in &tree.records {
            let r = &span.raw;
            if r.len() != 76 || be16(r, 0)? != 10 {
                return Err("Invalid HFS+ extents overflow record length".into());
            }
            let fork_type = r[2];
            if fork_type != 0 && fork_type != 255 {
                return Err("Invalid HFS+ extents overflow fork type".into());
            }
            let file_id = be32(r, 4)?;
            let start_block = be32(r, 8)?;
            let key = (file_id, fork_type, start_block);
            if let Some(prev) = previous {
                if key <= prev {
                    return Err("Duplicate or unordered HFS+ extents overflow keys".into());
                }
            }
            previous = Some(key);
            let mut extents = Vec::new();
            let mut ended = false;
            for i in 0..8 {
                let s = be32(r, 12 + i * 8)?;
                let c = be32(r, 12 + i * 8 + 4)?;
                if c == 0 {
                    if s != 0 {
                        return Err("extents overflow empty extent has a nonzero start".into());
                    }
                    ended = true;
                } else if ended {
                    return Err(
                        "extents overflow has an extent after an empty descriptor".into(),
                    );
                } else {
                    checked_span(
                        s as u64,
                        c as u64,
                        self.total_blocks as u64,
                        "extents overflow record",
                    )?;
                    extents.push(Extent { start: s, count: c });
                }
            }
            if extents.is_empty() {
                return Err("Empty HFS+ extents overflow record".into());
            }
            lookup.insert(key, extents);
        }
        self.overflow_records = Some(lookup);
        Ok(self.overflow_records.as_ref().unwrap())
    }

    pub fn resolve_fork<R: DiskReader>(
        &mut self,
        reader: &mut R,
        fork: &Fork,
        file_id: u32,
        fork_type: u8,
    ) -> Result<Fork, String> {
        self.validate_file_fork(fork, "selected fork")?;
        let mut extents = fork.extents.clone();
        let mut covered: u32 = extents.iter().map(|x| x.count).sum();
        if covered == fork.total_blocks {
            return Ok(fork.clone());
        }
        if extents.len() != 8 {
            return Err("Incomplete primary/overflow extent descriptor group".into());
        }
        let records = self.load_overflow_records(reader)?.clone();
        let mut consumed = HashSet::new();
        while covered < fork.total_blocks {
            if !extents.len().is_multiple_of(8) {
                return Err("Incomplete primary/overflow extent descriptor group".into());
            }
            let key = (file_id, fork_type, covered);
            let extra = records.get(&key).ok_or_else(|| {
                format!(
                    "Missing extents overflow record for CNID {file_id} fork {fork_type} at logical block {covered}"
                )
            })?;
            consumed.insert(key);
            extents.extend(extra.iter().copied());
            let added: u32 = extra.iter().map(|x| x.count).sum();
            covered = covered
                .checked_add(added)
                .ok_or_else(|| "overflow summing extents".to_string())?;
            if covered > fork.total_blocks {
                return Err("Extents overflow coverage exceeds fork totalBlocks".into());
            }
        }
        let selected: HashSet<(u32, u8, u32)> = records
            .keys()
            .copied()
            .filter(|k| k.0 == file_id && k.1 == fork_type)
            .collect();
        if selected != consumed {
            return Err("Unexpected extents overflow records for the selected fork".into());
        }
        let resolved = Fork {
            logical_size: fork.logical_size,
            total_blocks: fork.total_blocks,
            extents,
        };
        self.validate_file_fork(&resolved, "resolved fork")?;
        Ok(resolved)
    }

    pub fn fork_physical_spans(
        &self,
        fork: &Fork,
        logical_start: u64,
        logical_end: u64,
        what: &str,
        is_catalog: bool,
    ) -> Result<Vec<PhysicalSpan>, String> {
        if logical_start > logical_end || logical_end > fork.logical_size {
            return Err(format!("invalid {what} fork-logical span"));
        }
        if is_catalog && !self.catalog_offsets.is_empty() {
            let mut spans = Vec::new();
            let mut pos = logical_start;
            if pos == logical_end {
                return Ok(spans);
            }
            let mut idx = self
                .catalog_offsets
                .partition_point(|&x| x <= pos)
                .saturating_sub(1);
            while pos < logical_end {
                let ext = fork.extents[idx];
                let end = logical_end.min(self.catalog_offsets[idx + 1]);
                let start = self.base
                    + ext.start as u64 * self.block_size as u64
                    + (pos - self.catalog_offsets[idx]);
                spans.push(PhysicalSpan {
                    start,
                    end: start + (end - pos),
                });
                pos = end;
                idx += 1;
            }
            return Ok(spans);
        }

        let sum: u32 = fork.extents.iter().map(|x| x.count).sum();
        if sum != fork.total_blocks {
            return Err(format!("{what} primary extents are incomplete (unsupported)"));
        }
        for ext in &fork.extents {
            checked_span(ext.start as u64, ext.count as u64, self.total_blocks as u64, what)?;
        }
        let mut remain = logical_end - logical_start;
        let mut skip = logical_start;
        let mut spans = Vec::new();
        for ext in &fork.extents {
            let ext_bytes = ext.count as u64 * self.block_size as u64;
            if skip >= ext_bytes {
                skip -= ext_bytes;
                continue;
            }
            let take = remain.min(ext_bytes - skip);
            let start = self.base + ext.start as u64 * self.block_size as u64 + skip;
            spans.push(PhysicalSpan {
                start,
                end: start + take,
            });
            remain -= take;
            skip = 0;
            if remain == 0 {
                break;
            }
        }
        if remain > 0 {
            return Err(format!("{what} span needs extents-overflow records"));
        }
        Ok(spans)
    }

    pub fn catalog_inventory<R: DiskReader>(
        &mut self,
        reader: &mut R,
    ) -> Result<Vec<CatalogItem>, String> {
        if let Some(cached) = &self.catalog_cache {
            return Ok(cached.clone());
        }
        let cat_bytes = self.read_fork(reader, &self.catalog, "catalog")?;
        let detailed = btree_record_spans(&cat_bytes, "catalog")?;

        let fork_fact = |value: &[u8], off: usize, label: &str| -> Result<ForkFact, String> {
            let parsed = parse_fork(value, off, false)?;
            self.validate_file_fork(&parsed, label)?;
            let primary: u32 = parsed.extents.iter().map(|x| x.count).sum();
            Ok(ForkFact {
                size: parsed.logical_size,
                total_blocks: parsed.total_blocks,
                extents: parsed.extents,
                extent_coverage_full: primary == parsed.total_blocks,
                primary_extent_blocks: primary,
            })
        };

        let mut items = Vec::new();
        let mut cnids: HashMap<u32, usize> = HashMap::new();
        let mut names: HashSet<(u32, String)> = HashSet::new();

        for span in detailed.records {
            let rec = &span.raw;
            if rec.len() < 10 {
                return Err("short catalog key".into());
            }
            let key_len = be16(rec, 0)? as usize;
            let parent_cnid = be32(rec, 2)?;
            let chars = be16(rec, 6)? as usize;
            if key_len < 6 || chars > (key_len - 6) / 2 {
                return Err("invalid catalog key".into());
            }
            let name_bytes = rec
                .get(8..8 + chars * 2)
                .ok_or_else(|| "truncated catalog key name".to_string())?;
            let name = mac_roman::decode_utf16be(name_bytes);
            let value_at = 2 + key_len + (key_len & 1);
            if value_at + 2 > rec.len() {
                return Err("truncated catalog record".into());
            }
            let record_type = be16(rec, value_at)?;
            if record_type != 1 && record_type != 2 {
                continue;
            }
            let minimum = if record_type == 1 { 88 } else { 248 };
            if value_at + minimum > rec.len() {
                return Err(if record_type == 1 {
                    "truncated catalog folder record"
                } else {
                    "truncated catalog file record"
                }
                .into());
            }
            let cnid = be32(rec, value_at + 8)?;
            if cnids.contains_key(&cnid) {
                return Err(format!("duplicate catalog CNID {cnid}"));
            }
            if !names.insert((parent_cnid, mac_roman::hfsplus_fold_name(&name))) {
                return Err(format!(
                    "duplicate catalog name {name:?} under parent {parent_cnid}"
                ));
            }
            let mut file_type = [0u8; 4];
            let mut file_creator = [0u8; 4];
            let mut fd_flags = 0u16;
            let mut locked = false;
            let (data_fork, resource_fork) = if record_type == 2 {
                locked = be16(rec, value_at + 2)? & 1 != 0; // kHFSFileLockedMask
                file_type.copy_from_slice(&rec[value_at + 48..value_at + 52]);
                file_creator.copy_from_slice(&rec[value_at + 52..value_at + 56]);
                fd_flags = be16(rec, value_at + 56)?;
                (
                    Some(fork_fact(rec, value_at + 88, &format!("{name} data fork"))?),
                    Some(fork_fact(
                        rec,
                        value_at + 168,
                        &format!("{name} resource fork"),
                    )?),
                )
            } else {
                (None, None)
            };
            let record_physical_spans = self.fork_physical_spans(
                &self.catalog,
                span.fork_logical_start,
                span.fork_logical_end,
                "catalog record",
                true,
            )?;
            let idx = items.len();
            cnids.insert(cnid, idx);
            items.push(CatalogItem {
                cnid,
                parent_cnid,
                name,
                is_folder: record_type == 1,
                path: String::new(),
                file_type,
                file_creator,
                fd_flags,
                locked,
                data_fork,
                resource_fork,
                record_span: span,
                record_physical_spans,
            });
        }

        let Some(&root_idx) = cnids.get(&2) else {
            return Err("catalog root must be folder CNID 2 with parent CNID 1".into());
        };
        if !items[root_idx].is_folder || items[root_idx].parent_cnid != 1 {
            return Err("catalog root must be folder CNID 2 with parent CNID 1".into());
        }

        let mut paths = vec![String::new(); items.len()];
        for (i, item) in items.iter().enumerate() {
            if item.cnid == 2 {
                paths[i] = "/".to_string();
                continue;
            }
            if item.parent_cnid == 0 || item.parent_cnid == 1 {
                return Err(format!(
                    "non-root catalog CNID {} has invalid parent {}",
                    item.cnid, item.parent_cnid
                ));
            }
            let mut parts = vec![item.name.clone()];
            let mut seen = HashSet::new();
            let mut cur = item.parent_cnid;
            while cur != 2 {
                if !seen.insert(cur) {
                    return Err(format!("catalog parent cycle at CNID {cur}"));
                }
                let &pidx = cnids
                    .get(&cur)
                    .filter(|&&idx| items[idx].is_folder)
                    .ok_or_else(|| format!("catalog parent CNID {cur} is absent or not a folder"))?;
                parts.push(items[pidx].name.clone());
                cur = items[pidx].parent_cnid;
            }
            parts.reverse();
            paths[i] = format!("/{}", parts.join("/"));
        }
        for (item, path) in items.iter_mut().zip(paths) {
            item.path = path;
        }
        self.catalog_cache = Some(items.clone());
        Ok(items)
    }

    pub fn find_file_by_path<R: DiskReader>(
        &mut self,
        reader: &mut R,
        target_path: &str,
    ) -> Result<Option<CatalogItem>, String> {
        let items = self.catalog_inventory(reader)?;
        Ok(items
            .into_iter()
            .find(|item| !item.is_folder && item.path == target_path))
    }

    pub fn read_fork_fact<R: DiskReader>(
        &mut self,
        reader: &mut R,
        cnid: u32,
        fork_type: u8,
        fact: &ForkFact,
        what: &str,
    ) -> Result<Vec<u8>, String> {
        let base_fork = Fork {
            logical_size: fact.size,
            total_blocks: fact.total_blocks,
            extents: fact.extents.clone(),
        };
        let resolved = if fact.extent_coverage_full {
            base_fork
        } else {
            self.resolve_fork(reader, &base_fork, cnid, fork_type)?
        };
        self.read_fork(reader, &resolved, what)
    }

    /// Find `Mac OS ROM` inside the System Folder (blessed CNID or fallback `/System Folder/Mac OS ROM`).
    pub fn find_mac_os_rom<R: DiskReader>(
        &mut self,
        reader: &mut R,
    ) -> Result<Option<CatalogItem>, String> {
        let items = self.catalog_inventory(reader)?;
        for sys_cnid in [self.finder_system_cnid, self.finder_osx_system_cnid] {
            if sys_cnid >= 2 {
                if let Some(found) = items
                    .iter()
                    .find(|i| !i.is_folder && i.parent_cnid == sys_cnid && i.name == "Mac OS ROM")
                {
                    return Ok(Some(found.clone()));
                }
            }
        }
        Ok(items
            .into_iter()
            .find(|i| !i.is_folder && i.path == "/System Folder/Mac OS ROM"))
    }
}

pub fn btree_record_spans(data: &[u8], what: &str) -> Result<BTreeDetail, String> {
    if data.len() < 512 {
        return Err(format!("short {what} B-tree"));
    }
    let node_size = be16(data, 14 + 18)? as usize;
    if !(256..=32768).contains(&node_size) || !node_size.is_power_of_two() {
        return Err(format!("invalid {what} B-tree node size"));
    }
    if !data.len().is_multiple_of(node_size) {
        return Err(format!("truncated {what} B-tree node"));
    }
    if (data[8] as i8) != 1 {
        return Err(format!("{what} B-tree does not start with a header node"));
    }
    let header_count = be16(data, 10)? as usize;
    if header_count == 0 {
        return Err(format!("empty {what} B-tree header node"));
    }
    let h_off0 = be16(data, node_size - 2)? as usize;
    let h_off1 = be16(data, node_size - 4)? as usize;
    if h_off0 != 14 || h_off1 < 14 + 30 || h_off1 > node_size {
        return Err(format!("invalid {what} B-tree header record"));
    }
    let header = &data[14..h_off1];
    let root_node = be32(header, 2)?;
    let first_leaf = be32(header, 10)?;
    let last_leaf = be32(header, 14)?;
    let total_nodes = be32(header, 22)?;
    let declared_free = be32(header, 26)?;
    let available_nodes = (data.len() / node_size) as u32;
    if total_nodes == 0 || total_nodes > available_nodes {
        return Err(format!("invalid {what} B-tree totalNodes"));
    }

    let node_layout = |node_number: u32, required_kind: Option<i8>| -> Result<(&[u8], i8, Vec<usize>), String> {
        if node_number >= total_nodes || node_number >= available_nodes {
            return Err(format!("{what} B-tree node number outside fork"));
        }
        let start = node_number as usize * node_size;
        let node = &data[start..start + node_size];
        let kind = node[8] as i8;
        let count = be16(node, 10)? as usize;
        if count > (node_size - 14) / 2 {
            return Err(format!("invalid {what} record count"));
        }
        let mut offsets = Vec::with_capacity(count + 1);
        for i in 0..=count {
            let off = be16(node, node_size - 2 * (i + 1))? as usize;
            if off < 14 || off > node_size {
                return Err(format!("invalid {what} record offset"));
            }
            offsets.push(off);
        }
        let table_start = node_size - 2 * (count + 1);
        if offsets[0] != 14 || *offsets.last().unwrap() > table_start {
            return Err(format!("incomplete or overlapping {what} node layout"));
        }
        if offsets.windows(2).any(|w| w[0] >= w[1]) {
            return Err(format!("overlapping {what} records"));
        }
        if !matches!(kind, -1 | 0 | 1 | 2) {
            return Err(format!("invalid {what} B-tree node kind"));
        }
        if let Some(req) = required_kind {
            if kind != req {
                return Err(format!("unexpected {what} B-tree node kind"));
            }
        }
        Ok((node, kind, offsets))
    };

    let (hdr_raw, hdr_kind, hdr_offsets) = node_layout(0, Some(1))?;
    if hdr_kind != 1 || hdr_offsets.len() != 4 {
        return Err(format!("{what} header node must contain exactly three records"));
    }
    if be32(hdr_raw, 4)? != 0 {
        return Err(format!("{what} B-tree header bLink must be zero"));
    }
    if hdr_offsets[1] - hdr_offsets[0] != 106
        || hdr_offsets[2] - hdr_offsets[1] != 128
        || hdr_offsets[3] - hdr_offsets[2] != node_size - 256
    {
        return Err(format!("invalid {what} B-tree header record sizes"));
    }
    let mut bitmap = hdr_raw[hdr_offsets[2]..hdr_offsets[3]].to_vec();
    let map_capacity = node_size - 20;
    let required_bytes = (total_nodes as usize).div_ceil(8);
    let required_maps = required_bytes
        .saturating_sub(bitmap.len())
        .div_ceil(map_capacity);
    let mut seen_map = HashSet::new();
    let mut map_nodes = Vec::new();
    let mut current_map = be32(hdr_raw, 0)?;
    for _ in 0..required_maps {
        if current_map == 0 {
            return Err(format!("truncated {what} B-tree allocation bitmap"));
        }
        if !seen_map.insert(current_map) {
            return Err(format!("{what} B-tree map-node chain cycle"));
        }
        let (map_node, _, offsets) = node_layout(current_map, Some(2))?;
        if offsets.len() != 2 || offsets[1] - offsets[0] != map_capacity || be32(map_node, 4)? != 0
        {
            return Err(format!("invalid {what} B-tree map node"));
        }
        bitmap.extend_from_slice(&map_node[offsets[0]..offsets[1]]);
        map_nodes.push(current_map);
        current_map = be32(map_node, 0)?;
    }
    if current_map != 0 {
        return Err(format!("trailing {what} B-tree map node"));
    }
    if bitmap.len() * 8 < total_nodes as usize {
        return Err(format!("truncated {what} B-tree allocation bitmap"));
    }
    for bit in (total_nodes as usize)..(bitmap.len() * 8) {
        if ((bitmap[bit / 8] >> (7 - bit % 8)) & 1) != 0 {
            return Err(format!(
                "nonzero unused tail bits in {what} B-tree allocation bitmap"
            ));
        }
    }

    let is_allocated = |n: u32| -> bool {
        let b = n as usize;
        ((bitmap[b / 8] >> (7 - b % 8)) & 1) != 0
    };
    if !is_allocated(0) {
        return Err(format!("{what} B-tree header node is marked free"));
    }
    if root_node != 0 && (root_node >= total_nodes || !is_allocated(root_node)) {
        return Err(format!(
            "{what} B-tree root node is marked free or outside tree"
        ));
    }
    for n in &map_nodes {
        if !is_allocated(*n) {
            return Err(format!("{what} B-tree map node is marked free"));
        }
    }
    let actual_free = (0..total_nodes).filter(|&n| !is_allocated(n)).count() as u32;
    if actual_free != declared_free {
        return Err(format!(
            "{what} B-tree freeNodes disagrees with allocation bitmap"
        ));
    }

    let mut allocated_records: HashMap<u32, (i8, Vec<BTreeRecordSpan>)> = HashMap::new();
    for node_number in 0..total_nodes {
        if !is_allocated(node_number) {
            continue;
        }
        let (node, kind, offsets) = node_layout(
            node_number,
            if node_number == 0 { Some(1) } else { None },
        )?;
        if kind == 1 && node_number != 0 {
            return Err(format!("unexpected extra {what} B-tree header node"));
        }
        let count = offsets.len() - 1;
        let mut spans = Vec::with_capacity(count);
        for i in 0..count {
            let ls = offsets[i];
            let le = offsets[i + 1];
            let base = node_number as u64 * node_size as u64;
            spans.push(BTreeRecordSpan {
                node_number,
                node_kind: kind,
                record_index: i,
                local_start: ls,
                local_end: le,
                fork_logical_start: base + ls as u64,
                fork_logical_end: base + le as u64,
                raw: node[ls..le].to_vec(),
            });
        }
        allocated_records.insert(node_number, (kind, spans));
    }

    let empty = root_node == 0 && first_leaf == 0 && last_leaf == 0;
    if !empty && (root_node == 0 || first_leaf == 0 || last_leaf == 0) {
        return Err(format!("inconsistent nonempty {what} B-tree topology"));
    }
    if root_node != 0 {
        let root_kind = allocated_records
            .get(&root_node)
            .map(|(k, _)| *k)
            .ok_or_else(|| format!("missing root node in {what}"))?;
        if root_kind != -1 && root_kind != 0 {
            return Err(format!("invalid {what} B-tree root node kind"));
        }
        if root_kind == -1 && (first_leaf != root_node || last_leaf != root_node) {
            return Err(format!("leaf root disagrees with {what} leaf endpoints"));
        }
    }
    for (&node_num, (kind, _)) in &allocated_records {
        if *kind == 2 && !seen_map.contains(&node_num) {
            return Err(format!("unlinked {what} B-tree map node"));
        }
    }
    if (first_leaf != 0) != (last_leaf != 0) {
        return Err(format!("inconsistent {what} B-tree leaf endpoints"));
    }

    let mut out = Vec::new();
    let mut seen = HashSet::new();
    let mut current = first_leaf;
    while current != 0 {
        if !seen.insert(current) || seen.len() > total_nodes as usize {
            return Err(format!("{what} B-tree leaf chain cycle"));
        }
        if !is_allocated(current) {
            return Err(format!("{what} live leaf node is marked free"));
        }
        let (kind, recs) = allocated_records
            .get(&current)
            .ok_or_else(|| format!("missing leaf node {current}"))?;
        if *kind != -1 {
            return Err(format!("{what} leaf chain points to non-leaf node"));
        }
        out.extend(recs.iter().cloned());
        let node_start = current as usize * node_size;
        let next = be32(data, node_start)?;
        if next == 0 && current != last_leaf {
            return Err(format!(
                "{what} B-tree leaf chain ends before lastLeafNode"
            ));
        }
        current = next;
    }

    Ok(BTreeDetail {
        node_size,
        records: out,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put16(buf: &mut [u8], off: usize, v: u16) {
        buf[off..off + 2].copy_from_slice(&v.to_be_bytes());
    }
    fn put32(buf: &mut [u8], off: usize, v: u32) {
        buf[off..off + 4].copy_from_slice(&v.to_be_bytes());
    }
    fn put64(buf: &mut [u8], off: usize, v: u64) {
        buf[off..off + 8].copy_from_slice(&v.to_be_bytes());
    }

    fn build_node(node_size: usize, flink: u32, kind: i8, recs: &[&[u8]]) -> Vec<u8> {
        let mut node = vec![0u8; node_size];
        put32(&mut node, 0, flink);
        node[8] = kind as u8;
        put16(&mut node, 10, recs.len() as u16);
        let mut pos = 14usize;
        let mut offsets = vec![pos];
        for r in recs {
            node[pos..pos + r.len()].copy_from_slice(r);
            pos += r.len();
            offsets.push(pos);
        }
        for (i, off) in offsets.into_iter().enumerate() {
            put16(&mut node, node_size - 2 * (i + 1), off as u16);
        }
        node
    }

    fn header_node(node_size: usize, root: u32, first: u32, last: u32, total: u32, free: u32, alloc_mask: u8) -> Vec<u8> {
        let mut hdr = vec![0u8; 106];
        put32(&mut hdr, 2, root);
        put32(&mut hdr, 10, first);
        put32(&mut hdr, 14, last);
        put16(&mut hdr, 18, node_size as u16);
        put32(&mut hdr, 22, total);
        put32(&mut hdr, 26, free);
        let user = vec![0u8; 128];
        let mut map = vec![0u8; node_size - 256];
        map[0] = alloc_mask;
        build_node(node_size, 0, 1, &[&hdr, &user, &map])
    }

    fn catalog_folder(cnid: u32, parent: u32, name: &str) -> Vec<u8> {
        let u16_bytes = mac_roman::encode_utf16be(name);
        let key_len = 6 + u16_bytes.len();
        let pad = key_len & 1;
        let mut rec = vec![0u8; 2 + key_len + pad + 88];
        put16(&mut rec, 0, key_len as u16);
        put32(&mut rec, 2, parent);
        put16(&mut rec, 6, name.encode_utf16().count() as u16);
        rec[8..8 + u16_bytes.len()].copy_from_slice(&u16_bytes);
        let v = 2 + key_len + pad;
        put16(&mut rec, v, 1);
        put32(&mut rec, v + 8, cnid);
        rec
    }

    fn catalog_file(cnid: u32, parent: u32, name: &str, data_len: u64, data_start: u32) -> Vec<u8> {
        let u16_bytes = mac_roman::encode_utf16be(name);
        let key_len = 6 + u16_bytes.len();
        let pad = key_len & 1;
        let mut rec = vec![0u8; 2 + key_len + pad + 248];
        put16(&mut rec, 0, key_len as u16);
        put32(&mut rec, 2, parent);
        put16(&mut rec, 6, name.encode_utf16().count() as u16);
        rec[8..8 + u16_bytes.len()].copy_from_slice(&u16_bytes);
        let v = 2 + key_len + pad;
        put16(&mut rec, v, 2);
        put32(&mut rec, v + 8, cnid);
        if data_len > 0 {
            put64(&mut rec, v + 88, data_len);
            put32(&mut rec, v + 88 + 12, 1);
            put32(&mut rec, v + 88 + 16, data_start);
            put32(&mut rec, v + 88 + 20, 1);
        }
        rec
    }

    #[test]
    fn opens_synthetic_hfs_plus_volume_and_reads_mac_os_rom() {
        let bs = 4096usize;
        let total_blocks = 16usize;
        let mut vol_bytes = vec![0u8; total_blocks * bs];
        // Volume header at offset 1024
        put16(&mut vol_bytes, 1024, 0x482B);
        put16(&mut vol_bytes, 1026, 4);
        put32(&mut vol_bytes, 1024 + 40, bs as u32);
        put32(&mut vol_bytes, 1024 + 44, total_blocks as u32);
        put32(&mut vol_bytes, 1024 + 80, 10); // finderInfo[0] = System Folder CNID
        // allocation fork @ block 1 (1 block)
        put64(&mut vol_bytes, 1024 + 112, bs as u64);
        put32(&mut vol_bytes, 1024 + 112 + 12, 1);
        put32(&mut vol_bytes, 1024 + 112 + 16, 1);
        put32(&mut vol_bytes, 1024 + 112 + 20, 1);
        // extents fork @ block 2 (1 block, 1 empty header node)
        put64(&mut vol_bytes, 1024 + 192, 512);
        put32(&mut vol_bytes, 1024 + 192 + 12, 1);
        put32(&mut vol_bytes, 1024 + 192 + 16, 2);
        put32(&mut vol_bytes, 1024 + 192 + 20, 1);
        vol_bytes[2 * bs..2 * bs + 512].copy_from_slice(&header_node(512, 0, 0, 0, 1, 0, 0x80));
        // catalog fork @ block 3 (1 block, 2 nodes of 1024 bytes: header 0 + leaf 1)
        put64(&mut vol_bytes, 1024 + 272, 2048);
        put32(&mut vol_bytes, 1024 + 272 + 12, 1);
        put32(&mut vol_bytes, 1024 + 272 + 16, 3);
        put32(&mut vol_bytes, 1024 + 272 + 20, 1);
        let h0 = header_node(1024, 1, 1, 1, 2, 0, 0xC0);
        let r_root = catalog_folder(2, 1, "Vol");
        let r_sys = catalog_folder(10, 2, "System Folder");
        let r_rom = catalog_file(20, 10, "Mac OS ROM", 12, 5);
        let l1 = build_node(1024, 0, -1, &[&r_root, &r_sys, &r_rom]);
        vol_bytes[3 * bs..3 * bs + 1024].copy_from_slice(&h0);
        vol_bytes[3 * bs + 1024..3 * bs + 2048].copy_from_slice(&l1);
        vol_bytes[5 * bs..5 * bs + 12].copy_from_slice(b"NEWWORLD-ROM");

        let mut reader = BytesDiskReader::new(&vol_bytes);
        let mut vol = HfsPlusVolume::open(&mut reader, 0, (vol_bytes.len() / 512) as u64, true).unwrap();
        let rom_item = vol.find_mac_os_rom(&mut reader).unwrap().unwrap();
        assert_eq!(rom_item.path, "/System Folder/Mac OS ROM");
        let df = rom_item.data_fork.unwrap();
        let rom_data = vol
            .read_fork(
                &mut reader,
                &Fork {
                    logical_size: df.size,
                    total_blocks: df.total_blocks,
                    extents: df.extents,
                },
                "Mac OS ROM",
            )
            .unwrap();
        assert_eq!(rom_data, b"NEWWORLD-ROM");
    }

    #[test]
    fn open_rejects_huge_part_start_without_multiplication_overflow() {
        let small = vec![0u8; 4096];
        let mut reader = BytesDiskReader::new(&small);
        assert!(HfsPlusVolume::open(&mut reader, u64::MAX / SECTOR + 1, 8, false).is_err());
    }
}
