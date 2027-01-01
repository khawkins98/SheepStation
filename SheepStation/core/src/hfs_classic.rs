//! Read-only classic HFS volume, Resource Manager fork, and bounds validator.
//!
//! Clean-room port of `SheepShaver/tools/sheeplib/hfs.py`.

use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use crate::hfs_receipt::{be16, be32, checked_span, DiskReader};
use crate::mac_roman;

pub const MDB_SIG: u16 = 0x4244;
pub const HFSPLUS_SIGS: [u16; 2] = [0x482B, 0x4858];
pub const MDB_OFFSET: u64 = 1024;
pub const HFS_BLOCK_SIZE: u64 = 512;

pub const DATA_FORK: u8 = 0x00;
pub const RESOURCE_FORK: u8 = 0xFF;
pub const CATALOG_FILE_CNID: u32 = 4;

#[inline]
fn i16_at(buf: &[u8], off: usize) -> Result<i16, String> {
    buf.get(off..off + 2)
        .map(|s| i16::from_be_bytes([s[0], s[1]]))
        .ok_or_else(|| format!("short read for i16 at {off}"))
}

fn extent_record(buf: &[u8], off: usize) -> Result<Vec<(u16, u16)>, String> {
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

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileRec {
    pub parent: u32,
    pub name: String,
    pub cnid: u32,
    pub dlen: u32,
    pub rlen: u32,
    pub dext: Vec<(u16, u16)>,
    pub rext: Vec<(u16, u16)>,
    pub ftype: [u8; 4],
    pub creator: [u8; 4],
    pub fd_flags: u16,
    pub raw_name: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FolderRec {
    pub parent: u32,
    pub name: String,
    pub dirid: u32,
    pub raw_name: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum CatalogRec {
    File(FileRec),
    Folder(FolderRec),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ForkExtent {
    pub file_offset: u64,
    pub image_offset: u64,
    pub length: u64,
    pub allocated_length: u64,
    pub allocation_start: u16,
    pub allocation_blocks: u16,
}

pub fn decode_catalog_record(rec: &[u8]) -> Result<Option<CatalogRec>, String> {
    if rec.len() < 8 || rec[0] == 0 {
        return Ok(None);
    }
    let key_len = rec[0] as usize;
    let key_end = 1 + key_len;
    if key_end > rec.len() {
        return Err("catalog key extends past its B-tree record".into());
    }
    let parent = be32(rec, 2)?;
    let name_len = rec[6] as usize;
    if 7 + name_len > key_end {
        return Err("catalog name extends past its key".into());
    }
    let raw_name = rec[7..7 + name_len].to_vec();
    let name = mac_roman::decode(&raw_name);

    let dstart = key_end + (key_end & 1);
    if dstart >= rec.len() {
        return Err("catalog record has no data payload".into());
    }
    let rtype = rec[dstart];
    if rtype == 1 {
        if dstart + 10 > rec.len() {
            return Err("short HFS folder record".into());
        }
        return Ok(Some(CatalogRec::Folder(FolderRec {
            parent,
            name,
            dirid: be32(rec, dstart + 6)?,
            raw_name,
        })));
    }
    if rtype == 2 {
        if dstart + 98 > rec.len() {
            return Err("short HFS file record".into());
        }
        let mut ftype = [0u8; 4];
        let mut creator = [0u8; 4];
        ftype.copy_from_slice(&rec[dstart + 4..dstart + 8]);
        creator.copy_from_slice(&rec[dstart + 8..dstart + 12]);
        return Ok(Some(CatalogRec::File(FileRec {
            parent,
            name,
            cnid: be32(rec, dstart + 20)?,
            dlen: be32(rec, dstart + 26)?,
            rlen: be32(rec, dstart + 36)?,
            dext: extent_record(rec, dstart + 74)?,
            rext: extent_record(rec, dstart + 86)?,
            ftype,
            creator,
            fd_flags: be16(rec, dstart + 12)?,
            raw_name,
        })));
    }
    Ok(None)
}

pub struct HfsClassicVolume {
    pub base: u64,
    pub size: Option<u64>,
    pub num_allocation_blocks: u16,
    pub al_blk_siz: u32,
    pub al_bl_st: u16,
    pub raw_volname: Vec<u8>,
    pub volname: String,
    pub next_cnid: u32,
    pub file_count: u32,
    pub dir_count: u32,
    pub blessed: u32,
    pub xt_fl_size: u32,
    pub xt_ext: Vec<(u16, u16)>,
    pub ct_fl_size: u32,
    pub ct_ext: Vec<(u16, u16)>,
    overflow: Option<HashMap<(u8, u32), Vec<(u16, Vec<(u16, u16)>)>>>,
    catalog_cache: Option<(Vec<FileRec>, Vec<FolderRec>)>,
}

impl HfsClassicVolume {
    pub fn open<R: DiskReader>(
        reader: &mut R,
        base: u64,
        size: Option<u64>,
    ) -> Result<Self, String> {
        let mdb = Self::read_exact_at(reader, base, size, MDB_OFFSET, HFS_BLOCK_SIZE as usize)?;
        let sig = be16(&mdb, 0)?;
        if HFSPLUS_SIGS.contains(&sig) {
            return Err("HFS+ / HFSX is not supported by the classic-HFS reader".into());
        }
        if sig != MDB_SIG {
            return Err(format!(
                "not an HFS 'BD' volume at base {base} (signature 0x{sig:04x})"
            ));
        }
        let num_allocation_blocks = be16(&mdb, 18)?;
        let al_blk_siz = be32(&mdb, 20)?;
        let al_bl_st = be16(&mdb, 28)?;
        if al_blk_siz == 0 || !al_blk_siz.is_multiple_of(HFS_BLOCK_SIZE as u32) {
            return Err(format!(
                "invalid HFS allocation-block size {al_blk_siz} (must be a 512 multiple)"
            ));
        }
        let name_len = (mdb[36] as usize).min(27);
        let raw_volname = mdb[37..37 + name_len].to_vec();
        let volname = mac_roman::decode(&raw_volname);
        let next_cnid = be32(&mdb, 30)?;
        let file_count = be32(&mdb, 84)?;
        let dir_count = be32(&mdb, 88)?;
        let blessed = be32(&mdb, 92)?;
        let xt_fl_size = be32(&mdb, 130)?;
        let xt_ext = extent_record(&mdb, 134)?;
        let ct_fl_size = be32(&mdb, 146)?;
        let ct_ext = extent_record(&mdb, 150)?;

        Ok(Self {
            base,
            size,
            num_allocation_blocks,
            al_blk_siz,
            al_bl_st,
            raw_volname,
            volname,
            next_cnid,
            file_count,
            dir_count,
            blessed,
            xt_fl_size,
            xt_ext,
            ct_fl_size,
            ct_ext,
            overflow: None,
            catalog_cache: None,
        })
    }

    fn read_exact_at<R: DiskReader>(
        reader: &mut R,
        base: u64,
        size: Option<u64>,
        rel_offset: u64,
        length: usize,
    ) -> Result<Vec<u8>, String> {
        if let Some(sz) = size {
            checked_span(rel_offset, length as u64, sz, "HFS read")?;
        }
        reader.read_at(base + rel_offset, length, "classic HFS")
    }

    fn allocation_offset(&self, block: u16) -> u64 {
        self.al_bl_st as u64 * HFS_BLOCK_SIZE + block as u64 * self.al_blk_siz as u64
    }

    fn validate_raw_extents(&self, extents: &[(u16, u16)], label: &str) -> Result<(), String> {
        for &(start, count) in extents {
            if count == 0 {
                return Err(format!("{label} contains a zero-length extent"));
            }
            if self.num_allocation_blocks > 0
                && start as u32 + count as u32 > self.num_allocation_blocks as u32
            {
                return Err(format!(
                    "{label} extent {start}+{count} exceeds the volume's {} allocation blocks",
                    self.num_allocation_blocks
                ));
            }
        }
        Ok(())
    }

    fn read_fork_range<R: DiskReader>(
        &self,
        reader: &mut R,
        extents: &[(u16, u16)],
        fork_size: u32,
        offset: u32,
        length: u32,
    ) -> Result<Vec<u8>, String> {
        if offset as u64 + length as u64 > fork_size as u64 {
            return Err(format!(
                "fork range 0x{offset:x}+0x{length:x} exceeds size 0x{fork_size:x}"
            ));
        }
        self.validate_raw_extents(extents, "B-tree fork")?;
        let wanted_start = offset as u64;
        let wanted_end = wanted_start + length as u64;
        let mut logical = 0u64;
        let mut out = Vec::with_capacity(length as usize);
        for &(start, count) in extents {
            let allocated = count as u64 * self.al_blk_siz as u64;
            let run_start = logical;
            let run_end = logical + allocated;
            logical = run_end;
            let os = wanted_start.max(run_start);
            let oe = wanted_end.min(run_end);
            if os >= oe {
                continue;
            }
            let within = os - run_start;
            let chunk = Self::read_exact_at(
                reader,
                self.base,
                self.size,
                self.allocation_offset(start) + within,
                (oe - os) as usize,
            )?;
            out.extend_from_slice(&chunk);
            if out.len() == length as usize {
                return Ok(out);
            }
        }
        Err("B-tree fork extents do not cover the requested range".into())
    }

    fn btree_leaves<R: DiskReader>(
        &self,
        reader: &mut R,
        extents: &[(u16, u16)],
        file_size: u32,
    ) -> Result<Vec<Vec<u8>>, String> {
        if file_size == 0 {
            return Ok(Vec::new());
        }
        if (file_size as u64) < HFS_BLOCK_SIZE {
            return Err("HFS B-tree is smaller than its header node".into());
        }
        let header_prefix =
            self.read_fork_range(reader, extents, file_size, 0, HFS_BLOCK_SIZE as u32)?;
        if header_prefix.len() < 34 {
            return Err("short HFS B-tree header".into());
        }
        let node_size = be16(&header_prefix, 14 + 18)? as u32;
        let first_leaf = be32(&header_prefix, 14 + 10)?;
        let last_leaf = be32(&header_prefix, 14 + 14)?;
        if (node_size as u64) < HFS_BLOCK_SIZE
            || node_size > 32768
            || !node_size.is_power_of_two()
        {
            return Err(format!("unsafe HFS B-tree node size {node_size}"));
        }
        let node_count = file_size.div_ceil(node_size);
        let mut node = first_leaf;
        let mut seen = HashSet::new();
        let mut records = Vec::new();
        while node != 0 {
            if !seen.insert(node) {
                return Err(format!("cycle in HFS B-tree leaf chain at node {node}"));
            }
            if node >= node_count || (node as u64 + 1) * node_size as u64 > file_size as u64 {
                return Err(format!(
                    "HFS B-tree leaf node {node} lies outside the file"
                ));
            }
            let nd =
                self.read_fork_range(reader, extents, file_size, node * node_size, node_size)?;
            let flink = be32(&nd, 0)?;
            let kind = nd[8] as i8;
            let nrec = be16(&nd, 10)? as usize;
            if kind != -1 {
                return Err(format!("HFS B-tree leaf chain points to node kind {kind}"));
            }
            let ns = node_size as usize;
            if nrec > (ns - 14) / 2 {
                return Err(format!("unsafe HFS B-tree record count {nrec}"));
            }
            let mut offsets = Vec::with_capacity(nrec + 1);
            for i in 0..=nrec {
                offsets.push(be16(&nd, ns - 2 * (i + 1))? as usize);
            }
            if offsets.windows(2).any(|w| w[0] > w[1])
                || offsets[0] < 14
                || *offsets.last().unwrap() > ns - 2 * (nrec + 1)
            {
                return Err("invalid HFS B-tree record-offset table".into());
            }
            for w in offsets.windows(2) {
                if w[1] <= w[0] {
                    return Err("empty or reversed HFS B-tree record".into());
                }
                records.push(nd[w[0]..w[1]].to_vec());
            }
            if node == last_leaf {
                if flink != 0 {
                    return Err("last HFS B-tree leaf has a non-zero forward link".into());
                }
                return Ok(records);
            }
            node = flink;
        }
        if first_leaf != 0 {
            return Err("HFS B-tree leaf chain ended before its declared last leaf".into());
        }
        Ok(records)
    }

    fn load_extents_overflow<R: DiskReader>(&mut self, reader: &mut R) -> Result<(), String> {
        if self.overflow.is_some() {
            return Ok(());
        }
        let mut map: HashMap<(u8, u32), Vec<(u16, Vec<(u16, u16)>)>> = HashMap::new();
        if self.xt_fl_size == 0 {
            self.overflow = Some(map);
            return Ok(());
        }
        let initial_cap: u64 = self
            .xt_ext
            .iter()
            .map(|&(_, c)| c as u64)
            .sum::<u64>()
            * self.al_blk_siz as u64;
        if initial_cap < self.xt_fl_size as u64 {
            return Err(
                "extents-overflow file exceeds the extents recorded in the MDB; self-overflow bootstrap is unsupported".into(),
            );
        }
        let leaves = self.btree_leaves(reader, &self.xt_ext, self.xt_fl_size)?;
        for rec in leaves {
            if rec.len() < 20 || rec[0] != 7 {
                continue;
            }
            let fork_type = rec[1];
            let file_cnid = be32(&rec, 2)?;
            let file_block = be16(&rec, 6)?;
            let exts = extent_record(&rec, 8)?;
            if !exts.is_empty() {
                map.entry((fork_type, file_cnid))
                    .or_default()
                    .push((file_block, exts));
            }
        }
        self.overflow = Some(map);
        Ok(())
    }

    fn complete_raw_extents<R: DiskReader>(
        &mut self,
        reader: &mut R,
        file_cnid: u32,
        fork_type: u8,
        initial: &[(u16, u16)],
        size: u32,
    ) -> Result<Vec<(u16, u16)>, String> {
        if size == 0 {
            return Ok(Vec::new());
        }
        let required = size.div_ceil(self.al_blk_siz);
        let mut extents = initial.to_vec();
        let mut covered: u32 = extents.iter().map(|&(_, c)| c as u32).sum();
        if covered < required {
            self.load_extents_overflow(reader)?;
            let mut records = self
                .overflow
                .as_ref()
                .and_then(|m| m.get(&(fork_type, file_cnid)))
                .cloned()
                .unwrap_or_default();
            records.sort_by_key(|(fb, _)| *fb);
            for (file_block, more) in records {
                if covered >= required {
                    break;
                }
                if file_block as u32 != covered {
                    return Err(format!(
                        "extent chain for CNID {file_cnid} fork 0x{fork_type:02x} jumps from file block {covered} to {file_block}"
                    ));
                }
                let added: u32 = more.iter().map(|&(_, c)| c as u32).sum();
                extents.extend(more);
                covered += added;
            }
        }
        if covered < required {
            return Err(format!(
                "extent chain for CNID {file_cnid} covers {covered} allocation blocks; {required} required"
            ));
        }
        self.validate_raw_extents(&extents, &format!("CNID {file_cnid} fork"))?;
        Ok(extents)
    }

    pub fn catalog_records<R: DiskReader>(
        &mut self,
        reader: &mut R,
    ) -> Result<(Vec<FileRec>, Vec<FolderRec>), String> {
        if let Some(cached) = &self.catalog_cache {
            return Ok(cached.clone());
        }
        let ct_ext = self.ct_ext.clone();
        let ct_fl_size = self.ct_fl_size;
        let extents =
            self.complete_raw_extents(reader, CATALOG_FILE_CNID, DATA_FORK, &ct_ext, ct_fl_size)?;
        let mut files = Vec::new();
        let mut folders = Vec::new();
        for rec in self.btree_leaves(reader, &extents, ct_fl_size)? {
            if let Some(decoded) = decode_catalog_record(&rec)? {
                match decoded {
                    CatalogRec::File(f) => files.push(f),
                    CatalogRec::Folder(d) => folders.push(d),
                }
            }
        }
        self.catalog_cache = Some((files.clone(), folders.clone()));
        Ok((files, folders))
    }

    pub fn path_of<R: DiskReader>(
        &mut self,
        reader: &mut R,
        parent_init: u32,
        name_init: &str,
    ) -> Result<Vec<String>, String> {
        let (_, folders) = self.catalog_records(reader)?;
        let by_id: HashMap<u32, FolderRec> = folders.into_iter().map(|f| (f.dirid, f)).collect();
        let mut names = vec![name_init.to_string()];
        let mut parent = parent_init;
        let mut seen = HashSet::new();
        while parent != 0 && parent != 1 && parent != 2 {
            if !seen.insert(parent) {
                return Err(format!("cycle in catalog parent chain at CNID {parent}"));
            }
            let folder = by_id.get(&parent).ok_or_else(|| {
                format!("catalog parent CNID {parent} does not resolve to a folder")
            })?;
            names.push(folder.name.clone());
            parent = folder.parent;
        }
        names.reverse();
        Ok(names)
    }

    pub fn find_files<R: DiskReader>(
        &mut self,
        reader: &mut R,
        file_type: Option<&[u8; 4]>,
        creator: Option<&[u8; 4]>,
    ) -> Result<Vec<FileRec>, String> {
        let (files, _) = self.catalog_records(reader)?;
        Ok(files
            .into_iter()
            .filter(|r| {
                file_type.is_none_or(|t| &r.ftype == t)
                    && creator.is_none_or(|c| &r.creator == c)
            })
            .collect())
    }

    pub fn read_fork<R: DiskReader>(
        &mut self,
        reader: &mut R,
        record: &FileRec,
        resource: bool,
    ) -> Result<Vec<u8>, String> {
        let fork_type = if resource { RESOURCE_FORK } else { DATA_FORK };
        let size = if resource { record.rlen } else { record.dlen };
        let initial = if resource { &record.rext } else { &record.dext };
        let raw = self.complete_raw_extents(reader, record.cnid, fork_type, initial, size)?;
        let mut remaining = size as usize;
        let mut out = Vec::with_capacity(remaining);
        for (start, count) in raw {
            if remaining == 0 {
                break;
            }
            // Read only what the fork still needs. An extent's on-disk block count is
            // untrusted and can span the whole image, so reading it whole would allocate
            // gigabytes to return a few megabytes.
            let allocated = (count as usize * self.al_blk_siz as usize).min(remaining);
            let chunk = Self::read_exact_at(
                reader,
                self.base,
                self.size,
                self.allocation_offset(start),
                allocated,
            )?;
            let take = remaining.min(chunk.len());
            out.extend_from_slice(&chunk[..take]);
            remaining -= take;
        }
        if remaining > 0 {
            return Err(format!(
                "fork extents are {remaining} bytes short of logical size {size}"
            ));
        }
        Ok(out)
    }

    pub fn find_mac_os_rom<R: DiskReader>(&mut self, reader: &mut R) -> Result<Option<FileRec>, String> {
        let (files, _) = self.catalog_records(reader)?;
        if self.blessed != 0 {
            if let Some(found) = files
                .iter()
                .find(|f| f.parent == self.blessed && f.name == "Mac OS ROM")
            {
                return Ok(Some(found.clone()));
            }
        }
        for f in files {
            if f.name == "Mac OS ROM" {
                let p = self.path_of(reader, f.parent, &f.name)?;
                if p == ["System Folder", "Mac OS ROM"] {
                    return Ok(Some(f));
                }
            }
        }
        Ok(None)
    }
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

/// Parsed 16-byte classic Mac OS Resource Manager fork header.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ResourceForkHeader {
    pub data_off: usize,
    pub map_off: usize,
    pub data_len: usize,
    pub map_len: usize,
}

/// Validate a 16-byte Resource Manager fork header against the total fork length.
pub fn parse_resource_fork_header(
    header: &[u8],
    fork_len: usize,
) -> Result<ResourceForkHeader, String> {
    if header.len() < 16 || fork_len < 16 {
        return Err("resource fork is empty or truncated".into());
    }
    let data_off = be32(header, 0)? as usize;
    let map_off = be32(header, 4)? as usize;
    let data_len = be32(header, 8)? as usize;
    let map_len = be32(header, 12)? as usize;
    if data_off.checked_add(data_len).is_none_or(|e| e > fork_len)
        || map_off.checked_add(map_len).is_none_or(|e| e > fork_len)
        || map_len < 30
    {
        return Err("resource fork header points outside the fork".into());
    }
    Ok(ResourceForkHeader {
        data_off,
        map_off,
        data_len,
        map_len,
    })
}

/// One resource reference parsed from a classic Mac OS Resource Manager map.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ResourceMapEntry {
    pub rtype: String,
    pub id: i16,
    pub attrs: u8,
    pub data_rel_off: usize,
}

/// Parse a classic Mac OS Resource Manager map without needing the data area loaded.
/// Enforces disjoint reference lists and verifies each 4-byte length header lies inside `data_len`.
pub fn parse_resource_map_entries(
    rmap: &[u8],
    data_len: usize,
) -> Result<Vec<ResourceMapEntry>, String> {
    if rmap.len() < 30 {
        return Err("resource fork header points outside the fork".into());
    }
    let type_list_off = be16(rmap, 24)? as usize;
    if type_list_off + 2 > rmap.len() {
        return Err("resource map type list extends past map".into());
    }
    let n_types = be16(rmap, type_list_off)?;
    let num_types = ((n_types as usize).wrapping_add(1)) & 0xFFFF;
    let mut entries = Vec::new();
    let mut claimed_ref_lists = BTreeMap::new();
    for i in 0..num_types {
        let entry_off = type_list_off + 2 + 8 * i;
        if entry_off + 8 > rmap.len() {
            return Err("truncated resource type list".into());
        }
        let rtype = mac_roman::decode(&rmap[entry_off..entry_off + 4]);
        let count = be16(rmap, entry_off + 4)? as usize;
        let ref_off = be16(rmap, entry_off + 6)? as usize;
        let refs_start = type_list_off + ref_off;
        claim_ref_list(&mut claimed_ref_lists, refs_start, refs_start + 12 * (count + 1))?;
        for j in 0..=count {
            let ref_entry = type_list_off + ref_off + 12 * j;
            if ref_entry + 12 > rmap.len() {
                return Err("truncated resource ref list".into());
            }
            let rid = i16_at(rmap, ref_entry)?;
            let attr_off = be32(rmap, ref_entry + 4)?;
            let attrs = (attr_off >> 24) as u8;
            let data_rel_off = (attr_off & 0xFF_FFFF) as usize;
            if data_rel_off.checked_add(4).is_none_or(|e| e > data_len) {
                return Err("resource entry header runs past data area".into());
            }
            entries.push(ResourceMapEntry {
                rtype: rtype.clone(),
                id: rid,
                attrs,
                data_rel_off,
            });
        }
    }
    Ok(entries)
}

/// Parse a classic Mac OS Resource Manager fork into `(type, id) -> (attributes, body)`.
pub fn parse_resource_fork(
    fork: &[u8],
) -> Result<BTreeMap<(String, i16), (u8, Vec<u8>)>, String> {
    let hdr = parse_resource_fork_header(fork, fork.len())?;
    let rmap = &fork[hdr.map_off..hdr.map_off + hdr.map_len];
    let entries = parse_resource_map_entries(rmap, hdr.data_len)?;
    let mut out = BTreeMap::new();
    // Every reference copies its body, and nothing in the format stops many references (or
    // many type entries sharing one reference list) from naming the same body. A well-formed
    // fork never references more body bytes than its data area holds, so the data length is
    // the budget: without it a map of about 1 KiB can request tens of GiB and abort the app.
    let mut body_budget = hdr.data_len;
    for entry in entries {
        let body_at = hdr.data_off + entry.data_rel_off;
        let length = be32(fork, body_at)? as usize;
        if body_at + 4 + length > hdr.data_off + hdr.data_len {
            return Err(format!(
                "resource {:?} {} runs past the data area",
                entry.rtype, entry.id
            ));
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
        out.insert(
            (entry.rtype, entry.id),
            (entry.attrs, fork[body_at + 4..body_at + 4 + length].to_vec()),
        );
    }
    Ok(out)
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VersInfo {
    pub major: u8,
    pub minor: u8,
    pub bug: u8,
    pub stage: u8,
    pub non_rel_rev: u8,
    pub country_code: u16,
    pub short_version: String,
    pub long_version: String,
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

pub fn parse_vers_resource(data: &[u8]) -> Result<VersInfo, String> {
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
        return Err("truncated 'vers' short version string".into());
    }
    let short_version = mac_roman::decode(&data[7..7 + short_len]);
    let long_off = 7 + short_len;
    let long_version = if long_off < data.len() {
        let long_len = data[long_off] as usize;
        if long_off + 1 + long_len <= data.len() {
            mac_roman::decode(&data[long_off + 1..long_off + 1 + long_len])
        } else {
            String::new()
        }
    } else {
        String::new()
    };
    Ok(VersInfo {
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

/// Verify APM / HFS+ / bare-HFS volume extents fit inside logical file size
/// (port of `sheeplib/hfs.py::validate_image_bounds`).
pub fn validate_image_bounds(path: &Path) -> Result<(), String> {
    validate_install_bounds(path, None)
}

// A newly grafted installer target has no MDB until Finder initializes it.
// A zero signature alone could be a corrupt volume. Check every byte of
// the declared trailing target, only on the installer boot path.
fn entirely_blank(fp: &mut File, start: u64, mut len: u64) -> Result<bool, String> {
    fp.seek(SeekFrom::Start(start)).map_err(|e| e.to_string())?;
    let mut buffer = vec![0u8; 1024 * 1024];
    while len > 0 {
        let n = len.min(buffer.len() as u64) as usize;
        fp.read_exact(&mut buffer[..n]).map_err(|e| e.to_string())?;
        if buffer[..n].iter().any(|b| *b != 0) {
            return Ok(false);
        }
        len -= n as u64;
    }
    Ok(true)
}

pub(crate) fn validate_install_bounds(path: &Path, blank_target: Option<u32>) -> Result<(), String> {
    let meta = std::fs::metadata(path).map_err(|e| format!("cannot stat media: {e}"))?;
    if !meta.is_file() {
        return Err(format!("media is not a regular file: {}", path.display()));
    }
    let st_size = meta.len();
    let mut fp = File::open(path).map_err(|e| format!("cannot read media: {e}"))?;
    if st_size >= HFS_BLOCK_SIZE {
        fp.seek(SeekFrom::Start(st_size - HFS_BLOCK_SIZE))
            .map_err(|e| e.to_string())?;
        let mut trailer = [0u8; 4];
        fp.read_exact(&mut trailer).map_err(|e| e.to_string())?;
        if &trailer == b"koly" {
            return Ok(());
        }
    }
    if st_size < 1536 {
        return Err(format!(
            "image truncated ({st_size} bytes; need at least 1536)"
        ));
    }
    fp.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    let mut sig0 = [0u8; 2];
    fp.read_exact(&mut sig0).map_err(|e| e.to_string())?;
    if &sig0 == b"ER" {
        let mut entry1 = [0u8; 512];
        fp.seek(SeekFrom::Start(HFS_BLOCK_SIZE))
            .map_err(|e| e.to_string())?;
        fp.read_exact(&mut entry1).map_err(|e| e.to_string())?;
        if &entry1[..2] != b"PM" {
            return Err("invalid APM entry 1".into());
        }
        let map_count = be32(&entry1, 4)?;
        if map_count == 0 || map_count > 256 {
            return Err(format!("invalid APM pmMapBlkCnt {map_count}"));
        }
        let mut previous_end = (map_count as u64 + 1) * HFS_BLOCK_SIZE;
        for idx in 1..=map_count.min(63) {
            let entry_off = idx as u64 * HFS_BLOCK_SIZE;
            if entry_off + HFS_BLOCK_SIZE > st_size {
                return Err(format!("truncated APM entry {idx}"));
            }
            let mut entry = [0u8; 512];
            fp.seek(SeekFrom::Start(entry_off))
                .map_err(|e| e.to_string())?;
            fp.read_exact(&mut entry).map_err(|e| e.to_string())?;
            if &entry[..2] != b"PM" {
                return Err(format!("invalid APM entry {idx}"));
            }
            let ptype = mac_roman::decode_cstr_latin1(&entry[48..80]);
            let start = be32(&entry, 8)? as u64 * HFS_BLOCK_SIZE;
            let blk_cnt = be32(&entry, 12)? as u64;
            let part_bytes = blk_cnt * HFS_BLOCK_SIZE;
            if ptype == "Apple_HFS" || ptype == "Apple_HFSX" {
                if blk_cnt == 0 || start.saturating_add(part_bytes) > st_size {
                    return Err(format!(
                        "APM {ptype} partition {idx} extent {} exceeds file size {st_size}",
                        start.saturating_add(part_bytes)
                    ));
                }
                if blank_target == Some(idx)
                    && idx == map_count
                    // A graft exposes every target block, starting at offset zero.
                    && be32(&entry, crate::apm::PM_MAP_CNT)? == map_count
                    && be32(&entry, crate::apm::PM_LG_DATA)? == 0
                    && u64::from(be32(&entry, crate::apm::PM_DATA_CNT)?) == blk_cnt
                    && ptype == "Apple_HFS"
                    && be32(&entry, crate::apm::PM_STATUS)? == crate::apm::STATUS_WRITABLE
                    && start >= previous_end
                    && start + part_bytes == st_size
                    && (crate::media_ops::MIN_BLANK_BYTES..=crate::media_ops::MAX_BLANK_BYTES)
                        .contains(&part_bytes)
                    && entirely_blank(&mut fp, start, part_bytes)?
                {
                    continue;
                }
                validate_volume_bounds(&mut fp, start, st_size, true, true)
                    .map_err(|detail| format!("APM partition {idx}: {detail}"))?;
            }
            previous_end = previous_end.max(start + part_bytes);
        }
        return Ok(());
    }
    validate_volume_bounds(&mut fp, 0, st_size, true, false)
}

fn validate_volume_bounds(
    fp: &mut File,
    start: u64,
    st_size: u64,
    allow_embed: bool,
    require_sig: bool,
) -> Result<(), String> {
    if start + 1536 > st_size {
        return Err(format!(
            "volume header at 0x{:x} extends past EOF ({st_size})",
            start + 1024
        ));
    }
    fp.seek(SeekFrom::Start(start + MDB_OFFSET))
        .map_err(|e| e.to_string())?;
    let mut hdr = [0u8; 512];
    fp.read_exact(&mut hdr).map_err(|e| e.to_string())?;
    let sig = be16(&hdr, 0)?;
    if HFSPLUS_SIGS.contains(&sig) {
        let block_size = be32(&hdr, 40)? as u64;
        let total_blocks = be32(&hdr, 44)? as u64;
        if block_size == 0 || !block_size.is_multiple_of(HFS_BLOCK_SIZE) {
            return Err(format!("invalid HFS+ blockSize {block_size}"));
        }
        let needed = start.saturating_add(total_blocks.saturating_mul(block_size));
        if needed > st_size {
            return Err(format!(
                "HFS+ extent {needed} exceeds file size {st_size}"
            ));
        }
        return Ok(());
    }
    if sig == MDB_SIG {
        let vbm_st = be16(&hdr, 14)? as u64;
        let nm_al_blks = be16(&hdr, 18)? as usize;
        let al_blk_siz = be32(&hdr, 20)? as u64;
        let al_bl_st = be16(&hdr, 28)? as u64;
        let embed_sig = be16(&hdr, 124)?;
        let embed_start = be16(&hdr, 126)? as u64;
        if al_blk_siz == 0 || !al_blk_siz.is_multiple_of(HFS_BLOCK_SIZE) {
            return Err(format!("invalid HFS drAlBlkSiz {al_blk_siz}"));
        }
        let al_start = start + al_bl_st * HFS_BLOCK_SIZE;
        if al_start > st_size {
            return Err(format!(
                "HFS allocation start 0x{al_start:x} exceeds file size {st_size}"
            ));
        }
        if HFSPLUS_SIGS.contains(&embed_sig) {
            if !allow_embed {
                return Err("nested HFS wrapper-in-wrapper is invalid".into());
            }
            let embed_off = al_start + embed_start * al_blk_siz;
            if embed_off + 1536 > st_size {
                return Err(format!(
                    "embedded HFS+ header at 0x{:x} exceeds file size {st_size}",
                    embed_off + 1024
                ));
            }
            fp.seek(SeekFrom::Start(embed_off + MDB_OFFSET))
                .map_err(|e| e.to_string())?;
            let mut ehdr = [0u8; 512];
            fp.read_exact(&mut ehdr).map_err(|e| e.to_string())?;
            if be16(&ehdr, 0)? == MDB_SIG {
                return Err("nested HFS wrapper-in-wrapper is invalid".into());
            }
            return validate_volume_bounds(fp, embed_off, st_size, false, true);
        }
        if embed_sig == MDB_SIG {
            return Err("nested HFS wrapper-in-wrapper is invalid".into());
        }
        let vbm_off = start + vbm_st * HFS_BLOCK_SIZE;
        let vbm_bytes = nm_al_blks.div_ceil(8);
        if vbm_off + vbm_bytes as u64 > st_size {
            return Err(format!(
                "HFS volume bitmap 0x{vbm_off:x}+{vbm_bytes} exceeds file size {st_size}"
            ));
        }
        fp.seek(SeekFrom::Start(vbm_off)).map_err(|e| e.to_string())?;
        let mut vbm = vec![0u8; vbm_bytes];
        fp.read_exact(&mut vbm).map_err(|e| e.to_string())?;
        let mut used_blocks = 0u64;
        for bit in (0..nm_al_blks).rev() {
            if (vbm[bit >> 3] & (0x80 >> (bit & 7))) != 0 {
                used_blocks = (bit + 1) as u64;
                break;
            }
        }
        let needed = al_start + used_blocks * al_blk_siz;
        if needed > st_size {
            return Err(format!(
                "HFS allocated extent {needed} exceeds file size {st_size}"
            ));
        }
        return Ok(());
    }
    if require_sig {
        return Err(format!("unexpected volume signature 0x{sig:04x}"));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hfs_receipt::BytesDiskReader;

    fn put16(buf: &mut [u8], off: usize, v: u16) {
        buf[off..off + 2].copy_from_slice(&v.to_be_bytes());
    }
    fn put32(buf: &mut [u8], off: usize, v: u32) {
        buf[off..off + 4].copy_from_slice(&v.to_be_bytes());
    }

    #[test]
    fn resource_fork_rejects_references_exceeding_the_data_area() {
        // Two references with distinct ids naming the same 1 KiB body: the map asks for
        // twice the bytes the data area holds.
        let body = vec![0xAAu8; 1024];
        let mut data = Vec::new();
        data.extend_from_slice(&(body.len() as u32).to_be_bytes());
        data.extend_from_slice(&body);

        let mut rmap = vec![0u8; 28 + 2 + 8 + 12 * 2];
        let rmap_len = rmap.len() as u16;
        put16(&mut rmap, 24, 28);
        put16(&mut rmap, 26, rmap_len);
        put16(&mut rmap, 28, 0); // 1 type - 1
        rmap[30..34].copy_from_slice(b"DATA");
        put16(&mut rmap, 34, 1); // 2 items - 1
        put16(&mut rmap, 36, 10);
        for (slot, id) in [(38usize, 1u16), (50, 2)] {
            put16(&mut rmap, slot, id);
            put16(&mut rmap, slot + 2, 0xFFFF);
            put32(&mut rmap, slot + 4, 0); // both at data offset 0
        }

        let doff = 256u32;
        let mut fork = vec![0u8; doff as usize];
        put32(&mut fork, 0, doff);
        put32(&mut fork, 4, doff + data.len() as u32);
        put32(&mut fork, 8, data.len() as u32);
        put32(&mut fork, 12, rmap.len() as u32);
        fork.extend_from_slice(&data);
        fork.extend_from_slice(&rmap);

        let err = parse_resource_fork(&fork).unwrap_err();
        assert!(err.contains("more body bytes"), "{err}");
    }

    /// A fork whose data area is one empty body (a bare length word) and whose map has
    /// `types` type entries all naming one shared list of `refs` references to that body.
    fn fork_with_shared_empty_refs(types: usize, refs: usize) -> Vec<u8> {
        let data = 0u32.to_be_bytes().to_vec();
        let refs_at = 2 + 8 * types; // relative to the type list
        let mut rmap = vec![0u8; 28 + refs_at + 12 * refs];
        let rmap_len = rmap.len() as u16;
        put16(&mut rmap, 24, 28);
        put16(&mut rmap, 26, rmap_len);
        put16(&mut rmap, 28, (types - 1) as u16);
        for t in 0..types {
            let at = 30 + 8 * t;
            rmap[at..at + 4].copy_from_slice(format!("T{t:03}").as_bytes());
            put16(&mut rmap, at + 4, (refs - 1) as u16);
            put16(&mut rmap, at + 6, refs_at as u16);
        }
        for r in 0..refs {
            let at = 28 + refs_at + 12 * r;
            put16(&mut rmap, at, r as u16);
            put16(&mut rmap, at + 2, 0xFFFF);
            put32(&mut rmap, at + 4, 0);
        }
        let doff = 256u32;
        let mut fork = vec![0u8; doff as usize];
        put32(&mut fork, 0, doff);
        put32(&mut fork, 4, doff + data.len() as u32);
        put32(&mut fork, 8, data.len() as u32);
        put32(&mut fork, 12, rmap.len() as u32);
        fork.extend_from_slice(&data);
        fork.extend_from_slice(&rmap);
        fork
    }

    #[test]
    fn resource_fork_rejects_two_references_to_one_empty_body() {
        // A zero-length body still occupies its 4-byte length word, so two references to
        // it claim more of the data area than exists.
        assert!(parse_resource_fork(&fork_with_shared_empty_refs(1, 1)).is_ok());
        assert!(parse_resource_fork(&fork_with_shared_empty_refs(1, 2)).is_err());
    }

    #[test]
    fn resource_fork_rejects_types_sharing_one_reference_list() {
        let err = parse_resource_fork(&fork_with_shared_empty_refs(50, 1)).unwrap_err();
        assert!(err.contains("share"), "{err}");
    }

    #[test]
    fn parses_resource_fork_and_vers_resource() {
        let mut ver_body = vec![0x09, 0x22, 0x80, 0x00, 0x00, 0x00];
        let short = b"9.2.2";
        ver_body.push(short.len() as u8);
        ver_body.extend_from_slice(short);

        let mut data = Vec::new();
        data.extend_from_slice(&(ver_body.len() as u32).to_be_bytes());
        data.extend_from_slice(&ver_body);

        let mut rmap = vec![0u8; 28 + 2 + 8 + 12];
        let rmap_len = rmap.len() as u16;
        put16(&mut rmap, 24, 28);
        put16(&mut rmap, 26, rmap_len);
        put16(&mut rmap, 28, 0); // 1 type - 1
        rmap[30..34].copy_from_slice(b"vers");
        put16(&mut rmap, 34, 0); // 1 item - 1
        put16(&mut rmap, 36, 10); // ref offset from type list
        put16(&mut rmap, 38, 1); // id = 1
        put16(&mut rmap, 40, 0xFFFF);
        put32(&mut rmap, 42, 0); // attr=0, data_off=0

        let doff = 256u32;
        let moff = doff + data.len() as u32;
        let mut fork = vec![0u8; doff as usize];
        put32(&mut fork, 0, doff);
        put32(&mut fork, 4, moff);
        put32(&mut fork, 8, data.len() as u32);
        put32(&mut fork, 12, rmap.len() as u32);
        fork.extend_from_slice(&data);
        fork.extend_from_slice(&rmap);

        let parsed = parse_resource_fork(&fork).unwrap();
        let (attr, body) = parsed.get(&("vers".to_string(), 1)).unwrap();
        assert_eq!(*attr, 0);
        let vers = parse_vers_resource(body).unwrap();
        assert_eq!(vers.major, 9);
        assert_eq!(vers.minor, 2);
        assert_eq!(vers.bug, 2);
        assert_eq!(vers.short_version, "9.2.2");
    }

    #[test]
    fn opens_classic_hfs_mdb_and_reads_file_fork() {
        let mut vol = vec![0u8; 32 * 512];
        put16(&mut vol, 1024, MDB_SIG);
        put16(&mut vol, 1024 + 18, 16); // 16 allocation blocks
        put32(&mut vol, 1024 + 20, 512); // 512 byte blocks
        put16(&mut vol, 1024 + 28, 6); // alBlSt = sector 6
        vol[1024 + 36] = 6;
        vol[1024 + 37..1024 + 43].copy_from_slice(b"BootHD");
        put32(&mut vol, 1024 + 92, 10); // blessed folder
        // catalog @ alloc block 0 (2 blocks = 1024B)
        put32(&mut vol, 1024 + 146, 1024);
        put16(&mut vol, 1024 + 150, 0);
        put16(&mut vol, 1024 + 152, 2);

        let cat_off = 6 * 512;
        // B-tree header node (node 0)
        vol[cat_off + 8] = 1;
        put16(&mut vol, cat_off + 10, 3);
        put16(&mut vol, cat_off + 14 + 18, 512);
        put32(&mut vol, cat_off + 14 + 10, 1);
        put32(&mut vol, cat_off + 14 + 14, 1);
        put16(&mut vol, cat_off + 510, 14);
        put16(&mut vol, cat_off + 508, 120);
        put16(&mut vol, cat_off + 506, 248);
        put16(&mut vol, cat_off + 504, 504);

        // Leaf node (node 1) with folder 10 ("System Folder") and file ("Mac OS ROM")
        let leaf = cat_off + 512;
        vol[leaf + 8] = 0xFF;
        put16(&mut vol, leaf + 10, 2);
        // rec 0: folder key (len 19 = 1 + 4 + 1 + 13)
        let r0 = leaf + 14;
        let fname = b"System Folder";
        vol[r0] = (6 + fname.len()) as u8;
        put32(&mut vol, r0 + 2, 2);
        vol[r0 + 6] = fname.len() as u8;
        vol[r0 + 7..r0 + 7 + fname.len()].copy_from_slice(fname);
        let d0 = r0 + 1 + vol[r0] as usize + ((1 + vol[r0] as usize) & 1);
        vol[d0] = 1;
        put32(&mut vol, d0 + 6, 10);

        // rec 1: file "Mac OS ROM" @ alloc block 3, 10 bytes
        let r1 = d0 + 12;
        let rom_name = b"Mac OS ROM";
        vol[r1] = (6 + rom_name.len()) as u8;
        put32(&mut vol, r1 + 2, 10);
        vol[r1 + 6] = rom_name.len() as u8;
        vol[r1 + 7..r1 + 7 + rom_name.len()].copy_from_slice(rom_name);
        let d1 = r1 + 1 + vol[r1] as usize + ((1 + vol[r1] as usize) & 1);
        vol[d1] = 2;
        put32(&mut vol, d1 + 20, 42);
        put32(&mut vol, d1 + 26, 10);
        put16(&mut vol, d1 + 74, 3);
        put16(&mut vol, d1 + 76, 1);
        let r_end = d1 + 98;

        put16(&mut vol, leaf + 510, (r0 - leaf) as u16);
        put16(&mut vol, leaf + 508, (r1 - leaf) as u16);
        put16(&mut vol, leaf + 506, (r_end - leaf) as u16);

        let payload_off = (6 + 3) * 512;
        vol[payload_off..payload_off + 10].copy_from_slice(b"HELLO-922!");

        let mut reader = BytesDiskReader::new(&vol);
        let mut hfs = HfsClassicVolume::open(&mut reader, 0, Some(vol.len() as u64)).unwrap();
        assert_eq!(hfs.volname, "BootHD");
        let rom = hfs.find_mac_os_rom(&mut reader).unwrap().unwrap();
        let data = hfs.read_fork(&mut reader, &rom, false).unwrap();
        assert_eq!(data, b"HELLO-922!");
    }
}
