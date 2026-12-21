use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::ffi::CString;
use std::fs;
use std::fs::OpenOptions;
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::path::Path;
use std::path::PathBuf;
use std::sync::Mutex;

pub const NEWWORLD_STORAGE_NATIVE_SEPARATE_V1: &str = "native-separate-v1";
pub const NEWWORLD_STORAGE_LEGACY_COMBINED_V1: &str = "legacy-combined-v1";
pub const NEWWORLD_BOOT_INSTALLER: &str = "installer";
pub const NEWWORLD_BOOT_TARGET_PENDING: &str = "target-pending";
pub const NEWWORLD_BOOT_TARGET_FAILED: &str = "target-failed";
pub const NEWWORLD_BOOT_INSTALLED: &str = "installed";
/// The fixed size of a new installation target.
///
/// MEASURED 2026-08-17 (#1007 item 1), because this number was asserted in two places with no
/// stated reason and the guess in the issue was that classic HFS's ~2 GB ceiling justified it.
/// It does not. On an installed 9.2.2 disk from this path:
///
///   partition   Apple_HFS, 4193071 blocks (2.00 GiB)
///   signature   'BD' with drEmbedSig 'H+'  -- an HFS WRAPPER around embedded HFS+
///   wrapper     65516 allocation blocks of 32 KB
///
/// So the volume is HFS+, which goes far beyond 2 GB; the wrapper's 32 KB block size is what
/// makes the wrapper itself 2 GiB, and a larger volume simply uses a larger wrapper block
/// (64 KB -> 4 GiB, 128 KB -> 8 GiB). Nor is the device the limit: dev_ata.cpp advertises
/// LBA28 (dev_ata.cpp:283, 0x0FFFFFFF sectors = 128 GiB), and APM block counts are 32-bit.
///
/// None of the three mechanisms anyone suspected caps this at 2 GiB, so it was raised and the
/// claim TESTED rather than argued. `make -C SheepShaver e2e-siliconsheep-install` at 4 GiB:
///
///   system.dsk        8388608 sectors (4.00 GiB), created and formatted by Drive Setup
///   installer         all 9 steps, copy phase 139.9s
///   target boot       booted ISO-free, installed role committed, [READY] desktop settled
///
/// The gate as a whole still reports FAIL, at a LATER step -- "packaged supervisor did not
/// report Restart relaunch" -- and a 2 GiB control run on the same build fails identically
/// (4194304 sectors, same step). So that failure is not caused by this size. Its cause is the
/// guest sitting in a modal `Mac OS Setup Assistant` that `quit_first_boot_assistant` did not
/// dismiss, so the SIGHUP restart is never acknowledged: zero "authentic guest RESET
/// acknowledged" lines in the boot log. Guest-UI automation, tracked separately.
///
/// 4 GiB rather than more because it is the next wrapper block size up (64 KB) and doubles what
/// a user has, and because a size that has completed an install is worth more than a larger one
/// that has not.
pub const NATIVE_SYSTEM_DISK_BYTES: u64 = 4 * 1024 * 1024 * 1024;
/// System disk sizes a Fresh Install may choose, in GiB (#2646 follow-up to #2640). The default
/// stays `NATIVE_SYSTEM_DISK_BYTES` (4 GiB). Every size here was pre-formatted, installed onto and
/// booted to the Finder headless (`/Users/Shared/macemu/dumps/disk-size-20261026/RESULT.md`).
/// The largest entry is the largest size TESTED, not a known Mac OS or emulator limit: the
/// emulated ATA device addresses 128 GiB (LBA28) and the "first 8 GB" startup rule belongs to
/// some real early NewWorld Macs' Open Firmware, which this emulator's boot path does not use.
/// Do not add a size without repeating that install-and-boot measurement for it.
pub const NATIVE_SYSTEM_DISK_GIB_CHOICES: &[u32] = &[2, 4, 8, 16, 32];
const GIB: u64 = 1024 * 1024 * 1024;
const NATIVE_SYSTEM_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;
const EXCHANGE_DISK_BYTES: u64 = 256 * 1024 * 1024;
const EXCHANGE_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;
const BACKUP_SAFETY_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;
const LARGE_BACKUP_BYTES: u64 = 20 * 1024 * 1024 * 1024;
const BACKUP_RETENTION_COUNT: usize = 5;
const STARTUP_SOUND_PREFIX: &str = "startup-sound-";
const DEFAULT_STARTUP_SOUND_FILE_NAME: &str = "startup-sound-newsheep-v1.wav";
const DEFAULT_STARTUP_SOUND_DISPLAY_NAME: &str = "SheepStation Startup Chime";
// This is generated entirely from the documented, standard-library-only synthesis source in
// SheepStation/tools/generate_default_startup_chime.py; it contains no Apple or third-party sample.
// include_bytes! makes a development build and a packaged build use the exact same reviewed bytes
// without adding a second runtime resource lookup whose failure would silently remove the default.
const DEFAULT_STARTUP_SOUND_BYTES: &[u8] =
    include_bytes!("../resources/newsheep-startup-chime.wav");
// 32 MiB is about three minutes of uncompressed 44.1 kHz stereo 16-bit audio: far beyond a boot
// chime, while still bounding what an accidental video/archive selection can copy into every VM
// duplicate. This is a library-safety limit, not a claim about an authentic chime's duration.
const MAX_STARTUP_SOUND_BYTES: u64 = 32 * 1024 * 1024;

fn install_default_startup_sound(vm_dir: &Path) -> Result<(String, String), String> {
    let destination = vm_dir.join(DEFAULT_STARTUP_SOUND_FILE_NAME);
    // The VM directory is private and unpublished until its manifest entry commits. create_new
    // turns an unexpected collision into a hard creation error instead of overwriting bytes that
    // could only have appeared through an interrupted or externally modified creation attempt.
    let mut output = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&destination)
        .map_err(|error| format!("Could not create the default startup chime: {}", error))?;
    output
        .write_all(DEFAULT_STARTUP_SOUND_BYTES)
        .and_then(|_| output.sync_all())
        .map_err(|error| format!("Could not install the default startup chime: {}", error))?;
    Ok((
        DEFAULT_STARTUP_SOUND_FILE_NAME.to_string(),
        DEFAULT_STARTUP_SOUND_DISPLAY_NAME.to_string(),
    ))
}
#[cfg(target_os = "macos")]
extern "C" {
    fn clonefile(
        src: *const std::os::raw::c_char,
        dst: *const std::os::raw::c_char,
        flags: u32,
    ) -> std::os::raw::c_int;
}

/// Exact container identity and the boot volume from which it was read.
/// Source size/mtime describe a snapshot, not a full-media content digest.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct MediaRom {
    pub path: String,
    pub family: String,
    pub asset: String,
    pub sha256: String,
    pub md5: String,
    pub source_path: String,
    pub source_size: u64,
    pub source_mtime_ns: u64,
    pub filesystem: String,
    pub catalog_path: String,
    /// Literal discovery provenance: one-based APM entry and outer source span.
    /// None on historical records/manual files means unrecorded, not inferred.
    /// This identifies extracted bytes; guest boot selection needs its own witness.
    #[serde(default)]
    pub partition_index: Option<u32>,
    #[serde(default)]
    pub partition_offset_bytes: Option<u64>,
    #[serde(default)]
    pub partition_size_bytes: Option<u64>,
}

fn is_false(value: &bool) -> bool { !*value }

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ConsoleTransport {
    /// Native SDL3 display window. Legacy saved profiles with `"console_transport": "novnc"`
    /// deserialize cleanly onto `Sdl3` now that noVNC and the Console WebView are retired.
    #[serde(alias = "novnc")]
    Sdl3,
}

impl ConsoleTransport {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Sdl3 => "sdl3",
        }
    }

    pub fn parse_env_value(raw: Option<&str>) -> Option<Self> {
        let trimmed = raw?.trim();
        if trimmed.eq_ignore_ascii_case("sdl3") || trimmed.eq_ignore_ascii_case("novnc") {
            Some(Self::Sdl3)
        } else {
            None
        }
    }

    pub fn resolve(env_raw: Option<&str>, profile: Option<ConsoleTransport>) -> Self {
        Self::parse_env_value(env_raw)
            .or(profile)
            .unwrap_or(Self::Sdl3)
    }
}

pub fn effective_console_transport(profile: &VmProfile) -> ConsoleTransport {
    let env_raw = std::env::var("NS_CONSOLE_TRANSPORT").ok();
    ConsoleTransport::resolve(env_raw.as_deref(), profile.console_transport)
}

pub const SAFE_MODE_SCREEN: &str = "win/640/480";
pub const NATIVE_DISPLAY_BAR0_BYTES: u64 = 16 * 1024 * 1024;
pub const ATI_RAGE128_VRAM_BYTES: u64 = 32 * 1024 * 1024;

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum GraphicsAdapter {
    Default,
    Rage128,
    R100,
    Sheepstation,
}

impl GraphicsAdapter {
    pub const ID_DEFAULT: &'static str = "default";
    pub const ID_RAGE128: &'static str = "rage128";
    pub const ID_R100: &'static str = "r100";
    pub const ID_SHEEPSTATION: &'static str = "sheepstation";

    pub fn as_str(self) -> &'static str {
        match self {
            Self::Default => Self::ID_DEFAULT,
            Self::Rage128 => Self::ID_RAGE128,
            Self::R100 => Self::ID_R100,
            Self::Sheepstation => Self::ID_SHEEPSTATION,
        }
    }

    pub fn parse(value: &str) -> Result<Self, String> {
        match value {
            Self::ID_DEFAULT => Ok(Self::Default),
            Self::ID_RAGE128 => Ok(Self::Rage128),
            Self::ID_R100 => Ok(Self::R100),
            Self::ID_SHEEPSTATION => Ok(Self::Sheepstation),
            _ => Err(
                "Graphics adapter must be 'default', 'rage128', 'r100', or 'sheepstation'."
                    .to_string(),
            ),
        }
    }

    pub fn requires_newworld(self) -> bool {
        matches!(self, Self::Rage128 | Self::R100 | Self::Sheepstation)
    }

    pub fn manages_startup_screen(self) -> bool {
        matches!(self, Self::Default | Self::Sheepstation)
    }

    pub fn supports_dynamic_resize(self) -> bool {
        !matches!(self, Self::R100)
    }

    pub fn safe_mode_screen(self) -> &'static str {
        SAFE_MODE_SCREEN
    }

    /// Write downgrade-compatible legacy booleans and explicit identifier together.
    ///
    /// When SheepStation Display is active, both legacy ATI bits are written false with
    /// `graphics_policy_version = 1` and `graphics_adapter = Some("sheepstation")`, so an
    /// older reader sees Standard Display rather than booting an experimental ATI card.
    /// Returning to Standard, Rage 128, or R100 clears `graphics_adapter` so an older
    /// reader rewriting legacy booleans cannot leave a conflicting stale identifier behind.
    pub fn apply_to_profile(self, profile: &mut VmProfile) {
        let (ati, r100, explicit) = match self {
            Self::Default => (false, false, None),
            Self::Rage128 => (true, false, None),
            Self::R100 => (false, true, None),
            Self::Sheepstation => (false, false, Some(Self::ID_SHEEPSTATION.to_string())),
        };
        profile.ati_graphics = ati;
        profile.r100_graphics = r100;
        profile.graphics_policy_version = 1;
        profile.graphics_adapter = explicit;
    }
}

/// Resolve the active graphics adapter from `profile`, rejecting unknown identifiers or
/// conflicting combinations (for example when an older build toggled `ati_graphics` while
/// preserving an unknown `graphics_adapter` raw field).
///
/// Never infers `GraphicsAdapter::Sheepstation` from `ati_graphics == false && r100_graphics == false`,
/// from an unset `graphics_choice_remembered`, or from a `graphics_policy_version` 0-to-1 migration.
pub fn resolve_graphics_adapter(profile: &VmProfile) -> Result<GraphicsAdapter, String> {
    if profile.ati_graphics && profile.r100_graphics {
        return Err(
            "This Mac's saved graphics settings enable both ATI Rage 128 Pro and Radeon R100. \
             Choose one adapter in Mac Settings -> Display to repair this Mac."
                .to_string(),
        );
    }
    match profile.graphics_adapter.as_deref() {
        None => {
            if profile.machine_target != "newworld"
                && (profile.ati_graphics || profile.r100_graphics)
            {
                return Err(
                    "This Old World Mac has conflicting ATI graphics flags. \
                     Choose Standard Display in Mac Settings -> Display to repair this Mac."
                        .to_string(),
                );
            }
            if profile.machine_target == "newworld" && profile.graphics_policy_version < 1 {
                return Ok(if profile.r100_graphics {
                    GraphicsAdapter::R100
                } else {
                    GraphicsAdapter::Rage128
                });
            }
            if profile.r100_graphics {
                Ok(GraphicsAdapter::R100)
            } else if profile.ati_graphics {
                Ok(GraphicsAdapter::Rage128)
            } else {
                Ok(GraphicsAdapter::Default)
            }
        }
        Some(raw) => {
            let explicit = GraphicsAdapter::parse(raw).map_err(|_| {
                format!(
                    "This Mac has an unrecognized graphics adapter ('{raw}'). \
                     Choose ATI Rage 128 Pro or Standard Display in Mac Settings -> Display to repair this Mac."
                )
            })?;
            if profile.machine_target != "newworld" && explicit.requires_newworld() {
                return Err(format!(
                    "This Old World Mac has an incompatible graphics adapter ('{raw}'). \
                     Choose Standard Display in Mac Settings -> Display to repair this Mac."
                ));
            }
            let consistent = match explicit {
                GraphicsAdapter::Sheepstation => {
                    !profile.ati_graphics
                        && !profile.r100_graphics
                        && profile.graphics_policy_version >= 1
                }
                GraphicsAdapter::Default => {
                    !profile.ati_graphics
                        && !profile.r100_graphics
                        && (profile.machine_target != "newworld"
                            || profile.graphics_policy_version >= 1)
                }
                GraphicsAdapter::Rage128 => profile.ati_graphics && !profile.r100_graphics,
                GraphicsAdapter::R100 => !profile.ati_graphics && profile.r100_graphics,
            };
            if !consistent {
                return Err(format!(
                    "This Mac's saved graphics adapter settings conflict \
                     (adapter='{raw}', ati_graphics={}, r100_graphics={}, policy_version={}). \
                     Choose an adapter in Mac Settings -> Display to repair this Mac.",
                    profile.ati_graphics, profile.r100_graphics, profile.graphics_policy_version
                ));
            }
            Ok(explicit)
        }
    }
}

pub fn parse_screen_geometry(screen: &str) -> Result<(&'static str, u32, u32), String> {
    let parts: Vec<&str> = screen.trim().split('/').collect();
    if parts.len() != 3 {
        return Err(format!("Invalid screen geometry '{screen}'."));
    }
    let prefix = match parts[0] {
        "win" => "win",
        "dga" => "dga",
        _ => return Err(format!("Unsupported screen mode '{}' in '{screen}'.", parts[0])),
    };
    if parts[1].is_empty()
        || parts[2].is_empty()
        || !parts[1].bytes().all(|b| b.is_ascii_digit())
        || !parts[2].bytes().all(|b| b.is_ascii_digit())
    {
        return Err(format!("Invalid screen dimensions in '{screen}'."));
    }
    let width = parts[1]
        .parse::<u32>()
        .map_err(|_| format!("Invalid screen width in '{screen}'."))?;
    let height = parts[2]
        .parse::<u32>()
        .map_err(|_| format!("Invalid screen height in '{screen}'."))?;
    if !(320..=4095).contains(&width) || !(240..=3000).contains(&height) {
        return Err(format!(
            "Screen geometry {width}x{height} is outside classic QuickDraw bounds (320..=4095 x 240..=3000)."
        ));
    }
    // Classic QuickDraw 14-bit PixMap rowBytes limit (0x3ffc bytes at 32 bpp).
    if (width as u64) * 4 > 0x3ffc {
        return Err(format!(
            "Screen width {width} exceeds classic QuickDraw 14-bit rowBytes pitch."
        ));
    }
    Ok((prefix, width, height))
}

pub fn validate_screen_for_adapter(
    adapter: GraphicsAdapter,
    screen: &str,
) -> Result<String, String> {
    let (prefix, width, height) = parse_screen_geometry(screen)?;
    let bytes_32bpp = (width as u64) * 4 * (height as u64);
    match adapter {
        GraphicsAdapter::Default | GraphicsAdapter::Sheepstation => {
            if bytes_32bpp > NATIVE_DISPLAY_BAR0_BYTES {
                return Err(format!(
                    "Screen geometry {width}x{height} requires {bytes_32bpp} bytes at 32-bit colour, \
                     exceeding the 16 MiB native framebuffer aperture."
                ));
            }
        }
        GraphicsAdapter::Rage128 => {
            if bytes_32bpp > ATI_RAGE128_VRAM_BYTES {
                return Err(format!(
                    "Screen geometry {width}x{height} exceeds the 32 MiB Rage 128 framebuffer aperture."
                ));
            }
        }
        GraphicsAdapter::R100 => {
            if width != 640 || height != 480 {
                return Err(format!(
                    "Radeon R100 uses a fixed 640x480 geometry; '{screen}' is unavailable."
                ));
            }
        }
    }
    Ok(format!("{prefix}/{width}/{height}"))
}

pub fn resolve_screen_for_adapter_return(
    adapter: GraphicsAdapter,
    adapter_screens: &std::collections::BTreeMap<String, String>,
    fallback_screen: &str,
) -> String {
    if let Some(saved) = adapter_screens.get(adapter.as_str()) {
        return validate_screen_for_adapter(adapter, saved)
            .unwrap_or_else(|_| adapter.safe_mode_screen().to_string());
    }
    validate_screen_for_adapter(adapter, fallback_screen)
        .unwrap_or_else(|_| adapter.safe_mode_screen().to_string())
}

/// Update `adapter_screens` across an adapter switch, saving the outgoing adapter's confirmed
/// startup geometry (when valid) and returning the validated startup `screen` string to apply
/// for `incoming` (or `None` when `incoming` is an ATI driver that preserves Standard Display's
/// `screen` preference untouched).
pub fn transition_adapter_geometries(
    outgoing: Option<GraphicsAdapter>,
    incoming: GraphicsAdapter,
    current_screen: &str,
    adapter_screens: &mut std::collections::BTreeMap<String, String>,
) -> Option<String> {
    if let Some(out) = outgoing {
        if out.manages_startup_screen() {
            if let Ok(valid_out) = validate_screen_for_adapter(out, current_screen) {
                adapter_screens.insert(out.as_str().to_string(), valid_out);
            }
        }
    }
    if incoming.manages_startup_screen() {
        let resolved = resolve_screen_for_adapter_return(incoming, adapter_screens, current_screen);
        adapter_screens.insert(incoming.as_str().to_string(), resolved.clone());
        Some(resolved)
    } else {
        if let Some(saved) = adapter_screens.get(incoming.as_str()).cloned() {
            if validate_screen_for_adapter(incoming, &saved).is_err() {
                adapter_screens.insert(
                    incoming.as_str().to_string(),
                    incoming.safe_mode_screen().to_string(),
                );
            }
        }
        None
    }
}

pub fn record_confirmed_adapter_geometry(
    id: &str,
    width: u32,
    height: u32,
) -> Result<String, String> {
    let profile = get_profile(id)?;
    let adapter = resolve_graphics_adapter(&profile)?;
    let prefs_path = vm_dir_for(id).join("prefs");
    let existing_pf = if prefs_path.exists() {
        Some(crate::prefs::load_prefs(&prefs_path)?)
    } else {
        None
    };
    let active_screen = existing_pf
        .as_ref()
        .and_then(|pf| pf.get("screen"))
        .or_else(|| {
            profile
                .graphics_adapter_screens
                .get(adapter.as_str())
                .map(String::as_str)
        })
        .unwrap_or(&profile.screen);
    let prefix = parse_screen_geometry(active_screen)
        .map(|(p, _, _)| p)
        .unwrap_or("win");
    let candidate = format!("{prefix}/{width}/{height}");
    let validated = validate_screen_for_adapter(adapter, &candidate)?;
    let update_screen = adapter.manages_startup_screen();
    if update_screen {
        if let Some(mut pf) = existing_pf {
            if pf.get("screen") != Some(validated.as_str()) {
                pf.set("screen", &validated);
                crate::prefs::save_prefs(&prefs_path, &pf)?;
            }
        }
    }
    let key = adapter.as_str().to_string();
    let saved = validated.clone();
    update_metadata(id, move |mac| {
        mac.graphics_adapter_screens.insert(key, saved.clone());
        if update_screen {
            mac.screen = saved;
        }
    })?;
    Ok(validated)
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct VmProfile {
    pub id: String,
    pub name: String,
    pub rom_path: String,
    /// Explicit user selection. Absent/empty means discover the selected boot volume's ROM.
    /// A historical rom_path is generated selection metadata, not an override. Both paths
    /// resolve an exact supported asset contract and undergo runtime admission before boot.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rom_override: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub media_rom: Option<MediaRom>,
    pub ram_mb: u32,
    pub disk_paths: Vec<String>,
    pub cd_path: String,
    pub screen: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub shared_disk_warning: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub os_version: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub os_target: Option<String>,
    #[serde(default = "default_machine_target")]
    pub machine_target: String,
    // Keep this serialized key for existing manifests. Version-1 graphics policy makes exact
    // 1002:5046 / ATY,Rage128Ps the managed Mac OS 9.2.2 default; false is the explicit compatibility
    // framebuffer opt-out after that one-time migration.
    #[serde(default)]
    pub ati_graphics: bool,
    /// Explicit graphics adapter identifier for selections outside the two legacy ATI bits
    /// (currently `"sheepstation"`). Kept as `Option<String>` so a damaged or downgraded
    /// record refuses only that Mac's launch with a repair choice instead of failing library load.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub graphics_adapter: Option<String>,
    /// Only skips the fresh-start adapter question; it never suppresses resolution consent.
    /// Default false keeps older profiles asking without a manifest migration.
    #[serde(default, skip_serializing_if = "is_false")]
    pub graphics_choice_remembered: bool,
    // R100 needs a separate default-false bit so adding it cannot reinterpret the older Rage 128
    // preview choice or move an existing Default Mac onto experimental hardware.
    #[serde(default)]
    pub r100_graphics: bool,
    /// One-time product-default migration marker. Version 1 makes exact
    /// Rage128Ps the managed Mac OS 9.2.2 default; after migration the two adapter
    /// booleans again represent an explicit, stable user choice.
    #[serde(default)]
    pub graphics_policy_version: u8,
    /// Route guest OpenGL calls through the optional SheepRazor library on the startup disk.
    #[serde(default, skip_serializing_if = "is_false")]
    pub hosted_opengl: bool,
    /// Per-adapter last confirmed `screen` geometry (`"win/W/H"` or `"dga/W/H"`),
    /// validated on adapter return with safe-mode fallback if unavailable.
    #[serde(default, skip_serializing_if = "std::collections::BTreeMap::is_empty")]
    pub graphics_adapter_screens: std::collections::BTreeMap<String, String>,
    /// Per-Mac opt-in to start in Seamless windowing mode (macOS); default off.
    #[serde(default, skip_serializing_if = "is_false")]
    pub seamless: bool,
    /// Per-Mac opt-in for microphone capture (.AppleSoundInput) and preferred host device.
    #[serde(default, skip_serializing_if = "is_false")]
    pub microphone_enabled: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub microphone_device: Option<String>,
    /// Per-Mac opt-in for camera capture (follow-up vdig) and preferred host device.
    #[serde(default, skip_serializing_if = "is_false")]
    pub camera_enabled: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub camera_device: Option<String>,
    // None is Automatic: SheepShaver selects Metal only when a usable device exists and retains
    // its CPU oracle for every unsupported draw. "cpu" is the durable compatibility override.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub host_3d_backend: Option<String>,
    /// Per-Mac NewWorld KeyLargo ATA/ATAPI transfer mode (Settings -> Advanced -> Storage bus):
    /// None ("auto") defers to the emulator defaults; Some("dma") sets NS_M18_ATA_DISK_DMA=1
    /// and NS_M18_ATAPI_DMA=1; Some("cd-dma") sets disk PIO + CD DMA; Some("pio") forces PIO
    /// on both hard disk and optical drive.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub disk_transfer_mode: Option<String>,
    // None inherits the emulator's own default (on). Only an explicit Some(false) opt-out is
    // pushed into the launch env, so every existing VM config keeps working with no migration.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub auto_confirm_repair: Option<bool>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub printer_open_preview: Option<bool>,
    // #2503/#3451: the per-Mac Virtual Memory setting, NewWorld only, with three meanings
    // (applied at launch by apply_guest_vm_env in main.rs):
    // - None (absent) is Follow Mac OS, the default: no variable is written, so the emulator's
    //   scoped default applies (guest-controlled on exact v02.28 + Coherent at 128/256/512 MiB,
    //   hybrid elsewhere).
    // - Some(true) is On: NS_M18_GUEST_VM_OFF=0 (guest-controlled, explicit).
    // - Some(false) is Off: NS_M18_GUEST_VM_OFF=1 (hybrid, explicit opt-out).
    // Migration: before #3451 Off was stored as None and Some(false) was never written (#2510
    // onward wrote `allowed.then_some(true)`), so an absent field cannot distinguish "never set"
    // from "picked Off". Both now follow Mac OS, per the 2026-11-28 decision to honour the
    // guest by default; a guest whose Memory control panel has VM off still starts with it off.
    // No schema bump or manifest rewrite is needed.
    // It lives here rather than in the webview's per-Mac storage so it is copied with the rest
    // of the Mac's settings by duplicate_profile and cannot drift between windows.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub guest_virtual_memory: Option<bool>,
    /// #2871/#2851: the per-Mac "System architecture" (Settings → Advanced). `None` -- the state
    /// of every existing manifest -- is Coherent Memory, the default; `Some("newclassic")` is New
    /// Classic (experimental). Legacy saved `Some("routed")` manifests migrate on read to Coherent
    /// Memory (#2871 Phase C). Applied at launch by system_architecture.rs.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub system_architecture: Option<String>,
    /// Per-Mac Machine type (`auto`, `laptop`, `desktop`).
    /// `None` (saved before this setting) always stays `desktop` unless changed by the user;
    /// newly created NewWorld Macs default to `Some("auto")`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub machine_type: Option<String>,
    /// #2871: the APFS snapshot of the system disk taken before the latest New Classic session
    /// (`newclassic-snapshot.dsk` in the bundle; newclassic_snapshot.rs). `None` when there is
    /// none. Not copied by Duplicate and not a full-state restore field: it describes this
    /// bundle's file, not the Mac's configuration.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub newclassic_snapshot: Option<crate::newclassic_snapshot::NewClassicSnapshot>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub description: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub created_at: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub last_booted: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub last_modified: Option<String>,
    // Legacy installer + target on-ramp (#446/#457): these fields describe an explicit
    // `legacy-combined-v1` disk whose two HFS records share one ATA image. Current native-separate
    // profiles use the explicit installer_media/system_disk roles below instead.
    // `active_boot_partition` being Some(_) also switches the boot-command builder to a
    // PERSISTENT mode (direct NS_M18_ATA_IMAGE, no --media disposable copy) -- see
    // `build_newworld_boot_command` vs. the persistent variant in main.rs.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub installer_partition: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub installed_partition: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub active_boot_partition: Option<u32>,
    // #506: explicit two-device topology. These fields are absent on every legacy VM, so an
    // existing combined disk can never be silently reinterpreted as a standalone target.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub storage_topology: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub installer_media: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub system_disk: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub runtime_optical_media: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub exchange_disk: Option<String>,
    /// Identifies the one removable ATA attachment without changing its proven device-1 path.
    /// Missing means a pre-#956 managed Exchange Disk; imported images are explicit so the UI
    /// never offers host file grafting against arbitrary user media.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub exchange_disk_kind: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub exchange_disk_import: Option<SystemDiskImport>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub newworld_boot_role: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub newworld_boot_detail: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub system_disk_import: Option<SystemDiskImport>,
    /// How a Fresh Install's system disk was made (#2640): "preformatted" (built from the user's
    /// own 9.2.2 installer, so it needs no initializing) or "blank" (the fallback, which Mac OS
    /// does not prompt for: the user initializes it in Drive Setup).
    /// Absent on imported disks and on every Mac created before #2640; the UI treats absent like
    /// "blank" so those Macs keep the Initialize guidance they always had.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub system_disk_format: Option<String>,
    /// Logical size of the system disk SheepStation created for a Fresh Install, in bytes.
    /// Absent on imports and on Macs created before sizes were selectable (those are 4 GiB or
    /// smaller; the Console reads the image itself, so this is a record, not the source of truth).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub system_disk_bytes: Option<u64>,
    // Old manifests, imports and duplicates never inherit another Mac's runtime.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub unclassic: Option<crate::unclassic_mac::Installation>,
    /// Bundle-local file name for the built-in or user-supplied host-timed startup sound.
    ///
    /// This deliberately is not a SheepShaver preference: NewSheep direct-boots Mac OS ROM and
    /// cannot truthfully present launcher playback as audio generated by emulated boot hardware.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub startup_sound: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub startup_sound_name: Option<String>,
    /// Writable volumes presented through the HLE `.Disk` driver (#1012).
    ///
    /// These consume no ATA device and no CD tray, which is the whole point: a Work
    /// Disk and an inserted disc coexist (measured -- five volumes in one VCB queue).
    /// Absent on every VM created before this feature, and an empty vector serialises
    /// away, so no manifest migration exists or is needed.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub writable_volumes: Vec<WritableVolume>,
    /// Native NVRAM device bound to this Mac ("Remember PRAM settings", #2681).
    ///
    /// Technical: the 32-hex device id of the bundle's `nvram-state` creation journal. It is
    /// written only by an explicit new-device transition: `create_profile` (on by default
    /// for an eligible new Mac), `set_native_nvram(.., true)` on a Mac without one, or
    /// Duplicate (which gives the copy a FRESH device). A present, enabled value routes every
    /// launch through `nvram_ownership::admit_launch`'s typed handoff (NS_NVRAM_NATIVE_WIRE=1
    /// plus the inherited lock FD); absent keeps the legacy launch guard exactly. Kept as
    /// text, not a parsed DeviceId, so one damaged record refuses only that Mac's launch
    /// instead of the whole library load. Deliberately NOT a full-state restore field.
    /// Plain terms: the Mac keeps its PRAM in its own NVRAM like a real Mac.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub native_nvram_device: Option<String>,
    /// The user's explicit "Remember PRAM settings: Off" for a Mac that has a device.
    /// The device and its store are RETAINED (never deleted); launches skip the handoff and
    /// use the legacy PRAM file, and turning it back on reuses the same device. False is
    /// written as absence. Meaningless (and ignored) without `native_nvram_device`.
    /// Written as absence when false. Meaningless without `native_nvram_device`.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub native_nvram_disabled: bool,
    /// #3769: last Guest Tools disc and component versions inserted into this Mac, used to
    /// surface a non-intrusive update cue when a newer Guest Tools bundle ships.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub guest_tools_seen: Option<crate::guest_tools::SeenGuestTools>,
    /// Guest-reported Guest Tools installation state from the in-guest handshake,
    /// distinct from `guest_tools_seen` (which only records disc insertion).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub guest_tools_installed: Option<crate::guest_tools::InstalledGuestTools>,
    /// User chose "Don't ask again for this Mac" on the first-run Guest Tools setup prompt.
    /// Written as absence when false so older manifests remain untouched.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub guest_tools_prompt_dismissed: bool,
    /// #3814/#3815: per-profile console transport field kept for manifest compatibility;
    /// legacy `"novnc"` values deserialize onto `ConsoleTransport::Sdl3`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub console_transport: Option<ConsoleTransport>,
}

impl VmProfile {
    /// A plain NewWorld VM points at protected source media and receives a disposable runtime
    /// copy on each launch. Native role metadata or legacy partition-role metadata instead marks
    /// VM-owned writable storage. Keep this distinction in one place: treating either persistent
    /// topology as replaceable source media can orphan the user's installed system.
    pub fn has_persistent_newworld_disk(&self) -> bool {
        self.machine_target == "newworld"
            && (self.is_native_separate_newworld()
                || self.installer_partition.is_some()
                || self.installed_partition.is_some()
                || self.active_boot_partition.is_some())
    }

    pub fn is_native_separate_newworld(&self) -> bool {
        self.machine_target == "newworld"
            && self.storage_topology.as_deref() == Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1)
    }

    pub fn boots_native_newworld_installer(&self) -> bool {
        self.is_native_separate_newworld()
            && matches!(self.newworld_boot_role.as_deref(), None | Some(NEWWORLD_BOOT_INSTALLER))
    }

    /// The durable installed-state contract shared by native-separate and legacy-combined Macs.
    /// Native storage records a verified role; combined storage records the exact active and
    /// installed partition on the unchanged device-0 image.
    pub fn is_installed_newworld(&self) -> bool {
        if self.machine_target != "newworld" {
            return false;
        }
        if self.is_native_separate_newworld() {
            return self.newworld_boot_role.as_deref() == Some(NEWWORLD_BOOT_INSTALLED);
        }
        self.installed_partition.is_some()
            && self.active_boot_partition == self.installed_partition
    }

    /// Why this Mac cannot use the NewWorld shared ATA device-1 slot at all.
    ///
    /// Single source of truth for a condition that used to be restated ad hoc at every call
    /// site (#920) with a message that was actively misleading for a combined-disk Mac:
    /// #1065 provisions device 1 for both NewWorld storage topologies without changing the
    /// combined disk's device-0 identity. Old World Macs still use their different CD driver.
    pub fn optical_device_topology_reason(&self) -> Option<String> {
        if self.machine_target != "newworld" {
            return Some(
                "This Mac's CD drive is set up in its settings rather than swapped while it \
                 runs. Open Disks & CDs to choose a disc image. (Old World Macs reach CD-ROM \
                 media through their own driver path, not the runtime optical device.)"
                    .to_string(),
            );
        }
        None
    }

    /// Writable ATA device-1 media remains native-separate-only. #1065 adds the packet optical
    /// model to combined launches; it does not reinterpret that compatibility image as the
    /// separate-storage topology or broaden #1009's writable slot ownership.
    pub fn removable_device_topology_reason(&self) -> Option<String> {
        if let Some(reason) = self.optical_device_topology_reason() {
            return Some(reason);
        }
        if !self.is_native_separate_newworld() {
            return Some(
                "Removable disk images require a Mac installed with separate storage."
                    .to_string(),
            );
        }
        None
    }
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CreateVmRequest {
    pub name: String,
    pub rom_path: String,
    pub ram_mb: u32,
    pub os_target: String,
    pub machine_target: String,
    // Explicit NewWorld override; empty selects the boot volume's ROM. Kept separate from
    // generated rom_path so an old global/cache path cannot silently become an override.
    #[serde(default)]
    pub rom_override: String,
    // Filled by backend discovery; client metadata cannot authorize a ROM.
    #[serde(skip_deserializing, default)]
    pub media_rom: Option<MediaRom>,
    pub disk_mode: String,
    pub disk_size_gb: f64,
    pub disk_path: String,
    pub cd_path: String,
    pub screen: String,
    // NewWorld persistent-target intent. "none" keeps disk_path as a protected source image.
    // "create"/"existing" use native separate storage by default; only the explicit
    // `legacy-combined-v1` topology grafts the target onto disk_path.
    #[serde(default)]
    pub target_disk_mode: String,
    #[serde(default)]
    pub target_disk_size_gb: f64,
    #[serde(default)]
    pub target_disk_path: String,
    // Empty/default selects native separate storage for a NewWorld create/import request.
    // `legacy-combined-v1` remains available only as an explicit compatibility request.
    // Existing manifests do not pass through this request type and are never reinterpreted.
    #[serde(default)]
    pub storage_topology: String,
    #[serde(default)]
    pub confirmed_full_copy: bool,
    /// Fresh Install system disk size in GiB; absent means the 4 GiB default. Only
    /// `NATIVE_SYSTEM_DISK_GIB_CHOICES` are accepted. Ignored for imports and legacy topologies.
    #[serde(default)]
    pub system_disk_gib: Option<u32>,
    // The Setup Assistant selects this only after probing its offline kit.
    #[serde(default)]
    pub install_unclassic: bool,
    /// "Remember PRAM settings" for this NEW Mac (#2681). None (absent) means the product
    /// default: on when the Mac is eligible, off otherwise. Some(true) requires eligibility
    /// and refuses with the reason; Some(false) is an explicit opt-out.
    #[serde(default)]
    pub native_nvram: Option<bool>,
    /// SheepSSL choice for this NEW Mac (#3757): `auto`, `on` or `off`. Absent means Automatic.
    /// For app-launched e2e lanes that must pin it; the New Mac assistant does not send it.
    #[serde(default)]
    pub sheepssl: Option<String>,
    /// Optional Machine type (`auto`, `laptop`, `desktop`) for a NEW Mac; absent defaults to
    /// `auto` on NewWorld and `None` (desktop) on OldWorld.
    #[serde(default)]
    pub machine_type: Option<String>,
}

fn default_machine_target() -> String {
    "oldworld".to_string()
}

/// Resolve the storage contract before preflight or profile creation. NewWorld requests that
/// create/import a persistent target default to one user volume per virtual disk. The historical
/// installer+target image remains opt-in; an absent topology on an old manifest is handled by its
/// saved partition-role fields and never reaches this function.
pub fn resolved_newworld_storage_topology(
    req: &CreateVmRequest,
) -> Result<Option<&'static str>, String> {
    if req.machine_target != "newworld" {
        return Ok(None);
    }
    let has_target = req.target_disk_mode == "create" || req.target_disk_mode == "existing";
    match req.storage_topology.as_str() {
        "" if has_target => Ok(Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1)),
        "" => Ok(None),
        NEWWORLD_STORAGE_NATIVE_SEPARATE_V1 if has_target => {
            Ok(Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1))
        }
        NEWWORLD_STORAGE_LEGACY_COMBINED_V1 if has_target => {
            Ok(Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1))
        }
        NEWWORLD_STORAGE_NATIVE_SEPARATE_V1 | NEWWORLD_STORAGE_LEGACY_COMBINED_V1 => Err(
            "A persistent NewWorld storage topology requires targetDiskMode 'create' or 'existing'."
                .to_string(),
        ),
        other => Err(format!(
            "Unsupported NewWorld storage topology '{}'. Use '{}' or '{}' only for an explicit persistent target.",
            other, NEWWORLD_STORAGE_NATIVE_SEPARATE_V1, NEWWORLD_STORAGE_LEGACY_COMBINED_V1
        )),
    }
}

#[derive(Debug, Serialize)]
pub struct RomInfo {
    pub valid: bool,
    pub name: String,
    pub sha256: String,
    pub status: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DiskBackup {
    pub id: String,
    pub vm_id: String,
    pub vm_name: String,
    pub created_at: String,
    pub disk_file: String,
    pub logical_bytes: u64,
    pub allocated_bytes: u64,
    pub sha256: String,
    pub copy_method: String,
    #[serde(default = "default_backup_reason")]
    pub reason: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cleanup_warning: Option<String>,
    pub storage_topology: Option<String>,
    pub installer_partition: Option<u32>,
    pub installed_partition: Option<u32>,
    pub active_boot_partition: Option<u32>,
    pub newworld_boot_role: Option<String>,
    #[serde(default, skip_serializing_if = "is_false")]
    pub hosted_opengl: bool,
}

fn default_backup_reason() -> String {
    "manual".to_string()
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct BackupPlan {
    pub disk_name: String,
    pub logical_bytes: u64,
    pub allocated_bytes: u64,
    pub available_bytes: u64,
    pub worst_case_additional_bytes: u64,
    pub safety_headroom_bytes: u64,
    pub requires_large_confirmation: bool,
    pub can_complete_safely: bool,
    pub retention_count: usize,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SystemDiskImport {
    pub source_path: String,
    pub source_sha256: String,
    pub logical_bytes: u64,
    pub allocated_bytes: u64,
    pub copy_method: String,
    pub volume: String,
    pub imported_at: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ImportPlan {
    pub disk_name: String,
    pub volume: String,
    pub logical_bytes: u64,
    pub allocated_bytes: u64,
    pub available_bytes: u64,
    pub worst_case_additional_bytes: u64,
    pub safety_headroom_bytes: u64,
    pub requires_large_confirmation: bool,
    pub can_complete_safely: bool,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExchangeDiskPlan {
    pub logical_bytes: u64,
    pub available_bytes: u64,
    pub safety_headroom_bytes: u64,
    pub can_complete_safely: bool,
    pub disk_name: String,
    pub volume: String,
}

pub const REMOVABLE_KIND_EXCHANGE: &str = "managed-exchange";
pub const REMOVABLE_KIND_IMPORTED: &str = "imported-image";

// --------------------------------------------------------------------- writable volumes (#1012)

/// The one persistent writable volume per Mac. What the Exchange Disk wants to be
/// but cannot, because the Exchange Disk owns ATA device 1 and so blocks the CD tray.
pub const WRITABLE_VOLUME_WORK_DISK: &str = "work-disk";
/// A Software Library title, materialised as a writable working copy beside the VM.
pub const WRITABLE_VOLUME_LIBRARY: &str = "library";
/// A user-chosen local disk image, materialised as a writable working copy beside the VM.
pub const WRITABLE_VOLUME_LOCAL: &str = "local";

/// Work Disk sizes the UI offers. The floor is what an HFS volume with a Desktop
/// database is worth having at all.
///
/// The ceiling remains a USABILITY bound. Product media is now non-journaled HFS+, so
/// the former HFS Standard allocation-block ceiling does not apply; larger product sizes
/// have not yet received the same guest persistence coverage as the offered range.
///
/// Two things do NOT scale with this number and must not be assumed to: a single FORK
/// is limited to 2 GiB by `MAX_HOST_COPY_BYTES` (32-bit `ioLgEOF`, and signed in much
/// of classic Mac OS), and what the Finder DISPLAYS for free space above 4 GiB is the
/// guest's own `drFreeBks * drAlBlkSiz` arithmetic and is unverified.
pub const WORK_DISK_MIN_MB: u64 = 32;
pub const WORK_DISK_MAX_MB: u64 = 8000;
pub const WORK_DISK_DEFAULT_MB: u64 = 250;
const WRITABLE_VOLUME_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;

/// One writable volume this Mac owns, as the manifest records it.
///
/// The identity of a volume across every RPC verb is its HOST PATH -- never its
/// refnum (measured -96 on one profile and -95 on another) and never its guest drive
/// number, which Mac OS assigns and reuses.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct WritableVolume {
    pub path: String,
    /// `work-disk` or `library`.
    pub kind: String,
    /// What the user sees. For a Library title this is the title, not the cache key.
    pub label: String,
    #[serde(default)]
    pub read_only: bool,
    /// Present it as soon as Mac OS can take it. False while the volume is handed
    /// over to the host: a disk is on one machine or the other, never both.
    #[serde(default = "default_true")]
    pub attach_at_start: bool,
    /// Host folder currently holding this volume's contents, when handed over.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub handover_dir: Option<String>,
    /// Host changes retained after a refused put-back was safely re-presented unchanged.
    /// This is not an ownership marker: the disk is back on the Mac, and a retry must
    /// open a fresh coherence window before applying this folder.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub retained_handover_dir: Option<String>,
    /// Exact image identity at the instant the retained folder stopped owning the disk.
    /// Retry checks this after excluding the guest and before its first HFS mutation.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub retained_baseline_sha256: Option<String>,
    /// A native detach failed, so the host may still own the device. Never attach
    /// this image automatically; simultaneous writers are worse than a stranded disk.
    #[serde(default)]
    pub host_ownership_uncertain: bool,
    /// For a Library volume: the content-addressed cache file this working copy was
    /// made from, and that file's digest at the moment it was copied. Recorded so a
    /// mutated cache can be noticed rather than assumed impossible.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source_path: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source_sha256: Option<String>,
    #[serde(default)]
    pub bytes: u64,
    /// Ephemeral session-only disk: excluded from full-state backups, disallowed from host
    /// handover, and pruned when this Mac stops or before its next launch.
    #[serde(default, skip_serializing_if = "is_false")]
    pub session_only: bool,
}

fn default_true() -> bool {
    true
}

impl WritableVolume {
    pub fn is_handed_over(&self) -> bool {
        self.handover_dir.is_some()
    }

    pub fn has_retained_recovery(&self) -> bool {
        self.retained_handover_dir.is_some()
    }
}

/// Why this Mac cannot have writable volumes, or `None` when it can.
///
/// Unlike the Exchange Disk and the optical drive, this path needs no ATA device and
/// no free slot -- it is the HLE `.Disk` driver, installed at the Process Manager idle
/// seam. What it does need is a NewWorld Mac running a system of its own: everything
/// in #1011 and #1012 was measured on NewWorld, and nothing was measured on Old World,
/// whose Device Manager this driver would reach through a different path entirely.
pub fn writable_volumes_reason(profile: &VmProfile) -> Option<String> {
    if profile.machine_target != "newworld" {
        return Some(
            "Work Disks and writable Library titles need a New World Mac. Use Configure > \
             Disks & CDs for this Mac's storage instead."
                .to_string(),
        );
    }
    if profile.is_native_separate_newworld()
        && profile.newworld_boot_role.as_deref() != Some(NEWWORLD_BOOT_INSTALLED)
    {
        return Some("Finish installing Mac OS on this Mac before adding a Work Disk.".to_string());
    }
    if !profile.has_persistent_newworld_disk() {
        return Some(
            "This Mac boots from read-only source media and keeps nothing between starts, so a \
             Work Disk would have nothing to belong to. Install Mac OS onto a disk of its own \
             first."
                .to_string(),
        );
    }
    None
}

/// Folder name for a hand-over. Derived from the record's own image filename, so two
/// volumes can be handed over at once without colliding and the folder is recognisable.
pub fn handover_folder_name(record: &WritableVolume) -> String {
    let stem = Path::new(&record.path)
        .file_stem()
        .map(|value| value.to_string_lossy().into_owned())
        .unwrap_or_else(|| "disk".to_string());
    format!("{} ({})", volume_file_stem(&record.label), stem)
}

fn writable_volumes_dir(id: &str) -> PathBuf {
    vm_dir_for(id).join("volumes")
}

/// A filename-safe, collision-free stem for a user-supplied label.
fn volume_file_stem(label: &str) -> String {
    let mut stem: String = label
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '-' })
        .collect();
    while stem.contains("--") {
        stem = stem.replace("--", "-");
    }
    let stem = stem.trim_matches('-').to_lowercase();
    if stem.is_empty() {
        "volume".to_string()
    } else {
        stem.chars().take(48).collect()
    }
}

/// Keep the existing guest-facing 27-character volume-label policy. The native creator
/// writes the checked label exactly rather than silently truncating it.
pub fn validate_work_disk_name(name: &str) -> Result<String, String> {
    let trimmed = name.trim();
    if trimmed.is_empty() {
        return Err("Give this disk a name.".to_string());
    }
    if trimmed.chars().count() > 27 {
        return Err("Mac OS disk names are at most 27 characters.".to_string());
    }
    if trimmed.contains(':') {
        return Err("Mac OS disk names cannot contain ':'.".to_string());
    }
    if !trimmed.is_ascii() {
        return Err("Use plain ASCII for this disk's name.".to_string());
    }
    Ok(trimmed.to_string())
}

pub fn validate_work_disk_size(size_mb: u64) -> Result<u64, String> {
    if !(WORK_DISK_MIN_MB..=WORK_DISK_MAX_MB).contains(&size_mb) {
        return Err(format!(
            "Choose a Work Disk size between {} MB and {} MB.",
            WORK_DISK_MIN_MB, WORK_DISK_MAX_MB
        ));
    }
    Ok(size_mb)
}

/// Create the native product shape: case-insensitive, non-journaled HFS+ in an
/// Apple partition scheme. SPUD makes the partition-map self-entry macOS requires;
/// `HFS+` deliberately excludes both journaled HFS+ and case-sensitive HFSX.
fn format_flat_hfs_volume(destination: &Path, volume_name: &str, bytes: u64) -> Result<(), String> {
    if !cfg!(target_os = "macos") {
        return Err(
            "Creating writable HFS+ product disks requires macOS; no disk was created.".to_string(),
        );
    }
    let formatted = std::process::Command::new(crate::python_runtime::interpreter())
        .arg(crate::volumes::native_hfsplus_script()?)
        .args(["create", "--image"])
        .arg(destination)
        .args(["--size", &bytes.to_string(), "--name", volume_name])
        .output()
        .map_err(|e| format!("Could not format the disk: {}", e))?;
    if !formatted.status.success() {
        return Err(format!(
            "Could not create the native HFS+ disk; the prior disk remains unchanged: {}{}",
            String::from_utf8_lossy(&formatted.stdout),
            String::from_utf8_lossy(&formatted.stderr)
        ));
    }
    fs::File::open(destination)
        .and_then(|file| file.sync_all())
        .map_err(|e| format!("Could not make the disk durable: {}", e))?;
    Ok(())
}

/// Create this Mac's Work Disk: one persistent writable volume, sized and named by
/// the user, that survives restarts and coexists with an inserted disc.
pub fn create_work_disk(id: &str, name: &str, size_mb: u64) -> Result<VmProfile, String> {
    let storage_lock = lock_storage(id)?;
    create_work_disk_with_lock(id, name, size_mb, &storage_lock)
}

pub(crate) fn create_work_disk_with_lock(
    id: &str,
    name: &str,
    size_mb: u64,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    if let Some(reason) = writable_volumes_reason(&profile) {
        return Err(reason);
    }
    if profile
        .writable_volumes
        .iter()
        .any(|volume| volume.kind == WRITABLE_VOLUME_WORK_DISK)
    {
        return Err("This Mac already has a Work Disk.".to_string());
    }
    let volume_name = validate_work_disk_name(name)?;
    let size_mb = validate_work_disk_size(size_mb)?;
    let bytes = size_mb * 1024 * 1024;

    let directory = writable_volumes_dir(id);
    fs::create_dir_all(&directory)
        .map_err(|e| format!("Could not create this Mac's disk folder: {}", e))?;
    let available = available_space(&directory)?;
    if available < bytes.saturating_add(WRITABLE_VOLUME_HEADROOM_BYTES) {
        return Err(format!(
            "A {} MB Work Disk needs {} MB plus 0.25 GiB of safety headroom, but only {:.2} GiB is free.",
            size_mb,
            size_mb,
            available as f64 / 1073741824.0
        ));
    }
    let destination = directory.join("work.dsk");
    if destination.exists() {
        return Err(
            "A Work Disk image already exists for this Mac but is not connected to it. Reconnect it instead of creating another."
                .to_string(),
        );
    }
    let staged = directory.join(".work.dsk.creating.dmg");
    let _ = fs::remove_file(&staged);
    let result = format_flat_hfs_volume(&staged, &volume_name, bytes).and_then(|_| {
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the Work Disk: {}", e))
    });
    if let Err(error) = result {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }

    let record = WritableVolume {
        path: destination.to_string_lossy().into_owned(),
        kind: WRITABLE_VOLUME_WORK_DISK.to_string(),
        label: volume_name,
        read_only: false,
        attach_at_start: true,
        handover_dir: None,
        retained_handover_dir: None,
        retained_baseline_sha256: None,
        host_ownership_uncertain: false,
        source_path: None,
        source_sha256: None,
        bytes,
        session_only: false,
    };
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    match add_writable_volume(id, record) {
        Ok(updated) => Ok(updated),
        Err(error) => {
            if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) { let _ = fs::remove_file(&destination); }
            Err(error.into())
        }
    }
}

/// Validate `source_path` and predict the bundle-owned working copy path without copying.
pub fn resolve_writable_volume_destination(
    id: &str,
    source_path: &str,
    label: &str,
) -> Result<String, String> {
    let profile = get_profile(id)?;
    if let Some(reason) = writable_volumes_reason(&profile) {
        return Err(reason);
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not find the disk image: {}", e))?;
    if !source.is_file() {
        return Err("The selected disk image is missing.".to_string());
    }
    crate::volumes::verify_native_hfsplus(&source)?;
    if let Some(existing) = profile
        .writable_volumes
        .iter()
        .find(|volume| Path::new(&volume.path).canonicalize().ok().as_ref() == Some(&source))
    {
        return Ok(existing.path.clone());
    }
    let source_sha256 = disk_sha256(&source)?;
    let destination = writable_volumes_dir(id).join(format!(
        "{}-{}.dsk",
        volume_file_stem(label),
        &source_sha256[..12]
    ));
    Ok(destination.to_string_lossy().into_owned())
}

/// Materialise a writable working copy of a Software Library title beside the VM.
///
/// COPY-ON-ATTACH IS MANDATORY, and this is it. The guest writes through to whatever
/// image it is given, measured across every run of both #1009 spikes -- so attaching
/// the content-addressed cache file itself would mutate it, and the next "Get" would
/// hand back a changed image under an unchanged content hash. The cache key would be
/// a lie. The copy is made once and then REUSED, which is what makes a saved game
/// still be there when the user comes back.
pub fn materialize_library_volume(
    id: &str,
    source_path: &str,
    label: &str,
    read_only: bool,
) -> Result<(VmProfile, WritableVolume), String> {
    materialize_writable_image(
        id,
        source_path,
        WRITABLE_VOLUME_LIBRARY,
        label,
        read_only,
        false,
    )
}

/// Materialise a writable copy of a Library title or local HFS+ image under `<vm>/volumes/`.
pub fn materialize_writable_image(
    id: &str,
    source_path: &str,
    kind: &str,
    label: &str,
    read_only: bool,
    session_only: bool,
) -> Result<(VmProfile, WritableVolume), String> {
    let storage_lock = lock_storage(id)?;
    materialize_writable_image_with_lock(
        id,
        source_path,
        kind,
        label,
        read_only,
        session_only,
        &storage_lock,
    )
}

pub(crate) fn materialize_writable_image_with_lock(
    id: &str,
    source_path: &str,
    kind: &str,
    label: &str,
    read_only: bool,
    session_only: bool,
    _storage_lock: &StorageLock,
) -> Result<(VmProfile, WritableVolume), String> {
    let profile = get_profile(id)?;
    if let Some(reason) = writable_volumes_reason(&profile) {
        return Err(reason);
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not find the staged disc image: {}", e))?;
    if !source.is_file() {
        return Err("The staged disc image is missing.".to_string());
    }
    let source_bytes = fs::metadata(&source).map_err(|e| e.to_string())?.len();
    let source_sha256 = disk_sha256(&source)?;

    let directory = writable_volumes_dir(id);
    fs::create_dir_all(&directory)
        .map_err(|e| format!("Could not create this Mac's disk folder: {}", e))?;
    // Name the working copy after the cache digest as well as the title, so two
    // different titles cannot collide and a re-fetched, genuinely different image is
    // a different working copy rather than a silent overwrite of the user's saves.
    let hashed_destination = directory.join(format!(
        "{}-{}.dsk",
        volume_file_stem(label),
        &source_sha256[..12]
    ));
    let existing = profile.writable_volumes.iter().find(|volume| {
        volume.path == hashed_destination.to_string_lossy()
            || Path::new(&volume.path).canonicalize().ok().as_ref() == Some(&source)
    });

    if let Some(existing) = existing {
        crate::volumes::verify_native_hfsplus(Path::new(&existing.path))?;
        // Already materialised: reuse it, saves and all. Only the read-only presentation
        // and promoting an ephemeral session-only disk to remembered may change.
        let mut updated = existing.clone();
        updated.read_only = read_only;
        updated.label = label.to_string();
        if !session_only && updated.session_only {
            updated.session_only = false;
            updated.attach_at_start = true;
        }
        let profile = replace_writable_volume(id, &updated)?;
        return Ok((profile, updated));
    }
    let destination = hashed_destination;
    if destination.exists() {
        let _ = fs::remove_file(&destination);
    }
    let available = available_space(&directory)?;
    if available < source_bytes.saturating_add(WRITABLE_VOLUME_HEADROOM_BYTES) {
        return Err(format!(
            "A writable copy of this title needs {:.2} GiB plus 0.25 GiB of safety headroom, but only {:.2} GiB is free.",
            source_bytes as f64 / 1073741824.0,
            available as f64 / 1073741824.0
        ));
    }
    copy_or_clone(&source, &destination, true)?;

    // Validate the materialized bytes, not merely the staged source: clone/copy races,
    // a tampered cache, or a persisted non-product image must never gain a durable record.
    if let Err(error) = crate::volumes::verify_native_hfsplus(&destination) {
        let _ = fs::remove_file(&destination);
        return Err(error);
    }

    // The cache must be byte-identical afterwards. This is the whole reason the copy
    // exists, so it is checked rather than asserted.
    if disk_sha256(&source)? != source_sha256 {
        let _ = fs::remove_file(&destination);
        return Err(
            "The Software Library cache changed while a writable copy was being made. Nothing was attached."
                .to_string(),
        );
    }

    let record = WritableVolume {
        path: destination.to_string_lossy().into_owned(),
        kind: kind.to_string(),
        label: label.to_string(),
        read_only,
        attach_at_start: !session_only,
        handover_dir: None,
        retained_handover_dir: None,
        retained_baseline_sha256: None,
        host_ownership_uncertain: false,
        source_path: Some(source.to_string_lossy().into_owned()),
        source_sha256: Some(source_sha256),
        bytes: source_bytes,
        session_only,
    };
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    match add_writable_volume(id, record.clone()) {
        Ok(updated) => Ok((updated, record)),
        Err(error) => {
            if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) { let _ = fs::remove_file(&destination); }
            Err(error.into())
        }
    }
}

fn mutate_writable_volumes<F>(id: &str, mutate: F) -> Result<VmProfile, ManifestCommitError>
where
    F: FnOnce(&mut Vec<WritableVolume>) -> Result<(), String>,
{
    static WRITABLE_VOLUMES_MANIFEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    let _guard = WRITABLE_VOLUMES_MANIFEST_LOCK
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|profile| profile.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    mutate(&mut vm.writable_volumes)?;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

fn add_writable_volume(id: &str, record: WritableVolume) -> Result<VmProfile, ManifestCommitError> {
    mutate_writable_volumes(id, |volumes| {
        if volumes.iter().any(|volume| volume.path == record.path) {
            return Err("That disk is already connected to this Mac.".to_string());
        }
        volumes.push(record);
        Ok(())
    })
}

pub fn replace_writable_volume(id: &str, record: &WritableVolume) -> Result<VmProfile, String> {
    replace_writable_volume_checked(id, record).map_err(Into::into)
}
pub(crate) fn replace_writable_volume_checked(id: &str, record: &WritableVolume) -> Result<VmProfile, ManifestCommitError> {
    mutate_writable_volumes(id, |volumes| {
        match volumes.iter_mut().find(|volume| volume.path == record.path) {
            Some(existing) => { *existing = record.clone(); Ok(()) }
            None => Err("That disk is not connected to this Mac.".to_string()),
        }
    })
}

pub fn find_writable_volume(profile: &VmProfile, path: &str) -> Result<WritableVolume, String> {
    profile
        .writable_volumes
        .iter()
        .find(|volume| volume.path == path)
        .cloned()
        .ok_or_else(|| "That disk is not connected to this Mac.".to_string())
}

/// Forget a writable volume, optionally deleting its image.
///
/// A handed-over volume is refused: its contents are sitting in a host folder the
/// user is still working in, and forgetting the volume would strand them.
pub fn forget_writable_volume(
    id: &str,
    path: &str,
    delete_image: bool,
) -> Result<VmProfile, String> {
    let storage_lock = lock_storage(id)?;
    forget_writable_volume_with_lock(id, path, delete_image, &storage_lock)
}

pub(crate) fn forget_writable_volume_with_lock(
    id: &str,
    path: &str,
    delete_image: bool,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    let record = find_writable_volume(&profile, path)?;
    if record.is_handed_over() {
        return Err(
            "This disk is open on this computer. Put it back on the Mac before disconnecting it."
                .to_string(),
        );
    }
    if record.has_retained_recovery() {
        return Err(format!(
            "'{}' still has saved host changes. Retry them or explicitly discard them before removing this disk.",
            record.label
        ));
    }
    let updated = mutate_writable_volumes(id, |volumes| {
        volumes.retain(|volume| volume.path != path);
        Ok(())
    })?;
    if delete_image {
        remove_bundle_owned_volume_image(id, path);
    }
    Ok(updated)
}

fn remove_bundle_owned_volume_image(id: &str, path: &str) {
    // Only ever this Mac's own bundle. A Library working copy, local copy, or Work Disk
    // is VM-owned; external user files and cache entries are not ours to delete.
    let vm_dir = writable_volumes_dir(id);
    let vm_dir = vm_dir.canonicalize().unwrap_or(vm_dir);
    let image = PathBuf::from(path);
    let resolved = image.canonicalize().unwrap_or(image);
    if resolved.starts_with(&vm_dir) {
        let _ = fs::remove_file(&resolved);
    }
}

/// Drop any `session_only` writable volumes from the manifest and remove their bundle copies.
///
/// Called when a running Mac is reaped and (via `prune_session_only_volumes_with_lock`) before
/// launch, so crash or Force Stop leftovers cannot survive into the next boot.
pub fn prune_session_only_volumes(id: &str) -> Result<VmProfile, String> {
    let storage_lock = lock_storage(id)?;
    prune_session_only_volumes_with_lock(id, &storage_lock)
}

pub(crate) fn prune_session_only_volumes_with_lock(
    id: &str,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    let stale_paths: Vec<String> = profile
        .writable_volumes
        .iter()
        .filter(|volume| volume.session_only)
        .map(|volume| volume.path.clone())
        .collect();
    if stale_paths.is_empty() {
        return Ok(profile);
    }
    let updated = mutate_writable_volumes(id, |volumes| {
        volumes.retain(|volume| !volume.session_only);
        Ok(())
    })?;
    for path in &stale_paths {
        remove_bundle_owned_volume_image(id, path);
    }
    Ok(updated)
}

/// Remove one detached session-only volume record and its bundle-owned image.
/// Deliberately refuses to remove persistent (`session_only == false`) volumes.
pub(crate) fn remove_session_only_volume_with_lock(
    id: &str,
    path: &str,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    let removable = profile
        .writable_volumes
        .iter()
        .any(|volume| volume.session_only && volume.path == path);
    if !removable {
        return Ok(profile);
    }
    let updated = mutate_writable_volumes(id, |volumes| {
        volumes.retain(|volume| !(volume.session_only && volume.path == path));
        Ok(())
    })?;
    remove_bundle_owned_volume_image(id, path);
    Ok(updated)
}

/// Explicitly abandon saved host edits without permitting an arbitrary recorded path to be
/// deleted. The folder is staged first and restored if the manifest commit fails, so either the
/// retry association or the artifact survives every persistence boundary.
pub fn discard_retained_handover(id: &str, path: &str) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    let profile = get_profile(id)?;
    let record = find_writable_volume(&profile, path)?;
    let retained = record
        .retained_handover_dir
        .as_deref()
        .map(PathBuf::from)
        .ok_or_else(|| format!("'{}' has no saved host changes to discard.", record.label))?;
    let root = vm_dir_for(id).join("handover");
    let resolved_root = root.canonicalize().unwrap_or_else(|_| root.clone());
    let within_recovery = if retained.exists() {
        retained
            .canonicalize()
            .map(|resolved| resolved.starts_with(&resolved_root) && resolved != resolved_root)
            .unwrap_or(false)
    } else {
        // Missing is a supported explicit resolution, but only for the exact recovery parent;
        // canonicalizing that existing parent also normalizes macOS /var -> /private/var.
        retained
            .parent()
            .and_then(|parent| parent.canonicalize().ok())
            .is_some_and(|parent| parent == resolved_root)
    };
    if !within_recovery {
        return Err(format!(
            "The saved-change path for '{}' is outside this Mac's recovery area. It was not deleted; preserve it manually and repair the profile.",
            record.label
        ));
    }

    let staged = retained.with_file_name(format!(
        ".discarding-{}-{}",
        retained
            .file_name()
            .and_then(|name| name.to_str())
            .unwrap_or("recovery"),
        std::process::id()
    ));
    let staged_artifact = retained.exists();
    if staged_artifact {
        fs::rename(&retained, &staged)
            .map_err(|error| format!("Could not stage the saved changes for discard: {}", error))?;
    }
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&staged);
    let updated = mutate_writable_volumes(id, |volumes| {
        let current = volumes
            .iter_mut()
            .find(|volume| volume.path == path)
            .ok_or_else(|| "That disk is not connected to this Mac.".to_string())?;
        current.retained_handover_dir = None;
        current.retained_baseline_sha256 = None;
        Ok(())
    });
    let updated = match updated {
        Ok(updated) => updated,
        Err(error) if error.preserve_preparation() => return Err(format!("{}. Saved changes remain staged at {}.", error, staged.display())),
        Err(error) if staged_artifact && cleanup.as_ref().is_some_and(|w| w.unchanged()) && fs::symlink_metadata(&retained).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound) => {
            return match fs::rename(&staged, &retained) {
                Ok(()) => Err(format!(
                    "Could not save the discard: {}. The saved changes were restored.",
                    error
                )),
                Err(rollback) => Err(format!(
                    "Could not save the discard ({}) or restore the staged changes ({}). They remain at {}.",
                    error,
                    rollback,
                    staged.display()
                )),
            };
        }
        Err(error) => return Err(error.into()),
    };
    if staged_artifact {
        if !cleanup.as_ref().is_some_and(|w| w.unchanged()) { return Err(format!("Saved changes were disassociated; staged identity changed, so contents remain at {}.", staged.display())); }
        fs::remove_dir_all(&staged).map_err(|error| {
            format!(
                "The saved changes were disassociated, but cleanup failed. They remain at {}: {}",
                staged.display(),
                error
            )
        })?;
    }
    Ok(updated)
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct PendingRemovableImport {
    provenance: SystemDiskImport,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExchangeTransfer {
    pub guest_name: String,
    pub host_path: String,
    pub bytes: u64,
    pub sha256: String,
}

#[derive(Debug, Deserialize)]
struct MediaInspection {
    path: String,
    kind: String,
    size: u64,
    #[cfg(test)]
    hfs_start: Option<u64>,
    volume: String,
    blessed_dir: u32,
    partition_index: Option<u32>,
    partition_locked: Option<bool>,
    has_ata_driver: bool,
    ata_ready: bool,
}

struct KnownRom {
    sha256: &'static str,
    name: &'static str,
}

const KNOWN_ROMS: &[KnownRom] = &[KnownRom {
    sha256: "d439f412c5dda7e2a498bb7b40a9ffd7bb542cf003586c45a7b5d7e24304cb09",
    name: "Mac OS ROM 1.1 (1998-07-21)",
}];

const NEWWORLD_PROFILE_OWNED_PREFS: &[(&str, &str)] = &[
    ("rom", "@asset:rom-newworld@"),
    ("machine", "newworld"),
    ("bootdriver", "-62"),
    ("displaycolordepth", "32"),
    ("nogui", "true"),
    ("nocdrom", "false"),
];

const NEWWORLD_USER_PREF_DEFAULTS: &[(&str, &str)] = &[
    ("ramsize", "268435456"),
    // #632: 800x600, matching the fallback used everywhere else (prefs.rs, the
    // load path below, the legacy macOS settings controller). The old 640x480
    // was the smallest resolution the guest could be offered and -- before the
    // mode-list fix -- also capped what the Monitors control panel would show.
    ("screen", "win/800/600"),
    ("nosound", "false"),
    ("noclipboard", "false"),
    ("idlewait", "true"),
    ("mousegrabscale", "150"),
    // Hardware cursor for New World. It uses the host pointer over the absolute path, which is
    // what the Console speaks anyway, so there is no capture/release dance and no second cursor.
    // Old World is deliberately left on the software cursor: there is no evidence for it there,
    // and this list only applies to New World profiles.
    ("hardcursor", "true"),
    // #2670 B4: Mac OS 9.2.2 Macs have a network card (the modelled Apple GMAC, switched on by
    // the native product profile), so a Mac with no `ether` line gets Internet (NAT) like every
    // newly created Mac already does. Only an ABSENT key is filled: the Settings "None" choice
    // is stored as an explicit empty value and VDE as `vde`/`vde:...`, and both are kept.
    // NAT never needs host privileges and exposes nothing inbound.
    ("ether", "slirp"),
    // SheepShaver's Unix platform defaults an absent `extfs` preference to host root `"/"`
    // (SheepShaver/src/Unix/prefs_unix.cpp:378). Backfill `extfs false` when absent so an
    // older or imported NewWorld prefs file never launches exposing host `/`, while preserving
    // any explicit user `extfs <dir>` entry.
    ("extfs", "false"),
    // SheepSSL is deliberately NOT here (#3757): an absent key is the user's "Automatic" choice,
    // which must stay distinguishable from an explicit Off so a later default change reaches it.
    // The same holds for `sheepssl_simplify` (#47).
];

/// The per-Mac SheepSSL pref key (#3725).
pub const SHEEPSSL_PREF: &str = "sheepssl";

/// The three SheepSSL choices the app stores (#3757). Automatic is the ABSENCE of the key, so
/// the engine's own default decides, and "never touched" stays distinct from "explicitly Off".
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SheepSslChoice {
    Automatic,
    On,
    Off,
}

/// Parse a choice from Mac Settings, the acceptance seam or a create request. Only the three
/// app words are accepted; the engine's `true`/`false` aliases are not app input.
pub fn parse_sheepssl_choice(value: &str) -> Result<SheepSslChoice, String> {
    match value {
        "auto" => Ok(SheepSslChoice::Automatic),
        "on" => Ok(SheepSslChoice::On),
        "off" => Ok(SheepSslChoice::Off),
        _ => Err("SheepSSL must be 'auto', 'on' or 'off'.".into()),
    }
}

/// Write a choice: `sheepssl on` / `sheepssl off` for an explicit choice, no key for Automatic.
/// Any earlier lines (including hand-edited duplicates) are replaced. Unknown values are ignored;
/// callers validate with `parse_sheepssl_choice` first.
pub fn apply_sheepssl_choice(pf: &mut crate::prefs::PrefsFile, value: &str) {
    let Ok(choice) = parse_sheepssl_choice(value) else { return };
    pf.remove_all(SHEEPSSL_PREF);
    match choice {
        SheepSslChoice::Automatic => {}
        SheepSslChoice::On => pf.set(SHEEPSSL_PREF, "on"),
        SheepSslChoice::Off => pf.set(SHEEPSSL_PREF, "off"),
    }
}

/// The per-Mac HTML simplifier pref key (#47): "Simplify modern web pages" under SheepSSL.
/// Stored exactly like `sheepssl`: Automatic is NO key (the engine's
/// `SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON`, on since #47 slice 4, then decides), On/Off are
/// `sheepssl_simplify on|off`. Read by the engine at start-up only while SheepSSL runs.
pub const SHEEPSSL_SIMPLIFY_PREF: &str = "sheepssl_simplify";

/// Parse a simplifier choice from Mac Settings or the acceptance seam: the same three app words
/// as SheepSSL.
pub fn parse_sheepssl_simplify_choice(value: &str) -> Result<SheepSslChoice, String> {
    parse_sheepssl_choice(value).map_err(|_| "Simplify modern web pages must be 'auto', 'on' or 'off'.".into())
}

/// Write a simplifier choice: `on`/`off` lines for an explicit choice, no key for Automatic.
/// Earlier lines are replaced; unknown values are ignored (callers validate first).
pub fn apply_sheepssl_simplify_choice(pf: &mut crate::prefs::PrefsFile, value: &str) {
    let Ok(choice) = parse_sheepssl_simplify_choice(value) else { return };
    pf.remove_all(SHEEPSSL_SIMPLIFY_PREF);
    match choice {
        SheepSslChoice::Automatic => {}
        SheepSslChoice::On => pf.set(SHEEPSSL_SIMPLIFY_PREF, "on"),
        SheepSslChoice::Off => pf.set(SHEEPSSL_SIMPLIFY_PREF, "off"),
    }
}

/// Undo the pre-#3757 build of this branch (#3754 before 2026-12-04). It wrote `sheepssl false`
/// into every new Mac and backfilled it into every NewWorld Mac, and its Settings control wrote
/// `true`/`false`. Those booleans never shipped on main. A `false` cannot be told apart from a
/// user's Off, so per the #3757 decision it counts as never touched (Automatic, key removed); a
/// `true` could only come from the user choosing On, so it becomes `on`. Since #3757 the app
/// writes only `on`/`off`, so this touches nothing the current app wrote. Bound: only an exact,
/// single `true` or `false` line is rewritten; anything else is left for the engine to read.
pub fn migrate_branch_era_sheepssl(pf: &mut crate::prefs::PrefsFile) {
    match pf.get_all(SHEEPSSL_PREF).as_slice() {
        ["false"] => pf.remove_all(SHEEPSSL_PREF),
        ["true"] => pf.set(SHEEPSSL_PREF, "on"),
        _ => {}
    }
}

pub(crate) fn make_vm_id(name: &str) -> String {
    let slug: String = name
        .to_lowercase()
        .chars()
        .map(|c| if c.is_alphanumeric() { c } else { '-' })
        .collect();
    let ts = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_nanos() as u32;
    format!("{}-{:08x}.sheepvm", slug, ts)
}

/// The system disk's file name in every bundle made before #2653, and the fallback after it.
/// A Mac whose metadata names no system disk file is read as this one.
pub const LEGACY_SYSTEM_DISK_FILE: &str = "system.dsk";
/// Longest file-name stem we derive from a Mac's name (characters, before ".dsk"). APFS allows
/// 255 UTF-8 bytes; 64 keeps Finder, Terminal and the bundle listing readable and leaves room
/// for the restore staging names derived from it.
const SYSTEM_DISK_STEM_MAX_CHARS: usize = 64;
/// Files a bundle already owns. A Mac named "Exchange" must not get a system disk that a later
/// Exchange Disk would overwrite, so these names fall back to `LEGACY_SYSTEM_DISK_FILE`.
const RESERVED_BUNDLE_DISK_FILES: &[&str] =
    &["combined.dsk", "disk.dsk", "exchange.dsk", "removable.dsk", "work.dsk"];

/// Host file name for a NEW Fresh Install system disk, from the Mac's name (#2653):
/// "Ken's Test: Mac 9" -> "Ken's Test Mac 9.dsk".
///
/// Rules: a path separator (`/`, `:`, `\`) between words is dropped and a bare one becomes `-`
/// (the same rule `sheeplib.preformat.volume_name_for` uses, so file and volume read alike);
/// control characters become spaces; whitespace collapses; leading dots are removed (a dot file
/// is hidden in Finder); the stem is cut to 64 characters and trailing dots/spaces trimmed. An
/// empty stem or a name the bundle already uses falls back to `system.dsk`.
///
/// It does NOT rename anything: it runs once, at creation. Renaming a Mac later keeps its disk
/// file (and volume) name, and every reader takes the path from `VmProfile::system_disk`.
pub fn system_disk_file_name_for(mac_name: &str) -> String {
    let mut stem = String::new();
    let chars: Vec<char> = mac_name.chars().collect();
    for (i, &c) in chars.iter().enumerate() {
        if matches!(c, '/' | ':' | '\\') {
            let spaced = |j: Option<&char>| j.is_none_or(|c| c.is_whitespace());
            let before = if i == 0 { None } else { chars.get(i - 1) };
            // At either edge a separator is treated as bare; leading/trailing trims handle it.
            if (i > 0 && spaced(before)) || (i + 1 < chars.len() && spaced(chars.get(i + 1))) {
                stem.push(' ');
            } else {
                stem.push('-');
            }
        } else if c.is_control() {
            stem.push(' ');
        } else {
            stem.push(c);
        }
    }
    let stem = stem.split_whitespace().collect::<Vec<_>>().join(" ");
    let stem = stem.trim_start_matches(|c: char| c == '.' || c.is_whitespace());
    let stem: String = stem.chars().take(SYSTEM_DISK_STEM_MAX_CHARS).collect();
    let stem = stem.trim_end_matches(|c: char| c == '.' || c.is_whitespace());
    if stem.is_empty() {
        return LEGACY_SYSTEM_DISK_FILE.to_string();
    }
    let file = format!("{}.dsk", stem);
    if RESERVED_BUNDLE_DISK_FILES.contains(&file.to_lowercase().as_str()) {
        return LEGACY_SYSTEM_DISK_FILE.to_string();
    }
    file
}

pub(crate) fn display_title(name: &str) -> String {
    let printable = name
        .chars()
        .map(|character| {
            if character.is_control() {
                ' '
            } else {
                character
            }
        })
        .collect::<String>();
    let title = printable.split_whitespace().collect::<Vec<_>>().join(" ");
    if title.is_empty() {
        "Classic Mac".to_string()
    } else {
        title
    }
}

pub fn sync_profile_display_title(profile: &VmProfile) -> Result<(), String> {
    let prefs_path = vm_dir_for(&profile.id).join("prefs");
    let mut prefs = crate::prefs::load_prefs(&prefs_path)?;
    let title = display_title(&profile.name);
    if prefs.get("title") != Some(title.as_str()) {
        prefs.set("title", &title);
        crate::prefs::save_prefs(&prefs_path, &prefs)?;
    }
    Ok(())
}

// Tests serialize the complete fixture lifetime so parallel `cargo test` workers cannot clear
// another test's override and accidentally fall through to the user's real VM library (#471).
#[cfg(test)]
static TEST_VM_LIBRARY_SERIAL: Mutex<()> = Mutex::new(());
#[cfg(test)]
pub(crate) fn test_with_library_root(root: &Path, run: impl FnOnce()) {
    let _serial = TEST_VM_LIBRARY_SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    struct Reset;
    impl Drop for Reset { fn drop(&mut self) { *TEST_DIR_OVERRIDE.lock().unwrap_or_else(|e| e.into_inner()) = None; } }
    assert!(TEST_DIR_OVERRIDE.lock().unwrap_or_else(|e| e.into_inner()).replace(root.to_path_buf()).is_none());
    let _reset = Reset;
    let _space = test_fixture_free_space();
    run();
}
/// Run `run` with NO library override, holding the same lock as `test_with_library_root`, so a
/// parallel test cannot install one meanwhile. For tests of the default (product) paths only;
/// they must not write anything there.
#[cfg(test)]
pub(crate) fn test_without_library_override(run: impl FnOnce()) {
    let _serial = TEST_VM_LIBRARY_SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    assert!(TEST_DIR_OVERRIDE.lock().unwrap_or_else(|e| e.into_inner()).is_none());
    run();
}
// Every library fixture reports this much free host space unless a test sets its own value.
// Why (technical): create/import/backup/exchange paths all call the real statvfs preflight
// (`available_space`, 13 call sites), so a test of anything else silently depended on the
// runner's free disk: #2767 fixed one such test after CI runners with ~2 GiB free failed it.
// Why (plain): a unit test should not pass on a roomy laptop and fail on a full CI disk.
// The capacity rules themselves are tested through the pure check functions with explicit
// numbers, so faking the input here hides no capacity logic. It does NOT cover a test that
// calls `available_space` outside a library fixture; that still reads the real disk.
#[cfg(test)]
const TEST_FIXTURE_FREE_SPACE_BYTES: u64 = 1024 * GIB;
#[cfg(test)]
#[must_use]
pub(crate) struct TestFreeSpaceReset;
#[cfg(test)]
impl Drop for TestFreeSpaceReset {
    fn drop(&mut self) {
        *TEST_AVAILABLE_SPACE.lock().unwrap_or_else(|e| e.into_inner()) = None;
    }
}
#[cfg(test)]
pub(crate) fn test_fixture_free_space() -> TestFreeSpaceReset {
    *TEST_AVAILABLE_SPACE.lock().unwrap_or_else(|e| e.into_inner()) =
        Some(TEST_FIXTURE_FREE_SPACE_BYTES);
    TestFreeSpaceReset
}
#[cfg(test)]
static TEST_DIR_OVERRIDE: Mutex<Option<PathBuf>> = Mutex::new(None);
#[cfg(test)]
static TEST_MANIFEST_SAVE_ERROR: Mutex<bool> = Mutex::new(false);
// Pretend the host has this much free space. Why: tests that build a native 9.2.2 Mac
// hit the real free-space preflight (4 GiB disk + 0.25 GiB headroom), so they failed
// on CI runners with ~2 GiB free even though they test something else entirely.
// Library fixtures set it by default (test_fixture_free_space); set it only inside one,
// which already serializes these tests.
#[cfg(test)]
static TEST_AVAILABLE_SPACE: Mutex<Option<u64>> = Mutex::new(None);
#[cfg(test)]
static TEST_MANIFEST_STAGE_ERROR: Mutex<Option<crate::manifest_store::CommitStage>> = Mutex::new(None);
#[cfg(test)]
pub(crate) fn test_manifest_stage_error(stage:Option<crate::manifest_store::CommitStage>){ *TEST_MANIFEST_STAGE_ERROR.lock().unwrap()=stage; }

#[cfg(test)]
static TEST_PRUNE_ERROR: Mutex<bool> = Mutex::new(false);
#[cfg(test)]
static TEST_FORCE_CLONE_ERROR: Mutex<bool> = Mutex::new(false);
#[cfg(test)]
static TEST_DIRECTORY_SYNC_CALL: Mutex<(usize, Option<usize>)> = Mutex::new((0, None));
#[cfg(test)]
static TEST_STOP_AFTER_REMOVABLE_SIDECAR: Mutex<bool> = Mutex::new(false);
// Explicit process-local isolation for the packaged acceptance CLI. This is not an environment
// fallback: ordinary app startup cannot select it, and the CLI must opt in before touching VM
// state. That keeps #475's destructive install fixture away from the user's real vms.json.
static ACCEPTANCE_DIR_OVERRIDE: Mutex<Option<PathBuf>> = Mutex::new(None);

// Set when vms.json exists but cannot be understood. An unreadable manifest used to decode as an
// empty library, which is indistinguishable from a genuinely new install -- so the app invited the
// user to create a Mac, and that create wrote a one-entry manifest over every profile record they
// had. Measured, not theorised: a truncated manifest plus one create left 1 profile where 3 had
// been, with all three bundles still on disk and unreferenced.
//
// A read must not mutate, so nothing is renamed or rewritten here. The poison exists so that every
// write path can refuse while the cause is still on disk, and so the UI can say what happened
// instead of showing an empty library.
static MANIFEST_UNREADABLE: Mutex<Option<String>> = Mutex::new(None);

fn set_manifest_unreadable(detail: Option<String>) {
    let mut poison = MANIFEST_UNREADABLE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    *poison = detail;
}

/// The reason the library could not be read, if it could not be read.
pub fn manifest_unreadable_reason() -> Option<String> {
    MANIFEST_UNREADABLE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .clone()
}

/// Refuse an operation that would rewrite a library we could not read.
///
/// Reads the manifest first: the poison is a cache of the last read, and a caller that has not
/// loaded the library this session would otherwise see a stale `None` and proceed.
fn ensure_manifest_readable() -> Result<(), String> {
    let _ = load_manifest();
    match manifest_unreadable_reason() {
        Some(reason) => Err(format!(
            "SheepStation will not change the Mac library while it cannot read the existing one. {}",
            reason
        )),
        None => Ok(()),
    }
}

pub fn set_acceptance_vm_library(dir: PathBuf) -> Result<PathBuf, String> {
    fs::create_dir_all(&dir)
        .map_err(|e| format!("Could not create acceptance Mac library: {}", e))?;
    let resolved = dir
        .canonicalize()
        .map_err(|e| format!("Could not resolve acceptance Mac library: {}", e))?;
    let real_library = default_vm_library_dir();
    if real_library.canonicalize().unwrap_or(real_library) == resolved {
        return Err("Acceptance Mac library must not be the user's real Mac library".to_string());
    }
    let mut override_dir = ACCEPTANCE_DIR_OVERRIDE
        .lock()
        .map_err(|e| format!("Could not lock acceptance Mac library: {}", e))?;
    if let Some(existing) = override_dir.as_ref() {
        if existing != &resolved {
            return Err(format!(
                "Acceptance Mac library is already fixed at {}",
                existing.display()
            ));
        }
    } else {
        *override_dir = Some(resolved.clone());
    }
    Ok(resolved)
}

/// Read-only view of the `--ui-acceptance --library` override, if configured.
///
/// Exposed only in `ui-test` builds so the WebDriver harness can verify after session creation
/// that the connected app owns this run's isolated library, failing closed before any spec runs
/// (#3698). Never falls back to `default_vm_library_dir()`.
#[cfg(feature = "ui-test")]
pub fn acceptance_vm_library() -> Option<PathBuf> {
    ACCEPTANCE_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .clone()
}

fn default_vm_library_dir() -> PathBuf {
    dirs::data_dir()
        .unwrap_or_else(|| PathBuf::from("."))
        .join("SheepStation")
        .join("VMs")
}

/// Where this process keeps its VM bundles, honouring any acceptance override.
///
/// Exposed so that a user whose library cannot be read is shown the folder actually in use rather
/// than the one the documentation names.
pub fn vm_library_path() -> PathBuf {
    vm_library_dir()
}

pub(crate) fn vm_library_dir() -> PathBuf {
    overridden_library_dir().unwrap_or_else(default_vm_library_dir)
}

/// The isolated library owns per-run side effects even in a headless acceptance process.
pub(crate) fn overridden_library_dir() -> Option<PathBuf> {
    #[cfg(test)]
    if let Some(dir) = TEST_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .clone()
    {
        return Some(dir);
    }

    ACCEPTANCE_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .clone()
}

pub fn vm_dir_for(id: &str) -> PathBuf {
    vm_library_dir().join(id)
}

fn manifest_path() -> PathBuf {
    vm_library_dir().join("vms.json")
}

#[path = "profile_policy.rs"]
mod profile_policy;
use profile_policy::PolicyMigrationOwner;
const POLICY_MARKER: &str = profile_policy::MARKER;
pub(crate) fn require_no_policy_marker(bundle: &Path) -> Result<(), String> {
    crate::nvram_ownership::require_no_full_state_transition(bundle)?;
    profile_policy::require_no_marker(bundle)
}
pub fn migrate_profile_policies(id: &str) -> Result<VmProfile, String> {
    profile_policy::start(id)
}
pub fn resume_profile_policy_migration(id: &str, nonce: &str) -> Result<VmProfile, String> {
    profile_policy::resume(id, nonce)
}

pub(crate) type ManifestSnapshot = crate::manifest_store::Snapshot<VmProfile>;
pub(crate) type ManifestCommitError = crate::manifest_store::CommitError;

// Pure reads: policy upgrades and prefs rewrites require explicit custody.
// Unknown/corrupt libraries retain the existing poison/refusal behavior.
pub(crate) fn load_manifest() -> ManifestSnapshot {
    let path = manifest_path();
    match crate::manifest_store::load(&path) {
        Ok(snapshot) => {
            set_manifest_unreadable(None);
            snapshot
        }
        Err(error) => {
            let detail = format!("{} could not be read: {}. Existing profiles are preserved; writes require a readable library.", path.display(), error);
            set_manifest_unreadable(Some(detail.clone()));
            ManifestSnapshot::unreadable(&path, detail)
        }
    }
}

pub(crate) fn save_manifest_checked(vms: &ManifestSnapshot) -> Result<(), ManifestCommitError> {
    save_manifest_with_policy_permit(vms, None)
}
fn save_manifest_with_policy_permit(
    vms: &ManifestSnapshot,
    permit: Option<&PolicyMigrationOwner>,
) -> Result<(), ManifestCommitError> {
    for id in vms.changed_ids()? {
        crate::nvram_ownership::require_no_full_state_transition(&vm_dir_for(&id))
            .map_err(ManifestCommitError::Conflict)?;
        let marker = vm_dir_for(&id).join(POLICY_MARKER);
        match fs::symlink_metadata(&marker) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(ManifestCommitError::BeforePublish(e.to_string())),
            Ok(_) => match permit {
                Some(owner) if owner.id() == id => owner
                    .validate()
                    .map_err(ManifestCommitError::BeforePublish)?,
                _ => {
                    return Err(ManifestCommitError::Conflict(format!(
                        "profile {id} requires explicit policy migration settlement"
                    )))
                }
            },
        }
    }

    #[cfg(test)]
    if *TEST_MANIFEST_SAVE_ERROR
        .lock()
        .unwrap_or_else(|p| p.into_inner())
    {
        return Err(ManifestCommitError::BeforePublish(
            "injected manifest save failure".into(),
        ));
    }
    let callback = |stage: crate::manifest_store::CommitStage| {
        // The short library lock follows any bundle/Store lease. Policy marker
        // publication takes this same lock, so metadata-only writers cannot slip
        // between migration's pending check and its guarded manifest publication.
        if matches!(stage, crate::manifest_store::CommitStage::BeforePrepare) {
            for id in vms
                .changed_ids()
                .map_err(|e| std::io::Error::other(e.to_string()))?
            {
                crate::nvram_ownership::require_no_full_state_transition(&vm_dir_for(&id))
                    .map_err(std::io::Error::other)?;
                if fs::symlink_metadata(vm_dir_for(&id).join(POLICY_MARKER)).is_ok() {
                    match permit {
                        Some(owner) if owner.id() == id => {
                            owner.validate().map_err(std::io::Error::other)?
                        }
                        _ => {
                            return Err(std::io::Error::other(
                                "profile requires policy migration settlement",
                            ))
                        }
                    }
                } else {
                    require_no_policy_marker(&vm_dir_for(&id)).map_err(std::io::Error::other)?;
                }
            }
        }
        #[cfg(test)]
        {
            let fail = *TEST_MANIFEST_STAGE_ERROR.lock().unwrap();
            if fail
                .is_some_and(|cut| std::mem::discriminant(&cut) == std::mem::discriminant(&stage))
            {
                return Err(std::io::Error::other(
                    "injected real manifest stage failure",
                ));
            }
        }
        Ok(())
    };
    crate::manifest_store::commit(vms, false, Some(&callback))
}

/// Explicit library format transition. Listing/getting never calls this.
/// Exact original legacy bytes are durably preserved by the sole commit API.
pub fn settle_manifest_publication(nonce: &str) -> Result<(), String> {
    crate::manifest_store::settle(&manifest_path(), nonce).map_err(Into::into)
}

pub fn migrate_library_manifest_format() -> Result<(), String> {
    let snapshot = load_manifest();
    // Format migration changes every legacy incarnation. Check all actual
    // records under the short library lock, even without a typed field delta.
    let callback = |stage: crate::manifest_store::CommitStage| {
        if matches!(stage, crate::manifest_store::CommitStage::BeforePrepare) {
            for profile in snapshot.iter() {
                require_no_policy_marker(&vm_dir_for(&profile.id))
                    .map_err(std::io::Error::other)?;
            }
        }
        Ok(())
    };
    crate::manifest_store::commit(&snapshot, true, Some(&callback)).map_err(Into::into)
}

#[cfg(test)]
pub(crate) fn save_test_manifest(profiles: &[VmProfile]) -> Result<(), String> {
    let mut snapshot = load_manifest();
    *snapshot = profiles.to_vec();
    if profiles.is_empty() {
        crate::manifest_store::commit(&snapshot, true, None).map_err(Into::into)
    } else {
        save_manifest_checked(&snapshot).map_err(Into::into)
    }
}

pub fn normalize_newworld_prefs(pf: &mut crate::prefs::PrefsFile) {
    pf.remove_all("disk");
    pf.remove_all("cdrom");
    // #634 briefly shipped Follow Window Size before Available Resolutions was
    // split into its own preference. Those profiles carry an explicit true
    // Follow choice but no mode-list choice; leaving them on the compatible
    // legacy list makes upward window drags appear broken. Migrate only that
    // identifiable intermediate shape. Profiles with Follow off/missing stay
    // untouched, and an explicit legacy/full choice always wins.
    if pf.get("dynamic_resize") == Some("true") && pf.get("video_mode_list").is_none() {
        pf.set("video_mode_list", "full");
    }
    for (key, value) in NEWWORLD_PROFILE_OWNED_PREFS {
        pf.set(key, value);
    }
    for (key, value) in NEWWORLD_USER_PREF_DEFAULTS {
        if pf.get(key).is_none() {
            pf.set(key, value);
        }
    }
    migrate_branch_era_sheepssl(pf);
    pf.remove_all("machine_form_factor");
}

fn normalize_newworld_prefs_for_profile(pf: &mut crate::prefs::PrefsFile, profile: &VmProfile) {
    normalize_newworld_prefs(pf);
    if let Some(binding) = &profile.media_rom {
        pf.set("rom", &binding.path);
    }
    if matches!(resolve_graphics_adapter(profile), Ok(GraphicsAdapter::R100))
        || profile.r100_graphics
    {
        pf.set("dynamic_resize", "false");
    }
    if profile.is_native_separate_newworld() {
        // Native optical is launcher-owned; a prefs CD would create a second, legacy device.
        pf.set("nocdrom", "true");
    }
    // #2871: the manifest owns the system architecture; the prefs file only carries it.
    crate::system_architecture::apply_pref(pf, profile);
    apply_camera_prefs_from_profile(pf, profile);
}

pub fn apply_camera_prefs_from_profile(pf: &mut crate::prefs::PrefsFile, profile: &VmProfile) {
    if profile.camera_enabled && pf.get("camera").is_none() {
        pf.set("camera", "true");
    }
    if let Some(dev) = profile.camera_device.as_deref() {
        if !dev.is_empty() && pf.get("cameradevice").is_none() {
            pf.set("cameradevice", dev);
        }
    }
}

pub fn is_newworld_profile_owned_pref(key: &str) -> bool {
    // `architecture` is written from the manifest's system_architecture at launch (#2871), so
    // the generic prefs editor must not write a second, disagreeing copy. Same for `machine_form_factor`.
    matches!(key, "rom" | "machine" | "disk" | "cdrom" | "architecture" | "machine_form_factor")
        || NEWWORLD_PROFILE_OWNED_PREFS
            .iter()
            .any(|(owned, _)| *owned == key)
}

pub fn update_media_rom(id: &str, binding: MediaRom) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let profile = vms.iter_mut().find(|p| p.id == id).ok_or("Mac not found")?;
    if profile.machine_target != "newworld" || profile.rom_override.as_deref().is_some_and(|p| !p.is_empty()) {
        return Err("This Mac has an explicit ROM override or is not NewWorld".to_string());
    }
    profile.rom_path = binding.path.clone();
    profile.media_rom = Some(binding);
    let updated = profile.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn apply_console_transport_prefs(
    pf: &mut crate::prefs::PrefsFile,
    transport: ConsoleTransport,
) {
    match transport {
        ConsoleTransport::Sdl3 => {
            pf.remove("vncserver");
            pf.remove("vncport");
        }
    }
}

pub fn enforce_newworld_prefs_file_for_transport(
    id: &str,
    transport: ConsoleTransport,
) -> Result<(), String> {
    let profile = get_profile(id)?;
    let prefs_path = vm_dir_for(id).join("prefs");
    let mut pf = crate::prefs::load_prefs(&prefs_path)?;
    normalize_newworld_prefs_for_profile(&mut pf, &profile);
    apply_console_transport_prefs(&mut pf, transport);
    crate::prefs::save_prefs(&prefs_path, &pf)
}

pub fn enforce_newworld_prefs_file(id: &str) -> Result<(), String> {
    enforce_newworld_prefs_file_for_transport(id, ConsoleTransport::Sdl3)
}

// Preserve the former loader's effective view without mutating the manifest or
// prefs. Persistence of this known policy is an explicit owned migration below.
fn normalize_profile_view(profile:&mut VmProfile,prefs:Option<&crate::prefs::PrefsFile>){
    if profile.machine_target=="oldworld" && prefs.is_some_and(|p|p.get("machine")==Some("newworld")){profile.machine_target="newworld".into();}
    if profile.machine_target=="newworld" {
        if profile.graphics_policy_version<1 && profile.graphics_adapter.is_none() {if !profile.r100_graphics{profile.ati_graphics=true;}profile.graphics_policy_version=1;}
        if let Some(prefs)=prefs {
            if let Some(source)=profile.disk_paths.first().cloned().or_else(||prefs.get("disk").map(str::to_string)).or_else(||prefs.get("cdrom").map(str::to_string)){profile.disk_paths=vec![source];}
            if !profile.is_native_separate_newworld(){profile.cd_path.clear();}
        }
    }
}
fn compatible_profile_view(mut profile:VmProfile)->VmProfile{
    let prefs=crate::prefs::load_prefs(&vm_dir_for(&profile.id).join("prefs")).ok();
    normalize_profile_view(&mut profile,prefs.as_ref());profile
}

pub fn list_profiles() -> Vec<VmProfile> {
    load_manifest().into_profiles().into_iter().map(compatible_profile_view).collect()
}

pub fn get_profile(id: &str) -> Result<VmProfile, String> {
    load_manifest()
        .into_iter()
        .find(|vm| vm.id == id)
        .map(compatible_profile_view)
        .ok_or_else(|| format!("Mac '{}' not found", id))
}

pub fn verify_rom(path: &str) -> Result<RomInfo, String> {
    let data = fs::read(path).map_err(|e| format!("Cannot read ROM: {}", e))?;
    let size = data.len();

    // SheepShaver accepts multiple ROM formats: raw 4 MB, CHRP 3 MB, compressed/
    // trimmed OldWorld (~1.8 MB), and parcels-format (variable). Only reject files
    // that are clearly not ROMs (too small to be useful, or too large).
    if size < 512 * 1024 || size > 8 * 1024 * 1024 {
        return Ok(RomInfo {
            valid: false,
            name: String::new(),
            sha256: String::new(),
            status: "error".to_string(),
        });
    }

    let hash = format!("{:x}", Sha256::digest(&data));

    let known = KNOWN_ROMS.iter().find(|r| r.sha256 == hash);

    Ok(RomInfo {
        valid: true,
        name: known.map_or_else(String::new, |r| r.name.to_string()),
        sha256: hash,
        status: if known.is_some() {
            "verified".to_string()
        } else {
            "accepted".to_string()
        },
    })
}

pub(crate) fn now_timestamp() -> String {
    format!(
        "{}",
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs()
    )
}

struct GraftResult {
    combined_disk_path: String,
    installer_partition: u32,
    installed_partition: u32,
}

/// Runs `sheep media graft` to combine an install source + a target disk onto one ATA
/// device (#446/#457). `target_disk_mode` is "create" (build a blank hardfile of
/// `target_disk_size_gb` inside `vm_dir`) or "existing" (graft `target_disk_path` as-is,
/// which may itself already carry files -- not necessarily blank).
fn graft_install_target(
    source: &str,
    vm_dir: &PathBuf,
    target_disk_mode: &str,
    target_disk_size_gb: f64,
    target_disk_path: &str,
) -> Result<GraftResult, String> {
    let sheep = crate::find_sheep_cli().ok_or_else(|| {
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation \
         checkout."
            .to_string()
    })?;

    // #445: pass the size straight through to `sheep media graft --target <bytes>`
    // instead of creating the blank hardfile ourselves -- that gives the "create" mode
    // the same host-side size validation (800K..8G) and actionable error message as the
    // CLI's one-command on-ramp, rather than an unchecked file of whatever size the UI
    // happened to send.
    let target_path = if target_disk_mode == "create" {
        let size_bytes = (target_disk_size_gb * 1024.0 * 1024.0 * 1024.0) as u64;
        size_bytes.to_string()
    } else if !target_disk_path.is_empty() {
        target_disk_path.to_string()
    } else {
        return Err(
            "Target disk mode requires either 'create' or an existing target path".to_string(),
        );
    };

    let combined_path = vm_dir.join("combined.dsk");
    let output = std::process::Command::new(&sheep)
        .args(["media", "graft", source])
        .args(["--target", &target_path])
        .args(["--output", &combined_path.to_string_lossy()])
        .args(["--target-name", "Macintosh HD"])
        .args(["--json", "--force"])
        .output()
        .map_err(|e| format!("Failed to run sheep media graft: {}", e))?;

    if !output.status.success() {
        let stdout = String::from_utf8_lossy(&output.stdout);
        let stderr = String::from_utf8_lossy(&output.stderr);
        let detail = format!("{}{}", stdout, stderr).trim().to_string();
        return Err(if detail.is_empty() {
            "sheep media graft failed".to_string()
        } else {
            detail
        });
    }

    let parsed: serde_json::Value = serde_json::from_slice(&output.stdout)
        .map_err(|e| format!("Could not parse sheep media graft output: {}", e))?;
    if let Some(err) = parsed.get("error").and_then(|v| v.as_str()) {
        return Err(err.to_string());
    }
    let installer_partition = parsed
        .get("source_partition")
        .and_then(|v| v.as_u64())
        .ok_or("sheep media graft output missing source_partition")?
        as u32;
    let installed_partition = parsed
        .get("target_partition")
        .and_then(|v| v.as_u64())
        .ok_or("sheep media graft output missing target_partition")?
        as u32;

    Ok(GraftResult {
        combined_disk_path: combined_path.to_string_lossy().to_string(),
        installer_partition,
        installed_partition,
    })
}

fn available_space(path: &Path) -> Result<u64, String> {
    #[cfg(test)]
    if let Some(bytes) = *TEST_AVAILABLE_SPACE.lock().unwrap_or_else(|e| e.into_inner()) {
        return Ok(bytes);
    }
    // Validate the caller's path for NUL bytes up front, then walk up to the nearest
    // existing ancestor. Why: on a fresh first launch, `~/Library/Application Support/
    // SheepStation/VMs` does not exist until the user creates their first Mac, so calling
    // `statvfs` directly on `VMs` fails with ENOENT during read-only installer preflight.
    // Walking ancestors measures the target volume without creating directories during a
    // read-only check; if no ancestor exists (or statvfs fails with EACCES), it still fails.
    let _ = CString::new(path.as_os_str().as_bytes()).map_err(|_| {
        format!(
            "Storage path contains an unsupported NUL byte: {}",
            path.display()
        )
    })?;
    let mut probe = path;
    for candidate in path.ancestors().filter(|p| !p.as_os_str().is_empty()) {
        match fs::metadata(candidate) {
            Ok(_) => { probe = candidate; break; }
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => continue,
            // exists() hides permission and malformed-path errors as absence. Only
            // missing directories justify measuring an ancestor's volume instead.
            Err(error) => return Err(format!(
                "Could not measure available storage for {}: {}", path.display(), error
            )),
        }
    }
    let raw = CString::new(probe.as_os_str().as_bytes()).map_err(|_| {
        format!(
            "Storage path contains an unsupported NUL byte: {}",
            probe.display()
        )
    })?;
    let mut stat: libc::statvfs = unsafe { std::mem::zeroed() };
    if unsafe { libc::statvfs(raw.as_ptr(), &mut stat) } != 0 {
        return Err(format!(
            "Could not measure available storage for {}: {}",
            path.display(),
            std::io::Error::last_os_error()
        ));
    }
    Ok((stat.f_bavail as u64).saturating_mul(stat.f_frsize as u64))
}

/// Resolve a requested Fresh Install size to bytes. `None` is the default; anything outside
/// `NATIVE_SYSTEM_DISK_GIB_CHOICES` is refused rather than rounded, so a stale or hand-made
/// request cannot create an untested size.
pub fn native_system_disk_bytes_for(gib: Option<u32>) -> Result<u64, String> {
    match gib {
        None => Ok(NATIVE_SYSTEM_DISK_BYTES),
        Some(g) if NATIVE_SYSTEM_DISK_GIB_CHOICES.contains(&g) => Ok(g as u64 * GIB),
        Some(g) => Err(format!(
            "A {} GiB system disk is not offered. Choose one of: {} GiB.",
            g,
            NATIVE_SYSTEM_DISK_GIB_CHOICES
                .iter()
                .map(|c| c.to_string())
                .collect::<Vec<_>>()
                .join(", ")
        )),
    }
}

fn check_native_system_capacity(available: u64, size_bytes: u64) -> Result<(), String> {
    let required = size_bytes + NATIVE_SYSTEM_DISK_HEADROOM_BYTES;
    if available < required {
        return Err(format!(
            "The {:.2} GiB Mac OS system disk can consume its full logical size. SheepStation also reserves 0.25 GiB for logs and safe completion, but only {:.2} GiB is available. Free space or choose a smaller disk before creating this Mac.",
            size_bytes as f64 / GIB as f64,
            available as f64 / GIB as f64
        ));
    }
    Ok(())
}

pub fn native_system_capacity_summary(size_bytes: u64) -> Result<String, String> {
    let library = vm_library_dir();
    let available = available_space(&library)?;
    check_native_system_capacity(available, size_bytes)?;
    Ok(format!(
        "System disk: {:.2} GiB logical, initially sparse, up to {:.2} GiB physical allocation; {:.2} GiB host space available after reserving 0.25 GiB safety headroom.",
        size_bytes as f64 / GIB as f64,
        size_bytes as f64 / GIB as f64,
        available.saturating_sub(NATIVE_SYSTEM_DISK_HEADROOM_BYTES) as f64 / GIB as f64
    ))
}

pub const SYSTEM_DISK_PREFORMATTED: &str = "preformatted";
pub const SYSTEM_DISK_BLANK: &str = "blank";

pub struct CreatedSystemDisk {
    pub path: String,
    pub format: String,
}

#[derive(Debug, Deserialize)]
struct MediaCreateResult {
    path: String,
    format: String,
    #[serde(rename = "fallbackReason")]
    fallback_reason: Option<String>,
}

fn native_system_disk_size_arg(size_bytes: u64) -> String {
    // Derived, not written again. A literal here was once the size that ACTUALLY made the disk
    // while the constant merely described it, so raising the constant changed the documentation
    // and nothing else -- caught by a test comparing the created file against it. Whole GiB only
    // (every choice is); MiB keeps any other value exact rather than truncated.
    if size_bytes % GIB == 0 {
        format!("{}G", size_bytes / GIB)
    } else {
        format!("{}M", size_bytes / (1024 * 1024))
    }
}

fn command_detail(output: &std::process::Output, fallback: &str) -> String {
    let detail = format!(
        "{}{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    )
    .trim()
    .to_string();
    if detail.is_empty() {
        fallback.to_string()
    } else {
        detail
    }
}

fn create_native_system_disk(
    vm_dir: &Path,
    installer: &str,
    size_bytes: u64,
    mac_name: &str,
) -> Result<CreatedSystemDisk, String> {
    let available = available_space(vm_dir)?;
    check_native_system_capacity(available, size_bytes)?;
    let sheep = crate::find_sheep_cli().ok_or_else(|| {
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string()
    })?;
    create_native_system_disk_with(Path::new(&sheep), vm_dir, installer, size_bytes, mac_name)
}

/// Make a Fresh Install's system disk: pre-formatted from the user's installer when possible
/// (#2640), otherwise today's blank disk.
///
/// `sheep media create --preformat-from` already falls back to blank on any builder failure and
/// honours the `NS_PREFORMAT_SYSTEM_DISK=0` rollback (inherited from this process's environment).
/// This second fallback covers the launcher itself failing (a crash, an older bundled launcher
/// without the flag, unreadable JSON): the blank path below is exactly the pre-#2640 command, so
/// pre-formatting can never be the reason a Mac cannot be created. It does NOT prove the
/// pre-formatted disk will install or boot; that is the golden journey's job.
///
/// #2653: the file and (pre-formatted only) the volume are named after the Mac. The launcher
/// sanitises the volume name itself; a blank disk is named by Drive Setup, so only the file
/// name applies to it.
fn create_native_system_disk_with(
    sheep: &Path,
    vm_dir: &Path,
    installer: &str,
    size_bytes: u64,
    mac_name: &str,
) -> Result<CreatedSystemDisk, String> {
    let target = vm_dir.join(system_disk_file_name_for(mac_name));
    let target_string = target.to_string_lossy().into_owned();
    // The same size goes to the pre-format attempt and to the blank fallback below, so a
    // fallback can never quietly hand the user a different-sized disk than they chose.
    let size = native_system_disk_size_arg(size_bytes);
    if !installer.is_empty() {
        let attempt = std::process::Command::new(sheep)
            .args(["media", "create", &target_string, "--size", &size, "--force"])
            .args(["--preformat-from", installer, "--json"])
            .args(["--volume-name", mac_name])
            .output();
        match attempt {
            Ok(output) if output.status.success() => {
                match serde_json::from_slice::<MediaCreateResult>(&output.stdout) {
                    Ok(result) if result.format == SYSTEM_DISK_PREFORMATTED
                        || result.format == SYSTEM_DISK_BLANK =>
                    {
                        if let Some(reason) = &result.fallback_reason {
                            eprintln!("[siliconsheep] system disk: blank (pre-format fallback: {})", reason);
                        } else {
                            eprintln!("[siliconsheep] system disk: pre-formatted from the installer");
                        }
                        return Ok(CreatedSystemDisk { path: result.path, format: result.format });
                    }
                    _ => eprintln!(
                        "[siliconsheep] system disk: unreadable pre-format result; creating a blank disk: {}",
                        command_detail(&output, "no output")
                    ),
                }
            }
            Ok(output) => eprintln!(
                "[siliconsheep] system disk: pre-format attempt failed; creating a blank disk: {}",
                command_detail(&output, "no output")
            ),
            Err(error) => eprintln!(
                "[siliconsheep] system disk: pre-format attempt did not run; creating a blank disk: {}",
                error
            ),
        }
    }
    let output = std::process::Command::new(sheep)
        .args(["media", "create", &target_string, "--size", &size, "--force"])
        .output()
        .map_err(|e| format!("Failed to create the standalone system disk: {}", e))?;
    if !output.status.success() {
        return Err(command_detail(&output, "sheep media create failed"));
    }
    Ok(CreatedSystemDisk {
        path: target_string,
        format: SYSTEM_DISK_BLANK.to_string(),
    })
}

#[derive(Debug, Serialize, Deserialize)]
pub struct SystemDiskPreformatCheck {
    pub ready: bool,
    pub reason: Option<String>,
}

/// Whether a Fresh Install from `installer` will get a pre-formatted disk (#2640), for the
/// wizard's Review line. Reads and verifies the installer only; a later build can still fall
/// back, which the Console then reports from the Mac's recorded `system_disk_format`.
pub fn check_system_disk_preformat(installer: &str) -> SystemDiskPreformatCheck {
    let Some(sheep) = crate::find_sheep_cli() else {
        return SystemDiskPreformatCheck { ready: false, reason: Some("launcher not found".into()) };
    };
    match std::process::Command::new(sheep)
        .args(["media", "preformat-check", installer, "--json"])
        .output()
    {
        Ok(output) if output.status.success() => serde_json::from_slice(&output.stdout)
            .unwrap_or(SystemDiskPreformatCheck {
                ready: false,
                reason: Some("unreadable pre-format check".into()),
            }),
        Ok(output) => SystemDiskPreformatCheck {
            ready: false,
            reason: Some(command_detail(&output, "pre-format check failed")),
        },
        Err(error) => SystemDiskPreformatCheck { ready: false, reason: Some(error.to_string()) },
    }
}

fn inspect_native_system_disk(path: &Path) -> Result<MediaInspection, String> {
    let sheep = crate::find_sheep_cli().ok_or_else(|| {
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string()
    })?;
    let output = std::process::Command::new(sheep)
        .args(["media", "inspect"])
        .arg(path)
        .arg("--json")
        .output()
        .map_err(|e| format!("Could not inspect the system disk: {}", e))?;
    let detail = String::from_utf8_lossy(&output.stdout);
    if !output.status.success() {
        let stderr = String::from_utf8_lossy(&output.stderr);
        return Err(format!(
            "This is not a supported NewWorld system disk: {}",
            if detail.trim().is_empty() {
                stderr.trim()
            } else {
                detail.trim()
            }
        ));
    }
    let info: MediaInspection = serde_json::from_slice(&output.stdout)
        .map_err(|e| format!("Could not decode the system-disk inspection: {}", e))?;
    if info.kind != "apm-ata"
        || !info.ata_ready
        || !info.has_ata_driver
        || info.partition_index.is_none()
        || info.partition_locked != Some(false)
    {
        return Err(
            "Import requires a writable ATA/APM system disk with Apple_Driver_ATA and a bootable Apple_HFS partition. Optical media, bare HFS volumes, locked installer images, and malformed maps are refused."
                .to_string(),
        );
    }
    Ok(info)
}

fn inspect_exchange_disk(path: &Path) -> Result<MediaInspection, String> {
    let sheep = crate::find_sheep_cli().ok_or_else(|| {
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string()
    })?;
    let output = std::process::Command::new(sheep)
        .args(["media", "inspect"])
        .arg(path)
        .arg("--json")
        .output()
        .map_err(|e| format!("Could not inspect the exchange disk: {}", e))?;
    if !output.status.success() {
        let detail = format!(
            "{}{}",
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
        return Err(format!(
            "The managed exchange disk is not usable ATA/APM HFS media: {}",
            detail.trim()
        ));
    }
    let info: MediaInspection = serde_json::from_slice(&output.stdout)
        .map_err(|e| format!("Could not decode the exchange-disk inspection: {}", e))?;
    let supported_ata_media =
        (info.kind == "apm-ata" && info.ata_ready) || info.kind == "apm-hfsplus-ata";
    if !supported_ata_media
        || !info.has_ata_driver
        || info.partition_index.is_none()
        || info.partition_locked != Some(false)
    {
        return Err(
            "The managed exchange disk must be a writable ATA/APM HFS+ or HFS volume with Apple_Driver_ATA."
                .to_string(),
        );
    }
    Ok(info)
}

pub fn import_plan(path: &str) -> Result<ImportPlan, String> {
    let source = PathBuf::from(path);
    let info = inspect_native_system_disk(&source)?;
    let canonical = PathBuf::from(&info.path);
    let metadata = fs::metadata(&canonical)
        .map_err(|e| format!("Could not inspect {}: {}", canonical.display(), e))?;
    if metadata.len() != info.size {
        return Err("The system disk changed while it was being inspected; try again when no other app is using it".to_string());
    }
    let allocated = allocated_bytes(&canonical)?;
    let available = available_space(&vm_library_dir())?;
    let required = info.size.saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    Ok(ImportPlan {
        disk_name: canonical
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned(),
        volume: info.volume,
        logical_bytes: info.size,
        allocated_bytes: allocated,
        available_bytes: available,
        worst_case_additional_bytes: info.size,
        safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
        requires_large_confirmation: info.size >= LARGE_BACKUP_BYTES,
        can_complete_safely: available >= required,
    })
}

/// Clear BSD `UF_IMMUTABLE` (macOS Finder's "Locked" checkbox) on a VM-owned
/// staging copy while leaving all other BSD flags intact. Never call this on a
/// user-selected import source: only the VM's cloned/copied stage is touched.
#[cfg(target_os = "macos")]
fn clear_user_immutable_flag(path: &Path) -> Result<(), String> {
    let raw = CString::new(path.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    let mut stat: libc::stat = unsafe { std::mem::zeroed() };
    if unsafe { libc::stat(raw.as_ptr(), &mut stat) } != 0 {
        return Err(std::io::Error::last_os_error().to_string());
    }
    if stat.st_flags & libc::UF_IMMUTABLE != 0 {
        let cleared = stat.st_flags & !libc::UF_IMMUTABLE;
        if unsafe { libc::chflags(raw.as_ptr(), cleared) } != 0 {
            return Err(std::io::Error::last_os_error().to_string());
        }
    }
    Ok(())
}

#[cfg(not(target_os = "macos"))]
fn clear_user_immutable_flag(_path: &Path) -> Result<(), String> {
    Ok(())
}

/// Remove an abandoned import staging file. On APFS, `clonefile(2)` copies
/// `UF_IMMUTABLE` onto the stage; unlocking first ensures error cleanup never
/// strands `.system.dsk.importing` (or `.removable.dsk.importing`) with EPERM.
fn remove_staged_import_file(path: &Path) {
    let _ = clear_user_immutable_flag(path);
    let _ = fs::remove_file(path);
}

fn import_native_system_disk(
    source_path: &str,
    vm_dir: &Path,
    confirmed_full_copy: bool,
) -> Result<(String, SystemDiskImport), String> {
    let plan = import_plan(source_path)?;
    if !plan.can_complete_safely {
        return Err(format!(
            "Import can require {:.2} GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before importing.",
            plan.worst_case_additional_bytes as f64 / 1073741824.0,
            plan.available_bytes as f64 / 1073741824.0
        ));
    }
    if plan.requires_large_confirmation && !confirmed_full_copy {
        return Err(
            "This large logical disk requires explicit confirmation before import".to_string(),
        );
    }

    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not resolve the source disk: {}", e))?;
    let staged = vm_dir.join(".system.dsk.importing");
    let destination = vm_dir.join("system.dsk");
    if source == destination || source.starts_with(vm_dir) {
        return Err("The import source must be outside the new Mac's managed bundle".to_string());
    }
    let source_sha256 = disk_sha256(&source)?;
    let copy_method = match copy_or_clone(&source, &staged, confirmed_full_copy) {
        Ok(method) => method,
        Err(error) => {
            // fs::copy may leave a partial destination when a read, write, or capacity failure
            // occurs. Remove it now so an interrupted import is not mistaken for retained media
            // and does not consume VM-bundle space until a later retry happens to clean it.
            remove_staged_import_file(&staged);
            return Err(error);
        }
    };
    let result = (|| {
        if fs::metadata(&staged).map_err(|e| e.to_string())?.len() != plan.logical_bytes {
            return Err(
                "The managed copy has a different logical size from its source".to_string(),
            );
        }
        if disk_sha256(&staged)? != source_sha256 {
            return Err("The managed copy failed SHA-256 verification".to_string());
        }
        if disk_sha256(&source)? != source_sha256 {
            return Err(
                "The source disk changed during import; the incomplete managed copy was discarded"
                    .to_string(),
            );
        }
        inspect_native_system_disk(&staged)?;
        // Clone/copy retains the original's read-only mode (and on APFS, BSD flags such
        // as UF_IMMUTABLE from Finder's "Locked" checkbox). Unlock and make writable only
        // the owned stage, then prove the writable backend contract before publishing it.
        clear_user_immutable_flag(&staged)
            .map_err(|e| format!("Could not unlock the Mac-owned system copy: {}", e))?;
        let mut permissions = fs::metadata(&staged).map_err(|e| e.to_string())?.permissions();
        permissions.set_mode(permissions.mode() | 0o200);
        fs::set_permissions(&staged, permissions)
            .map_err(|e| format!("Could not make the Mac-owned system copy writable: {}", e))?;
        OpenOptions::new().read(true).write(true).open(&staged)
            .map_err(|e| format!("The Mac-owned system copy is not writable: {}", e))?;
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the managed system disk: {}", e))?;
        Ok(())
    })();
    if let Err(error) = result {
        remove_staged_import_file(&staged);
        return Err(error);
    }
    Ok((
        destination.to_string_lossy().into_owned(),
        SystemDiskImport {
            source_path: source.to_string_lossy().into_owned(),
            source_sha256,
            logical_bytes: plan.logical_bytes,
            allocated_bytes: plan.allocated_bytes,
            copy_method,
            volume: plan.volume,
            imported_at: now_timestamp(),
        },
    ))
}

pub fn create_profile(req: &CreateVmRequest) -> Result<VmProfile, String> {
    // The installer keeps the established 256 MB shape. Other memory choices are
    // admitted only after installation, when its disk ROM can be authenticated.
    if req.machine_target == "newworld" && req.ram_mb != 256 {
        return Err("Create this Mac with 256 MB. After installing Mac OS 9.2.2, choose another size in Mac Memory.".into());
    }
    if req.machine_target == "oldworld" && req.disk_mode == "existing" {
        require_reference_not_foreign("", Path::new(&req.disk_path))?;
    }
    if req.machine_target != "oldworld" && req.machine_target != "newworld" {
        return Err("Target system must be 'oldworld' or 'newworld'".to_string());
    }
    if let Some(choice) = req.sheepssl.as_deref() {
        parse_sheepssl_choice(choice)?;
    }
    // Fail before copying gigabytes. save_manifest_checked would refuse at the end anyway and the
    // bundle would be rolled back, but a damaged library is exactly when the user is most likely
    // to be told "create a Mac" -- so say no while it is still cheap.
    ensure_manifest_readable()?;
    let resolved_storage = resolved_newworld_storage_topology(req)?;
    let uses_native_storage = resolved_storage == Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1);
    let uses_legacy_combined = resolved_storage == Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1);
    let imports_native_system = req.machine_target == "newworld"
        && uses_native_storage
        && req.target_disk_mode == "existing";
    if req.machine_target == "newworld"
        && !imports_native_system
        && (req.disk_mode != "existing" || req.disk_path.is_empty())
    {
        return Err(
            "NewWorld requires an existing bootable HFS, APM, or Mac OS ISO image".to_string(),
        );
    }
    if req.machine_target == "newworld"
        && uses_native_storage
        && req.target_disk_mode != "create"
        && req.target_disk_mode != "existing"
    {
        return Err(
            "Native NewWorld storage must create a new system disk or import an existing one."
                .to_string(),
        );
    }
    if imports_native_system && req.target_disk_path.is_empty() {
        return Err("Choose the existing NewWorld system disk to import".to_string());
    }
    let unavailable = native_nvram_unavailable_reason(
        &req.machine_target,
        uses_native_storage,
        Some(&req.os_target),
        !req.rom_override.is_empty(),
        req.media_rom.as_ref().map(|rom| rom.family.as_str()),
    );
    if req.install_unclassic && (unavailable.is_some() || req.target_disk_mode != "create" || req.os_target != "macos922") {
        return Err("UnClassic requires a fresh Mac OS 9.2.2 installation with its original ROM.".into());
    }
    let wants_native_nvram = match (req.native_nvram, unavailable) {
        (Some(true), Some(reason)) => {
            return Err(format!("Remember PRAM settings is unavailable for this Mac: {reason}"))
        }
        (Some(choice), _) => choice,
        // Default-on only where it is qualified; an ineligible default silently stays off.
        (None, unavailable) => unavailable.is_none(),
    };
    let mut vms = load_manifest();
    let id = make_vm_id(&req.name);

    let library = vm_library_dir();
    let vm_dir = library.join(&id);
    // Creation can run on a worker thread. Only an exclusive mkdir
    // establishes that this attempt owns the new bundle for rollback.
    fs::create_dir_all(&library).map_err(|e| format!("Failed to create Mac library: {e}"))?;
    fs::create_dir(&vm_dir).map_err(|e| format!("Could not allocate a unique Mac bundle: {e}"))?;

    let mut disk_paths = Vec::new();
    let mut installer_partition = None;
    let mut installed_partition = None;
    let mut storage_topology = None;
    let mut installer_media = None;
    let mut system_disk = None;
    let mut newworld_boot_role = None;
    let newworld_boot_detail = None;
    let mut system_disk_import = None;
    let mut system_disk_format = None;
    let mut system_disk_bytes = None;

    if req.machine_target == "newworld" {
        if uses_native_storage {
            let imported = req.target_disk_mode == "existing";
            let target_result = if imported {
                import_native_system_disk(&req.target_disk_path, &vm_dir, req.confirmed_full_copy)
                    .map(|(target, provenance)| {
                        system_disk_import = Some(provenance);
                        target
                    })
            } else {
                native_system_disk_bytes_for(req.system_disk_gib)
                    .and_then(|size_bytes| {
                        create_native_system_disk(&vm_dir, &req.disk_path, size_bytes, &req.name)
                            .map(|created| (created, size_bytes))
                    })
                    .map(|(created, size_bytes)| {
                        system_disk_format = Some(created.format);
                        system_disk_bytes = Some(size_bytes);
                        created.path
                    })
            };
            let target = match target_result {
                Ok(target) => target,
                Err(error) => {
                    let _ = fs::remove_dir_all(&vm_dir);
                    return Err(error);
                }
            };
            disk_paths.push(target.clone());
            storage_topology = Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string());
            installer_media = if imported {
                None
            } else {
                // #3013: only a newly installed 9.2.2 Mac gets the pending
                // receipt that authorizes the automatic setting edit after boot.
                if crate::software_update::journey_target_is_922(Some(&req.os_target), None) {
                    if let Err(error) = crate::software_update::save_receipt(
                        &vm_dir, &crate::software_update::pending_journey_receipt(&now_timestamp()))
                    {
                        let _ = fs::remove_dir_all(&vm_dir);
                        return Err(error);
                    }
                }
                Some(req.disk_path.clone())
            };
            system_disk = Some(target);
            newworld_boot_role = Some(if imported {
                NEWWORLD_BOOT_TARGET_PENDING.to_string()
            } else {
                NEWWORLD_BOOT_INSTALLER.to_string()
            });
        } else if uses_legacy_combined {
            // Installer + fresh-target-disk on-ramp (#446/#457): combine the source and
            // target onto ONE persistent ATA device via `sheep media graft`, and switch this
            // VM to the persistent (non-disposable) boot path -- see active_boot_partition.
            let graft = graft_install_target(
                &req.disk_path,
                &vm_dir,
                &req.target_disk_mode,
                req.target_disk_size_gb,
                &req.target_disk_path,
            )?;
            disk_paths.push(graft.combined_disk_path);
            installer_partition = Some(graft.installer_partition);
            installed_partition = Some(graft.installed_partition);
            storage_topology = Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string());
        } else {
            // This is a source image, not a guest-writable disk. `sheep boot --media`
            // makes the disposable ATA wrapper/copy for every run and never mutates it.
            disk_paths.push(req.disk_path.clone());
        }
    } else if req.disk_mode == "create" {
        let size_bytes = (req.disk_size_gb * 1024.0 * 1024.0 * 1024.0) as u64;
        let disk_path = vm_dir.join("disk.dsk");
        let file =
            fs::File::create(&disk_path).map_err(|e| format!("Failed to create disk: {}", e))?;
        file.set_len(size_bytes)
            .map_err(|e| format!("Failed to set disk size: {}", e))?;
        disk_paths.push(disk_path.to_string_lossy().to_string());
    } else if !req.disk_path.is_empty() {
        disk_paths.push(req.disk_path.clone());
    }

    let mut prefs = String::new();
    if req.machine_target == "newworld" {
        prefs.push_str("rom @asset:rom-newworld@\n");
    } else {
        prefs.push_str(&format!("rom {}\n", req.rom_path));
    }
    prefs.push_str(&format!("ramsize {}M\n", req.ram_mb));
    prefs.push_str(&format!("screen {}\n", req.screen));
    prefs.push_str(&format!("title {}\n", display_title(&req.name)));
    prefs.push_str("mousegrabscale 150\n");
    if req.machine_target == "newworld" {
        prefs.push_str("machine newworld\n");
        prefs.push_str("bootdriver -62\n");
        // A newly created SheepStation VM uses SLiRP/NAT, which cannot carry
        // AppleTalk. Avoid spending six 500 ms windows looking for a router
        // that this backend can never expose. Do this only at creation time:
        // an older or imported VM with no preference inherits the emulator's
        // current global default, while an explicit compatibility choice remains
        // untouched for VDE or physical AppleTalk networks.
        prefs.push_str("fastappletalk true\n");
        // Full mode availability is seeded at creation; normalization must not
        // retrofit a missing policy into an unrelated prefs file. Exact Rage128Ps
        // is the managed Mac OS 9.2.2 product default. Its live driver supplies
        // the resize catalogue; existing profiles retain their stored choice.
        prefs.push_str("dynamic_resize true\n");
        prefs.push_str("video_mode_list full\n");
        prefs.push_str("hardcursor true\n");
    } else {
        for disk in &disk_paths {
            prefs.push_str(&format!("disk {}\n", disk));
        }
    }
    if req.machine_target == "oldworld" && !req.cd_path.is_empty() {
        prefs.push_str(&format!("cdrom {}\n", req.cd_path));
        prefs.push_str("bootdriver -62\n");
    }
    prefs.push_str("ether slirp\n");
    // Sound on. It was off, and nothing said so or said why -- a reviewer who wanted to play
    // Marathon found a settings page whose only control read "Sound: Disabled".
    prefs.push_str("nosound false\n");
    prefs.push_str("noclipboard false\n");
    // SheepSSL (#3757): a new Mac is on Automatic (no key) unless the request pins a choice,
    // which app-launched e2e lanes do because the launch scrubs NS_SHEEPSSL.
    if let Some(choice) = req.sheepssl.as_deref() {
        let mut pinned = crate::prefs::PrefsFile::parse("");
        apply_sheepssl_choice(&mut pinned, choice);
        prefs.push_str(&pinned.serialize());
    }
    // The Unix emulator defaults an absent ExtFS preference to the host root.
    // New VMs start disconnected; an explicit user selection replaces this line.
    prefs.push_str("extfs false\n");

    let create_transport = ConsoleTransport::resolve(
        std::env::var("NS_CONSOLE_TRANSPORT").ok().as_deref(),
        None,
    );

    if req.machine_target == "newworld" {
        let mut pf = crate::prefs::PrefsFile::parse(&prefs);
        normalize_newworld_prefs(&mut pf);
        apply_console_transport_prefs(&mut pf, create_transport);
        if let Some(binding) = &req.media_rom {
            pf.set("rom", &binding.path);
        }
        if uses_native_storage {
            pf.set("nocdrom", "true");
        }
        prefs = pf.serialize();
    }

    let prefs_path = vm_dir.join("prefs");
    let mut f = match fs::File::create(&prefs_path) {
        Ok(file) => file,
        Err(error) => {
            let _ = fs::remove_dir_all(&vm_dir);
            return Err(format!("Failed to write prefs: {}", error));
        }
    };
    if let Err(error) = f.write_all(prefs.as_bytes()) {
        let _ = fs::remove_dir_all(&vm_dir);
        return Err(format!("Failed to write prefs: {}", error));
    }

    let (startup_sound, startup_sound_name) = match install_default_startup_sound(&vm_dir) {
        Ok(installed) => (Some(installed.0), Some(installed.1)),
        Err(error) => {
            // A new Mac must never claim the selected default while silently lacking its bytes.
            // The directory is not manifest-visible yet, so rolling the whole creation back is
            // both safer and more truthful than publishing a partially configured profile.
            let _ = fs::remove_dir_all(&vm_dir);
            return Err(error);
        }
    };

    // Explicit new-device transition, under this unpublished bundle's own lease. The
    // lease is held until the manifest publication below, then only closed (never
    // LOCK_UN; see TransitionLease). The app writes the typed creation intent only; the
    // engine creates and verifies the formatted genesis Store on first launch, so the
    // guest authors its own PRAM/NVRAM defaults (no host-seeded bytes).
    let (native_nvram_device, _creation_lease) = if wants_native_nvram {
        match begin_native_nvram_device(&vm_dir) {
            Ok((id, lease)) => (Some(id), Some(lease)),
            Err(error) => {
                // The bundle is not manifest-visible and holds no engine artifact yet, so
                // rolling the whole unpublished creation back is the existing create policy.
                let _ = fs::remove_dir_all(&vm_dir);
                return Err(error);
            }
        }
    } else {
        (None, None)
    };

    let machine_type = if req.machine_target == "newworld" {
        match req.machine_type.as_deref() {
            Some(val) => crate::machine_type::parse_setting(val)?,
            None => Some(crate::machine_type::AUTO.to_string()),
        }
    } else {
        None
    };

    // Finish verification before publishing the Mac. A failed runtime
    // install rolls back only this newly prepared bundle.
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&vm_dir);
    let unclassic = if req.install_unclassic {
        match crate::unclassic_mac::install() {
            Ok(installation) if cleanup.as_ref().is_some_and(|w| w.unchanged()) => Some(installation),
            Ok(_) => return Err("The Mac folder changed during installation. Its files have been preserved.".into()),
            Err(error) => {
                if cleanup.as_ref().is_some_and(|w| w.unchanged()) {
                    let _ = fs::remove_dir_all(&vm_dir);
                }
                return Err(error);
            }
        }
    } else { None };
    let profile = VmProfile {
        unclassic,
        id,
        name: req.name.clone(),
        rom_path: req.rom_path.clone(),
        rom_override: (req.machine_target == "newworld" && !req.rom_override.is_empty())
            .then(|| req.rom_override.clone()),
        media_rom: req.media_rom.clone(),
        ram_mb: req.ram_mb,
        disk_paths,
        cd_path: req.cd_path.clone(),
        screen: req.screen.clone(),
        shared_disk_warning: None,
        os_version: None,
        os_target: if req.os_target.is_empty() {
            None
        } else {
            Some(req.os_target.clone())
        },
        machine_target: req.machine_target.clone(),
        ati_graphics: false,
        graphics_adapter: (req.machine_target == "newworld")
            .then(|| "sheepstation".to_string()),
        graphics_choice_remembered: req.machine_target == "newworld",
        r100_graphics: false,
        graphics_policy_version: 1,
        graphics_adapter_screens: std::collections::BTreeMap::new(),
        seamless: false,
        microphone_enabled: false,
        microphone_device: None,
        camera_enabled: false,
        camera_device: None,
        hosted_opengl: false,
        host_3d_backend: None,
        disk_transfer_mode: None,
        auto_confirm_repair: None,
        printer_open_preview: None,
        guest_virtual_memory: None,
        system_architecture: None,
        machine_type,
        newclassic_snapshot: None,
        description: None,
        created_at: Some(now_timestamp()),
        last_booted: None,
        last_modified: Some(now_timestamp()),
        installer_partition,
        installed_partition,
        active_boot_partition: installer_partition,
        storage_topology,
        installer_media,
        system_disk,
        runtime_optical_media: None,
        exchange_disk: None,
        exchange_disk_kind: None,
        exchange_disk_import: None,
        newworld_boot_role,
        newworld_boot_detail,
        system_disk_import,
        system_disk_format,
        system_disk_bytes,
        startup_sound,
        startup_sound_name,
        writable_volumes: Vec::new(),
        native_nvram_device,
        native_nvram_disabled: false,
        guest_tools_seen: None,
        guest_tools_installed: None,
        guest_tools_prompt_dismissed: false,
        console_transport: None,
    };

    vms.push(profile.clone());
    if let Err(error) = save_manifest_checked(&vms) {
        if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) { let _ = fs::remove_dir_all(&vm_dir); }
        return Err(error.into());
    }

    Ok(profile)
}

/// The native NVRAM wire admits only the exact universal v02.28 ROM (NVRAM-NATIVE-WIRE.md),
/// and S3-S5 (#2681) qualified it only on native-separate Mac OS 9.2.2 storage. Refuse
/// everything else BEFORE a bundle exists, so an ineligible request leaves no trace.
/// The ROM must be the boot media's own discovered binding: an override file is a user
/// assertion this cheap check cannot equate with the media contract the engine admits.
/// This does not certify the ROM bytes; the engine's exact-ROM admission still decides.
pub fn native_nvram_unavailable_reason(
    machine_target: &str,
    uses_native_storage: bool,
    os_target: Option<&str>,
    rom_override: bool,
    media_rom_family: Option<&str>,
) -> Option<&'static str> {
    if machine_target != "newworld" {
        return Some("it is available only for Mac OS 9.2.2 Macs.");
    }
    if !uses_native_storage {
        return Some("it needs a Mac with its own system disk.");
    }
    if crate::native_target::NativeTarget::declared(os_target)
        != Ok(crate::native_target::NativeTarget::MacOs922)
    {
        return Some("it is available only for Mac OS 9.2.2.");
    }
    if rom_override || media_rom_family != Some("v02.28") {
        return Some("it needs the Mac OS 9.2.2 ROM from the installer or disk, not a custom ROM.");
    }
    None
}

/// The same eligibility for an existing Mac (Settings / status).
pub fn profile_native_nvram_unavailable_reason(profile: &VmProfile) -> Option<&'static str> {
    native_nvram_unavailable_reason(
        &profile.machine_target,
        profile.is_native_separate_newworld(),
        profile.os_target.as_deref(),
        profile.rom_override.as_deref().is_some_and(|rom| !rom.is_empty()),
        profile.media_rom.as_ref().map(|rom| rom.family.as_str()),
    )
}

/// Status for the Settings switch. `retained` means a device exists (its store is kept
/// even while Off); `unavailable` names why On cannot be chosen for a Mac without one.
#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct NativeNvramStatus {
    pub on: bool,
    pub retained: bool,
    pub unavailable: Option<String>,
}

pub fn native_nvram_status(profile: &VmProfile) -> NativeNvramStatus {
    let retained = profile.native_nvram_device.is_some();
    NativeNvramStatus {
        on: retained && !profile.native_nvram_disabled,
        retained,
        unavailable: (!retained)
            .then(|| profile_native_nvram_unavailable_reason(profile))
            .flatten()
            .map(str::to_string),
    }
}

/// The per-Mac "Remember PRAM settings" switch (#2681). The caller must have checked the
/// Mac is not running; `lock_storage` independently refuses while an emulator holds the
/// lease (a running Mac's child inherits it), so a live store is never re-bound.
///
/// * Off -> On, no device yet (a legacy Mac): a NEW device. Nothing is imported from the
///   legacy PRAM file (S5 arm D); Mac OS writes its own factory defaults on next start.
///   A namespace that exists without a binding is unknown state and refuses unchanged.
/// * Off -> On, retained device: clears the Off flag; the same store is used again.
///   Launch admission still validates it and refuses (with the remedy) if it is damaged.
/// * On -> Off: records Off only. The store is retained byte-for-byte; nothing is deleted.
///
/// Ordering for a new device: the intent is created first, then one manifest save binds
/// it. A failed save leaves an unbound namespace, which every launch and a retried On
/// refuse rather than adopt; this is a stated limit, not silent recovery.
pub fn set_native_nvram(id: &str, on: bool) -> Result<VmProfile, String> {
    let lease = lock_storage(id)?;
    let profile = get_profile(id)?;
    let bundle = vm_dir_for(id);
    match (on, profile.native_nvram_device.is_some()) {
        (true, true) => {
            if profile.native_nvram_disabled {
                crate::nvram_ownership::require_settled_bundle(&bundle, "turn on Remember PRAM settings")?;
                update_metadata(id, |vm| vm.native_nvram_disabled = false)?;
            }
        }
        (true, false) => {
            if let Some(reason) = profile_native_nvram_unavailable_reason(&profile) {
                return Err(format!("Remember PRAM settings is unavailable for this Mac: {reason}"));
            }
            crate::nvram_ownership::require_legacy_bundle(&bundle, "turn on Remember PRAM settings")?;
            let journal = lease
                .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
                .map_err(|e| format!("Could not create this Mac's NVRAM device: {e}"))?;
            let device = journal.identity.id.as_str().to_string();
            update_metadata(id, |vm| {
                vm.native_nvram_device = Some(device);
                vm.native_nvram_disabled = false;
            })?;
        }
        (false, true) => {
            if !profile.native_nvram_disabled {
                update_metadata(id, |vm| vm.native_nvram_disabled = true)?;
            }
        }
        (false, false) => {}
    }
    drop(lease);
    get_profile(id)
}

fn begin_native_nvram_device(
    vm_dir: &Path,
) -> Result<(String, crate::nvram_ownership::TransitionLease), String> {
    let lease = crate::nvram_ownership::TransitionLease::acquire(vm_dir)
        .map_err(|e| format!("Could not reserve this Mac's NVRAM: {e}"))?;
    let journal = lease
        .begin_new_device(vm_dir, crate::nvram_ownership::CONTEXT_DIGEST)
        .map_err(|e| format!("Could not create this Mac's NVRAM device: {e}"))?;
    Ok((journal.identity.id.as_str().to_string(), lease))
}

pub fn import_from_prefs_file(prefs_path: &str, name: &str) -> Result<VmProfile, String> {
    let mut pf = crate::prefs::load_prefs(std::path::Path::new(prefs_path))?;
    let is_newworld = pf.get("machine") == Some("newworld");

    let rom_path = pf.get("rom").unwrap_or("").to_string();
    let ram_mb = pf
        .get_int("ramsize")
        .map(|v| (v / (1024 * 1024)) as u32)
        .unwrap_or(256);
    let screen = pf.get("screen").unwrap_or("win/800/600").to_string();
    let mut disk_paths: Vec<String> = pf.get_all("disk").iter().map(|s| s.to_string()).collect();
    let mut cd_path = pf.get("cdrom").unwrap_or("").to_string();
    if is_newworld {
        let source = disk_paths.first().cloned().or_else(|| {
            if cd_path.is_empty() {
                None
            } else {
                Some(cd_path.clone())
            }
        });
        disk_paths = source.into_iter().collect();
        cd_path.clear();
        normalize_newworld_prefs(&mut pf);
        pf.set("dynamic_resize", "false");
    }
    let import_transport = ConsoleTransport::resolve(
        std::env::var("NS_CONSOLE_TRANSPORT").ok().as_deref(),
        None,
    );
    apply_console_transport_prefs(&mut pf, import_transport);
    for path in &disk_paths { require_reference_not_foreign("", Path::new(path))?; }
    pf.set("title", &display_title(name));

    let mut vms = load_manifest();
    let id = make_vm_id(name);
    let vm_dir = vm_library_dir().join(&id);
    fs::create_dir_all(&vm_dir).map_err(|e| format!("Failed to create Mac directory: {}", e))?;

    // OldWorld imports preserve the original file. NewWorld imports migrate to one
    // manifest-owned media source and a profile-owned prefs template.
    let dest_prefs = vm_dir.join("prefs");
    crate::prefs::save_prefs(&dest_prefs, &pf)?;

    let profile = VmProfile {
        id,
        name: name.to_string(),
        rom_override: (is_newworld && !rom_path.is_empty() && !rom_path.starts_with("@asset:"))
            .then(|| rom_path.clone()),
        rom_path,
        media_rom: None,
        ram_mb,
        disk_paths,
        cd_path,
        screen,
        shared_disk_warning: None,
        os_version: None,
        os_target: None,
        machine_target: if is_newworld {
            "newworld".to_string()
        } else {
            "oldworld".to_string()
        },
        ati_graphics: is_newworld,
        graphics_adapter: None,
        graphics_choice_remembered: false,
        r100_graphics: false,
        graphics_policy_version: 1,
        graphics_adapter_screens: std::collections::BTreeMap::new(),
        seamless: pf.get_bool("seamless").unwrap_or(false),
        microphone_enabled: pf.get_bool("soundin").unwrap_or(false),
        microphone_device: pf.get("soundindevice").map(|s| s.to_string()).filter(|s| !s.is_empty()),
        camera_enabled: pf.get_bool("camera").unwrap_or(false),
        camera_device: pf.get("cameradevice").map(|s| s.to_string()).filter(|s| !s.is_empty()),
        hosted_opengl: false,
        host_3d_backend: None,
        disk_transfer_mode: None,
        auto_confirm_repair: None,
        printer_open_preview: None,
        guest_virtual_memory: None,
        system_architecture: None,
        machine_type: None,
        newclassic_snapshot: None,
        description: None,
        created_at: Some(now_timestamp()),
        last_booted: None,
        last_modified: Some(now_timestamp()),
        installer_partition: None,
        installed_partition: None,
        active_boot_partition: None,
        storage_topology: None,
        installer_media: None,
        system_disk: None,
        runtime_optical_media: None,
        exchange_disk: None,
        exchange_disk_kind: None,
        exchange_disk_import: None,
        newworld_boot_role: None,
        newworld_boot_detail: None,
        system_disk_import: None,
        system_disk_format: None,
        unclassic: None,
        system_disk_bytes: None,
        startup_sound: None,
        startup_sound_name: None,
        writable_volumes: Vec::new(),
        native_nvram_device: None,
        native_nvram_disabled: false,
        guest_tools_seen: None,
        guest_tools_installed: None,
        guest_tools_prompt_dismissed: false,
        console_transport: None,
    };

    vms.push(profile.clone());
    save_manifest_checked(&vms)?;
    Ok(profile)
}

pub fn update_last_booted(id: &str) -> Result<(), String> {
    let mut vms = load_manifest();
    if let Some(vm) = vms.iter_mut().find(|v| v.id == id) {
        let now = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs();
        vm.last_booted = Some(format!("{}", now));
        save_manifest_checked(&vms)?;
    }
    Ok(())
}

pub fn update_os_version(id: &str, version: &str) -> Result<(), String> {
    let mut vms = load_manifest();
    if let Some(vm) = vms.iter_mut().find(|v| v.id == id) {
        vm.os_version = Some(version.to_string());
        save_manifest_checked(&vms)?;
    }
    Ok(())
}

pub fn update_metadata<F: FnOnce(&mut VmProfile)>(id: &str, f: F) -> Result<(), String> {
    let mut vms = load_manifest();
    if let Some(vm) = vms.iter_mut().find(|v| v.id == id) {
        f(vm);
        vm.last_modified = Some(now_timestamp());
        save_manifest_checked(&vms)?;
        Ok(())
    } else {
        Err(format!("Mac '{}' not found", id))
    }
}

/// Store the per-Mac Virtual Memory setting (#2503, #3451). `None` is Follow Mac OS (stored as
/// absence, the default), `Some(true)` On and `Some(false)` an explicit Off. On is refused for an
/// Old World Mac: the variable is a New World emulator contract and the launcher ignores it
/// there. An Old World Mac always stores absence, so it never carries a choice it cannot use.
pub fn set_guest_virtual_memory(id: &str, choice: Option<bool>) -> Result<(), String> {
    // Share custody with RAM saves and launches, including acceptance-CLI calls.
    // A snapshot validated at 256 MB must not commit VM-on after a restricted RAM save.
    let _storage = lock_storage(id)?;
    let mut proposed = get_profile(id)?;
    let stored = if proposed.machine_target == "newworld" {
        choice
    } else if choice == Some(true) {
        return Err(
            "The Virtual Memory switch is available only for Mac OS 9.2.2 (New World) Macs."
                .to_string(),
        );
    } else {
        None
    };
    proposed.guest_virtual_memory = stored;
    // Reject Virtual Memory = On on New Classic even at 256 MB: `ram_policy::validate_saved`
    // admits 256 MB regardless of architecture, while launch (`newclassic_unavailable_reason`)
    // forbids New Classic with `guest_virtual_memory == Some(true)`. Allow `Some(false)` and
    // `None` so an already-invalid manifest can still switch Virtual Memory off or Follow Mac OS.
    if stored == Some(true)
        && crate::system_architecture::effective(&proposed) == crate::system_architecture::NEWCLASSIC
    {
        if let Some(reason) = crate::system_architecture::newclassic_unavailable_reason(&proposed) {
            return Err(reason.to_string());
        }
    }
    crate::ram_policy::validate_saved(&proposed, i64::from(proposed.ram_mb) * crate::ram_policy::MIB)?;
    update_metadata(id, |vm| vm.guest_virtual_memory = stored)
}

/// Store the per-Mac Machine type (`auto`, `laptop`, `desktop`). Applies on next start;
/// can be updated while running without changing the running Mac's pinned identity.
pub fn set_machine_type(id: &str, value: Option<String>) -> Result<(), String> {
    let profile = get_profile(id)?;
    if profile.machine_target != "newworld" {
        return Err("Machine type can be changed only for Mac OS 9.2.2 (New World) Macs.".to_string());
    }
    let validated = match value.as_deref() {
        Some(v) => crate::machine_type::parse_setting(v)?,
        None => None,
    };
    update_metadata(id, |vm| vm.machine_type = validated.clone())
}

/// Store the per-Mac system architecture (#2871). `value` is already parsed: `None` is
/// Coherent Memory (the default, stored as absence). New Classic is refused for a Mac that
/// cannot run it, with the same words the Settings UI shows.
pub fn set_system_architecture(id: &str, value: Option<String>) -> Result<(), String> {
    let _storage = lock_storage(id)?;
    let profile = get_profile(id)?;
    if let Some(ref arch) = value {
        if arch != crate::system_architecture::NEWCLASSIC {
            return Err(format!(
                "System architecture must be '{}' or '{}', not '{}'.",
                crate::system_architecture::COHERENT,
                crate::system_architecture::NEWCLASSIC,
                arch
            ));
        }
    }
    if value.is_some() && profile.machine_target != "newworld" {
        return Err("System architecture can be changed only for Mac OS 9.2.2 (New World) Macs.".to_string());
    }
    if value.as_deref() == Some(crate::system_architecture::NEWCLASSIC) {
        if let Some(reason) = crate::system_architecture::newclassic_unavailable_reason(&profile) {
            return Err(reason.to_string());
        }
    }
    let mut proposed = profile;
    proposed.system_architecture = value.clone();
    crate::ram_policy::validate_saved(&proposed, i64::from(proposed.ram_mb) * crate::ram_policy::MIB)?;
    update_metadata(id, |vm| vm.system_architecture = value.clone())
}

/// #2871 middle path: snapshot the system disk before a New Classic session starts. The caller
/// holds this Mac's StorageLock (the launch path), so nothing else can write the disk or the
/// snapshot meanwhile. Only a disk inside the Mac's own bundle is accepted (owned_newworld_disk),
/// because revert later renames over it. A refusal leaves the disk and any older snapshot as they
/// were; the launch then does not start.
pub fn take_newclassic_snapshot(profile: &VmProfile) -> Result<(), String> {
    take_newclassic_snapshot_with(profile, crate::newclassic_snapshot::clonefile_only)
}

pub(crate) fn take_newclassic_snapshot_with(
    profile: &VmProfile,
    clone: impl FnOnce(&Path, &Path) -> std::io::Result<()>,
) -> Result<(), String> {
    let disk = owned_newworld_disk(profile)?;
    crate::newclassic_snapshot::take_with(&disk, &vm_dir_for(&profile.id), clone)?;
    update_metadata(&profile.id, |vm| {
        vm.newclassic_snapshot = Some(crate::newclassic_snapshot::NewClassicSnapshot {
            taken_at: now_timestamp(),
        })
    })
}

/// #2871: put the pre-New-Classic snapshot back as the system disk. Same local-storage lock as a
/// backup restore, so it cannot overlap a running Mac (which holds the bundle's storage lock) or
/// another storage operation. The caller also refuses while the Mac runs, with a clearer message.
pub fn revert_newclassic_snapshot(id: &str) -> Result<VmProfile, String> {
    let owner = lock_local_storage(id)?;
    let outcome = (|| {
        let profile = get_profile(id)?;
        let disk = owned_newworld_disk(&profile)?;
        crate::newclassic_snapshot::revert(&disk, &vm_dir_for(id))?;
        update_metadata(id, |vm| vm.newclassic_snapshot = None)?;
        get_profile(id)
    })();
    finish_local_storage(owner, outcome)
}

/// #2871: discard the pre-New-Classic snapshot. The system disk is not touched.
pub fn delete_newclassic_snapshot(id: &str) -> Result<VmProfile, String> {
    let owner = lock_local_storage(id)?;
    let outcome = (|| {
        crate::newclassic_snapshot::delete(&vm_dir_for(id))?;
        update_metadata(id, |vm| vm.newclassic_snapshot = None)?;
        get_profile(id)
    })();
    finish_local_storage(owner, outcome)
}

fn startup_sound_format(header: &[u8]) -> Option<&'static str> {
    if header.len() >= 12 && &header[0..4] == b"RIFF" && &header[8..12] == b"WAVE" {
        Some("wav")
    } else if header.len() >= 12
        && &header[0..4] == b"FORM"
        && (&header[8..12] == b"AIFF" || &header[8..12] == b"AIFC")
    {
        Some("aiff")
    } else {
        None
    }
}

fn managed_startup_sound_path(id: &str, file_name: &str) -> Option<PathBuf> {
    let path = Path::new(file_name);
    // A manifest is user-editable. Accept only the filename shape SheepStation writes so a
    // tampered value can never make replacement/clear delete an arbitrary file outside the VM.
    (path.components().count() == 1 && file_name.starts_with(STARTUP_SOUND_PREFIX))
        .then(|| vm_dir_for(id).join(path))
}

#[cfg(target_os = "macos")]
fn validate_startup_sound_decode(path: &Path) -> Result<(), String> {
    // The 12-byte container check gives immediate, portable feedback, but it cannot prove every
    // chunk is decodable. Ask the same macOS audio stack afplay uses before committing the copy so
    // a truncated/corrupt recording cannot be saved successfully and then fail silently at boot.
    let output = std::process::Command::new("/usr/bin/afinfo")
        .arg("--brief")
        .arg(path)
        .output()
        .map_err(|error| format!("Could not validate startup sound: {}", error))?;
    if output.status.success() {
        Ok(())
    } else {
        Err("Startup sound could not be decoded by macOS as WAV or AIFF audio.".to_string())
    }
}

#[cfg(not(target_os = "macos"))]
fn validate_startup_sound_decode(_path: &Path) -> Result<(), String> {
    Ok(())
}

pub fn startup_sound_path(profile: &VmProfile) -> Option<PathBuf> {
    profile
        .startup_sound
        .as_deref()
        .and_then(|name| managed_startup_sound_path(&profile.id, name))
        .filter(|path| path.is_file())
}

/// Import or clear the user-supplied startup sound for one VM.
///
/// The recording is copied into the VM bundle rather than retaining an external path. That gives
/// it the same lifetime as the Mac (duplicate/delete included) and avoids a future launch silently
/// losing access because the original was moved or its file-picker permission expired.
pub fn set_startup_sound(id: &str, source: Option<&str>) -> Result<VmProfile, String> {
    let _storage = lock_storage(id)?;
    ensure_manifest_readable()?;
    let mut vms = load_manifest();
    let index = vms
        .iter()
        .position(|profile| profile.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    let previous = vms[index].startup_sound.clone();

    let new_file = if let Some(source) = source {
        let source_path = Path::new(source);
        let metadata = fs::metadata(source_path)
            .map_err(|error| format!("Could not read startup sound: {}", error))?;
        if !metadata.is_file() {
            return Err("Startup sound must be a regular WAV or AIFF file.".to_string());
        }
        if metadata.len() > MAX_STARTUP_SOUND_BYTES {
            return Err(format!(
                "Startup sound is larger than the {} MiB per-Mac limit.",
                MAX_STARTUP_SOUND_BYTES / (1024 * 1024)
            ));
        }

        let mut input = fs::File::open(source_path)
            .map_err(|error| format!("Could not open startup sound: {}", error))?;
        let mut header = [0u8; 12];
        input
            .read_exact(&mut header)
            .map_err(|_| "Startup sound is too short to be a WAV or AIFF file.".to_string())?;
        let extension = startup_sound_format(&header)
            .ok_or("Startup sound must be a WAV or AIFF file (the file contents did not match).")?;
        input
            .seek(SeekFrom::Start(0))
            .map_err(|error| format!("Could not rewind startup sound: {}", error))?;

        let vm_dir = vm_dir_for(id);
        fs::create_dir_all(&vm_dir)
            .map_err(|error| format!("Could not open this Mac's bundle: {}", error))?;
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let stage = vm_dir.join(format!(
            ".startup-sound.tmp-{}-{}",
            std::process::id(),
            nonce
        ));
        let mut hasher = Sha256::new();
        let mut output = fs::File::create(&stage)
            .map_err(|error| format!("Could not stage startup sound: {}", error))?;
        let mut copied = 0u64;
        let mut buffer = [0u8; 64 * 1024];
        let copy_result = (|| -> Result<(), String> {
            loop {
                let count = input
                    .read(&mut buffer)
                    .map_err(|error| format!("Could not read startup sound: {}", error))?;
                if count == 0 {
                    break;
                }
                copied += count as u64;
                // Re-check while copying: a source file can grow after metadata(), and the bound
                // must describe bytes actually admitted to the bundle, not an earlier snapshot.
                if copied > MAX_STARTUP_SOUND_BYTES {
                    return Err(format!(
                        "Startup sound is larger than the {} MiB per-Mac limit.",
                        MAX_STARTUP_SOUND_BYTES / (1024 * 1024)
                    ));
                }
                hasher.update(&buffer[..count]);
                output
                    .write_all(&buffer[..count])
                    .map_err(|error| format!("Could not copy startup sound: {}", error))?;
            }
            output
                .sync_all()
                .map_err(|error| format!("Could not sync startup sound: {}", error))?;
            Ok(())
        })();
        if let Err(error) = copy_result {
            drop(output);
            let _ = fs::remove_file(&stage);
            return Err(error);
        }
        drop(output);
        if let Err(error) = validate_startup_sound_decode(&stage) {
            let _ = fs::remove_file(&stage);
            return Err(error);
        }
        let digest = format!("{:x}", hasher.finalize());
        let file_name = format!("{}{}.{}", STARTUP_SOUND_PREFIX, digest, extension);
        let destination = vm_dir.join(&file_name);
        if let Err(error) = fs::rename(&stage, &destination) {
            let _ = fs::remove_file(&stage);
            return Err(format!("Could not install startup sound: {}", error));
        }

        vms[index].startup_sound_name = source_path
            .file_name()
            .map(|name| name.to_string_lossy().into_owned());
        Some(file_name)
    } else {
        vms[index].startup_sound_name = None;
        None
    };

    let cleanup = new_file.as_deref().and_then(|name| managed_startup_sound_path(id, name)).and_then(|path| crate::nvram_ownership::PreparedPath::capture(&path));
    vms[index].startup_sound = new_file.clone();
    let previous_cleanup = previous.as_deref().and_then(|name| managed_startup_sound_path(id, name)).and_then(|path| crate::nvram_ownership::PreparedPath::capture(&path));
    vms[index].last_modified = Some(now_timestamp());
    if let Err(error) = save_manifest_checked(&vms) {
        if !error.preserve_preparation() && new_file != previous && cleanup.as_ref().is_some_and(|w| w.unchanged()) {
            if let Some(path) = new_file
                .as_deref()
                .and_then(|name| managed_startup_sound_path(id, name))
            {
                let _ = fs::remove_file(path);
            }
        }
        return Err(error.into());
    }
    if previous != new_file && previous_cleanup.as_ref().is_some_and(|w| w.unchanged()) {
        if let Some(path) = previous
            .as_deref()
            .and_then(|name| managed_startup_sound_path(id, name))
        {
            let _ = fs::remove_file(path);
        }
    }
    Ok(vms[index].clone())
}

/// Restore NewSheep's bundled startup sound for one VM.
///
/// This is an explicit operation rather than an implicit fallback for a missing manifest key.
/// Missing keys are the durable "no chime" state used by existing Macs and by the UI's opt-out;
/// treating absence as the default would unexpectedly make those Macs noisy after an upgrade.
pub fn use_default_startup_sound(id: &str) -> Result<VmProfile, String> {
    let _storage = lock_storage(id)?;
    ensure_manifest_readable()?;
    let mut vms = load_manifest();
    let index = vms
        .iter()
        .position(|profile| profile.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    let previous = vms[index].startup_sound.clone();
    let vm_dir = vm_dir_for(id);
    fs::create_dir_all(&vm_dir)
        .map_err(|error| format!("Could not open this Mac's bundle: {}", error))?;
    let destination = vm_dir.join(DEFAULT_STARTUP_SOUND_FILE_NAME);

    let created = match OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&destination)
    {
        Ok(mut output) => {
            let write_result = output
                .write_all(DEFAULT_STARTUP_SOUND_BYTES)
                .and_then(|_| output.sync_all())
                .map_err(|error| format!("Could not restore the default startup chime: {}", error));
            if let Err(error) = write_result {
                drop(output);
                let _ = fs::remove_file(&destination);
                return Err(error);
            }
            true
        }
        Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => {
            // A failed manifest commit may leave the versioned default behind. Reuse it only when
            // every byte matches the embedded asset; silently overwriting a differently modified
            // file would hide corruption or an external edit behind a successful-looking choice.
            let existing = fs::read(&destination).map_err(|read_error| {
                format!(
                    "Could not inspect the default startup chime: {}",
                    read_error
                )
            })?;
            if existing != DEFAULT_STARTUP_SOUND_BYTES {
                return Err(
                    "The existing bundled startup chime does not match this SheepStation build."
                        .to_string(),
                );
            }
            false
        }
        Err(error) => {
            return Err(format!(
                "Could not restore the default startup chime: {}",
                error
            ));
        }
    };

    let new_file = Some(DEFAULT_STARTUP_SOUND_FILE_NAME.to_string());
    vms[index].startup_sound = new_file.clone();
    vms[index].startup_sound_name = Some(DEFAULT_STARTUP_SOUND_DISPLAY_NAME.to_string());
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    let previous_cleanup = previous.as_deref().and_then(|name| managed_startup_sound_path(id, name)).and_then(|path| crate::nvram_ownership::PreparedPath::capture(&path));
    vms[index].last_modified = Some(now_timestamp());
    if let Err(error) = save_manifest_checked(&vms) {
        if !error.preserve_preparation() && created && previous != new_file && cleanup.as_ref().is_some_and(|w| w.unchanged()) {
            let _ = fs::remove_file(&destination);
        }
        return Err(error.into());
    }
    if previous != new_file && previous_cleanup.as_ref().is_some_and(|w| w.unchanged()) {
        if let Some(path) = previous
            .as_deref()
            .and_then(|name| managed_startup_sound_path(id, name))
        {
            let _ = fs::remove_file(path);
        }
    }
    Ok(vms[index].clone())
}

/// Locates `apm-tool` alongside the resolved `sheep` CLI (same `SheepShaver/tools/` dir).
fn find_apm_tool() -> Option<String> {
    let sheep = crate::find_sheep_cli()?;
    let dir = std::path::Path::new(&sheep).parent()?;
    let candidate = dir.join("apm-tool");
    candidate
        .is_file()
        .then(|| candidate.to_string_lossy().to_string())
}

/// Swaps two partition-map entries' slots on an APM disk in place, via `apm-tool
/// swap-order` (#461). Neither partition's data blocks move -- only which map slot each
/// partition's record occupies.
fn swap_boot_partitions(disk_path: &str, idx1: u32, idx2: u32) -> Result<(), String> {
    let apm_tool = find_apm_tool()
        .ok_or_else(|| "apm-tool not found (expected next to the sheep CLI)".to_string())?;
    let output = std::process::Command::new(&apm_tool)
        .args(["swap-order", disk_path])
        .args(["--idx1", &idx1.to_string()])
        .args(["--idx2", &idx2.to_string()])
        .output()
        .map_err(|e| format!("Failed to run apm-tool swap-order: {}", e))?;
    if !output.status.success() {
        let stdout = String::from_utf8_lossy(&output.stdout);
        let stderr = String::from_utf8_lossy(&output.stderr);
        let detail = format!("{}{}", stdout, stderr).trim().to_string();
        return Err(if detail.is_empty() {
            "apm-tool swap-order failed".to_string()
        } else {
            detail
        });
    }
    Ok(())
}

/// Switches a VM's boot mode from the installer partition to the freshly-installed target
/// partition (#446/#457 on-ramp). No-op-safe to call more than once. Errs if this VM was never
/// created with a target disk (nothing to switch to).
///
/// #461: the real ROM's cold-boot `GetStartupDevice` logic only ever considers the FIRST
/// Apple_HFS partition-map entry on a physical ATA disk as the boot candidate (real TN1189
/// ATA hardware behavior) -- an `NS_M18_OFCI_BOOTPATH` override naming a later partition is
/// rejected. So switching boot targets isn't just a metadata flip: it physically reorders
/// the disk's Apple Partition Map (`apm-tool swap-order`) so the target's record occupies
/// the slot the installer's record used to hold, making the target the first Apple_HFS
/// entry the ROM will find.
pub fn mark_vm_installed(id: &str) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if vm.is_native_separate_newworld() {
        if matches!(
            vm.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_PENDING) | Some(NEWWORLD_BOOT_INSTALLED)
        ) {
            return Ok(vm.clone());
        }
        vm.newworld_boot_role = Some(NEWWORLD_BOOT_TARGET_PENDING.to_string());
        vm.newworld_boot_detail = None;
        vm.last_modified = Some(now_timestamp());
        let updated = vm.clone();
        save_manifest_checked(&vms)?;
        return Ok(updated);
    }
    let installed_idx = vm.installed_partition.ok_or_else(|| {
        "This Mac has no installer target disk to switch to (it wasn't created with one)".to_string()
    })?;
    if vm.active_boot_partition == Some(installed_idx) {
        // An earlier call already reordered the disk's partition map so the target
        // occupies this slot -- no-op.
        return Ok(vm.clone());
    }
    let installer_idx = vm
        .installer_partition
        .ok_or_else(|| "Mac is missing installer_partition metadata".to_string())?;
    let disk_path = vm
        .disk_paths
        .get(0)
        .cloned()
        .ok_or_else(|| "This Mac has no disk to switch boot order on".to_string())?;

    // The partition-map swap is intentionally reversible, but it is still an in-place metadata
    // operation on the user's durable VM disk. Make a recoverable APFS clone/copy before the first
    // switch. A backup failure aborts before any disk or manifest mutation.
    let backup = backup_disk(id)?;
    swap_boot_partitions(&disk_path, installer_idx, installed_idx)?;
    // The swap traded which slot each partition's record occupies: the target now lives
    // at `installer_idx`, and the installer now lives at `installed_idx`.
    vm.installer_partition = Some(installed_idx);
    vm.installed_partition = Some(installer_idx);
    vm.active_boot_partition = Some(installer_idx);
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    let cleanup = crate::nvram_ownership::PreparedPath::capture(Path::new(&disk_path));
    if let Err(commit_error) = save_manifest_checked(&vms) {
        if !cleanup.as_ref().is_some_and(|w| w.unchanged()) { return Err(format!("{commit_error}. Disk identity changed; backup and current bytes preserved.")); }
        if commit_error.preserve_preparation() { return Err(format!("{}. The new partition order and backup remain; reconcile publication before another transition.", commit_error)); }
        return match swap_boot_partitions(&disk_path, installer_idx, installed_idx) {
            Ok(()) => Err(format!(
                "Could not save the new boot state: {}. The disk order was restored; {}",
                commit_error, backup
            )),
            Err(rollback_error) => Err(format!(
                "Could not save the new boot state ({}) or restore the prior disk order ({}). {}. Do not start this Mac until its manifest and partition order are reconciled.",
                commit_error, rollback_error, backup
            )),
        };
    }
    Ok(updated)
}

/// Commit a provisional native target only after it reports its declared 9.2.1/9.2.2
/// version and a settled desktop. The launcher's exact per-run witness owns those
/// observables; a ROM identity or requested target alone cannot authorize this call.
pub fn confirm_native_target_boot(id: &str) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if !vm.is_native_separate_newworld() {
        return Err("This Mac does not use native separate NewWorld storage".to_string());
    }
    if !matches!(
        vm.newworld_boot_role.as_deref(),
        Some(NEWWORLD_BOOT_TARGET_PENDING)
    ) {
        return Ok(vm.clone());
    }
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
    vm.newworld_boot_detail = None;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn retry_native_target_boot(id: &str) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if vm.is_native_separate_newworld()
        && vm.newworld_boot_role.as_deref() == Some(NEWWORLD_BOOT_TARGET_FAILED)
    {
        vm.newworld_boot_role = Some(NEWWORLD_BOOT_TARGET_PENDING.to_string());
        vm.newworld_boot_detail = None;
        vm.last_modified = Some(now_timestamp());
        let updated = vm.clone();
        save_manifest_checked(&vms)?;
        return Ok(updated);
    }
    Ok(vm.clone())
}

pub fn return_to_native_installer(id: &str) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if !vm.is_native_separate_newworld() {
        return Err("This Mac does not use a separate native installer".to_string());
    }
    if vm.hosted_opengl {
        return Err("Restore Apple OpenGL in this Mac, then turn off Hosted OpenGL before starting the installer.".into());
    }
    if vm.installer_media.as_deref().map_or(true, str::is_empty) {
        return Err("This Mac's installer ISO is no longer available in its manifest".to_string());
    }
    if vm.ram_mb != 256 {
        return Err("Choose 256 MB in Mac Memory before starting the installer.".into());
    }
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLER.to_string());
    vm.newworld_boot_detail = None;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn fail_native_target_boot(id: &str, detail: &str) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if !vm.is_native_separate_newworld()
        || !matches!(
            vm.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_PENDING) | Some(NEWWORLD_BOOT_TARGET_FAILED)
        )
    {
        return Ok(vm.clone());
    }
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_TARGET_FAILED.to_string());
    vm.newworld_boot_detail = Some(detail.chars().take(500).collect());
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn set_native_installer_media(id: &str, path: String) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if !vm.is_native_separate_newworld() {
        return Err("This Mac does not use a separate native installer".to_string());
    }
    if vm.hosted_opengl {
        return Err("Restore Apple OpenGL in this Mac, then turn off Hosted OpenGL before starting the installer.".into());
    }
    vm.installer_media = Some(path);
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLER.to_string());
    vm.newworld_boot_detail = None;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn set_runtime_optical_media(id: &str, path: Option<String>) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if let Some(reason) = vm.optical_device_topology_reason() {
        return Err(reason);
    }
    if !vm.is_installed_newworld() {
        return Err("Runtime optical media requires a verified installed NewWorld Mac".to_string());
    }
    if path.is_some() && vm.exchange_disk.is_some() {
        return Err(
            "The removable disk is in the drive. Disconnect it while this Mac is stopped, and you \
             can put a disc in instead."
                .to_string(),
        );
    }
    vm.runtime_optical_media = path;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn set_guest_tools_seen(
    id: &str,
    seen: crate::guest_tools::SeenGuestTools,
) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    vm.guest_tools_seen = Some(seen);
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn record_guest_tools_installed(
    id: &str,
    disc: u32,
    cert: bool,
    tz: bool,
) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    let entry = vm.guest_tools_installed.get_or_insert_with(Default::default);
    entry.merge_report(disc, cert, tz);
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub fn set_guest_tools_prompt_dismissed(id: &str, dismissed: bool) -> Result<VmProfile, String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    vm.guest_tools_prompt_dismissed = dismissed;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

/// Replace the immutable source of a plain NewWorld media VM. Installer/installed VMs own a
/// persistent combined disk whose partition-role metadata is specific to that exact file; changing
/// only `disk_paths` would disconnect the installed system and leave internally inconsistent state.
pub fn set_newworld_media_source(id: &str, path: String) -> Result<(), String> {
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|v| v.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if vm.machine_target != "newworld" {
        return Err("This command is only valid for a NewWorld Mac".to_string());
    }
    if vm.has_persistent_newworld_disk() {
        return Err(
            "This Mac owns a writable install disk; replacing source media would disconnect its installed system. Use Backup Disk or create another Mac instead."
                .to_string(),
        );
    }
    vm.disk_paths = vec![path];
    vm.last_modified = Some(now_timestamp());
    save_manifest_checked(&vms).map_err(Into::into)
}

pub fn rename_profile(id: &str, new_name: &str) -> Result<(), String> {
    let mut vms = load_manifest();
    if let Some(vm) = vms.iter_mut().find(|v| v.id == id) {
        vm.name = new_name.to_string();
        save_manifest_checked(&vms)?;
        Ok(())
    } else {
        Err(format!("Mac '{}' not found", id))
    }
}

pub fn duplicate_profile(id: &str, new_name: &str) -> Result<VmProfile, String> {
    let _lock = lock_storage(id)?;
    let source = get_profile(id)?;
    // #2681: a Mac with an NVRAM device may be duplicated, but its store is NEVER copied
    // (copy_dir_recursive skips `nvram-state`): one device id must name exactly one Store.
    // The copy gets a FRESH device when the source has Remember PRAM settings on, so Mac
    // OS writes factory PRAM defaults on the copy's first start. A source with it off
    // yields a copy without a device (the legacy PRAM file is copied, as before).
    // An UNBOUND namespace is still unknown state and refuses exactly as before.
    if source.native_nvram_device.is_some() {
        crate::nvram_ownership::require_settled_bundle(&vm_dir_for(id), "Duplicate")?;
    } else {
        crate::nvram_ownership::require_legacy_bundle(&vm_dir_for(id), "Duplicate")?;
    }
    let copy_gets_device = source.native_nvram_device.is_some() && !source.native_nvram_disabled;
    let mut vms = load_manifest();
    let new_id = make_vm_id(new_name);

    let source_dir = vm_library_dir().join(id);
    let dest_dir = vm_library_dir().join(&new_id);
    let duplicate_transport = effective_console_transport(&source);

    copy_dir_recursive(&source_dir, &dest_dir).map_err(|e| format!("Failed to copy Mac: {}", e))?;
    // The copy's own new device, under the copy's own (unpublished) lease, held until the
    // manifest publication below. Failure rolls the unpublished copy back, as create does.
    let (copy_device, _copy_lease) = if copy_gets_device {
        match begin_native_nvram_device(&dest_dir) {
            Ok((device, lease)) => (Some(device), Some(lease)),
            Err(error) => {
                let _ = fs::remove_dir_all(&dest_dir);
                return Err(error);
            }
        }
    } else {
        (None, None)
    };

    let source_dir_str = source_dir.to_string_lossy().to_string();
    let dest_dir_str = dest_dir.to_string_lossy().to_string();

    let mut shared_external_disks = Vec::new();
    let new_disk_paths: Vec<String> = source
        .disk_paths
        .iter()
        .map(|p| {
            let rewritten = p.replace(&source_dir_str, &dest_dir_str);
            if rewritten == *p && source.machine_target != "newworld" {
                // Path wasn't inside the source bundle — both VMs will point at the same file.
                // This is a data-corruption risk if both run simultaneously.
                shared_external_disks.push(p.clone());
            }
            rewritten
        })
        .collect();

    let new_cd_path = source.cd_path.replace(&source_dir_str, &dest_dir_str);

    let prefs_path = dest_dir.join("prefs");
    if let Ok(content) = fs::read_to_string(&prefs_path) {
        let updated = content.replace(&source_dir_str, &dest_dir_str);
        let mut pf = crate::prefs::PrefsFile::parse(&updated);
        pf.set("title", &display_title(new_name));
        if source.machine_target == "newworld" {
            normalize_newworld_prefs(&mut pf);
            if source.is_native_separate_newworld() {
                pf.set("nocdrom", "true");
            }
        }
        apply_console_transport_prefs(&mut pf, duplicate_transport);
        crate::prefs::save_prefs(&prefs_path, &pf)?;
    }

    // A duplicated Mac with its own fresh PRAM resets Mac OS time zone state, so do
    // not carry over tz_installed when creating a fresh NVRAM device.
    let duplicated_installed = if copy_device.is_some() {
        source.guest_tools_installed.as_ref().and_then(|g| {
            let trimmed = crate::guest_tools::InstalledGuestTools {
                disc_version: g.disc_version,
                cert_installed: g.cert_installed,
                tz_installed: false,
            };
            if trimmed.disc_version.is_none() && !trimmed.cert_installed {
                None
            } else {
                Some(trimmed)
            }
        })
    } else {
        source.guest_tools_installed.clone()
    };

    let new_profile = VmProfile {
        id: new_id,
        name: new_name.to_string(),
        rom_path: source.rom_path,
        rom_override: source.rom_override.clone(),
        media_rom: source.media_rom.clone(),
        ram_mb: source.ram_mb,
        disk_paths: new_disk_paths,
        cd_path: new_cd_path,
        screen: source.screen,
        shared_disk_warning: if shared_external_disks.is_empty() {
            None
        } else {
            Some(format!(
                "Warning: {} disk(s) live outside the Mac bundle and are shared with the original. Running both Macs simultaneously risks data corruption: {}",
                shared_external_disks.len(),
                shared_external_disks.join(", ")
            ))
        },
        os_version: source.os_version,
        os_target: source.os_target,
        machine_target: source.machine_target,
        ati_graphics: source.ati_graphics,
        graphics_adapter: source.graphics_adapter.clone(),
        graphics_choice_remembered: source.graphics_choice_remembered,
        r100_graphics: source.r100_graphics,
        graphics_policy_version: source.graphics_policy_version,
        graphics_adapter_screens: source.graphics_adapter_screens.clone(),
        seamless: source.seamless,
        microphone_enabled: source.microphone_enabled,
        microphone_device: source.microphone_device.clone(),
        camera_enabled: source.camera_enabled,
        camera_device: source.camera_device.clone(),
        hosted_opengl: source.hosted_opengl,
        host_3d_backend: source.host_3d_backend.clone(),
        disk_transfer_mode: source.disk_transfer_mode.clone(),
        auto_confirm_repair: source.auto_confirm_repair,
        printer_open_preview: source.printer_open_preview,
        // Hardware intent, like the adapter above: a copy of a Mac runs the same way.
        guest_virtual_memory: source.guest_virtual_memory,
        // Same rule: a copy runs on the same system architecture.
        system_architecture: source.system_architecture.clone(),
        machine_type: source.machine_type.clone(),
        // #2871: the snapshot is this bundle's file and is not copied (copy_dir_recursive).
        newclassic_snapshot: None,
        description: source.description,
        created_at: Some(now_timestamp()),
        last_booted: source.last_booted,
        last_modified: Some(now_timestamp()),
        installer_partition: source.installer_partition,
        installed_partition: source.installed_partition,
        active_boot_partition: source.active_boot_partition,
        storage_topology: source.storage_topology,
        installer_media: source.installer_media,
        system_disk: source
            .system_disk
            .map(|path| path.replace(&source_dir_str, &dest_dir_str)),
        runtime_optical_media: source.runtime_optical_media,
        exchange_disk: source
            .exchange_disk
            .map(|path| path.replace(&source_dir_str, &dest_dir_str)),
        exchange_disk_kind: source.exchange_disk_kind,
        exchange_disk_import: source.exchange_disk_import,
        newworld_boot_role: source.newworld_boot_role,
        newworld_boot_detail: source.newworld_boot_detail,
        system_disk_import: source.system_disk_import,
        system_disk_format: source.system_disk_format,
        unclassic: None,
        system_disk_bytes: source.system_disk_bytes,
        startup_sound: source.startup_sound,
        startup_sound_name: source.startup_sound_name,
        // A duplicated Mac starts with no writable volumes: the images live in the
        // source VM's bundle and its Library working copies carry that VM's saves.
        // Re-pointing the paths would give two Macs one image, which is exactly the
        // sharing the launch-time disk check refuses everywhere else.
        writable_volumes: Vec::new(),
        // A copy never inherits an NVRAM device: one device id must name one Store.
        native_nvram_device: copy_device,
        native_nvram_disabled: false,
        guest_tools_seen: source.guest_tools_seen,
        guest_tools_installed: duplicated_installed,
        guest_tools_prompt_dismissed: source.guest_tools_prompt_dismissed,
        console_transport: source.console_transport,
    };

    vms.push(new_profile.clone());
    save_manifest_checked(&vms)?;
    Ok(new_profile)
}

pub fn sync_profile_from_prefs(id: &str) -> Result<(), String> {
    let vm_dir = vm_dir_for(id);
    let prefs_path = vm_dir.join("prefs");
    let pf = crate::prefs::load_prefs(&prefs_path)?;

    let mut vms = load_manifest();
    if let Some(vm) = vms.iter_mut().find(|v| v.id == id) {
        let is_newworld = pf.get("machine") == Some("newworld");
        if !is_newworld {
            if let Some(v) = pf.get("rom") {
                vm.rom_path = v.to_string();
            }
        }
        if let Some(v) = pf.get_int("ramsize") {
            vm.ram_mb = (v / (1024 * 1024)) as u32;
        }
        if let Some(v) = pf.get("screen") {
            vm.screen = v.to_string();
        }
        vm.seamless = pf.get_bool("seamless").unwrap_or(false);
        vm.microphone_enabled = pf.get_bool("soundin").unwrap_or(false);
        vm.microphone_device = pf.get("soundindevice").map(|s| s.to_string()).filter(|s| !s.is_empty());
        vm.camera_enabled = pf.get_bool("camera").unwrap_or(false);
        vm.camera_device = pf.get("cameradevice").map(|s| s.to_string()).filter(|s| !s.is_empty());
        if !is_newworld {
            vm.disk_paths = pf.get_all("disk").iter().map(|s| s.to_string()).collect();
            vm.cd_path = pf.get("cdrom").unwrap_or("").to_string();
        }
        // NewWorld disk_paths is the immutable --media source, deliberately absent from
        // prefs. Preserve it when a RAM/display/etc. edit syncs the slot template.
        vm.machine_target = if is_newworld { "newworld" } else { "oldworld" }.to_string();
        if let Ok(active_adapter) = resolve_graphics_adapter(vm) {
            if active_adapter.manages_startup_screen() {
                if let Ok(valid_screen) = validate_screen_for_adapter(active_adapter, &vm.screen) {
                    vm.graphics_adapter_screens
                        .insert(active_adapter.as_str().to_string(), valid_screen);
                }
            }
        }
        vm.last_modified = Some(now_timestamp());
        save_manifest_checked(&vms)?;
    }
    Ok(())
}

fn copy_dir_recursive(src: &std::path::Path, dst: &std::path::Path) -> std::io::Result<()> {
    copy_dir_recursive_inner(src, dst, true)
}

fn copy_dir_recursive_inner(
    src: &std::path::Path,
    dst: &std::path::Path,
    vm_bundle_root: bool,
) -> std::io::Result<()> {
    fs::create_dir_all(dst)?;
    for entry in fs::read_dir(src)? {
        let entry = entry?;
        // WHY exclude runtime state: last_run.log is normally a launcher-owned
        // symlink. clonefile/fs::copy follows it and turns it into a regular
        // file in the duplicate, after which ss-slot-boot correctly refuses to
        // replace the path. Logs, RPC discovery, and the storage-lock inode are
        // likewise process history/coordination, not cloned VM identity.
        if vm_bundle_root
            && matches!(
                entry.file_name().to_str(),
                Some("last_run.log" | "logs" | "rpc_socket" | ".storage.lock" | ".policy-migrations" | ".profile-migration.pending" | ".storage-transition.pending"
                    // #2681: a device's store is never cloned; Duplicate binds a fresh one.
                    | "nvram-state"
                    // #2871: the pre-New-Classic snapshot belongs to the source Mac only.
                    | crate::newclassic_snapshot::SNAPSHOT_FILE
                    | crate::newclassic_snapshot::STAGING_FILE
                    // UnClassic runtime sockets/logs and per-VM apps disk belong to the source Mac only.
                    | "unclassic"
                    | "unclassic-apps.dsk")
            )
        {
            continue;
        }
        let src_path = entry.path();
        let dst_path = dst.join(entry.file_name());
        if src_path.is_dir() {
            copy_dir_recursive_inner(&src_path, &dst_path, false)?;
        } else {
            #[cfg(target_os = "macos")]
            {
                use std::ffi::CString;
                let src_c = CString::new(src_path.to_str().unwrap()).unwrap();
                let dst_c = CString::new(dst_path.to_str().unwrap()).unwrap();
                let ret = unsafe { clonefile(src_c.as_ptr(), dst_c.as_ptr(), 0) };
                if ret != 0 {
                    fs::copy(&src_path, &dst_path)?;
                }
            }
            #[cfg(not(target_os = "macos"))]
            {
                fs::copy(&src_path, &dst_path)?;
            }
        }
    }
    Ok(())
}

pub(crate) fn owned_newworld_disk(profile: &VmProfile) -> Result<PathBuf, String> {
    if !profile.has_persistent_newworld_disk() {
        return Err(
            "Automatic recovery is available only for a Mac-owned NewWorld system disk".to_string(),
        );
    }
    let disk = profile
        .system_disk
        .as_ref()
        .or_else(|| profile.disk_paths.first())
        .ok_or("This Mac has no Mac-owned system disk")?;
    let path = PathBuf::from(disk);
    let vm_dir = vm_dir_for(&profile.id);
    let resolved_disk = path.canonicalize().unwrap_or_else(|_| path.clone());
    let resolved_vm_dir = vm_dir.canonicalize().unwrap_or(vm_dir);
    if !resolved_disk.starts_with(&resolved_vm_dir) {
        return Err(
            "Automatic recovery refuses a system disk outside this Mac's bundle".to_string(),
        );
    }
    if !path.is_file() {
        return Err(format!("System disk is missing: {}", path.display()));
    }
    Ok(path)
}

fn allocated_bytes(path: &Path) -> Result<u64, String> {
    let metadata =
        fs::metadata(path).map_err(|e| format!("Could not inspect {}: {}", path.display(), e))?;
    Ok(metadata.blocks().saturating_mul(512))
}

pub(crate) fn disk_sha256(path: &Path) -> Result<String, String> {
    let mut file = fs::File::open(path)
        .map_err(|e| format!("Could not read {} for verification: {}", path.display(), e))?;
    let mut digest = Sha256::new();
    let mut buffer = vec![0u8; 1024 * 1024];
    loop {
        let count = file
            .read(&mut buffer)
            .map_err(|e| format!("Disk verification failed: {}", e))?;
        if count == 0 {
            break;
        }
        digest.update(&buffer[..count]);
    }
    Ok(format!("{:x}", digest.finalize()))
}

fn backups_dir(id: &str) -> PathBuf {
    vm_dir_for(id).join("backups")
}

// Close-only release is essential when a transition descriptor is inherited:
// LOCK_UN on any duplicate would also release the still-running child's lease.
pub(crate) type StorageLock = crate::nvram_ownership::TransitionLease;

fn profile_image_references(profile: &VmProfile) -> Vec<&str> {
    profile.disk_paths.iter().map(String::as_str)
        .chain(profile.system_disk.as_deref()).chain(profile.exchange_disk.as_deref())
        .chain(profile.writable_volumes.iter().map(|volume| volume.path.as_str())).collect()
}
fn require_reference_not_foreign_in(id: &str, path: &Path, profiles: &[VmProfile]) -> Result<(), String> {
    let resolved = path.canonicalize().unwrap_or_else(|_| path.to_path_buf());
    for other in profiles.iter().filter(|other| other.id != id) {
        let bundle = vm_dir_for(&other.id);
        let bundle = bundle.canonicalize().unwrap_or(bundle);
        if resolved.starts_with(&bundle) {
            return Err(format!("This image belongs to Mac '{}'; copy or import it into this Mac before using it.", other.name));
        }
    }
    Ok(())
}
pub(crate) fn require_reference_not_foreign(id: &str, path: &Path) -> Result<(), String> {
    let profiles: ManifestSnapshot = crate::manifest_store::load(&manifest_path()).map_err(|e| e.to_string())?;
    require_reference_not_foreign_in(id, path, &profiles)
}

fn require_profile_references_local_in(profile: &VmProfile, profiles: &[VmProfile]) -> Result<(), String> {
    for path in profile_image_references(profile) {
        require_reference_not_foreign_in(&profile.id, Path::new(path), profiles)?;
    }
    // Legacy prefs can carry additional devices outside the typed attachment
    // list. They must not borrow another bundle behind its owner's lease.
    let prefs_path = vm_dir_for(&profile.id).join("prefs");
    if prefs_path.exists() {
        let prefs = crate::prefs::load_prefs(&prefs_path)?;
        for entry in &prefs.entries {
            if matches!(entry.key.as_str(), "disk" | "floppy" | "scsi" | "ata" | "cdrom") && !entry.value.is_empty() {
                require_reference_not_foreign_in(&profile.id, Path::new(&entry.value), profiles)?;
            }
        }
    }
    Ok(())
}
pub(crate) fn require_profile_references_local(profile: &VmProfile) -> Result<(), String> {
    let profiles: ManifestSnapshot = crate::manifest_store::load(&manifest_path()).map_err(|e| e.to_string())?;
    require_profile_references_local_in(profile, &profiles)
}

// The bundle lease alone says nothing about a caller-supplied external image.
// Admit only this profile's declared disk, then retain the actual inode flock
// through set_len/sync. This closes cross-profile resize while another concrete
// owner holds the image, including an immutable dependency outside VM bundles.
pub(crate) fn resize_declared_disk(id: &str, path: &Path, size_gb: f64) -> Result<(), String> {
    use std::os::fd::AsRawFd;
    use std::os::unix::fs::OpenOptionsExt;
    let _storage = lock_storage(id)?;
    let profile = get_profile(id)?;
    if profile.machine_target == "newworld" && !profile.has_persistent_newworld_disk() {
        return Err("Protected boot media cannot be resized; import a writable system disk first.".into());
    }
    let resolved = path.canonicalize().map_err(|e| format!("Cannot resolve disk: {e}"))?;
    if !profile.disk_paths.iter().any(|declared| Path::new(declared).canonicalize().ok().as_ref() == Some(&resolved)) {
        return Err("The disk is not a declared writable disk of this Mac.".into());
    }
    require_reference_not_foreign(id, &resolved)?;
    if !size_gb.is_finite() || size_gb <= 0.0 || size_gb * (GIB as f64) > u64::MAX as f64 {
        return Err("Choose a finite positive disk size.".into());
    }
    let file = OpenOptions::new().read(true).write(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&resolved)
        .map_err(|e| format!("Cannot open disk: {e}"))?;
    let held = file.metadata().map_err(|e| e.to_string())?;
    if !held.is_file() { return Err("The disk image must be a regular file.".into()); }
    if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err("Another owner is using this disk image; resize was refused.".into());
    }
    let named = fs::symlink_metadata(&resolved).map_err(|e| e.to_string())?;
    if !named.is_file() || held.dev() != named.dev() || held.ino() != named.ino() {
        return Err("Disk image identity changed before resize.".into());
    }
    let new_size = (size_gb * GIB as f64) as u64;
    if new_size < held.len() { return Err("Cannot shrink a disk image; only growing is supported.".into()); }
    file.set_len(new_size).and_then(|_| file.sync_all()).map_err(|e| format!("Resize failed: {e}"))
}

// The two lifetimes share admission, not ownership. A preflight does not
// confer custody: repeat the actual library/policy/full-restore and foreign-media
// checks after acquiring the bundle. Pure reads hold no library lock while
// acquiring the bundle, preserving the bundle -> short-publication lock order.
fn require_storage_admission(id: &str) -> Result<(), String> {
    crate::manifest_store::require_settled(&vm_library_dir())?;
    require_no_policy_marker(&vm_dir_for(id))?;
    let profiles: ManifestSnapshot = crate::manifest_store::load(&manifest_path()).map_err(|e| e.to_string())?;
    if let Some(profile) = profiles.iter().find(|profile| profile.id == id) {
        require_profile_references_local_in(profile, &profiles)?;
    }
    Ok(())
}
pub(crate) fn lock_storage(id: &str) -> Result<StorageLock, String> {
    require_storage_admission(id)?;
    let lease=StorageLock::acquire(&vm_dir_for(id)).map_err(|e|format!("Another storage transition is active or ownership cannot be validated: {e}"))?;
    #[cfg(test)]
    TEST_STORAGE_ACQUIRED.with(|hook| {
        if let Some(hook) = hook.borrow_mut().take() { hook(); }
    });
    require_storage_admission(id)?;
    lease.validate_path().map_err(|e| e.to_string())?;
    Ok(lease)
}

fn lock_local_storage(id: &str) -> Result<crate::nvram_ownership::LocalStorageGuard, String> {
    require_storage_admission(id)?;
    let owner = crate::nvram_ownership::LocalStorageGuard::acquire(&vm_dir_for(id))
        .map_err(|e| format!("Another local storage operation is active or ownership cannot be validated: {e}"))?;
    #[cfg(test)]
    TEST_STORAGE_ACQUIRED.with(|hook| {
        if let Some(hook) = hook.borrow_mut().take() { hook(); }
    });
    require_storage_admission(id)?;
    owner.validate().map_err(|e| e.to_string())?;
    Ok(owner)
}
#[cfg(test)]
pub(crate) fn test_lock_local_storage(id: &str) -> Result<crate::nvram_ownership::LocalStorageGuard, String> {
    lock_local_storage(id)
}
#[cfg(test)]
thread_local! {
    static TEST_STORAGE_ACQUIRED: std::cell::RefCell<Option<Box<dyn FnOnce()>>> = const { std::cell::RefCell::new(None) };
}
fn finish_local_storage<T>(owner: crate::nvram_ownership::LocalStorageGuard, outcome: Result<T, String>) -> Result<T, String> {
    match (outcome, owner.finish()) {
        (Ok(value), Ok(())) => Ok(value),
        (Err(error), Ok(())) => Err(error),
        (Ok(_), Err(error)) => Err(format!("Storage operation completed; its published changes remain committed, but local storage release failed: {error}")),
        (Err(error), Err(release)) => Err(format!("{error}. Local storage release also failed: {release}")),
    }
}

pub(crate) fn find_host_tool(name: &str) -> Option<PathBuf> {
    for directory in ["/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"] {
        let candidate = Path::new(directory).join(name);
        if candidate.is_file() {
            return Some(candidate);
        }
    }
    std::env::var_os("PATH").and_then(|path| {
        std::env::split_paths(&path)
            .map(|directory| directory.join(name))
            .find(|candidate| candidate.is_file())
    })
}

fn exchange_disk_for_host_access(id: &str) -> Result<PathBuf, String> {
    let profile = get_profile(id)?;
    if profile.exchange_disk_kind.as_deref() == Some(REMOVABLE_KIND_IMPORTED) {
        return Err("Host file import/export is available only for the generated Exchange Disk; imported removable images keep their own filesystem and metadata.".to_string());
    }
    let path = profile
        .exchange_disk
        .as_deref()
        .ok_or("Connect this Mac's managed Exchange Disk before transferring files.")?;
    let disk = PathBuf::from(path);
    let info = inspect_exchange_disk(&disk)?;
    if info.kind != "apm-hfsplus-ata" {
        return Err(
            "This Exchange Disk uses Classic HFS from an earlier version and cannot be accessed from the host. Disconnect and remove exchange.dsk to create a native HFS+ Exchange Disk, or copy files inside the Mac."
                .to_string(),
        );
    }
    Ok(disk)
}

fn validate_exchange_name(name: &str) -> Result<(), String> {
    if name.is_empty()
        || name.len() > 31
        || !name.is_ascii()
        || name.contains([':', '/', '\\'])
        || name == "."
        || name == ".."
    {
        return Err(
            "The first Exchange Disk contract supports a 1-31 character ASCII root filename without ':', '/', or '\\'."
                .to_string(),
        );
    }
    Ok(())
}

fn require_exchange_ditto() -> Result<&'static Path, String> {
    if !cfg!(target_os = "macos") {
        return Err(
            "Host-side Exchange Disk file transfer requires macOS native HFS+ and ditto."
                .to_string(),
        );
    }
    crate::volumes::require_host_hfs_tools()?;
    let ditto = Path::new("/usr/bin/ditto");
    if !ditto.is_file() {
        return Err(
            "The macOS metadata-preserving copy helper is missing (/usr/bin/ditto).".to_string(),
        );
    }
    Ok(ditto)
}

fn ditto_copy_file(
    ditto: &Path,
    source: &Path,
    destination: &Path,
    action: &str,
) -> Result<(), String> {
    let output = std::process::Command::new(ditto)
        .args(["--rsrc", "--extattr"])
        .arg(source)
        .arg(destination)
        .output()
        .map_err(|e| format!("Could not run {}: {}", ditto.display(), e))?;
    if output.status.success() {
        return Ok(());
    }
    let detail = format!(
        "{}{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    )
    .trim()
    .to_string();
    Err(if detail.is_empty() {
        format!("{}.", action)
    } else {
        format!("{}: {}", action, detail)
    })
}

// Inspiration: pappadf's Granny Smith #416 and draft #511 (a13be00a96)
// highlighted files that look empty when only the data fork is counted.
// SheepStation #44 prompted this independent read-back check before publication.
// Keep the transfer receipt's public bytes and SHA-256 scoped to the data fork.
#[derive(Debug, PartialEq, Eq)]
struct ExchangeFileIdentity {
    bytes: u64,
    sha256: String,
    resource_sha256: Option<String>,
    type_creator: [u8; 8],
}

fn exchange_file_identity(path: &Path) -> Result<ExchangeFileIdentity, String> {
    let meta = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err("Exchange Disk verification requires a regular file.".to_string());
    }
    let file = fs::File::open(path).map_err(|e| e.to_string())?;
    // The best-effort capacity estimate treats every metadata error as zero.
    // Verification must fail closed if either fork cannot be inspected.
    let resource_bytes = crate::volumes::resource_fork_len_from_file(&file)?;
    let resource_sha256 = if resource_bytes == 0 {
        None
    } else {
        Some(disk_sha256(&path.join("..namedfork/rsrc"))?)
    };
    Ok(ExchangeFileIdentity {
        bytes: meta.len(),
        sha256: disk_sha256(path)?,
        resource_sha256,
        type_creator: crate::volumes::finder_type_creator(&file)?,
    })
}

pub fn import_exchange_file(id: &str, source_path: &Path) -> Result<ExchangeTransfer, String> {
    import_exchange_with_copy(id, source_path, ditto_copy_file)
}

fn import_exchange_with_copy(
    id: &str,
    source_path: &Path,
    copy: impl FnOnce(&Path, &Path, &Path, &str) -> Result<(), String>,
) -> Result<ExchangeTransfer, String> {
    let _storage_lock = lock_storage(id)?;
    let disk = exchange_disk_for_host_access(id)?;
    let ditto = require_exchange_ditto()?;
    let source = source_path
        .canonicalize()
        .map_err(|e| format!("Could not resolve the import file: {}", e))?;
    if !source.is_file() {
        return Err("Choose one regular file to import.".to_string());
    }
    let name = source
        .file_name()
        .and_then(|value| value.to_str())
        .ok_or("The import filename is not valid UTF-8.")?;
    validate_exchange_name(name)?;
    let bytes = fs::metadata(&source).map_err(|e| e.to_string())?.len();
    crate::volumes::check_host_file_forks(&source)?;
    let total_bytes = bytes.saturating_add(crate::volumes::resource_fork_len(&source));
    if total_bytes >= EXCHANGE_DISK_BYTES.saturating_sub(4 * 1024 * 1024) {
        return Err("The file is too large for the managed 256 MiB Exchange Disk.".to_string());
    }
    let expected = exchange_file_identity(&source)?;
    let vm_dir = vm_dir_for(id);
    let staged = vm_dir.join(".exchange.dsk.importing");
    let previous = vm_dir.join(".exchange.dsk.previous");
    // Reconcile any retained Exchange mount before touching `.exchange.dsk.importing` or
    // attaching again so a prior crash or failed detach cannot orphan a live macOS device.
    crate::volumes::reconcile_native_recovery(&vm_dir, &disk)?;
    crate::volumes::reconcile_native_recovery(&vm_dir, &staged)?;
    let _ = fs::remove_file(&staged);
    let _ = fs::remove_file(&previous);

    let available = available_space(&vm_dir)?;
    if available < EXCHANGE_DISK_BYTES.saturating_add(EXCHANGE_DISK_HEADROOM_BYTES) {
        return Err(
            "Import needs capacity for a staged Exchange Disk plus 0.25 GiB safety headroom."
                .to_string(),
        );
    }
    copy_or_clone(&disk, &staged, true)?;

    let mut home = crate::volumes::HfsHome::create(vm_dir.join(".exchange-hfs-home"))?;
    let verify = home.path().join("verify-output");
    let mounted_result = (|| -> Result<(), String> {
        crate::volumes::hfs_mount(&staged, home.path())?;
        let mounted_target = home.path().join("volume").join(name);
        if fs::symlink_metadata(&mounted_target).is_ok_and(|meta| meta.is_dir()) {
            return Err(format!(
                "A folder named '{}' already exists on the Exchange Disk.",
                name
            ));
        }
        copy(ditto, &source, &mounted_target, "Could not import the file")?;
        crate::volumes::hfs_get_path(name, &verify, home.path())?;
        if exchange_file_identity(&verify)? != expected {
            return Err(
                "The staged Exchange Disk failed verification of the file forks or Finder type and creator. The prior disk remains active."
                    .to_string(),
            );
        }
        Ok(())
    })();
    let _ = fs::remove_file(&verify);
    let detached = crate::volumes::hfs_unmount(home.path());
    if detached.is_err() {
        home.retain_recovery();
    }
    if let Err(error) = detached.and(mounted_result) {
        // Keep staged backing intact if macOS failed to detach so recovery state stays valid.
        if !home.path().join("mount.json").exists() {
            let _ = fs::remove_file(&staged);
        }
        return Err(error);
    }

    fs::rename(&disk, &previous)
        .map_err(|e| format!("Could not stage the prior Exchange Disk: {}", e))?;
    if let Err(error) = fs::rename(&staged, &disk) {
        let _ = fs::rename(&previous, &disk);
        let _ = fs::remove_file(&staged);
        return Err(format!(
            "Could not publish the imported Exchange Disk: {}",
            error
        ));
    }
    let _ = fs::remove_file(&previous);
    Ok(ExchangeTransfer {
        guest_name: name.to_string(),
        host_path: source.to_string_lossy().into_owned(),
        bytes: expected.bytes,
        sha256: expected.sha256,
    })
}

pub fn export_exchange_file(
    id: &str,
    guest_name: &str,
    destination_dir: &Path,
) -> Result<ExchangeTransfer, String> {
    let _storage_lock = lock_storage(id)?;
    validate_exchange_name(guest_name)?;
    let disk = exchange_disk_for_host_access(id)?;
    let _ditto = require_exchange_ditto()?;
    let destination_dir = destination_dir
        .canonicalize()
        .map_err(|e| format!("Could not resolve the export folder: {}", e))?;
    if !destination_dir.is_dir() {
        return Err("Choose an existing export folder.".to_string());
    }
    let destination = destination_dir.join(guest_name);
    if destination.exists() {
        return Err(format!(
            "{} already exists; choose another folder or move the existing file.",
            destination.display()
        ));
    }
    let staged = destination_dir.join(format!(".{}.exporting", guest_name));
    if staged.exists() {
        return Err(format!(
            "An interrupted export staging file already exists: {}",
            staged.display()
        ));
    }
    let vm_dir = vm_dir_for(id);
    // Reconcile any retained Exchange mount before attaching the live disk again, so an
    // interrupted export or import cannot leave two native mounts racing on `exchange.dsk`.
    crate::volumes::reconcile_native_recovery(&vm_dir, &disk)?;
    crate::volumes::reconcile_native_recovery(&vm_dir, &vm_dir.join(".exchange.dsk.importing"))?;
    let mut home = crate::volumes::HfsHome::create(vm_dir.join(".exchange-hfs-home"))?;
    let copied = (|| -> Result<(), String> {
        crate::volumes::hfs_mount(&disk, home.path())?;
        crate::volumes::hfs_get_path(guest_name, &staged, home.path())
    })();
    let detached = crate::volumes::hfs_unmount(home.path());
    if detached.is_err() {
        // Preserve `.exchange-hfs-home-*` (`mount.json`) intact so launch stays blocked
        // until the exact device is reconciled.
        home.retain_recovery();
    }
    if let Err(error) = detached.and(copied) {
        if fs::symlink_metadata(&staged).is_ok_and(|meta| meta.is_dir()) {
            let _ = fs::remove_dir_all(&staged);
        } else {
            let _ = fs::remove_file(&staged);
        }
        return Err(error);
    }
    let meta = match fs::symlink_metadata(&staged) {
        Ok(meta) => meta,
        Err(e) => {
            return Err(format!("Could not export '{}': {}", guest_name, e));
        }
    };
    if !meta.is_file() {
        if meta.is_dir() {
            let _ = fs::remove_dir_all(&staged);
        } else {
            let _ = fs::remove_file(&staged);
        }
        return Err(format!(
            "Could not export '{}': choose one regular file rather than a folder.",
            guest_name
        ));
    }
    let bytes = meta.len();
    let sha256 = disk_sha256(&staged)?;
    if let Err(e) = fs::rename(&staged, &destination) {
        let _ = fs::remove_file(&staged);
        return Err(format!("Could not publish the exported file: {}", e));
    }
    Ok(ExchangeTransfer {
        guest_name: guest_name.to_string(),
        host_path: destination.to_string_lossy().into_owned(),
        bytes,
        sha256,
    })
}

pub fn exchange_disk_plan(id: &str) -> Result<ExchangeDiskPlan, String> {
    let profile = get_profile(id)?;
    if let Some(reason) = profile.removable_device_topology_reason() {
        return Err(reason);
    }
    if !profile.is_installed_newworld() {
        return Err(
            "Managed Exchange Disk requires a verified installed NewWorld Mac.".to_string(),
        );
    }
    if profile.runtime_optical_media.is_some() {
        return Err(
            "Eject the retained runtime disc before attaching an Exchange Disk; both use device 1."
                .to_string(),
        );
    }
    if let Some(path) = profile.exchange_disk.as_deref() {
        let info = inspect_exchange_disk(Path::new(path))?;
        return Ok(ExchangeDiskPlan {
            logical_bytes: info.size,
            available_bytes: available_space(&vm_dir_for(id))?,
            safety_headroom_bytes: EXCHANGE_DISK_HEADROOM_BYTES,
            can_complete_safely: true,
            disk_name: Path::new(path)
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned(),
            volume: info.volume,
        });
    }
    let reusable = vm_dir_for(id).join("exchange.dsk");
    if reusable.is_file() {
        let info = inspect_exchange_disk(&reusable)?;
        return Ok(ExchangeDiskPlan {
            logical_bytes: info.size,
            available_bytes: available_space(&vm_dir_for(id))?,
            safety_headroom_bytes: EXCHANGE_DISK_HEADROOM_BYTES,
            can_complete_safely: true,
            disk_name: "exchange.dsk".to_string(),
            volume: info.volume,
        });
    }
    let available = available_space(&vm_dir_for(id))?;
    Ok(ExchangeDiskPlan {
        logical_bytes: EXCHANGE_DISK_BYTES,
        available_bytes: available,
        safety_headroom_bytes: EXCHANGE_DISK_HEADROOM_BYTES,
        can_complete_safely: available
            >= EXCHANGE_DISK_BYTES.saturating_add(EXCHANGE_DISK_HEADROOM_BYTES),
        disk_name: "exchange.dsk".to_string(),
        volume: "NewSheep Exchange".to_string(),
    })
}

fn pending_removable_import_path(id: &str) -> PathBuf {
    vm_dir_for(id).join(".removable-import.json")
}

fn sync_vm_directory(id: &str, boundary: &str) -> Result<(), String> {
    #[cfg(test)]
    {
        let mut state = TEST_DIRECTORY_SYNC_CALL.lock().unwrap();
        state.0 += 1;
        if state.1 == Some(state.0) {
            return Err(format!(
                "injected directory sync failure after {}",
                boundary
            ));
        }
    }
    fs::File::open(vm_dir_for(id))
        .and_then(|dir| dir.sync_all())
        .map_err(|e| format!("Could not make {} durable: {}", boundary, e))
}

fn write_pending_removable_import(id: &str, provenance: &SystemDiskImport) -> Result<(), String> {
    let pending = pending_removable_import_path(id);
    let staged = vm_dir_for(id).join(".removable-import.json.writing");
    // A crash before the sidecar rename leaves only this non-authoritative scratch file. The VM
    // storage lock makes it safe to discard before publishing a fresh, fully synced record.
    let _ = fs::remove_file(&staged);
    let data = serde_json::to_vec_pretty(&PendingRemovableImport {
        provenance: provenance.clone(),
    })
    .map_err(|e| format!("Could not encode removable-import recovery state: {}", e))?;
    let result = (|| {
        let mut file = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&staged)
            .map_err(|e| format!("Could not create removable-import recovery state: {}", e))?;
        file.write_all(&data)
            .map_err(|e| format!("Could not write removable-import recovery state: {}", e))?;
        file.sync_all()
            .map_err(|e| format!("Could not sync removable-import recovery state: {}", e))?;
        fs::rename(&staged, &pending)
            .map_err(|e| format!("Could not publish removable-import recovery state: {}", e))?;
        sync_vm_directory(id, "removable-import recovery state")?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_file(&staged);
    }
    result
}

fn recover_pending_removable_import(id: &str) -> Result<bool, String> {
    let pending = pending_removable_import_path(id);
    if !pending.is_file() {
        return Ok(false);
    }
    let record: PendingRemovableImport = serde_json::from_slice(
        &fs::read(&pending)
            .map_err(|e| format!("Could not read interrupted removable import: {}", e))?,
    )
    .map_err(|e| format!("Could not decode interrupted removable import: {}", e))?;
    let destination = vm_dir_for(id).join("removable.dsk");
    let profile = get_profile(id)?;
    let manifest_matches = profile.exchange_disk_kind.as_deref() == Some(REMOVABLE_KIND_IMPORTED)
        && profile
            .exchange_disk_import
            .as_ref()
            .map(|value| &value.source_sha256)
            == Some(&record.provenance.source_sha256);
    if manifest_matches {
        // Manifest commit transfers ownership to the guest. A leftover marker is stale bookkeeping,
        // so never compare the disk with its original source SHA after this point: legitimate guest
        // writes make that hash differ. Validate only owned path/media/writability, clear the marker,
        // and let the normal reconnect path handle an intentionally detached disk.
        inspect_exchange_disk(&destination)?;
        OpenOptions::new()
            .read(true)
            .write(true)
            .open(&destination)
            .map_err(|e| format!("The retained managed removable disk is not writable: {}", e))?;
        fs::remove_file(&pending).map_err(|e| {
            format!(
                "Could not clear completed removable-import recovery state: {}",
                e
            )
        })?;
        return Ok(profile.exchange_disk.as_deref().map(Path::new) == Some(destination.as_path()));
    }
    if profile.exchange_disk.is_some() || profile.runtime_optical_media.is_some() {
        return Err("An interrupted removable import cannot be recovered while other device-1 media is attached.".to_string());
    }
    let staged = vm_dir_for(id).join(".removable.dsk.importing");
    if !destination.exists() && staged.is_file() {
        verify_pending_removable_copy(&staged, &record.provenance)?;
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not recover the verified removable disk: {}", e))?;
        sync_vm_directory(id, "recovered removable disk publication")?;
    }
    if !destination.exists() {
        fs::remove_file(&pending).map_err(|e| {
            format!("The interrupted import has no managed copy, and its recovery marker could not be cleared: {}", e)
        })?;
        return Err("The interrupted removable import had no managed copy; its recovery state was cleared, so the import can be retried.".to_string());
    }
    verify_pending_removable_copy(&destination, &record.provenance)?;
    set_removable_disk(
        id,
        Some(destination),
        REMOVABLE_KIND_IMPORTED,
        Some(record.provenance),
    )?;
    fs::remove_file(&pending).map_err(|e| {
        format!(
            "Recovered the removable disk but could not clear its recovery state: {}",
            e
        )
    })?;
    Ok(true)
}

fn verify_pending_removable_copy(path: &Path, provenance: &SystemDiskImport) -> Result<(), String> {
    let metadata = fs::metadata(path).map_err(|e| {
        format!(
            "The interrupted removable import is missing its managed copy: {}",
            e
        )
    })?;
    if metadata.len() != provenance.logical_bytes || disk_sha256(path)? != provenance.source_sha256
    {
        return Err("The managed copy from an interrupted removable import no longer matches its verified recovery record.".to_string());
    }
    inspect_exchange_disk(path)?;
    OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .map_err(|e| {
            format!(
                "The recovered managed removable disk is not writable: {}",
                e
            )
        })?;
    Ok(())
}

fn removable_disk_import_plan_unlocked(id: &str, source_path: &str) -> Result<ImportPlan, String> {
    if recover_pending_removable_import(id)? {
        return Err("SheepStation recovered a previously interrupted removable-disk import. The verified managed copy is attached; review it before importing anything else.".to_string());
    }
    let profile = get_profile(id)?;
    if let Some(reason) = profile.removable_device_topology_reason() {
        return Err(reason);
    }
    if !profile.is_installed_newworld() {
        return Err("Removable disk images require a verified installed NewWorld Mac.".to_string());
    }
    if profile.runtime_optical_media.is_some() || profile.exchange_disk.is_some() {
        return Err(
            "Disconnect the current device-1 media before importing a removable disk image."
                .to_string(),
        );
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not resolve the removable disk image: {}", e))?;
    let vm_dir = vm_dir_for(id);
    if vm_dir.join("exchange.dsk").is_file() || vm_dir.join("removable.dsk").is_file() {
        return Err("This Mac already retains removable media. Reconnect that disk instead of replacing its guest-modified bytes.".to_string());
    }
    // macOS commonly canonicalizes /var to /private/var. Compare resolved paths so that aliasing
    // cannot make a bundle-local source look external and then be overwritten by publication.
    let resolved_vm_dir = vm_dir.canonicalize().unwrap_or_else(|_| vm_dir.clone());
    if source.starts_with(&resolved_vm_dir) {
        return Err("Choose a removable disk image outside this Mac's managed bundle.".to_string());
    }
    let info = inspect_exchange_disk(&source)?;
    let metadata = fs::metadata(&source)
        .map_err(|e| format!("Could not inspect {}: {}", source.display(), e))?;
    if metadata.len() != info.size {
        return Err("The removable disk changed while it was being inspected; try again when no other app is using it".to_string());
    }
    let allocated = allocated_bytes(&source)?;
    let available = available_space(&vm_dir)?;
    let required = info.size.saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    Ok(ImportPlan {
        disk_name: source
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned(),
        volume: info.volume,
        logical_bytes: info.size,
        allocated_bytes: allocated,
        available_bytes: available,
        worst_case_additional_bytes: info.size,
        safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
        requires_large_confirmation: info.size >= LARGE_BACKUP_BYTES,
        can_complete_safely: available >= required,
    })
}

pub fn removable_disk_import_plan(id: &str, source_path: &str) -> Result<ImportPlan, String> {
    let _storage_lock = lock_storage(id)?;
    removable_disk_import_plan_unlocked(id, source_path)
}

pub fn import_removable_disk_image(
    id: &str,
    source_path: &str,
    confirmed_full_copy: bool,
) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    let plan = removable_disk_import_plan_unlocked(id, source_path)?;
    if !plan.can_complete_safely {
        return Err(format!(
            "Import can require {:.2} GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before importing.",
            plan.worst_case_additional_bytes as f64 / 1073741824.0,
            plan.available_bytes as f64 / 1073741824.0
        ));
    }
    if plan.requires_large_confirmation && !confirmed_full_copy {
        return Err(
            "This large removable disk requires explicit confirmation before import".to_string(),
        );
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not resolve the removable disk image: {}", e))?;
    let vm_dir = vm_dir_for(id);
    let staged = vm_dir.join(".removable.dsk.importing");
    let destination = vm_dir.join("removable.dsk");
    let source_sha256 = disk_sha256(&source)?;
    let copy_method = match copy_or_clone(&source, &staged, confirmed_full_copy) {
        Ok(method) => method,
        Err(error) => {
            remove_staged_import_file(&staged);
            return Err(error);
        }
    };
    let mut recovery_published = false;
    let result = (|| {
        if fs::metadata(&staged).map_err(|e| e.to_string())?.len() != plan.logical_bytes {
            return Err(
                "The managed removable copy has a different logical size from its source"
                    .to_string(),
            );
        }
        if disk_sha256(&staged)? != source_sha256 {
            return Err("The managed removable copy failed SHA-256 verification".to_string());
        }
        if disk_sha256(&source)? != source_sha256 {
            return Err("The source removable disk changed during import; the incomplete copy was discarded".to_string());
        }
        inspect_exchange_disk(&staged)?;
        clear_user_immutable_flag(&staged)
            .map_err(|e| format!("Could not unlock the Mac-owned removable copy: {}", e))?;
        let metadata = fs::metadata(&staged).map_err(|e| e.to_string())?;
        let mut permissions = metadata.permissions();
        permissions.set_mode(permissions.mode() | 0o200);
        fs::set_permissions(&staged, permissions)
            .map_err(|e| format!("Could not make the Mac-owned removable copy writable: {}", e))?;
        // Guest ATA writes require a writable host backend. Prove that contract against only the
        // managed stage; the selected source's permissions and bytes remain untouched.
        OpenOptions::new()
            .read(true)
            .write(true)
            .open(&staged)
            .map_err(|e| format!("The Mac-owned removable copy is not writable: {}", e))?;
        let provenance = SystemDiskImport {
            source_path: source.to_string_lossy().into_owned(),
            source_sha256: source_sha256.clone(),
            logical_bytes: plan.logical_bytes,
            allocated_bytes: plan.allocated_bytes,
            copy_method: copy_method.clone(),
            volume: plan.volume.clone(),
            imported_at: now_timestamp(),
        };
        write_pending_removable_import(id, &provenance)?;
        recovery_published = true;
        #[cfg(test)]
        if *TEST_STOP_AFTER_REMOVABLE_SIDECAR.lock().unwrap() {
            return Err("injected stop after removable-import recovery publication".to_string());
        }
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the managed removable disk: {}", e))?;
        sync_vm_directory(id, "managed removable disk publication")?;
        Ok(provenance)
    })();
    let provenance = match result {
        Ok(provenance) => provenance,
        Err(error) => {
            if !recovery_published {
                let _ = fs::remove_file(pending_removable_import_path(id));
                remove_staged_import_file(&staged);
            }
            return Err(error);
        }
    };
    match set_removable_disk(
        id,
        Some(destination.clone()),
        REMOVABLE_KIND_IMPORTED,
        Some(provenance),
    ) {
        Ok(updated) => {
            // The manifest is now authoritative. Marker cleanup is best-effort because recovery
            // recognizes an exact manifest/provenance match as already committed; reporting the
            // whole import as failed here would invite a duplicate retry after guest ownership.
            let _ = fs::remove_file(pending_removable_import_path(id));
            Ok(updated)
        }
        Err(error) => {
            // The sidecar was durably written before publication. Keep both it and the verified
            // final disk so a later reconnect can finish the manifest commit; deleting here would
            // turn a cleanup failure or host crash into silent loss of a completed user import.
            Err(format!("Could not commit the removable-disk attachment: {}. The verified managed copy was retained for automatic recovery.", error))
        }
    }
}

pub fn reconnect_imported_removable_disk(id: &str) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    recover_pending_removable_import(id)?;
    let profile = get_profile(id)?;
    if profile.exchange_disk_kind.as_deref() != Some(REMOVABLE_KIND_IMPORTED)
        || profile.exchange_disk_import.is_none()
    {
        return Err("This Mac has no retained imported removable disk.".to_string());
    }
    if profile.exchange_disk.is_some() {
        let expected = vm_dir_for(id)
            .join("removable.dsk")
            .canonicalize()
            .map_err(|e| format!("Could not resolve retained removable media: {}", e))?;
        let attached = PathBuf::from(profile.exchange_disk.as_deref().unwrap())
            .canonicalize()
            .map_err(|e| format!("Could not resolve attached removable media: {}", e))?;
        if attached == expected {
            return Ok(profile);
        }
        return Err("A different removable attachment is already connected.".to_string());
    }
    set_removable_disk(
        id,
        Some(vm_dir_for(id).join("removable.dsk")),
        REMOVABLE_KIND_IMPORTED,
        profile.exchange_disk_import,
    )
}

pub fn create_managed_exchange_disk(id: &str) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    let plan = exchange_disk_plan(id)?;
    let existing = get_profile(id)?;
    if existing.exchange_disk.is_some() {
        return Ok(existing);
    }
    if existing.exchange_disk_kind.as_deref() == Some(REMOVABLE_KIND_IMPORTED)
        || vm_dir_for(id).join("removable.dsk").is_file()
    {
        return Err("This Mac retains an imported removable disk. Reconnect it before creating an Exchange Disk.".to_string());
    }
    let destination = vm_dir_for(id).join("exchange.dsk");
    if destination.is_file() {
        crate::volumes::reconcile_native_recovery(&vm_dir_for(id), &destination)?;
        inspect_exchange_disk(&destination)?;
        return set_managed_exchange_disk(id, Some(destination));
    }
    if !plan.can_complete_safely {
        return Err(format!(
            "The Exchange Disk can consume 0.25 GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before creating it.",
            plan.available_bytes as f64 / 1073741824.0
        ));
    }

    if !cfg!(target_os = "macos") {
        return Err(
            "Creating a managed Exchange Disk requires macOS native HFS+ support; no disk was created."
                .to_string(),
        );
    }
    crate::volumes::require_host_hfs_tools()?;
    let _ = crate::volumes::native_hfsplus_script()?;
    let sheep = crate::find_sheep_cli().ok_or_else(|| {
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string()
    })?;
    let vm_dir = vm_dir_for(id);
    let bare = vm_dir.join(".exchange.hfs.creating");
    let staged = vm_dir.join(".exchange.dsk.creating");
    let destination = vm_dir.join("exchange.dsk");
    let _ = fs::remove_file(&bare);
    let _ = fs::remove_file(&staged);

    let result = (|| {
        format_flat_hfs_volume(&bare, "NewSheep Exchange", EXCHANGE_DISK_BYTES)?;
        let wrapped = std::process::Command::new(&sheep)
            .args(["media", "wrap"])
            .arg(&bare)
            .args(["--output"])
            .arg(&staged)
            .arg("--writable")
            .output()
            .map_err(|e| format!("Could not add the ATA container: {}", e))?;
        if !wrapped.status.success() {
            return Err(format!(
                "Could not add the ATA container: {}{}",
                String::from_utf8_lossy(&wrapped.stdout),
                String::from_utf8_lossy(&wrapped.stderr)
            ));
        }
        let staged_info = inspect_exchange_disk(&staged)?;
        if staged_info.kind != "apm-hfsplus-ata" || staged_info.blessed_dir != 0 {
            return Err(format!(
                "The Exchange Disk unexpectedly staged kind '{}' with blessed directory {}.",
                staged_info.kind, staged_info.blessed_dir
            ));
        }
        crate::volumes::verify_native_hfsplus(&staged)?;
        fs::File::open(&staged)
            .and_then(|file| file.sync_all())
            .map_err(|e| format!("Could not make the staged Exchange Disk durable: {}", e))?;
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the Exchange Disk: {}", e))?;
        Ok(())
    })();
    let _ = fs::remove_file(&bare);
    if let Err(error) = result {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }

    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    match set_removable_disk_checked(id, Some(destination.clone()), REMOVABLE_KIND_EXCHANGE, None) {
        Ok(updated) => Ok(updated),
        Err(error) => {
            if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) { let _ = fs::remove_file(&destination); }
            Err(error.into())
        }
    }
}

pub fn set_managed_exchange_disk(id: &str, path: Option<PathBuf>) -> Result<VmProfile, String> {
    if path.is_none() {
        let profile = get_profile(id)?;
        let kind = profile
            .exchange_disk_kind
            .as_deref()
            .unwrap_or(REMOVABLE_KIND_EXCHANGE);
        return set_removable_disk(id, None, kind, profile.exchange_disk_import);
    }
    set_removable_disk(id, path, REMOVABLE_KIND_EXCHANGE, None)
}

fn set_removable_disk(id:&str,path:Option<PathBuf>,kind:&str,import:Option<SystemDiskImport>)->Result<VmProfile,String>{
    set_removable_disk_checked(id,path,kind,import).map_err(Into::into)
}
fn set_removable_disk_checked(id:&str,path:Option<PathBuf>,kind:&str,import:Option<SystemDiskImport>)->Result<VmProfile,ManifestCommitError>{
    let prepare=|| ->Result<(ManifestSnapshot,VmProfile),String> {

    if kind != REMOVABLE_KIND_EXCHANGE && kind != REMOVABLE_KIND_IMPORTED {
        return Err(format!("Unsupported removable disk kind '{}'.", kind));
    }
    if let Some(candidate) = path.as_deref() {
        let vm_dir = vm_dir_for(id);
        let resolved = candidate
            .canonicalize()
            .map_err(|e| format!("Could not resolve the Exchange Disk: {}", e))?;
        let resolved_vm = vm_dir.canonicalize().unwrap_or(vm_dir);
        let expected_name = if kind == REMOVABLE_KIND_IMPORTED {
            "removable.dsk"
        } else {
            "exchange.dsk"
        };
        if !resolved.starts_with(&resolved_vm)
            || resolved.file_name().and_then(|v| v.to_str()) != Some(expected_name)
        {
            return Err(format!(
                "The removable disk must be this Mac's own {}.",
                expected_name
            ));
        }
        inspect_exchange_disk(&resolved)?;
    }
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|profile| profile.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    if let Some(reason) = vm.removable_device_topology_reason() {
        return Err(reason);
    }
    if !vm.is_installed_newworld() {
        return Err(
            "Managed Exchange Disk requires a verified installed NewWorld Mac.".to_string(),
        );
    }
    if path.is_some() && vm.runtime_optical_media.is_some() {
        return Err(
            "Eject the retained runtime disc before attaching an Exchange Disk; both use device 1."
                .to_string(),
        );
    }
    vm.exchange_disk = path.map(|value| value.to_string_lossy().into_owned());
    // Disconnect retains kind/provenance because the VM-owned bytes remain available for an
    // explicit reconnect. Old manifests with no kind still migrate as managed Exchange Disks.
    vm.exchange_disk_kind = Some(kind.to_string());
    if import.is_some() || kind == REMOVABLE_KIND_EXCHANGE {
        vm.exchange_disk_import = import;
    }
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    Ok((vms,updated))
    };
    let (vms,updated)=prepare()?;
    save_manifest_checked(&vms)?;
    Ok(updated)
}

fn validate_recovery_media(record: &DiskBackup, path: &Path) -> Result<(), String> {
    if record.newworld_boot_role.as_deref() != Some(NEWWORLD_BOOT_INSTALLED) {
        return Ok(());
    }
    let sheep = crate::find_sheep_cli()
        .ok_or("Could not locate the sheep media validator for an installed-disk restore")?;
    let output = std::process::Command::new(sheep)
        .args(["media", "inspect"])
        .arg(path)
        .output()
        .map_err(|e| format!("Could not validate recovery media: {}", e))?;
    let stdout = String::from_utf8_lossy(&output.stdout);
    if !output.status.success() || !stdout.lines().any(|line| line == "ATA driver       yes") {
        let detail = String::from_utf8_lossy(&output.stderr);
        return Err(format!(
            "Recovery disk is not a bootable ATA/APM system disk: {}",
            detail.trim()
        ));
    }
    Ok(())
}

fn copy_or_clone(src: &Path, dst: &Path, allow_full_copy: bool) -> Result<String, String> {
    #[cfg(target_os = "macos")]
    {
        let src_c = CString::new(src.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        let dst_c = CString::new(dst.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        #[cfg(test)]
        let force_clone_error = *TEST_FORCE_CLONE_ERROR.lock().unwrap();
        #[cfg(not(test))]
        let force_clone_error = false;
        if !force_clone_error && unsafe { clonefile(src_c.as_ptr(), dst_c.as_ptr(), 0) } == 0 {
            return Ok("copy-on-write clone".to_string());
        }
        let clone_error = if force_clone_error {
            std::io::Error::new(std::io::ErrorKind::Unsupported, "injected clone failure")
        } else {
            std::io::Error::last_os_error()
        };
        let _ = fs::remove_file(dst);
        if !allow_full_copy {
            return Err(format!(
                "A copy-on-write clone is unavailable ({}). Review and confirm the full-copy capacity plan before continuing.",
                clone_error
            ));
        }
    }
    #[cfg(not(target_os = "macos"))]
    if !allow_full_copy {
        return Err("This filesystem requires confirmation for a full disk copy".to_string());
    }
    fs::copy(src, dst).map_err(|e| format!("Disk copy failed: {}", e))?;
    Ok("full copy".to_string())
}

pub fn backup_plan(id: &str) -> Result<BackupPlan, String> {
    let profile = get_profile(id)?;
    let disk = owned_newworld_disk(&profile)?;
    let metadata = fs::metadata(&disk).map_err(|e| e.to_string())?;
    let logical = metadata.len();
    let allocated = allocated_bytes(&disk)?;
    let available = available_space(&vm_dir_for(id))?;
    let required = logical.saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    Ok(BackupPlan {
        disk_name: disk
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned(),
        logical_bytes: logical,
        allocated_bytes: allocated,
        available_bytes: available,
        worst_case_additional_bytes: logical,
        safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
        requires_large_confirmation: logical >= LARGE_BACKUP_BYTES,
        can_complete_safely: available >= required,
        retention_count: BACKUP_RETENTION_COUNT,
    })
}

pub fn list_disk_backups(id: &str) -> Result<Vec<DiskBackup>, String> {
    let profile = get_profile(id)?;
    owned_newworld_disk(&profile)?;
    let dir = backups_dir(id);
    if !dir.exists() {
        return Ok(Vec::new());
    }
    let mut records = Vec::new();
    for entry in fs::read_dir(&dir).map_err(|e| format!("Could not list backups: {}", e))? {
        let path = entry.map_err(|e| e.to_string())?.path();
        if !path.is_dir()
            || path
                .file_name()
                .and_then(|value| value.to_str())
                .is_some_and(|value| value.starts_with(".creating-"))
        {
            continue;
        }
        let metadata_path = path.join("backup.json");
        let data = fs::read(&metadata_path)
            .map_err(|e| format!("Could not read {}: {}", metadata_path.display(), e))?;
        let record: DiskBackup = serde_json::from_slice(&data)
            .map_err(|e| format!("Invalid backup record {}: {}", metadata_path.display(), e))?;
        if record.vm_id == id {
            records.push(record);
        }
    }
    records.sort_by(|a, b| b.id.cmp(&a.id));
    Ok(records)
}

fn prune_disk_backups(id: &str) -> Result<(), String> {
    #[cfg(test)]
    if *TEST_PRUNE_ERROR.lock().unwrap() {
        return Err("injected backup cleanup failure".to_string());
    }
    let records = list_disk_backups(id)?;
    for record in records.into_iter().skip(BACKUP_RETENTION_COUNT) {
        fs::remove_dir_all(backups_dir(id).join(&record.id))
            .map_err(|e| format!("Could not prune backup {}: {}", record.id, e))?;
    }
    Ok(())
}

pub fn create_disk_backup(id: &str, confirmed_full_copy: bool) -> Result<DiskBackup, String> {
    let owner = lock_local_storage(id)?;
    let outcome = create_disk_backup_with_reason(id, confirmed_full_copy, "manual");
    finish_local_storage(owner, outcome)
}

fn validate_backup_plan(plan: &BackupPlan, confirmed_full_copy: bool) -> Result<(), String> {
    if !plan.can_complete_safely {
        return Err(format!(
            "Backup can require {:.2} GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before backing up.",
            plan.worst_case_additional_bytes as f64 / 1073741824.0,
            plan.available_bytes as f64 / 1073741824.0
        ));
    }
    if plan.requires_large_confirmation && !confirmed_full_copy {
        return Err(
            "This large logical disk requires explicit confirmation before backup".to_string(),
        );
    }
    Ok(())
}

fn create_disk_backup_with_reason(
    id: &str,
    confirmed_full_copy: bool,
    reason: &str,
) -> Result<DiskBackup, String> {
    let profile = get_profile(id)?;
    let src = owned_newworld_disk(&profile)?;
    let plan = backup_plan(id)?;
    validate_backup_plan(&plan, confirmed_full_copy)?;
    let timestamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs();
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .subsec_nanos();
    let backup_id = format!("{}-{:08x}", timestamp, nonce);
    let dir = backups_dir(id);
    fs::create_dir_all(&dir).map_err(|e| format!("Could not create backup directory: {}", e))?;
    let staging = dir.join(format!(".creating-{}", backup_id));
    let committed = dir.join(&backup_id);
    fs::create_dir(&staging).map_err(|e| format!("Could not stage backup: {}", e))?;
    let extension = src
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or("dsk");
    let disk_file = format!("disk.{}", extension);
    let dst = staging.join(&disk_file);
    let create_result = (|| -> Result<DiskBackup, String> {
        let copy_method = copy_or_clone(&src, &dst, confirmed_full_copy)?;
        fs::File::open(&dst)
            .and_then(|file| file.sync_all())
            .map_err(|e| format!("Could not sync backup disk: {}", e))?;
        let record = DiskBackup {
            id: backup_id.clone(),
            vm_id: profile.id.clone(),
            vm_name: profile.name.clone(),
            created_at: timestamp.to_string(),
            disk_file,
            logical_bytes: plan.logical_bytes,
            allocated_bytes: allocated_bytes(&dst)?,
            sha256: disk_sha256(&dst)?,
            copy_method,
            reason: reason.to_string(),
            cleanup_warning: None,
            storage_topology: profile.storage_topology.clone(),
            installer_partition: profile.installer_partition,
            installed_partition: profile.installed_partition,
            active_boot_partition: profile.active_boot_partition,
            newworld_boot_role: profile.newworld_boot_role.clone(),
            hosted_opengl: profile.hosted_opengl,
        };
        let metadata_path = staging.join("backup.json");
        let metadata = serde_json::to_vec_pretty(&record).map_err(|e| e.to_string())?;
        let mut metadata_file = fs::File::create(&metadata_path)
            .map_err(|e| format!("Could not create backup record: {}", e))?;
        metadata_file
            .write_all(&metadata)
            .map_err(|e| format!("Could not write backup record: {}", e))?;
        metadata_file
            .sync_all()
            .map_err(|e| format!("Could not sync backup record: {}", e))?;
        fs::File::open(&staging)
            .and_then(|file| file.sync_all())
            .map_err(|e| format!("Could not sync staged backup: {}", e))?;
        fs::rename(&staging, &committed)
            .map_err(|e| format!("Could not publish backup atomically: {}", e))?;
        let _ = fs::File::open(&dir).and_then(|file| file.sync_all());
        Ok(record)
    })();
    let mut record = match create_result {
        Ok(record) => record,
        Err(error) => {
            let _ = fs::remove_dir_all(&staging);
            return Err(error);
        }
    };
    if let Err(error) = prune_disk_backups(id) {
        record.cleanup_warning = Some(error);
    }
    Ok(record)
}

pub fn restore_disk_backup(id: &str, backup_id: &str) -> Result<String, String> {
    let owner = lock_local_storage(id)?;
    let outcome = restore_disk_backup_owned(id, backup_id);
    finish_local_storage(owner, outcome)
}

// The only helper below is media inspect: the pinned sheep implementation opens
// the image read-only and mounts nothing. Copy/clone, sync, hashes and metadata
// publication are synchronous app-owned work; no external writer escapes here.
fn restore_disk_backup_owned(id: &str, backup_id: &str) -> Result<String, String> {
    // #2681 (maintainer decision 2026-10-31, option a): a Mac with an NVRAM device (on or
    // off) may restore its disk, and its PRAM store is left exactly as it is, as on a real
    // Mac where restoring a disk does not touch PRAM. Technical: this function only stages
    // and replaces the system disk under `disks/`; it never opens, reads, moves or rewrites
    // `nvram-state` or the profile's NVRAM fields. What this does NOT establish: that the
    // restored guest and the current PRAM agree (for example a startup-disk setting); Mac
    // OS reconciles that itself at boot, as real hardware does. An UNBOUND namespace is
    // still unknown state and refuses through the legacy guard exactly as before.
    if get_profile(id).is_ok_and(|p| p.native_nvram_device.is_some()) {
        crate::nvram_ownership::require_settled_bundle(&vm_dir_for(id), "restore this disk")?;
    } else {
        crate::nvram_ownership::require_legacy_bundle(&vm_dir_for(id), "Disk-only restore")?;
    }
    let mut vms = load_manifest();
    let index = vms
        .iter()
        .position(|vm| vm.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    let current = owned_newworld_disk(&vms[index])?;
    if backup_id.is_empty()
        || backup_id.contains('/')
        || backup_id.contains('\\')
        || backup_id.starts_with('.')
    {
        return Err("Backup ID is invalid".to_string());
    }
    let backup_dir = backups_dir(id).join(backup_id);
    let record_path = backup_dir.join("backup.json");
    let record: DiskBackup = serde_json::from_slice(
        &fs::read(&record_path).map_err(|e| format!("Backup record is unavailable: {}", e))?,
    )
    .map_err(|e| format!("Backup record is invalid: {}", e))?;
    if record.vm_id != id || record.storage_topology != vms[index].storage_topology {
        return Err("Backup does not belong to this Mac or storage topology".to_string());
    }
    if record.id != backup_id
        || Path::new(&record.disk_file)
            .file_name()
            .and_then(|value| value.to_str())
            != Some(record.disk_file.as_str())
    {
        return Err("Backup record contains an invalid disk identity".to_string());
    }
    let backup = backup_dir.join(&record.disk_file);
    if fs::metadata(&backup)
        .map_err(|e| format!("Backup disk is unavailable: {}", e))?
        .len()
        != record.logical_bytes
    {
        return Err("Backup disk size no longer matches its recovery record".to_string());
    }
    if disk_sha256(&backup)? != record.sha256 {
        return Err("Backup disk bytes no longer match its recovery record".to_string());
    }
    validate_recovery_media(&record, &backup)?;
    let available = available_space(&vm_dir_for(id))?;
    let required = record
        .logical_bytes
        .saturating_mul(2)
        .saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    if available < required {
        return Err(format!(
            "Restore preserves a pre-restore backup and stages the replacement, requiring up to {:.2} GiB plus safety headroom; only {:.2} GiB is available.",
            record.logical_bytes.saturating_mul(2) as f64 / 1073741824.0,
            available as f64 / 1073741824.0
        ));
    }
    let _rollback = create_disk_backup_with_reason(id, true, "pre-restore")?;
    let disks_dir = vm_dir_for(id).join("disks");
    fs::create_dir_all(&disks_dir)
        .map_err(|e| format!("Could not create restore staging directory: {}", e))?;
    let extension = current
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or("dsk");
    let staged = disks_dir.join(format!("restored-{}.{}", backup_id, extension));
    if staged.exists() {
        return Err("A restore generation with this backup ID already exists".to_string());
    }
    copy_or_clone(&backup, &staged, true)?;
    if disk_sha256(&staged)? != record.sha256 {
        let _ = fs::remove_file(&staged);
        return Err("Staged restore failed byte-integrity verification".to_string());
    }
    if let Err(error) = validate_recovery_media(&record, &staged) {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }
    if let Err(error) = fs::File::open(&staged).and_then(|file| file.sync_all()) {
        let _ = fs::remove_file(&staged);
        return Err(format!("Could not sync the staged restore: {}", error));
    }
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&staged);
    let prior_cleanup = crate::nvram_ownership::PreparedPath::capture(&current);
    vms[index].installer_partition = record.installer_partition;
    vms[index].installed_partition = record.installed_partition;
    vms[index].active_boot_partition = record.active_boot_partition;
    vms[index].newworld_boot_role = record.newworld_boot_role.clone();
    vms[index].newworld_boot_detail = None;
    // Older backups default to the Apple path. A disk-only restore cannot opt
    // the user in, and an installer cannot own the hosted bridge.
    vms[index].hosted_opengl &= record.hosted_opengl && vms[index].is_installed_newworld();
    vms[index].disk_paths[0] = staged.to_string_lossy().into_owned();
    if vms[index].is_native_separate_newworld() {
        vms[index].system_disk = Some(staged.to_string_lossy().into_owned());
    }
    vms[index].last_modified = Some(now_timestamp());
    if let Err(error) = save_manifest_checked(&vms) {
        if error.preserve_preparation() { return Err(format!("{}. Both prior and staged restore disks are preserved at {} and {}.", error, current.display(), staged.display())); }
        if cleanup.as_ref().is_some_and(|w| w.unchanged()) { let _ = fs::remove_file(&staged); }
        return Err(format!(
            "Could not commit restore: {}. The prior disk and manifest remain active.",
            error
        ));
    }
    if !prior_cleanup.as_ref().is_some_and(|w| w.unchanged()) { return Ok(format!("Restored backup {}. Prior disk identity changed; named contents remain at {}.", record.id, current.display())); }
    match fs::remove_file(&current) {
        Ok(()) => Ok(format!(
            "Restored backup {} ({})",
            record.id, record.copy_method
        )),
        Err(error) => Ok(format!(
            "Restored backup {}. The prior disk remains at {} because cleanup failed: {}",
            record.id,
            current.display(),
            error
        )),
    }
}

pub fn backup_disk(id: &str) -> Result<String, String> {
    let owner = lock_local_storage(id)?;
    let outcome = create_disk_backup_with_reason(id, false, "pre-role-swap").map(|record| format!(
        "Backed up {} using {}", record.disk_file, record.copy_method
    ));
    finish_local_storage(owner, outcome)
}

pub fn delete_profile(id: &str) -> Result<(), String> {
    // Whole-Mac deletion removes the bundle that owns handover/recovery artifacts. Use the same
    // per-VM lock as put-back so the ownership check and the complete staged deletion transaction
    // are one serialization boundary; otherwise recovery can publish saved changes into a bundle
    // deletion already decided was safe.
    let _storage_lock = lock_storage(id)?;
    let mut vms = load_manifest();
    if let Some(profile) = vms.iter().find(|vm| vm.id == id) {
        let active: Vec<&str> = profile
            .writable_volumes
            .iter()
            .filter(|volume| volume.is_handed_over())
            .map(|volume| volume.label.as_str())
            .collect();
        let retained: Vec<&str> = profile
            .writable_volumes
            .iter()
            .filter(|volume| volume.has_retained_recovery())
            .map(|volume| volume.label.as_str())
            .collect();
        if !active.is_empty() {
            return Err(format!(
                "This Mac still has volumes on this computer for {}. Put them back before deleting the Mac.",
                active.join(", ")
            ));
        }
        if !retained.is_empty() {
            return Err(format!(
                "This Mac still has saved host changes for {}. Retry or explicitly discard those changes before deleting the Mac.",
                retained.join(", ")
            ));
        }
    }
    let initial_len = vms.len();
    vms.retain(|vm| vm.id != id);

    if vms.len() == initial_len {
        return Err(format!("Mac '{}' not found", id));
    }

    let vm_dir = vm_library_dir().join(id);
    let staged_dir = vm_dir.with_file_name(format!(".deleting-{}-{}", id, std::process::id()));
    let staged = vm_dir.exists();
    if staged {
        fs::rename(&vm_dir, &staged_dir).map_err(|e| {
            format!(
                "Could not stage Mac bundle {} for deletion: {}",
                vm_dir.display(),
                e
            )
        })?;
    }

    let cleanup = crate::nvram_ownership::PreparedPath::capture(&staged_dir);
    if let Err(commit_error) = save_manifest_checked(&vms) {
        if commit_error.preserve_preparation() || !cleanup.as_ref().is_some_and(|w| w.unchanged()) || !fs::symlink_metadata(&vm_dir).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound) { return Err(format!("{}. The deletion staging bundle is preserved at {}.", commit_error, staged_dir.display())); }
        if staged {
            return match fs::rename(&staged_dir, &vm_dir) {
                Ok(()) => Err(format!(
                    "Could not save Mac deletion: {}. The Mac bundle was restored.",
                    commit_error
                )),
                Err(rollback_error) => Err(format!(
                    "Could not save Mac deletion ({}) or restore its staged bundle ({}). The files remain at {}.",
                    commit_error,
                    rollback_error,
                    staged_dir.display()
                )),
            };
        }
        return Err(format!("Could not save Mac deletion: {}", commit_error));
    }

    if staged {
        if !cleanup.as_ref().is_some_and(|w| w.unchanged()) { return Err(format!("Profile removed; staged identity changed, so contents remain at {}.", staged_dir.display())); }
        fs::remove_dir_all(&staged_dir).map_err(|e| {
            format!(
                "The Mac profile was removed, but its files could not be deleted. They remain at {}: {}",
                staged_dir.display(),
                e
            )
        })?;
    }

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Seek, SeekFrom};
    use std::path::Path;

    fn minimal_wav() -> Vec<u8> {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(b"RIFF");
        bytes.extend_from_slice(&38u32.to_le_bytes());
        bytes.extend_from_slice(b"WAVEfmt ");
        bytes.extend_from_slice(&16u32.to_le_bytes());
        bytes.extend_from_slice(&1u16.to_le_bytes()); // PCM
        bytes.extend_from_slice(&1u16.to_le_bytes()); // mono
        bytes.extend_from_slice(&44_100u32.to_le_bytes());
        bytes.extend_from_slice(&88_200u32.to_le_bytes());
        bytes.extend_from_slice(&2u16.to_le_bytes());
        bytes.extend_from_slice(&16u16.to_le_bytes());
        bytes.extend_from_slice(b"data");
        bytes.extend_from_slice(&2u32.to_le_bytes());
        bytes.extend_from_slice(&0i16.to_le_bytes());
        bytes
    }

    fn minimal_aiff() -> Vec<u8> {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(b"FORM");
        bytes.extend_from_slice(&48u32.to_be_bytes());
        bytes.extend_from_slice(b"AIFFCOMM");
        bytes.extend_from_slice(&18u32.to_be_bytes());
        bytes.extend_from_slice(&1u16.to_be_bytes()); // mono
        bytes.extend_from_slice(&1u32.to_be_bytes()); // one sample frame
        bytes.extend_from_slice(&16u16.to_be_bytes());
        // 44,100 as an IEEE 754 80-bit extended value, the rate encoding AIFF requires.
        bytes.extend_from_slice(&[0x40, 0x0e, 0xac, 0x44, 0, 0, 0, 0, 0, 0]);
        bytes.extend_from_slice(b"SSND");
        bytes.extend_from_slice(&10u32.to_be_bytes());
        bytes.extend_from_slice(&0u32.to_be_bytes()); // offset
        bytes.extend_from_slice(&0u32.to_be_bytes()); // block size
        bytes.extend_from_slice(&0i16.to_be_bytes());
        bytes
    }

    struct TestVmLibraryFixture {
        dir: PathBuf,
    }

    impl Drop for TestVmLibraryFixture {
        fn drop(&mut self) {
            // A failed assertion must not poison every later parallel cargo-test worker with
            // this process-global override. Drop runs during unwinding while the serial fixture
            // lock is still held, so no other VM test can observe a half-cleaned library.
            *TEST_DIR_OVERRIDE
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = None;
            fs::remove_dir_all(&self.dir).ok();
        }
    }

    pub(super) fn with_temp_dir<F: FnOnce(&Path)>(f: F) {
        // Several VM tests also temporarily set process-wide launcher environment
        // variables. Keep the whole fixture lifetime exclusive as well as keeping the
        // path override thread-local, so neither resource can leak between tests.
        let _serial = TEST_VM_LIBRARY_SERIAL
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let dir = std::env::temp_dir().join(format!(
            "silicon-sheep-test-{:x}",
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos() as u64
        ));
        fs::create_dir_all(&dir).unwrap();
        let mut override_dir = TEST_DIR_OVERRIDE
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        assert!(
            override_dir.replace(dir.clone()).is_none(),
            "nested VM library test override"
        );
        drop(override_dir);
        let fixture = TestVmLibraryFixture { dir };
        let _space = test_fixture_free_space();
        f(&fixture.dir);
    }

    #[test]
    fn library_fixtures_fake_free_space_and_restore_the_real_reading() {
        // A test inside either library fixture must not depend on the runner's free disk.
        with_temp_dir(|root| {
            assert_eq!(available_space(root).unwrap(), TEST_FIXTURE_FREE_SPACE_BYTES);
            // A capacity test can still choose its own value inside the fixture.
            *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(GIB);
            assert_eq!(available_space(root).unwrap(), GIB);
        });
        let root = std::env::temp_dir().join(format!("ns-free-space-{}", std::process::id()));
        fs::create_dir_all(&root).unwrap();
        test_with_library_root(&root, || {
            assert_eq!(available_space(&root).unwrap(), TEST_FIXTURE_FREE_SPACE_BYTES);
        });
        // Outside a fixture the override is gone (the next fixture cannot inherit a stale value).
        let _serial = TEST_VM_LIBRARY_SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        assert!(TEST_AVAILABLE_SPACE.lock().unwrap().is_none());
        drop(_serial);
        fs::remove_dir_all(&root).ok();
    }

    #[test]
    fn available_space_probes_existing_ancestor_when_library_dir_not_created_yet() {
        let base = std::env::temp_dir().join(format!(
            "ns-missing-vms-ancestor-{}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&base);
        fs::create_dir_all(&base).unwrap();
        let nonexistent = base.join("SheepStation").join("VMs");
        assert!(!nonexistent.exists());

        test_without_library_override(|| {
            let bytes = available_space(&nonexistent).expect(
                "available_space must walk to an existing ancestor when VMs does not exist yet",
            );
            assert!(bytes > 0);
            assert!(
                !nonexistent.exists(),
                "read-only space check must not create the VMs directory"
            );
        });
        fs::remove_dir_all(&base).ok();
    }

    #[test]
    fn available_space_does_not_skip_non_directory_ancestors() {
        let base = std::env::temp_dir().join(format!("ns-invalid-vms-ancestor-{}", std::process::id()));
        fs::create_dir_all(&base).unwrap();
        let file = base.join("SheepStation");
        fs::write(&file, b"not a directory").unwrap();
        test_without_library_override(|| {
            let error = available_space(&file.join("VMs")).unwrap_err();
            assert!(error.starts_with("Could not measure available storage"), "{error}");
        });
        fs::remove_dir_all(&base).unwrap();
    }

    #[test]
    fn a_panicked_vm_fixture_clears_its_process_global_override() {
        let result = std::panic::catch_unwind(|| with_temp_dir(|_| panic!("intentional fixture failure")));
        assert!(result.is_err());
        // This used to panic with "nested VM library test override", hiding the first failure
        // behind every later VM test worker.
        with_temp_dir(|_| assert!(TEST_DIR_OVERRIDE.lock().unwrap().is_some()));
    }

    pub(super) fn sample_request() -> CreateVmRequest {
        CreateVmRequest {
            name: "Test Mac".to_string(),
            rom_path: "/Users/Shared/macemu/test.rom".to_string(),
            rom_override: String::new(),
            media_rom: None,
            ram_mb: 256,
            disk_mode: "create".to_string(),
            disk_size_gb: 2.0,
            disk_path: String::new(),
            cd_path: String::new(),
            screen: "win/1024/768".to_string(),
            os_target: String::new(),
            machine_target: "oldworld".to_string(),
            target_disk_mode: "none".to_string(),
            target_disk_size_gb: 0.0,
            target_disk_path: String::new(),
            storage_topology: String::new(),
            confirmed_full_copy: false,
            install_unclassic: false,
            system_disk_gib: None,
            native_nvram: None,
            sheepssl: None,
            machine_type: None,
        }
    }

    #[test]
    fn newworld_persistent_target_defaults_to_native_separate_storage() {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.target_disk_mode = "create".to_string();
        assert_eq!(
            resolved_newworld_storage_topology(&req).unwrap(),
            Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1)
        );

        req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();
        assert_eq!(
            resolved_newworld_storage_topology(&req).unwrap(),
            Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1)
        );
    }

    #[test]
    fn newworld_storage_topology_rejects_unknown_or_targetless_values() {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.storage_topology = "future-layout".to_string();
        assert!(resolved_newworld_storage_topology(&req)
            .unwrap_err()
            .contains("Unsupported NewWorld storage topology"));

        req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();
        assert!(resolved_newworld_storage_topology(&req)
            .unwrap_err()
            .contains("requires targetDiskMode"));
    }

    fn writable_ata_fixture(dir: &Path, name: &str) -> PathBuf {
        let bare = dir.join(format!("{}.hfs", name));
        let mut bytes = vec![0u8; 24 * 512];
        bytes[0..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
        let mdb = 2 * 512;
        bytes[mdb..mdb + 2].copy_from_slice(&0x4244u16.to_be_bytes());
        bytes[mdb + 0x24] = name.len() as u8;
        bytes[mdb + 0x25..mdb + 0x25 + name.len()].copy_from_slice(name.as_bytes());
        bytes[mdb + 0x5c..mdb + 0x60].copy_from_slice(&2u32.to_be_bytes());
        fs::write(&bare, bytes).unwrap();
        let output = dir.join(format!("{}.dsk", name));
        let sheep = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
        let wrapped = std::process::Command::new(sheep)
            .args(["media", "wrap"])
            .arg(&bare)
            .args(["--output"])
            .arg(&output)
            .arg("--writable")
            .output()
            .unwrap();
        assert!(
            wrapped.status.success(),
            "{}",
            String::from_utf8_lossy(&wrapped.stderr)
        );
        output
    }

    #[cfg(target_os = "macos")]
    fn formatted_exchange_fixture(dir: &Path) -> Option<PathBuf> {
        crate::volumes::require_host_hfs_tools().ok()?;
        let bare = dir.join("formatted-exchange.hfsplus.dsk");
        let _ = fs::remove_file(&bare);
        format_flat_hfs_volume(&bare, "NewSheep Exchange", 4 * 1024 * 1024).ok()?;
        let output = dir.join("formatted-exchange.dsk");
        let sheep = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
        let wrapped = std::process::Command::new(sheep)
            .args(["media", "wrap"])
            .arg(&bare)
            .args(["--output"])
            .arg(&output)
            .arg("--writable")
            .output()
            .ok()?;
        wrapped.status.success().then_some(output)
    }

    /// Cross-platform synthetic `apm-hfsplus-ata` fixture built without `hdiutil`, so
    /// Linux CI and macOS tests can both exercise Exchange Disk inspection/platform guards.
    fn hfsplus_ata_fixture(dir: &Path, name: &str) -> PathBuf {
        let hfs_blocks = 16u32;
        let total_blocks = 64 + hfs_blocks;
        let mut spud = vec![0u8; total_blocks as usize * 512];
        // Block 0: DDM ('ER', block_size=512, block_count=total_blocks)
        spud[0..2].copy_from_slice(b"ER");
        spud[2..4].copy_from_slice(&512u16.to_be_bytes());
        spud[4..8].copy_from_slice(&total_blocks.to_be_bytes());
        // Partition 1: Apple_partition_map
        let p1 = 512;
        spud[p1..p1 + 2].copy_from_slice(b"PM");
        spud[p1 + 4..p1 + 8].copy_from_slice(&2u32.to_be_bytes());
        spud[p1 + 8..p1 + 12].copy_from_slice(&1u32.to_be_bytes());
        spud[p1 + 12..p1 + 16].copy_from_slice(&2u32.to_be_bytes());
        spud[p1 + 16..p1 + 21].copy_from_slice(b"Apple");
        spud[p1 + 48..p1 + 67].copy_from_slice(b"Apple_partition_map");
        spud[p1 + 88..p1 + 92].copy_from_slice(&0x3fu32.to_be_bytes());
        // Partition 2: Apple_HFS with non-journaled HFS+ ('H+') volume header
        let p2 = 2 * 512;
        spud[p2..p2 + 2].copy_from_slice(b"PM");
        spud[p2 + 4..p2 + 8].copy_from_slice(&2u32.to_be_bytes());
        spud[p2 + 8..p2 + 12].copy_from_slice(&64u32.to_be_bytes());
        spud[p2 + 12..p2 + 16].copy_from_slice(&hfs_blocks.to_be_bytes());
        let name_bytes = &name.as_bytes()[..name.len().min(31)];
        spud[p2 + 16..p2 + 16 + name_bytes.len()].copy_from_slice(name_bytes);
        spud[p2 + 48..p2 + 57].copy_from_slice(b"Apple_HFS");
        spud[p2 + 88..p2 + 92].copy_from_slice(&0x4000_037fu32.to_be_bytes());
        spud[(64 + 2) * 512..(64 + 2) * 512 + 2].copy_from_slice(b"H+");

        let spud_path = dir.join(format!("{}.spud.dsk", name));
        fs::write(&spud_path, spud).unwrap();
        let output = dir.join(format!("{}.hfsplus-ata.dsk", name));
        let sheep = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
        let wrapped = std::process::Command::new(sheep)
            .args(["media", "wrap"])
            .arg(&spud_path)
            .args(["--output"])
            .arg(&output)
            .arg("--writable")
            .output()
            .unwrap();
        assert!(
            wrapped.status.success(),
            "{}",
            String::from_utf8_lossy(&wrapped.stderr)
        );
        output
    }

    /// Build a clean PATH that carries only Python 3.11+ (for `sheep`) plus `/usr/bin:/bin`,
    /// guaranteeing no Homebrew directory (`hfsutils`: `hformat`/`hmount`/`hcopy`/`humount`) is visible.
    #[cfg(target_os = "macos")]
    fn path_without_hfsutils(dir: &Path) -> std::ffi::OsString {
        let bin = dir.join("clean-bin");
        let _ = fs::create_dir_all(&bin);
        let python = crate::python_runtime::interpreter();
        let link = bin.join("python3");
        let _ = fs::remove_file(&link);
        #[cfg(unix)]
        std::os::unix::fs::symlink(&python, &link).unwrap();
        for tool in ["hformat", "hmount", "hcopy", "humount"] {
            assert!(!bin.join(tool).exists(), "{tool} must not exist in {bin:?}");
            assert!(!Path::new("/usr/bin").join(tool).exists(), "{tool} must not exist in /usr/bin");
            assert!(!Path::new("/bin").join(tool).exists(), "{tool} must not exist in /bin");
        }
        std::env::join_paths([bin, PathBuf::from("/usr/bin"), PathBuf::from("/bin")]).unwrap()
    }

    fn small_native_profile() -> VmProfile {
        small_native_profile_with_disk(LEGACY_SYSTEM_DISK_FILE)
    }

    /// `disk_file` is the bundle's system disk file: `system.dsk` for a pre-#2653 Mac, a
    /// Mac-named file for one made after it.
    fn small_native_profile_with_disk(disk_file: &str) -> VmProfile {
        let id = "small-native.sheepvm".to_string();
        let dir = vm_library_dir().join(&id);
        fs::create_dir_all(&dir).unwrap();
        let disk = dir.join(disk_file);
        fs::File::create(&disk)
            .unwrap()
            .set_len(1024 * 1024)
            .unwrap();
        fs::write(dir.join("prefs"), "machine newworld\nnocdrom true\n").unwrap();
        let profile = VmProfile {
            id,
            name: "Small Native Mac".to_string(),
            rom_path: String::new(),
            rom_override: None,
            media_rom: None,
            ram_mb: 256,
            disk_paths: vec![disk.to_string_lossy().into_owned()],
            cd_path: String::new(),
            screen: "win/640/480".to_string(),
            shared_disk_warning: None,
            os_version: None,
            os_target: Some("macos922".to_string()),
            machine_target: "newworld".to_string(),
            ati_graphics: false,
            graphics_adapter: None,
        graphics_choice_remembered: false,
            r100_graphics: false,
            graphics_policy_version: 1,
            graphics_adapter_screens: std::collections::BTreeMap::new(),
            seamless: false,
            microphone_enabled: false,
            microphone_device: None,
            camera_enabled: false,
            camera_device: None,
            hosted_opengl: false,
            host_3d_backend: None,
            disk_transfer_mode: None,
            auto_confirm_repair: None,
        printer_open_preview: None,
            guest_virtual_memory: None,
            system_architecture: None,
            machine_type: None,
            newclassic_snapshot: None,
            description: None,
            created_at: Some(now_timestamp()),
            last_booted: None,
            last_modified: Some(now_timestamp()),
            installer_partition: None,
            installed_partition: None,
            active_boot_partition: None,
            storage_topology: Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string()),
            installer_media: Some("/external/read-only-installer.iso".to_string()),
            system_disk: Some(disk.to_string_lossy().into_owned()),
            runtime_optical_media: None,
            exchange_disk: None,
            exchange_disk_kind: None,
            exchange_disk_import: None,
            newworld_boot_role: Some(NEWWORLD_BOOT_INSTALLER.to_string()),
            newworld_boot_detail: None,
            system_disk_import: None,
            system_disk_format: None,
            unclassic: None,
            system_disk_bytes: None,
            startup_sound: None,
            startup_sound_name: None,
            writable_volumes: Vec::new(),
            native_nvram_device: None,
            native_nvram_disabled: false,
            guest_tools_seen: None,
            guest_tools_installed: None,
            guest_tools_prompt_dismissed: false,
            console_transport: None,
        };
        save_test_manifest(&[profile.clone()]).unwrap();
        profile
    }

    // ------------------------------------------------------- system disk file name (#2653)

    // ------------------------------------------------ Remember PRAM settings (#2681)

    fn native_nvram_request() -> CreateVmRequest {
        let mut req = sample_request();
        req.name = "NVRAM Mac".to_string();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos922".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/nonexistent/Mac OS 9.2.2.iso".to_string();
        req.target_disk_mode = "create".to_string();
        req.storage_topology.clear();
        req.system_disk_gib = Some(2);
        req.media_rom = Some(MediaRom {
            path: "/nonexistent/Mac OS ROM".to_string(),
            family: "v02.28".to_string(),
            asset: "rom-newworld-922".to_string(),
            sha256: "0".repeat(64),
            md5: "0".repeat(32),
            source_path: "/nonexistent/Mac OS 9.2.2.iso".to_string(),
            source_size: 0,
            source_mtime_ns: 0,
            filesystem: "hfs".to_string(),
            catalog_path: "System Folder:Mac OS ROM".to_string(),
            partition_index: None,
            partition_offset_bytes: None,
            partition_size_bytes: None,
        });
        // Absent: the product default decides.
        req.native_nvram = None;
        req
    }

    fn with_sheep_cli<F: FnOnce()>(f: F) {
        let sheep_cli = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        f();
        std::env::remove_var("NS_SHEEP_CLI");
    }

    fn state_names(id: &str) -> Vec<String> {
        let mut names: Vec<_> = fs::read_dir(vm_dir_for(id).join(crate::nvram_ownership::STATE_DIR)).unwrap()
            .map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
        names.sort();
        names
    }

    fn admit(profile: &VmProfile) -> Result<Option<crate::nvram_ownership::NativeLaunch>, String> {
        crate::nvram_ownership::admit_profile_launch(
            &vm_dir_for(&profile.id),
            profile.native_nvram_device.as_deref(),
            profile.native_nvram_disabled,
        )
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn eligible_new_mac_is_on_by_default_with_one_pending_device_and_no_store_bytes() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::eligible_new_mac_is_on_by_default_with_one_pending_device_and_no_store_bytes_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn eligible_new_mac_is_on_by_default_with_one_pending_device_and_no_store_bytes_isolated_worker() {
        with_temp_dir(|_| with_sheep_cli(|| {
            let profile = create_profile(&native_nvram_request()).unwrap();
            let id = profile.native_nvram_device.clone().expect("default-on binds a device");
            assert!(!profile.native_nvram_disabled);
            // Only the app's typed intent exists: the engine creates genesis on first launch,
            // so no PRAM/NVRAM byte (and no receipt) is authored by the app.
            assert_eq!(state_names(&profile.id), ["creation.intent.v1", "creation.json", "identity.json"]);
            assert_eq!(get_profile(&profile.id).unwrap().native_nvram_device.as_deref(), Some(id.as_str()));
            let launch = admit(&profile).unwrap().expect("bound Mac selects the typed handoff");
            assert_eq!(launch.id.as_str(), id);
            assert!(launch.create_transaction.is_some(), "first launch is pending genesis");
            assert_eq!(native_nvram_status(&profile), NativeNvramStatus { on: true, retained: true, unavailable: None });
            // The creation lease was closed with create: an ordinary launch can take it.
            drop(lock_storage(&profile.id).expect("creation lease released"));
            // An unbound launch of this bundle still refuses (no handoff, native store).
            assert!(crate::nvram_ownership::admit_launch(&vm_dir_for(&profile.id), None).is_err());
            // Explicit true is the same result.
            let mut req = native_nvram_request();
            req.native_nvram = Some(true);
            assert!(create_profile(&req).unwrap().native_nvram_device.is_some());
        }));
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn journey_mac_is_created_with_a_pending_software_update_receipt() {
        // #3013: the receipt that admits the later silent schedule-off step exists from creation.
        with_temp_dir(|_| with_sheep_cli(|| {
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let profile = create_profile(&req).unwrap();
            let receipt = crate::software_update::load_receipt(&vm_dir_for(&profile.id)).unwrap()
                .expect("journey Mac has a receipt");
            assert_eq!(receipt.state, crate::software_update::STATE_PENDING);
            assert_eq!(receipt.origin, crate::software_update::ORIGIN_JOURNEY);
            // Not due yet: the installed system has not booted, so the record cannot exist.
            assert!(!crate::software_update::journey_step_due(&profile, Some(&receipt)));
        }));
    }

    #[test]
    fn explicit_off_new_mac_has_no_device_and_old_manifest_shape() {
        with_temp_dir(|_| with_sheep_cli(|| {
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let profile = create_profile(&req).unwrap();
            assert_eq!(profile.native_nvram_device, None);
            assert!(!vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR).exists());
            let json = serde_json::to_value(get_profile(&profile.id).unwrap()).unwrap();
            assert!(json.get("native_nvram_device").is_none(), "absent field keeps old manifests byte-stable");
            assert!(json.get("native_nvram_disabled").is_none());
            assert_eq!(admit(&profile).unwrap(), None);
            assert_eq!(native_nvram_status(&profile), NativeNvramStatus { on: false, retained: false, unavailable: None });
        }));
    }

    #[test]
    fn ineligible_new_macs_default_off_and_an_explicit_on_refuses_before_any_bundle() {
        with_temp_dir(|_| {
            let cases: Vec<(&str, &str, Box<dyn Fn(&mut CreateVmRequest)>)> = vec![
                ("oldworld", "only for Mac OS 9.2.2 Macs", Box::new(|r| { r.machine_target = "oldworld".into(); r.disk_mode = "create".into(); })),
                ("plain media", "its own system disk", Box::new(|r| r.target_disk_mode = "none".into())),
                ("legacy combined", "its own system disk", Box::new(|r| r.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.into())),
                ("9.2.1 target", "only for Mac OS 9.2.2", Box::new(|r| r.os_target = "macos921".into())),
                ("ROM override", "not a custom ROM", Box::new(|r| r.rom_override = "/Users/me/custom.rom".into())),
                ("v02.27 ROM", "not a custom ROM", Box::new(|r| r.media_rom.as_mut().unwrap().family = "v02.27".into())),
                ("no ROM binding", "not a custom ROM", Box::new(|r| r.media_rom = None)),
            ];
            for (label, reason, mutate) in cases {
                let mut req = native_nvram_request();
                req.native_nvram = Some(true);
                mutate(&mut req);
                let error = create_profile(&req).unwrap_err();
                assert!(error.starts_with("Remember PRAM settings is unavailable for this Mac:"), "{label}: {error}");
                assert!(error.contains(reason), "{label}: {error}");
                assert!(load_manifest().is_empty(), "{label}");
                let bundles = fs::read_dir(vm_library_dir()).map(|d| d.filter_map(Result::ok)
                    .filter(|e| e.path().is_dir()).count()).unwrap_or(0);
                assert_eq!(bundles, 0, "{label}: refused before creating a bundle");
            }
        });
        // With the default (absent) an ineligible Mac is simply created without a device.
        with_temp_dir(|_| {
            let mut req = native_nvram_request();
            req.rom_override = "/Users/me/custom.rom".into();
            req.target_disk_mode = "none".into();
            let profile = create_profile(&req).unwrap();
            assert_eq!(profile.native_nvram_device, None);
            let status = native_nvram_status(&profile);
            assert!(!status.on && !status.retained);
            assert!(status.unavailable.unwrap().contains("own system disk"));
        });
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn settings_switch_on_off_on_retains_and_reuses_the_same_store() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::settings_switch_on_off_on_retains_and_reuses_the_same_store_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn settings_switch_on_off_on_retains_and_reuses_the_same_store_isolated_worker() {
        with_temp_dir(|_| with_sheep_cli(|| {
            let profile = create_profile(&native_nvram_request()).unwrap();
            let device = profile.native_nvram_device.clone().unwrap();
            // Simulate engine-owned files so retention is byte-checkable.
            let state = vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR);
            fs::write(state.join("state.v1"), b"engine bytes").unwrap();
            let before = state_names(&profile.id);

            let off = set_native_nvram(&profile.id, false).unwrap();
            assert_eq!(off.native_nvram_device.as_deref(), Some(device.as_str()));
            assert!(off.native_nvram_disabled);
            assert_eq!(admit(&off).unwrap(), None, "Off launches without the handoff");
            assert_eq!(state_names(&profile.id), before, "Off never deletes or moves the store");
            assert_eq!(fs::read(state.join("state.v1")).unwrap(), b"engine bytes");
            assert_eq!(native_nvram_status(&off), NativeNvramStatus { on: false, retained: true, unavailable: None });
            let json = serde_json::to_value(get_profile(&profile.id).unwrap()).unwrap();
            assert_eq!(json["native_nvram_disabled"], true);
            // Idempotent.
            assert!(set_native_nvram(&profile.id, false).unwrap().native_nvram_disabled);

            let on = set_native_nvram(&profile.id, true).unwrap();
            assert_eq!(on.native_nvram_device.as_deref(), Some(device.as_str()), "same device reused");
            assert!(!on.native_nvram_disabled);
            assert_eq!(state_names(&profile.id), before);
            assert!(admit(&on).unwrap().is_some());
            let json = serde_json::to_value(get_profile(&profile.id).unwrap()).unwrap();
            assert!(json.get("native_nvram_disabled").is_none(), "On is written as absence");
        }));
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn settings_switch_turns_a_legacy_mac_on_with_a_new_device_and_no_import() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::settings_switch_turns_a_legacy_mac_on_with_a_new_device_and_no_import_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn settings_switch_turns_a_legacy_mac_on_with_a_new_device_and_no_import_isolated_worker() {
        with_temp_dir(|_| with_sheep_cli(|| {
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let profile = create_profile(&req).unwrap();
            // A legacy PRAM file is left alone: nothing is imported from it.
            let legacy = vm_dir_for(&profile.id).join(".sheepshaver_nvram");
            fs::write(&legacy, [0x5au8; 256]).unwrap();
            let on = set_native_nvram(&profile.id, true).unwrap();
            assert!(on.native_nvram_device.is_some());
            assert!(!on.native_nvram_disabled);
            assert_eq!(state_names(&profile.id), ["creation.intent.v1", "creation.json", "identity.json"]);
            assert_eq!(fs::read(&legacy).unwrap(), vec![0x5au8; 256]);
            let launch = admit(&on).unwrap().unwrap();
            assert!(launch.create_transaction.is_some(), "a new device starts at pending genesis");
            // Off then keeps that device; On again reuses it (no second device).
            let off = set_native_nvram(&profile.id, false).unwrap();
            let again = set_native_nvram(&profile.id, true).unwrap();
            assert_eq!(again.native_nvram_device, on.native_nvram_device);
            assert_eq!(off.native_nvram_device, on.native_nvram_device);
        }));
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn settings_switch_refuses_ineligible_stray_namespace_and_a_held_lease() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::settings_switch_refuses_ineligible_stray_namespace_and_a_held_lease_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn settings_switch_refuses_ineligible_stray_namespace_and_a_held_lease_isolated_worker() {
        with_temp_dir(|_| with_sheep_cli(|| {
            // Ineligible legacy Mac: On names the reason and changes nothing.
            let mut req = native_nvram_request();
            req.target_disk_mode = "none".into();
            let plain = create_profile(&req).unwrap();
            let error = set_native_nvram(&plain.id, true).unwrap_err();
            assert!(error.contains("own system disk"), "{error}");
            assert!(!vm_dir_for(&plain.id).join(crate::nvram_ownership::STATE_DIR).exists());
            // Turning Off a Mac without a device is a no-op.
            assert_eq!(set_native_nvram(&plain.id, false).unwrap().native_nvram_device, None);

            // An unbound namespace (e.g. an interrupted earlier transition) is never adopted.
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let legacy = create_profile(&req).unwrap();
            fs::create_dir(vm_dir_for(&legacy.id).join(crate::nvram_ownership::STATE_DIR)).unwrap();
            assert!(set_native_nvram(&legacy.id, true).is_err());
            assert_eq!(get_profile(&legacy.id).unwrap().native_nvram_device, None);

            // A running Mac holds the lease: the switch refuses rather than re-bind a live store.
            let on = create_profile(&native_nvram_request()).unwrap();
            let held = lock_storage(&on.id).unwrap();
            assert!(set_native_nvram(&on.id, false).is_err());
            drop(held);
            assert!(set_native_nvram(&on.id, false).unwrap().native_nvram_disabled);
        }));
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn off_launches_even_with_a_damaged_or_missing_store_and_on_still_refuses() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::off_launches_even_with_a_damaged_or_missing_store_and_on_still_refuses_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn off_launches_even_with_a_damaged_or_missing_store_and_on_still_refuses_isolated_worker() {
        with_temp_dir(|_| with_sheep_cli(|| {
            let profile = create_profile(&native_nvram_request()).unwrap();
            let state = vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR);
            let mut journal = fs::read(state.join("creation.json")).unwrap();
            journal.push(b' ');
            fs::write(state.join("creation.json"), &journal).unwrap();
            assert!(admit(&profile).is_err(), "On refuses a damaged store");
            let off = set_native_nvram(&profile.id, false).unwrap();
            assert_eq!(admit(&off).unwrap(), None, "Off is the remedy and must launch");
            assert_eq!(fs::read(state.join("creation.json")).unwrap(), journal, "damage retained for inspection");
            // Missing store: On refuses and never recreates; Off still launches.
            fs::rename(&state, vm_dir_for(&profile.id).join("moved-aside")).unwrap();
            let on = set_native_nvram(&profile.id, true).unwrap();
            assert!(admit(&on).unwrap_err().contains("missing"));
            assert!(!state.exists(), "admission never recreates a device");
            let off = set_native_nvram(&profile.id, false).unwrap();
            assert_eq!(admit(&off).unwrap(), None);
            // Recovery markers still stop an Off launch.
            fs::write(vm_dir_for(&profile.id).join(".nvram-recovery.pending"), b"x").unwrap();
            assert!(admit(&off).is_err());
        }));
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn duplicate_gives_the_copy_a_fresh_device_and_never_copies_the_store() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::duplicate_gives_the_copy_a_fresh_device_and_never_copies_the_store_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn duplicate_gives_the_copy_a_fresh_device_and_never_copies_the_store_isolated_worker() {
        with_temp_dir(|_| with_sheep_cli(|| {
            let source = create_profile(&native_nvram_request()).unwrap();
            let _ = record_guest_tools_installed(&source.id, 7, true, true).unwrap();
            let state = vm_dir_for(&source.id).join(crate::nvram_ownership::STATE_DIR);
            fs::write(state.join("state.v1"), b"source PRAM").unwrap();
            let copy = duplicate_profile(&source.id, "Copy").unwrap();
            assert_eq!(
                copy.guest_tools_installed,
                Some(crate::guest_tools::InstalledGuestTools {
                    disc_version: Some(7),
                    cert_installed: true,
                    tz_installed: false,
                }),
                "fresh-NVRAM duplicate resets tz_installed while preserving cert_installed"
            );
            let fresh = copy.native_nvram_device.clone().expect("copy of an On Mac gets a device");
            assert_ne!(Some(fresh.as_str()), source.native_nvram_device.as_deref());
            assert!(!copy.native_nvram_disabled);
            assert_eq!(state_names(&copy.id), ["creation.intent.v1", "creation.json", "identity.json"],
                "only the copy's own intent; no source store bytes");
            let launch = admit(&copy).unwrap().unwrap();
            assert_eq!(launch.id.as_str(), fresh);
            assert!(launch.create_transaction.is_some());
            assert_eq!(fs::read(state.join("state.v1")).unwrap(), b"source PRAM", "source untouched");

            // A copy of an Off Mac has no device (its legacy PRAM file is copied, as before).
            set_native_nvram(&source.id, false).unwrap();
            let off_copy = duplicate_profile(&source.id, "Off Copy").unwrap();
            assert_eq!(off_copy.native_nvram_device, None);
            assert!(!vm_dir_for(&off_copy.id).join(crate::nvram_ownership::STATE_DIR).exists());
            assert_eq!(admit(&off_copy).unwrap(), None);

            // A source whose store is missing still duplicates (the copy is fresh anyway).
            set_native_nvram(&source.id, true).unwrap();
            fs::rename(&state, vm_dir_for(&source.id).join("moved-aside")).unwrap();
            assert!(duplicate_profile(&source.id, "Third").unwrap().native_nvram_device.is_some());
            assert_eq!(load_manifest().len(), 4);
        }));
        crate::manifest_store::test_fork_control_complete();
    }

    /// Every file under `nvram-state` with its exact bytes (owner.lock included).
    fn store_bytes(id: &str) -> Option<std::collections::BTreeMap<String, Vec<u8>>> {
        let state = vm_dir_for(id).join(crate::nvram_ownership::STATE_DIR);
        state.exists().then(|| fs::read_dir(&state).unwrap()
            .map(|e| e.unwrap())
            .map(|e| (e.file_name().into_string().unwrap(), fs::read(e.path()).unwrap()))
            .collect())
    }

    /// #2681 decision (a): disk-only restore of an On, Off or never-on Mac replaces the disk
    /// and leaves the PRAM store bytes and the profile's NVRAM binding exactly as they were.
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn disk_only_restore_leaves_the_pram_store_and_binding_untouched() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::disk_only_restore_leaves_the_pram_store_and_binding_untouched_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn disk_only_restore_leaves_the_pram_store_and_binding_untouched_isolated_worker() {
        for state in ["on", "off", "never-on"] {
            with_temp_dir(|_| {
                let profile = small_native_profile();
                if state != "never-on" {
                    // small_native_profile has no ROM binding, so bind a device directly with
                    // the same primitive create/Settings use (the eligibility gate is tested
                    // elsewhere; this test is about what restore touches).
                    let lease = lock_storage(&profile.id).unwrap();
                    let journal = lease
                        .begin_new_device(&vm_dir_for(&profile.id), crate::nvram_ownership::CONTEXT_DIGEST)
                        .unwrap();
                    drop(lease);
                    update_metadata(&profile.id, |vm| {
                        vm.native_nvram_device = Some(journal.identity.id.as_str().to_string());
                        vm.native_nvram_disabled = state == "off";
                    })
                    .unwrap();
                    // Engine-owned files, so retention is byte-checkable.
                    let dir = vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR);
                    fs::write(dir.join("state.v1"), b"PRAM generation 7").unwrap();
                }
                let disk = PathBuf::from(profile.system_disk.as_ref().unwrap());
                let mut file = fs::OpenOptions::new().write(true).open(&disk).unwrap();
                file.write_all(b"STATE-A").unwrap();
                drop(file);
                let backup = create_disk_backup(&profile.id, true).unwrap();
                let mut file = fs::OpenOptions::new().write(true).open(&disk).unwrap();
                file.write_all(b"STATE-B").unwrap();
                drop(file);

                let before_store = store_bytes(&profile.id);
                let before = get_profile(&profile.id).unwrap();
                restore_disk_backup(&profile.id, &backup.id).unwrap();
                let after = get_profile(&profile.id).unwrap();
                let restored = fs::read(after.system_disk.as_ref().unwrap()).unwrap();
                assert_eq!(&restored[..7], b"STATE-A", "{state}: the disk was restored");
                assert_eq!(store_bytes(&profile.id), before_store, "{state}: PRAM store untouched");
                assert_eq!(after.native_nvram_device, before.native_nvram_device, "{state}");
                assert_eq!(after.native_nvram_disabled, before.native_nvram_disabled, "{state}");
                assert_eq!(before_store.is_some(), state != "never-on", "{state}");
                // An On Mac still selects its handoff afterwards.
                if state == "on" {
                    assert!(admit(&after).unwrap().is_some());
                }
            });
        }
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn fresh_install_names_its_disk_file_after_the_mac() {
        with_temp_dir(|_| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let mut req = sample_request();
            req.name = "Ken's Test: Mac 9".to_string();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos922".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/nonexistent/Mac OS 9.2.2.iso".to_string();
            req.target_disk_mode = "create".to_string();
            req.storage_topology.clear();
            req.system_disk_gib = Some(2);
            let profile = create_profile(&req).unwrap();
            let system = PathBuf::from(profile.system_disk.as_deref().unwrap());
            assert_eq!(system.file_name().unwrap(), "Ken's Test Mac 9.dsk");
            assert_eq!(system.parent().unwrap().file_name().unwrap(), profile.id.as_str());
            assert!(system.is_file());
            assert!(!vm_dir_for(&profile.id).join(LEGACY_SYSTEM_DISK_FILE).exists());
            // The metadata is what every reader uses; the manifest round-trips it.
            assert_eq!(get_profile(&profile.id).unwrap().system_disk, profile.system_disk);
            assert_eq!(profile.disk_paths, vec![system.to_string_lossy().into_owned()]);
            std::env::remove_var("NS_SHEEP_CLI");
        });
    }

    #[test]
    fn pre_2653_manifest_keeps_system_dsk() {
        with_temp_dir(|_| {
            let mut value = serde_json::to_value(small_native_profile()).unwrap();
            // A manifest written before #2653 carries only the path; nothing new to migrate.
            assert!(value.get("system_disk_file").is_none());
            value["name"] = serde_json::json!("Renamed Since");
            let old: VmProfile = serde_json::from_value(value).unwrap();
            assert!(old.system_disk.as_deref().unwrap().ends_with("/system.dsk"));
            assert_eq!(backup_plan(&old.id).unwrap().disk_name, LEGACY_SYSTEM_DISK_FILE);
        });
    }

    #[test]
    fn named_disk_is_read_from_metadata_by_backup_restore_rename_and_duplicate() {
        with_temp_dir(|_| {
            let profile = small_native_profile_with_disk("Ken's Test Mac 9.dsk");
            assert_eq!(backup_plan(&profile.id).unwrap().disk_name, "Ken's Test Mac 9.dsk");
            let backup = create_disk_backup(&profile.id, true).unwrap();
            restore_disk_backup(&profile.id, &backup.id).unwrap();
            let restored = get_profile(&profile.id).unwrap();
            assert!(Path::new(restored.system_disk.as_deref().unwrap()).is_file());

            // Renaming a Mac keeps its disk file (and so its volume): no I/O on the disk.
            let before = get_profile(&profile.id).unwrap().system_disk;
            rename_profile(&profile.id, "Something Else").unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().system_disk, before);

            let copy = duplicate_profile(&profile.id, "Copy").unwrap();
            let copied = PathBuf::from(copy.system_disk.unwrap());
            assert_eq!(copied.file_name(), PathBuf::from(before.unwrap()).file_name());
            assert!(copied.starts_with(vm_dir_for(&copy.id)));
        });
    }

    // ------------------------------------------------------------ writable volumes (#1012)

    /// A profile that has finished installing, which is what writable volumes require.
    fn installed_native_profile() -> VmProfile {
        let mut profile = small_native_profile();
        profile.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        save_test_manifest(&[profile.clone()]).unwrap();
        profile
    }

    #[test]
    fn restricted_ram_refusals_leave_creation_and_installer_state_untouched() {
        for ram in [64, 128, 512] {
            with_temp_dir(|_| {
                let before = fs::read_dir(vm_library_dir()).unwrap().count();
                let mut req = native_nvram_request();
                req.ram_mb = ram;
                assert!(create_profile(&req).unwrap_err().contains("256 MB"));
                assert_eq!(fs::read_dir(vm_library_dir()).unwrap().count(), before);
                let mut profile = installed_native_profile();
                profile.ram_mb = ram;
                save_test_manifest(&[profile.clone()]).unwrap();
                assert!(return_to_native_installer(&profile.id).unwrap_err().contains("256 MB"));
                let after = get_profile(&profile.id).unwrap();
                assert_eq!(after.newworld_boot_role, profile.newworld_boot_role);
                assert_eq!(after.ram_mb, ram);
            });
        }
    }

    fn native_hfsplus_fixture(path: &Path, fill: u8) -> Vec<u8> {
        let mut image = vec![fill; 64 * 512];
        image[0..2].copy_from_slice(b"ER");
        image[2..4].copy_from_slice(&512u16.to_be_bytes());
        image[4..8].copy_from_slice(&64u32.to_be_bytes());
        for (index, start, blocks, kind, status) in [
            (1usize, 1u32, 3u32, b"Apple_partition_map".as_slice(), 0u32),
            (2, 8, 40, b"Apple_HFS".as_slice(), 0x20),
            (3, 48, 16, b"Apple_Free".as_slice(), 0x20),
        ] {
            let offset = index * 512;
            image[offset..offset + 512].fill(0);
            image[offset..offset + 2].copy_from_slice(b"PM");
            image[offset + 4..offset + 8].copy_from_slice(&3u32.to_be_bytes());
            image[offset + 8..offset + 12].copy_from_slice(&start.to_be_bytes());
            image[offset + 12..offset + 16].copy_from_slice(&blocks.to_be_bytes());
            image[offset + 48..offset + 48 + kind.len()].copy_from_slice(kind);
            image[offset + 0x58..offset + 0x5c].copy_from_slice(&status.to_be_bytes());
        }
        image[10 * 512..10 * 512 + 2].copy_from_slice(b"H+");
        image[10 * 512 + 4..10 * 512 + 8].copy_from_slice(&0u32.to_be_bytes());
        fs::write(path, &image).unwrap();
        image
    }

    fn native_hfs_tools_available() -> bool {
        find_host_tool("hdiutil").is_some() && Path::new("/usr/bin/ditto").is_file()
    }

    fn native_copy_tool() -> PathBuf {
        PathBuf::from("/usr/bin/ditto")
    }

    fn install_tree(source_dir: &Path, image: &Path) {
        crate::volumes::install_tree_onto_volume_with(
            &native_copy_tool(),
            source_dir,
            image,
        )
        .unwrap();
    }

    fn host_writer_available() -> bool {
        native_hfs_tools_available() && native_copy_tool().is_file()
    }

    #[test]
    fn a_work_disk_is_a_named_sized_hfs_volume_this_mac_owns() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::a_work_disk_is_a_named_sized_hfs_volume_this_mac_owns_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn a_work_disk_is_a_named_sized_hfs_volume_this_mac_owns_isolated_worker() {
        (|| {
        if !native_hfs_tools_available() {
            eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
            return;
        }
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            let updated = create_work_disk(&profile.id, "Work Disk", 32).unwrap();
            assert_eq!(updated.writable_volumes.len(), 1);
            let record = &updated.writable_volumes[0];
            assert_eq!(record.kind, WRITABLE_VOLUME_WORK_DISK);
            assert_eq!(record.label, "Work Disk");
            assert!(!record.read_only);
            assert!(record.attach_at_start);
            assert!(!record.is_handed_over());
            let image = Path::new(&record.path);
            assert!(image.is_file());
            assert_eq!(fs::metadata(image).unwrap().len(), 32 * 1024 * 1024);

            // One Work Disk per Mac, and the second attempt must not touch the first.
            assert!(create_work_disk(&profile.id, "Another", 32).is_err());
            assert_eq!(get_profile(&profile.id).unwrap().writable_volumes.len(), 1);
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn work_disk_names_and_sizes_are_checked_before_anything_is_written() {
        assert!(validate_work_disk_name("Work Disk").is_ok());
        assert!(validate_work_disk_name("").is_err());
        assert!(validate_work_disk_name("Has:Colon").is_err());
        assert!(validate_work_disk_name(&"x".repeat(28)).is_err());
        assert_eq!(validate_work_disk_size(250).unwrap(), 250);
        assert!(validate_work_disk_size(WORK_DISK_MIN_MB - 1).is_err());
        // Past 2 GB is measured-good (see WORK_DISK_MAX_MB), so the sizes that used to be
        // refused are now accepted, and the ceiling is where the allocation-block tax --
        // not any 32-bit wall -- puts it.
        assert_eq!(validate_work_disk_size(3000).unwrap(), 3000);
        assert_eq!(
            validate_work_disk_size(WORK_DISK_MAX_MB).unwrap(),
            WORK_DISK_MAX_MB
        );
        assert!(validate_work_disk_size(WORK_DISK_MAX_MB + 1).is_err());
    }

    #[test]
    fn a_mac_that_cannot_keep_anything_is_refused_a_work_disk() {
        with_temp_dir(|_| {
            let mut profile = small_native_profile();
            // Still installing: a Work Disk before the system exists has nothing to belong to.
            assert!(writable_volumes_reason(&profile).is_some());
            profile.machine_target = "oldworld".to_string();
            let reason = writable_volumes_reason(&profile).unwrap();
            assert!(reason.contains("New World"), "{}", reason);
        });
    }

    /// COPY-ON-ATTACH, measured rather than claimed.
    ///
    /// The guest writes through to whatever image it is given, so attaching the
    /// content-addressed cache file itself would mutate it and the next "Get" would hand
    /// back changed bytes under an unchanged content hash. This hashes the cache before
    /// and after a working copy is made AND WRITTEN TO, which is the only version of this
    /// test that proves anything.
    #[test]
    fn a_library_working_copy_leaves_the_cache_byte_identical_after_it_is_written_to() {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("0badc0de.img");
            let original = native_hfsplus_fixture(&cache, 0);
            let before = disk_sha256(&cache).unwrap();

            let (updated, record) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Marathon", false)
                    .unwrap();
            assert_eq!(record.kind, WRITABLE_VOLUME_LIBRARY);
            assert_eq!(record.source_sha256.as_deref(), Some(before.as_str()));
            assert_ne!(record.path, cache.to_string_lossy());
            assert_eq!(updated.writable_volumes.len(), 1);

            // Write to the working copy the way the guest would: in place, through the
            // same file the emulator was handed.
            let working = Path::new(&record.path);
            assert_eq!(fs::read(working).unwrap(), original);
            let mut handle = OpenOptions::new().write(true).open(working).unwrap();
            handle.seek(SeekFrom::Start(4096)).unwrap();
            handle.write_all(b"A GUEST WROTE HERE").unwrap();
            handle.sync_all().unwrap();

            assert_eq!(
                disk_sha256(&cache).unwrap(),
                before,
                "the content-addressed cache changed: copy-on-attach is not real"
            );
            assert_eq!(fs::read(&cache).unwrap(), original);
            assert_ne!(fs::read(working).unwrap(), original);
        });
    }

    #[test]
    // Only these explicit close/reentry scenarios require a fresh process:
    // a transferable lease closes without LOCK_UN, so unrelated parallel test
    // Commands could otherwise retain its OFD before exec. Keep their original
    // bodies/assertions; this is not a rule for every fixture or future test.
    // The immediate closure preserves original early-return availability skips;
    // its completion token is emitted only after normal return, never on panic.
    fn attaching_the_same_library_title_twice_reuses_the_working_copy_and_its_saves() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::attaching_the_same_library_title_twice_reuses_the_working_copy_and_its_saves_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn attaching_the_same_library_title_twice_reuses_the_working_copy_and_its_saves_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("cafebabe.img");
            native_hfsplus_fixture(&cache, 7);

            let (_, first) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Marathon", false)
                    .unwrap();
            // A saved game, written into the working copy after the first attach.
            let mut handle = OpenOptions::new().write(true).open(&first.path).unwrap();
            handle.seek(SeekFrom::Start(20 * 512)).unwrap();
            handle.write_all(b"SAVED GAME").unwrap();
            handle.sync_all().unwrap();

            let (updated, second) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Marathon", true)
                    .unwrap();
            assert_eq!(
                second.path, first.path,
                "a second Get must not orphan the saves"
            );
            assert_eq!(updated.writable_volumes.len(), 1);
            assert!(
                second.read_only,
                "only the presentation changes, never the bytes"
            );
            let bytes = fs::read(&second.path).unwrap();
            assert_eq!(&bytes[20 * 512..20 * 512 + 10], b"SAVED GAME");
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn session_only_local_image_copies_into_bundle_and_prunes_cleanly() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::session_only_local_image_copies_into_bundle_and_prunes_cleanly_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn session_only_local_image_copies_into_bundle_and_prunes_cleanly_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let src = dir.join("scratch.dsk");
            native_hfsplus_fixture(&src, 9);
            let predicted = resolve_writable_volume_destination(
                &profile.id,
                src.to_str().unwrap(),
                "Scratch",
            )
            .unwrap();
            let (_, sess) = materialize_writable_image(
                &profile.id,
                src.to_str().unwrap(),
                WRITABLE_VOLUME_LOCAL,
                "Scratch",
                false,
                true,
            )
            .unwrap();
            assert_eq!(sess.path, predicted);
            assert!(sess.session_only);
            assert!(!sess.attach_at_start);
            assert_eq!(sess.kind, WRITABLE_VOLUME_LOCAL);
            assert!(Path::new(&sess.path).is_file());

            let after_prune = prune_session_only_volumes(&profile.id).unwrap();
            assert!(after_prune.writable_volumes.is_empty());
            assert!(!Path::new(&sess.path).exists());
            assert!(src.is_file(), "pruning bundle copy must leave external source intact");
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn two_titles_from_different_cache_entries_get_their_own_working_copies() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::two_titles_from_different_cache_entries_get_their_own_working_copies_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn two_titles_from_different_cache_entries_get_their_own_working_copies_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let one = dir.join("one.img");
            let two = dir.join("two.img");
            native_hfsplus_fixture(&one, 1);
            native_hfsplus_fixture(&two, 2);
            let (_, a) =
                materialize_library_volume(&profile.id, one.to_str().unwrap(), "Title", false)
                    .unwrap();
            let (profile_after, b) =
                materialize_library_volume(&profile.id, two.to_str().unwrap(), "Title", false)
                    .unwrap();
            assert_ne!(
                a.path, b.path,
                "same title, different bytes: different working copies"
            );
            assert_eq!(profile_after.writable_volumes.len(), 2);
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn malformed_library_imports_are_rejected_before_record_publication() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::malformed_library_imports_are_rejected_before_record_publication_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn malformed_library_imports_are_rejected_before_record_publication_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cases: [(&str, Box<dyn Fn(&mut [u8])>); 8] = [
                ("malformed", Box::new(|b| b[0..2].copy_from_slice(b"NO"))),
                (
                    "hfs-standard",
                    Box::new(|b| b[10 * 512..10 * 512 + 2].copy_from_slice(b"BD")),
                ),
                (
                    "hfsx",
                    Box::new(|b| b[10 * 512..10 * 512 + 2].copy_from_slice(b"HX")),
                ),
                (
                    "journaled",
                    Box::new(|b| {
                        b[10 * 512 + 4..10 * 512 + 8].copy_from_slice(&0x2000u32.to_be_bytes())
                    }),
                ),
                (
                    "multiple",
                    Box::new(|b| {
                        b[3 * 512 + 48..3 * 512 + 80].fill(0);
                        b[3 * 512 + 48..3 * 512 + 57].copy_from_slice(b"Apple_HFS");
                    }),
                ),
                (
                    "locked",
                    Box::new(|b| {
                        b[2 * 512 + 0x58..2 * 512 + 0x5c].copy_from_slice(&0u32.to_be_bytes())
                    }),
                ),
                (
                    "overlap",
                    Box::new(|b| {
                        b[3 * 512 + 8..3 * 512 + 12].copy_from_slice(&47u32.to_be_bytes())
                    }),
                ),
                (
                    "out-of-bounds",
                    Box::new(|b| {
                        b[3 * 512 + 8..3 * 512 + 12].copy_from_slice(&63u32.to_be_bytes())
                    }),
                ),
            ];
            for (name, mutate) in cases {
                let source = dir.join(format!("{name}.img"));
                let mut bytes = native_hfsplus_fixture(&source, 0);
                mutate(&mut bytes);
                if name == "out-of-bounds" {
                    bytes[3 * 512 + 12..3 * 512 + 16].copy_from_slice(&2u32.to_be_bytes());
                }
                fs::write(&source, bytes).unwrap();
                let error =
                    materialize_library_volume(&profile.id, source.to_str().unwrap(), name, false)
                        .unwrap_err();
                assert!(error.contains("not safe writable HFS+"), "{name}: {error}");
                assert!(
                    get_profile(&profile.id)
                        .unwrap()
                        .writable_volumes
                        .is_empty(),
                    "{name}"
                );
            }
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    /// The host write must be SURGICAL.
    ///
    /// A whole-volume read-modify-write through `machfs` deletes `Desktop DB` and
    /// `Desktop DF`, because they are not in the object it hands back -- shipping as
    /// "icons randomly disappear after copying a file in". This is the positive control
    /// for the native HFS+ writer (`hdiutil` + `ditto`): after adding a file with it,
    /// both records are still in the raw catalog and the volume still has its name.
    #[test]
    fn a_host_write_keeps_the_desktop_database_and_the_volume_name() {
        if !host_writer_available() {
            eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
            return;
        }
        with_temp_dir(|dir| {
            let image = dir.join("work.dsk");
            format_flat_hfs_volume(&image, "Work Disk", 16 * 1024 * 1024).unwrap();
            let home = dir.join("hfs-home");
            fs::create_dir_all(&home).unwrap();

            // Stand in for what the Finder builds on the guest's first look at the volume.
            let seed_tree = dir.join("seed-tree");
            fs::create_dir_all(&seed_tree).unwrap();
            for name in ["Desktop DB", "Desktop DF"] {
                fs::write(seed_tree.join(name), b"desktop database stand-in").unwrap();
            }
            install_tree(&seed_tree, &image);

            // Now the host write the product actually makes, through the shipping path.
            let drop_tree = dir.join("drop-tree");
            fs::create_dir_all(&drop_tree).unwrap();
            fs::write(drop_tree.join("Notes.txt"), b"hello from the host").unwrap();
            install_tree(&drop_tree, &image);
            crate::volumes::hfs_mount(&image, &home).unwrap();
            let listing = crate::volumes::hfs_list(":", &home).unwrap();
            crate::volumes::hfs_unmount(&home).unwrap();

            let names: Vec<&str> = listing.iter().map(|entry| entry.name.as_str()).collect();
            assert!(
                names.contains(&"Notes.txt"),
                "the drop did not land: {:?}",
                names
            );
            assert!(
                names.contains(&"Desktop DB"),
                "the host write deleted Desktop DB"
            );
            assert!(
                names.contains(&"Desktop DF"),
                "the host write deleted Desktop DF"
            );
            let apm = fs::read(&image).unwrap();
            let volume_name = String::from_utf8_lossy(&apm[2 * 512 + 16..2 * 512 + 48])
                .trim_end_matches('\0')
                .to_string();
            assert_eq!(
                volume_name, "Work Disk",
                "the host write renamed the user's disk"
            );
        });
    }

    #[test]
    fn a_handed_over_volume_cannot_be_forgotten_out_from_under_the_user() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::a_handed_over_volume_cannot_be_forgotten_out_from_under_the_user_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn a_handed_over_volume_cannot_be_forgotten_out_from_under_the_user_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("held.img");
            native_hfsplus_fixture(&cache, 3);
            let (_, mut record) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Held", false)
                    .unwrap();
            record.handover_dir = Some(dir.join("handover").to_string_lossy().into_owned());
            replace_writable_volume(&profile.id, &record).unwrap();

            let error = forget_writable_volume(&profile.id, &record.path, true).unwrap_err();
            assert!(error.contains("Put it back"), "{}", error);
            assert!(
                Path::new(&record.path).is_file(),
                "the image was deleted anyway"
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    fn retain_test_volume(profile: &VmProfile, record: &mut WritableVolume) -> PathBuf {
        let folder = vm_dir_for(&profile.id).join("handover").join("saved-test");
        fs::create_dir_all(&folder).unwrap();
        fs::write(folder.join("change.txt"), b"saved").unwrap();
        record.handover_dir = None;
        record.retained_handover_dir = Some(folder.to_string_lossy().into_owned());
        record.retained_baseline_sha256 = Some(disk_sha256(Path::new(&record.path)).unwrap());
        replace_writable_volume(&profile.id, record).unwrap();
        folder
    }

    #[test]
    fn retained_recovery_blocks_direct_volume_and_whole_vm_removal() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::retained_recovery_blocks_direct_volume_and_whole_vm_removal_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn retained_recovery_blocks_direct_volume_and_whole_vm_removal_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("retained-source.img");
            native_hfsplus_fixture(&source, 7);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "Retained",
                false,
            )
            .unwrap();
            let folder = retain_test_volume(&profile, &mut record);

            assert!(forget_writable_volume(&profile.id, &record.path, true)
                .unwrap_err()
                .contains("explicitly discard"));
            assert!(
                Path::new(&record.path).is_file(),
                "delete-image bypass removed the disk"
            );
            record.attach_at_start = false;
            replace_writable_volume(&profile.id, &record).unwrap();
            assert!(
                forget_writable_volume(&profile.id, &record.path, true)
                    .unwrap_err()
                    .contains("explicitly discard"),
                "a detach/remove sequence bypassed recovery ownership"
            );
            assert!(delete_profile(&profile.id)
                .unwrap_err()
                .contains("saved host changes"));
            assert!(
                folder.join("change.txt").is_file(),
                "whole-VM deletion orphaned the artifact"
            );
            assert!(
                get_profile(&profile.id).is_ok(),
                "whole-VM deletion removed the retry record"
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn whole_vm_delete_cannot_cross_a_paused_refusal_recovery() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::whole_vm_delete_cannot_cross_a_paused_refusal_recovery_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn whole_vm_delete_cannot_cross_a_paused_refusal_recovery_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("paused-recovery-source.img");
            native_hfsplus_fixture(&source, 10);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "Paused Recovery",
                false,
            )
            .unwrap();
            let folder = vm_dir_for(&profile.id).join("handover").join("paused");
            fs::create_dir_all(&folder).unwrap();
            let artifact = folder.join("change.txt");
            fs::write(&artifact, b"saved host change").unwrap();
            record.attach_at_start = false;
            record.handover_dir = Some(folder.to_string_lossy().into_owned());
            replace_writable_volume(&profile.id, &record).unwrap();

            let storage_lock = lock_storage(&profile.id).unwrap();
            let volume_path = record.path.clone();
            let mut direct_error = None;
            let mut command_error = None;
            let running = Mutex::<std::collections::HashMap<String, crate::RunningVm>>::new(
                std::collections::HashMap::new(),
            );
            let result = crate::recover_refused_put_back(
                &mut record,
                &volume_path,
                &folder,
                "unsupported filename",
                &disk_sha256(Path::new(&volume_path)).unwrap(),
                || Ok(None),
                |updated| {
                    replace_writable_volume(&profile.id, updated)?;
                    // This is the exact paused boundary: recovery has durably published retained
                    // ownership but still holds the storage lock before re-presentation. Both
                    // deletion entry points must stop before touching the manifest or bundle.
                    let manifest_before = fs::read(manifest_path()).unwrap();
                    let artifact_before = fs::read(&artifact).unwrap();
                    direct_error = Some(delete_profile(&profile.id).unwrap_err());
                    command_error =
                        Some(crate::delete_vm_when_stopped(&profile.id, &running).unwrap_err());
                    assert_eq!(fs::read(manifest_path()).unwrap(), manifest_before);
                    assert_eq!(fs::read(&artifact).unwrap(), artifact_before);
                    assert!(vm_dir_for(&profile.id).is_dir());
                    Ok(())
                },
            )
            .unwrap();
            assert_eq!(result.outcome, crate::volumes::OUTCOME_NAME_REFUSED);
            assert!(direct_error.unwrap().contains("storage transition"));
            assert!(command_error.unwrap().contains("storage transition"));
            drop(storage_lock);

            let post_recovery_delete_error = delete_profile(&profile.id).unwrap_err();
            println!("RECOVERY-DELETE-DIAGNOSTIC: returned_error={post_recovery_delete_error:?}");
            assert!(post_recovery_delete_error.contains("saved host changes"),
                "{post_recovery_delete_error}");
            discard_retained_handover(&profile.id, &volume_path).unwrap();
            delete_profile(&profile.id).unwrap();
            assert!(!vm_dir_for(&profile.id).exists());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn active_handover_blocks_whole_vm_delete_until_put_back_resolution() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::active_handover_blocks_whole_vm_delete_until_put_back_resolution_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn active_handover_blocks_whole_vm_delete_until_put_back_resolution_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("active-handover-source.img");
            native_hfsplus_fixture(&source, 11);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "On This Computer",
                false,
            )
            .unwrap();
            let folder = vm_dir_for(&profile.id).join("handover").join("active");
            fs::create_dir_all(&folder).unwrap();
            let artifact = folder.join("change.txt");
            fs::write(&artifact, b"host owns this").unwrap();
            record.attach_at_start = false;
            record.handover_dir = Some(folder.to_string_lossy().into_owned());
            replace_writable_volume(&profile.id, &record).unwrap();
            let manifest_before = fs::read(manifest_path()).unwrap();

            let error = delete_profile(&profile.id).unwrap_err();
            assert!(error.contains("Put them back"), "{}", error);
            assert_eq!(fs::read(manifest_path()).unwrap(), manifest_before);
            assert_eq!(fs::read(&artifact).unwrap(), b"host owns this");
            assert!(vm_dir_for(&profile.id).is_dir());

            // Model the explicit successful put-back resolution; deletion becomes legal only
            // after the ownership fields have been durably cleared.
            record.handover_dir = None;
            record.attach_at_start = true;
            replace_writable_volume(&profile.id, &record).unwrap();
            delete_profile(&profile.id).unwrap();
            assert!(!vm_dir_for(&profile.id).exists());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn explicit_discard_is_rollback_safe_and_handles_missing_artifacts() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::explicit_discard_is_rollback_safe_and_handles_missing_artifacts_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn explicit_discard_is_rollback_safe_and_handles_missing_artifacts_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("discard-source.img");
            native_hfsplus_fixture(&source, 8);
            let (_, mut record) =
                materialize_library_volume(&profile.id, source.to_str().unwrap(), "Discard", false)
                    .unwrap();
            let folder = retain_test_volume(&profile, &mut record);

            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
            let failed = discard_retained_handover(&profile.id, &record.path).unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
            assert!(failed.contains("saved changes were restored"), "{}", failed);
            assert!(folder.join("change.txt").is_file());
            assert!(get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());

            discard_retained_handover(&profile.id, &record.path).unwrap();
            assert!(!folder.exists());
            assert!(!get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());

            let missing = retain_test_volume(&profile, &mut record);
            fs::remove_dir_all(&missing).unwrap();
            discard_retained_handover(&profile.id, &record.path).unwrap();
            assert!(!get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn discard_refuses_a_tampered_artifact_path_outside_the_vm_bundle() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::discard_refuses_a_tampered_artifact_path_outside_the_vm_bundle_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn discard_refuses_a_tampered_artifact_path_outside_the_vm_bundle_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("tampered-source.img");
            native_hfsplus_fixture(&source, 9);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "Tampered",
                false,
            )
            .unwrap();
            let outside = dir.join("outside-recovery");
            fs::create_dir_all(&outside).unwrap();
            fs::write(outside.join("keep.txt"), b"keep").unwrap();
            record.retained_handover_dir = Some(outside.to_string_lossy().into_owned());
            record.retained_baseline_sha256 = Some("baseline".to_string());
            replace_writable_volume(&profile.id, &record).unwrap();

            assert!(discard_retained_handover(&profile.id, &record.path)
                .unwrap_err()
                .contains("outside this Mac's recovery area"));
            assert!(outside.join("keep.txt").is_file());
            assert!(get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn forgetting_a_volume_only_ever_deletes_this_macs_own_image() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::forgetting_a_volume_only_ever_deletes_this_macs_own_image_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn forgetting_a_volume_only_ever_deletes_this_macs_own_image_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("source.img");
            native_hfsplus_fixture(&cache, 4);
            let (_, record) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Title", false)
                    .unwrap();

            let updated = forget_writable_volume(&profile.id, &record.path, true).unwrap();
            assert!(updated.writable_volumes.is_empty());
            assert!(
                !Path::new(&record.path).exists(),
                "the working copy should be gone"
            );
            // The content-addressed cache it came from is not ours to delete.
            assert!(
                cache.is_file(),
                "forgetting a title deleted the Library cache"
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    /// #2503/#3451: the Virtual Memory setting lives in the manifest, defaults to Follow Mac OS
    /// (absent), stores On and an explicit Off distinctly, and is carried by duplicate_profile
    /// like the graphics adapter.
    #[test]
    fn guest_virtual_memory_three_meanings_round_trip_and_survive_duplicate() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::guest_virtual_memory_three_meanings_round_trip_and_survive_duplicate_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn guest_virtual_memory_three_meanings_round_trip_and_survive_duplicate_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            set_guest_virtual_memory(&profile.id, Some(true)).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, Some(true));
            // A fresh read of the file, not a cached struct, carries it.
            let on_disk = fs::read_to_string(manifest_path()).unwrap();
            assert!(on_disk.contains("\"guest_virtual_memory\": true"));

            let copy = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert_eq!(copy.guest_virtual_memory, Some(true));
            assert_eq!(get_profile(&copy.id).unwrap().guest_virtual_memory, Some(true));

            // #3451: an explicit Off is Some(false) on disk, distinct from Follow Mac OS.
            set_guest_virtual_memory(&profile.id, Some(false)).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, Some(false));
            assert!(fs::read_to_string(manifest_path()).unwrap().contains("\"guest_virtual_memory\": false"));
            assert_eq!(get_profile(&copy.id).unwrap().guest_virtual_memory, Some(true));
            let off_copy = duplicate_profile(&profile.id, "Off copy").unwrap();
            assert_eq!(get_profile(&off_copy.id).unwrap().guest_virtual_memory, Some(false));

            // Follow Mac OS returns the entry to absence, the pre-#3451 form.
            set_guest_virtual_memory(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            // Old World Macs cannot be switched On; Off and Follow stay harmless and store absence.
            let old_world = create_profile(&sample_request()).unwrap();
            assert!(set_guest_virtual_memory(&old_world.id, Some(true)).is_err());
            for choice in [Some(false), None] {
                set_guest_virtual_memory(&old_world.id, choice).unwrap();
                assert_eq!(get_profile(&old_world.id).unwrap().guest_virtual_memory, None);
            }
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn newclassic_256mb_rejects_guest_virtual_memory_on_and_allows_recovery() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::newclassic_256mb_rejects_guest_virtual_memory_on_and_allows_recovery_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn newclassic_256mb_rejects_guest_virtual_memory_on_and_allows_recovery_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            assert_eq!(profile.ram_mb, 256);
            set_system_architecture(&profile.id, Some("newclassic".into())).unwrap();

            let err = set_guest_virtual_memory(&profile.id, Some(true)).unwrap_err();
            assert!(err.contains("New Classic does not support"), "{err}");
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            set_guest_virtual_memory(&profile.id, Some(false)).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, Some(false));
            set_guest_virtual_memory(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            // A pre-fix manifest carrying guest_virtual_memory = true on 256 MB New Classic
            // still lets the user recover to Off or Follow Mac OS.
            update_metadata(&profile.id, |vm| vm.guest_virtual_memory = Some(true)).unwrap();
            set_guest_virtual_memory(&profile.id, Some(false)).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, Some(false));
            update_metadata(&profile.id, |vm| vm.guest_virtual_memory = Some(true)).unwrap();
            set_guest_virtual_memory(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn system_architecture_defaults_coherent_round_trips_reaches_prefs_and_survives_duplicate() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::system_architecture_defaults_coherent_round_trips_reaches_prefs_and_survives_duplicate_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn system_architecture_defaults_coherent_round_trips_reaches_prefs_and_survives_duplicate_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert_eq!(get_profile(&profile.id).unwrap().system_architecture, None);
            let prefs_path = vm_dir_for(&profile.id).join("prefs");
            let prefs_architecture = || {
                enforce_newworld_prefs_file(&profile.id).unwrap();
                crate::prefs::load_prefs(&prefs_path).unwrap().get("architecture").map(str::to_string)
            };
            assert_eq!(prefs_architecture(), None, "an existing Mac writes no architecture line");

            // Retired Routed Memory writes are refused (#2871 Phase C), while a legacy saved
            // "routed" manifest migrates on read to Coherent Memory and strips any stale pref.
            assert!(set_system_architecture(&profile.id, Some("routed".into())).is_err());
            update_metadata(&profile.id, |vm| vm.system_architecture = Some("routed".into())).unwrap();
            assert_eq!(prefs_architecture(), None, "legacy routed migrates on read to coherent");
            assert!(is_newworld_profile_owned_pref("architecture"), "the prefs editor cannot fork it");

            set_system_architecture(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().system_architecture, None);
            assert_eq!(prefs_architecture(), None, "Coherent removes the line again");

            // The fixture is still provisional (not installed), so New Classic is refused with
            // the Settings wording; Old World Macs cannot carry any architecture.
            let refused = set_system_architecture(&profile.id, Some("newclassic".into())).unwrap_err();
            assert!(refused.contains("Finish installing"), "{refused}");
            update_metadata(&profile.id, |vm| vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.into())).unwrap();
            set_system_architecture(&profile.id, Some("newclassic".into())).unwrap();
            assert!(fs::read_to_string(manifest_path()).unwrap().contains("\"system_architecture\": \"newclassic\""));
            assert_eq!(prefs_architecture().as_deref(), Some("newclassic"));
            let copy = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert_eq!(get_profile(&copy.id).unwrap().system_architecture.as_deref(), Some("newclassic"));

            let old_world = create_profile(&sample_request()).unwrap();
            assert_eq!(old_world.machine_type, None);
            assert!(set_system_architecture(&old_world.id, Some("newclassic".into())).is_err());
            set_system_architecture(&old_world.id, None).unwrap();

            // Per-Mac Machine type: new NewWorld Macs default to `auto`; legacy None stays
            // Desktop; explicit setting updates and copies on duplicate; OldWorld refuses.
            let ext_iso = vm_library_dir().with_file_name("external-machine-type-test.iso");
            fs::write(&ext_iso, vec![0u8; 4096]).unwrap();
            let mut nw_req = sample_request();
            nw_req.machine_target = "newworld".to_string();
            nw_req.disk_mode = "existing".to_string();
            nw_req.disk_path = ext_iso.to_string_lossy().into_owned();
            let new_nw = create_profile(&nw_req).unwrap();
            let _ = fs::remove_file(&ext_iso);
            assert_eq!(new_nw.machine_type.as_deref(), Some("auto"));
            set_machine_type(&new_nw.id, Some("laptop".into())).unwrap();
            assert_eq!(get_profile(&new_nw.id).unwrap().machine_type.as_deref(), Some("laptop"));
            let nw_copy = duplicate_profile(&new_nw.id, "Copy of NewWorld").unwrap();
            assert_eq!(get_profile(&nw_copy.id).unwrap().machine_type.as_deref(), Some("laptop"));
            assert!(set_machine_type(&old_world.id, Some("laptop".into())).is_err());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn memory_mode_setters_cannot_commit_during_a_ram_transition() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::memory_mode_setters_cannot_commit_during_a_ram_transition_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn memory_mode_setters_cannot_commit_during_a_ram_transition_isolated_worker() {
        (|| {
        use std::sync::{Arc, Barrier};
        for ram in [64, 128, 512] {
            with_temp_dir(|_| {
                let mut profile = installed_native_profile();
                profile.media_rom = native_nvram_request().media_rom;
                save_test_manifest(&[profile.clone()]).unwrap();
                // Pause the RAM owner before its write. Direct/CLI setters must
                // refuse custody instead of reading a 256 MB snapshot and later
                // committing it over the owner's restricted RAM transition.
                let reservation = lock_storage(&profile.id).unwrap();
                let barrier = Arc::new(Barrier::new(2));
                let other_barrier = Arc::clone(&barrier);
                let id = profile.id.clone();
                let worker = std::thread::spawn(move || {
                    other_barrier.wait();
                    (set_guest_virtual_memory(&id, Some(true)),
                     set_system_architecture(&id, Some("newclassic".into())))
                });
                barrier.wait();
                let (vm, arch) = worker.join().unwrap();
                assert!(vm.is_err() && arch.is_err(), "setters bypassed active RAM custody");
                update_metadata(&profile.id, |p| p.ram_mb = ram).unwrap();
                drop(reservation);
                assert!(set_system_architecture(&profile.id, Some("newclassic".into())).is_err());
                if ram == 64 {
                    // #3379/#3451: 64 MB refuses an explicit On, but admits Off and Follow Mac OS
                    // (the emulator resolves Follow to hybrid at 64 MB).
                    assert!(set_guest_virtual_memory(&profile.id, Some(true)).is_err());
                    assert!(set_guest_virtual_memory(&profile.id, Some(false)).is_ok());
                    assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, Some(false));
                    assert!(set_guest_virtual_memory(&profile.id, None).is_ok());
                    let saved = get_profile(&profile.id).unwrap();
                    assert_eq!(saved.ram_mb, ram);
                    assert_eq!(saved.guest_virtual_memory, None);
                    assert_eq!(saved.system_architecture, None);
                } else {
                    // #2871 Phase B/C: 128 and 512 MB admit Virtual Memory on under Coherent Memory,
                    // while New Classic remains restricted to 256 MB and Routed writes are refused.
                    assert!(set_guest_virtual_memory(&profile.id, Some(true)).is_ok());
                    assert!(set_system_architecture(&profile.id, Some("newclassic".into())).is_err());
                    assert!(set_system_architecture(&profile.id, Some("routed".into())).is_err());
                    let saved = get_profile(&profile.id).unwrap();
                    assert_eq!(saved.ram_mb, ram);
                    assert_eq!(saved.guest_virtual_memory, Some(true));
                    assert_eq!(saved.system_architecture, None);
                }
            });
        }
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn newclassic_snapshot_is_recorded_reverted_deleted_and_not_duplicated() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::newclassic_snapshot_is_recorded_reverted_deleted_and_not_duplicated_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn newclassic_snapshot_is_recorded_reverted_deleted_and_not_duplicated_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let mut profile = small_native_profile();
            update_metadata(&profile.id, |vm| vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.into())).unwrap();
            profile = get_profile(&profile.id).unwrap();
            let disk = PathBuf::from(profile.system_disk.clone().unwrap());
            let snapshot = crate::newclassic_snapshot::snapshot_path(&vm_dir_for(&profile.id));
            fs::write(&disk, b"before New Classic").unwrap();

            // The real launch primitive (clonefile) on macOS; the Linux CI runner has no
            // clonefile, so it exercises the same bookkeeping with a plain copy.
            #[cfg(target_os = "macos")]
            let take = |p: &VmProfile| take_newclassic_snapshot(p);
            #[cfg(not(target_os = "macos"))]
            let take = |p: &VmProfile| take_newclassic_snapshot_with(p, |s, d| fs::copy(s, d).map(|_| ()));
            take(&profile).unwrap();
            let record = get_profile(&profile.id).unwrap().newclassic_snapshot.expect("recorded");
            assert!(!record.taken_at.is_empty());
            assert!(fs::read_to_string(manifest_path()).unwrap().contains("\"newclassic_snapshot\""));
            fs::write(&disk, b"New Classic wrote this").unwrap();

            // Duplicate copies neither the file nor the record.
            let copy = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert_eq!(get_profile(&copy.id).unwrap().newclassic_snapshot, None);
            assert!(!crate::newclassic_snapshot::exists(&vm_dir_for(&copy.id)));

            // A refused clone keeps the earlier snapshot and its record, and says why.
            let refused = take_newclassic_snapshot_with(&profile, |_, _| {
                Err(std::io::Error::new(std::io::ErrorKind::Unsupported, "not APFS"))
            })
            .unwrap_err();
            assert!(refused.contains("not APFS") && refused.contains("snapshot"), "{refused}");
            assert_eq!(fs::read(&snapshot).unwrap(), b"before New Classic");
            assert_eq!(get_profile(&profile.id).unwrap().newclassic_snapshot, Some(record));

            let reverted = revert_newclassic_snapshot(&profile.id).unwrap();
            assert_eq!(reverted.newclassic_snapshot, None);
            assert_eq!(fs::read(&disk).unwrap(), b"before New Classic");
            assert_eq!(reverted.system_disk, profile.system_disk, "same disk path after revert");
            assert!(revert_newclassic_snapshot(&profile.id).unwrap_err().contains("no snapshot"));

            take(&profile).unwrap();
            let deleted = delete_newclassic_snapshot(&profile.id).unwrap();
            assert_eq!(deleted.newclassic_snapshot, None);
            assert!(!snapshot.exists());
            assert_eq!(fs::read(&disk).unwrap(), b"before New Classic", "delete keeps the disk");
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn a_duplicated_mac_starts_with_no_writable_volumes_of_its_own() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::a_duplicated_mac_starts_with_no_writable_volumes_of_its_own_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn a_duplicated_mac_starts_with_no_writable_volumes_of_its_own_isolated_worker() {
        (|| {
        if !native_hfs_tools_available() {
            eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
            return;
        }
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            create_work_disk(&profile.id, "Work Disk", 32).unwrap();
            let clone = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert!(
                clone.writable_volumes.is_empty(),
                "two Macs must never share one writable image",
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn parallel_vm_fixtures_are_serialized_and_isolated() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        use std::sync::Arc;

        let active = Arc::new(AtomicUsize::new(0));
        let workers: Vec<_> = (0..2)
            .map(|_| {
                let active = Arc::clone(&active);
                std::thread::spawn(move || {
                    with_temp_dir(|dir| {
                        assert_eq!(active.fetch_add(1, Ordering::SeqCst), 0);
                        std::thread::yield_now();
                        save_test_manifest(&[]).unwrap();
                        assert_eq!(manifest_path(), dir.join("vms.json"));
                        assert!(dir.join("vms.json").is_file());
                        assert_eq!(active.fetch_sub(1, Ordering::SeqCst), 1);
                    });
                })
            })
            .collect();

        for worker in workers {
            worker.join().unwrap();
        }
    }

    #[test]
    fn test_create_profile_produces_bootable_prefs() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();

            assert!(
                profile.id.ends_with(".sheepvm"),
                "VM dir must end with .sheepvm"
            );

            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            assert!(prefs_path.exists(), "prefs file must exist");

            let content = fs::read_to_string(&prefs_path).unwrap();
            let pf = crate::prefs::PrefsFile::parse(&content);

            assert_eq!(pf.get("rom"), Some("/Users/Shared/macemu/test.rom"));
            assert_eq!(pf.get("ramsize"), Some("256M"));
            assert_eq!(pf.get("screen"), Some("win/1024/768"));
            assert_eq!(pf.get("mousegrabscale"), Some("150"));
            assert_eq!(pf.get("noclipboard"), Some("false"));
            assert_eq!(pf.get("sheepssl"), None, "a new Mac is on Automatic");
            assert_eq!(pf.get("extfs"), Some("false"));
            assert_eq!(pf.get("dynamic_resize"), None);
            assert_eq!(pf.get("video_mode_list"), None);
            assert_eq!(
                pf.get("fastappletalk"),
                None,
                "OldWorld profiles must not inherit a NewWorld-only policy"
            );
            assert!(pf.get("ether").is_some(), "networking should be configured");
            assert!(
                !pf.get_all("disk").is_empty(),
                "at least one disk must be attached"
            );
        });
    }

    #[test]
    fn test_create_profile_with_cd_sets_bootdriver() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.cd_path = "/path/to/install.iso".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = String::new();

            let profile = create_profile(&req).unwrap();
            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let content = fs::read_to_string(&prefs_path).unwrap();
            let pf = crate::prefs::PrefsFile::parse(&content);

            assert_eq!(pf.get("cdrom"), Some("/path/to/install.iso"));
            assert_eq!(pf.get("title"), Some("Test Mac"));
            assert_eq!(
                pf.get("bootdriver"),
                Some("-62"),
                "CD boot must set bootdriver -62"
            );
        });
    }

    #[test]
    fn test_create_newworld_profile_uses_media_source_not_disk_pref() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos921".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/path/to/macos-9.2.1.iso".to_string();

            let profile = create_profile(&req).unwrap();
            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let pf = crate::prefs::load_prefs(&prefs_path).unwrap();

            assert_eq!(profile.machine_target, "newworld");
            assert!(!profile.ati_graphics);
            assert!(!profile.r100_graphics);
            assert_eq!(profile.graphics_adapter.as_deref(), Some("sheepstation"));
            assert!(profile.graphics_choice_remembered);
            assert_eq!(profile.graphics_policy_version, 1);
            assert_eq!(profile.disk_paths, vec!["/path/to/macos-9.2.1.iso"]);
            assert_eq!(pf.get("machine"), Some("newworld"));
            assert_eq!(pf.get("rom"), Some("@asset:rom-newworld@"));
            assert_eq!(pf.get("bootdriver"), Some("-62"));
            assert_eq!(pf.get("displaycolordepth"), Some("32"));
            assert_eq!(pf.get("nogui"), Some("true"));
            assert_eq!(pf.get("nocdrom"), Some("false"));
            assert_eq!(pf.get("idlewait"), Some("true"));
            assert_eq!(pf.get("vncserver"), None);
            assert_eq!(pf.get("vncport"), None);
            assert_eq!(pf.get("mousegrabscale"), Some("150"));
            assert_eq!(pf.get("noclipboard"), Some("false"));
            assert_eq!(pf.get("sheepssl"), None, "a new Mac is on Automatic");
            assert_eq!(pf.get("extfs"), Some("false"));
            assert_eq!(pf.get("dynamic_resize"), Some("true"));
            assert_eq!(pf.get("video_mode_list"), Some("full"));
            assert_eq!(
                pf.get("fastappletalk"),
                Some("true"),
                "new NAT profiles should skip the unreachable AppleTalk-router wait"
            );
            assert!(
                pf.get_all("disk").is_empty(),
                "source media must not be attached directly"
            );
        });
    }

    #[test]
    fn chosen_system_disk_size_is_created_and_recorded() {
        with_temp_dir(|_| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos922".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/nonexistent/Mac OS 9.2.2.iso".to_string();
            req.target_disk_mode = "create".to_string();
            req.storage_topology.clear();

            req.system_disk_gib = Some(3);
            let error = create_profile(&req).unwrap_err();
            assert!(error.contains("not offered"), "{}", error);
            assert!(list_profiles().is_empty());

            req.system_disk_gib = Some(2);
            let profile = create_profile(&req).unwrap();
            let system = Path::new(profile.system_disk.as_deref().unwrap());
            assert_eq!(fs::metadata(system).unwrap().len(), 2 * GIB);
            assert_eq!(profile.system_disk_bytes, Some(2 * GIB));
            // The installer does not exist, so this is the blank fallback at the chosen size.
            assert_eq!(profile.system_disk_format.as_deref(), Some(SYSTEM_DISK_BLANK));
        });
    }

    #[test]
    fn default_newworld_profile_keeps_iso_and_system_disk_as_explicit_roles() {
        with_temp_dir(|_| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos922".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/path with spaces/Mac OS 9.2.2.iso".to_string();
            req.target_disk_mode = "create".to_string();
            req.target_disk_size_gb = 200.0; // ignored: the supported product target is fixed.
                                             // The backend default, not a WebView-only override, owns this topology.
            req.storage_topology.clear();

            let profile = create_profile(&req).unwrap();
            let system = Path::new(profile.system_disk.as_deref().unwrap());
            assert_eq!(
                profile.storage_topology.as_deref(),
                Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1)
            );
            assert_eq!(
                profile.installer_media.as_deref(),
                Some(req.disk_path.as_str())
            );
            assert_eq!(
                profile.disk_paths,
                vec![system.to_string_lossy().to_string()]
            );
            assert_eq!(
                fs::metadata(system).unwrap().len(),
                NATIVE_SYSTEM_DISK_BYTES
            );
            // #2640: this "installer" does not exist, so the pre-format attempt must fall back
            // to the blank disk rather than fail the create, and the record must say so.
            assert_eq!(profile.system_disk_format.as_deref(), Some(SYSTEM_DISK_BLANK));
            assert_eq!(profile.system_disk_bytes, Some(NATIVE_SYSTEM_DISK_BYTES));
            assert_eq!(
                profile.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_INSTALLER)
            );
            assert_eq!(profile.installer_partition, None);
            assert_eq!(profile.installed_partition, None);

            let pf = crate::prefs::load_prefs(&vm_dir_for(&profile.id).join("prefs")).unwrap();
            assert_eq!(pf.get("nocdrom"), Some("true"));
            assert!(pf.get("disk").is_none());
            assert!(pf.get("cdrom").is_none());

            let provisional = mark_vm_installed(&profile.id).unwrap();
            assert_eq!(
                provisional.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_TARGET_PENDING)
            );
            let failed =
                fail_native_target_boot(&profile.id, "Target stopped before Finder").unwrap();
            assert_eq!(
                failed.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_TARGET_FAILED)
            );
            assert_eq!(
                failed.newworld_boot_detail.as_deref(),
                Some("Target stopped before Finder")
            );
            let stale_confirmation = confirm_native_target_boot(&profile.id).unwrap();
            assert_eq!(
                stale_confirmation.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_TARGET_FAILED)
            );
            let retried = retry_native_target_boot(&profile.id).unwrap();
            assert_eq!(
                retried.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_TARGET_PENDING)
            );
            let verified = confirm_native_target_boot(&profile.id).unwrap();
            assert_eq!(
                verified.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_INSTALLED)
            );
            update_metadata(&profile.id, |vm| vm.hosted_opengl = true).unwrap();
            assert!(return_to_native_installer(&profile.id).unwrap_err().contains("Restore Apple OpenGL"));
            assert!(set_native_installer_media(&profile.id, "/new.iso".into())
                .unwrap_err().contains("Restore Apple OpenGL"));
            let unchanged = get_profile(&profile.id).unwrap();
            assert_eq!(unchanged.newworld_boot_role, verified.newworld_boot_role);
            assert_eq!(unchanged.installer_media, verified.installer_media);
            update_metadata(&profile.id, |vm| vm.hosted_opengl = false).unwrap();
            let repair = return_to_native_installer(&profile.id).unwrap();
            assert_eq!(
                repair.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_INSTALLER)
            );
            std::env::remove_var("NS_SHEEP_CLI");
        });
    }

    #[test]
    fn runtime_optical_state_accepts_both_installed_newworld_topologies_only() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            let refused =
                set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                    .unwrap_err();
            assert!(refused.contains("verified installed NewWorld Mac"));

            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let inserted =
                set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                    .unwrap();
            assert_eq!(
                inserted.runtime_optical_media.as_deref(),
                Some("/external/runtime.iso")
            );
            assert_eq!(
                get_profile(&profile.id).unwrap().runtime_optical_media,
                inserted.runtime_optical_media
            );

            let ejected = set_runtime_optical_media(&profile.id, None).unwrap();
            assert!(ejected.runtime_optical_media.is_none());

            let combined = VmProfile {
                id: "combined-installed".to_string(),
                storage_topology: Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string()),
                newworld_boot_role: None,
                installer_partition: Some(6),
                installed_partition: Some(7),
                active_boot_partition: Some(7),
                system_disk: None,
                disk_paths: vec!["/managed/combined.dsk".to_string()],
                ..small_native_profile()
            };
            save_test_manifest(&[combined.clone()]).unwrap();
            let inserted = set_runtime_optical_media(
                &combined.id,
                Some("/external/runtime.iso".to_string()),
            )
            .unwrap();
            assert_eq!(inserted.active_boot_partition, Some(7));
            assert_eq!(inserted.disk_paths, vec!["/managed/combined.dsk"]);
        });
    }

    /// #1065: both NewWorld topologies provision the shared device-1 slot; Old World retains
    /// its separate CD-ROM driver and therefore remains the only topology refusal here.
    #[test]
    fn optical_device_topology_reason_names_the_real_class_for_each_vm() {
        with_temp_dir(|_| {
            let native = small_native_profile();
            assert!(native.optical_device_topology_reason().is_none());

            let oldworld = VmProfile {
                machine_target: "oldworld".to_string(),
                storage_topology: None,
                ..native.clone()
            };
            let oldworld_reason = oldworld.optical_device_topology_reason().unwrap();
            assert!(oldworld_reason.contains("Old World"));

            // The combined image remains device 0; its launch now provisions packet device 1.
            let combined_installed = VmProfile {
                storage_topology: None,
                installed_partition: Some(7),
                active_boot_partition: Some(7),
                newworld_boot_role: None,
                ..native.clone()
            };
            assert!(combined_installed.optical_device_topology_reason().is_none());
            assert!(combined_installed.is_installed_newworld());

            // Native-separate but not yet installed keeps device-1-exists but is still
            // gated by the caller's own installed-role check, so the topology reason alone
            // is None here -- callers layer the role check on top (see
            // set_runtime_optical_media above).
            let native_not_installed = VmProfile {
                newworld_boot_role: Some(NEWWORLD_BOOT_INSTALLER.to_string()),
                ..native.clone()
            };
            assert!(native_not_installed
                .optical_device_topology_reason()
                .is_none());
        });
    }

    #[test]
    fn guest_tools_seen_persists_on_profile_and_roundtrips() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert_eq!(profile.guest_tools_seen, None);
            let seen = crate::guest_tools::SeenGuestTools {
                disc_version: 2,
                components: std::collections::BTreeMap::from([(
                    "secure-web-certificate".to_string(),
                    1,
                )]),
            };
            let updated = set_guest_tools_seen(&profile.id, seen.clone()).unwrap();
            assert_eq!(updated.guest_tools_seen.as_ref(), Some(&seen));
            assert_eq!(get_profile(&profile.id).unwrap().guest_tools_seen, Some(seen.clone()));
            assert!(set_guest_tools_seen("missing.sheepvm", seen).is_err());
        });
    }

    #[test]
    fn guest_tools_installed_persists_backward_compatibly_on_profile() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert_eq!(profile.guest_tools_installed, None);
            let json = serde_json::to_value(&profile).unwrap();
            assert!(json.get("guest_tools_installed").is_none());

            let after_cert = record_guest_tools_installed(&profile.id, 0, true, false).unwrap();
            let expected_cert = crate::guest_tools::InstalledGuestTools {
                disc_version: None,
                cert_installed: true,
                tz_installed: false,
            };
            assert_eq!(after_cert.guest_tools_installed.as_ref(), Some(&expected_cert));

            let after_wizard = record_guest_tools_installed(&profile.id, 7, false, true).unwrap();
            let expected_full = crate::guest_tools::InstalledGuestTools {
                disc_version: Some(7),
                cert_installed: true,
                tz_installed: true,
            };
            assert_eq!(after_wizard.guest_tools_installed.as_ref(), Some(&expected_full));
            assert_eq!(
                get_profile(&profile.id).unwrap().guest_tools_installed,
                Some(expected_full)
            );
            assert!(record_guest_tools_installed("missing.sheepvm", 7, true, true).is_err());
        });
    }

    #[test]
    fn guest_tools_prompt_dismissed_persists_on_profile_and_roundtrips() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert!(!profile.guest_tools_prompt_dismissed);
            let dismissed = set_guest_tools_prompt_dismissed(&profile.id, true).unwrap();
            assert!(dismissed.guest_tools_prompt_dismissed);
            assert!(get_profile(&profile.id).unwrap().guest_tools_prompt_dismissed);
            let cleared = set_guest_tools_prompt_dismissed(&profile.id, false).unwrap();
            assert!(!cleared.guest_tools_prompt_dismissed);
            assert!(!get_profile(&profile.id).unwrap().guest_tools_prompt_dismissed);
            assert!(set_guest_tools_prompt_dismissed("missing.sheepvm", true).is_err());
        });
    }

    #[test]
    fn managed_exchange_disk_is_bundle_owned_reusable_and_excludes_optical() {
        with_temp_dir(|dir| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let source = writable_ata_fixture(dir, "NewSheep Exchange");
            let managed = vm_dir_for(&profile.id).join("exchange.dsk");
            fs::copy(source, &managed).unwrap();

            let attached = set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();
            assert_eq!(
                attached.exchange_disk.as_deref().map(Path::new),
                Some(managed.as_path())
            );
            let optical_error =
                set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                    .unwrap_err();
            // The FACT -- the removable disk holds the drive and must be disconnected -- not
            // one phrasing of it. Pinning "device 1" here failed when that jargon was taken
            // out of user-facing copy, on a change that altered no behaviour.
            assert!(optical_error.contains("removable disk"));
            assert!(optical_error.contains("Disconnect it"));

            let detached = set_managed_exchange_disk(&profile.id, None).unwrap();
            assert!(detached.exchange_disk.is_none());
            assert!(
                managed.is_file(),
                "disconnect must retain the VM-owned disk"
            );
            let plan = exchange_disk_plan(&profile.id).unwrap();
            assert_eq!(plan.volume, "NewSheep Exchange");
            assert!(plan.can_complete_safely);
            let reattached = create_managed_exchange_disk(&profile.id).unwrap();
            assert_eq!(
                reattached.exchange_disk.as_deref().map(Path::new),
                Some(managed.as_path())
            );
        });
    }

    /// `copy_or_clone`'s message when a full copy needs confirmation differs by platform:
    /// macOS attempts a `clonefile` and reports why that failed; elsewhere there is no
    /// clone to attempt, so the message says so directly (#1326). Same underlying
    /// behavior (a full copy needs explicit confirmation), platform-appropriate wording.
    fn assert_full_copy_confirmation_required(msg: &str) {
        #[cfg(target_os = "macos")]
        assert!(
            msg.contains("full-copy capacity plan"),
            "unexpected message: {msg}"
        );
        #[cfg(not(target_os = "macos"))]
        assert!(
            msg.contains("requires confirmation for a full disk copy"),
            "unexpected message: {msg}"
        );
    }

    #[test]
    fn imported_removable_disk_is_verified_owned_and_reconnectable() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::imported_removable_disk_is_verified_owned_and_reconnectable_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn imported_removable_disk_is_verified_owned_and_reconnectable_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let source_sha = disk_sha256(&source).unwrap();
            let mut source_permissions = fs::metadata(&source).unwrap().permissions();
            source_permissions.set_mode(0o444);
            fs::set_permissions(&source, source_permissions).unwrap();
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            let plan = removable_disk_import_plan(&profile.id, source.to_str().unwrap()).unwrap();
            assert_eq!(plan.volume, "Portable Work");
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
            let confirmation_error =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), false)
                    .unwrap_err();
            assert_full_copy_confirmation_required(&confirmation_error);
            assert!(!vm_dir_for(&profile.id)
                .join(".removable.dsk.importing")
                .exists());
            let attached =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), true).unwrap();
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
            let managed = PathBuf::from(attached.exchange_disk.as_ref().unwrap());
            assert_eq!(managed, vm_dir_for(&profile.id).join("removable.dsk"));
            assert_ne!(
                managed.canonicalize().unwrap(),
                source.canonicalize().unwrap()
            );
            assert_eq!(disk_sha256(&managed).unwrap(), source_sha);
            assert_eq!(disk_sha256(&source).unwrap(), source_sha);
            assert_eq!(
                fs::metadata(&source).unwrap().permissions().mode() & 0o777,
                0o444
            );
            assert_ne!(
                fs::metadata(&managed).unwrap().permissions().mode() & 0o200,
                0
            );
            OpenOptions::new()
                .read(true)
                .write(true)
                .open(&managed)
                .unwrap();
            assert_eq!(
                attached.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
            assert_eq!(
                attached
                    .exchange_disk_import
                    .as_ref()
                    .unwrap()
                    .source_sha256,
                source_sha
            );
            assert!(import_exchange_file(&profile.id, &root.join("host.txt"))
                .unwrap_err()
                .contains("only for the generated Exchange Disk"));
            assert!(set_runtime_optical_media(
                &profile.id,
                Some("/external/runtime.iso".to_string())
            )
            .unwrap_err()
            .contains("removable disk"));

            let detached = set_managed_exchange_disk(&profile.id, None).unwrap();
            assert!(detached.exchange_disk.is_none());
            assert_eq!(
                detached.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
            assert!(managed.is_file());
            let reattached = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert_eq!(
                reattached.exchange_disk.as_deref().map(Path::new),
                Some(managed.as_path())
            );

            assert!(reconnect_imported_removable_disk(&profile.id).is_ok());
            update_metadata(&profile.id, |vm| {
                vm.exchange_disk_kind = Some(REMOVABLE_KIND_EXCHANGE.to_string());
                vm.exchange_disk_import = None;
            })
            .unwrap();
            assert!(reconnect_imported_removable_disk(&profile.id)
                .unwrap_err()
                .contains("no retained imported removable disk"));
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn interrupted_removable_manifest_commit_recovers_verified_media() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::interrupted_removable_manifest_commit_recovers_verified_media_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn interrupted_removable_manifest_commit_recovers_verified_media_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
            let error = import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                .unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
            assert!(error.contains("retained for automatic recovery"));
            assert!(vm_dir_for(&profile.id).join("removable.dsk").is_file());
            assert!(pending_removable_import_path(&profile.id).is_file());

            let recovered = reconnect_imported_removable_disk(&profile.id).unwrap();
            let expected = vm_dir_for(&profile.id).join("removable.dsk");
            assert_eq!(
                recovered.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
            assert!(recovered.exchange_disk_import.is_some());
            assert_eq!(
                recovered.exchange_disk.as_deref().map(Path::new),
                Some(expected.as_path()),
            );
            assert!(!pending_removable_import_path(&profile.id).exists());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn interrupted_removable_publication_and_directory_sync_failures_are_recoverable() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::interrupted_removable_publication_and_directory_sync_failures_are_recoverable_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn interrupted_removable_publication_and_directory_sync_failures_are_recoverable_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            *TEST_STOP_AFTER_REMOVABLE_SIDECAR.lock().unwrap() = true;
            let error = import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                .unwrap_err();
            *TEST_STOP_AFTER_REMOVABLE_SIDECAR.lock().unwrap() = false;
            assert!(error.contains("after removable-import recovery publication"));
            assert!(vm_dir_for(&profile.id)
                .join(".removable.dsk.importing")
                .is_file());
            let recovered = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert_eq!(
                recovered.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );

            set_managed_exchange_disk(&profile.id, None).unwrap();
            let managed = vm_dir_for(&profile.id).join("removable.dsk");
            let provenance = get_profile(&profile.id)
                .unwrap()
                .exchange_disk_import
                .unwrap();
            let mut file = OpenOptions::new()
                .read(true)
                .write(true)
                .open(&managed)
                .unwrap();
            file.seek(SeekFrom::End(-1)).unwrap();
            let mut last = [0u8; 1];
            file.read_exact(&mut last).unwrap();
            file.seek(SeekFrom::End(-1)).unwrap();
            file.write_all(&[last[0] ^ 1]).unwrap();
            drop(file);
            write_pending_removable_import(&profile.id, &provenance).unwrap();
            let guest_modified_sha = disk_sha256(&managed).unwrap();
            assert_ne!(guest_modified_sha, provenance.source_sha256);
            let reconnected = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert!(reconnected.exchange_disk.is_some());
            assert_eq!(disk_sha256(&managed).unwrap(), guest_modified_sha);
        });

        with_temp_dir(|root| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            *TEST_DIRECTORY_SYNC_CALL.lock().unwrap() = (0, Some(1));
            let first_error =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                    .unwrap_err();
            assert!(
                first_error
                    .contains("directory sync failure after removable-import recovery state"),
                "{}",
                first_error
            );
            assert!(!vm_dir_for(&profile.id).join("removable.dsk").exists());

            *TEST_DIRECTORY_SYNC_CALL.lock().unwrap() = (0, Some(2));
            let second_error =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                    .unwrap_err();
            assert!(
                second_error
                    .contains("directory sync failure after managed removable disk publication"),
                "{}",
                second_error
            );
            *TEST_DIRECTORY_SYNC_CALL.lock().unwrap() = (0, None);
            let recovered = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert_eq!(
                recovered.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn removable_import_refuses_bundle_sources_and_existing_device_one_media() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::removable_import_refuses_bundle_sources_and_existing_device_one_media_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn removable_import_refuses_bundle_sources_and_existing_device_one_media_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            let inside = vm_dir_for(&profile.id).join("inside.dsk");
            fs::copy(&source, &inside).unwrap();
            assert!(
                removable_disk_import_plan(&profile.id, inside.to_str().unwrap())
                    .unwrap_err()
                    .contains("outside this Mac's managed bundle")
            );
            fs::remove_file(&inside).unwrap();
            set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                .unwrap();
            assert!(
                removable_disk_import_plan(&profile.id, source.to_str().unwrap())
                    .unwrap_err()
                    .contains("current device-1 media")
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn managed_exchange_host_access_fails_closed_while_storage_is_owned() {
        with_temp_dir(|dir| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let source = writable_ata_fixture(dir, "NewSheep Exchange");
            let managed = vm_dir_for(&profile.id).join("exchange.dsk");
            fs::copy(source, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed)).unwrap();

            let owner = lock_storage(&profile.id).unwrap();
            let host_source = dir.join("locked.txt");
            fs::write(&host_source, b"must not enter a guest-owned disk").unwrap();
            let error = import_exchange_file(&profile.id, &host_source).unwrap_err();
            assert!(error.contains("storage transition"));
            drop(owner);
        });
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn exchange_identity_distinguishes_forks_and_finder_codes() {
        with_temp_dir(|dir| {
            let make = |name: &str, data: &[u8], resource: &[u8], codes: &[u8; 8], flags: u8| {
                let path = dir.join(name);
                let mut finder_info = [0; 32];
                finder_info[..8].copy_from_slice(codes);
                finder_info[8] = flags;
                crate::volumes::write_native_mac_file(&path, &crate::volumes::MacFile {
                    data: data.to_vec(),
                    resource: resource.to_vec(),
                    finder_info,
                }).unwrap();
                exchange_file_identity(&path).unwrap()
            };
            let plain = make("plain", b"", b"", b"APPLTEST", 0);
            let app = make("app", b"", b"1234", b"APPLTEST", 0);
            assert_ne!(plain, app);
            assert_ne!(app, make("changed", b"", b"1235", b"APPLTEST", 0));
            assert_ne!(app, make("data", b"x", b"1234", b"APPLTEST", 0));
            assert_ne!(app, make("type", b"", b"1234", b"TEXTTEST", 0));
            assert_ne!(app, make("creator", b"", b"1234", b"APPLMACS", 0));
            assert_eq!(app, make("flags", b"", b"1234", b"APPLTEST", 4));
        });
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn exchange_transfer_stages_import_and_atomically_exports_exact_bytes() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::exchange_transfer_stages_import_and_atomically_exports_exact_bytes_isolated_worker",
        );
    }
    #[cfg(target_os = "macos")]
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn exchange_transfer_stages_import_and_atomically_exports_exact_bytes_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            if crate::volumes::require_host_hfs_tools().is_err()
                || !Path::new("/usr/bin/ditto").is_file()
            {
                eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
                return;
            }
            // Strip Homebrew directories so hfsutils (hformat/hmount/hcopy/humount) cannot be resolved via PATH.
            std::env::set_var("PATH", path_without_hfsutils(dir));
            let source_disk = formatted_exchange_fixture(dir)
                .expect("formatted HFS+ exchange fixture must succeed without hfsutils");
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let managed = vm_dir_for(&profile.id).join("exchange.dsk");
            fs::copy(source_disk, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();
            fs::write(
                vm_dir_for(&profile.id).join(".exchange.dsk.importing"),
                b"stale",
            )
            .unwrap();

            let host_source = dir.join("host-seed.txt");
            fs::write(&host_source, b"managed exchange exact-byte proof\n").unwrap();
            let imported = import_exchange_file(&profile.id, &host_source).unwrap();
            assert_eq!(imported.bytes, fs::metadata(&host_source).unwrap().len());
            assert_eq!(imported.sha256, disk_sha256(&host_source).unwrap());
            assert!(!vm_dir_for(&profile.id)
                .join(".exchange.dsk.importing")
                .exists());

            let export_dir = dir.join("exports");
            fs::create_dir(&export_dir).unwrap();
            let exported = export_exchange_file(&profile.id, "host-seed.txt", &export_dir).unwrap();
            let output = export_dir.join("host-seed.txt");
            assert_eq!(exported.sha256, imported.sha256);
            assert_eq!(fs::read(output).unwrap(), fs::read(&host_source).unwrap());

            let before_failed_import = disk_sha256(&managed).unwrap();
            // Simulate a copy helper reporting success after changing only resource bytes.
            // Neither the data hash nor either fork length can catch this.
            let application = dir.join("ResourceOnly");
            let mut finder_info = [0; 32];
            finder_info[..8].copy_from_slice(b"APPLTEST");
            crate::volumes::write_native_mac_file(&application, &crate::volumes::MacFile {
                data: vec![],
                resource: b"CODE1234".to_vec(),
                finder_info,
            }).unwrap();
            let failed = import_exchange_with_copy(&profile.id, &application, |ditto, src, dst, action| {
                ditto_copy_file(ditto, src, dst, action)?;
                fs::write(dst.join("..namedfork/rsrc"), b"CODE1235").unwrap();
                Ok(())
            });
            assert!(failed.unwrap_err().contains("verification"));
            assert_eq!(disk_sha256(&managed).unwrap(), before_failed_import);
            assert!(!vm_dir_for(&profile.id).join(".exchange.dsk.importing").exists());

            let unsupported = dir.join("this-name-is-more-than-thirty-one.txt");
            fs::write(&unsupported, b"must not reach staging").unwrap();
            assert!(import_exchange_file(&profile.id, &unsupported).is_err());
            assert_eq!(disk_sha256(&managed).unwrap(), before_failed_import);

            import_exchange_file(&profile.id, &application).unwrap();
            export_exchange_file(&profile.id, "ResourceOnly", &export_dir).unwrap();
            let back = export_dir.join("ResourceOnly");
            assert_eq!(fs::metadata(&back).unwrap().len(), 0);
            assert_eq!(fs::read(back.join("..namedfork/rsrc")).unwrap(), b"CODE1234");
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn exchange_detach_failure_retains_recovery_blocks_launch_and_reconciles() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::exchange_detach_failure_retains_recovery_blocks_launch_and_reconciles_isolated_worker",
        );
    }
    #[cfg(target_os = "macos")]
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn exchange_detach_failure_retains_recovery_blocks_launch_and_reconciles_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            if crate::volumes::require_host_hfs_tools().is_err()
                || !Path::new("/usr/bin/ditto").is_file()
            {
                eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
                return;
            }
            std::env::set_var("PATH", path_without_hfsutils(dir));
            let source_disk = formatted_exchange_fixture(dir)
                .expect("formatted HFS+ exchange fixture must succeed without hfsutils");
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let vm_dir = vm_dir_for(&profile.id);
            let managed = vm_dir.join("exchange.dsk");
            fs::copy(source_disk, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();

            let host_source = dir.join("host-seed.txt");
            fs::write(&host_source, b"exchange recovery roundtrip\n").unwrap();
            import_exchange_file(&profile.id, &host_source).unwrap();

            // Simulate a macOS detach failure during Exchange export: recovery state must remain
            // intact in `.exchange-hfs-home-*` and launch must fail closed until reconciled.
            let export_dir = dir.join("exports");
            fs::create_dir(&export_dir).unwrap();
            std::env::set_var("NS_NATIVE_HFSPLUS_FAULT", "detach");
            let export_err = export_exchange_file(&profile.id, "host-seed.txt", &export_dir)
                .unwrap_err();
            std::env::remove_var("NS_NATIVE_HFSPLUS_FAULT");
            assert!(
                export_err.contains("could not detach") || export_err.contains("detach failure"),
                "unexpected export detach error: {export_err}"
            );
            assert!(!export_dir.join(".host-seed.txt.exporting").exists());
            assert!(crate::volumes::has_native_recovery_state(&vm_dir, &managed));

            let launch_err = crate::require_exchange_disk_attachable_at_launch(&vm_dir, &managed)
                .unwrap_err();
            assert!(
                launch_err.contains("Exchange Disk") && launch_err.contains("quarantined"),
                "unexpected launch refusal: {launch_err}"
            );

            // Re-running an Exchange operation while stopped reconciles the exact device and clears
            // `.exchange-hfs-home-*`.
            let exported = export_exchange_file(&profile.id, "host-seed.txt", &export_dir).unwrap();
            assert_eq!(exported.bytes, fs::metadata(&host_source).unwrap().len());
            assert!(!crate::volumes::has_native_recovery_state(&vm_dir, &managed));
            crate::require_exchange_disk_attachable_at_launch(&vm_dir, &managed).unwrap();

            // Unresolvable retained `.exchange.dsk.importing` recovery state must prevent
            // `import_exchange_file` from unlinking the staged backing file.
            let staged = vm_dir.join(".exchange.dsk.importing");
            fs::write(&staged, b"live-staged-backing").unwrap();
            let stale_home = vm_dir.join(".exchange-hfs-home-stale-import");
            fs::create_dir_all(&stale_home).unwrap();
            fs::write(
                stale_home.join("mount.json"),
                serde_json::to_vec(&serde_json::json!({
                    "version": 1,
                    "image": staged.canonicalize().unwrap(),
                    "mountpoint": stale_home.join("volume"),
                    "device": "",
                    "phase": "attaching"
                }))
                .unwrap(),
            )
            .unwrap();
            let import_err = import_exchange_file(&profile.id, &host_source).unwrap_err();
            assert!(import_err.contains("ownership is uncertain"), "{import_err}");
            assert_eq!(fs::read(&staged).unwrap(), b"live-staged-backing");
            fs::remove_dir_all(&stale_home).unwrap();
            fs::remove_file(&staged).unwrap();
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn managed_exchange_creation_cleans_interrupted_staging_and_publishes_valid_media() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::managed_exchange_creation_cleans_interrupted_staging_and_publishes_valid_media_isolated_worker",
        );
    }
    #[cfg(target_os = "macos")]
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn managed_exchange_creation_cleans_interrupted_staging_and_publishes_valid_media_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            if crate::volumes::require_host_hfs_tools().is_err() {
                eprintln!("skipping: native macOS HFS+ tools (hdiutil) are unavailable");
                return;
            }
            // Strip Homebrew directories so hfsutils cannot participate on PATH.
            std::env::set_var("PATH", path_without_hfsutils(dir));
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let vm_dir = vm_dir_for(&profile.id);
            fs::write(vm_dir.join(".exchange.hfs.creating"), b"stale").unwrap();
            fs::write(vm_dir.join(".exchange.dsk.creating"), b"stale").unwrap();

            let created = create_managed_exchange_disk(&profile.id).unwrap();
            let disk = PathBuf::from(created.exchange_disk.unwrap());
            let info = inspect_exchange_disk(&disk).unwrap();
            assert_eq!(info.kind, "apm-hfsplus-ata");
            assert!(info.has_ata_driver);
            assert_eq!(info.partition_locked, Some(false));
            assert_eq!(info.volume, "NewSheep Exchange");
            assert!(info.size >= EXCHANGE_DISK_BYTES);
            let hfs_start = info.hfs_start.unwrap();
            let mut file = fs::File::open(&disk).unwrap();
            file.seek(SeekFrom::Start((hfs_start + 2) * 512)).unwrap();
            let mut hfsplus_signature = [0u8; 2];
            file.read_exact(&mut hfsplus_signature).unwrap();
            assert_eq!(&hfsplus_signature, b"H+");
            assert_eq!(info.blessed_dir, 0);
            assert_eq!(info.size % 512, 0);
            crate::volumes::verify_native_hfsplus(&disk).unwrap();
            assert!(!vm_dir.join(".exchange.hfs.creating").exists());
            assert!(!vm_dir.join(".exchange.dsk.creating").exists());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn exchange_host_access_refuses_legacy_classic_hfs_and_non_macos_without_hfsutils() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::exchange_host_access_refuses_legacy_classic_hfs_and_non_macos_without_hfsutils_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn exchange_host_access_refuses_legacy_classic_hfs_and_non_macos_without_hfsutils_isolated_worker() {
        (|| {
        with_temp_dir(|dir| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let legacy_source = writable_ata_fixture(dir, "NewSheep Exchange");
            let managed = vm_dir_for(&profile.id).join("exchange.dsk");
            fs::copy(legacy_source, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();

            let err = exchange_disk_for_host_access(&profile.id).unwrap_err();
            assert!(
                err.contains("Classic HFS from an earlier version"),
                "unexpected error: {err}"
            );
            let host_source = dir.join("seed.txt");
            fs::write(&host_source, b"data").unwrap();
            assert!(import_exchange_file(&profile.id, &host_source)
                .unwrap_err()
                .contains("Classic HFS from an earlier version"));
            assert!(export_exchange_file(&profile.id, "seed.txt", dir)
                .unwrap_err()
                .contains("Classic HFS from an earlier version"));

            let hfsplus_source = hfsplus_ata_fixture(dir, "NewSheep Exchange");
            fs::copy(hfsplus_source, &managed).unwrap();
            let hfsplus_info = inspect_exchange_disk(&managed).unwrap();
            assert_eq!(hfsplus_info.kind, "apm-hfsplus-ata");
            assert!(hfsplus_info.has_ata_driver);

            #[cfg(not(target_os = "macos"))]
            {
                assert!(import_exchange_file(&profile.id, &host_source)
                    .unwrap_err()
                    .contains("requires macOS"));
                assert!(export_exchange_file(&profile.id, "seed.txt", dir)
                    .unwrap_err()
                    .contains("requires macOS"));
                set_managed_exchange_disk(&profile.id, None).unwrap();
                fs::remove_file(&managed).unwrap();
                assert!(create_managed_exchange_disk(&profile.id)
                    .unwrap_err()
                    .contains("requires macOS"));
            }
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn native_newworld_import_copies_validates_and_records_provenance() {
        for force_full_copy in [false, true] {
            with_temp_dir(|dir| {
                let sheep_cli =
                    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
                std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
                let fixture = writable_ata_fixture(dir, "Imported System");
                let source = dir.join("Installed Mac Ω with spaces.dsk");
                fs::rename(fixture, &source).unwrap();
                fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
                let before = disk_sha256(&source).unwrap();
                let mut req = sample_request();
                req.machine_target = "newworld".to_string();
                req.os_target = "macos922".to_string();
                req.disk_mode = "existing".to_string();
                req.disk_path = String::new();
                req.target_disk_mode = "existing".to_string();
                req.target_disk_path = source.to_string_lossy().into_owned();
                req.storage_topology.clear();
                req.confirmed_full_copy = true;

                *TEST_FORCE_CLONE_ERROR.lock().unwrap() = force_full_copy;
                let created = create_profile(&req);
                *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
                let profile = created.unwrap();
                let managed = PathBuf::from(profile.system_disk.as_ref().unwrap());
                assert!(managed.starts_with(vm_dir_for(&profile.id)));
                assert_ne!(
                    managed.canonicalize().unwrap(),
                    source.canonicalize().unwrap()
                );
                assert_eq!(disk_sha256(&managed).unwrap(), before);
                assert_eq!(disk_sha256(&source).unwrap(), before);
                assert_eq!(fs::metadata(&source).unwrap().permissions().mode() & 0o777, 0o444);
                assert_ne!(fs::metadata(&managed).unwrap().permissions().mode() & 0o200, 0);
                OpenOptions::new().read(true).write(true).open(&managed).unwrap();
                assert_eq!(
                    profile.disk_paths,
                    vec![managed.to_string_lossy().into_owned()]
                );
                assert_eq!(profile.installer_media, None);
                assert_eq!(
                    profile.newworld_boot_role.as_deref(),
                    Some(NEWWORLD_BOOT_TARGET_PENDING)
                );
                let provenance = profile.system_disk_import.unwrap();
                assert_eq!(provenance.source_sha256, before);
                assert_eq!(provenance.volume, "Imported System");
                #[cfg(target_os = "macos")]
                assert_eq!(provenance.copy_method, if force_full_copy { "full copy" } else { "copy-on-write clone" });
                #[cfg(not(target_os = "macos"))]
                assert_eq!(provenance.copy_method, "full copy");
            });
        }
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn native_newworld_import_unlocks_apfs_immutable_stage_and_preserves_locked_source() {
        fn bsd_flags(path: &Path) -> u32 {
            let raw = CString::new(path.as_os_str().as_bytes()).unwrap();
            let mut stat: libc::stat = unsafe { std::mem::zeroed() };
            assert_eq!(unsafe { libc::stat(raw.as_ptr(), &mut stat) }, 0);
            stat.st_flags
        }
        fn set_bsd_flags(path: &Path, flags: u32) {
            let raw = CString::new(path.as_os_str().as_bytes()).unwrap();
            assert_eq!(
                unsafe { libc::chflags(raw.as_ptr(), flags) },
                0,
                "chflags failed on {}: {}",
                path.display(),
                std::io::Error::last_os_error()
            );
        }
        struct UnlockOnDrop(PathBuf);
        impl Drop for UnlockOnDrop {
            fn drop(&mut self) {
                let _ = clear_user_immutable_flag(&self.0);
                let _ = fs::set_permissions(&self.0, fs::Permissions::from_mode(0o644));
            }
        }

        with_temp_dir(|dir| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);

            let source = writable_ata_fixture(dir, "Finder Locked System");
            let source_sha = disk_sha256(&source).unwrap();
            let vm_dir = dir.join("locked-import.sheepvm");
            fs::create_dir(&vm_dir).unwrap();

            // Simulate Finder's "Locked" checkbox (UF_IMMUTABLE) plus read-only mode (0o444)
            // and an unrelated user flag (UF_NODUMP) that must stay intact when unlocking.
            fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
            let initial_flags = bsd_flags(&source) | libc::UF_IMMUTABLE | libc::UF_NODUMP;
            set_bsd_flags(&source, initial_flags);
            let _unlock_guard = UnlockOnDrop(source.clone());

            assert_ne!(bsd_flags(&source) & libc::UF_IMMUTABLE, 0);
            assert_eq!(fs::metadata(&source).unwrap().permissions().mode() & 0o777, 0o444);

            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
            let (published, provenance) =
                import_native_system_disk(source.to_str().unwrap(), &vm_dir, false).unwrap();
            let managed = PathBuf::from(&published);

            assert_eq!(provenance.copy_method, "copy-on-write clone");
            assert_eq!(provenance.source_sha256, source_sha);
            assert!(!vm_dir.join(".system.dsk.importing").exists());
            assert_eq!(disk_sha256(&managed).unwrap(), source_sha);

            // Imported VM-owned copy must be unlocked and writable, keeping unrelated flags.
            let managed_flags = bsd_flags(&managed);
            assert_eq!(managed_flags & libc::UF_IMMUTABLE, 0);
            assert_ne!(managed_flags & libc::UF_NODUMP, 0);
            assert_ne!(fs::metadata(&managed).unwrap().permissions().mode() & 0o200, 0);
            OpenOptions::new().read(true).write(true).open(&managed).unwrap();

            // Original user source must remain locked (UF_IMMUTABLE) and read-only (0o444).
            let source_flags_after = bsd_flags(&source);
            assert_ne!(source_flags_after & libc::UF_IMMUTABLE, 0);
            assert_ne!(source_flags_after & libc::UF_NODUMP, 0);
            assert_eq!(fs::metadata(&source).unwrap().permissions().mode() & 0o777, 0o444);
            assert_eq!(disk_sha256(&source).unwrap(), source_sha);

            // Error cleanup must also unlock before unlinking so a failed import cannot strand
            // a Finder-locked `.system.dsk.importing` clone in the VM directory.
            let stranded = vm_dir.join(".system.dsk.importing");
            assert_eq!(copy_or_clone(&source, &stranded, false).unwrap(), "copy-on-write clone");
            assert_ne!(bsd_flags(&stranded) & libc::UF_IMMUTABLE, 0);
            remove_staged_import_file(&stranded);
            assert!(!stranded.exists());
        });
    }

    #[test]
    fn native_newworld_import_refuses_bare_hfs_before_creating_a_bundle() {
        with_temp_dir(|dir| {
            let source = dir.join("bare.hfs");
            let mut bytes = vec![0u8; 24 * 512];
            bytes[0..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
            bytes[1024..1026].copy_from_slice(&0x4244u16.to_be_bytes());
            bytes[1024 + 0x24] = 4;
            bytes[1024 + 0x25..1024 + 0x29].copy_from_slice(b"Bare");
            fs::write(&source, bytes).unwrap();
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.target_disk_mode = "existing".to_string();
            req.target_disk_path = source.to_string_lossy().into_owned();
            req.storage_topology = NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string();
            req.confirmed_full_copy = true;
            let error = create_profile(&req).unwrap_err();
            assert!(error.contains("writable ATA/APM system disk"), "{}", error);
            assert!(list_profiles().is_empty());
        });
    }

    #[test]
    fn native_capacity_reserves_headroom_before_creation() {
        let required = NATIVE_SYSTEM_DISK_BYTES + NATIVE_SYSTEM_DISK_HEADROOM_BYTES;
        assert!(check_native_system_capacity(required, NATIVE_SYSTEM_DISK_BYTES).is_ok());
        let error = check_native_system_capacity(required - 1, NATIVE_SYSTEM_DISK_BYTES).unwrap_err();
        // Assert the message states THE size, not one particular size -- pinning "2.00 GiB"
        // made this fail on a change that only moved the number it is supposed to report.
        assert!(error.contains(&format!(
            "{:.2} GiB",
            NATIVE_SYSTEM_DISK_BYTES as f64 / (1024.0 * 1024.0 * 1024.0)
        )));
        assert!(error.contains("0.25 GiB"));
    }

    #[test]
    fn native_capacity_follows_the_chosen_size() {
        // Room for the default is not room for a larger choice: the check must use the size the
        // user picked, or an 8 GiB disk could be created on a host with 5 GiB free.
        let eight = native_system_disk_bytes_for(Some(8)).unwrap();
        let fits_default = NATIVE_SYSTEM_DISK_BYTES + NATIVE_SYSTEM_DISK_HEADROOM_BYTES;
        assert!(check_native_system_capacity(fits_default, NATIVE_SYSTEM_DISK_BYTES).is_ok());
        let error = check_native_system_capacity(fits_default, eight).unwrap_err();
        assert!(error.contains("8.00 GiB"), "{}", error);
        assert!(check_native_system_capacity(eight + NATIVE_SYSTEM_DISK_HEADROOM_BYTES, eight).is_ok());
    }

    #[test]
    fn system_disk_size_choices_are_validated() {
        assert_eq!(native_system_disk_bytes_for(None).unwrap(), NATIVE_SYSTEM_DISK_BYTES);
        assert!(NATIVE_SYSTEM_DISK_GIB_CHOICES.contains(&4), "the default must be offered");
        for &g in NATIVE_SYSTEM_DISK_GIB_CHOICES {
            assert_eq!(native_system_disk_bytes_for(Some(g)).unwrap(), g as u64 * GIB);
        }
        for bad in [0, 1, 3, 64, 128] {
            let error = native_system_disk_bytes_for(Some(bad)).unwrap_err();
            assert!(error.contains("not offered"), "{}", error);
        }
    }

    #[test]
    fn system_disk_size_arg_is_exact() {
        assert_eq!(native_system_disk_size_arg(2 * GIB), "2G");
        assert_eq!(native_system_disk_size_arg(32 * GIB), "32G");
        assert_eq!(native_system_disk_size_arg(3 * GIB / 2), "1536M");
    }

    #[test]
    fn backup_capacity_and_large_disk_confirmation_fail_before_copy() {
        let mut plan = BackupPlan {
            disk_name: "large.dsk".to_string(),
            logical_bytes: LARGE_BACKUP_BYTES,
            allocated_bytes: 1024,
            available_bytes: LARGE_BACKUP_BYTES + BACKUP_SAFETY_HEADROOM_BYTES,
            worst_case_additional_bytes: LARGE_BACKUP_BYTES,
            safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
            requires_large_confirmation: true,
            can_complete_safely: true,
            retention_count: BACKUP_RETENTION_COUNT,
        };
        assert!(validate_backup_plan(&plan, false)
            .unwrap_err()
            .contains("large logical disk"));
        assert!(validate_backup_plan(&plan, true).is_ok());
        plan.can_complete_safely = false;
        plan.available_bytes = 1;
        let error = validate_backup_plan(&plan, true).unwrap_err();
        assert!(error.contains("Free space before backing up"));
    }

    /// An unreadable vms.json must not be able to destroy the profiles it still contains.
    ///
    /// This reproduces a measured loss, not a hypothetical one: a truncated manifest decoded as an
    /// empty library, the app offered to create a Mac, and that create replaced three profile
    /// records with one. The bundles survived on disk with nothing referencing them.
    ///
    /// The repair step at the end is the control. Without it this test would also pass if the
    /// refusal were permanent, which would be its own bug.
    #[test]
    fn an_unreadable_manifest_refuses_writes_until_it_is_repaired() {
        with_temp_dir(|_root| {
            let mut first = sample_request();
            first.name = "Keep Me".to_string();
            create_profile(&first).expect("baseline create");
            let intact = fs::read_to_string(manifest_path()).unwrap();
            assert_eq!(load_manifest().len(), 1);

            // Truncate the way a partial write or a hand-edit does.
            fs::write(manifest_path(), &intact[..intact.len() / 2]).unwrap();
            let damaged = fs::read(manifest_path()).unwrap();

            assert!(
                load_manifest().is_empty(),
                "a damaged manifest still decodes to no profiles"
            );
            assert!(manifest_unreadable_reason()
                .expect("damage must be recorded, not silently defaulted")
                .contains("could not be read"),);

            let mut second = sample_request();
            second.name = "Should Not Land".to_string();
            let refusal = create_profile(&second).unwrap_err();
            assert!(
                refusal.contains("will not change the Mac library"),
                "expected a refusal naming the cause, got: {refusal}",
            );
            assert_eq!(
                fs::read(manifest_path()).unwrap(),
                damaged,
                "the damaged manifest was rewritten -- the profiles it holds are now unrecoverable",
            );

            // Repair, and prove the refusal lifts and the original profile is still there.
            fs::write(manifest_path(), &intact).unwrap();
            assert_eq!(load_manifest().len(), 1);
            assert!(manifest_unreadable_reason().is_none());
            create_profile(&second).expect("create must work again once the library is readable");
            let names: Vec<String> = load_manifest().into_iter().map(|vm| vm.name).collect();
            assert_eq!(names, vec!["Keep Me", "Should Not Land"]);
        });
    }

    #[test]
    fn native_manifest_failure_removes_uncommitted_bundle() {
        with_temp_dir(|root| {
            let sheep_cli =
                Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos922".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/path/to/Mac OS 9.2.2.iso".to_string();
            req.target_disk_mode = "create".to_string();
            req.storage_topology = NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string();

            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = true;
            // This test is about manifest-failure cleanup, not host capacity; the
            // fixture's default free space (test_fixture_free_space) keeps the real
            // runner disk out of it.
            let result = create_profile(&req);
            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = false;

            let err = result.unwrap_err();
            assert!(err.contains("injected manifest save failure"), "{err}");
            assert!(load_manifest().is_empty());
            assert_eq!(fs::read_dir(root).unwrap().count(), 0);
            std::env::remove_var("NS_SHEEP_CLI");
        });
    }

    #[test]
    fn managed_native_backup_records_roles_and_restores_bytes_transactionally() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            let original_disk = PathBuf::from(profile.system_disk.as_ref().unwrap());
            let mut file = fs::OpenOptions::new()
                .write(true)
                .open(&original_disk)
                .unwrap();
            file.write_all(b"STATE-A").unwrap();
            let backup = create_disk_backup(&profile.id, true).unwrap();
            assert_eq!(backup.vm_id, profile.id);
            assert_eq!(
                backup.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_INSTALLER)
            );
            assert!(!backups_dir(&profile.id)
                .join("read-only-installer.iso")
                .exists());

            file.seek(SeekFrom::Start(0)).unwrap();
            file.write_all(b"STATE-B").unwrap();
            drop(file);
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
                vm.hosted_opengl = true;
            })
            .unwrap();
            restore_disk_backup(&profile.id, &backup.id).unwrap();
            let restored = get_profile(&profile.id).unwrap();
            assert!(!restored.hosted_opengl);
            assert_eq!(
                restored.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_INSTALLER)
            );
            assert_ne!(
                restored.system_disk.as_deref(),
                Some(original_disk.to_str().unwrap())
            );
            let mut restored_file = fs::File::open(restored.system_disk.unwrap()).unwrap();
            let mut bytes = [0u8; 7];
            std::io::Read::read_exact(&mut restored_file, &mut bytes).unwrap();
            assert_eq!(&bytes, b"STATE-A");
            assert!(
                !original_disk.exists(),
                "old live disk is removed only after manifest commit"
            );
            assert!(
                list_disk_backups(&profile.id).unwrap().len() >= 2,
                "restore preserves a pre-restore rollback backup"
            );
        });
    }

    #[test]
    fn storage_transition_close_retains_unrelated_fork_copy() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::storage_transition_fork_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual storage transition fork control"]
    fn storage_transition_fork_worker() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            let owner = lock_storage(&profile.id).unwrap();
            let live = lock_storage(&profile.id).unwrap_err();
            assert!(live.contains("os error 11") || live.contains("os error 35"), "{live}");
            let child = crate::manifest_store::test_pause_fork_child();
            drop(owner);
            let retained = lock_storage(&profile.id).unwrap_err();
            assert!(retained.contains("os error 11") || retained.contains("os error 35"), "{retained}");
            let inventory = crate::nvram_ownership::PreparedPath::capture(&vm_dir_for(&profile.id)).unwrap();
            child.finish();
            let next = lock_storage(&profile.id).unwrap();
            assert!(inventory.unchanged(), "child release/reacquisition changed bundle inventory");
            println!("STORAGE-FORK: actual-live-owner={live}; after-parent-close={retained}; after-child-exit=acquired inventory-unchanged=true");
            drop(next);
        });
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn local_storage_backup_reacquires_while_unrelated_child_is_paused() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::local_storage_backup_fork_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual local backup and paused-child completion control"]
    fn local_storage_backup_fork_worker() {
        with_temp_dir(|root| {
            let profile = small_native_profile();
            let owner = lock_local_storage(&profile.id).unwrap();
            assert!(lock_storage(&profile.id).is_err());
            assert!(lock_local_storage(&profile.id).is_err());
            let paused = crate::manifest_store::test_child_paused_after_fork(root);
            owner.finish().unwrap();
            // Actual backup now completes and another operation reacquires the
            // same inode while the unrelated child is STILL before exec.
            let first = create_disk_backup(&profile.id, true).unwrap();
            let second = create_disk_backup(&profile.id, true).unwrap();
            assert_ne!(first.id, second.id);
            let owner = lock_local_storage(&profile.id).unwrap();
            let inventory = crate::nvram_ownership::PreparedPath::capture(&vm_dir_for(&profile.id)).unwrap();
            paused.finish();
            assert!(inventory.unchanged());
            owner.finish().unwrap();
            lock_storage(&profile.id).unwrap();
            println!("LOCAL-STORAGE-BACKUP: live-owner=busy paused-child=two-actual-backups-completed next-owner=acquired child-exit-inventory=unchanged");
        });
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn local_storage_admission_rechecks_markers_and_inode() {
        with_temp_dir(|root| {
            let profile = small_native_profile();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
            for marker in [root.join(".library-commit.pending"), vm_dir_for(&profile.id).join(POLICY_MARKER), vm_dir_for(&profile.id).join(crate::nvram_ownership::FULL_STATE_MARKER)] {
                fs::write(&marker, b"unsettled evidence").unwrap();
                let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
                assert!(lock_local_storage(&profile.id).is_err());
                assert!(lock_storage(&profile.id).is_err());
                assert!(inventory.unchanged());
                fs::remove_file(&marker).unwrap();
                let marker_copy = marker.clone();
                TEST_STORAGE_ACQUIRED.with(|hook| *hook.borrow_mut() = Some(Box::new(move || {
                    fs::write(&marker_copy, b"post-acquire evidence").unwrap();
                })));
                assert!(lock_local_storage(&profile.id).is_err());
                assert_eq!(fs::read(&marker).unwrap(), b"post-acquire evidence");
                fs::remove_file(&marker).unwrap();
                lock_local_storage(&profile.id).unwrap().finish().unwrap();
            }
            let bundle = vm_dir_for(&profile.id);
            let replaced = bundle.clone();
            TEST_STORAGE_ACQUIRED.with(|hook| *hook.borrow_mut() = Some(Box::new(move || {
                fs::rename(replaced.join(".storage.lock"), replaced.join("old-storage-lock")).unwrap();
                fs::write(replaced.join(".storage.lock"), b"replaced inode").unwrap();
            })));
            assert!(lock_local_storage(&profile.id).is_err());
            assert_eq!(fs::read(bundle.join(".storage.lock")).unwrap(), b"replaced inode");
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
        });
    }
    #[test]
    fn both_storage_lifetimes_refuse_foreign_media_and_restore_markers() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::both_storage_lifetimes_refuse_foreign_media_and_restore_markers_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn both_storage_lifetimes_refuse_foreign_media_and_restore_markers_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let profile = small_native_profile();
            let mut other = profile.clone();
            other.id = "other-storage.sheepvm".into();
            other.name = "Other storage".into();
            let bundle = vm_dir_for(&other.id);
            fs::create_dir(&bundle).unwrap();
            let disk = bundle.join("system.dsk");
            fs::write(&disk, b"other actual disk").unwrap();
            other.disk_paths = vec![disk.to_string_lossy().into_owned()];
            other.system_disk = Some(disk.to_string_lossy().into_owned());
            fs::write(bundle.join("prefs"), b"machine newworld\nextfs false\n").unwrap();
            save_test_manifest(&[profile.clone(), other.clone()]).unwrap();
            lock_storage(&profile.id).unwrap();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
            for prefs_only in [false, true] {
                if prefs_only {
                    fs::write(vm_dir_for(&profile.id).join("prefs"), format!("machine newworld\ndisk {}\n", disk.display())).unwrap();
                } else {
                    let mut borrowed = profile.clone();
                    borrowed.disk_paths = vec![disk.to_string_lossy().into_owned()];
                    borrowed.system_disk = Some(disk.to_string_lossy().into_owned());
                    save_test_manifest(&[borrowed, other.clone()]).unwrap();
                }
                let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
                assert!(lock_storage(&profile.id).is_err());
                assert!(lock_local_storage(&profile.id).is_err());
                assert!(create_disk_backup(&profile.id, true).is_err());
                assert!(restore_disk_backup(&profile.id, "must-refuse").is_err());
                assert!(inventory.unchanged());
                fs::write(vm_dir_for(&profile.id).join("prefs"), b"machine newworld\nnocdrom true\n").unwrap();
                save_test_manifest(&[profile.clone(), other.clone()]).unwrap();
            }
            // A foreign projection introduced AFTER local acquisition must also
            // refuse before the caller receives authority for backup/restore.
            for local in [false, true] {
                let id = profile.id.clone();
                let foreign = disk.clone();
                TEST_STORAGE_ACQUIRED.with(|hook| *hook.borrow_mut() = Some(Box::new(move || {
                    let mut changed = get_profile(&id).unwrap();
                    changed.system_disk = Some(foreign.to_string_lossy().into_owned());
                    let mut snapshot = load_manifest();
                    *snapshot.iter_mut().find(|p| p.id == id).unwrap() = changed;
                    save_manifest_checked(&snapshot).unwrap();
                })));
                if local { assert!(lock_local_storage(&profile.id).is_err()); }
                else { assert!(lock_storage(&profile.id).is_err()); }
                save_test_manifest(&[profile.clone(), other.clone()]).unwrap();
            }
            for dangling in [false, true] {
                let marker = vm_dir_for(&profile.id).join(crate::nvram_ownership::FULL_STATE_MARKER);
                if dangling { std::os::unix::fs::symlink("missing-journal", &marker).unwrap(); }
                else { fs::write(&marker, b"partial restore").unwrap(); }
                let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
                assert!(lock_storage(&profile.id).is_err());
                assert!(lock_local_storage(&profile.id).is_err());
                assert!(create_disk_backup(&profile.id, true).is_err());
                assert!(restore_disk_backup(&profile.id, "must-refuse").is_err());
                assert!(inventory.unchanged());
                fs::remove_file(marker).unwrap();
            }
            lock_storage(&profile.id).unwrap();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn local_storage_release_failure_reports_committed_backup_and_restore() {
        // Injected release failure deliberately skips LOCK_UN, including Drop's
        // fallback. Isolate this immediate-reacquire contract so unrelated parent
        // test Commands cannot retain its close-only OFD before their exec.
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::local_storage_release_failure_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual backup/restore release-failure assertions"]
    fn local_storage_release_failure_worker() {
        struct Reset;
        impl Drop for Reset { fn drop(&mut self) { crate::nvram_ownership::test_local_release_failure(false); } }
        with_temp_dir(|_| {
            let profile = small_native_profile();
            let first = create_disk_backup(&profile.id, true).unwrap();
            let old_disk = get_profile(&profile.id).unwrap().system_disk.unwrap();
            let _reset = Reset;
            crate::nvram_ownership::test_local_release_failure(true);
            let error = create_disk_backup(&profile.id, true).unwrap_err();
            assert!(error.contains("published changes remain committed") && error.contains("release failed"), "{error}");
            assert_eq!(list_disk_backups(&profile.id).unwrap().len(), 2);
            let error = restore_disk_backup(&profile.id, &first.id).unwrap_err();
            assert!(error.contains("published changes remain committed") && error.contains("release failed"), "{error}");
            let restored = get_profile(&profile.id).unwrap().system_disk.unwrap();
            assert_ne!(restored, old_disk);
            assert!(Path::new(&restored).is_file());
            assert!(!Path::new(&old_disk).exists());
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
            let error = create_disk_backup(&profile.id, false).unwrap_err();
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
            assert!(error.contains("release also failed"), "{error}");
            crate::nvram_ownership::test_local_release_failure(false);
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
        });
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn failed_local_release_retains_fork_copy_until_child_exec() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::failed_local_release_fork_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual backup release-failure and inherited-holder control"]
    fn failed_local_release_fork_worker() {
        use std::os::unix::fs::MetadataExt;
        // This inventory covers only our synthetic, symlink-free fixture; it
        // does not establish a production filesystem traversal contract.
        fn file_bytes(root: &Path) -> std::collections::BTreeMap<PathBuf, Vec<u8>> {
            let mut bytes = std::collections::BTreeMap::new();
            for entry in fs::read_dir(root).unwrap() {
                let path = entry.unwrap().path();
                assert!(!fs::symlink_metadata(&path).unwrap().file_type().is_symlink());
                if path.is_dir() { bytes.extend(file_bytes(&path)); }
                else { bytes.insert(path.clone(), fs::read(path).unwrap()); }
            }
            bytes
        }
        struct Reset;
        impl Drop for Reset {
            fn drop(&mut self) {
                crate::nvram_ownership::test_local_release_failure(false);
                *TEST_FORCE_CLONE_ERROR.lock().unwrap_or_else(|e| e.into_inner()) = false;
            }
        }
        with_temp_dir(|root| {
            let profile = small_native_profile();
            create_disk_backup(&profile.id, true).unwrap();
            let child = std::rc::Rc::new(std::cell::RefCell::new(None));
            let acquired_child = child.clone();
            // The one-shot hook runs after the REAL backup guard acquired its
            // lock. Pause only async-signal-safe child code, in this isolated
            // worker, to control precisely which OFD survives parent close.
            TEST_STORAGE_ACQUIRED.with(|hook| *hook.borrow_mut() = Some(Box::new(move || {
                *acquired_child.borrow_mut() = Some(crate::manifest_store::test_pause_fork_child());
            })));
            let _reset = Reset;
            crate::nvram_ownership::test_local_release_failure(true);
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
            let error = create_disk_backup(&profile.id, false).unwrap_err();
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
            assert_full_copy_confirmation_required(&error);
            assert!(error.contains("release also failed"), "{error}");
            crate::nvram_ownership::test_local_release_failure(false);
            let paused = child.borrow_mut().take().expect("actual acquire hook did not run");
            let lock = vm_dir_for(&profile.id).join(".storage.lock");
            let metadata = fs::metadata(&lock).unwrap();
            let inode = (metadata.dev(), metadata.ino());
            // Snapshot after staging cleanup: the two acquisition probes below
            // must change neither namespace metadata nor any fixture bytes.
            let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
            let bytes = file_bytes(root);
            let busy = lock_local_storage(&profile.id).unwrap_err();
            assert!(busy.contains("Another local storage operation")
                && busy.contains(&format!("os error {}", libc::EWOULDBLOCK)), "{busy}");
            assert!(inventory.unchanged());
            assert_eq!(file_bytes(root), bytes);
            // A failed release cannot promise immediate reacquisition while a
            // copied holder survives. This controlled mechanism does not name
            // the actual child, if any, in the historical parallel CI failure.
            paused.finish();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
            let after = fs::metadata(&lock).unwrap();
            assert_eq!((after.dev(), after.ino()), inode);
            assert!(inventory.unchanged());
            assert_eq!(file_bytes(root), bytes);
            println!("LOCAL-RELEASE-FAILURE: while-child-paused={busy:?} after-child-exec=acquired dev={} ino={} namespace-and-bytes-unchanged=true", inode.0, inode.1);
        });
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn managed_backup_retention_clone_fallback_and_cleanup_warning_are_visible() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
            let error = create_disk_backup(&profile.id, false).unwrap_err();
            assert_full_copy_confirmation_required(&error);
            assert!(list_disk_backups(&profile.id).unwrap().is_empty());

            let copied = create_disk_backup(&profile.id, true).unwrap();
            assert_eq!(copied.copy_method, "full copy");
            let first_id = copied.id;
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;

            for _ in 1..BACKUP_RETENTION_COUNT + 1 {
                create_disk_backup(&profile.id, true).unwrap();
            }
            let retained = list_disk_backups(&profile.id).unwrap();
            assert_eq!(retained.len(), BACKUP_RETENTION_COUNT);
            assert!(!retained.iter().any(|record| record.id == first_id));

            *TEST_PRUNE_ERROR.lock().unwrap() = true;
            let committed = create_disk_backup(&profile.id, true).unwrap();
            *TEST_PRUNE_ERROR.lock().unwrap() = false;
            assert_eq!(
                committed.cleanup_warning.as_deref(),
                Some("injected backup cleanup failure")
            );
            assert!(backups_dir(&profile.id)
                .join(&committed.id)
                .join("backup.json")
                .is_file());
        });
    }

    #[test]
    fn restore_manifest_failure_keeps_prior_disk_and_role_active() {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            let disk = profile.system_disk.clone().unwrap();
            let backup = create_disk_backup(&profile.id, true).unwrap();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
            let error = restore_disk_backup(&profile.id, &backup.id).unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
            assert!(error.contains("prior disk and manifest remain active"));
            let after = get_profile(&profile.id).unwrap();
            assert_eq!(after.system_disk.as_deref(), Some(disk.as_str()));
            assert_eq!(
                after.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_INSTALLED)
            );
            assert!(Path::new(&disk).exists());
        });
    }

    #[test]
    #[ignore = "private Mac OS ISO integration; run with `pnpm test:private-storage`"]
    fn private_media_graft_creates_one_combined_ata_disk() {
        // #446/#457: real end-to-end exercise of the sheep media graft subprocess call,
        // not just argv construction. It used to auto-run only when Ken's private ISO happened
        // to exist, which made the supposedly assets-free suite take a minute here and test less
        // on a clean clone. An ignored, explicitly named variation makes both outcomes honest.
        let source_iso = "/Users/Shared/macemu/macos-922-uni.iso";
        if !Path::new(source_iso).is_file() {
            eprintln!("skipping: {} not present in this environment", source_iso);
            return;
        }
        let sheep_cli = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
        if !sheep_cli.is_file() {
            eprintln!("skipping: sheep CLI not found at {:?}", sheep_cli);
            return;
        }

        with_temp_dir(|_| {
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos921".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = source_iso.to_string();
            req.target_disk_mode = "create".to_string();
            req.target_disk_size_gb = 0.25; // 256 MB, keep the test fast
            req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();

            let profile = create_profile(&req).unwrap();
            std::env::remove_var("NS_SHEEP_CLI");

            assert_eq!(profile.disk_paths.len(), 1);
            let combined = Path::new(&profile.disk_paths[0]);
            assert!(combined.is_file(), "combined disk was not written");
            assert_eq!(profile.installer_partition, Some(6));
            assert!(profile.installed_partition.is_some());
            assert_eq!(profile.active_boot_partition, profile.installer_partition);
            assert_eq!(
                profile.storage_topology.as_deref(),
                Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1)
            );
        });
    }

    #[test]
    #[ignore = "private Mac OS ISO integration; run with `pnpm test:private-storage`"]
    fn private_media_mark_installed_physically_reorders_partition_map() {
        // #461: end-to-end exercise of the swap-order fix -- reuses the same real-asset
        // graft flow as the test above, then confirms mark_vm_installed physically moves
        // the target's Apple_HFS record to the slot the ROM's cold-boot GetStartupDevice
        // logic actually reads (the first Apple_HFS entry), not just a metadata flip.
        let source_iso = "/Users/Shared/macemu/macos-922-uni.iso";
        if !Path::new(source_iso).is_file() {
            eprintln!("skipping: {} not present in this environment", source_iso);
            return;
        }
        let sheep_cli = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/sheep");
        if !sheep_cli.is_file() {
            eprintln!("skipping: sheep CLI not found at {:?}", sheep_cli);
            return;
        }
        let apm_tool =
            Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/apm-tool");
        if !apm_tool.is_file() {
            eprintln!("skipping: apm-tool not found at {:?}", apm_tool);
            return;
        }

        with_temp_dir(|_| {
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos921".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = source_iso.to_string();
            req.target_disk_mode = "create".to_string();
            req.target_disk_size_gb = 0.25;
            req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();

            let profile = create_profile(&req).unwrap();
            let installer_idx = profile.installer_partition.unwrap();
            let installed_idx = profile.installed_partition.unwrap();
            assert_ne!(installer_idx, installed_idx);

            let manifest_id = profile.id.clone();
            let disk_path = profile.disk_paths[0].clone();

            // A commit failure after the physical swap must fail closed: the swap is undone and
            // the old manifest remains authoritative. This is the transaction boundary behind
            // the user-facing "backup, then switch" claim.
            let read_apm_head = |path: &str| {
                use std::io::Read;
                let mut bytes = vec![0; 64 * 512];
                fs::File::open(path)
                    .unwrap()
                    .read_exact(&mut bytes)
                    .unwrap();
                bytes
            };
            let head_before_failed_commit = read_apm_head(&disk_path);
            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = true;
            let commit_error = mark_vm_installed(&manifest_id).unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = false;
            assert!(commit_error.contains("disk order was restored"));
            assert_eq!(read_apm_head(&disk_path), head_before_failed_commit);
            let after_failed_commit = get_profile(&manifest_id).unwrap();
            assert_eq!(after_failed_commit.installer_partition, Some(installer_idx));
            assert_eq!(after_failed_commit.installed_partition, Some(installed_idx));
            assert_eq!(
                after_failed_commit.active_boot_partition,
                Some(installer_idx)
            );

            let updated = mark_vm_installed(&manifest_id).unwrap();
            std::env::remove_var("NS_SHEEP_CLI");

            // fields traded places: the target's record now lives where the installer's did.
            assert_eq!(updated.installer_partition, Some(installed_idx));
            assert_eq!(updated.installed_partition, Some(installer_idx));
            assert_eq!(updated.active_boot_partition, Some(installer_idx));

            // confirm on-disk reality via apm-tool info, not just in-memory metadata.
            let output = std::process::Command::new(&apm_tool)
                .args(["info", &updated.disk_paths[0]])
                .output()
                .unwrap();
            let info = String::from_utf8_lossy(&output.stdout);
            let installer_line = info
                .lines()
                .find(|l| l.trim_start().starts_with(&format!("{}", installer_idx)))
                .expect("installer slot line present");
            assert!(
                installer_line.contains("writable"),
                "the target (now writable) should occupy the former installer slot: {}",
                installer_line
            );

            // idempotent: calling again is a no-op, does not re-swap.
            let again = mark_vm_installed(&manifest_id).unwrap();
            assert_eq!(again.installer_partition, updated.installer_partition);
            assert_eq!(again.installed_partition, updated.installed_partition);
            assert_eq!(again.active_boot_partition, updated.active_boot_partition);
        });
    }

    #[test]
    fn newworld_normalization_restores_invariants_and_preserves_supported_preferences() {
        let mut pf = crate::prefs::PrefsFile::parse(
            "rom /wrong.rom\nmachine oldworld\nbootdriver 0\n\
             displaycolordepth 8\nnogui false\nnocdrom true\n\
             ramsize 512M\nscreen win/1024/768\nnosound false\nnoclipboard true\nidlewait false\n\
             vncserver false\nmousegrabscale 225\nfastappletalk false\ndynamic_resize false\n\
             video_mode_list full\ndisk /tmp/writable.dsk\n\
             cdrom /tmp/install.iso\n",
        );

        normalize_newworld_prefs(&mut pf);

        for (key, expected) in NEWWORLD_PROFILE_OWNED_PREFS {
            assert_eq!(pf.get(key), Some(*expected), "profile-owned {key}");
        }
        for (key, expected) in [
            ("ramsize", "512M"),
            ("screen", "win/1024/768"),
            ("nosound", "false"),
            ("noclipboard", "true"),
            ("idlewait", "false"),
            ("vncserver", "false"),
            ("mousegrabscale", "225"),
            ("fastappletalk", "false"),
            ("dynamic_resize", "false"),
            ("video_mode_list", "full"),
        ] {
            assert_eq!(pf.get(key), Some(expected), "supported preference {key}");
        }
        assert!(pf.get_all("disk").is_empty());
        assert!(pf.get_all("cdrom").is_empty());
    }

    #[test]
    fn newworld_normalization_cleans_stale_machine_form_factor() {
        let mut pf = crate::prefs::PrefsFile::parse(
            "machine newworld\nmachine_form_factor laptop\ndisk /tmp/a.dsk\n",
        );
        normalize_newworld_prefs(&mut pf);
        assert!(pf.get_all("disk").is_empty());
        assert!(pf.get_all("machine_form_factor").is_empty());
    }

    #[test]
    fn newworld_normalization_seeds_defaults_without_changing_appletalk_policy() {
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\n");
        normalize_newworld_prefs(&mut pf);

        for (key, expected) in NEWWORLD_USER_PREF_DEFAULTS {
            assert_eq!(pf.get(key), Some(*expected), "default {key}");
        }
        assert_eq!(pf.get("fastappletalk"), None);
        assert_eq!(pf.get("dynamic_resize"), None);
        assert_eq!(pf.get("video_mode_list"), None);
    }

    #[test]
    fn newworld_normalization_leaves_sheepssl_on_automatic_and_keeps_explicit_choices() {
        // #3757: an existing Mac with no `sheepssl` line stays on Automatic (no key), so a
        // later default change reaches it; nothing is backfilled.
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nnoclipboard true\n");
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get("sheepssl"), None);
        assert_eq!(pf.get("noclipboard"), Some("true"));
        // Explicit app choices survive normalization and a save/parse round trip, including on
        // a Mac whose networking is no longer Internet (NAT), with the adapter untouched.
        for choice in ["on", "off"] {
            for ether in ["slirp", "vde", ""] {
                let mut pf = crate::prefs::PrefsFile::parse(&format!(
                    "machine newworld\nether {ether}\nethernet_adapter host-call\nsheepssl {choice}\n"
                ));
                normalize_newworld_prefs(&mut pf);
                let pf = crate::prefs::PrefsFile::parse(&pf.serialize());
                assert_eq!(pf.get_all("sheepssl"), vec![choice], "ether {ether:?}");
                assert_eq!(pf.get("ethernet_adapter"), Some("host-call"), "ether {ether:?}");
            }
        }
    }

    #[test]
    fn sheepssl_simplify_stores_three_choices_and_is_never_backfilled() {
        // #47: Automatic is no key, so the engine's product default (on) reaches every Mac that
        // never chose; normalization neither adds nor rewrites it.
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nether slirp\n");
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get(SHEEPSSL_SIMPLIFY_PREF), None);
        for (value, stored) in [("on", Some("on")), ("off", Some("off")), ("auto", None)] {
            let mut pf = crate::prefs::PrefsFile::parse(
                "machine newworld\nsheepssl_simplify on\nsheepssl_simplify off\nsheepssl on\n",
            );
            apply_sheepssl_simplify_choice(&mut pf, value);
            normalize_newworld_prefs(&mut pf);
            let pf = crate::prefs::PrefsFile::parse(&pf.serialize());
            assert_eq!(pf.get_all(SHEEPSSL_SIMPLIFY_PREF), stored.into_iter().collect::<Vec<_>>(), "{value}");
            assert_eq!(pf.get_all(SHEEPSSL_PREF), vec!["on"], "the SheepSSL choice is separate");
        }
        for bad in ["", "true", "false", "yes", "Auto", "simplified"] {
            assert!(parse_sheepssl_simplify_choice(bad).unwrap_err().contains("Simplify modern web pages"), "{bad:?}");
            let mut pf = crate::prefs::PrefsFile::parse("sheepssl_simplify off\n");
            apply_sheepssl_simplify_choice(&mut pf, bad);
            assert_eq!(pf.get_all(SHEEPSSL_SIMPLIFY_PREF), vec!["off"], "{bad:?} must not clear a choice");
        }
    }

    #[test]
    fn branch_era_sheepssl_booleans_migrate_to_automatic_or_on() {
        // The pre-#3757 build backfilled `sheepssl false` everywhere: never touched.
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nsheepssl false\n");
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get("sheepssl"), None);
        // Its control wrote `true` only for a user's explicit On.
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nsheepssl true\n");
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get_all("sheepssl"), vec!["on"]);
        // Bound: anything but one exact boolean line is left alone.
        for text in ["sheepssl auto\n", "sheepssl yes\n", "sheepssl false\nsheepssl true\n"] {
            let mut pf = crate::prefs::PrefsFile::parse(text);
            let before = pf.serialize();
            migrate_branch_era_sheepssl(&mut pf);
            assert_eq!(pf.serialize(), before, "{text:?}");
        }
    }

    #[test]
    fn create_request_can_pin_sheepssl_for_e2e_lanes() {
        with_temp_dir(|_| {
            for (choice, expected) in [(Some("off"), Some("off")), (Some("on"), Some("on")), (Some("auto"), None), (None, None)] {
                let mut req = sample_request();
                req.name = format!("SheepSSL {choice:?}");
                req.sheepssl = choice.map(str::to_string);
                let profile = create_profile(&req).unwrap();
                let content = fs::read_to_string(vm_library_dir().join(&profile.id).join("prefs")).unwrap();
                let pf = crate::prefs::PrefsFile::parse(&content);
                assert_eq!(pf.get("sheepssl"), expected, "{choice:?}");
                assert!(pf.get_all("sheepssl").len() <= 1);
            }
            let mut req = sample_request();
            req.name = "SheepSSL bad".into();
            req.sheepssl = Some("false".into());
            assert!(create_profile(&req).unwrap_err().contains("'auto', 'on' or 'off'"));
        });
    }

    #[test]
    fn newworld_normalization_defaults_networking_but_keeps_an_explicit_choice() {
        // #2670 B4: an existing 9.2.2 Mac with no `ether` line is given NAT networking.
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\n");
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get("ether"), Some("slirp"));

        // Settings "None" is an explicit empty value and must survive normalization,
        // including a save/parse round trip.
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\n");
        pf.set("ether", "");
        let mut pf = crate::prefs::PrefsFile::parse(&pf.serialize());
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get("ether"), Some(""));

        for vde in ["vde", "vde:/tmp/switch"] {
            let mut pf = crate::prefs::PrefsFile::parse(&format!("machine newworld\nether {vde}\n"));
            normalize_newworld_prefs(&mut pf);
            assert_eq!(pf.get("ether"), Some(vde));
        }
    }

    #[test]
    fn enforce_newworld_prefs_file_backfills_extfs_false_and_preserves_explicit_dir() {
        with_temp_dir(|_| {
            // `small_native_profile()` creates a NewWorld prefs file without an `extfs` line.
            let profile = small_native_profile();
            let prefs_path = vm_dir_for(&profile.id).join("prefs");
            assert_eq!(crate::prefs::load_prefs(&prefs_path).unwrap().get("extfs"), None);

            enforce_newworld_prefs_file(&profile.id).unwrap();
            assert_eq!(
                crate::prefs::load_prefs(&prefs_path).unwrap().get("extfs"),
                Some("false")
            );

            // An explicit user `extfs <dir>` entry must survive enforcement untouched.
            let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
            pf.set("extfs", "/Users/example/Shared Folder");
            crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

            enforce_newworld_prefs_file(&profile.id).unwrap();
            assert_eq!(
                crate::prefs::load_prefs(&prefs_path).unwrap().get("extfs"),
                Some("/Users/example/Shared Folder")
            );
        });
    }

    #[test]
    fn test_newworld_rejects_blank_disk_mode() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            let err = create_profile(&req).unwrap_err();
            assert!(err.contains("existing bootable"));
        });
    }

    #[test]
    fn test_newworld_prefs_sync_preserves_media_source() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/path/to/source.hfs".to_string();
            let profile = create_profile(&req).unwrap();

            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
            pf.set("ramsize", "512M");
            crate::prefs::save_prefs(&prefs_path, &pf).unwrap();
            sync_profile_from_prefs(&profile.id).unwrap();

            let updated = get_profile(&profile.id).unwrap();
            assert_eq!(updated.disk_paths, vec!["/path/to/source.hfs"]);
            assert_eq!(updated.ram_mb, 512);
        });
    }

    #[test]
    fn test_newworld_source_replacement_refuses_persistent_install_disk() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/path/to/source.hfs".to_string();
            let profile = create_profile(&req).unwrap();

            // Plain protected source media remains replaceable.
            set_newworld_media_source(&profile.id, "/path/to/replacement.iso".to_string()).unwrap();
            assert_eq!(
                get_profile(&profile.id).unwrap().disk_paths,
                vec!["/path/to/replacement.iso"]
            );

            // Any install-partition state changes the storage role: disk_paths[0] is now a
            // durable VM disk, and replacing just that path would orphan it while retaining
            // metadata for the old partition map.
            update_metadata(&profile.id, |vm| {
                vm.installer_partition = Some(6);
                vm.installed_partition = Some(7);
                vm.active_boot_partition = Some(6);
            })
            .unwrap();
            let before = get_profile(&profile.id).unwrap();
            let err = set_newworld_media_source(&profile.id, "/path/to/wrong-disk.iso".to_string())
                .unwrap_err();
            assert!(err.contains("owns a writable install disk"));

            let after = get_profile(&profile.id).unwrap();
            assert_eq!(after.disk_paths, before.disk_paths);
            assert_eq!(after.installer_partition, before.installer_partition);
            assert_eq!(after.installed_partition, before.installed_partition);
            assert_eq!(after.active_boot_partition, before.active_boot_partition);
        });
    }

    #[test]
    fn test_create_disk_image() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            assert_eq!(profile.disk_paths.len(), 1);
            let disk = Path::new(&profile.disk_paths[0]);
            assert!(disk.exists(), "disk image must be created");
            let meta = fs::metadata(disk).unwrap();
            assert_eq!(meta.len(), 2 * 1024 * 1024 * 1024, "disk should be 2 GB");
        });
    }

    #[test]
    fn test_create_delete_roundtrip() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let id = profile.id.clone();

            assert_eq!(list_profiles().len(), 1);
            assert!(get_profile(&id).is_ok());

            delete_profile(&id).unwrap();
            assert_eq!(list_profiles().len(), 0);
            assert!(get_profile(&id).is_err());
            assert!(
                !vm_library_dir().join(&id).exists(),
                "VM dir should be removed"
            );
        });
    }

    #[test]
    fn test_delete_manifest_failure_preserves_profile_and_bundle() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::test_delete_manifest_failure_preserves_profile_and_bundle_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn test_delete_manifest_failure_preserves_profile_and_bundle_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let id = profile.id.clone();
            let vm_dir = vm_library_dir().join(&id);
            let marker = vm_dir.join("delete-ordering-marker");
            fs::write(&marker, b"must survive rollback").unwrap();
            let manifest_before = fs::read(manifest_path()).unwrap();

            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = true;
            let error = delete_profile(&id).unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = false;

            assert!(error.contains("Mac bundle was restored"));
            assert!(
                vm_dir.exists(),
                "failed deletion must preserve the VM bundle"
            );
            assert_eq!(fs::read(&marker).unwrap(), b"must survive rollback");
            assert_eq!(fs::read(manifest_path()).unwrap(), manifest_before);
            assert!(
                get_profile(&id).is_ok(),
                "failed deletion must preserve the profile"
            );

            delete_profile(&id).unwrap();
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn test_rename_profile() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            rename_profile(&profile.id, "Renamed Mac").unwrap();
            let updated = get_profile(&profile.id).unwrap();
            assert_eq!(updated.name, "Renamed Mac");

            sync_profile_display_title(&updated).unwrap();
            let prefs = crate::prefs::load_prefs(&vm_library_dir().join(&updated.id).join("prefs"))
                .unwrap();
            assert_eq!(prefs.get("title"), Some("Renamed Mac"));

            delete_profile(&profile.id).unwrap();
        });
    }

    #[test]
    fn display_title_is_safe_for_the_line_oriented_prefs_file() {
        assert_eq!(display_title("  Mac OS 9\nStudio  "), "Mac OS 9 Studio");
        assert_eq!(display_title("Studio\0Mac\u{7}"), "Studio Mac");
        assert_eq!(display_title("\t\n"), "Classic Mac");
    }

    #[test]
    fn existing_profile_title_is_synced_before_launch() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let mut prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
            prefs.set("title", "SheepShaver");
            crate::prefs::save_prefs(&prefs_path, &prefs).unwrap();

            sync_profile_display_title(&profile).unwrap();

            let prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
            assert_eq!(prefs.get("title"), Some("Test Mac"));
        });
    }


    fn fake_running_vm(child: std::process::Child, lease: StorageLock) -> crate::RunningVm {
        crate::RunningVm { child, _companion: None, unclassic_disk_attached: false, guest_services:None, startup_sound:None, console_transport: ConsoleTransport::Sdl3, launched_at_ms:0,
            run_id: std::sync::Arc::new(std::sync::atomic::AtomicU64::new(1)),
            rpc:None, rpc_borrowed:false, managed_by_sheep:false, rom_selection:None,
            _storage_lock:lease, env_vars:None, resolved_machine_type:None,
            guest_vm_runtime_status:std::sync::Arc::new(Mutex::new(crate::GuestVmRuntimeStatus::default())),
            launch_queue:std::sync::Arc::new(Mutex::new(crate::LaunchQueueState::default())),
            shutdown_watch:std::sync::Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
            thumbnail_stop: crate::ThumbnailStopSignal::new(),
            reader_thread:None, event_thread:None, thumbnail_thread:None,
            printer_watcher:None,
            pending_restore_swap_guard: None }
    }
    #[test]
    fn failed_child_inspection_retains_running_entry_and_exclusive_lease() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::failed_child_inspection_retains_running_entry_and_exclusive_lease_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn failed_child_inspection_retains_running_entry_and_exclusive_lease_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let profile=create_profile(&sample_request()).unwrap();
            let child=std::process::Command::new("/bin/sh").args(["-c","exit 0"]).spawn().unwrap();
            let pid=child.id();let mut status=0;
            // Simulate an external reaper: Rust Child cannot authenticate exit
            // through its own wait anymore, so try_wait reports ECHILD.
            assert_eq!(unsafe { libc::waitpid(pid as i32,&mut status,0) },pid as i32);
            let mut running=std::collections::HashMap::new();
            running.insert(profile.id.clone(),fake_running_vm(child,lock_storage(&profile.id).unwrap()));
            let inspector=std::sync::Arc::new(Mutex::new(std::collections::HashMap::new()));
            let events=crate::refresh_running_vms(&mut running,&inspector);
            assert!(events.is_empty());assert!(running.contains_key(&profile.id));
            assert!(lock_storage(&profile.id).is_err());
            drop(running); // Test has its independent exact waitpid proof above.
            assert!(lock_storage(&profile.id).is_ok());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn nvram_owned_bundle_refuses_copy_and_disk_only_restore_before_mutation() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::nvram_owned_bundle_refuses_copy_and_disk_only_restore_before_mutation_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn nvram_owned_bundle_refuses_copy_and_disk_only_restore_before_mutation_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let bundle = vm_dir_for(&profile.id);
            let state = bundle.join(crate::nvram_ownership::STATE_DIR);
            fs::create_dir(&state).unwrap();
            fs::write(state.join("state.v1"), b"existing Store bytes").unwrap();
            assert!(duplicate_profile(&profile.id, "Forbidden Copy").unwrap_err().contains("NVRAM-owned"));
            assert!(restore_disk_backup(&profile.id, "missing-backup").unwrap_err().contains("NVRAM-owned"));
            let inspector = std::sync::Arc::new(Mutex::new(std::collections::HashMap::new()));
            let next_run_id = std::sync::Arc::new(std::sync::atomic::AtomicU64::new(1));
            let launch_error = crate::spawn_vm(&profile.id, None, &inspector,
                &std::collections::HashMap::new(), None, &next_run_id).err().unwrap();
            assert!(launch_error.contains("NVRAM-owned"));
            assert_eq!(list_profiles().len(), 1);
            assert_eq!(fs::read(state.join("state.v1")).unwrap(), b"existing Store bytes");
            rename_profile(&profile.id, "Renamed").unwrap();
            assert_eq!(fs::read(state.join("state.v1")).unwrap(), b"existing Store bytes");
            assert!(!state.join("identity.json").exists(), "rename must not infer new-device authority");
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn test_duplicate_profile() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::test_duplicate_profile_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn test_duplicate_profile_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let original = create_profile(&sample_request()).unwrap();
            assert!(
                !original.ati_graphics,
                "new Macs retain the compatible default"
            );
            update_metadata(&original.id, |profile| profile.ati_graphics = true).unwrap();
            let original_dir = vm_library_dir().join(&original.id);
            let logs_dir = original_dir.join("logs");
            fs::create_dir_all(&logs_dir).unwrap();
            let prior_log = logs_dir.join("prior.log");
            fs::write(&prior_log, "prior run").unwrap();
            let external_log = root.join("external-log-preserved");
            fs::write(&external_log, b"outside bundle; never cleanup authority").unwrap();
            #[cfg(unix)]
            std::os::unix::fs::symlink(&external_log, original_dir.join("last_run.log")).unwrap();
            #[cfg(not(unix))]
            fs::write(original_dir.join("last_run.log"), "prior run").unwrap();
            fs::write(original_dir.join("rpc_socket"), "/tmp/stale.sock").unwrap();
            fs::write(original_dir.join(".storage.lock"), "").unwrap();
            let uc_dir = original_dir.join("unclassic");
            fs::create_dir_all(&uc_dir).unwrap();
            fs::write(uc_dir.join("uc-supervisor.log"), "stale").unwrap();
            #[cfg(unix)]
            {
                use std::os::unix::ffi::OsStrExt;
                let fifo = std::ffi::CString::new(uc_dir.join("uc3").as_os_str().as_bytes()).unwrap();
                assert_eq!(unsafe { libc::mkfifo(fifo.as_ptr(), 0o600) }, 0);
            }
            fs::write(original_dir.join("unclassic-apps.dsk"), "apps-disk").unwrap();

            let copy = duplicate_profile(&original.id, "Copy of Test").unwrap();

            assert_ne!(original.id, copy.id);
            assert!(copy.id.ends_with(".sheepvm"));
            assert_eq!(copy.name, "Copy of Test");
            assert!(
                copy.ati_graphics,
                "duplication preserves explicit hardware intent"
            );
            let prefs =
                crate::prefs::load_prefs(&vm_library_dir().join(&copy.id).join("prefs")).unwrap();
            assert_eq!(prefs.get("title"), Some("Copy of Test"));
            assert_eq!(list_profiles().len(), 2);

            for disk in &copy.disk_paths {
                assert!(
                    disk.contains(&copy.id),
                    "disk path should reference the new VM dir"
                );
                assert!(
                    !disk.contains(&original.id),
                    "disk path must not reference the original"
                );
            }

            let copy_prefs_path = vm_library_dir().join(&copy.id).join("prefs");
            assert!(copy_prefs_path.exists());
            let copy_dir = vm_library_dir().join(&copy.id);
            assert!(fs::symlink_metadata(copy_dir.join("last_run.log")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("logs")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("rpc_socket")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join(".storage.lock")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("unclassic")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("unclassic-apps.dsk")).is_err());
            let copy_prefs = crate::prefs::load_prefs(&copy_prefs_path).unwrap();
            assert_eq!(copy_prefs.get("vncserver"), None);
            assert_eq!(copy_prefs.get("vncport"), None);

            delete_profile(&original.id).unwrap();
            delete_profile(&copy.id).unwrap();
            assert_eq!(fs::read(&external_log).unwrap(), b"outside bundle; never cleanup authority");
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn new_profiles_receive_the_original_default_chime_without_retrofitting_old_manifests() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            assert_eq!(
                profile.startup_sound.as_deref(),
                Some(DEFAULT_STARTUP_SOUND_FILE_NAME)
            );
            assert_eq!(
                profile.startup_sound_name.as_deref(),
                Some(DEFAULT_STARTUP_SOUND_DISPLAY_NAME)
            );
            let installed = startup_sound_path(&profile).expect("new Mac owns the default chime");
            assert_eq!(fs::read(installed).unwrap(), DEFAULT_STARTUP_SOUND_BYTES);
            assert_eq!(
                format!("{:x}", Sha256::digest(DEFAULT_STARTUP_SOUND_BYTES)),
                "f5742cfa6db90a3623fe8c1c57d5f3b84ac224cd765421f10e17d5d3283e504c",
                "the reviewed WAV and its deterministic generator must change together"
            );

            // Absence remains meaningful migration state. Deserializing an older manifest must
            // stay silent; treating a missing key as "built in" would surprise every existing VM
            // on its first launch after an upgrade.
            let mut old_manifest = serde_json::to_value(&profile).unwrap();
            old_manifest
                .as_object_mut()
                .unwrap()
                .remove("startup_sound");
            old_manifest
                .as_object_mut()
                .unwrap()
                .remove("startup_sound_name");
            let migrated: VmProfile = serde_json::from_value(old_manifest).unwrap();
            assert!(migrated.startup_sound.is_none());
            assert!(migrated.startup_sound_name.is_none());
        });
    }

    #[test]
    fn startup_sound_is_validated_owned_and_copied_with_the_vm() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::startup_sound_is_validated_owned_and_copied_with_the_vm_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn startup_sound_is_validated_owned_and_copied_with_the_vm_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let profile = create_profile(&sample_request()).unwrap();
            let source = root.join("My Chime.wav");
            fs::write(&source, minimal_wav()).unwrap();

            let configured = set_startup_sound(&profile.id, source.to_str()).unwrap();
            assert_eq!(
                configured.startup_sound_name.as_deref(),
                Some("My Chime.wav")
            );
            let managed = startup_sound_path(&configured).expect("managed recording must exist");
            assert!(managed.starts_with(vm_dir_for(&profile.id)));
            assert_eq!(fs::read(&managed).unwrap(), fs::read(&source).unwrap());

            // The selected source is not a lifetime dependency after import.
            fs::remove_file(&source).unwrap();
            assert!(startup_sound_path(&get_profile(&profile.id).unwrap()).is_some());

            let copy = duplicate_profile(&profile.id, "Chiming Copy").unwrap();
            let copied_sound =
                startup_sound_path(&copy).expect("duplicate keeps its own recording");
            assert!(copied_sound.starts_with(vm_dir_for(&copy.id)));
            assert_eq!(fs::read(copied_sound).unwrap(), fs::read(&managed).unwrap());

            let cleared = set_startup_sound(&profile.id, None).unwrap();
            assert!(cleared.startup_sound.is_none());
            assert!(!managed.exists(), "clear removes only the VM-owned copy");

            let restored = use_default_startup_sound(&profile.id).unwrap();
            assert_eq!(
                restored.startup_sound_name.as_deref(),
                Some(DEFAULT_STARTUP_SOUND_DISPLAY_NAME)
            );
            assert_eq!(
                fs::read(startup_sound_path(&restored).unwrap()).unwrap(),
                DEFAULT_STARTUP_SOUND_BYTES,
                "the explicit default choice restores the embedded bytes"
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn startup_sound_checks_file_contents_not_just_the_extension() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::startup_sound_checks_file_contents_not_just_the_extension_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn startup_sound_checks_file_contents_not_just_the_extension_isolated_worker() {
        (|| {
        with_temp_dir(|root| {
            let profile = create_profile(&sample_request()).unwrap();
            let disguised = root.join("not-a-sound.wav");
            fs::write(&disguised, b"this is not RIFF/WAVE").unwrap();
            assert!(set_startup_sound(&profile.id, disguised.to_str())
                .unwrap_err()
                .contains("file contents did not match"));

            let aiff = root.join("valid.aif");
            fs::write(&aiff, minimal_aiff()).unwrap();
            assert!(set_startup_sound(&profile.id, aiff.to_str()).is_ok());
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn test_sync_profile_from_prefs() {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();

            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
            pf.set("ramsize", "512M");
            pf.set("screen", "win/800/600");
            crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

            sync_profile_from_prefs(&profile.id).unwrap();
            let updated = get_profile(&profile.id).unwrap();
            assert_eq!(updated.ram_mb, 512);
            assert_eq!(updated.screen, "win/800/600");

            delete_profile(&profile.id).unwrap();
        });
    }

    #[test]
    fn test_duplicate_warns_on_external_disks() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::test_duplicate_warns_on_external_disks_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn test_duplicate_warns_on_external_disks_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/Users/Shared/macemu/external.dsk".to_string();

            let original = create_profile(&req).unwrap();
            let copy = duplicate_profile(&original.id, "Copy").unwrap();

            assert!(
                copy.shared_disk_warning.is_some(),
                "should warn about shared external disk"
            );
            assert!(copy
                .shared_disk_warning
                .as_ref()
                .unwrap()
                .contains("external.dsk"));

            delete_profile(&original.id).unwrap();
            delete_profile(&copy.id).unwrap();
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn test_import_newworld_cd_becomes_single_managed_media_source() {
        with_temp_dir(|dir| {
            let imported = dir.join("imported_prefs");
            fs::write(
                &imported,
                "rom /legacy/newworld.rom\nmachine newworld\ncdrom /media/install.iso\nbootdriver -62\n",
            )
            .unwrap();

            let profile = import_from_prefs_file(imported.to_str().unwrap(), "Imported").unwrap();
            assert_eq!(profile.machine_target, "newworld");
            assert!(profile.ati_graphics);
            assert_eq!(profile.rom_override.as_deref(), Some("/legacy/newworld.rom"));
            assert_eq!(profile.disk_paths, vec!["/media/install.iso"]);
            assert!(profile.cd_path.is_empty());

            let pf = crate::prefs::load_prefs(&vm_library_dir().join(&profile.id).join("prefs"))
                .unwrap();
            assert_eq!(pf.get("rom"), Some("@asset:rom-newworld@"));
            assert!(pf.get_all("disk").is_empty());
            assert!(pf.get_all("cdrom").is_empty());
            assert_eq!(pf.get("dynamic_resize"), Some("false"));
            assert_eq!(pf.get("video_mode_list"), None);
        });
    }

    #[test]
    fn historical_media_rom_has_unrecorded_partition_provenance() {
        let historical = serde_json::json!({
            "path": "/cache/rom", "family": "v02.28", "asset": "rom-newworld-922",
            "sha256": "synthetic", "md5": "synthetic", "source_path": "/source/disk",
            "source_size": 4096, "source_mtime_ns": 1, "filesystem": "hfsplus",
            "catalog_path": "/System Folder/ROM"
        });
        let binding: MediaRom = serde_json::from_value(historical).unwrap();
        assert_eq!(binding.partition_index, None);
        assert_eq!(binding.partition_offset_bytes, None);
        assert_eq!(binding.partition_size_bytes, None);
        let encoded = serde_json::to_value(binding).unwrap();
        assert!(encoded["partition_index"].is_null());
        assert!(encoded["partition_offset_bytes"].is_null());
        assert!(encoded["partition_size_bytes"].is_null());
    }

    #[test]
    fn implicit_existing_newworld_selection_can_bind_to_media_but_explicit_override_cannot() {with_temp_dir(|_|crate::manifest_store::test_run_isolated_fork_control("vm::tests::implicit_existing_newworld_selection_fork_control_child"));}
    #[test]
    #[ignore="actual isolated media-ROM/fork control, invoked by its owning test"]
    fn implicit_existing_newworld_selection_fork_control_child() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".into();
            req.storage_topology = String::new();
            req.disk_mode = "existing".into();
            req.disk_path = "/source/boot.iso".into();
            let original = create_profile(&req).unwrap();
            let binding = MediaRom {
                path: "/cache/selected.rom".into(), family: "v02.28".into(), asset: "rom-newworld-922".into(),
                sha256: "synthetic".into(), md5: "synthetic".into(), source_path: "/source/boot.iso".into(),
                source_size: 1024, source_mtime_ns: 1, filesystem: "hfs".into(), catalog_path: "System Folder:ROM".into(),
                partition_index: Some(6), partition_offset_bytes: Some(512), partition_size_bytes: Some(512),
            };
            let inherited = crate::manifest_store::test_child_paused_after_fork(&vm_library_dir());
            let migrated = update_media_rom(&original.id, binding.clone());
            inherited.finish();
            let migrated = migrated.unwrap();
            assert_eq!(migrated.rom_path, binding.path);
            let persisted = get_profile(&original.id).unwrap().media_rom.unwrap();
            assert_eq!(persisted.source_path, binding.source_path);
            assert_eq!(persisted.partition_index, Some(6));
            assert_eq!(persisted.partition_offset_bytes, Some(512));
            assert_eq!(persisted.partition_size_bytes, Some(512));
            update_metadata(&original.id, |p| p.rom_override = Some("/chosen.rom".into())).unwrap();
            assert!(update_media_rom(&original.id, binding).is_err());
            assert_eq!(get_profile(&original.id).unwrap().rom_override.as_deref(), Some("/chosen.rom"));
        });
        crate::manifest_store::test_fork_control_complete();
    }

    fn prepare_policy_fixture() -> VmProfile {
        let mut req = sample_request();
        req.machine_target = "newworld".into();
        req.disk_mode = "existing".into();
        req.disk_path = "/synthetic/managed-source.iso".into();
        let p = create_profile(&req).unwrap();
        update_metadata(&p.id, |p| {
            p.ati_graphics = false;
            p.graphics_adapter = None;
            p.graphics_choice_remembered = false;
            p.graphics_policy_version = 0;
        })
        .unwrap();
        let path = vm_dir_for(&p.id).join("prefs");
        let mut prefs = crate::prefs::load_prefs(&path).unwrap();
        prefs.add("disk", "/synthetic/legacy.dsk");
        prefs.add("cdrom", "/synthetic/legacy.iso");
        prefs.set("dynamic_resize", "true");
        crate::prefs::save_prefs(&path, &prefs).unwrap();
        fs::write(vm_dir_for(&p.id).join("nvram"), [0, 255, 129, 0, 66]).unwrap();
        let mut raw = crate::manifest_store::load::<serde_json::Value>(&manifest_path()).unwrap();
        raw[0]["future_private"] = serde_json::json!({"zero":0,"opaque":[255,0,17]});
        crate::manifest_store::commit(&raw, false, None).unwrap();
        p
    }
    #[test]
    fn explicit_policy_migration_requires_custody_and_read_views_do_not_write() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::explicit_policy_migration_requires_custody_and_read_views_do_not_write_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn explicit_policy_migration_requires_custody_and_read_views_do_not_write_isolated_worker() {
        (|| {
        with_temp_dir(|_| {
            let p = prepare_policy_fixture();
            let prefs = fs::read(vm_dir_for(&p.id).join("prefs")).unwrap();
            let manifest = fs::read(manifest_path()).unwrap();
            let lease = lock_storage(&p.id).unwrap();
            let _ = list_profiles();
            let _ = get_profile(&p.id).unwrap();
            assert!(migrate_profile_policies(&p.id).is_err());
            assert_eq!(fs::read(manifest_path()).unwrap(), manifest);
            assert_eq!(fs::read(vm_dir_for(&p.id).join("prefs")).unwrap(), prefs);
            drop(lease);
            migrate_profile_policies(&p.id).unwrap();
            assert_eq!(
                fs::read(vm_dir_for(&p.id).join("nvram")).unwrap(),
                [0, 255, 129, 0, 66]
            );
        });
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn policy_original_library_edit_after_admission_keeps_marker() {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::policy_original_library_edit_after_admission_keeps_marker_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn policy_original_library_edit_after_admission_keeps_marker_isolated_worker() {
        (|| {
        for stage in ["marker_unlink", "manifest_commit_done", "prefs_rename"] {
            with_temp_dir(|_| {
                let p = prepare_policy_fixture();
                let bundle = vm_dir_for(&p.id);
                profile_policy::configure_original_edit(&bundle, stage);
                let result = migrate_profile_policies(&p.id);
                let (hit, _) = profile_policy::take_fault();
                assert!(hit, "archive edit seam {stage}");
                assert!(result.is_err(), "changed exact original accepted at {stage}");
                assert!(bundle.join(POLICY_MARKER).is_file(), "marker cleared at {stage}");
                let pending: serde_json::Value = serde_json::from_slice(&fs::read(bundle.join(POLICY_MARKER)).unwrap()).unwrap();
                let archive = bundle.join(".policy-migrations").join(pending["nonce"].as_str().unwrap());
                let changed = fs::read(archive.join("old.library.json")).unwrap();
                assert_eq!(changed.last(), Some(&b' '));
                assert!(resume_profile_policy_migration(&p.id, pending["nonce"].as_str().unwrap()).is_err());
                assert_eq!(fs::read(archive.join("old.library.json")).unwrap(), changed);
                assert!(bundle.join(POLICY_MARKER).is_file());
            });
        }
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn profile_policy_fault_matrix() {
        let mut stages = Vec::new();
        with_temp_dir(|_| {
            let p = prepare_policy_fixture();
            profile_policy::configure_fault(&vm_dir_for(&p.id), "", false);
            migrate_profile_policies(&p.id).unwrap();
            let (hit, trace) = profile_policy::take_fault();
            assert!(!hit && trace.len() > 50);
            stages = trace;
        });
        let mut count = 0;
        let mut resumed = 0;
        for crash in [false, true] {
            for stage in &stages {
                let root = std::env::temp_dir().join(format!(
                    "ns-policy-cut-{}-{}",
                    std::process::id(),
                    count
                ));
                fs::create_dir(&root).unwrap();
                let cut = std::process::Command::new(std::env::current_exe().unwrap())
                    .args([
                        "--ignored",
                        "--exact",
                        "vm::tests::profile_policy_fault_child",
                        "--nocapture",
                    ])
                    .env("NS_TEST_POLICY_ROOT", &root)
                    .env("NS_TEST_POLICY_STAGE", stage)
                    .env("NS_TEST_POLICY_CRASH", if crash { "1" } else { "0" })
                    .status()
                    .unwrap();
                assert_eq!(
                    cut.code(),
                    Some(if crash { 97 } else { 0 }),
                    "cut {stage} crash{crash}"
                );
                let check = std::process::Command::new(std::env::current_exe().unwrap())
                    .args([
                        "--ignored",
                        "--exact",
                        "vm::tests::profile_policy_resume_child",
                        "--nocapture",
                    ])
                    .env("NS_TEST_POLICY_ROOT", &root)
                    .status()
                    .unwrap();
                assert!(check.success(), "resume {stage} crash{crash}");
                let result: serde_json::Value =
                    serde_json::from_slice(&fs::read(root.join("resume-result.json")).unwrap())
                        .unwrap();
                if result["resumed"] == true {
                    resumed += 1;
                }
                fs::remove_dir_all(root).unwrap();
                count += 1;
            }
        }
        println!("POLICY-CRASH-MATRIX: {} indexed effect boundaries, {} error/actual-process-crash cases, {} resumed, {} unsupported preserved",stages.len(),count,resumed,count-resumed);
    }
    #[test]
    #[ignore = "isolated actual policy error/crash child"]
    fn profile_policy_fault_child() {
        let root = PathBuf::from(std::env::var_os("NS_TEST_POLICY_ROOT").unwrap());
        set_acceptance_vm_library(root.clone()).unwrap();
        let p = prepare_policy_fixture();
        let bundle = vm_dir_for(&p.id);
        let prefs = fs::read(bundle.join("prefs")).unwrap();
        let manifest = fs::read(manifest_path()).unwrap();
        fs::write(root.join("fixture.json"),serde_json::to_vec(&serde_json::json!({"id":p.id,"old_prefs_hex":prefs.iter().map(|b|format!("{b:02x}")).collect::<String>(),"old_library_sha256":format!("{:x}",Sha256::digest(&manifest))})).unwrap()).unwrap();
        let stage = std::env::var("NS_TEST_POLICY_STAGE").unwrap();
        let crash = std::env::var("NS_TEST_POLICY_CRASH").unwrap() == "1";
        profile_policy::configure_fault(&bundle, &stage, crash);
        let result = migrate_profile_policies(&p.id);
        let (hit, _) = profile_policy::take_fault();
        assert!(hit && result.is_err(), "unreached/non-refused cut {stage}");
    }
    #[test]
    #[ignore = "fresh-owned policy resume and preservation child"]
    fn profile_policy_resume_child() {
        let root = PathBuf::from(std::env::var_os("NS_TEST_POLICY_ROOT").unwrap());
        set_acceptance_vm_library(root.clone()).unwrap();
        let fixture: serde_json::Value =
            serde_json::from_slice(&fs::read(root.join("fixture.json")).unwrap()).unwrap();
        let id = fixture["id"].as_str().unwrap();
        let bundle = vm_dir_for(id);
        if root.join(crate::manifest_store::PENDING_NAME).exists() {
            let p: serde_json::Value = serde_json::from_slice(
                &fs::read(root.join(crate::manifest_store::PENDING_NAME)).unwrap(),
            )
            .unwrap();
            settle_manifest_publication(p["nonce"].as_str().unwrap()).unwrap();
        }
        let entries = fs::read_dir(bundle.join(".policy-migrations"))
            .ok()
            .into_iter()
            .flatten()
            .collect::<Result<Vec<_>, _>>()
            .unwrap();
        let resumed = entries.first().is_some_and(|entry| {
            resume_profile_policy_migration(id, entry.file_name().to_str().unwrap()).is_ok()
        });
        let active = fs::read(manifest_path()).unwrap();
        let actual: serde_json::Value = serde_json::from_slice(&active).unwrap();
        let record = actual["profiles"]
            .as_array()
            .unwrap()
            .iter()
            .find(|r| r["id"] == id)
            .unwrap();
        assert_eq!(
            record["future_private"],
            serde_json::json!({"zero":0,"opaque":[255,0,17]})
        );
        if resumed {
            assert_eq!(record["graphics_policy_version"], 1);
            assert_eq!(record["ati_graphics"], true);
            assert!(!bundle.join(POLICY_MARKER).exists());
        }
        let old_hex = fixture["old_prefs_hex"].as_str().unwrap();
        let current = fs::read(bundle.join("prefs")).unwrap();
        let mut prefs_reachable = current
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect::<String>()
            == old_hex;
        for entry in &entries {
            if let Ok(bytes) = fs::read(entry.path().join("old.prefs")) {
                prefs_reachable |=
                    bytes.iter().map(|b| format!("{b:02x}")).collect::<String>() == old_hex;
            }
        }
        assert!(prefs_reachable);
        let old_hash = fixture["old_library_sha256"].as_str().unwrap();
        let library_reachable = format!("{:x}", Sha256::digest(&active)) == old_hash
            || fs::read(
                root.join(".manifest-originals")
                    .join(format!("{old_hash}.json")),
            )
            .is_ok_and(|b| format!("{:x}", Sha256::digest(b)) == old_hash);
        assert!(library_reachable);
        assert_eq!(
            fs::read(bundle.join("nvram")).unwrap(),
            [0, 255, 129, 0, 66]
        );
        fs::write(
            root.join("resume-result.json"),
            serde_json::to_vec(&serde_json::json!({"resumed":resumed})).unwrap(),
        )
        .unwrap();
    }

    #[test]
    fn test_existing_newworld_prefs_are_migrated_with_backup() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/media/managed-source.iso".to_string();
            let profile = create_profile(&req).unwrap();
            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
            pf.add("disk", "/media/legacy-direct.dsk");
            pf.add("cdrom", "/media/legacy.iso");
            pf.remove_all("dynamic_resize");
            pf.remove_all("video_mode_list");
            crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

            let prefs_before=fs::read(&prefs_path).unwrap();let manifest_before=fs::read(manifest_path()).unwrap();
            let _view=get_profile(&profile.id).unwrap();let _list=list_profiles();
            assert_eq!(fs::read(&prefs_path).unwrap(),prefs_before,"lookup must not rewrite prefs");assert_eq!(fs::read(manifest_path()).unwrap(),manifest_before,"lookup must not migrate library");
            let migrated = migrate_profile_policies(&profile.id).unwrap();
            assert_eq!(migrated.disk_paths, vec!["/media/managed-source.iso"]);
            let migrated_prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
            assert!(migrated_prefs.get_all("disk").is_empty());
            assert!(migrated_prefs.get_all("cdrom").is_empty());
            assert_eq!(migrated_prefs.get("dynamic_resize"), None);
            assert_eq!(migrated_prefs.get("video_mode_list"), None);
            assert!(prefs_path.with_extension("pre-newworld-migration").exists());
        });
    }

    #[test]
    fn legacy_newworld_profile_migrates_once_to_exact_ps_default() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/media/managed-source.iso".to_string();
            let profile = create_profile(&req).unwrap();
            update_metadata(&profile.id, |vm| {
                vm.ati_graphics = false;
                vm.graphics_adapter = None;
                vm.graphics_choice_remembered = false;
                vm.graphics_policy_version = 0;
            })
            .unwrap();
            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let mut prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
            prefs.set("dynamic_resize", "true");
            crate::prefs::save_prefs(&prefs_path, &prefs).unwrap();

            let prefs_before=fs::read(&prefs_path).unwrap();let manifest_before=fs::read(manifest_path()).unwrap();
            let _view=get_profile(&profile.id).unwrap();let _list=list_profiles();
            assert_eq!(fs::read(&prefs_path).unwrap(),prefs_before,"lookup must not rewrite prefs");assert_eq!(fs::read(manifest_path()).unwrap(),manifest_before,"lookup must not migrate library");
            let migrated = migrate_profile_policies(&profile.id).unwrap();
            assert!(migrated.ati_graphics);
            assert!(!migrated.r100_graphics);
            assert_eq!(migrated.graphics_policy_version, 1);
            assert_eq!(
                crate::prefs::load_prefs(&prefs_path)
                    .unwrap()
                    .get("dynamic_resize"),
                Some("true")
            );
            assert!(prefs_path.with_extension("pre-newworld-migration").exists());

            update_metadata(&profile.id, |vm| vm.ati_graphics = false).unwrap();
            assert!(
                !get_profile(&profile.id).unwrap().ati_graphics,
                "version-1 Default Display is an explicit stable opt-out"
            );
        });
    }

    #[test]
    fn test_intermediate_follow_profile_gets_full_mode_list() {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/media/managed-source.iso".to_string();
            let profile = create_profile(&req).unwrap();
            let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
            let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
            pf.set("dynamic_resize", "true");
            pf.remove_all("video_mode_list");
            crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

            let before=fs::read(&prefs_path).unwrap();let _=get_profile(&profile.id).unwrap();assert_eq!(fs::read(&prefs_path).unwrap(),before);
            migrate_profile_policies(&profile.id).unwrap();
            let migrated_prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
            assert_eq!(migrated_prefs.get("dynamic_resize"), Some("true"));
            assert_eq!(migrated_prefs.get("video_mode_list"), Some("full"));
            assert!(prefs_path.with_extension("pre-newworld-migration").exists());
        });
    }

    #[test]
    fn test_follow_mode_list_migration_preserves_explicit_policy() {
        let mut explicit_legacy = crate::prefs::PrefsFile::parse(
            "machine newworld\ndynamic_resize true\nvideo_mode_list legacy\n",
        );
        normalize_newworld_prefs(&mut explicit_legacy);
        assert_eq!(explicit_legacy.get("video_mode_list"), Some("legacy"));

        let mut follow_off =
            crate::prefs::PrefsFile::parse("machine newworld\ndynamic_resize false\n");
        normalize_newworld_prefs(&mut follow_off);
        assert_eq!(follow_off.get("video_mode_list"), None);

        let mut no_resize_choice = crate::prefs::PrefsFile::parse("machine newworld\n");
        normalize_newworld_prefs(&mut no_resize_choice);
        assert_eq!(no_resize_choice.get("video_mode_list"), None);
    }

    #[test]
    fn test_vm_id_has_sheepvm_suffix() {
        let id = make_vm_id("My Cool Mac");
        assert!(
            id.ends_with(".sheepvm"),
            "ID must end with .sheepvm, got: {}",
            id
        );
        assert!(
            id.starts_with("my-cool-mac-"),
            "ID should start with slugified name"
        );
    }

    #[test]
    fn camera_prefs_round_trip_and_default_off() {
        with_temp_dir(|dir| {
            let off_path = dir.join("off.prefs");
            std::fs::write(&off_path, "ramsize 268435456\n").unwrap();
            let built_off =
                import_from_prefs_file(off_path.to_str().unwrap(), "Cam Off").unwrap();
            assert!(!built_off.camera_enabled);
            assert_eq!(built_off.camera_device, None);

            let on_path = dir.join("on.prefs");
            std::fs::write(
                &on_path,
                "ramsize 268435456\ncamera true\ncameradevice __test_pattern__\n",
            )
            .unwrap();
            let built_on =
                import_from_prefs_file(on_path.to_str().unwrap(), "Cam On").unwrap();
            assert!(built_on.camera_enabled);
            assert_eq!(built_on.camera_device.as_deref(), Some("__test_pattern__"));

            let synced_prefs = vm_dir_for(&built_on.id).join("prefs");
            let mut pf = crate::prefs::load_prefs(&synced_prefs).unwrap();
            pf.remove_all("camera");
            pf.remove_all("cameradevice");
            crate::prefs::save_prefs(&synced_prefs, &pf).unwrap();
            sync_profile_from_prefs(&built_on.id).unwrap();
            let after_disable = get_profile(&built_on.id).unwrap();
            assert!(!after_disable.camera_enabled);
            assert_eq!(after_disable.camera_device, None);

            let mut backfilled_pf = crate::prefs::PrefsFile::parse("ramsize 268435456\n");
            apply_camera_prefs_from_profile(&mut backfilled_pf, &built_on);
            assert_eq!(backfilled_pf.get("camera"), Some("true"));
            assert_eq!(backfilled_pf.get("cameradevice"), Some("__test_pattern__"));
        });
    }
}

/// Test-only: write an executable `#!/bin/sh` script that is safe to spawn at once (#2648).
///
/// Why: on Unix, exec of a file that any process still holds open for writing fails with
/// ETXTBSY ("Text file busy"). Cargo runs tests on parallel threads, and another thread's
/// fork() inherits our write fd until that child execs, so a spawn right after `fs::write`
/// failed intermittently. Writing to a temp name and renaming does NOT help (the inherited fd
/// follows the inode), so instead we close the fd, then probe-exec the script (the guard line
/// below makes a probe exit 0 without running the body) until ETXTBSY clears. It establishes
/// only that no stray writer remains at probe time; it does not make the body itself safe.
#[cfg(test)]
pub(crate) fn write_test_script(path: &Path, body: &str) {
    use std::io::Write;
    let tmp = path.with_extension("tmp-write");
    {
        let mut file = fs::File::create(&tmp).unwrap();
        write!(file, "#!/bin/sh\n[ -n \"$SS_TEST_SCRIPT_PROBE\" ] && exit 0\n{}\n", body).unwrap();
        file.sync_all().unwrap();
    }
    fs::set_permissions(&tmp, fs::Permissions::from_mode(0o755)).unwrap();
    fs::rename(&tmp, path).unwrap();
    for _ in 0..200 {
        match std::process::Command::new(path).env("SS_TEST_SCRIPT_PROBE", "1").output() {
            Err(e) if e.raw_os_error() == Some(libc::ETXTBSY) => {
                std::thread::sleep(std::time::Duration::from_millis(10))
            }
            _ => return,
        }
    }
    panic!("test script stayed ETXTBSY: {}", path.display());
}

#[cfg(test)]
mod system_disk_preformat_tests {
    //! #2640 fallback contract, against fake launchers (no Apple bytes, no newfs_hfs).
    use super::*;

    fn fake_sheep(dir: &Path, body: &str) -> PathBuf {
        let path = dir.join("sheep");
        super::write_test_script(&path, body);
        path
    }

    fn scratch(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("ss-preformat-{}-{}", name, std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn preformatted_result_is_recorded() {
        let dir = scratch("ok");
        let sheep = fake_sheep(
            &dir,
            r#"echo "{\"path\": \"$3\", \"size\": 1, \"format\": \"preformatted\", \"fallbackReason\": null}""#,
        );
        let made = create_native_system_disk_with(&sheep, &dir, "/x.iso", NATIVE_SYSTEM_DISK_BYTES, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_PREFORMATTED);
        assert!(made.path.ends_with("system.dsk"));
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn launcher_failure_falls_back_to_the_blank_command() {
        let dir = scratch("fail");
        // Fails whenever --preformat-from is present; otherwise behaves like `media create`.
        let sheep = fake_sheep(
            &dir,
            r#"for a in "$@"; do [ "$a" = --preformat-from ] && { echo boom >&2; exit 3; }; done; : > "$3"; echo created"#,
        );
        let made = create_native_system_disk_with(&sheep, &dir, "/x.iso", NATIVE_SYSTEM_DISK_BYTES, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        assert!(dir.join("system.dsk").exists());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn unreadable_result_falls_back_to_blank() {
        let dir = scratch("garbage");
        let sheep = fake_sheep(&dir, r#": > "$3"; echo not-json"#);
        let made = create_native_system_disk_with(&sheep, &dir, "/x.iso", NATIVE_SYSTEM_DISK_BYTES, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn no_installer_creates_blank_without_attempting() {
        let dir = scratch("none");
        let sheep = fake_sheep(
            &dir,
            r#"for a in "$@"; do [ "$a" = --preformat-from ] && exit 9; done; : > "$3""#,
        );
        let made = create_native_system_disk_with(&sheep, &dir, "", NATIVE_SYSTEM_DISK_BYTES, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn chosen_size_reaches_both_the_preformat_and_the_blank_argv() {
        // Records every argv; fails the pre-format attempt so the blank fallback runs too. Both
        // commands must carry the chosen size: a fallback that reverted to the default would give
        // the user a different disk than the one they chose.
        let dir = scratch("size-argv");
        let log = dir.join("argv.log");
        let sheep = fake_sheep(
            &dir,
            &format!(
                r#"echo "$@" >> '{}'; for a in "$@"; do [ "$a" = --preformat-from ] && exit 3; done; : > "$3""#,
                log.display()
            ),
        );
        let made = create_native_system_disk_with(&sheep, &dir, "/x.iso", 8 * GIB, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        let argv = fs::read_to_string(&log).unwrap();
        let lines: Vec<&str> = argv.lines().collect();
        assert_eq!(lines.len(), 2, "{}", argv);
        assert!(lines[0].contains("--size 8G --force --preformat-from /x.iso --json"), "{}", argv);
        assert!(lines[1].ends_with("--size 8G --force"), "{}", argv);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn mac_name_names_the_file_and_reaches_the_volume_argv() {
        // #2653. Records argv; succeeds pre-formatting so only one command runs.
        let dir = scratch("named");
        let log = dir.join("argv.log");
        let sheep = fake_sheep(
            &dir,
            &format!(
                r#"printf '%s\n' "$@" > '{}'; : > "$3"; echo "{{\"path\": \"$3\", \"format\": \"preformatted\"}}""#,
                log.display()
            ),
        );
        let made = create_native_system_disk_with(
            &sheep, &dir, "/x.iso", NATIVE_SYSTEM_DISK_BYTES, "Ken's Test: Mac 9",
        )
        .unwrap();
        assert_eq!(made.format, SYSTEM_DISK_PREFORMATTED);
        assert_eq!(made.path, dir.join("Ken's Test Mac 9.dsk").to_string_lossy());
        assert!(dir.join("Ken's Test Mac 9.dsk").exists());
        let argv: Vec<String> = fs::read_to_string(&log).unwrap().lines().map(String::from).collect();
        // The RAW name goes to the launcher: preformat.volume_name_for owns the HFS rules.
        let at = argv.iter().position(|a| a == "--volume-name").expect("--volume-name passed");
        assert_eq!(argv[at + 1], "Ken's Test: Mac 9");
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn blank_fallback_keeps_the_mac_named_file() {
        let dir = scratch("named-blank");
        let sheep = fake_sheep(
            &dir,
            r#"for a in "$@"; do [ "$a" = --preformat-from ] && exit 3; done; : > "$3""#,
        );
        let made = create_native_system_disk_with(
            &sheep, &dir, "/x.iso", NATIVE_SYSTEM_DISK_BYTES, "Studio G4",
        )
        .unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        assert!(dir.join("Studio G4.dsk").exists());
        assert!(!dir.join(LEGACY_SYSTEM_DISK_FILE).exists());
        let _ = fs::remove_dir_all(&dir);
    }
}

#[cfg(test)]
mod system_disk_file_name_tests {
    //! #2653: the host file name sanitiser.
    use super::*;

    #[test]
    fn sanitising_rules() {
        let cases: &[(&str, &str)] = &[
            ("My Mac", "My Mac.dsk"),
            ("Ken's Test: Mac 9", "Ken's Test Mac 9.dsk"),
            ("10:30", "10-30.dsk"),
            ("Work/Play", "Work-Play.dsk"),
            ("a / b", "a b.dsk"),
            ("back\\slash", "back-slash.dsk"),
            ("...hidden", "hidden.dsk"),
            (". . .x", "x.dsk"),
            ("trailing...", "trailing.dsk"),
            ("tab\there\nnew", "tab here new.dsk"),
            ("\u{1F411} Sheep", "\u{1F411} Sheep.dsk"), // emoji are legal APFS names
            ("Caf\u{e9}", "Caf\u{e9}.dsk"),
        ];
        for (raw, want) in cases {
            assert_eq!(system_disk_file_name_for(raw), *want, "for {:?}", raw);
        }
    }

    #[test]
    fn long_names_are_cut_on_a_character_boundary() {
        let long = "\u{e9}".repeat(100);
        let file = system_disk_file_name_for(&long);
        assert_eq!(file.chars().count(), SYSTEM_DISK_STEM_MAX_CHARS + 4);
        assert!(file.ends_with(".dsk"));
        let cut_on_space = format!("{} tail", "a".repeat(SYSTEM_DISK_STEM_MAX_CHARS - 1));
        assert_eq!(
            system_disk_file_name_for(&cut_on_space),
            format!("{}.dsk", "a".repeat(SYSTEM_DISK_STEM_MAX_CHARS - 1))
        );
    }

    #[test]
    fn empty_or_reserved_results_fall_back_to_system_dsk() {
        for raw in ["", "   ", "...", "\u{0}\u{7}", "Exchange", "WORK", "removable", "combined", "disk"] {
            assert_eq!(system_disk_file_name_for(raw), LEGACY_SYSTEM_DISK_FILE, "for {:?}", raw);
        }
    }

    #[test]
    fn never_yields_a_path_or_hidden_file() {
        for raw in ["../../etc/passwd", "/abs", ":", "./x", "a/../b", ".dsk"] {
            let file = system_disk_file_name_for(raw);
            assert!(!file.contains('/') && !file.contains(':'), "{:?} -> {:?}", raw, file);
            assert!(!file.starts_with('.'), "{:?} -> {:?}", raw, file);
            assert_eq!(Path::new(&file).file_name().unwrap().to_str(), Some(file.as_str()));
        }
    }

    #[test]
    fn console_transport_defaults_to_sdl3_and_migrates_legacy_novnc() {
        assert_eq!(ConsoleTransport::resolve(None, None), ConsoleTransport::Sdl3);
        assert_eq!(ConsoleTransport::resolve(Some(""), None), ConsoleTransport::Sdl3);
        assert_eq!(ConsoleTransport::resolve(Some("invalid"), None), ConsoleTransport::Sdl3);
        assert_eq!(
            ConsoleTransport::resolve(Some("sdl3"), None),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some("SDL3"), Some(ConsoleTransport::Sdl3)),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some("novnc"), Some(ConsoleTransport::Sdl3)),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(None, Some(ConsoleTransport::Sdl3)),
            ConsoleTransport::Sdl3
        );

        let legacy: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "legacy.sheepvm",
            "name": "Legacy Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "console_transport": "novnc",
        }))
        .expect("legacy novnc console_transport must still deserialize");
        assert_eq!(legacy.console_transport, Some(ConsoleTransport::Sdl3));
        assert_eq!(effective_console_transport(&legacy), ConsoleTransport::Sdl3);
    }

    #[test]
    fn apply_console_transport_prefs_strips_vnc_keys() {
        let mut sdl3_pf = crate::prefs::PrefsFile::parse("ramsize 268435456\n");
        normalize_newworld_prefs(&mut sdl3_pf);
        sdl3_pf.set("vncserver", "true");
        sdl3_pf.set("vncport", "5901");
        apply_console_transport_prefs(&mut sdl3_pf, ConsoleTransport::Sdl3);
        assert_eq!(sdl3_pf.get("vncserver"), None);
        assert_eq!(sdl3_pf.get("vncport"), None);
        assert_eq!(sdl3_pf.get("ramsize"), Some("268435456"));

        let mut oldworld_pf = crate::prefs::PrefsFile::parse("ramsize 134217728\nvncserver true\nvncport 5902\n");
        apply_console_transport_prefs(&mut oldworld_pf, ConsoleTransport::Sdl3);
        assert_eq!(oldworld_pf.get("vncserver"), None);
        assert_eq!(oldworld_pf.get("vncport"), None);
    }

    #[test]
    fn sheepstation_adapter_persistence_downgrade_and_policy_v0_migration() {
        // 1. Legacy v0-to-v1 migration never infers SheepStation Display.
        let v0_standard: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "v0.sheepvm",
            "name": "Legacy v0",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 0,
        }))
        .unwrap();
        assert_eq!(
            resolve_graphics_adapter(&v0_standard).unwrap(),
            GraphicsAdapter::Rage128
        );

        let v0_r100: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "v0-r100.sheepvm",
            "name": "Legacy v0 R100",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/640/480",
            "machine_target": "newworld",
            "ati_graphics": false,
            "r100_graphics": true,
            "graphics_policy_version": 0,
        }))
        .unwrap();
        assert_eq!(
            resolve_graphics_adapter(&v0_r100).unwrap(),
            GraphicsAdapter::R100
        );

        // 2. Two false legacy bits at v1 (with or without Remember) always mean Default, never SheepStation.
        for remembered in [false, true] {
            let v1_default: VmProfile = serde_json::from_value(serde_json::json!({
                "id": "v1-default.sheepvm",
                "name": "Standard",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [],
                "cd_path": "",
                "screen": "win/1024/768",
                "machine_target": "newworld",
                "ati_graphics": false,
                "r100_graphics": false,
                "graphics_choice_remembered": remembered,
                "graphics_policy_version": 1,
            }))
            .unwrap();
            assert_eq!(
                resolve_graphics_adapter(&v1_default).unwrap(),
                GraphicsAdapter::Default
            );
        }

        // 3. Downgrade-compatible fields written for SheepStation Display.
        let mut mac = v0_standard.clone();
        GraphicsAdapter::Sheepstation.apply_to_profile(&mut mac);
        assert!(!mac.ati_graphics);
        assert!(!mac.r100_graphics);
        assert_eq!(mac.graphics_policy_version, 1);
        assert_eq!(mac.graphics_adapter.as_deref(), Some("sheepstation"));
        assert_eq!(
            resolve_graphics_adapter(&mac).unwrap(),
            GraphicsAdapter::Sheepstation
        );

        // Simulate an older full-struct reader rewriting the record without unknown fields:
        // legacy bits see Standard Display and re-upgrading resolves to Default (never SheepStation).
        let mut older_json = serde_json::to_value(&mac).unwrap();
        older_json.as_object_mut().unwrap().remove("graphics_adapter");
        let after_older_rewrite: VmProfile = serde_json::from_value(older_json).unwrap();
        assert_eq!(
            resolve_graphics_adapter(&after_older_rewrite).unwrap(),
            GraphicsAdapter::Default
        );

        // Simulate an older field-delta reader toggling `ati_graphics = true` while preserving
        // unknown `"graphics_adapter": "sheepstation"`: current build rejects the conflict cleanly.
        let mut delta_conflict = mac.clone();
        delta_conflict.ati_graphics = true;
        let conflict_err = resolve_graphics_adapter(&delta_conflict).unwrap_err();
        assert!(conflict_err.contains("conflict"), "{conflict_err}");
        assert!(conflict_err.contains("Display"), "{conflict_err}");

        // Unknown adapter identifier and dual-true ATI booleans also fail closed with repair advice.
        let mut unknown = mac.clone();
        unknown.graphics_adapter = Some("voodoo5".to_string());
        let unknown_err = resolve_graphics_adapter(&unknown).unwrap_err();
        assert!(unknown_err.contains("unrecognized"), "{unknown_err}");

        let mut both_ati = v0_standard;
        both_ati.ati_graphics = true;
        both_ati.r100_graphics = true;
        both_ati.graphics_policy_version = 1;
        assert!(resolve_graphics_adapter(&both_ati).unwrap_err().contains("both"));
    }

    #[test]
    fn per_adapter_geometry_retention_validation_and_safe_mode_fallback() {
        let mut screens = std::collections::BTreeMap::new();

        // Standard ("win/1440/900") -> SheepStation inherits valid screen, then user picks 1280x800.
        let to_ss = transition_adapter_geometries(
            Some(GraphicsAdapter::Default),
            GraphicsAdapter::Sheepstation,
            "win/1440/900",
            &mut screens,
        );
        assert_eq!(to_ss.as_deref(), Some("win/1440/900"));
        assert_eq!(screens.get("default").map(String::as_str), Some("win/1440/900"));

        // SheepStation switches to Rage128 after confirming 1280x800.
        let to_rage = transition_adapter_geometries(
            Some(GraphicsAdapter::Sheepstation),
            GraphicsAdapter::Rage128,
            "win/1280/800",
            &mut screens,
        );
        assert_eq!(to_rage, None, "ATI transition leaves prefs screen untouched");
        assert_eq!(
            screens.get("sheepstation").map(String::as_str),
            Some("win/1280/800")
        );

        // Returning to Default restores 1440x900; returning to SheepStation restores 1280x800.
        let back_default = transition_adapter_geometries(
            Some(GraphicsAdapter::Rage128),
            GraphicsAdapter::Default,
            "win/1280/800",
            &mut screens,
        );
        assert_eq!(back_default.as_deref(), Some("win/1440/900"));

        let back_ss = transition_adapter_geometries(
            Some(GraphicsAdapter::Default),
            GraphicsAdapter::Sheepstation,
            "win/1440/900",
            &mut screens,
        );
        assert_eq!(back_ss.as_deref(), Some("win/1280/800"));

        // Invalid or over-BAR0 remembered geometries (e.g. 3840x2160 > 16 MiB BAR0, 4096 > 14-bit pitch)
        // are rejected by validate_screen_for_adapter and fall back to safe mode (win/640/480).
        for bad in ["win/3840/2160", "win/4096/768", "win/100/100", "fullscreen", ""] {
            assert!(
                validate_screen_for_adapter(GraphicsAdapter::Sheepstation, bad).is_err(),
                "{bad:?} should be rejected"
            );
        }
        screens.insert("sheepstation".to_string(), "win/3840/2160".to_string());
        let safe_fallback = transition_adapter_geometries(
            Some(GraphicsAdapter::Default),
            GraphicsAdapter::Sheepstation,
            "win/1440/900",
            &mut screens,
        );
        assert_eq!(safe_fallback.as_deref(), Some(SAFE_MODE_SCREEN));
        assert_eq!(
            screens.get("sheepstation").map(String::as_str),
            Some(SAFE_MODE_SCREEN)
        );
    }

    #[test]
    fn duplicate_profile_preserves_sheepstation_adapter_remember_and_geometries() {
        super::tests::with_temp_dir(|_| {
            let mut req = super::tests::sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/media/managed-source.iso".to_string();
            let original = create_profile(&req).unwrap();
            update_metadata(&original.id, |mac| {
                GraphicsAdapter::Sheepstation.apply_to_profile(mac);
                mac.graphics_choice_remembered = true;
                mac.screen = "win/1280/800".to_string();
                mac.graphics_adapter_screens
                    .insert("default".to_string(), "win/1024/768".to_string());
                mac.graphics_adapter_screens
                    .insert("sheepstation".to_string(), "win/1280/800".to_string());
            })
            .unwrap();

            let cloned = duplicate_profile(&original.id, "Cloned SheepStation Mac").unwrap();
            assert_eq!(
                resolve_graphics_adapter(&cloned).unwrap(),
                GraphicsAdapter::Sheepstation
            );
            assert_eq!(cloned.graphics_adapter.as_deref(), Some("sheepstation"));
            assert!(!cloned.ati_graphics);
            assert!(!cloned.r100_graphics);
            assert!(cloned.graphics_choice_remembered);
            assert_eq!(cloned.graphics_policy_version, 1);
            assert_eq!(cloned.screen, "win/1280/800");
            assert_eq!(
                cloned.graphics_adapter_screens.get("default").map(String::as_str),
                Some("win/1024/768")
            );
            assert_eq!(
                cloned
                    .graphics_adapter_screens
                    .get("sheepstation")
                    .map(String::as_str),
                Some("win/1280/800")
            );
        });
    }
}

#[cfg(all(test, feature = "ui-test"))]
mod acceptance_identity_tests {
    use super::*;

    #[test]
    fn acceptance_vm_library_is_none_until_explicitly_set() {
        assert_eq!(acceptance_vm_library(), None);
    }
}
