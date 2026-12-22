//! MacRoman and UTF-16BE string codecs and HFS naming helpers.
//!
//! Pure clean-room implementation matching Mac OS Roman (`x-mac-roman`) codepoints
//! for HFS/HFS+ volume labels, catalog entries, and resource forks without external crates.

pub const HFS_MAX_VOLNAME_BYTES: usize = 27;

/// Standard Apple MacRoman mapping for byte values `0x80..=0xFF`.
const MAC_ROMAN_HIGH: [char; 128] = [
    '\u{00C4}', '\u{00C5}', '\u{00C7}', '\u{00C9}', '\u{00D1}', '\u{00D6}', '\u{00DC}', '\u{00E1}',
    '\u{00E0}', '\u{00E2}', '\u{00E4}', '\u{00E3}', '\u{00E5}', '\u{00E7}', '\u{00E9}', '\u{00E8}',
    '\u{00EA}', '\u{00EB}', '\u{00ED}', '\u{00EC}', '\u{00EE}', '\u{00EF}', '\u{00F1}', '\u{00F3}',
    '\u{00F2}', '\u{00F4}', '\u{00F6}', '\u{00F5}', '\u{00FA}', '\u{00F9}', '\u{00FB}', '\u{00FC}',
    '\u{2020}', '\u{00B0}', '\u{00A2}', '\u{00A3}', '\u{00A7}', '\u{2022}', '\u{00B6}', '\u{00DF}',
    '\u{00AE}', '\u{00A9}', '\u{2122}', '\u{00B4}', '\u{00A8}', '\u{2260}', '\u{00C6}', '\u{00D8}',
    '\u{221E}', '\u{00B1}', '\u{2264}', '\u{2265}', '\u{00A5}', '\u{00B5}', '\u{2202}', '\u{2211}',
    '\u{220F}', '\u{03C0}', '\u{222B}', '\u{00AA}', '\u{00BA}', '\u{03A9}', '\u{00E6}', '\u{00F8}',
    '\u{00BF}', '\u{00A1}', '\u{00AC}', '\u{221A}', '\u{0192}', '\u{2248}', '\u{2206}', '\u{00AB}',
    '\u{00BB}', '\u{2026}', '\u{00A0}', '\u{00C0}', '\u{00C3}', '\u{00D5}', '\u{0152}', '\u{0153}',
    '\u{2013}', '\u{2014}', '\u{201C}', '\u{201D}', '\u{2018}', '\u{2019}', '\u{00F7}', '\u{25CA}',
    '\u{00FF}', '\u{0178}', '\u{2044}', '\u{20AC}', '\u{2039}', '\u{203A}', '\u{FB01}', '\u{FB02}',
    '\u{2021}', '\u{00B7}', '\u{201A}', '\u{201E}', '\u{2030}', '\u{00C2}', '\u{00CA}', '\u{00C1}',
    '\u{00CB}', '\u{00C8}', '\u{00CD}', '\u{00CE}', '\u{00CF}', '\u{00CC}', '\u{00D3}', '\u{00D4}',
    '\u{F8FF}', '\u{00D2}', '\u{00DA}', '\u{00DB}', '\u{00D9}', '\u{0131}', '\u{02C6}', '\u{02DC}',
    '\u{00AF}', '\u{02D8}', '\u{02D9}', '\u{02DA}', '\u{00B8}', '\u{02DD}', '\u{02DB}', '\u{02C7}',
];

/// Decode MacRoman bytes into a Rust UTF-8 `String`.
pub fn decode(bytes: &[u8]) -> String {
    let mut out = String::with_capacity(bytes.len());
    for &b in bytes {
        if b < 0x80 {
            out.push(b as char);
        } else {
            out.push(MAC_ROMAN_HIGH[(b - 0x80) as usize]);
        }
    }
    out
}

/// Encode a single Unicode `char` to MacRoman byte if representable.
pub fn encode_char(c: char) -> Option<u8> {
    if (c as u32) < 0x80 {
        return Some(c as u8);
    }
    MAC_ROMAN_HIGH
        .iter()
        .position(|&mapped| mapped == c)
        .map(|idx| 0x80 + idx as u8)
}

/// Encode a string strictly into MacRoman, failing if any character is unrepresentable.
pub fn encode_strict(text: &str) -> Result<Vec<u8>, String> {
    let mut out = Vec::with_capacity(text.len());
    for ch in text.chars() {
        match encode_char(ch) {
            Some(b) => out.push(b),
            None => {
                return Err(format!(
                    "character {ch:?} cannot be encoded in MacRoman"
                ));
            }
        }
    }
    Ok(out)
}

/// Encode a string into MacRoman, replacing unrepresentable characters with `b'?'`.
pub fn encode_lossy(text: &str) -> Vec<u8> {
    text.chars()
        .map(|ch| encode_char(ch).unwrap_or(b'?'))
        .collect()
}

/// Decode big-endian UTF-16 bytes into a `String` (using `U+FFFD` for unpaired surrogates).
pub fn decode_utf16be(bytes: &[u8]) -> String {
    let units: Vec<u16> = bytes
        .chunks_exact(2)
        .map(|c| u16::from_be_bytes([c[0], c[1]]))
        .collect();
    String::from_utf16_lossy(&units)
}

/// Encode a `str` into big-endian UTF-16 bytes.
pub fn encode_utf16be(text: &str) -> Vec<u8> {
    let mut out = Vec::with_capacity(text.len() * 2);
    for unit in text.encode_utf16() {
        out.extend_from_slice(&unit.to_be_bytes());
    }
    out
}

/// Decode Pascal string `[len, payload...]` stored in a fixed-size byte slice as MacRoman.
pub fn decode_pstring(buf: &[u8]) -> String {
    let Some(&len) = buf.first() else {
        return String::new();
    };
    let take = (len as usize).min(buf.len().saturating_sub(1));
    decode(&buf[1..1 + take])
}

/// Decode NUL-terminated C string as Latin-1 (matches `apm._cstr`).
pub fn decode_cstr_latin1(buf: &[u8]) -> String {
    let end = buf.iter().position(|&b| b == 0).unwrap_or(buf.len());
    buf[..end].iter().map(|&b| b as char).collect()
}

/// Validate a classic HFS volume name (parity with `software_stage._validate_volume_name`
/// and `native-hfsplus.py`): non-empty, no `:` or NUL, MacRoman-encodable, `<= 27` bytes.
pub fn validate_hfs_volume_name(name: &str) -> Result<Vec<u8>, String> {
    if name.is_empty() {
        return Err("volume name must not be empty".into());
    }
    if name.contains(':') || name.contains('\0') {
        return Err(format!("invalid HFS volume name {name:?}: ':' and NUL are forbidden"));
    }
    let encoded = encode_strict(name)?;
    if encoded.len() > HFS_MAX_VOLNAME_BYTES {
        return Err(format!(
            "HFS volume name {name:?} exceeds {HFS_MAX_VOLNAME_BYTES} MacRoman bytes ({})",
            encoded.len()
        ));
    }
    Ok(encoded)
}

/// Sanitize a host label into a valid <=27-byte MacRoman HFS volume name
/// (parity with `preformat::volume_name_for` and `software_stage::_safe_volume_name`).
pub fn sanitize_hfs_volume_name(raw: &str, fallback: &str) -> String {
    let cleaned: String = raw
        .trim()
        .chars()
        .map(|c| match c {
            ':' | '/' | '\0' => '-',
            _ => c,
        })
        .collect();
    let mut out = String::new();
    let mut byte_len = 0usize;
    for ch in cleaned.chars() {
        let candidate = match encode_char(ch) {
            Some(_) => ch,
            None => continue,
        };
        if byte_len + 1 > HFS_MAX_VOLNAME_BYTES {
            break;
        }
        out.push(candidate);
        byte_len += 1;
    }
    let trimmed = out.trim();
    if trimmed.is_empty() {
        fallback.to_string()
    } else {
        trimmed.to_string()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mac_roman_round_trips_extended_symbols() {
        // Apple logo U+F8FF (0xF0), florin U+0192 (0xC4), trademark U+2122 (0xAA), e-acute 0x8E
        let raw = [0x4D, 0x61, 0x63, 0x20, 0x8E, 0xAA, 0xC4, 0xF0];
        let s = decode(&raw);
        assert_eq!(s, "Mac \u{00E9}\u{2122}\u{0192}\u{F8FF}");
        assert_eq!(encode_strict(&s).unwrap(), raw);
    }

    #[test]
    fn strict_encode_rejects_unrepresentable_emoji() {
        assert!(encode_strict("Hello 🚀").is_err());
        assert_eq!(encode_lossy("Hello 🚀"), b"Hello ?");
    }

    #[test]
    fn validate_hfs_volume_name_enforces_27_byte_limit_and_colons() {
        assert!(validate_hfs_volume_name("").is_err());
        assert!(validate_hfs_volume_name("Bad:Name").is_err());
        assert!(validate_hfs_volume_name(&"a".repeat(28)).is_err());
        assert_eq!(validate_hfs_volume_name("Mac OS 9.2.2").unwrap().len(), 12);
        // 27 MacRoman bytes even when > 27 UTF-8 bytes
        let accented = "é".repeat(27);
        assert_eq!(validate_hfs_volume_name(&accented).unwrap().len(), 27);
    }

    #[test]
    fn sanitize_hfs_volume_name_replaces_colons_and_caps_length() {
        assert_eq!(sanitize_hfs_volume_name("  A:B/C  ", "Untitled"), "A-B-C");
        assert_eq!(sanitize_hfs_volume_name("🚀🚀🚀", "Software"), "Software");
        let long = format!("{}suffix", "x".repeat(27));
        assert_eq!(sanitize_hfs_volume_name(&long, "Software").len(), 27);
    }
}
