//! Host-side validation, foreground-VM focus gating, and packed non-sensitive
//! status encoding for in-guest SheepStation Settings (Issue #35).
//!
//! Security invariants:
//! - Guest status snapshots carry ONLY booleans, small enums, and bounded
//!   integers across two 32-bit words (`word0`, `word1`); no host filesystem
//!   paths (`extfs`, `printer_dir`, `rom`, `HOME`) can ever be encoded here.
//! - Dual allowlist (mirrors `SheepShaver/src/guest_settings_bridge.cpp`):
//!   only the 10 real `ALL_SETTINGS_SECTIONS` keys and the 3 host-parity live
//!   toggles (`audio_mute`, `resolution_lock`, `printer_open_preview`) pass.
//! - Foreground-VM focus gate: `open_section` focus requests are dropped unless
//!   the authenticated per-VM socket's SDL3 window currently holds host focus or
//!   held it within the last `FOCUS_GRACE_MS` (500 ms).

use std::collections::HashMap;
use std::time::{Duration, Instant};

pub const GS_MAGIC: u32 = 0x53;
pub const GS_VERSION: u32 = 0x01;
pub const GS_HEADER: u32 = (GS_MAGIC << 24) | (GS_VERSION << 16);

pub const FLAG_HOST_APP_CONNECTED: u32 = 1 << 0;
pub const FLAG_SHEEPSSL_EFFECTIVE: u32 = 1 << 1;
pub const FLAG_PRINTER_EFFECTIVE: u32 = 1 << 2;
pub const FLAG_GHOSTSCRIPT_AVAILABLE: u32 = 1 << 3;
pub const FLAG_PRINTER_OPEN_PREVIEW: u32 = 1 << 4;
pub const FLAG_SHARED_FOLDER_CONFIGURED: u32 = 1 << 5;
pub const FLAG_DYNAMIC_RESIZE_ENABLED: u32 = 1 << 6;
pub const FLAG_RESOLUTION_LOCKED: u32 = 1 << 7;
pub const FLAG_CLIPBOARD_ENABLED: u32 = 1 << 8;
pub const FLAG_HOST_AUDIO_MUTED: u32 = 1 << 9;
pub const FLAG_MOUSE_GRABBED: u32 = 1 << 10;
pub const FLAG_FULLSCREEN: u32 = 1 << 11;
pub const FLAG_CAN_TOGGLE_RES_LOCK: u32 = 1 << 12;
pub const FLAG_CAN_TOGGLE_OPEN_PREVIEW: u32 = 1 << 13;
pub const FLAG_CAN_TOGGLE_AUDIO_MUTED: u32 = 1 << 14;
pub const FLAG_CAN_OPEN_HOST_SETTINGS: u32 = 1 << 15;

pub const NET_OFF: u32 = 0;
pub const NET_SLIRP: u32 = 1;
pub const NET_VDE: u32 = 2;
pub const NET_OTHER: u32 = 3;

pub const VM_AUTO: u32 = 0;
pub const VM_OFF: u32 = 1;
pub const VM_ON: u32 = 2;
#[allow(dead_code)]
pub const VM_UNKNOWN: u32 = 3;

pub const GS_SRC_NONE: u32 = 0;
pub const GS_SRC_MANAGED: u32 = 1;
pub const GS_SRC_SYSTEM: u32 = 2;

pub const ETH_GMAC: u32 = 0;
pub const ETH_HOST_CALL: u32 = 1;
pub const ETH_OTHER: u32 = 2;

pub const RAM_BIT_64: u32 = 1 << 0;
pub const RAM_BIT_128: u32 = 1 << 1;
pub const RAM_BIT_256: u32 = 1 << 2;
pub const RAM_BIT_512: u32 = 1 << 3;
pub const RAM_MASK_ALL: u32 = 0x0f;
pub const MAX_VM_NAME_CHARS: usize = 63;

pub const FOCUS_GRACE_WINDOW: Duration = Duration::from_millis(500);

pub const ALLOWED_SETTINGS_SECTIONS: [&str; 10] = [
    "general",
    "display",
    "input",
    "network",
    "sound",
    "shared-folder",
    "memory",
    "system-disk",
    "work-disk",
    "optical",
];

pub const ALLOWED_LIVE_TOGGLES: [&str; 3] = [
    "audio_mute",
    "resolution_lock",
    "printer_open_preview",
];

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ValidatedGuestAction {
    OpenSection(String),
    SetToggle { key: String, value: bool },
    SetVmName { name: String },
    SetRamMb { ram_mb: u32 },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GuestActionRejectReason {
    InvalidKind,
    InvalidSection,
    InvalidToggle,
    MissingToggleValue,
    ToggleUnavailable,
    InvalidVmName,
    InvalidRamSize,
    RamSizeUnavailable,
    UnfocusedVm,
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct GuestToggleCapabilities {
    pub can_toggle_resolution_lock: bool,
    pub can_toggle_open_preview: bool,
    pub ram_allowed_mask: u32,
}

pub fn ram_bit_for_mb(mb: u32) -> u32 {
    match mb {
        64 => RAM_BIT_64,
        128 => RAM_BIT_128,
        256 => RAM_BIT_256,
        512 => RAM_BIT_512,
        _ => 0,
    }
}

pub fn compute_ram_allowed_mask(profile: &crate::vm::VmProfile) -> u32 {
    let mut mask = 0u32;
    for mb in crate::ram_policy::NEW_WORLD_RAM_MB {
        let bytes = i64::from(mb) * crate::ram_policy::MIB;
        if crate::ram_policy::validate_saved(profile, bytes).is_ok() {
            mask |= ram_bit_for_mb(mb);
        }
    }
    mask
}

#[derive(Debug, Clone, Copy)]
struct FocusEntry {
    focused: bool,
    last_focused_at: Option<Instant>,
}

/// Tracks SDL3 window focus per authenticated VM ID so background VMs cannot
/// steal host focus via guest-originated `open_section` requests.
#[derive(Debug, Default)]
pub struct GuestFocusGate {
    by_vm: HashMap<String, FocusEntry>,
}

/// Live host-observed runtime booleans for a running VM (resolution lock, audio
/// mute, mouse grab, fullscreen), kept per VM so multi-VM sessions stay isolated.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct GuestLiveFlags {
    pub resolution_locked: bool,
    pub host_muted: bool,
    pub mouse_grabbed: bool,
    pub fullscreen: bool,
}

#[derive(Debug, Default)]
pub struct HostGuestSettingsState {
    pub focus_gate: GuestFocusGate,
    pub live_by_vm: HashMap<String, GuestLiveFlags>,
}

impl HostGuestSettingsState {
    pub fn update_live_from_chrome_json(&mut self, vm_id: &str, json: &str) {
        let Ok(val) = serde_json::from_str::<serde_json::Value>(json) else {
            return;
        };
        let entry = self.live_by_vm.entry(vm_id.to_string()).or_default();
        if let Some(v) = val.get("resolution_locked").and_then(|x| x.as_bool()) {
            entry.resolution_locked = v;
        }
        if let Some(v) = val.get("host_muted").and_then(|x| x.as_bool()) {
            entry.host_muted = v;
        }
        if let Some(v) = val.get("mouse_grabbed").and_then(|x| x.as_bool()) {
            entry.mouse_grabbed = v;
        }
        if let Some(v) = val.get("fullscreen").and_then(|x| x.as_bool()) {
            entry.fullscreen = v;
        }
    }

    pub fn set_host_muted(&mut self, vm_id: &str, muted: bool) {
        self.live_by_vm.entry(vm_id.to_string()).or_default().host_muted = muted;
    }

    pub fn live_flags(&self, vm_id: &str) -> GuestLiveFlags {
        self.live_by_vm.get(vm_id).copied().unwrap_or_default()
    }

    pub fn remove_vm(&mut self, vm_id: &str) {
        self.focus_gate.remove_vm(vm_id);
        self.live_by_vm.remove(vm_id);
    }
}

impl GuestFocusGate {
    pub fn record_focus(&mut self, vm_id: &str, focused: bool, now: Instant) {
        if focused {
            // Revoke every other VM's focus and grace window immediately so
            // switching from VM-A to VM-B cannot let VM-A hijack focus during
            // its old 500 ms grace period.
            for (other_id, entry) in self.by_vm.iter_mut() {
                if other_id != vm_id {
                    entry.focused = false;
                    entry.last_focused_at = None;
                }
            }
            self.by_vm.insert(
                vm_id.to_string(),
                FocusEntry {
                    focused: true,
                    last_focused_at: Some(now),
                },
            );
        } else if let Some(entry) = self.by_vm.get_mut(vm_id) {
            entry.focused = false;
            entry.last_focused_at = Some(now);
        } else {
            // Focus lost without prior focus-gained: record as unfocused with no grace window.
            self.by_vm.insert(
                vm_id.to_string(),
                FocusEntry {
                    focused: false,
                    last_focused_at: None,
                },
            );
        }
    }

    pub fn remove_vm(&mut self, vm_id: &str) {
        self.by_vm.remove(vm_id);
    }

    pub fn allow_focus_handoff(&self, vm_id: &str, now: Instant) -> bool {
        let Some(entry) = self.by_vm.get(vm_id) else {
            return false;
        };
        if entry.focused {
            return true;
        }
        entry
            .last_focused_at
            .map(|t| now.saturating_duration_since(t) <= FOCUS_GRACE_WINDOW)
            .unwrap_or(false)
    }
}

/// Validate a reverse-pushed `ConsoleEvent::GuestSettingsAction` from the engine.
/// Enforces the host allowlist, capability availability, and the foreground-VM focus
/// gate for both `open_section` and `set_toggle` (so a background VM cannot enable
/// `printer_open_preview` and immediately print to steal focus with Preview.app).
pub fn validate_guest_action(
    vm_id: &str,
    kind: &str,
    target: &str,
    value: Option<bool>,
    value_str: Option<&str>,
    focus_gate: &GuestFocusGate,
    caps: GuestToggleCapabilities,
    now: Instant,
) -> Result<ValidatedGuestAction, GuestActionRejectReason> {
    match kind {
        "open_section" => {
            if !ALLOWED_SETTINGS_SECTIONS.contains(&target) {
                return Err(GuestActionRejectReason::InvalidSection);
            }
            if !focus_gate.allow_focus_handoff(vm_id, now) {
                return Err(GuestActionRejectReason::UnfocusedVm);
            }
            Ok(ValidatedGuestAction::OpenSection(target.to_string()))
        }
        "set_toggle" => {
            if !ALLOWED_LIVE_TOGGLES.contains(&target) {
                return Err(GuestActionRejectReason::InvalidToggle);
            }
            let Some(val) = value else {
                return Err(GuestActionRejectReason::MissingToggleValue);
            };
            if !focus_gate.allow_focus_handoff(vm_id, now) {
                return Err(GuestActionRejectReason::UnfocusedVm);
            }
            if target == "resolution_lock" && !caps.can_toggle_resolution_lock {
                return Err(GuestActionRejectReason::ToggleUnavailable);
            }
            if target == "printer_open_preview" && !caps.can_toggle_open_preview {
                return Err(GuestActionRejectReason::ToggleUnavailable);
            }
            Ok(ValidatedGuestAction::SetToggle {
                key: target.to_string(),
                value: val,
            })
        }
        "set_vm_name" => {
            if target != "name" {
                return Err(GuestActionRejectReason::InvalidVmName);
            }
            let Some(raw) = value_str else {
                return Err(GuestActionRejectReason::InvalidVmName);
            };
            let trimmed = raw.trim();
            let char_count = trimmed.chars().count();
            if char_count == 0
                || char_count > MAX_VM_NAME_CHARS
                || trimmed.chars().any(|c| c.is_control())
            {
                return Err(GuestActionRejectReason::InvalidVmName);
            }
            if !focus_gate.allow_focus_handoff(vm_id, now) {
                return Err(GuestActionRejectReason::UnfocusedVm);
            }
            Ok(ValidatedGuestAction::SetVmName {
                name: trimmed.to_string(),
            })
        }
        "set_ram_mb" => {
            if target != "ramsize" {
                return Err(GuestActionRejectReason::InvalidRamSize);
            }
            let Some(raw) = value_str else {
                return Err(GuestActionRejectReason::InvalidRamSize);
            };
            let Ok(ram_mb) = raw.trim().parse::<u32>() else {
                return Err(GuestActionRejectReason::InvalidRamSize);
            };
            let bit = ram_bit_for_mb(ram_mb);
            if bit == 0 {
                return Err(GuestActionRejectReason::InvalidRamSize);
            }
            if !focus_gate.allow_focus_handoff(vm_id, now) {
                return Err(GuestActionRejectReason::UnfocusedVm);
            }
            if (caps.ram_allowed_mask & bit) == 0 {
                return Err(GuestActionRejectReason::RamSizeUnavailable);
            }
            Ok(ValidatedGuestAction::SetRamMb { ram_mb })
        }
        _ => Err(GuestActionRejectReason::InvalidKind),
    }
}

/// Non-sensitive per-VM status inputs packed into three 32-bit words.
/// Deliberately contains NO host paths, URLs, or strings.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct GuestStatusInputs {
    pub network_mode: u32,
    pub vm_policy: u32,
    pub ghostscript_source: u32,
    pub ethernet_adapter: u32,
    pub mouse_grab_scale_pct: u32,
    pub ram_mib: u32,
    pub ram_allowed_mask: u32,

    pub sheepssl_effective: bool,
    pub printer_effective: bool,
    pub ghostscript_available: bool,
    pub printer_open_preview: bool,
    pub shared_folder_configured: bool,
    pub dynamic_resize_enabled: bool,
    pub resolution_locked: bool,
    pub clipboard_enabled: bool,
    pub host_audio_muted: bool,
    pub mouse_grabbed: bool,
    pub fullscreen: bool,
}

pub fn pack_guest_status(inputs: &GuestStatusInputs) -> (u32, u32, u32) {
    let mut d0 = GS_HEADER
        | FLAG_HOST_APP_CONNECTED
        | FLAG_CAN_OPEN_HOST_SETTINGS
        | FLAG_CAN_TOGGLE_AUDIO_MUTED;

    if inputs.sheepssl_effective {
        d0 |= FLAG_SHEEPSSL_EFFECTIVE;
    }
    if inputs.printer_effective {
        d0 |= FLAG_PRINTER_EFFECTIVE | FLAG_CAN_TOGGLE_OPEN_PREVIEW;
    }
    if inputs.ghostscript_available {
        d0 |= FLAG_GHOSTSCRIPT_AVAILABLE;
    }
    if inputs.printer_open_preview {
        d0 |= FLAG_PRINTER_OPEN_PREVIEW;
    }
    if inputs.shared_folder_configured {
        d0 |= FLAG_SHARED_FOLDER_CONFIGURED;
    }
    if inputs.dynamic_resize_enabled {
        d0 |= FLAG_DYNAMIC_RESIZE_ENABLED | FLAG_CAN_TOGGLE_RES_LOCK;
    }
    if inputs.resolution_locked {
        d0 |= FLAG_RESOLUTION_LOCKED;
    }
    if inputs.clipboard_enabled {
        d0 |= FLAG_CLIPBOARD_ENABLED;
    }
    if inputs.host_audio_muted {
        d0 |= FLAG_HOST_AUDIO_MUTED;
    }
    if inputs.mouse_grabbed {
        d0 |= FLAG_MOUSE_GRABBED;
    }
    if inputs.fullscreen {
        d0 |= FLAG_FULLSCREEN;
    }

    let net = inputs.network_mode.min(3);
    let vm_pol = inputs.vm_policy.min(3);
    let gs_src = inputs.ghostscript_source.min(3);
    let eth = inputs.ethernet_adapter.min(3);
    // Encode integer mousegrabscale percent (25..=400, default 150) as percent / 5
    // (range 5..=80; 0 means unset/default) so every 25% step encodes losslessly in 8 bits.
    let scale5 = if inputs.mouse_grab_scale_pct == 0 {
        0
    } else {
        ((inputs.mouse_grab_scale_pct.clamp(25, 400) + 2) / 5).min(80)
    };
    let ram = inputs.ram_mib.min(2048);

    let d1 = net | (vm_pol << 2) | (gs_src << 4) | (eth << 6) | (scale5 << 8) | (ram << 16);
    let d2_extra = inputs.ram_allowed_mask & RAM_MASK_ALL;
    (d0, d1, d2_extra)
}

/// Derive `GuestStatusInputs` from a VM's profile, prefs map, live SDL3/audio flags,
/// and host printer/SheepSSL capabilities without ever copying host paths.
pub fn build_guest_status_inputs(
    profile: &crate::vm::VmProfile,
    prefs_map: &HashMap<String, String>,
    sheepssl_engine_ok: bool,
    sheepssl_automatic_on: bool,
    printer_engine_ok: bool,
    gs_source: &str,
    live_resolution_locked: bool,
    live_host_muted: bool,
    live_mouse_grabbed: bool,
    live_fullscreen: bool,
) -> GuestStatusInputs {
    let nonet = prefs_map
        .get("nonet")
        .map(|v| matches!(v.trim().to_ascii_lowercase().as_str(), "true" | "yes" | "1"))
        .unwrap_or(false);
    let ether = prefs_map.get("ether").map(|s| s.trim()).unwrap_or("");
    let network_mode = if nonet || ether.is_empty() {
        NET_OFF
    } else if ether == "slirp" {
        NET_SLIRP
    } else if ether == "vde" || ether.starts_with("vde:") {
        NET_VDE
    } else {
        NET_OTHER
    };

    let sheepssl_pref = prefs_map
        .get("sheepssl")
        .map(|s| s.trim().to_ascii_lowercase())
        .unwrap_or_else(|| "auto".to_string());
    let sheepssl_effective = network_mode == NET_SLIRP
        && sheepssl_engine_ok
        && match sheepssl_pref.as_str() {
            "off" | "false" | "0" | "no" => false,
            "on" | "true" | "1" | "yes" => true,
            _ => sheepssl_automatic_on,
        };

    let printer_effective = crate::printer::printer_effective(
        prefs_map.get("printer").map(|s| s.as_str()),
        network_mode == NET_SLIRP,
        printer_engine_ok,
    );

    let (ghostscript_available, ghostscript_source) = match gs_source {
        "managed" => (true, GS_SRC_MANAGED),
        "system" => (true, GS_SRC_SYSTEM),
        _ => (false, GS_SRC_NONE),
    };

    let primary_shared_folder = prefs_map
        .get("extfs")
        .map(|s| {
            let trimmed = s.trim();
            !trimmed.is_empty() && trimmed != "false"
        })
        .unwrap_or(false);
    let extra_shared_folder = prefs_map
        .get("extfs_root")
        .map(|s| !s.trim().is_empty())
        .unwrap_or(false);
    let shared_folder_configured = primary_shared_folder || extra_shared_folder;

    // Match pref-policy.ts: Default, Rage128, and SheepStation Display enable
    // Follow Window Size when `dynamic_resize` is true; R100 and invalid/conflicting
    // adapter records fail closed to disabled.
    let adapter_supports_dynamic_resize = crate::vm::resolve_graphics_adapter(profile)
        .map(|adapter| adapter.supports_dynamic_resize())
        .unwrap_or(false);
    let dynamic_resize_enabled = adapter_supports_dynamic_resize
        && prefs_map
            .get("dynamic_resize")
            .map(|v| matches!(v.trim().to_ascii_lowercase().as_str(), "true" | "yes" | "1"))
            .unwrap_or(false);

    let clipboard_enabled = !prefs_map
        .get("noclipboard")
        .map(|v| matches!(v.trim().to_ascii_lowercase().as_str(), "true" | "yes" | "1"))
        .unwrap_or(false);

    let vm_policy = match profile.guest_virtual_memory {
        None => VM_AUTO,
        Some(false) => VM_OFF,
        Some(true) => VM_ON,
    };

    let ethernet_adapter = match prefs_map
        .get("ethernet_adapter")
        .map(|s| s.trim())
        .unwrap_or("gmac")
    {
        "host-call" => ETH_HOST_CALL,
        "gmac" | "" => ETH_GMAC,
        _ => ETH_OTHER,
    };

    let mouse_grab_scale_pct = prefs_map
        .get("mousegrabscale")
        .and_then(|s| s.trim().parse::<u32>().ok())
        .filter(|v| (25..=400).contains(v))
        .unwrap_or(150);

    let ram_mib = prefs_map
        .get("ramsize")
        .and_then(|s| {
            crate::prefs::PrefsFile::parse(&format!("ramsize {}\n", s.trim())).get_int("ramsize")
        })
        .filter(|&bytes| bytes > 0)
        .map(|bytes| (bytes / (1024 * 1024)) as u32)
        .unwrap_or(profile.ram_mb)
        .min(2048);

    let ram_allowed_mask = compute_ram_allowed_mask(profile);

    GuestStatusInputs {
        network_mode,
        vm_policy,
        ghostscript_source,
        ethernet_adapter,
        mouse_grab_scale_pct,
        ram_mib,
        ram_allowed_mask,
        sheepssl_effective,
        printer_effective,
        ghostscript_available,
        printer_open_preview: profile.printer_open_preview.unwrap_or(false),
        shared_folder_configured,
        dynamic_resize_enabled,
        resolution_locked: live_resolution_locked,
        clipboard_enabled,
        host_audio_muted: live_host_muted,
        mouse_grabbed: live_mouse_grabbed,
        fullscreen: live_fullscreen,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn allowlists_accept_exact_sections_and_toggles_and_reject_everything_else() {
        let now = Instant::now();
        let mut gate = GuestFocusGate::default();
        gate.record_focus("vm-1", true, now);
        let all_caps = GuestToggleCapabilities {
            can_toggle_resolution_lock: true,
            can_toggle_open_preview: true,
            ram_allowed_mask: RAM_MASK_ALL,
        };

        for sec in ALLOWED_SETTINGS_SECTIONS {
            assert_eq!(
                validate_guest_action("vm-1", "open_section", sec, None, None, &gate, all_caps, now),
                Ok(ValidatedGuestAction::OpenSection(sec.to_string()))
            );
        }

        for bad in ["printer", "debug", "advanced", "compatibility", "../network", "", "NETWORK"] {
            assert_eq!(
                validate_guest_action("vm-1", "open_section", bad, None, None, &gate, all_caps, now),
                Err(GuestActionRejectReason::InvalidSection)
            );
        }

        for tog in ALLOWED_LIVE_TOGGLES {
            for val in [false, true] {
                assert_eq!(
                    validate_guest_action("vm-1", "set_toggle", tog, Some(val), None, &gate, all_caps, now),
                    Ok(ValidatedGuestAction::SetToggle {
                        key: tog.to_string(),
                        value: val
                    })
                );
            }
            assert_eq!(
                validate_guest_action("vm-1", "set_toggle", tog, None, None, &gate, all_caps, now),
                Err(GuestActionRejectReason::MissingToggleValue)
            );
        }

        // Disabled capabilities must reject resolution_lock, printer_open_preview, and disallowed RAM.
        let no_caps = GuestToggleCapabilities::default();
        assert_eq!(
            validate_guest_action("vm-1", "set_toggle", "resolution_lock", Some(true), None, &gate, no_caps, now),
            Err(GuestActionRejectReason::ToggleUnavailable)
        );
        assert_eq!(
            validate_guest_action("vm-1", "set_toggle", "printer_open_preview", Some(true), None, &gate, no_caps, now),
            Err(GuestActionRejectReason::ToggleUnavailable)
        );
        assert!(validate_guest_action("vm-1", "set_toggle", "audio_mute", Some(true), None, &gate, no_caps, now).is_ok());
        assert_eq!(
            validate_guest_action("vm-1", "set_ram_mb", "ramsize", None, Some("512"), &gate, no_caps, now),
            Err(GuestActionRejectReason::RamSizeUnavailable)
        );

        // VM rename validation
        assert_eq!(
            validate_guest_action("vm-1", "set_vm_name", "name", None, Some("  My OS 9 Mac  "), &gate, all_caps, now),
            Ok(ValidatedGuestAction::SetVmName { name: "My OS 9 Mac".to_string() })
        );
        for bad_name in ["", "   ", "Bad\nName", &"x".repeat(64)] {
            assert_eq!(
                validate_guest_action("vm-1", "set_vm_name", "name", None, Some(bad_name), &gate, all_caps, now),
                Err(GuestActionRejectReason::InvalidVmName)
            );
        }

        // RAM size validation
        for ram in [64u32, 128, 256, 512] {
            assert_eq!(
                validate_guest_action("vm-1", "set_ram_mb", "ramsize", None, Some(&ram.to_string()), &gate, all_caps, now),
                Ok(ValidatedGuestAction::SetRamMb { ram_mb: ram })
            );
        }
        for bad_ram in ["32", "192", "1024", "256M", ""] {
            assert_eq!(
                validate_guest_action("vm-1", "set_ram_mb", "ramsize", None, Some(bad_ram), &gate, all_caps, now),
                Err(GuestActionRejectReason::InvalidRamSize)
            );
        }

        for bad_tog in ["noclipboard", "mousegrabscale", "dynamic_resize", "printer", ""] {
            assert_eq!(
                validate_guest_action("vm-1", "set_toggle", bad_tog, Some(true), None, &gate, all_caps, now),
                Err(GuestActionRejectReason::InvalidToggle)
            );
        }

        assert_eq!(
            validate_guest_action("vm-1", "menu_action", "mac.forcestop", None, None, &gate, all_caps, now),
            Err(GuestActionRejectReason::InvalidKind)
        );
    }

    #[test]
    fn unfocused_or_background_vm_cannot_steal_focus_or_toggle_preview() {
        let t0 = Instant::now();
        let mut gate = GuestFocusGate::default();
        let all_caps = GuestToggleCapabilities {
            can_toggle_resolution_lock: true,
            can_toggle_open_preview: true,
            ram_allowed_mask: RAM_MASK_ALL,
        };

        // Unknown / never-focused VM is denied.
        assert_eq!(
            validate_guest_action("vm-bg", "open_section", "network", None, None, &gate, all_caps, t0),
            Err(GuestActionRejectReason::UnfocusedVm)
        );

        // Focused VM is admitted; background VM remains denied (open, toggle, rename, ram).
        gate.record_focus("vm-fg", true, t0);
        assert!(validate_guest_action("vm-fg", "open_section", "network", None, None, &gate, all_caps, t0).is_ok());
        assert_eq!(
            validate_guest_action("vm-bg", "open_section", "network", None, None, &gate, all_caps, t0),
            Err(GuestActionRejectReason::UnfocusedVm)
        );
        assert_eq!(
            validate_guest_action("vm-bg", "set_toggle", "printer_open_preview", Some(true), None, &gate, all_caps, t0),
            Err(GuestActionRejectReason::UnfocusedVm)
        );
        assert_eq!(
            validate_guest_action("vm-bg", "set_vm_name", "name", None, Some("Bg Mac"), &gate, all_caps, t0),
            Err(GuestActionRejectReason::UnfocusedVm)
        );
        assert_eq!(
            validate_guest_action("vm-bg", "set_ram_mb", "ramsize", None, Some("512"), &gate, all_caps, t0),
            Err(GuestActionRejectReason::UnfocusedVm)
        );

        // Within 500 ms grace window after losing focus, still allowed; at 501 ms, denied.
        gate.record_focus("vm-fg", false, t0);
        assert!(validate_guest_action(
            "vm-fg",
            "open_section",
            "network",
            None,
            None,
            &gate,
            all_caps,
            t0 + Duration::from_millis(500)
        )
        .is_ok());
        assert_eq!(
            validate_guest_action(
                "vm-fg",
                "open_section",
                "network",
                None,
                None,
                &gate,
                all_caps,
                t0 + Duration::from_millis(501)
            ),
            Err(GuestActionRejectReason::UnfocusedVm)
        );

        // Switching focus to vm-2 immediately revokes vm-fg's grace window (no 500 ms overlap).
        gate.record_focus("vm-fg", true, t0 + Duration::from_secs(1));
        gate.record_focus("vm-fg", false, t0 + Duration::from_secs(1));
        gate.record_focus("vm-2", true, t0 + Duration::from_millis(1050));
        assert_eq!(
            validate_guest_action(
                "vm-fg",
                "open_section",
                "network",
                None,
                None,
                &gate,
                all_caps,
                t0 + Duration::from_millis(1060)
            ),
            Err(GuestActionRejectReason::UnfocusedVm)
        );
        assert!(validate_guest_action(
            "vm-2",
            "open_section",
            "network",
            None,
            None,
            &gate,
            all_caps,
            t0 + Duration::from_millis(1060)
        )
        .is_ok());
    }

    #[test]
    fn pack_guest_status_encodes_exact_bitfields_and_clamps_bounds() {
        let inputs = GuestStatusInputs {
            network_mode: NET_SLIRP,
            vm_policy: VM_ON,
            ghostscript_source: GS_SRC_MANAGED,
            ethernet_adapter: ETH_HOST_CALL,
            mouse_grab_scale_pct: 999, // clamped to 400% -> 80
            ram_mib: 8192,             // clamped to 2048
            ram_allowed_mask: RAM_BIT_128 | RAM_BIT_256 | RAM_BIT_512,
            sheepssl_effective: true,
            printer_effective: true,
            ghostscript_available: true,
            printer_open_preview: true,
            shared_folder_configured: true,
            dynamic_resize_enabled: true,
            resolution_locked: true,
            clipboard_enabled: true,
            host_audio_muted: true,
            mouse_grabbed: true,
            fullscreen: true,
        };
        let (d0, d1, d2_extra) = pack_guest_status(&inputs);
        assert_eq!(d0 & 0xffff_0000, GS_HEADER);
        assert_eq!(d0 & 0x0000_ffff, 0x0000_ffff);
        assert_eq!(d1 & 0x3, NET_SLIRP);
        assert_eq!((d1 >> 2) & 0x3, VM_ON);
        assert_eq!((d1 >> 4) & 0x3, GS_SRC_MANAGED);
        assert_eq!((d1 >> 6) & 0x3, ETH_HOST_CALL);
        assert_eq!((d1 >> 8) & 0xff, 80);
        assert_eq!((d1 >> 16) & 0xffff, 2048);
        assert_eq!(d2_extra, RAM_BIT_128 | RAM_BIT_256 | RAM_BIT_512);

        // Verify typical 150% default encodes to 30 (30 * 5 = 150%).
        let pct150 = GuestStatusInputs {
            mouse_grab_scale_pct: 150,
            ..Default::default()
        };
        let (_, d1_150, _) = pack_guest_status(&pct150);
        assert_eq!((d1_150 >> 8) & 0xff, 30);

        // When printer & dynamic resize are off, their can-toggle capability bits stay 0.
        let off = GuestStatusInputs {
            network_mode: NET_VDE,
            ..Default::default()
        };
        let (d0_off, d1_off, d2_off) = pack_guest_status(&off);
        assert_eq!(d0_off & FLAG_CAN_TOGGLE_RES_LOCK, 0);
        assert_eq!(d0_off & FLAG_CAN_TOGGLE_OPEN_PREVIEW, 0);
        assert_ne!(d0_off & FLAG_CAN_TOGGLE_AUDIO_MUTED, 0);
        assert_ne!(d0_off & FLAG_CAN_OPEN_HOST_SETTINGS, 0);
        assert_eq!(d1_off & 0x3, NET_VDE);
        assert_eq!(d2_off, 0);
    }

    #[test]
    fn build_guest_status_inputs_enables_dynamic_resize_for_sheepstation_and_blocks_r100_or_conflict() {
        let mut prefs_map = std::collections::HashMap::new();
        prefs_map.insert("dynamic_resize".to_string(), "true".to_string());

        let base_profile = |extra: serde_json::Value| -> crate::vm::VmProfile {
            let mut v = serde_json::json!({
                "id": "gs.sheepvm",
                "name": "Guest Settings Mac",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [],
                "cd_path": "",
                "screen": "win/1024/768",
                "machine_target": "newworld",
                "ati_graphics": false,
                "r100_graphics": false,
                "graphics_policy_version": 1,
            });
            for (k, val) in extra.as_object().unwrap() {
                v[k] = val.clone();
            }
            serde_json::from_value(v).unwrap()
        };

        let sheepstation = base_profile(serde_json::json!({
            "graphics_adapter": "sheepstation",
        }));
        let ss_inputs = build_guest_status_inputs(
            &sheepstation,
            &prefs_map,
            true,
            true,
            true,
            "none",
            false,
            false,
            false,
            false,
        );
        assert!(ss_inputs.dynamic_resize_enabled);

        let r100 = base_profile(serde_json::json!({
            "r100_graphics": true,
        }));
        let r100_inputs = build_guest_status_inputs(
            &r100,
            &prefs_map,
            true,
            true,
            true,
            "none",
            false,
            false,
            false,
            false,
        );
        assert!(!r100_inputs.dynamic_resize_enabled);

        let conflicting = base_profile(serde_json::json!({
            "ati_graphics": true,
            "graphics_adapter": "sheepstation",
        }));
        let conflict_inputs = build_guest_status_inputs(
            &conflicting,
            &prefs_map,
            true,
            true,
            true,
            "none",
            false,
            false,
            false,
            false,
        );
        assert!(!conflict_inputs.dynamic_resize_enabled);
    }
}
