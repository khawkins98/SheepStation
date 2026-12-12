//! Is this SheepShaver a NewSheep build? (#2529)
//!
//! SheepStation's managed Mac OS 9.2.2 path depends on NewSheep-only emulator behaviour: the
//! v02.28 ROM read from the installer, the native read-only ATAPI installer drive, and the
//! `sheep` launcher's environment. An upstream or older SheepShaver found first on `PATH`, or
//! picked by hand, runs none of that and fails later, at boot, as a symptom with no cause.
//!
//! NewSheep builds carry a fixed marker string (`ns_newsheep_engine_marker` in
//! `SheepShaver/src/Unix/user_strings_unix.cpp`). This module looks for it in the file's bytes.
//! That is deliberately static: probing by running the binary would execute an unknown program
//! just to label it, and SheepShaver does its host set-up before it parses `--help`.
//!
//! What this establishes, and what it does not:
//! - present => the file was built from NewSheep sources at or after the marker's introduction.
//!   It does not prove the build is current, unmodified, or healthy; `binary_build_id` (#1957)
//!   answers "same build?", which is a different question.
//! - absent => not identifiable as NewSheep. That includes upstream SheepShaver and NewSheep
//!   builds older than the marker, which is why the caller WARNS rather than refuses: the
//!   maintainer decision on #2529 allows overriding the bundled engine with another build.

use std::path::Path;

/// The prefix SheepStation searches for. The suffix after `/` is the marker contract version.
pub const MARKER_PREFIX: &[u8] = b"NewSheep-Engine-Marker/";

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum EngineIdentity {
    /// The marker is present; `contract` is the number after the `/`.
    NewSheep { contract: u32 },
    /// The file was read and carries no marker.
    Unidentified,
    /// The file could not be read, so nothing is known either way.
    Unreadable(String),
}

fn find(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || haystack.len() < needle.len() {
        return None;
    }
    let first = needle[0];
    let last_start = haystack.len() - needle.len();
    let mut index = 0;
    while index <= last_start {
        match haystack[index..=last_start].iter().position(|&byte| byte == first) {
            Some(offset) => {
                let start = index + offset;
                if &haystack[start..start + needle.len()] == needle {
                    return Some(start);
                }
                index = start + 1;
            }
            None => return None,
        }
    }
    None
}

pub fn identify_bytes(bytes: &[u8]) -> EngineIdentity {
    let Some(start) = find(bytes, MARKER_PREFIX) else {
        return EngineIdentity::Unidentified;
    };
    let digits: Vec<u8> = bytes[start + MARKER_PREFIX.len()..]
        .iter()
        .take(9)
        .take_while(|byte| byte.is_ascii_digit())
        .copied()
        .collect();
    match std::str::from_utf8(&digits).ok().and_then(|text| text.parse().ok()) {
        Some(contract) => EngineIdentity::NewSheep { contract },
        None => EngineIdentity::Unidentified,
    }
}

pub fn identify(path: &Path) -> EngineIdentity {
    scan(path).0
}

/// The SheepSSL capability marker prefix (#3725). A `--with-sheepssl` engine carries
/// `NewSheep-Engine-Capability/sheepssl/<n>` (`ns_sheepssl_capability_marker`, defined only under
/// `ENABLE_SHEEPSSL` in `SheepShaver/src/Unix/user_strings_unix.cpp`).
///
/// What this establishes: the bridge was compiled into this file. It does not establish that the
/// bridge is enabled (the per-Mac `sheepssl` pref and Internet (NAT) decide that at boot, and the
/// engine prints `[SHEEPSSL] state=...`), nor that it works on this host. Absent means "built
/// without SheepSSL, or before the marker existed"; both mean the setting would do nothing.
///
/// The number after the last `/` is the pref contract: `1` was the branch-era boolean pref,
/// `2` the tri-state `on|off|auto` string pref (#3757). The app writes only `on`/`off`, which
/// both accept, so the number is reported but nothing depends on it.
pub const SHEEPSSL_CAPABILITY_PREFIX: &[u8] = b"NewSheep-Engine-Capability/sheepssl/";

/// The PDF printer capability marker prefix (Issue #13). Engines with the in-process LPD PDF
/// printer carry `NewSheep-Engine-Capability/printer/<n>` in `user_strings_unix.cpp`.
pub const PRINTER_CAPABILITY_PREFIX: &[u8] = b"NewSheep-Engine-Capability/printer/";

/// What Automatic (unset or `auto`) means in this engine (#3757): the engine derives this marker
/// from `SHEEPSSL_PRODUCT_DEFAULT_ON` in `sheepssl.h`. Present => on. Absent, including the
/// `/off` marker and engines older than it, => off, which is what those engines do.
pub const SHEEPSSL_AUTO_ON_MARKER: &[u8] = b"NewSheep-Engine-SheepSSL-Auto/on\0";

/// Whether the engine turns SheepSSL on for a Mac left on Automatic. Requires the NUL that ends
/// the C string, so a longer word starting "on" cannot match.
pub fn sheepssl_automatic_on(bytes: &[u8]) -> bool {
    find(bytes, SHEEPSSL_AUTO_ON_MARKER).is_some()
}

/// The HTML simplifier's capability marker (#47): the engine reads the per-Mac
/// `sheepssl_simplify` pref (`on|off|auto`, unset = auto). Defined next to the SheepSSL marker
/// under `ENABLE_SHEEPSSL` in `user_strings_unix.cpp`. A separate marker rather than a bump of
/// the `sheepssl` contract, so engines and apps that know only `sheepssl/2` are unaffected. Its
/// `/` after `sheepssl` differs from this marker's `-`, so `SHEEPSSL_CAPABILITY_PREFIX` never
/// matches it. Requires the NUL: a later `/10` must not read as `/1`.
pub const SHEEPSSL_SIMPLIFY_CAPABILITY: &[u8] = b"NewSheep-Engine-Capability/sheepssl-simplify/1\0";

/// What Automatic means for the simplifier in this engine, derived from
/// `SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON` in `sheepssl.h`. Present => on; absent => off.
pub const SHEEPSSL_SIMPLIFY_AUTO_ON_MARKER: &[u8] = b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0";

/// The SheepSSL marker's contract number, or `None` when the bytes carry no marker.
pub fn sheepssl_contract(bytes: &[u8]) -> Option<u32> {
    let mut rest = bytes;
    while let Some(start) = find(rest, SHEEPSSL_CAPABILITY_PREFIX) {
        let after = &rest[start + SHEEPSSL_CAPABILITY_PREFIX.len()..];
        let digits: Vec<u8> =
            after.iter().take(9).take_while(|byte| byte.is_ascii_digit()).copied().collect();
        if let Some(contract) = std::str::from_utf8(&digits).ok().and_then(|text| text.parse().ok()) {
            return Some(contract);
        }
        rest = after;
    }
    None
}

/// Whether `bytes` carry the SheepSSL capability marker followed by a contract number.
pub fn has_sheepssl_bytes(bytes: &[u8]) -> bool {
    sheepssl_contract(bytes).is_some()
}

/// The PDF printer marker's contract number, or `None` when the bytes carry no marker.
pub fn printer_contract(bytes: &[u8]) -> Option<u32> {
    let mut rest = bytes;
    while let Some(start) = find(rest, PRINTER_CAPABILITY_PREFIX) {
        let after = &rest[start + PRINTER_CAPABILITY_PREFIX.len()..];
        let digits: Vec<u8> =
            after.iter().take(9).take_while(|byte| byte.is_ascii_digit()).copied().collect();
        if let Some(contract) = std::str::from_utf8(&digits).ok().and_then(|text| text.parse().ok()) {
            return Some(contract);
        }
        rest = after;
    }
    None
}

/// Whether `bytes` carry the PDF printer capability marker followed by a contract number.
pub fn has_printer_bytes(bytes: &[u8]) -> bool {
    printer_contract(bytes).is_some()
}

/// What one read of the engine file says about SheepSSL.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct SheepSslSupport {
    /// The capability marker's contract number; `None` = built without SheepSSL.
    pub contract: Option<u32>,
    /// Automatic means on in this engine. Only meaningful with a contract.
    pub automatic_on: bool,
    /// The engine reads the `sheepssl_simplify` pref (#47). Only with a SheepSSL contract.
    pub simplify: bool,
    /// Automatic means the simplifier is on in this engine. Only meaningful with `simplify`.
    pub simplify_automatic_on: bool,
}

/// Identity, SheepSSL support, and PDF printer capability from ONE read of the engine file.
pub fn scan_with_printer(path: &Path) -> (EngineIdentity, SheepSslSupport, Option<u32>) {
    match std::fs::read(path) {
        Ok(bytes) => {
            let contract = sheepssl_contract(&bytes);
            let automatic_on = contract.is_some() && sheepssl_automatic_on(&bytes);
            let simplify = contract.is_some() && find(&bytes, SHEEPSSL_SIMPLIFY_CAPABILITY).is_some();
            let simplify_automatic_on = simplify && find(&bytes, SHEEPSSL_SIMPLIFY_AUTO_ON_MARKER).is_some();
            let printer = printer_contract(&bytes);
            let support = SheepSslSupport { contract, automatic_on, simplify, simplify_automatic_on };
            (identify_bytes(&bytes), support, printer)
        }
        Err(error) => (EngineIdentity::Unreadable(error.to_string()), SheepSslSupport::default(), None),
    }
}

/// Identity and SheepSSL support from ONE read of the engine file. An unreadable file reports
/// no capability: nothing is known, and the setting must not claim to work.
pub fn scan(path: &Path) -> (EngineIdentity, SheepSslSupport) {
    let (id, ssl, _) = scan_with_printer(path);
    (id, ssl)
}

/// The plain-language warning for an engine that is not identifiable as NewSheep, or `None`.
/// `offer_built_in` is true only when the app carries an engine AND the user's own choice
/// replaced it, i.e. exactly when the **Use Built-in Engine** button is shown.
pub fn warning_for(identity: &EngineIdentity, offer_built_in: bool) -> Option<String> {
    let back = if offer_built_in {
        " Use Built-in Engine switches back to the engine inside SheepStation."
    } else {
        ""
    };
    match identity {
        EngineIdentity::NewSheep { .. } => None,
        EngineIdentity::Unidentified => Some(format!(
            "This SheepShaver is not a recognisable SheepStation build. SheepStation needs its own \
             SheepShaver build to install and run Mac OS 9.2.2; another build, such as upstream \
             SheepShaver or an older build, may fail when a Mac starts.{}",
            back
        )),
        EngineIdentity::Unreadable(detail) => Some(format!(
            "SheepStation could not read this SheepShaver to check that it is a SheepStation build \
             ({}). It may fail when a Mac starts.{}",
            detail, back
        )),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_the_marker_anywhere_in_the_file() {
        let mut bytes = vec![0u8; 4096];
        bytes.extend_from_slice(b"NewSheep-Engine-Marker/1\0");
        bytes.extend_from_slice(&[0xff; 64]);
        assert_eq!(identify_bytes(&bytes), EngineIdentity::NewSheep { contract: 1 });
    }

    #[test]
    fn reads_a_later_contract_number() {
        assert_eq!(
            identify_bytes(b"xxNewSheep-Engine-Marker/12 managed\0"),
            EngineIdentity::NewSheep { contract: 12 }
        );
    }

    #[test]
    fn upstream_text_is_not_mistaken_for_the_marker() {
        // Near misses: the product name alone, a truncated prefix, and a prefix with no number.
        for bytes in [
            &b"SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig"[..],
            &b"NewSheep display"[..],
            &b"NewSheep-Engine-Marker"[..],
            &b"NewSheep-Engine-Marker/x"[..],
            &b""[..],
        ] {
            assert_eq!(identify_bytes(bytes), EngineIdentity::Unidentified, "{:?}", bytes);
        }
    }

    #[test]
    fn a_partial_match_before_the_real_one_does_not_hide_it() {
        assert_eq!(
            identify_bytes(b"NewSheep-EngineNewSheep-Engine-Marker/3\0"),
            EngineIdentity::NewSheep { contract: 3 }
        );
    }

    #[test]
    fn sheepssl_capability_needs_the_full_marker_and_a_number() {
        assert!(has_sheepssl_bytes(b"\0NewSheep-Engine-Marker/1\0NewSheep-Engine-Capability/sheepssl/1\0"));
        assert!(has_sheepssl_bytes(b"NewSheep-Engine-Capability/sheepssl/xNewSheep-Engine-Capability/sheepssl/2"));
        for bytes in [
            &b"NewSheep-Engine-Marker/1\0"[..],
            // The pref text and the not-built witness are in every build; neither is the marker.
            &b"sheepssl\0state=off reason=not-built\0SheepSSL: let classic browsers"[..],
            &b"NewSheep-Engine-Capability/sheepssl/"[..],
            &b"NewSheep-Engine-Capability/sheepssl/x"[..],
            &b"NewSheep-Engine-Capability/other/1"[..],
            &b""[..],
        ] {
            assert!(!has_sheepssl_bytes(bytes), "{:?}", bytes);
        }
        // The contract number says what Automatic means (#3757).
        assert_eq!(sheepssl_contract(b"NewSheep-Engine-Capability/sheepssl/1\0"), Some(1));
        assert_eq!(sheepssl_contract(b"NewSheep-Engine-Capability/sheepssl/2\0"), Some(2));
        assert_eq!(sheepssl_contract(b"NewSheep-Engine-Capability/sheepssl/x/sheepssl/12"), None);
        assert_eq!(
            sheepssl_contract(b"NewSheep-Engine-Capability/sheepssl/xNewSheep-Engine-Capability/sheepssl/12"),
            Some(12)
        );
        assert!(sheepssl_automatic_on(b"xNewSheep-Engine-SheepSSL-Auto/on\0"));
        assert!(!sheepssl_automatic_on(b"NewSheep-Engine-SheepSSL-Auto/off\0"));
        assert!(!sheepssl_automatic_on(b"NewSheep-Engine-SheepSSL-Auto/once\0"));
        assert!(!sheepssl_automatic_on(b"NewSheep-Engine-SheepSSL-Auto/on"));
        assert_eq!(printer_contract(b"NewSheep-Engine-Capability/printer/1\0"), Some(1));
        assert!(has_printer_bytes(b"\0NewSheep-Engine-Capability/printer/1\0"));
        assert!(!has_printer_bytes(b"NewSheep-Engine-Capability/printer/x\0"));
        assert!(!has_printer_bytes(b"NewSheep-Engine-Capability/printer/"));
    }

    #[test]
    fn scan_reads_identity_and_capability_together() {
        let dir = std::env::temp_dir().join(format!("sheepssl-ui-scan-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let with = dir.join("with");
        let without = dir.join("without");
        std::fs::write(&with, b"NewSheep-Engine-Marker/1\0NewSheep-Engine-Capability/sheepssl/1\0").unwrap();
        std::fs::write(&without, b"NewSheep-Engine-Marker/1\0").unwrap();
        let auto_on = dir.join("auto-on");
        let auto_off = dir.join("auto-off");
        let orphan = dir.join("auto-on-without-capability");
        std::fs::write(&auto_on, b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0").unwrap();
        std::fs::write(&auto_off, b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/off\0").unwrap();
        std::fs::write(&orphan, b"NewSheep-Engine-SheepSSL-Auto/on\0").unwrap();
        let support = |contract, automatic_on| SheepSslSupport { contract, automatic_on, ..Default::default() };
        assert_eq!(scan(&with), (EngineIdentity::NewSheep { contract: 1 }, support(Some(1), false)));
        assert_eq!(scan(&without), (EngineIdentity::NewSheep { contract: 1 }, support(None, false)));
        assert_eq!(scan(&auto_on).1, support(Some(2), true));
        assert_eq!(scan(&auto_off).1, support(Some(2), false));
        assert_eq!(scan(&orphan).1, support(None, false));
        assert!(matches!(scan(&dir.join("missing")), (EngineIdentity::Unreadable(_), s) if s == support(None, false)));
        // #47: the simplifier pair, read only alongside a SheepSSL contract.
        let ssl = b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0".to_vec();
        let write = |name: &str, extra: &[u8], with_ssl: bool| {
            let path = dir.join(name);
            let mut bytes = if with_ssl { ssl.clone() } else { Vec::new() };
            bytes.extend_from_slice(extra);
            std::fs::write(&path, bytes).unwrap();
            scan(&path).1
        };
        let simp = |auto_on| SheepSslSupport { contract: Some(2), automatic_on: true, simplify: true, simplify_automatic_on: auto_on };
        let cap = b"NewSheep-Engine-Capability/sheepssl-simplify/1\0";
        assert_eq!(write("s-on", &[&cap[..], b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0"].concat(), true), simp(true));
        assert_eq!(write("s-off", &[&cap[..], b"NewSheep-Engine-SheepSSL-Simplify-Auto/off\0"].concat(), true), simp(false));
        assert_eq!(write("s-none", b"", true), support(Some(2), true), "pre-#47 engine: no simplifier");
        assert_eq!(write("s-auto-only", b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0", true), support(Some(2), true));
        assert_eq!(write("s-no-ssl", &[&cap[..], b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0"].concat(), false), support(None, false));
        assert_eq!(write("s-bumped", b"NewSheep-Engine-Capability/sheepssl-simplify/10\0", true), support(Some(2), true));
        // The simplifier marker never reads as the SheepSSL contract.
        assert_eq!(sheepssl_contract(cap), None);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn unreadable_file_is_reported_not_guessed() {
        let missing = std::env::temp_dir().join(format!(
            "siliconsheep-identity-missing-{}",
            std::process::id()
        ));
        assert!(matches!(identify(&missing), EngineIdentity::Unreadable(_)));
    }

    #[test]
    fn warning_names_the_problem_and_only_offers_a_way_back_when_there_is_one() {
        assert_eq!(warning_for(&EngineIdentity::NewSheep { contract: 1 }, true), None);
        let plain = warning_for(&EngineIdentity::Unidentified, false).unwrap();
        assert!(plain.contains("not a recognisable SheepStation build"), "{plain}");
        assert!(!plain.contains("Use Built-in Engine"), "{plain}");
        let with_back = warning_for(&EngineIdentity::Unidentified, true).unwrap();
        assert!(with_back.contains("Use Built-in Engine"), "{with_back}");
        let unreadable =
            warning_for(&EngineIdentity::Unreadable("denied".into()), false).unwrap();
        assert!(unreadable.contains("could not read"), "{unreadable}");
    }
}
