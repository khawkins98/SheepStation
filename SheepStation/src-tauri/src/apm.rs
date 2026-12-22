//! Apple Partition Map (APM) inspection and editing library.
//!
//! Clean-room port of `SheepShaver/tools/apm.py` and `apm-tool`.

use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

use crate::mac_roman;

pub const BS: usize = 512;
pub const MAX_MAP_ENTRIES: usize = 4096;
pub const MAX_GRAFT_SLACK_BYTES: u64 = 16 * 1024 * 1024;
pub const DDM_SIG: u16 = 0x4552; // 'ER'
pub const PM_SIG: u16 = 0x504D; // 'PM'
pub const LK_SIG: u16 = 0x4C4B; // 'LK'
pub const BD_SIG: u16 = 0x4244; // 'BD'

pub const STATUS_WRITABLE_BIT: u32 = 0x20;
pub const STATUS_LOCKED: u32 = 0x4000_0057;
pub const STATUS_WRITABLE: u32 = 0x4000_0077;

pub const PM_MAP_CNT: usize = 0x04;
pub const PM_PY_START: usize = 0x08;
pub const PM_BLK_CNT: usize = 0x0C;
pub const PM_NAME: usize = 0x10;
pub const PM_TYPE: usize = 0x30;
pub const PM_LG_DATA: usize = 0x50;
pub const PM_DATA_CNT: usize = 0x54;
pub const PM_STATUS: usize = 0x58;
pub const NAME_LEN: usize = 32;

pub const PM_LG_BOOT: usize = 0x5C;
pub const PM_BOOT_SIZE: usize = 0x60;
pub const PM_BOOT_ADDR: usize = 0x64;
pub const PM_BOOT_ENTRY: usize = 0x6C;
pub const PM_BOOT_CKSUM: usize = 0x74;
pub const PM_PROCESSOR: usize = 0x78;
pub const PROCESSOR_LEN: usize = 16;

pub const DDM_BLK_SIZE: usize = 0x02;
pub const DDM_BLK_COUNT: usize = 0x04;
pub const DDM_DRVR_COUNT: usize = 0x10;
pub const DDM_DRVR_TAB: usize = 0x12;

pub const SYNTH_DRIVER_START: u32 = 64;
pub const SYNTH_DRIVER_PART_BLOCKS: u32 = 64;
pub const SYNTH_HFS_START: u32 = SYNTH_DRIVER_START + SYNTH_DRIVER_PART_BLOCKS;
pub const SYNTH_MAP_COUNT: u32 = 7;

pub const DATA_HFS_START: u32 = 64;
pub const OPTICAL_SECTOR_BYTES: usize = 2048;

#[inline]
pub fn read_be16(buf: &[u8], off: usize) -> Result<u16, String> {
    let s = buf
        .get(off..off + 2)
        .ok_or_else(|| format!("short read for u16 at offset {off}"))?;
    Ok(u16::from_be_bytes([s[0], s[1]]))
}

#[inline]
pub fn read_be32(buf: &[u8], off: usize) -> Result<u32, String> {
    let s = buf
        .get(off..off + 4)
        .ok_or_else(|| format!("short read for u32 at offset {off}"))?;
    Ok(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

#[inline]
pub fn write_be16(buf: &mut [u8], off: usize, val: u16) {
    buf[off..off + 2].copy_from_slice(&val.to_be_bytes());
}

#[inline]
pub fn write_be32(buf: &mut [u8], off: usize, val: u32) {
    buf[off..off + 4].copy_from_slice(&val.to_be_bytes());
}

/// `pmBootCksum` over a driver image: add each byte, then rotate the 16-bit accumulator left.
pub fn boot_cksum(image: &[u8]) -> u16 {
    let mut s: u16 = 0;
    for &b in image {
        s = s.wrapping_add(b as u16);
        s = s.rotate_left(1);
    }
    s
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DriverDescriptor {
    pub block: u32,
    pub size_blocks: u16,
    pub dtype: u16,
}

impl DriverDescriptor {
    pub fn size_bytes(self) -> usize {
        self.size_blocks as usize * BS
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DriverBootFields {
    pub lg_boot_start: u32,
    pub boot_size: u32,
    pub boot_addr: u32,
    pub boot_entry: u32,
    pub boot_cksum: u32,
    pub processor: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Partition {
    pub idx: usize,
    pub start: u32,
    pub count: u32,
    pub name: String,
    pub ptype: String,
    pub status: u32,
    pub lg_data_start: u32,
    pub data_count: u32,
}

impl Partition {
    pub fn writable(&self) -> bool {
        (self.status & STATUS_WRITABLE_BIT) != 0
    }
}

/// Parse the block-0 Driver Descriptor Record (`[]` if not an APM disk).
pub fn parse_drivers(buf: &[u8]) -> Vec<DriverDescriptor> {
    if buf.len() < BS || read_be16(buf, 0).ok() != Some(DDM_SIG) {
        return Vec::new();
    }
    let n = read_be16(buf, DDM_DRVR_COUNT).unwrap_or(0) as usize;
    let mut out = Vec::with_capacity(n.min(8));
    for i in 0..n {
        let off = DDM_DRVR_TAB + i * 8;
        if off + 8 > BS {
            break;
        }
        let block = read_be32(buf, off).unwrap_or(0);
        let size_blocks = read_be16(buf, off + 4).unwrap_or(0);
        let dtype = read_be16(buf, off + 6).unwrap_or(0);
        out.push(DriverDescriptor {
            block,
            size_blocks,
            dtype,
        });
    }
    out
}

pub fn driver_boot_fields(buf: &[u8], idx: usize) -> Result<DriverBootFields, String> {
    let e = idx
        .checked_mul(BS)
        .ok_or_else(|| format!("partition entry {idx} out of bounds"))?;
    if e.checked_add(BS).is_none_or(|end| end > buf.len()) {
        return Err(format!("partition entry {idx} out of bounds"));
    }
    Ok(DriverBootFields {
        lg_boot_start: read_be32(buf, e + PM_LG_BOOT)?,
        boot_size: read_be32(buf, e + PM_BOOT_SIZE)?,
        boot_addr: read_be32(buf, e + PM_BOOT_ADDR)?,
        boot_entry: read_be32(buf, e + PM_BOOT_ENTRY)?,
        boot_cksum: read_be32(buf, e + PM_BOOT_CKSUM)?,
        processor: mac_roman::decode_cstr_latin1(
            &buf[e + PM_PROCESSOR..e + PM_PROCESSOR + PROCESSOR_LEN],
        ),
    })
}

pub fn set_driver_boot_fields(
    buf: &mut [u8],
    idx: usize,
    boot_size: u32,
    cksum: u16,
    processor: &str,
    lg_boot_start: u32,
    boot_addr: u32,
    boot_entry: u32,
) {
    let e = idx * BS;
    write_be32(buf, e + PM_LG_BOOT, lg_boot_start);
    write_be32(buf, e + PM_BOOT_SIZE, boot_size);
    write_be32(buf, e + PM_BOOT_ADDR, boot_addr);
    write_be32(buf, e + PM_BOOT_ENTRY, boot_entry);
    write_be32(buf, e + PM_BOOT_CKSUM, cksum as u32);
    let mut proc_slot = [0u8; PROCESSOR_LEN];
    let bytes: Vec<u8> = processor
        .chars()
        .map(|c| if (c as u32) <= 0xff { c as u8 } else { b'?' })
        .take(PROCESSOR_LEN - 1)
        .collect();
    proc_slot[..bytes.len()].copy_from_slice(&bytes);
    buf[e + PM_PROCESSOR..e + PM_PROCESSOR + PROCESSOR_LEN].copy_from_slice(&proc_slot);
}

pub fn set_drivers(
    buf: &mut [u8],
    descriptors: &[DriverDescriptor],
    blk_count: Option<u32>,
    blk_size: u16,
) {
    write_be16(buf, 0, DDM_SIG);
    write_be16(buf, DDM_BLK_SIZE, blk_size);
    if let Some(cnt) = blk_count {
        write_be32(buf, DDM_BLK_COUNT, cnt);
    }
    write_be16(buf, DDM_DRVR_COUNT, descriptors.len() as u16);
    for (i, d) in descriptors.iter().enumerate() {
        let off = DDM_DRVR_TAB + i * 8;
        if off + 8 > BS {
            break;
        }
        write_be32(buf, off, d.block);
        write_be16(buf, off + 4, d.size_blocks);
        write_be16(buf, off + 6, d.dtype);
    }
    let end = DDM_DRVR_TAB + descriptors.len() * 8;
    let tail = DDM_DRVR_TAB + 8 * 8;
    if tail > end && tail <= BS {
        buf[end..tail].fill(0);
    }
}

fn encode_latin1_bytes(text: &str) -> Vec<u8> {
    text.chars()
        .map(|c| if (c as u32) <= 0xff { c as u8 } else { b'?' })
        .collect()
}

pub fn set_pm_entry(
    buf: &mut [u8],
    idx: usize,
    map_count: u32,
    start: u32,
    count: u32,
    name_bytes: &[u8],
    ptype: &str,
    status: u32,
    lg_data_start: u32,
    data_count: Option<u32>,
) {
    let off = idx * BS;
    buf[off..off + BS].fill(0);
    write_be16(buf, off, PM_SIG);
    write_be32(buf, off + PM_MAP_CNT, map_count);
    write_be32(buf, off + PM_PY_START, start);
    write_be32(buf, off + PM_BLK_CNT, count);

    let name_len = name_bytes.len().min(NAME_LEN - 1);
    buf[off + PM_NAME..off + PM_NAME + name_len].copy_from_slice(&name_bytes[..name_len]);

    let ptype_bytes = encode_latin1_bytes(ptype);
    let ptype_len = ptype_bytes.len().min(NAME_LEN - 1);
    buf[off + PM_TYPE..off + PM_TYPE + ptype_len].copy_from_slice(&ptype_bytes[..ptype_len]);

    write_be32(buf, off + PM_LG_DATA, lg_data_start);
    write_be32(buf, off + PM_DATA_CNT, data_count.unwrap_or(count));
    write_be32(buf, off + PM_STATUS, status);
}

/// Build blocks 0..127 of the donor-free APM container with clean-room ATA driver.
pub fn synthetic_apm_prefix(
    hfs_blocks: u32,
    driver: &[u8],
    writable: bool,
    name_bytes: &[u8],
    exact_ddm_count: bool,
) -> Result<Vec<u8>, String> {
    if hfs_blocks < 3 {
        return Err("bare HFS image is too small".into());
    }
    if driver.is_empty() {
        return Err("ATA driver payload is empty".into());
    }
    let driver_blocks = driver.len().div_ceil(BS) as u32;
    if driver_blocks > SYNTH_DRIVER_PART_BLOCKS {
        return Err("ATA driver exceeds its 64-block partition".into());
    }
    let mut driver_image = driver.to_vec();
    driver_image.resize(driver_blocks as usize * BS, 0);

    let free_start = SYNTH_HFS_START + hfs_blocks;
    let free_blocks: u32 = 16;
    let total = free_start + free_blocks;
    let mut out = vec![0u8; SYNTH_HFS_START as usize * BS];

    set_drivers(
        &mut out,
        &[DriverDescriptor {
            block: SYNTH_DRIVER_START,
            size_blocks: driver_blocks as u16,
            dtype: 0x0701,
        }],
        Some(if exact_ddm_count { total } else { total - 1 }),
        BS as u16,
    );

    set_pm_entry(
        &mut out,
        1,
        SYNTH_MAP_COUNT,
        1,
        SYNTH_MAP_COUNT,
        b"Apple",
        "Apple_partition_map",
        0x0000_003F,
        0,
        None,
    );
    set_pm_entry(
        &mut out,
        2,
        SYNTH_MAP_COUNT,
        SYNTH_DRIVER_START,
        SYNTH_DRIVER_PART_BLOCKS,
        b"NewSheep ATA",
        "Apple_Driver_ATA",
        0x0000_077F,
        0,
        None,
    );
    set_pm_entry(
        &mut out,
        3,
        SYNTH_MAP_COUNT,
        8,
        18,
        b"Reserved 1",
        "Apple_Free",
        0x0000_0001,
        0,
        None,
    );
    set_pm_entry(
        &mut out,
        4,
        SYNTH_MAP_COUNT,
        26,
        19,
        b"Reserved 2",
        "Apple_Free",
        0x0000_0001,
        0,
        None,
    );
    set_pm_entry(
        &mut out,
        5,
        SYNTH_MAP_COUNT,
        45,
        19,
        b"Reserved 3",
        "Apple_Free",
        0x0000_0001,
        0,
        None,
    );
    let label = if name_bytes.is_empty() {
        b"Untitled" as &[u8]
    } else {
        name_bytes
    };
    set_pm_entry(
        &mut out,
        6,
        SYNTH_MAP_COUNT,
        SYNTH_HFS_START,
        hfs_blocks,
        label,
        "Apple_HFS",
        if writable {
            STATUS_WRITABLE
        } else {
            STATUS_LOCKED
        },
        0,
        None,
    );
    set_pm_entry(
        &mut out,
        7,
        SYNTH_MAP_COUNT,
        free_start,
        free_blocks,
        b"Extra",
        "Apple_Free",
        0x0000_0001,
        0,
        None,
    );

    let driver_at = SYNTH_DRIVER_START as usize * BS;
    out[driver_at..driver_at + driver_image.len()].copy_from_slice(&driver_image);
    set_driver_boot_fields(
        &mut out,
        2,
        driver_image.len() as u32,
        boot_cksum(&driver_image),
        "68000",
        0,
        0,
        0,
    );
    Ok(out)
}

pub fn is_lk(buf: &[u8], part_start: u32) -> bool {
    let off = part_start as usize * BS;
    read_be16(buf, off).ok() == Some(LK_SIG)
}

pub fn hfs_volname(buf: &[u8], part_start: u32) -> Option<String> {
    let off = (part_start as usize + 2) * BS;
    if read_be16(buf, off).ok() != Some(BD_SIG) {
        return None;
    }
    let ln = *buf.get(off + 0x24)? as usize;
    let slice = buf.get(off + 0x25..off + 0x25 + ln)?;
    Some(slice.iter().map(|&b| b as char).collect())
}

pub fn hfs_blessed(buf: &[u8], part_start: u32) -> u32 {
    let off = (part_start as usize + 2) * BS;
    if read_be16(buf, off).ok() != Some(BD_SIG) {
        return 0;
    }
    read_be32(buf, off + 0x5C).unwrap_or(0)
}

/// Create a deterministic APM ATA disk from bare HFS + clean-room driver.
pub fn wrap_hfs_with_driver(
    hfs: &[u8],
    driver: &[u8],
    writable: bool,
    name_bytes: Option<&[u8]>,
) -> Result<Vec<u8>, String> {
    if hfs.len() < 3 * BS {
        return Err("bare HFS image is too small".into());
    }
    if !is_lk(hfs, 0) {
        return Err("bare HFS image has no 'LK' boot blocks".into());
    }
    if read_be16(hfs, 2 * BS).ok() != Some(BD_SIG) {
        return Err("bare HFS image has no 'BD' master directory block".into());
    }
    let hfs_blocks = hfs.len().div_ceil(BS) as u32;
    let inferred = hfs_volname(hfs, 0).unwrap_or_else(|| "Untitled".to_string());
    let default_bytes = encode_latin1_bytes(&inferred);
    let label = name_bytes.unwrap_or(&default_bytes);
    let mut out = synthetic_apm_prefix(hfs_blocks, driver, writable, label, false)?;
    let free_blocks = 16usize;
    out.extend_from_slice(hfs);
    let padded_hfs = hfs_blocks as usize * BS;
    if padded_hfs > hfs.len() {
        out.resize(out.len() + (padded_hfs - hfs.len()), 0);
    }
    out.resize(out.len() + free_blocks * BS, 0);
    Ok(out)
}

/// Wrap a bare HFS volume in a minimal driver-free Apple Partition Map aligned to 2048B sectors.
pub fn wrap_hfs_data_only(hfs: &[u8], name_bytes: Option<&[u8]>) -> Result<Vec<u8>, String> {
    if !hfs.len().is_multiple_of(BS) {
        return Err(format!(
            "HFS volume is not a whole number of {BS}-byte blocks"
        ));
    }
    let hfs_blocks = (hfs.len() / BS) as u32;
    if hfs_blocks < 3 {
        return Err("HFS volume is too small to hold boot blocks and an MDB".into());
    }
    let mut total_blocks = DATA_HFS_START + hfs_blocks;
    let blocks_per_sector = (OPTICAL_SECTOR_BYTES / BS) as u32;
    if !total_blocks.is_multiple_of(blocks_per_sector) {
        total_blocks += blocks_per_sector - (total_blocks % blocks_per_sector);
    }
    let mut buf = vec![0u8; total_blocks as usize * BS];
    write_be16(&mut buf, 0, DDM_SIG);
    write_be16(&mut buf, DDM_BLK_SIZE, BS as u16);
    write_be32(&mut buf, DDM_BLK_COUNT, total_blocks);

    let label = name_bytes.unwrap_or(b"Untitled");
    set_pm_entry(
        &mut buf,
        1,
        1,
        DATA_HFS_START,
        hfs_blocks,
        label,
        "Apple_HFS",
        STATUS_WRITABLE,
        0,
        None,
    );
    let at = DATA_HFS_START as usize * BS;
    buf[at..at + hfs.len()].copy_from_slice(hfs);
    Ok(buf)
}

/// Parse an APM header/buffer. Returns `(ddr_block_count, partitions)`.
pub fn parse(buf: &[u8]) -> Result<(u32, Vec<Partition>), String> {
    if buf.len() < 2 * BS {
        return Err("disk image smaller than two 512-byte blocks".into());
    }
    if read_be16(buf, 0)? != DDM_SIG {
        return Err("block 0 is not an APM DDR ('ER')".into());
    }
    let ddr_block_count = read_be32(buf, DDM_BLK_COUNT)?;
    if read_be16(buf, BS)? != PM_SIG {
        return Err("block 1 is not a PM entry (not an APM disk?)".into());
    }
    let map_cnt = read_be32(buf, BS + PM_MAP_CNT)? as usize;
    if map_cnt == 0 || map_cnt > MAX_MAP_ENTRIES {
        return Err(format!(
            "invalid APM partition-map entry count {map_cnt} (must be 1..={MAX_MAP_ENTRIES})"
        ));
    }
    let mut parts = Vec::with_capacity(map_cnt.min(64));
    for i in 1..=map_cnt {
        let off = i * BS;
        if off + BS > buf.len() || read_be16(buf, off)? != PM_SIG {
            break;
        }
        let start = read_be32(buf, off + PM_PY_START)?;
        let count = read_be32(buf, off + PM_BLK_CNT)?;
        let name = mac_roman::decode_cstr_latin1(&buf[off + PM_NAME..off + PM_NAME + NAME_LEN]);
        let ptype = mac_roman::decode_cstr_latin1(&buf[off + PM_TYPE..off + PM_TYPE + NAME_LEN]);
        let lg_data_start = read_be32(buf, off + PM_LG_DATA)?;
        let data_count = read_be32(buf, off + PM_DATA_CNT)?;
        let status = read_be32(buf, off + PM_STATUS)?;
        parts.push(Partition {
            idx: i,
            start,
            count,
            name,
            ptype,
            status,
            lg_data_start,
            data_count,
        });
    }
    Ok((ddr_block_count, parts))
}

/// Stream-parse an APM header from disk without reading the whole multi-GiB disk into memory.
pub fn parse_reader<R: Read + Seek>(reader: &mut R) -> Result<(u32, Vec<Partition>), String> {
    let stream_len = reader.seek(SeekFrom::End(0)).map_err(|e| e.to_string())?;
    reader.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    let mut head = [0u8; 64 * BS];
    let n = read_up_to(reader, &mut head)?;
    if n < 2 * BS {
        return Err("disk image smaller than two 512-byte blocks".into());
    }
    if read_be16(&head[..n], 0)? != DDM_SIG {
        return Err("block 0 is not an APM DDR ('ER')".into());
    }
    let map_cnt = if read_be16(&head[..n], BS)? == PM_SIG {
        read_be32(&head[..n], BS + PM_MAP_CNT)? as usize
    } else {
        return Err("block 1 is not a PM entry (not an APM disk?)".into());
    };
    if map_cnt == 0 || map_cnt > MAX_MAP_ENTRIES {
        return Err(format!(
            "invalid APM partition-map entry count {map_cnt} (must be 1..={MAX_MAP_ENTRIES})"
        ));
    }
    let needed = map_cnt
        .checked_add(1)
        .and_then(|blocks| blocks.checked_mul(BS))
        .ok_or_else(|| format!("APM partition-map size overflows for {map_cnt} entries"))?;
    if (needed as u64) > stream_len {
        return Err(format!(
            "APM header requires {needed} bytes for {map_cnt} entries, but stream is {stream_len} bytes"
        ));
    }
    if needed <= n {
        return parse(&head[..n]);
    }
    let mut full = vec![0u8; needed];
    reader.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    let read_len = read_up_to(reader, &mut full)?;
    parse(&full[..read_len])
}

fn read_up_to<R: Read>(reader: &mut R, buf: &mut [u8]) -> Result<usize, String> {
    let mut total = 0;
    while total < buf.len() {
        let k = reader.read(&mut buf[total..]).map_err(|e| e.to_string())?;
        if k == 0 {
            break;
        }
        total += k;
    }
    Ok(total)
}

pub fn set_part_status(buf: &[u8], idx: usize, writable: bool) -> Result<Vec<u8>, String> {
    let off = idx
        .checked_mul(BS)
        .and_then(|b| b.checked_add(PM_STATUS))
        .ok_or_else(|| format!("partition {idx} out of bounds"))?;
    if off.checked_add(4).is_none_or(|end| end > buf.len()) {
        return Err(format!("partition {idx} out of bounds"));
    }
    let mut out = buf.to_vec();
    let mut status = read_be32(&out, off)?;
    if writable {
        status |= STATUS_WRITABLE_BIT;
    } else {
        status &= !STATUS_WRITABLE_BIT;
    }
    write_be32(&mut out, off, status);
    Ok(out)
}

pub fn swap_entries(
    buf: &[u8],
    idx1: usize,
    idx2: usize,
    require_same_type: bool,
) -> Result<Vec<u8>, String> {
    let (_, parts) = parse(buf)?;
    let p1 = parts
        .iter()
        .find(|p| p.idx == idx1)
        .ok_or_else(|| format!("partition-map index {idx1} does not exist"))?;
    let p2 = parts
        .iter()
        .find(|p| p.idx == idx2)
        .ok_or_else(|| format!("partition-map index {idx2} does not exist"))?;
    if require_same_type && idx1 != idx2 && p1.ptype != p2.ptype {
        return Err(format!(
            "refusing to swap mismatched partition types: p{idx1} is '{}', p{idx2} is '{}'",
            p1.ptype, p2.ptype
        ));
    }
    let mut out = buf.to_vec();
    if idx1 != idx2 {
        let off1 = idx1 * BS;
        let off2 = idx2 * BS;
        let a = out[off1..off1 + BS].to_vec();
        let b = out[off2..off2 + BS].to_vec();
        out[off1..off1 + BS].copy_from_slice(&b);
        out[off2..off2 + BS].copy_from_slice(&a);
    }
    Ok(out)
}

/// Swap two partition-map entries on disk in place (reads/writes only the APM header blocks).
pub fn swap_entries_file(
    path: &Path,
    idx1: usize,
    idx2: usize,
    require_same_type: bool,
) -> Result<(), String> {
    let mut file = OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .map_err(|e| format!("Failed to open {}: {e}", path.display()))?;
    let (_, parts) = parse_reader(&mut file)?;
    let p1 = parts
        .iter()
        .find(|p| p.idx == idx1)
        .ok_or_else(|| format!("partition-map index {idx1} does not exist"))?;
    let p2 = parts
        .iter()
        .find(|p| p.idx == idx2)
        .ok_or_else(|| format!("partition-map index {idx2} does not exist"))?;
    if require_same_type && idx1 != idx2 && p1.ptype != p2.ptype {
        return Err(format!(
            "refusing to swap mismatched partition types: p{idx1} is '{}', p{idx2} is '{}'",
            p1.ptype, p2.ptype
        ));
    }
    if idx1 != idx2 {
        let off1 = (idx1 * BS) as u64;
        let off2 = (idx2 * BS) as u64;
        let mut blk1 = [0u8; BS];
        let mut blk2 = [0u8; BS];
        file.seek(SeekFrom::Start(off1)).map_err(|e| e.to_string())?;
        file.read_exact(&mut blk1).map_err(|e| e.to_string())?;
        file.seek(SeekFrom::Start(off2)).map_err(|e| e.to_string())?;
        file.read_exact(&mut blk2).map_err(|e| e.to_string())?;

        file.seek(SeekFrom::Start(off1)).map_err(|e| e.to_string())?;
        file.write_all(&blk2).map_err(|e| e.to_string())?;
        file.seek(SeekFrom::Start(off2)).map_err(|e| e.to_string())?;
        file.write_all(&blk1).map_err(|e| e.to_string())?;
        file.sync_all().map_err(|e| e.to_string())?;
    }
    Ok(())
}

fn checked_graft_start(
    disk_len: u64,
    parts: &[Partition],
    new_map_cnt: usize,
) -> Result<(u32, u64), String> {
    let mut max_part_end: u32 = 0;
    for p in parts {
        let end = p.start.checked_add(p.count).ok_or_else(|| {
            format!(
                "APM partition {} ({}) block range overflows u32 ({} + {})",
                p.idx, p.ptype, p.start, p.count
            )
        })?;
        max_part_end = max_part_end.max(end);
    }
    let part_end_bytes = (max_part_end as u64)
        .checked_mul(BS as u64)
        .ok_or_else(|| "APM partition end offset overflow".to_string())?;
    let max_allowed_end = disk_len.saturating_add(MAX_GRAFT_SLACK_BYTES);
    if part_end_bytes > max_allowed_end {
        return Err(format!(
            "APM partition end ({part_end_bytes} bytes) exceeds source disk size ({disk_len} bytes) beyond {MAX_GRAFT_SLACK_BYTES}-byte slack limit"
        ));
    }
    let disk_blocks = u32::try_from(disk_len / BS as u64)
        .map_err(|_| "source disk exceeds 32-bit APM block count".to_string())?;
    let min_after_map = u32::try_from(new_map_cnt + 1)
        .map_err(|_| "APM partition-map size overflow".to_string())?;
    let new_start = disk_blocks.max(max_part_end).max(min_after_map);
    let start_bytes = (new_start as u64)
        .checked_mul(BS as u64)
        .ok_or_else(|| "APM partition start offset overflow".to_string())?;
    Ok((new_start, start_bytes))
}

/// Graft bare-HFS image `hfs` as an additional `Apple_HFS` partition onto `disk` bytes.
pub fn graft_hfs(
    disk: &[u8],
    hfs: &[u8],
    writable: bool,
    name_bytes: Option<&[u8]>,
    reuse_free: bool,
) -> Result<(Vec<u8>, usize), String> {
    if hfs.is_empty() {
        return Err("HFS image is empty".into());
    }
    let (_, parts) = parse(disk)?;
    if parts.is_empty() {
        return Err("source disk has no partitions".into());
    }
    let old_map_cnt = parts.len();
    let mut new_idx = old_map_cnt + 1;
    let mut replacing_free = false;
    let min_data_start = parts
        .iter()
        .filter(|p| p.ptype != "Apple_partition_map" && p.start as usize > old_map_cnt)
        .map(|p| p.start as usize)
        .min();
    if let Some(min_start) = min_data_start {
        if new_idx >= min_start {
            let free_slot = if reuse_free {
                parts
                    .iter()
                    .filter(|p| p.ptype == "Apple_Free")
                    .map(|p| p.idx)
                    .max()
            } else {
                None
            };
            let Some(slot) = free_slot else {
                return Err(
                    "no free partition-map slot (map region full); repartition required".into(),
                );
            };
            new_idx = slot;
            replacing_free = true;
        }
    }

    let new_map_cnt = if replacing_free {
        old_map_cnt
    } else {
        old_map_cnt + 1
    };
    if new_map_cnt > MAX_MAP_ENTRIES {
        return Err(format!(
            "partition-map entry count {new_map_cnt} exceeds maximum {MAX_MAP_ENTRIES}"
        ));
    }
    let header_bytes = new_map_cnt
        .checked_add(1)
        .and_then(|blocks| blocks.checked_mul(BS))
        .ok_or_else(|| "APM partition-map size overflow".to_string())?;
    let hfs_blocks = u32::try_from(hfs.len().div_ceil(BS))
        .map_err(|_| "HFS image exceeds 32-bit APM block count".to_string())?;
    let (new_start, start_bytes_u64) = checked_graft_start(disk.len() as u64, &parts, new_map_cnt)?;
    let start_bytes = usize::try_from(start_bytes_u64)
        .map_err(|_| "APM partition start offset overflow".to_string())?;

    let mut out = disk.to_vec();
    if out.len() < start_bytes {
        out.resize(start_bytes, 0);
    }
    out.extend_from_slice(hfs);
    if !hfs.len().is_multiple_of(BS) {
        out.resize(out.len() + (BS - (hfs.len() % BS)), 0);
    }
    if out.len() < header_bytes
        || new_idx
            .checked_add(1)
            .and_then(|b| b.checked_mul(BS))
            .is_none_or(|end| end > out.len())
    {
        return Err("APM output buffer too small for partition-map entry".into());
    }
    let total = u32::try_from(out.len() / BS)
        .map_err(|_| "grafted APM disk exceeds 32-bit block count".to_string())?;
    write_be32(&mut out, DDM_BLK_COUNT, total.saturating_sub(1));

    let inferred = hfs_volname(hfs, 0).unwrap_or_else(|| "Untitled".to_string());
    let default_bytes = encode_latin1_bytes(&inferred);
    let vname = name_bytes.unwrap_or(&default_bytes);
    let status = if writable {
        STATUS_WRITABLE
    } else {
        STATUS_LOCKED
    };
    set_pm_entry(
        &mut out,
        new_idx,
        new_map_cnt as u32,
        new_start,
        hfs_blocks,
        vname,
        "Apple_HFS",
        status,
        0,
        None,
    );
    for i in 1..=new_map_cnt {
        write_be32(&mut out, i * BS + PM_MAP_CNT, new_map_cnt as u32);
    }
    Ok((out, new_idx))
}

/// Streaming variant of `graft_hfs` for multi-hundred-megabyte disks: copies `disk_path`
/// (or modifies `out_path` after cloning) and appends `hfs_path` without holding both in RAM.
pub fn graft_hfs_files(
    disk_path: &Path,
    hfs_path: &Path,
    out_path: &Path,
    writable: bool,
    name: Option<&str>,
    reuse_free: bool,
) -> Result<usize, String> {
    let mut disk_file = File::open(disk_path).map_err(|e| e.to_string())?;
    let disk_len = disk_file.metadata().map_err(|e| e.to_string())?.len();
    let (_, parts) = parse_reader(&mut disk_file)?;
    if parts.is_empty() {
        return Err("source disk has no partitions".into());
    }
    let old_map_cnt = parts.len();
    let mut new_idx = old_map_cnt + 1;
    let mut replacing_free = false;
    let min_data_start = parts
        .iter()
        .filter(|p| p.ptype != "Apple_partition_map" && p.start as usize > old_map_cnt)
        .map(|p| p.start as usize)
        .min();
    if let Some(min_start) = min_data_start {
        if new_idx >= min_start {
            let free_slot = if reuse_free {
                parts
                    .iter()
                    .filter(|p| p.ptype == "Apple_Free")
                    .map(|p| p.idx)
                    .max()
            } else {
                None
            };
            let Some(slot) = free_slot else {
                return Err(
                    "no free partition-map slot (map region full); repartition required".into(),
                );
            };
            new_idx = slot;
            replacing_free = true;
        }
    }

    let mut hfs_file = File::open(hfs_path).map_err(|e| e.to_string())?;
    let hfs_len = hfs_file.metadata().map_err(|e| e.to_string())?.len() as usize;
    if hfs_len == 0 {
        return Err("HFS image is empty".into());
    }
    let mut hfs_head = vec![0u8; (3 * BS).min(hfs_len)];
    hfs_file.read_exact(&mut hfs_head).map_err(|e| e.to_string())?;
    let inferred = hfs_volname(&hfs_head, 0).unwrap_or_else(|| "Untitled".to_string());
    let name_bytes = name
        .map(encode_latin1_bytes)
        .unwrap_or_else(|| encode_latin1_bytes(&inferred));

    let hfs_blocks = u32::try_from(hfs_len.div_ceil(BS))
        .map_err(|_| "HFS image exceeds 32-bit APM block count".to_string())?;
    let new_map_cnt = if replacing_free {
        old_map_cnt
    } else {
        old_map_cnt + 1
    };
    if new_map_cnt > MAX_MAP_ENTRIES {
        return Err(format!(
            "partition-map entry count {new_map_cnt} exceeds maximum {MAX_MAP_ENTRIES}"
        ));
    }
    let header_bytes = new_map_cnt
        .checked_add(1)
        .and_then(|blocks| blocks.checked_mul(BS))
        .ok_or_else(|| "APM partition-map size overflow".to_string())?;
    let (new_start, start_bytes) = checked_graft_start(disk_len, &parts, new_map_cnt)?;

    if disk_path != out_path {
        std::fs::copy(disk_path, out_path).map_err(|e| e.to_string())?;
    }
    let mut out = OpenOptions::new()
        .read(true)
        .write(true)
        .open(out_path)
        .map_err(|e| e.to_string())?;

    let cur_len = out.metadata().map_err(|e| e.to_string())?.len();
    if cur_len < start_bytes {
        out.set_len(start_bytes).map_err(|e| e.to_string())?;
    }
    out.seek(SeekFrom::Start(start_bytes))
        .map_err(|e| e.to_string())?;
    hfs_file
        .seek(SeekFrom::Start(0))
        .map_err(|e| e.to_string())?;
    std::io::copy(&mut hfs_file, &mut out).map_err(|e| e.to_string())?;
    if !hfs_len.is_multiple_of(BS) {
        let pad = vec![0u8; BS - (hfs_len % BS)];
        out.write_all(&pad).map_err(|e| e.to_string())?;
    }
    let final_len = out.stream_position().map_err(|e| e.to_string())?;
    let total = u32::try_from(final_len / BS as u64)
        .map_err(|_| "grafted APM disk exceeds 32-bit block count".to_string())?;

    let mut hdr = vec![0u8; header_bytes];
    out.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    out.read_exact(&mut hdr).map_err(|e| e.to_string())?;

    write_be32(&mut hdr, DDM_BLK_COUNT, total.saturating_sub(1));
    let status = if writable {
        STATUS_WRITABLE
    } else {
        STATUS_LOCKED
    };
    set_pm_entry(
        &mut hdr,
        new_idx,
        new_map_cnt as u32,
        new_start,
        hfs_blocks,
        &name_bytes,
        "Apple_HFS",
        status,
        0,
        None,
    );
    for i in 1..=new_map_cnt {
        write_be32(&mut hdr, i * BS + PM_MAP_CNT, new_map_cnt as u32);
    }

    out.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    out.write_all(&hdr).map_err(|e| e.to_string())?;
    out.sync_all().map_err(|e| e.to_string())?;
    Ok(new_idx)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ata_driver;

    fn bare_bootable_hfs(blocks: usize, volname: &str) -> Vec<u8> {
        let mut hfs = vec![0u8; blocks * BS];
        write_be16(&mut hfs, 0, LK_SIG);
        write_be16(&mut hfs, 2 * BS, BD_SIG);
        let vn = volname.as_bytes();
        hfs[2 * BS + 0x24] = vn.len() as u8;
        hfs[2 * BS + 0x25..2 * BS + 0x25 + vn.len()].copy_from_slice(vn);
        write_be32(&mut hfs, 2 * BS + 0x5C, 42);
        hfs
    }

    #[test]
    fn boot_cksum_matches_known_values_and_ata_driver_parity() {
        assert_eq!(boot_cksum(&[]), 0);
        // Verified parity against apm.boot_cksum(b"\x01\x02\x03"):
        // s=1->2, s=2+2=4->8, s=8+3=11->22
        assert_eq!(boot_cksum(&[1, 2, 3]), 22);
        let padded = ata_driver::padded_driver_image();
        let ck = boot_cksum(&padded);
        assert_ne!(ck, 0);
    }

    #[test]
    fn wrap_hfs_with_driver_produces_seven_partition_bootable_apm() {
        let hfs = bare_bootable_hfs(16, "SysDisk");
        let driver = ata_driver::padded_driver_image();
        let disk = wrap_hfs_with_driver(&hfs, &driver, true, None).unwrap();
        let (ddr_cnt, parts) = parse(&disk).unwrap();
        assert_eq!(parts.len(), 7);
        assert_eq!(ddr_cnt as usize + 1, disk.len() / BS);
        assert_eq!(parts[1].ptype, "Apple_Driver_ATA");
        assert_eq!(parts[5].idx, 6);
        assert_eq!(parts[5].ptype, "Apple_HFS");
        assert_eq!(parts[5].start, SYNTH_HFS_START);
        assert_eq!(parts[5].count, 16);
        assert!(parts[5].writable());
        assert_eq!(hfs_volname(&disk, parts[5].start).as_deref(), Some("SysDisk"));
        assert_eq!(hfs_blessed(&disk, parts[5].start), 42);

        let drivers = parse_drivers(&disk);
        assert_eq!(drivers.len(), 1);
        assert_eq!(drivers[0].block, SYNTH_DRIVER_START);
        assert_eq!(drivers[0].size_bytes(), driver.len());
        let fields = driver_boot_fields(&disk, 2).unwrap();
        assert_eq!(fields.boot_size as usize, driver.len());
        assert_eq!(fields.boot_cksum, boot_cksum(&driver) as u32);
        assert_eq!(fields.processor, "68000");
    }

    #[test]
    fn wrap_hfs_data_only_aligns_to_2048_byte_optical_sectors() {
        let hfs = vec![0u8; 5 * BS]; // 2560 bytes -> with 64 blocks = 69 blocks -> padded to 72
        let disk = wrap_hfs_data_only(&hfs, Some(b"DataDisc")).unwrap();
        assert_eq!(disk.len() % OPTICAL_SECTOR_BYTES, 0);
        let (_, parts) = parse(&disk).unwrap();
        assert_eq!(parts.len(), 1);
        assert_eq!(parts[0].start, DATA_HFS_START);
        assert_eq!(parts[0].count, 5);
        assert_eq!(parts[0].name, "DataDisc");
    }

    #[test]
    fn swap_entries_and_graft_hfs_preserve_data_and_update_map_counts() {
        let base = bare_bootable_hfs(16, "Installer");
        let driver = ata_driver::padded_driver_image();
        let disk = wrap_hfs_with_driver(&base, &driver, false, None).unwrap();
        let target = bare_bootable_hfs(12, "Target9");
        let (grafted, idx) = graft_hfs(&disk, &target, true, None, true).unwrap();
        assert_eq!(idx, 7); // reused trailing Apple_Free slot "Extra"
        let (_, parts) = parse(&grafted).unwrap();
        assert_eq!(parts.len(), 7);
        assert_eq!(parts[5].name, "Installer");
        assert!(!parts[5].writable());
        assert_eq!(parts[6].name, "Target9");
        assert!(parts[6].writable());

        // Refuses mismatched types by default
        assert!(swap_entries(&grafted, 2, 6, true).is_err());

        // Swaps two Apple_HFS partitions
        let swapped = swap_entries(&grafted, 6, 7, true).unwrap();
        let (_, sparts) = parse(&swapped).unwrap();
        assert_eq!(sparts[5].name, "Target9");
        assert!(sparts[5].writable());
        assert_eq!(sparts[6].name, "Installer");
        assert!(!sparts[6].writable());
    }

    #[test]
    fn graft_hfs_rejects_empty_hfs_without_slice_panic() {
        let mut min_disk = vec![0u8; 2 * BS];
        write_be16(&mut min_disk, 0, DDM_SIG);
        set_pm_entry(
            &mut min_disk,
            1,
            1,
            1,
            1,
            b"Apple",
            "Apple_partition_map",
            0x3F,
            0,
            None,
        );
        assert!(graft_hfs(&min_disk, &[], true, None, false).is_err());
    }

    #[test]
    #[ignore = "child probe for corrupt pmMapBlkCnt OOM/abort"]
    fn parse_reader_huge_map_cnt_child() {
        let mut bad = vec![0u8; 2048];
        write_be16(&mut bad, 0, DDM_SIG);
        write_be16(&mut bad, BS, PM_SIG);
        write_be32(&mut bad, BS + PM_MAP_CNT, u32::MAX);
        let mut cur = std::io::Cursor::new(&bad);
        assert!(parse_reader(&mut cur).is_err());
    }

    #[test]
    fn parse_reader_rejects_oversized_map_cnt_without_oom() {
        let exe = std::env::current_exe().unwrap();
        let out = std::process::Command::new(exe)
            .args([
                "--ignored",
                "--exact",
                "apm::tests::parse_reader_huge_map_cnt_child",
            ])
            .output()
            .unwrap();
        assert!(
            out.status.success(),
            "apm::parse_reader must return Err on corrupt pmMapBlkCnt=u32::MAX instead of aborting: {:?}",
            out.status
        );
    }

    #[test]
    fn graft_hfs_rejects_corrupt_huge_partition_offsets_without_oom() {
        let mut corrupt = vec![0u8; 4 * BS];
        write_be16(&mut corrupt, 0, DDM_SIG);
        set_pm_entry(
            &mut corrupt,
            1,
            1,
            100,
            u32::MAX - 100,
            b"Corrupt",
            "Apple_HFS",
            STATUS_WRITABLE,
            0,
            None,
        );
        let hfs = bare_bootable_hfs(4, "Target");
        let err = graft_hfs(&corrupt, &hfs, true, None, false).unwrap_err();
        assert!(
            err.contains("slack limit") || err.contains("overflow"),
            "unexpected error for huge partition end: {err}"
        );

        // Also reject u32 overflow in start + count.
        set_pm_entry(
            &mut corrupt,
            1,
            1,
            u32::MAX,
            4,
            b"Overflow",
            "Apple_HFS",
            STATUS_WRITABLE,
            0,
            None,
        );
        let err_ovf = graft_hfs(&corrupt, &hfs, true, None, false).unwrap_err();
        assert!(
            err_ovf.contains("overflow"),
            "unexpected error for start+count overflow: {err_ovf}"
        );

        // Streaming variant must also reject before copying or set_len.
        let tmp = std::env::temp_dir().join(format!("ss-apm-corrupt-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&tmp);
        std::fs::create_dir_all(&tmp).unwrap();
        let disk_p = tmp.join("corrupt.dsk");
        let hfs_p = tmp.join("target.hfs");
        let out_p = tmp.join("out.dsk");
        std::fs::write(&disk_p, &corrupt).unwrap();
        std::fs::write(&hfs_p, &hfs).unwrap();
        assert!(graft_hfs_files(&disk_p, &hfs_p, &out_p, true, None, false).is_err());
        assert!(!out_p.exists());
        let _ = std::fs::remove_dir_all(&tmp);
    }
}
