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

/// Join letters and accents, as Mac Roman has them. macOS often writes them apart.
pub fn compose(text: &str) -> String {
    icu_normalizer::ComposingNormalizerBorrowed::new_nfc().normalize(text).into_owned()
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

/// Compose common NFD `(base, combining_mark)` pairs into NFC so decomposed macOS
/// filenames like `"Cafe\u{0301}"` encode cleanly in MacRoman.
pub fn normalize_nfc(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    let mut prev: Option<char> = None;
    for ch in input.chars() {
        if let Some(base) = prev {
            if let Some(composed) = compose_pair(base, ch) {
                prev = Some(composed);
                continue;
            }
            out.push(base);
        }
        prev = Some(ch);
    }
    if let Some(last) = prev {
        out.push(last);
    }
    out
}

/// Decompose precomposed Latin characters into NFD + lowercase for HFS+ catalog comparison.
pub fn hfsplus_fold_name(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    for ch in input.chars() {
        if let Some((base, mark)) = decompose_char(ch) {
            for lc in base.to_lowercase() {
                out.push(lc);
            }
            out.push(mark);
        } else {
            for lc in ch.to_lowercase() {
                out.push(lc);
            }
        }
    }
    out
}

/// Compatibility/NFD fallback for non-MacRoman Latin characters (e.g. `'ź'` -> `'z'`).
pub fn nfkd_macroman_fallback(ch: char) -> Option<char> {
    if let Some((base, _)) = decompose_char(ch) {
        if encode_char(base).is_some() {
            return Some(base);
        }
    }
    match ch {
        '\u{00AA}' => Some('a'),
        '\u{00BA}' => Some('o'),
        '\u{0106}' => Some('C'),
        '\u{0107}' => Some('c'),
        '\u{010C}' => Some('C'),
        '\u{010D}' => Some('c'),
        '\u{010E}' => Some('D'),
        '\u{010F}' => Some('d'),
        '\u{011A}' => Some('E'),
        '\u{011B}' => Some('e'),
        '\u{0118}' => Some('E'),
        '\u{0119}' => Some('e'),
        '\u{0104}' => Some('A'),
        '\u{0105}' => Some('a'),
        '\u{0143}' => Some('N'),
        '\u{0144}' => Some('n'),
        '\u{0147}' => Some('N'),
        '\u{0148}' => Some('n'),
        '\u{0158}' => Some('R'),
        '\u{0159}' => Some('r'),
        '\u{015A}' => Some('S'),
        '\u{015B}' => Some('s'),
        '\u{0160}' => Some('S'),
        '\u{0161}' => Some('s'),
        '\u{0164}' => Some('T'),
        '\u{0165}' => Some('t'),
        '\u{016E}' => Some('U'),
        '\u{016F}' => Some('u'),
        '\u{0179}' | '\u{017B}' | '\u{017D}' => Some('Z'),
        '\u{017A}' | '\u{017C}' | '\u{017E}' => Some('z'),
        '\u{0172}' => Some('U'),
        '\u{0173}' => Some('u'),
        _ => None,
    }
}

fn compose_pair(base: char, mark: char) -> Option<char> {
    match (base, mark) {
        ('A', '\u{0300}') => Some('\u{00C0}'),
        ('A', '\u{0301}') => Some('\u{00C1}'),
        ('A', '\u{0302}') => Some('\u{00C2}'),
        ('A', '\u{0303}') => Some('\u{00C3}'),
        ('A', '\u{0308}') => Some('\u{00C4}'),
        ('A', '\u{030A}') => Some('\u{00C5}'),
        ('C', '\u{0327}') => Some('\u{00C7}'),
        ('E', '\u{0300}') => Some('\u{00C8}'),
        ('E', '\u{0301}') => Some('\u{00C9}'),
        ('E', '\u{0302}') => Some('\u{00CA}'),
        ('E', '\u{0308}') => Some('\u{00CB}'),
        ('I', '\u{0300}') => Some('\u{00CC}'),
        ('I', '\u{0301}') => Some('\u{00CD}'),
        ('I', '\u{0302}') => Some('\u{00CE}'),
        ('I', '\u{0308}') => Some('\u{00CF}'),
        ('N', '\u{0303}') => Some('\u{00D1}'),
        ('O', '\u{0300}') => Some('\u{00D2}'),
        ('O', '\u{0301}') => Some('\u{00D3}'),
        ('O', '\u{0302}') => Some('\u{00D4}'),
        ('O', '\u{0303}') => Some('\u{00D5}'),
        ('O', '\u{0308}') => Some('\u{00D6}'),
        ('U', '\u{0300}') => Some('\u{00D9}'),
        ('U', '\u{0301}') => Some('\u{00DA}'),
        ('U', '\u{0302}') => Some('\u{00DB}'),
        ('U', '\u{0308}') => Some('\u{00DC}'),
        ('Y', '\u{0308}') => Some('\u{0178}'),
        ('a', '\u{0300}') => Some('\u{00E0}'),
        ('a', '\u{0301}') => Some('\u{00E1}'),
        ('a', '\u{0302}') => Some('\u{00E2}'),
        ('a', '\u{0303}') => Some('\u{00E3}'),
        ('a', '\u{0308}') => Some('\u{00E4}'),
        ('a', '\u{030A}') => Some('\u{00E5}'),
        ('c', '\u{0327}') => Some('\u{00E7}'),
        ('e', '\u{0300}') => Some('\u{00E8}'),
        ('e', '\u{0301}') => Some('\u{00E9}'),
        ('e', '\u{0302}') => Some('\u{00EA}'),
        ('e', '\u{0308}') => Some('\u{00EB}'),
        ('i', '\u{0300}') => Some('\u{00EC}'),
        ('i', '\u{0301}') => Some('\u{00ED}'),
        ('i', '\u{0302}') => Some('\u{00EE}'),
        ('i', '\u{0308}') => Some('\u{00EF}'),
        ('n', '\u{0303}') => Some('\u{00F1}'),
        ('o', '\u{0300}') => Some('\u{00F2}'),
        ('o', '\u{0301}') => Some('\u{00F3}'),
        ('o', '\u{0302}') => Some('\u{00F4}'),
        ('o', '\u{0303}') => Some('\u{00F5}'),
        ('o', '\u{0308}') => Some('\u{00F6}'),
        ('u', '\u{0300}') => Some('\u{00F9}'),
        ('u', '\u{0301}') => Some('\u{00FA}'),
        ('u', '\u{0302}') => Some('\u{00FB}'),
        ('u', '\u{0308}') => Some('\u{00FC}'),
        ('y', '\u{0308}') => Some('\u{00FF}'),
        _ => None,
    }
}

fn decompose_char(ch: char) -> Option<(char, char)> {
    match ch {
        '\u{00C0}' => Some(('A', '\u{0300}')),
        '\u{00C1}' => Some(('A', '\u{0301}')),
        '\u{00C2}' => Some(('A', '\u{0302}')),
        '\u{00C3}' => Some(('A', '\u{0303}')),
        '\u{00C4}' => Some(('A', '\u{0308}')),
        '\u{00C5}' => Some(('A', '\u{030A}')),
        '\u{00C7}' => Some(('C', '\u{0327}')),
        '\u{00C8}' => Some(('E', '\u{0300}')),
        '\u{00C9}' => Some(('E', '\u{0301}')),
        '\u{00CA}' => Some(('E', '\u{0302}')),
        '\u{00CB}' => Some(('E', '\u{0308}')),
        '\u{00CC}' => Some(('I', '\u{0300}')),
        '\u{00CD}' => Some(('I', '\u{0301}')),
        '\u{00CE}' => Some(('I', '\u{0302}')),
        '\u{00CF}' => Some(('I', '\u{0308}')),
        '\u{00D1}' => Some(('N', '\u{0303}')),
        '\u{00D2}' => Some(('O', '\u{0300}')),
        '\u{00D3}' => Some(('O', '\u{0301}')),
        '\u{00D4}' => Some(('O', '\u{0302}')),
        '\u{00D5}' => Some(('O', '\u{0303}')),
        '\u{00D6}' => Some(('O', '\u{0308}')),
        '\u{00D9}' => Some(('U', '\u{0300}')),
        '\u{00DA}' => Some(('U', '\u{0301}')),
        '\u{00DB}' => Some(('U', '\u{0302}')),
        '\u{00DC}' => Some(('U', '\u{0308}')),
        '\u{0178}' => Some(('Y', '\u{0308}')),
        '\u{00E0}' => Some(('a', '\u{0300}')),
        '\u{00E1}' => Some(('a', '\u{0301}')),
        '\u{00E2}' => Some(('a', '\u{0302}')),
        '\u{00E3}' => Some(('a', '\u{0303}')),
        '\u{00E4}' => Some(('a', '\u{0308}')),
        '\u{00E5}' => Some(('a', '\u{030A}')),
        '\u{00E7}' => Some(('c', '\u{0327}')),
        '\u{00E8}' => Some(('e', '\u{0300}')),
        '\u{00E9}' => Some(('e', '\u{0301}')),
        '\u{00EA}' => Some(('e', '\u{0302}')),
        '\u{00EB}' => Some(('e', '\u{0308}')),
        '\u{00EC}' => Some(('i', '\u{0300}')),
        '\u{00ED}' => Some(('i', '\u{0301}')),
        '\u{00EE}' => Some(('i', '\u{0302}')),
        '\u{00EF}' => Some(('i', '\u{0308}')),
        '\u{00F1}' => Some(('n', '\u{0303}')),
        '\u{00F2}' => Some(('o', '\u{0300}')),
        '\u{00F3}' => Some(('o', '\u{0301}')),
        '\u{00F4}' => Some(('o', '\u{0302}')),
        '\u{00F5}' => Some(('o', '\u{0303}')),
        '\u{00F6}' => Some(('o', '\u{0308}')),
        '\u{00F9}' => Some(('u', '\u{0300}')),
        '\u{00FA}' => Some(('u', '\u{0301}')),
        '\u{00FB}' => Some(('u', '\u{0302}')),
        '\u{00FC}' => Some(('u', '\u{0308}')),
        '\u{00FF}' => Some(('y', '\u{0308}')),
        '\u{0179}' => Some(('Z', '\u{0301}')),
        '\u{017A}' => Some(('z', '\u{0301}')),
        _ => None,
    }
}

/// Validate a classic HFS volume name (parity with `software_stage._validate_volume_name`
/// and `native-hfsplus.py`): non-empty, no `:` or NUL, MacRoman-encodable, `<= 27` bytes.
pub fn validate_hfs_volume_name(name: &str) -> Result<Vec<u8>, String> {
    let nfc = normalize_nfc(name);
    if nfc.is_empty() {
        return Err("volume name must not be empty".into());
    }
    if nfc.contains(':') || nfc.contains('\0') {
        return Err(format!("invalid HFS volume name {name:?}: ':' and NUL are forbidden"));
    }
    let encoded = encode_strict(&nfc)?;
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
    let nfc = normalize_nfc(raw);
    let cleaned: String = nfc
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
        let Some(candidate) = (if encode_char(ch).is_some() {
            Some(ch)
        } else {
            nfkd_macroman_fallback(ch)
        }) else {
            continue;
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
    #[test]
    fn composing_changes_no_mac_roman_character() {
        for byte in 0u8..=255 {
            let text = super::decode(&[byte]);
            assert_eq!(super::compose(&text), text);
        }
        assert_eq!(super::compose("Cafe\u{301} u\u{308}"), "Caf\u{e9} \u{fc}");
    }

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
