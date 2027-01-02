//! Read-only look at a saved session's `state.bin`: was it saved with an NVRAM device?
//!
//! Why: the engine restores a session only on the machine it was saved on. With the device on it
//! refuses a state that holds no NVRAM banks (`native_wire_restore_active_bank` in
//! SheepShaver/src/Unix/nvram_native_wire.cpp). A Mac that got its device later would therefore
//! lose every session it saved before, so the launch has to follow the session it restores.
//!
//! Format owner: the engine. SheepShaver/src/include/vm_snapshot.h holds the layout ("Wire layout
//! of state.bin") and `SectionId`; `StateTlvWriter` and `StateTlvReader` in
//! SheepShaver/src/machine/vm_snapshot.cpp write and check it. The tests below pin the lines of
//! those files this reader relies on, and tools/core/check_format_versions.py pins the numbers.
//!
//! This is not a validator. It answers only for a file the engine's reader would accept this far;
//! every doubt is an error, and the caller then launches exactly as it did before this reader
//! existed, so the engine gives its own refusal. Section CRCs are left to the engine: the SHA-256
//! over the whole file is checked here, and the engine checks both before it looks at NVRAM.
use sha2::{Digest, Sha256};
use std::io::Read;
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;

pub const STATE_FILENAME: &str = "state.bin";
const STATE_MAGIC: &[u8; 8] = b"SSVMST01";
const STATE_FORMAT_VERSION: u32 = 1;
const SECTION_SCHEMA_VERSION: u32 = 1;
const NATIVE_NVRAM_SECTION_ID: u32 = 8;
const HEADER_BYTES: usize = 24;
const SECTION_HEADER_BYTES: usize = 16;
const TRAILER_BYTES: usize = 32;
/// Far above real files (a few MB; guest RAM and video memory are separate files). It only
/// keeps a wrong file from being read into memory whole.
const MAX_STATE_BYTES: u64 = 512 * 1024 * 1024;

/// Whether the session in `bundle_dir` was saved with the NVRAM device attached.
pub fn saved_with_native_nvram(bundle_dir: &Path) -> Result<bool, String> {
    let path = bundle_dir.join(STATE_FILENAME);
    let error = |e: std::io::Error| format!("Could not read {}: {e}", path.display());
    // As for NVRAM records: never follow a link and never block on something that is not a file.
    let file = std::fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(&path)
        .map_err(error)?;
    let meta = file.metadata().map_err(error)?;
    if !meta.is_file() || meta.len() > MAX_STATE_BYTES {
        return Err(format!("{} is not a saved state.", path.display()));
    }
    let mut bytes = Vec::with_capacity(meta.len() as usize);
    file.take(MAX_STATE_BYTES + 1).read_to_end(&mut bytes).map_err(error)?;
    Ok(section_ids(&bytes)?.contains(&NATIVE_NVRAM_SECTION_ID))
}

/// The section ids of a complete, undamaged version 1 state, in file order.
fn section_ids(bytes: &[u8]) -> Result<Vec<u32>, String> {
    let word = |at: usize| u32::from_le_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]]);
    if bytes.len() < HEADER_BYTES + TRAILER_BYTES || &bytes[..8] != STATE_MAGIC {
        return Err("The saved state is cut short or is not a saved state.".into());
    }
    let (version, flags, count, reserved) = (word(8), word(12), word(16), word(20));
    if version != STATE_FORMAT_VERSION || flags != 0 || reserved != 0 {
        return Err(format!("The saved state has an unknown format (version {version})."));
    }
    let (body, trailer) = bytes.split_at(bytes.len() - TRAILER_BYTES);
    if Sha256::digest(body)[..] != *trailer {
        return Err("The saved state is damaged (checksum mismatch).".into());
    }
    let mut ids = Vec::new();
    let mut at = HEADER_BYTES;
    for _ in 0..count {
        if body.len() - at < SECTION_HEADER_BYTES {
            return Err("The saved state ends inside a section header.".into());
        }
        let (id, schema, length) = (word(at), word(at + 4), word(at + 8) as usize);
        at += SECTION_HEADER_BYTES;
        if !(1..=NATIVE_NVRAM_SECTION_ID).contains(&id)
            || schema != SECTION_SCHEMA_VERSION
            || ids.contains(&id)
        {
            return Err(format!("The saved state has an unknown section ({id}, version {schema})."));
        }
        if length > body.len() - at {
            return Err("The saved state ends inside a section.".into());
        }
        ids.push(id);
        at += length;
    }
    if at != body.len() {
        return Err("The saved state has bytes after its last section.".into());
    }
    Ok(ids)
}

#[cfg(any(test, feature = "test-support"))]
/// A complete state with the seven required sections, and the NVRAM section when asked for.
/// Written from the layout in vm_snapshot.h, independently of `section_ids`.
pub fn test_state_bytes(with_nvram: bool) -> Vec<u8> {
    let ids = 1..=if with_nvram { 8u32 } else { 7 };
    let mut out = b"SSVMST01".to_vec();
    for value in [1u32, 0, ids.clone().count() as u32, 0] {
        out.extend(value.to_le_bytes());
    }
    for id in ids {
        let payload = vec![id as u8; id as usize];
        for value in [id, 1, payload.len() as u32, test_crc32(&payload)] {
            out.extend(value.to_le_bytes());
        }
        out.extend(payload);
    }
    let digest = Sha256::digest(&out);
    out.extend(digest);
    out
}
#[cfg(any(test, feature = "test-support"))]
fn test_crc32(bytes: &[u8]) -> u32 {
    !bytes.iter().fold(!0u32, |crc, byte| {
        (0..8).fold(crc ^ u32::from(*byte), |crc, _| {
            (crc >> 1) ^ (0xedb8_8320 & (crc & 1).wrapping_neg())
        })
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEADER: &str = include_str!("../../../SheepShaver/src/include/vm_snapshot.h");
    const SOURCE: &str = include_str!("../../../SheepShaver/src/machine/vm_snapshot.cpp");

    /// Both files came out of the engine's own StateTlvWriter (payload of section n: n bytes
    /// of value n), so this reader is checked against the engine and not against itself.
    const ENGINE_WITHOUT: &[u8] =
        include_bytes!("../../../SheepShaver/tools/fixtures/formats/state-sections-1-7-v1.bin");
    const ENGINE_WITH: &[u8] =
        include_bytes!("../../../SheepShaver/tools/fixtures/formats/state-sections-1-8-v1.bin");

    fn resealed(mut bytes: Vec<u8>, change: impl FnOnce(&mut Vec<u8>)) -> Vec<u8> {
        bytes.truncate(bytes.len() - TRAILER_BYTES);
        change(&mut bytes);
        let digest = Sha256::digest(&bytes);
        bytes.extend(digest);
        bytes
    }

    #[test]
    fn states_written_by_the_engine_are_read_correctly() {
        assert_eq!(section_ids(ENGINE_WITHOUT).unwrap(), (1..=7).collect::<Vec<_>>());
        assert_eq!(section_ids(ENGINE_WITH).unwrap(), (1..=8).collect::<Vec<_>>());
        assert_eq!(test_state_bytes(false), ENGINE_WITHOUT);
        assert_eq!(test_state_bytes(true), ENGINE_WITH);
    }

    #[test]
    fn a_damaged_short_or_unknown_state_is_an_error_and_never_an_answer() {
        for whole in [ENGINE_WITHOUT, ENGINE_WITH] {
            for end in 0..whole.len() {
                assert!(section_ids(&whole[..end]).is_err(), "cut to {end} bytes");
            }
            for at in 0..whole.len() {
                let mut bad = whole.to_vec();
                bad[at] ^= 0x40;
                assert!(section_ids(&bad).is_err(), "changed byte {at}");
            }
            let mut longer = whole.to_vec();
            longer.push(0);
            assert!(section_ids(&longer).is_err());
        }
        // With a right checksum, so that only the check named here can refuse it.
        let cases: [(&str, fn(&mut Vec<u8>)); 9] = [
            ("format version", |b| b[8] = 2),
            ("flags", |b| b[12] = 1),
            ("reserved", |b| b[20] = 1),
            ("fewer sections than stored", |b| b[16] = 6),
            ("more sections than stored", |b| b[16] = 8),
            ("unknown section", |b| b[24] = 9),
            ("section version", |b| b[28] = 2),
            ("the same section twice", |b| b[24] = 2),
            ("length past the end", |b| b[32] = 0xff),
        ];
        for (name, change) in cases {
            let bad = resealed(ENGINE_WITHOUT.to_vec(), change);
            assert!(section_ids(&bad).is_err(), "{name}");
        }
    }

    #[test]
    fn a_missing_file_or_a_link_is_an_error() {
        let dir = std::env::temp_dir().join(format!("ns-snapshot-state-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir(&dir).unwrap();
        assert!(saved_with_native_nvram(&dir).is_err());
        std::fs::write(dir.join("other"), ENGINE_WITHOUT).unwrap();
        std::os::unix::fs::symlink("other", dir.join(STATE_FILENAME)).unwrap();
        assert!(saved_with_native_nvram(&dir).is_err());
        std::fs::remove_file(dir.join(STATE_FILENAME)).unwrap();
        std::fs::write(dir.join(STATE_FILENAME), ENGINE_WITHOUT).unwrap();
        assert_eq!(saved_with_native_nvram(&dir), Ok(false));
        std::fs::write(dir.join(STATE_FILENAME), ENGINE_WITH).unwrap();
        assert_eq!(saved_with_native_nvram(&dir), Ok(true));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// The engine owns this format. When one of these lines changes, read the change, then
    /// change the reader above (and regenerate the two fixtures), not only this test.
    #[test]
    fn the_engine_still_writes_the_format_this_reader_knows() {
        for line in [
            "static const uint32_t kFormatVersion = 1u;",
            "static const char *const kStateFilename = \"state.bin\";",
            "kCpuPpc = 1u,",
            "kNativeNvram = 8u,\n};",
            "//   Header (24 bytes):\n//     [0..7]   \"SSVMST01\"\n//     [8..11]  format_version (uint32 = 1)\n//     [12..15] flags          (uint32 = 0)\n//     [16..19] section_count  (uint32)\n//     [20..23] reserved       (uint32 = 0)",
            "//   Per section (16 + payload_len bytes):\n//     [0..3]   section_id     (uint32)\n//     [4..7]   schema_version (uint32)\n//     [8..11]  payload_len    (uint32)\n//     [12..15] payload_crc32  (uint32, IEEE 802.3 CRC32 of payload)\n//     [16..]   payload bytes\n//   Trailer (32 bytes):\n//     [0..31]  raw SHA-256 over all preceding bytes [0 .. size - 32).",
        ] {
            assert!(HEADER.contains(line), "vm_snapshot.h changed: {line}");
        }
        for line in [
            "kStateMagic[8] = {'S', 'S', 'V', 'M', 'S', 'T', '0', '1'};",
            "kStateHeaderBytes = 24u;",
            "kStateSectionHeaderBytes = 16u;",
            "kStateTrailerBytes = 32u;",
            "PutU32LE(hdr_words + 0, kFormatVersion);\n\tPutU32LE(hdr_words + 4, 0u); // flags\n\tPutU32LE(hdr_words + 8, static_cast<uint32_t>(sorted.size()));\n\tPutU32LE(hdr_words + 12, 0u); // reserved",
            "PutU32LE(shdr + 0, static_cast<uint32_t>(sec.id));\n\t\tPutU32LE(shdr + 4, sec.schema_version);\n\t\tPutU32LE(shdr + 8, static_cast<uint32_t>(sec.payload.size()));\n\t\tPutU32LE(shdr + 12, crc);",
        ] {
            assert!(SOURCE.contains(line), "vm_snapshot.cpp changed: {line}");
        }
    }
}
