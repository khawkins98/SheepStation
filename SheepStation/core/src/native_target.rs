//! Declared native product targets and their positive guest boot witness.
//! ROM identity does not establish the OS installed on mutable boot media.
//! The launcher feeds this witness only before the Installed transition. It
//! rejects conflicting/malformed SYSV in that window, not lifetime OS changes
//! or lines received after an already completed commit.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NativeTarget {
    MacOs921,
    MacOs922,
}

impl NativeTarget {
    pub fn declared(value: Option<&str>) -> Result<Self, String> {
        match value {
            Some("macos921") => Ok(Self::MacOs921),
            // Historical native manifests used the 9.2.2-only contract even
            // when the optional target field was absent. Preserve that arm;
            // do not infer a different OS from its ROM or display name.
            None | Some("") | Some("macos922") => Ok(Self::MacOs922),
            _ => Err(
                "Choose Mac OS 9.2.1 or 9.2.2 as this native Mac's target before starting it."
                    .into(),
            ),
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::MacOs921 => "Mac OS 9.2.1",
            Self::MacOs922 => "Mac OS 9.2.2",
        }
    }

    fn sysv(self) -> &'static str {
        match self {
            Self::MacOs921 => "0921",
            Self::MacOs922 => "0922",
        }
    }
}

pub struct NativeTargetWitness {
    target: NativeTarget,
    saw_version: bool,
    saw_ready: bool,
    wrong_version: bool,
}

impl NativeTargetWitness {
    pub fn new(target: NativeTarget) -> Self {
        Self {
            target,
            saw_version: false,
            saw_ready: false,
            wrong_version: false,
        }
    }

    /// Clear pre-commit witness observations at a same-PID Restart so partial
    /// or conflicting markers from the previous boot generation cannot leak into
    /// the restarted generation. Preserves the declared target.
    pub fn reset(&mut self) {
        self.saw_version = false;
        self.saw_ready = false;
        self.wrong_version = false;
    }

    pub fn observe(&mut self, line: &str) -> bool {
        for (offset, marker) in line.match_indices("[SYSV] osVersion") {
            let token = &line[offset + marker.len()..];
            let value = token.strip_prefix("=0x").unwrap_or("");
            let version = value.get(..4);
            let boundary = value
                .as_bytes()
                .get(4)
                .map_or(true, |c| c.is_ascii_whitespace() || *c == b'(');
            if version == Some(self.target.sysv()) && boundary {
                self.saw_version = true;
            } else {
                // A wrong/unknown OS in this same launch cannot be redeemed by
                // a later matching line. READY alone must never commit a disk.
                self.wrong_version = true;
            }
        }
        self.saw_ready |= line.contains("[READY]") && line.contains("desktop settled");
        self.saw_version && self.saw_ready && !self.wrong_version
    }
}

/// The Apple-only installer has the CD on unit 0 and its target on unit 1.
pub fn is_nvram_bootpath_to_installer_target_disk(line: &str) -> bool {
    nvram_ata_partition(line, "1:").is_some()
}

/// Two-disc setup keeps the hard disk on unit 0, even on first boot.
/// A cold redirect cannot confirm that the guest restarted into the target.
pub fn is_os93_target_restart(line: &str, restarted: bool, partition: usize) -> bool {
    restarted && nvram_ata_partition(line, "0:") == Some(partition)
}

fn nvram_ata_partition(line: &str, unit: &str) -> Option<usize> {
    let entry = line.strip_prefix("[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device=")?;
    let (_, target) = entry.rsplit_once(" -> '")?;
    let part = target
        .strip_suffix('\'')?
        .strip_prefix("/pci/mac-io/ata-3/ata-disk@")?
        .strip_prefix(unit)?;
    if !part.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    part.parse().ok().filter(|&p| p > 0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn historical_missing_target_retains_the_922_contract() {
        for value in [None, Some(""), Some("macos922")] {
            assert_eq!(
                NativeTarget::declared(value).unwrap(),
                NativeTarget::MacOs922
            );
        }
        assert_eq!(
            NativeTarget::declared(Some("macos921")).unwrap(),
            NativeTarget::MacOs921
        );
        for value in ["macos9", "macos923", "v02.24", "unknown"] {
            assert!(NativeTarget::declared(Some(value)).is_err());
        }
    }

    #[test]
    fn each_target_requires_its_own_actual_sysv_and_ready() {
        for target in [NativeTarget::MacOs921, NativeTarget::MacOs922] {
            let mut check = NativeTargetWitness::new(target);
            assert!(!check.observe("[READY] desktop settled"));
            assert!(check.observe(&format!(
                "[SYSV] osVersion=0x{} (actual guest)",
                target.sysv()
            )));
            let mut check = NativeTargetWitness::new(target);
            assert!(!check.observe(&format!("[SYSV] osVersion=0x{}", target.sysv())));
            assert!(!check.observe("[APP] frontApp='Finder'"));
            assert!(check.observe("[READY] desktop settled"));
        }
    }

    #[test]
    fn wrong_missing_unknown_and_conflicting_os_never_commit() {
        for (target, wrong) in [
            (NativeTarget::MacOs921, "0922"),
            (NativeTarget::MacOs922, "0921"),
        ] {
            for value in [wrong, "0904", "zzzz", "09210", "09220", ""] {
                let mut check = NativeTargetWitness::new(target);
                assert!(!check.observe(&format!("[SYSV] osVersion=0x{value}")));
                assert!(!check.observe("[READY] desktop settled"));
                assert!(!check.observe(&format!("[SYSV] osVersion=0x{}", target.sysv())));
            }
        }
    }

    #[test]
    fn matching_then_conflicting_version_before_ready_refuses_commit() {
        for (target, wrong) in [
            (NativeTarget::MacOs921, "0922"),
            (NativeTarget::MacOs922, "0921"),
        ] {
            for malformed in [
                format!("=0x{wrong}"),
                "=0921".into(),
                "=0x092".into(),
                "".into(),
            ] {
                let mut check = NativeTargetWitness::new(target);
                assert!(!check.observe(&format!("[SYSV] osVersion=0x{}", target.sysv())));
                assert!(!check.observe(&format!("[SYSV] osVersion{malformed}")));
                assert!(!check.observe("[READY] desktop settled"));
            }
            let mut check = NativeTargetWitness::new(target);
            assert!(!check.observe(&format!(
                "[SYSV] osVersion=0x{} [SYSV] osVersion=garbage",
                target.sysv()
            )));
            assert!(!check.observe("[READY] desktop settled"));
        }
    }

    #[test]
    fn reset_clears_partial_version_ready_and_wrong_version_state_keeping_target() {
        let mut check = NativeTargetWitness::new(NativeTarget::MacOs922);
        assert!(!check.observe("[SYSV] osVersion=0x0922"));
        assert!(!check.observe("[SYSV] osVersion=0x0904"));
        check.reset();
        // Pre-restart version and wrong-version poison are gone; a fresh READY
        // alone cannot commit, and a fresh 0922 + READY succeeds.
        assert!(!check.observe("[READY] desktop settled"));
        check.reset();
        assert!(!check.observe("[READY] desktop settled"));
        assert!(check.observe("[SYSV] osVersion=0x0922"));
    }

    #[test]
    fn os93_requires_a_restart_to_the_exact_hard_disk_partition() {
        for p in [6, 8] {
            let line = format!("[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='@0:{p}' -> '/pci/mac-io/ata-3/ata-disk@0:{p}'");
            assert!(is_os93_target_restart(&line, true, p));
            assert!(!is_os93_target_restart(&line, false, p));
            assert!(!is_os93_target_restart(&line, true, p + 1));
            assert!(!is_os93_target_restart(&line.replace("@0:", "@1:"), true, p));
            assert!(!is_os93_target_restart(&line.replace("ata-disk", "atapi-disk"), true, p));
            assert!(!is_nvram_bootpath_to_installer_target_disk(&line));
        }
    }

    #[test]
    fn nvram_bootpath_redirect_matches_only_installer_target_ata_disk_unit_1() {
        assert!(is_nvram_bootpath_to_installer_target_disk(
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='/pci@f2000000/mac-io@0/ata-3@f3020000/@1:6,\\\\:tbxi' -> '/pci/mac-io/ata-3/ata-disk@1:6'"
        ));
        assert!(is_nvram_bootpath_to_installer_target_disk(
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='hd:10' -> '/pci/mac-io/ata-3/ata-disk@1:10'"
        ));
        for rejected in [
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='cd:8' -> '/pci/mac-io/ata-3/atapi-disk@0:8'",
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='hd:6' -> '/pci/mac-io/ata-3/ata-disk@0:6'",
            "[OF-BOOTDEV] ignoring NVRAM boot-device='/pci@f2000000/mac-io@0/ata-3@f3020000/@1:6,\\\\:tbxi' (ata-3 unit 1 unavailable or mismatched; live=0); keeping static bootpath",
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='hd:6' -> '/pci/mac-io/ata-3/ata-disk@1:'",
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='hd:6' -> '/pci/mac-io/ata-3/ata-disk@1:6a'",
            "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='hd:6' -> '/pci/mac-io/ata-3/ata-disk@1:6' extra",
            "noise [OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='hd:6' -> '/pci/mac-io/ata-3/ata-disk@1:6'",
        ] {
            assert!(
                !is_nvram_bootpath_to_installer_target_disk(rejected),
                "unexpectedly accepted: {rejected}"
            );
        }
    }
}
