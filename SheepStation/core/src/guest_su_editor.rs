//! Pure-Rust Mac OS 9 scheduled Software Update preferences reader and transaction editor.
//!
//! Clean-room port of `SheepShaver/e2e/sse2e/guest_software_update.py`.
//! Performs bounded, read-only HFS+ APM discovery and single-byte weekday-mask
//! clearing on `System Folder:Preferences:Software Update Preferences` ('scpp' 1756).

use sha2::{Digest, Sha256};
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
#[cfg(unix)]
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::Path;

use crate::apm;
use crate::hfs_receipt::{be16, be32, DiskReader, FileDiskReader, Fork, HfsPlusVolume, PhysicalSpan};

pub const PREFS_PATH: &str = "/System Folder/Preferences/Software Update Preferences";
pub const RESOURCE_TYPE: &[u8; 4] = b"scpp";
pub const RESOURCE_ID: i16 = 1756;
pub const RECORD_LEN: usize = 20;
pub const KNOWN_FLAGS: u32 = 0x0000_C000;

const WEEKDAYS: [&str; 7] = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"];

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum LocateError {
    Absent { token: String, reason: String },
    Error(String),
}

impl std::fmt::Display for LocateError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LocateError::Absent { reason, .. } => write!(f, "{reason}"),
            LocateError::Error(msg) => write!(f, "{msg}"),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Schedule {
    pub raw: [u8; RECORD_LEN],
}

impl Schedule {
    pub fn parse(raw: &[u8]) -> Result<Self, String> {
        if raw.len() != RECORD_LEN {
            return Err(format!(
                "'scpp' 1756 is {} bytes, expected {RECORD_LEN}",
                raw.len()
            ));
        }
        let mut buf = [0u8; RECORD_LEN];
        buf.copy_from_slice(raw);
        let sched = Self { raw: buf };
        // Validate DateTimeRec bounds (year, month, day, hour, minute, second)
        let (_y, mo, d, h, mi, s) = sched.stamp_parts();
        if !(1..=12).contains(&mo)
            || !(1..=31).contains(&d)
            || h > 23
            || mi > 59
            || s > 59
        {
            return Err(format!(
                "'scpp' 1756 stamp is not a valid date ({mo}/{d} {h:02}:{mi:02}:{s:02})"
            ));
        }
        if (sched.mask() & !0xFF) != 0 {
            return Err(format!(
                "'scpp' 1756 weekday mask 0x{:04x} has bits above 7",
                sched.mask()
            ));
        }
        Ok(sched)
    }

    pub fn flags(&self) -> u32 {
        u32::from_be_bytes([self.raw[0], self.raw[1], self.raw[2], self.raw[3]])
    }

    pub fn mask(&self) -> u16 {
        u16::from_be_bytes([self.raw[4], self.raw[5]])
    }

    pub fn stamp_parts(&self) -> (u16, u16, u16, u16, u16, u16) {
        let u = |i: usize| u16::from_be_bytes([self.raw[6 + i * 2], self.raw[6 + i * 2 + 1]]);
        (u(0), u(1), u(2), u(3), u(4), u(5))
    }

    pub fn days(&self) -> Vec<String> {
        let mask = self.mask();
        let mut out = Vec::new();
        for (d, label) in WEEKDAYS.iter().enumerate() {
            if (0..8).any(|b| (b % 7 == d) && ((mask & (1 << b)) != 0)) {
                out.push((*label).to_string());
            }
        }
        out
    }

    pub fn from_hhmm(&self) -> String {
        let (_, _, _, h, mi, _) = self.stamp_parts();
        format!("{h:02}:{mi:02}")
    }

    pub fn describe(&self) -> String {
        let d = self.days();
        let days_str = if d.is_empty() {
            "none".to_string()
        } else {
            d.join(",")
        };
        format!(
            "weekly {days_str} from {} (flags=0x{:08x} mask=0x{:04x})",
            self.from_hhmm(),
            self.flags(),
            self.mask()
        )
    }

    pub fn to_hex(&self) -> String {
        self.raw.iter().map(|b| format!("{b:02x}")).collect()
    }
}

fn resource_offset(fork: &[u8]) -> Result<(usize, usize), LocateError> {
    if fork.len() < 16 {
        return Err(LocateError::Error(
            "resource fork shorter than its header".into(),
        ));
    }
    let doff = u32::from_be_bytes([fork[0], fork[1], fork[2], fork[3]]) as usize;
    let moff = u32::from_be_bytes([fork[4], fork[5], fork[6], fork[7]]) as usize;
    let dlen = u32::from_be_bytes([fork[8], fork[9], fork[10], fork[11]]) as usize;
    let mlen = u32::from_be_bytes([fork[12], fork[13], fork[14], fork[15]]) as usize;
    if moff.checked_add(mlen).is_none_or(|e| e > fork.len())
        || doff.checked_add(dlen).is_none_or(|e| e > fork.len())
        || mlen < 30
    {
        return Err(LocateError::Error("resource map outside the fork".into()));
    }
    let rmap = &fork[moff..moff + mlen];
    let tl_off = be16(rmap, 24).map_err(LocateError::Error)? as usize;
    if tl_off + 2 > rmap.len() {
        return Err(LocateError::Error("resource map type list truncated".into()));
    }
    let types = &rmap[tl_off..];
    let count = (be16(types, 0).map_err(LocateError::Error)? as usize).wrapping_add(1) & 0xFFFF;
    for k in 0..count {
        let off = 2 + 8 * k;
        if off + 8 > types.len() {
            return Err(LocateError::Error("resource type list truncated".into()));
        }
        let rtype = &types[off..off + 4];
        if rtype != RESOURCE_TYPE {
            continue;
        }
        let n = be16(types, off + 4).map_err(LocateError::Error)? as usize;
        let ref_off = be16(types, off + 6).map_err(LocateError::Error)? as usize;
        for j in 0..=n {
            let roff = ref_off + 12 * j;
            if roff + 12 > types.len() {
                return Err(LocateError::Error("resource ref list truncated".into()));
            }
            let rid = i16::from_be_bytes([types[roff], types[roff + 1]]);
            if rid != RESOURCE_ID {
                continue;
            }
            let attrs = be32(types, roff + 4).map_err(LocateError::Error)?;
            let at = doff + (attrs & 0xFF_FFFF) as usize;
            if at + 4 > doff + dlen {
                return Err(LocateError::Error(
                    "'scpp' 1756 length outside data area".into(),
                ));
            }
            let length = be32(fork, at).map_err(LocateError::Error)? as usize;
            if at + 4 + length > doff + dlen {
                return Err(LocateError::Error(
                    "'scpp' 1756 data outside the data area".into(),
                ));
            }
            return Ok((at + 4, length));
        }
    }
    Err(LocateError::Absent {
        token: "no-scpp-record".into(),
        reason: "no 'scpp' 1756 resource (Software Update never configured on this disk)".into(),
    })
}

struct LocatedRecord {
    raw: Vec<u8>,
    spans: Vec<PhysicalSpan>,
    binding: serde_json::Value,
}

fn locate_with_reader<R: DiskReader>(reader: &mut R) -> Result<LocatedRecord, LocateError> {
    struct ApReader<'a, R: DiskReader>(&'a mut R);
    impl<'a, R: DiskReader> Read for ApReader<'a, R> {
        fn read(&mut self, _buf: &mut [u8]) -> std::io::Result<usize> {
            Ok(0)
        }
    }
    // Parse APM header from reader
    let size = reader.size();
    let head_len = (64 * 512usize).min(size as usize);
    let head = reader
        .read_at(0, head_len, "APM header")
        .map_err(|e| LocateError::Error(format!("not a readable HFS+ image: {e}")))?;
    let (_, parts) = apm::parse(&head)
        .map_err(|e| LocateError::Error(format!("not a readable HFS+ image: {e}")))?;
    let hfs_parts: Vec<_> = parts
        .into_iter()
        .filter(|p| p.ptype == "Apple_HFS")
        .collect();
    if hfs_parts.len() != 1 {
        return Err(LocateError::Error(
            "not a readable HFS+ image: main HFS+ volume is absent or ambiguous".into(),
        ));
    }
    let part = &hfs_parts[0];
    let mut vol = HfsPlusVolume::open(reader, part.start as u64, part.count as u64, false)
        .map_err(|e| LocateError::Error(format!("not a readable HFS+ image: {e}")))?;
    let item = vol
        .find_file_by_path(reader, PREFS_PATH)
        .map_err(|e| LocateError::Error(format!("not a readable HFS+ image: {e}")))?
        .ok_or_else(|| LocateError::Absent {
            token: "no-prefs-file".into(),
            reason: format!("{PREFS_PATH:?} not found"),
        })?;
    let rf = item
        .resource_fork
        .as_ref()
        .ok_or_else(|| LocateError::Error("missing preferences resource fork".into()))?;
    if !rf.extent_coverage_full {
        return Err(LocateError::Error(
            "preferences resource fork needs extents-overflow records".into(),
        ));
    }
    let fork_obj = Fork {
        logical_size: rf.size,
        total_blocks: rf.total_blocks,
        extents: rf.extents.clone(),
    };
    let fork_bytes = vol
        .read_fork(reader, &fork_obj, "Software Update Preferences resource fork")
        .map_err(LocateError::Error)?;
    let (offset, length) = resource_offset(&fork_bytes)?;
    let spans = vol
        .fork_physical_spans(
            &fork_obj,
            offset as u64,
            (offset + length) as u64,
            "scpp record",
            false,
        )
        .map_err(LocateError::Error)?;
    let span_json: Vec<serde_json::Value> = spans
        .iter()
        .map(|s| serde_json::json!({"start": s.start, "end": s.end}))
        .collect();
    let extents_json: Vec<[u32; 2]> = rf.extents.iter().map(|e| [e.start, e.count]).collect();
    let binding = serde_json::json!({
        "volume": [part.start, part.count, vol.base, vol.block_size, vol.total_blocks],
        "cnid": item.cnid,
        "resource": ["scpp", 1756],
        "fork": {
            "size": rf.size,
            "totalBlocks": rf.total_blocks,
            "extents": extents_json,
            "extentCoverage": "full",
            "primaryExtentBlocks": rf.primary_extent_blocks,
        },
        "spans": span_json,
    });
    Ok(LocatedRecord {
        raw: fork_bytes[offset..offset + length].to_vec(),
        spans,
        binding,
    })
}

pub fn read_schedule(image: &Path) -> Result<Option<(Vec<String>, String)>, String> {
    let mut reader = match FileDiskReader::open(image) {
        Ok(r) => r,
        Err(e) => return Err(format!("cannot open {}: {e}", image.display())),
    };
    match locate_with_reader(&mut reader) {
        Ok(loc) => {
            let sched = Schedule::parse(&loc.raw)?;
            if sched.mask() == 0 {
                return Ok(None);
            }
            let days = sched.days();
            if days.is_empty() {
                return Ok(None);
            }
            Ok(Some((days, sched.from_hhmm())))
        }
        Err(LocateError::Absent { .. }) => Ok(None),
        Err(LocateError::Error(msg)) => Err(msg),
    }
}

fn physical_positions(spans: &[PhysicalSpan]) -> Vec<u64> {
    let mut out = Vec::new();
    for s in spans {
        for pos in s.start..s.end {
            out.push(pos);
        }
    }
    out
}

fn receipt_json(before: &Schedule, after: &Schedule) -> serde_json::Value {
    let sha_full = format!("{:x}", Sha256::digest(after.raw));
    serde_json::json!({
        "path": PREFS_PATH,
        "resource": "scpp 1756",
        "before": before.to_hex(),
        "after": after.to_hex(),
        "before_schedule": before.describe(),
        "after_schedule": after.describe(),
        "changed": before.raw != after.raw,
        "after_sha256": &sha_full[..16],
    })
}

fn open_file_identity(file: &File, path: &Path) -> Result<[u64; 3], String> {
    #[cfg(unix)]
    {
        let held = file.metadata().map_err(|e| e.to_string())?;
        let now = std::fs::symlink_metadata(path).map_err(|e| e.to_string())?;
        if (now.dev(), now.ino(), now.len()) != (held.dev(), held.ino(), held.len()) {
            return Err("setting image path changed".into());
        }
        Ok([held.dev(), held.ino(), held.len()])
    }
    #[cfg(not(unix))]
    {
        let held = file.metadata().map_err(|e| e.to_string())?;
        let now = std::fs::symlink_metadata(path).map_err(|e| e.to_string())?;
        if now.len() != held.len() {
            return Err("setting image path changed".into());
        }
        Ok([0, 0, held.len()])
    }
}

struct HandleReader<'a> {
    file: &'a mut File,
    size: u64,
}

impl<'a> DiskReader for HandleReader<'a> {
    fn size(&self) -> u64 {
        self.size
    }

    fn read_at(&mut self, offset: u64, length: usize, what: &str) -> Result<Vec<u8>, String> {
        crate::hfs_receipt::checked_span(offset, length as u64, self.size, what)?;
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

/// Run a transaction step (`"prepare"`, `"apply"`, `"recover"`) directly on `image`
/// while holding the caller's `StorageLock`.
pub fn transaction(
    image: &Path,
    action: &str,
    plan: Option<&serde_json::Value>,
) -> Result<serde_json::Value, String> {
    if !matches!(action, "prepare" | "apply" | "recover") {
        return Err("unknown setting transaction action".into());
    }
    let mut opts = OpenOptions::new();
    opts.read(true).write(action != "prepare");
    #[cfg(unix)]
    {
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let mut fh = opts
        .open(image)
        .map_err(|e| format!("cannot open setting image {}: {e}", image.display()))?;
    let meta = fh.metadata().map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err("setting image is not a regular file".into());
    }
    let size = meta.len();

    let (raw, spans, mut binding) = {
        let mut hr = HandleReader {
            file: &mut fh,
            size,
        };
        match locate_with_reader(&mut hr) {
            Ok(loc) => (loc.raw, loc.spans, loc.binding),
            Err(LocateError::Absent { token, reason }) => {
                return Ok(serde_json::json!({ "ok": true, "absent": token, "reason": reason }));
            }
            Err(LocateError::Error(msg)) => return Err(msg),
        }
    };
    let ident = open_file_identity(&fh, image)?;
    binding["image"] = serde_json::json!(ident);

    let before = Schedule::parse(&raw)?;
    if before.flags() != KNOWN_FLAGS {
        return Err("setting flags are not the known layout".into());
    }
    let mut expected_bytes = raw.clone();
    expected_bytes[4] = 0;
    expected_bytes[5] = 0;

    if action == "prepare" {
        let expected_sched = Schedule::parse(&expected_bytes)?;
        let mut p = receipt_json(&before, &expected_sched);
        p["schema"] = serde_json::json!(1);
        p["binding"] = binding;
        return Ok(serde_json::json!({ "ok": true, "plan": p }));
    }

    let plan = plan.ok_or_else(|| "setting plan is required".to_string())?;
    if plan.get("schema").and_then(|v| v.as_u64()) != Some(1)
        || plan.get("binding") != Some(&binding)
    {
        return Err("setting image or resource binding changed".into());
    }
    let orig_hex = plan
        .get("before")
        .and_then(|v| v.as_str())
        .ok_or_else(|| "missing before record in plan".to_string())?;
    let original = hex_decode(orig_hex)?;
    let original_sched = Schedule::parse(&original)?;
    let mut expected = original.clone();
    expected[4] = 0;
    expected[5] = 0;
    if original_sched.flags() != KNOWN_FLAGS
        || plan.get("after").and_then(|v| v.as_str()) != Some(&hex_encode(&expected))
    {
        return Err("setting plan is not a known mask-only edit".into());
    }
    if raw != original && raw != expected {
        return Err("setting record differs from the complete before/after images".into());
    }
    let _ = open_file_identity(&fh, image)?;

    if action == "recover" && raw == original && original != expected {
        return Ok(serde_json::json!({ "ok": true, "state": "not-applied" }));
    }
    if action == "apply" && raw != original {
        return Err("setting was changed since prepare".into());
    }
    if action == "apply" {
        let positions = physical_positions(&spans);
        if positions.len() != RECORD_LEN {
            return Err("setting spans are not exactly twenty bytes".into());
        }
        for i in 0..RECORD_LEN {
            if original[i] != expected[i] {
                fh.seek(SeekFrom::Start(positions[i]))
                    .map_err(|e| e.to_string())?;
                fh.write_all(&expected[i..i + 1])
                    .map_err(|e| format!("short setting write: {e}"))?;
            }
        }
    }
    fh.flush().map_err(|e| e.to_string())?;
    fh.sync_all().map_err(|e| e.to_string())?;

    let located = {
        let mut hr = HandleReader {
            file: &mut fh,
            size,
        };
        locate_with_reader(&mut hr).map_err(|e| e.to_string())
    }?;
    let mut current_binding = located.binding;
    current_binding["image"] = serde_json::json!(open_file_identity(&fh, image)?);
    if located.raw != expected || current_binding != binding || located.spans != spans {
        return Err("setting readback/binding did not match".into());
    }
    Ok(serde_json::json!({
        "ok": true,
        "state": if original == expected { "already-off" } else { "disabled" },
    }))
}

fn hex_encode(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn hex_decode(s: &str) -> Result<Vec<u8>, String> {
    if !s.len().is_multiple_of(2) {
        return Err("odd-length hex record".into());
    }
    let mut out = Vec::with_capacity(s.len() / 2);
    for i in (0..s.len()).step_by(2) {
        let b = u8::from_str_radix(&s[i..i + 2], 16)
            .map_err(|e| format!("invalid hex in setting plan: {e}"))?;
        out.push(b);
    }
    Ok(out)
}

#[cfg(any(test, feature = "test-support"))]
pub mod test_support {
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

    fn build_fork_payload(record: &[u8]) -> Vec<u8> {
        let mut data = Vec::new();
        data.extend_from_slice(&(record.len() as u32).to_be_bytes());
        data.extend_from_slice(record);
        let doff = 256u32;
        let mut rmap = vec![0u8; 28 + 2 + 8 + 12];
        let rmap_len = rmap.len() as u16;
        put16(&mut rmap, 24, 28);
        put16(&mut rmap, 26, rmap_len);
        put16(&mut rmap, 28, 0);
        rmap[30..34].copy_from_slice(b"scpp");
        put16(&mut rmap, 34, 0);
        put16(&mut rmap, 36, 10);
        put16(&mut rmap, 38, 1756);
        put16(&mut rmap, 40, 0xFFFF);
        put32(&mut rmap, 42, 0);
        let moff = doff + data.len() as u32;
        let mut out = vec![0u8; doff as usize];
        put32(&mut out, 0, doff);
        put32(&mut out, 4, moff);
        put32(&mut out, 8, data.len() as u32);
        put32(&mut out, 12, rmap.len() as u32);
        out.extend_from_slice(&data);
        out.extend_from_slice(&rmap);
        out
    }

    /// Build a minimal synthetic APM + HFS+ disk image containing `Software Update Preferences`
    /// with `'scpp' 1756 = record`. Parity with `gsu_transaction_fixture.py`.
    pub fn write_synthetic_su_image(path: &Path, record: &[u8]) -> usize {
        let bs = 512usize;
        let base_sec = 64usize;
        let total_secs = 160usize;
        let mut body = vec![0u8; total_secs * bs];
        // DDM + APM
        put16(&mut body, 0, apm::DDM_SIG);
        put16(&mut body, 2, bs as u16);
        put32(&mut body, 4, total_secs as u32);
        apm::set_pm_entry(
            &mut body,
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
            &mut body,
            2,
            2,
            base_sec as u32,
            (total_secs - base_sec) as u32,
            b"SysVol",
            "Apple_HFS",
            apm::STATUS_WRITABLE,
            0,
            None,
        );

        // Raw HFS+ VolumeHeader at (base_sec + 2) * 512, alloc_block_size = 512
        let vh = (base_sec + 2) * bs;
        put16(&mut body, vh, 0x482B);
        put16(&mut body, vh + 2, 4);
        put32(&mut body, vh + 40, bs as u32);
        put32(&mut body, vh + 44, (total_secs - base_sec) as u32);
        // allocation fork @ block 3 (1 block)
        put64(&mut body, vh + 112, 512);
        put32(&mut body, vh + 112 + 12, 1);
        put32(&mut body, vh + 112 + 16, 3);
        put32(&mut body, vh + 112 + 20, 1);
        // extents fork @ block 4 (1 block)
        put64(&mut body, vh + 192, 512);
        put32(&mut body, vh + 192 + 12, 1);
        put32(&mut body, vh + 192 + 16, 4);
        put32(&mut body, vh + 192 + 20, 1);
        body[(base_sec + 4) * bs + 8] = 1;
        put16(&mut body, (base_sec + 4) * bs + 10, 3);
        put16(&mut body, (base_sec + 4) * bs + 14 + 18, 512);
        put32(&mut body, (base_sec + 4) * bs + 14 + 22, 1);
        body[(base_sec + 4) * bs + 14 + 106 + 128] = 0x80;
        put16(&mut body, (base_sec + 4) * bs + 510, 14);
        put16(&mut body, (base_sec + 4) * bs + 508, 120);
        put16(&mut body, (base_sec + 4) * bs + 506, 248);
        put16(&mut body, (base_sec + 4) * bs + 504, 504);

        // catalog fork @ block 5 (4 blocks = 2048B = 4 nodes)
        put64(&mut body, vh + 272, 4 * bs as u64);
        put32(&mut body, vh + 272 + 12, 4);
        put32(&mut body, vh + 272 + 16, 5);
        put32(&mut body, vh + 272 + 20, 4);

        let build_node = |flink: u32, kind: i8, recs: &[Vec<u8>]| -> Vec<u8> {
            let mut n = vec![0u8; bs];
            put32(&mut n, 0, flink);
            n[8] = kind as u8;
            put16(&mut n, 10, recs.len() as u16);
            let mut p = 14usize;
            let mut offs = vec![p];
            for r in recs {
                n[p..p + r.len()].copy_from_slice(r);
                p += r.len();
                offs.push(p);
            }
            for (i, o) in offs.into_iter().enumerate() {
                put16(&mut n, bs - 2 * (i + 1), o as u16);
            }
            n
        };

        let cat_folder = |cnid: u32, parent: u32, name: &str| -> Vec<u8> {
            let u16b = crate::mac_roman::encode_utf16be(name);
            let klen = 6 + u16b.len();
            let pad = klen & 1;
            let mut r = vec![0u8; 2 + klen + pad + 88];
            put16(&mut r, 0, klen as u16);
            put32(&mut r, 2, parent);
            put16(&mut r, 6, name.encode_utf16().count() as u16);
            r[8..8 + u16b.len()].copy_from_slice(&u16b);
            let v = 2 + klen + pad;
            put16(&mut r, v, 1);
            put32(&mut r, v + 8, cnid);
            r
        };

        let fork_payload = build_fork_payload(record);
        let cat_file = |cnid: u32, parent: u32, name: &str| -> Vec<u8> {
            let u16b = crate::mac_roman::encode_utf16be(name);
            let klen = 6 + u16b.len();
            let pad = klen & 1;
            let mut r = vec![0u8; 2 + klen + pad + 248];
            put16(&mut r, 0, klen as u16);
            put32(&mut r, 2, parent);
            put16(&mut r, 6, name.encode_utf16().count() as u16);
            r[8..8 + u16b.len()].copy_from_slice(&u16b);
            let v = 2 + klen + pad;
            put16(&mut r, v, 2);
            put32(&mut r, v + 8, cnid);
            put64(&mut r, v + 168, fork_payload.len() as u64);
            put32(&mut r, v + 168 + 12, 1);
            put32(&mut r, v + 168 + 16, 30);
            put32(&mut r, v + 168 + 20, 1);
            r
        };

        // Header node (node 0): 4 total nodes (0, 1, 2, 3), all allocated (0xF0), root=1, first=2, last=3
        let mut h_rec = vec![0u8; 106];
        put32(&mut h_rec, 2, 1);
        put32(&mut h_rec, 10, 2);
        put32(&mut h_rec, 14, 3);
        put16(&mut h_rec, 18, bs as u16);
        put32(&mut h_rec, 22, 4);
        put32(&mut h_rec, 26, 0);
        let mut map_rec = vec![0u8; bs - 256];
        map_rec[0] = 0xF0;
        let n0 = build_node(0, 1, &[h_rec, vec![0u8; 128], map_rec]);
        let n1 = build_node(0, 0, &[b"index".to_vec()]);
        let n2 = build_node(
            3,
            -1,
            &[
                cat_folder(2, 1, "untitled"),
                cat_folder(10, 2, "System Folder"),
                cat_folder(11, 10, "Preferences"),
            ],
        );
        let n3 = build_node(0, -1, &[cat_file(100, 11, "Software Update Preferences")]);

        body[(base_sec + 5) * bs..(base_sec + 6) * bs].copy_from_slice(&n0);
        body[(base_sec + 6) * bs..(base_sec + 7) * bs].copy_from_slice(&n1);
        body[(base_sec + 7) * bs..(base_sec + 8) * bs].copy_from_slice(&n2);
        body[(base_sec + 8) * bs..(base_sec + 9) * bs].copy_from_slice(&n3);
        body[(base_sec + 30) * bs..(base_sec + 30) * bs + fork_payload.len()]
            .copy_from_slice(&fork_payload);

        std::fs::write(path, &body).unwrap();
        (base_sec + 30) * bs + 260
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prepare_apply_and_read_schedule_round_trip() {
        let dir = std::env::temp_dir().join(format!(
            "ss-guest-su-editor-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let disk = dir.join("Sys.dsk");
        // 0x0000c000 flags, 0x0040 mask (Friday bit 6 -> Sunday in days()), stamp 2026-11-06 18:07:00
        let raw = hex_decode("0000c000004007ea000b00060012000700000006").unwrap();
        let record_offset = test_support::write_synthetic_su_image(&disk, &raw);

        let read = read_schedule(&disk).unwrap().unwrap();
        assert_eq!(read.0, vec!["Sun".to_string()]);
        assert_eq!(read.1, "18:07");

        let prep = transaction(&disk, "prepare", None).unwrap();
        assert_eq!(prep["ok"], true);
        let plan = &prep["plan"];
        assert_eq!(
            plan["before"].as_str(),
            Some("0000c000004007ea000b00060012000700000006")
        );
        assert_eq!(
            plan["after"].as_str(),
            Some("0000c000000007ea000b00060012000700000006")
        );

        let applied = transaction(&disk, "apply", Some(plan)).unwrap();
        assert_eq!(applied["state"], "disabled");
        assert_eq!(read_schedule(&disk).unwrap(), None);

        // Only the 1 mask byte at record_offset + 5 changed
        let disk_bytes = std::fs::read(&disk).unwrap();
        assert_eq!(disk_bytes[record_offset + 5], 0x00);

        let recovered = transaction(&disk, "recover", Some(plan)).unwrap();
        assert_eq!(recovered["state"], "disabled");

        std::fs::remove_dir_all(&dir).unwrap();
    }
}
