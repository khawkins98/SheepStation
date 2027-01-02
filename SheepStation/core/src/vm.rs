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
pub(crate) const GIB: u64 = 1024 * 1024 * 1024;const NATIVE_SYSTEM_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;
pub(crate) const EXCHANGE_DISK_BYTES: u64 = 256 * 1024 * 1024;pub(crate) const EXCHANGE_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;pub(crate) const BACKUP_SAFETY_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;pub(crate) const LARGE_BACKUP_BYTES: u64 = 20 * 1024 * 1024 * 1024;pub(crate) const BACKUP_RETENTION_COUNT: usize = 5;pub(crate) const STARTUP_SOUND_PREFIX: &str = "startup-sound-";pub(crate) const DEFAULT_STARTUP_SOUND_FILE_NAME: &str = "startup-sound-newsheep-v1.wav";pub(crate) const DEFAULT_STARTUP_SOUND_DISPLAY_NAME: &str = "SheepStation Startup Chime";// This is generated entirely from the documented, standard-library-only synthesis source in
// SheepStation/tools/generate_default_startup_chime.py; it contains no Apple or third-party sample.
// include_bytes! makes a development build and a packaged build use the exact same reviewed bytes
// without adding a second runtime resource lookup whose failure would silently remove the default.
pub(crate) const DEFAULT_STARTUP_SOUND_BYTES: &[u8] =    include_bytes!("../../src-tauri/resources/newsheep-startup-chime.wav");
// 32 MiB is about three minutes of uncompressed 44.1 kHz stereo 16-bit audio: far beyond a boot
// chime, while still bounding what an accidental video/archive selection can copy into every VM
// duplicate. This is a library-safety limit, not a claim about an authentic chime's duration.
pub(crate) const MAX_STARTUP_SOUND_BYTES: u64 = 32 * 1024 * 1024;
pub(crate) fn install_default_startup_sound(vm_dir: &Path) -> Result<(String, String), String> {    let destination = vm_dir.join(DEFAULT_STARTUP_SOUND_FILE_NAME);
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

pub(crate) fn is_false(value: &bool) -> bool { !*value }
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
    /// Per-Mac opt-in for MCP automation & Guest Agent arming; default strictly false.
    #[serde(default, skip_serializing_if = "is_false")]
    pub allow_mcp_automation: bool,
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
    /// Per-Mac capability profile (`faithful` | `enhanced`, #328).
    /// `None` (default and pre-existing manifests) resolves to `faithful`.
    /// `Some("enhanced")` opts an eligible NewWorld Coherent Memory Mac into
    /// SheepStation OS upgrades without enabling Core99 experiments or host grants.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub machine_capability: Option<String>,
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
    /// Explicit two-disc setup intent. Enhanced alone also describes older Macs and
    /// must never silently attach the installer or authorise package adoption.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub os93_setup: Option<Os93Setup>,
    /// Opting out or copying the disk drops setup consent. The disk may
    /// still contain a partial install that resembles an older OS receipt.
    #[serde(default, skip_serializing_if = "is_false")]
    pub os93_setup_deferred: bool,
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
    pub unclassic: Option<crate::unclassic_model::Installation>,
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
    /// for an eligible new Mac), `set_native_nvram(.., true)` on a Mac without one, the next
    /// cold start of a Mac without one (native_nvram_start.rs), or Duplicate (which gives the
    /// copy a FRESH device). A present, enabled value routes every
    /// launch through `nvram_ownership::admit_launch`'s typed handoff (NS_NVRAM_NATIVE_WIRE=1
    /// plus the inherited lock FD); absent keeps the legacy launch guard exactly. Kept as
    /// text, not a parsed DeviceId, so one damaged record refuses only that Mac's launch
    /// instead of the whole library load. Deliberately NOT a full-state restore field.
    /// Plain terms: the Mac keeps its PRAM in its own NVRAM like a real Mac.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub native_nvram_device: Option<String>,
    /// The user's explicit "Remember PRAM settings: Off". Written as absence when false.
    /// With a device: the device and its store are RETAINED (never deleted); launches skip the
    /// handoff and use the legacy PRAM file, and turning it back on reuses the same device.
    /// Without a device: the user opted out before the Mac had one (New Mac assistant, Settings
    /// or the copy of an Off Mac), so no start gives it one. Neither device nor this flag means
    /// that nobody has chosen yet, and the next cold start gives an eligible Mac its device.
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
    /// Queued by the OS 9.3 Upgrade Wizard to insert Guest Tools 15 once after
    /// the next boot settles at the Finder desktop (`[READY] desktop settled`).
    /// Written as absence when false so existing manifests stay untouched.
    #[serde(default, skip_serializing_if = "is_false")]
    pub stage_guest_tools_on_next_boot: bool,
    /// #3814/#3815: per-profile console transport field kept for manifest compatibility;
    /// legacy `"novnc"` values deserialize onto `ConsoleTransport::Sdl3`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub console_transport: Option<ConsoleTransport>,
    /// #331: disposable cold-boot Spare Mac cloned from a stopped private Mac.
    /// Absent (false) on ordinary Macs and ordinary Duplicates.
    #[serde(default, skip_serializing_if = "is_false")]
    pub disposable: bool,
    /// #331: optional provenance id of the source Mac for a disposable Spare Mac.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub spare_source_id: Option<String>,
}

impl VmProfile {
    pub(crate) fn unverified_os93_setup(&self) -> Option<UnverifiedOs93Setup> {
        if self.os93_setup_deferred {
            Some(UnverifiedOs93Setup::Deferred)
        } else {
            self.os93_setup.map(|_| UnverifiedOs93Setup::Retry)
        }
    }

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
    /// and refuses with the reason; Some(false) is the user's opt-out and is remembered
    /// (`native_nvram_disabled`), so a later start does not turn it on.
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
    /// Per-Mac capability profile (`faithful` | `enhanced`, #360).
    /// Absent/null defaults to `None` (`faithful`). Forced to `None` for
    /// Old World, Mac OS 9.2.1, or any profile ineligible for `enhanced`.
    #[serde(default)]
    pub machine_capability: Option<String>,
    /// A separate Apple CD is also required when importing an existing disk.
    #[serde(default)]
    pub os93_installer: Option<String>,
}

pub(crate) fn default_machine_target() -> String {    "oldworld".to_string()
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
    /// The disk may have reached Finder without a verified OS publication.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub os93_unverified: Option<UnverifiedOs93Setup>,
    #[serde(default, skip_serializing_if = "is_false")]
    pub hosted_opengl: bool,
}

pub(crate) fn default_backup_reason() -> String {    "manual".to_string()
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


#[path = "vm/os93.rs"]
mod os93;
pub use os93::*;

#[path = "vm/writable_volumes.rs"]
mod writable_volumes;
pub use writable_volumes::*;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub(crate) struct PendingRemovableImport {    provenance: SystemDiskImport,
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
pub(crate) struct MediaInspection {    path: String,
    kind: String,
    size: u64,
    #[cfg(any(test, feature = "test-support"))]
    hfs_start: Option<u64>,
    volume: String,
    blessed_dir: u32,
    partition_index: Option<u32>,
    partition_locked: Option<bool>,
    has_ata_driver: bool,
    ata_ready: bool,
}

pub(crate) struct KnownRom {    sha256: &'static str,
    name: &'static str,
}

pub(crate) const KNOWN_ROMS: &[KnownRom] = &[KnownRom {    sha256: "d439f412c5dda7e2a498bb7b40a9ffd7bb542cf003586c45a7b5d7e24304cb09",
    name: "Mac OS ROM 1.1 (1998-07-21)",
}];

pub(crate) const NEWWORLD_PROFILE_OWNED_PREFS: &[(&str, &str)] = &[    ("rom", "@asset:rom-newworld@"),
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

pub fn make_vm_id(name: &str) -> String {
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
pub(crate) const SYSTEM_DISK_STEM_MAX_CHARS: usize = 64;/// Files a bundle already owns. A Mac named "Exchange" must not get a system disk that a later
/// Exchange Disk would overwrite, so these names fall back to `LEGACY_SYSTEM_DISK_FILE`.
pub(crate) const RESERVED_BUNDLE_DISK_FILES: &[&str] =    &["combined.dsk", "disk.dsk", "exchange.dsk", "removable.dsk", "work.dsk"];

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

pub fn display_title(name: &str) -> String {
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
#[cfg(any(test, feature = "test-support"))]
static TEST_VM_LIBRARY_SERIAL: Mutex<()> = Mutex::new(());
#[cfg(any(test, feature = "test-support"))]
pub fn test_with_library_root(root: &Path, run: impl FnOnce()) {
    let _serial = TEST_VM_LIBRARY_SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let prev_sheep_cli = std::env::var_os("NS_SHEEP_CLI");
    struct Reset(Option<std::ffi::OsString>);
    impl Drop for Reset {
        fn drop(&mut self) {
            *TEST_DIR_OVERRIDE.lock().unwrap_or_else(|e| e.into_inner()) = None;
            match self.0.take() {
                Some(v) => std::env::set_var("NS_SHEEP_CLI", v),
                None => std::env::remove_var("NS_SHEEP_CLI"),
            }
        }
    }
    let library = TestLibrary {
        root: root.to_path_buf(),
        owner: std::thread::current().id(),
    };
    assert!(TEST_DIR_OVERRIDE.lock().unwrap_or_else(|e| e.into_inner()).replace(library).is_none());
    let _reset = Reset(prev_sheep_cli);
    let _space = test_fixture_free_space();
    run();
}
/// Run `run` with NO library override, holding the same lock as `test_with_library_root`, so a
/// parallel test cannot install one meanwhile. For tests of the default (product) paths only;
/// they must not write anything there.
#[cfg(any(test, feature = "test-support"))]
pub fn test_without_library_override(run: impl FnOnce()) {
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
#[cfg(any(test, feature = "test-support"))]
pub(crate) const TEST_FIXTURE_FREE_SPACE_BYTES: u64 = 1024 * GIB;
#[cfg(any(test, feature = "test-support"))]
#[must_use]
pub(crate) struct TestFreeSpaceReset;
#[cfg(any(test, feature = "test-support"))]
impl Drop for TestFreeSpaceReset {
    fn drop(&mut self) {
        *TEST_AVAILABLE_SPACE.lock().unwrap_or_else(|e| e.into_inner()) = None;
    }
}
#[cfg(any(test, feature = "test-support"))]
pub(crate) fn test_fixture_free_space() -> TestFreeSpaceReset {
    *TEST_AVAILABLE_SPACE.lock().unwrap_or_else(|e| e.into_inner()) =
        Some(TEST_FIXTURE_FREE_SPACE_BYTES);
    TestFreeSpaceReset
}
#[cfg(any(test, feature = "test-support"))]
struct TestLibrary {
    root: PathBuf,
    owner: std::thread::ThreadId,
}
#[cfg(any(test, feature = "test-support"))]
static TEST_DIR_OVERRIDE: Mutex<Option<TestLibrary>> = Mutex::new(None);

// Product code under test can use the override from worker threads. Only the
// test holding the fixture lock may seed disks or replace the entire manifest.
// Otherwise an unscoped parallel test can borrow an override that disappears
// between the check and the write, falling back to the user's Library.
#[cfg(any(test, feature = "test-support"))]
fn fixture_library_dir() -> Result<PathBuf, &'static str> {
    TEST_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .as_ref()
        .filter(|dir| dir.owner == std::thread::current().id())
        .map(|dir| dir.root.clone())
        .ok_or("Test fixture writes require this test's own isolated library")
}
#[cfg(any(test, feature = "test-support"))]
static TEST_MANIFEST_SAVE_ERROR: Mutex<bool> = Mutex::new(false);
/// Saves that reached the library file, for changes that must be one save.
#[cfg(any(test, feature = "test-support"))]
static TEST_MANIFEST_SAVES: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
// Pretend the host has this much free space. Why: tests that build a native 9.2.2 Mac
// hit the real free-space preflight (4 GiB disk + 0.25 GiB headroom), so they failed
// on CI runners with ~2 GiB free even though they test something else entirely.
// Library fixtures set it by default (test_fixture_free_space); set it only inside one,
// which already serializes these tests.
#[cfg(any(test, feature = "test-support"))]
static TEST_AVAILABLE_SPACE: Mutex<Option<u64>> = Mutex::new(None);
#[cfg(any(test, feature = "test-support"))]
static TEST_MANIFEST_STAGE_ERROR: Mutex<Option<crate::manifest_store::CommitStage>> = Mutex::new(None);
#[cfg(any(test, feature = "test-support"))]
pub fn test_manifest_stage_error(stage:Option<crate::manifest_store::CommitStage>){ *TEST_MANIFEST_STAGE_ERROR.lock().unwrap()=stage; }

#[cfg(any(test, feature = "test-support"))]
static TEST_PRUNE_ERROR: Mutex<bool> = Mutex::new(false);
#[cfg(any(test, feature = "test-support"))]
static TEST_FORCE_CLONE_ERROR: Mutex<bool> = Mutex::new(false);
#[cfg(any(test, feature = "test-support"))]
static TEST_DIRECTORY_SYNC_CALL: Mutex<(usize, Option<usize>)> = Mutex::new((0, None));
#[cfg(any(test, feature = "test-support"))]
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

pub(crate) fn set_manifest_unreadable(detail: Option<String>) {    let mut poison = MANIFEST_UNREADABLE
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
pub(crate) fn ensure_manifest_readable() -> Result<(), String> {    let _ = load_manifest();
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

pub(crate) fn default_vm_library_dir() -> PathBuf {    dirs::data_dir()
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

pub fn vm_library_dir() -> PathBuf {
    overridden_library_dir().unwrap_or_else(default_vm_library_dir)
}

/// The isolated library owns per-run side effects even in a headless acceptance process.
pub fn overridden_library_dir() -> Option<PathBuf> {
    #[cfg(any(test, feature = "test-support"))]
    if let Some(dir) = TEST_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .as_ref()
    {
        return Some(dir.root.clone());
    }

    ACCEPTANCE_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .clone()
}

pub fn vm_dir_for(id: &str) -> PathBuf {
    vm_library_dir().join(id)
}

/// Check that a Mac id from the webview is a single directory name before it becomes a path.
///
/// `vm_dir_for` joins the id onto the library folder, and `PathBuf::join` lets an absolute
/// id replace the base and `..` climb out of it. The rule is the one the manifest store
/// already applies to stored ids, so every id the app generates passes. This checks shape
/// only: it does not establish that a Mac with this id exists.
pub fn require_plain_vm_id(id: &str) -> Result<(), String> {
    if id.is_empty()
        || id.len() > 255
        || id.contains('/')
        || id.contains('\\')
        || id.contains('\0')
        || id == "."
        || id == ".."
    {
        return Err("That Mac could not be found.".to_string());
    }
    Ok(())
}

pub fn manifest_path() -> PathBuf {    vm_library_dir().join("vms.json")
}

#[path = "profile_policy.rs"]
mod profile_policy;
use profile_policy::PolicyMigrationOwner;
pub(crate) const POLICY_MARKER: &str = profile_policy::MARKER;pub fn require_no_policy_marker(bundle: &Path) -> Result<(), String> {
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
pub fn load_manifest() -> ManifestSnapshot {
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

pub fn save_manifest_checked(vms: &ManifestSnapshot) -> Result<(), ManifestCommitError> {
    save_manifest_with_policy_permit(vms, None)
}
pub(in crate::vm) fn save_manifest_with_policy_permit(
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

    #[cfg(any(test, feature = "test-support"))]
    if *TEST_MANIFEST_SAVE_ERROR
        .lock()
        .unwrap_or_else(|p| p.into_inner())
    {
        return Err(ManifestCommitError::BeforePublish(
            "injected manifest save failure".into(),
        ));
    }
    #[cfg(any(test, feature = "test-support"))]
    TEST_MANIFEST_SAVES.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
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
        #[cfg(any(test, feature = "test-support"))]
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

#[cfg(any(test, feature = "test-support"))]
pub fn save_test_manifest(profiles: &[VmProfile]) -> Result<(), String> {
    fixture_library_dir()?;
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
    pf.remove_all("machine_capability");
}

pub(crate) fn normalize_newworld_prefs_for_profile(pf: &mut crate::prefs::PrefsFile, profile: &VmProfile) {    normalize_newworld_prefs(pf);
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
    crate::machine_capability::apply_pref(pf, profile);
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
    // the generic prefs editor must not write a second, disagreeing copy. Same for `machine_form_factor`
    // and `machine_capability`.
    matches!(
        key,
        "rom" | "machine" | "disk" | "cdrom" | "architecture" | "machine_form_factor" | "machine_capability"
    )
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
pub(crate) fn normalize_profile_view(profile:&mut VmProfile,prefs:Option<&crate::prefs::PrefsFile>){    if profile.machine_target=="oldworld" && prefs.is_some_and(|p|p.get("machine")==Some("newworld")){profile.machine_target="newworld".into();}
    if profile.machine_target=="newworld" {
        if profile.graphics_policy_version<1 && profile.graphics_adapter.is_none() {if !profile.r100_graphics{profile.ati_graphics=true;}profile.graphics_policy_version=1;}
        if let Some(prefs)=prefs {
            if let Some(source)=profile.disk_paths.first().cloned().or_else(||prefs.get("disk").map(str::to_string)).or_else(||prefs.get("cdrom").map(str::to_string)){profile.disk_paths=vec![source];}
            if !profile.is_native_separate_newworld(){profile.cd_path.clear();}
        }
    }
}
pub(crate) fn compatible_profile_view(mut profile:VmProfile)->VmProfile{    let prefs=crate::prefs::load_prefs(&vm_dir_for(&profile.id).join("prefs")).ok();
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

pub fn now_timestamp() -> String {
    format!(
        "{}",
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs()
    )
}

pub(crate) struct GraftResult {    combined_disk_path: String,
    installer_partition: u32,
    installed_partition: u32,
}

/// Runs `sheep media graft` to combine an install source + a target disk onto one ATA
/// device (#446/#457). `target_disk_mode` is "create" (build a blank hardfile of
/// `target_disk_size_gb` inside `vm_dir`) or "existing" (graft `target_disk_path` as-is,
/// which may itself already carry files -- not necessarily blank).
pub(crate) fn graft_install_target(
    source: &str,
    vm_dir: &PathBuf,
    target_disk_mode: &str,
    target_disk_size_gb: f64,
    target_disk_path: &str,
) -> Result<GraftResult, String> {
    let combined_path = vm_dir.join("combined.dsk");
    let res = if target_disk_mode == "create" {
        let size_bytes = (target_disk_size_gb * 1024.0 * 1024.0 * 1024.0) as u64;
        crate::media_ops::graft_media(
            Path::new(source),
            size_bytes,
            Some("Macintosh HD"),
            &combined_path,
            true,
        )?
    } else if !target_disk_path.is_empty() {
        crate::media_ops::graft_existing_target(
            Path::new(source),
            Path::new(target_disk_path),
            Some("Macintosh HD"),
            &combined_path,
            true,
        )?
    } else {
        return Err(
            "Target disk mode requires either 'create' or an existing target path".to_string(),
        );
    };

    Ok(GraftResult {
        combined_disk_path: res.output.to_string_lossy().to_string(),
        installer_partition: res.source_partition as u32,
        installed_partition: res.target_partition as u32,
    })
}

pub(crate) fn available_space(path: &Path) -> Result<u64, String> {
    #[cfg(any(test, feature = "test-support"))]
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

pub(crate) fn check_native_system_capacity(available: u64, size_bytes: u64) -> Result<(), String> {    let required = size_bytes + NATIVE_SYSTEM_DISK_HEADROOM_BYTES;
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
        // The app swaps this whole sentence when the size changes; it finds it by "System disk:"
        // (replaceCapacitySummary). The free figure is already net of the reserved headroom.
        "System disk: starts small and can grow to {:.0} GiB. This computer has {:.1} GiB free for it.",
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
pub(crate) struct MediaCreateResult {    path: String,
    format: String,
    #[serde(rename = "fallbackReason")]
    fallback_reason: Option<String>,
}

pub(crate) fn native_system_disk_size_arg(size_bytes: u64) -> String {    // Derived, not written again. A literal here was once the size that ACTUALLY made the disk
    // while the constant merely described it, so raising the constant changed the documentation
    // and nothing else -- caught by a test comparing the created file against it. Whole GiB only
    // (every choice is); MiB keeps any other value exact rather than truncated.
    if size_bytes % GIB == 0 {
        format!("{}G", size_bytes / GIB)
    } else {
        format!("{}M", size_bytes / (1024 * 1024))
    }
}

pub(crate) fn command_detail(output: &std::process::Output, fallback: &str) -> String {    let detail = format!(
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

pub(crate) fn create_native_system_disk(
    vm_dir: &Path,
    installer: &str,
    size_bytes: u64,
    mac_name: &str,
) -> Result<CreatedSystemDisk, String> {
    let available = available_space(vm_dir)?;
    check_native_system_capacity(available, size_bytes)?;
    let target = vm_dir.join(system_disk_file_name_for(mac_name));
    let preformat_from = (!installer.is_empty()).then(|| Path::new(installer));
    let res = crate::media_ops::create_system_disk(
        &target,
        size_bytes,
        Some(mac_name),
        preformat_from,
        true,
    )?;
    if let Some(reason) = &res.fallback_reason {
        eprintln!("[siliconsheep] system disk: blank (pre-format fallback: {reason})");
    } else if res.format == SYSTEM_DISK_PREFORMATTED {
        eprintln!("[siliconsheep] system disk: pre-formatted from the installer");
    }
    Ok(CreatedSystemDisk {
        path: res.path.to_string_lossy().into_owned(),
        format: res.format,
    })
}

#[derive(Debug, Serialize, Deserialize)]
pub struct SystemDiskPreformatCheck {
    pub ready: bool,
    pub reason: Option<String>,
}

/// Whether a Fresh Install from `installer` will get a pre-formatted disk (#2640), for the
/// wizard's Review line.
pub fn check_system_disk_preformat(installer: &str) -> SystemDiskPreformatCheck {
    let out = crate::preformat::check_preformat(Path::new(installer));
    SystemDiskPreformatCheck {
        ready: out.ready,
        reason: out.reason,
    }
}

pub(crate) fn inspect_native_system_disk(path: &Path) -> Result<MediaInspection, String> {
    let info = crate::media_ops::inspect_media(path)
        .map_err(|detail| format!("This is not a supported NewWorld system disk: {detail}"))?;
    if info.kind != "apm-ata"
        || !info.ata_ready()
        || !info.has_ata_driver
        || info.partition_index.is_none()
        || info.partition_locked != Some(false)
    {
        return Err(
            "Import requires a writable ATA/APM system disk with Apple_Driver_ATA and a bootable Apple_HFS partition. Optical media, bare HFS volumes, locked installer images, and malformed maps are refused."
                .to_string(),
        );
    }
    let ata_ready = info.ata_ready();
    let _hfs_start = (info.kind == "apm-ata").then_some(info.hfs_start as u64);
    Ok(MediaInspection {
        path: info.path.to_string_lossy().into_owned(),
        kind: info.kind,
        size: info.size,
        #[cfg(any(test, feature = "test-support"))]
        hfs_start: _hfs_start,
        volume: info.volume,
        blessed_dir: info.blessed_dir,
        ata_ready,
        has_ata_driver: info.has_ata_driver,
        partition_index: info.partition_index.map(|i| i as u32),
        partition_locked: info.partition_locked,
    })
}

pub(crate) fn inspect_exchange_disk(path: &Path) -> Result<MediaInspection, String> {
    let info = crate::media_ops::inspect_media(path)
        .map_err(|detail| format!("The managed exchange disk is not usable ATA/APM HFS media: {detail}"))?;
    let supported_ata_media =
        (info.kind == "apm-ata" && info.ata_ready()) || info.kind == "apm-hfsplus-ata";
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
    let ata_ready = info.ata_ready();
    let _hfs_start = Some(info.hfs_start as u64);
    Ok(MediaInspection {
        path: info.path.to_string_lossy().into_owned(),
        kind: info.kind,
        size: info.size,
        #[cfg(any(test, feature = "test-support"))]
        hfs_start: _hfs_start,
        volume: info.volume,
        blessed_dir: info.blessed_dir,
        ata_ready,
        has_ata_driver: info.has_ata_driver,
        partition_index: info.partition_index.map(|i| i as u32),
        partition_locked: info.partition_locked,
    })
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
pub(crate) fn clear_user_immutable_flag(path: &Path) -> Result<(), String> {    let raw = CString::new(path.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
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
pub(crate) fn clear_user_immutable_flag(_path: &Path) -> Result<(), String> {    Ok(())
}

/// Remove an abandoned import staging file. On APFS, `clonefile(2)` copies
/// `UF_IMMUTABLE` onto the stage; unlocking first ensures error cleanup never
/// strands `.system.dsk.importing` (or `.removable.dsk.importing`) with EPERM.
pub(crate) fn remove_staged_import_file(path: &Path) {    let _ = clear_user_immutable_flag(path);
    let _ = fs::remove_file(path);
}

pub(crate) fn import_native_system_disk(    source_path: &str,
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

#[cfg(any(test, feature = "test-support"))]
pub fn create_profile(req: &CreateVmRequest) -> Result<VmProfile, String> {
    create_profile_with_installer(req, || panic!("test must supply its UnClassic installer"))
}

/// The shell owns runtime verification. Defer it until the new bundle is staged so
/// a failure uses the same identity-checked rollback as other installation errors.
pub fn create_profile_with_installer(
    req: &CreateVmRequest,
    install_unclassic: impl FnOnce() -> Result<crate::unclassic_model::Installation, String>,
) -> Result<VmProfile, String> {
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
    let requested_capability = match req.machine_capability.as_deref() {
        Some(val) => crate::machine_capability::parse_setting(val)?,
        None => None,
    };
    let machine_capability = if req.machine_target == "newworld" && req.os_target == "macos922" {
        requested_capability
    } else {
        None
    };
    // Fail before copying gigabytes. save_manifest_checked would refuse at the end anyway and the
    // bundle would be rolled back, but a damaged library is exactly when the user is most likely
    // to be told "create a Mac" -- so say no while it is still cheap.
    ensure_manifest_readable()?;
    let resolved_storage = resolved_newworld_storage_topology(req)?;
    let uses_native_storage = resolved_storage == Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1);
    validate_os93_request(req, uses_native_storage, machine_capability.as_deref())?;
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
    // An ineligible Mac has nothing to opt out of. Recording the request there would keep it off
    // for good if the Mac became eligible later, a choice its user never made.
    let declines_native_nvram = req.native_nvram == Some(false) && unavailable.is_none();
    if req.os93_installer.is_some() && !wants_native_nvram {
        return Err("Turn on Remember PRAM settings and use the universal 9.2.2 CD to install OS 9.3.".into());
    }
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
                req.os93_installer.clone()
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
            newworld_boot_role = Some(if imported && req.os93_installer.is_none() {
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
        if let Some(cap) = machine_capability.as_deref() {
            pf.set(crate::machine_capability::PREF_KEY, cap);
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
        match install_unclassic() {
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
        allow_mcp_automation: false,
        hosted_opengl: false,
        host_3d_backend: None,
        disk_transfer_mode: None,
        auto_confirm_repair: None,
        printer_open_preview: None,
        guest_virtual_memory: None,
        system_architecture: None,
        machine_type,
        machine_capability,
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
        os93_setup: req.os93_installer.as_ref().map(|_| Os93Setup::Pending),
        os93_setup_deferred: false,
        newworld_boot_detail,
        system_disk_import,
        system_disk_format,
        system_disk_bytes,
        startup_sound,
        startup_sound_name,
        writable_volumes: Vec::new(),
        native_nvram_device,
        native_nvram_disabled: declines_native_nvram,
        guest_tools_seen: None,
        guest_tools_installed: None,
        guest_tools_prompt_dismissed: false,
        stage_guest_tools_on_next_boot: false,
        console_transport: None,
        disposable: false,
        spare_source_id: None,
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
///   A namespace without a binding is renamed aside when it holds only the app's own unused
///   creation files; anything else is unknown state and refuses unchanged.
/// * Off -> On, retained device: clears the Off flag; the same store is used again.
///   Launch admission still validates it and refuses (with the remedy) if it is damaged.
/// * On -> Off: records Off only. The store is retained byte-for-byte; nothing is deleted.
/// * Off on a Mac without a device: records the opt-out, so its next start does not turn it on.
///   A Mac that cannot have a device has nothing to record.
///
/// Ordering for a new device: see `bind_new_native_nvram`.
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
            bind_new_native_nvram(id, &lease, |_| {})?;
        }
        (false, has_device) => {
            let can_have_one =
                has_device || profile_native_nvram_unavailable_reason(&profile).is_none();
            if can_have_one && !profile.native_nvram_disabled {
                update_metadata(id, |vm| vm.native_nvram_disabled = true)?;
            }
        }
    }
    drop(lease);
    get_profile(id)
}

pub(crate) fn begin_native_nvram_device(    vm_dir: &Path,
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
        allow_mcp_automation: false,
        hosted_opengl: false,
        host_3d_backend: None,
        disk_transfer_mode: None,
        auto_confirm_repair: None,
        printer_open_preview: None,
        guest_virtual_memory: None,
        system_architecture: None,
        machine_type: None,
        machine_capability: None,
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
        os93_setup: None,
        os93_setup_deferred: false,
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
        stage_guest_tools_on_next_boot: false,
        console_transport: None,
        disposable: false,
        spare_source_id: None,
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

/// Store the per-Mac capability profile (`faithful` or `enhanced`, #328).
/// `None` / `"faithful"` stores as absence (`None`). Changing this setting never
/// deletes or modifies installed guest files.
pub fn set_machine_capability(id: &str, value: Option<String>) -> Result<(), String> {
    let _storage = lock_storage(id)?;
    let profile = get_profile(id)?;
    let normalized = match value.as_deref() {
        Some(v) => crate::machine_capability::parse_setting(v)?,
        None => None,
    };
    if normalized.is_some() {
        if let Some(reason) = crate::machine_capability::unavailable_reason(&profile) {
            return Err(reason.to_string());
        }
    }
    let previous_cap = profile.machine_capability.clone();
    if normalized != previous_cap
        && crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(&vm_dir_for(id)))?
    {
        return Err(
            "Resume and shut down this Mac, or delete its Suspended snapshot, before changing its capability profile."
                .to_string(),
        );
    }
    let mut updated = profile;
    updated.machine_capability = normalized.clone();
    // Load and prepare the prefs update before committing `vms.json`, then roll
    // `vms.json` back if saving `prefs` fails so manifest and prefs never diverge.
    let pending_prefs = if updated.machine_target == "newworld" {
        let prefs_path = vm_dir_for(id).join("prefs");
        if prefs_path.is_file() {
            let mut pf = crate::prefs::load_prefs(&prefs_path)?;
            crate::machine_capability::apply_pref(&mut pf, &updated);
            Some((prefs_path, pf))
        } else {
            None
        }
    } else {
        None
    };
    let previous_setup = updated.os93_setup;
    let previous_deferred = updated.os93_setup_deferred;
    update_metadata(id, |vm| {
        vm.machine_capability = normalized.clone();
        if normalized.is_none() {
            vm.os93_setup_deferred = vm.unverified_os93_setup().is_some();
            vm.os93_setup = None;
        }
    })?;
    if let Some((prefs_path, pf)) = pending_prefs {
        if let Err(err) = crate::prefs::save_prefs(&prefs_path, &pf) {
            let _ = update_metadata(id, |vm| {
                vm.machine_capability = previous_cap.clone();
                vm.os93_setup = previous_setup;
                vm.os93_setup_deferred = previous_deferred;
            });
            return Err(err);
        }
    }
    Ok(())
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
        if crate::machine_capability::effective(&profile) == crate::machine_capability::ENHANCED {
            return Err(
                "Switch capability back to faithful before switching to New Classic.".to_string(),
            );
        }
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
    // Revert can happen after switching back to Coherent and finishing
    // setup. This automatic snapshot cannot restore a verification flag.
    require_os93_snapshot_save(profile)?;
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
        let vm_dir = vm_dir_for(id);
        // The snapshot comes back under the same disk name, so finish or undo an interrupted
        // package install first. Afterwards nothing could tell its journal belongs to the old disk.
        let settled = crate::package_install::recover_owned(&profile, &vm_dir);
        crate::newclassic_snapshot::revert(&disk, &vm_dir)?;
        update_metadata(id, |vm| vm.newclassic_snapshot = None)?;
        if let Err(detail) =
            crate::package_install::follow_replaced_disk(&profile, &vm_dir, &settled)
        {
            // The disk is back, and the next start and every package change check it again.
            eprintln!("[siliconsheep] package receipts not checked after a revert: {detail}");
        }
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

pub(crate) fn startup_sound_format(header: &[u8]) -> Option<&'static str> {    if header.len() >= 12 && &header[0..4] == b"RIFF" && &header[8..12] == b"WAVE" {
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

pub(crate) fn managed_startup_sound_path(id: &str, file_name: &str) -> Option<PathBuf> {    let path = Path::new(file_name);
    // A manifest is user-editable. Accept only the filename shape SheepStation writes so a
    // tampered value can never make replacement/clear delete an arbitrary file outside the VM.
    (path.components().count() == 1 && file_name.starts_with(STARTUP_SOUND_PREFIX))
        .then(|| vm_dir_for(id).join(path))
}

#[cfg(target_os = "macos")]
pub(crate) fn validate_startup_sound_decode(path: &Path) -> Result<(), String> {    // The 12-byte container check gives immediate, portable feedback, but it cannot prove every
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
pub(crate) fn validate_startup_sound_decode(_path: &Path) -> Result<(), String> {    Ok(())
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

/// Swaps two partition-map entries' slots on an APM disk in place via native Rust APM logic (#461).
pub(crate) fn swap_boot_partitions(disk_path: &str, idx1: u32, idx2: u32) -> Result<(), String> {
    crate::apm::swap_entries_file(Path::new(disk_path), idx1 as usize, idx2 as usize, true)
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
    // A stale Apple-only confirmation must not move two-disc setup onto
    // the provisional boot path, which has no running System volume check.
    if vm.os93_setup.is_some() {
        return Err("Finish OS 9.3 setup by restarting from the guest installer.".into());
    }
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
    // Older builds could leave a setup Mac here via Mark Installed. Only
    // the same-process installer Restart can authorize Checking.
    if vm.os93_setup.is_some() {
        return Err("Retry OS 9.3 setup with the Mac OS 9.2.2 CD.".into());
    }
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
    vm.newworld_boot_detail = None;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

/// Commit an installer-role native target after the guest switches Startup Disk
/// to the standalone target hard disk (`ata-disk@1:<part>`) and reaches a settled
/// Finder reporting the declared OS version. Fail-closed: never overwrites
/// `target-failed`, `target-pending`, or `installed`.
pub fn confirm_native_target_boot_from_installer(id: &str) -> Result<VmProfile, String> {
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
        None | Some(NEWWORLD_BOOT_INSTALLER)
    ) {
        return Ok(vm.clone());
    }
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
    if vm.os93_setup.is_some() {
        vm.os93_setup = Some(Os93Setup::Checking);
    }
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

pub fn set_stage_guest_tools_on_next_boot_with_lock(
    id: &str,
    staged: bool,
    lease: &StorageLock,
) -> Result<VmProfile, String> {
    require_plain_vm_id(id)?;
    lease.owns_bundle(&vm_dir_for(id)).map_err(|e| e.to_string())?;
    update_metadata(id, |vm| vm.stage_guest_tools_on_next_boot = staged)?;
    get_profile(id)
}

pub fn set_stage_guest_tools_on_next_boot(id: &str, staged: bool) -> Result<VmProfile, String> {
    let lease = lock_storage(id)?;
    set_stage_guest_tools_on_next_boot_with_lock(id, staged, &lease)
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
    clone_bundle_profile(id, new_name, false)
}

/// Clone a stopped, settled Mac OS 9.2.2 Mac into a new independent copy opted into
/// `enhanced` capability (`SheepStation OS 9.3`), leaving the original Mac untouched as a
/// backup (#360). Refuses disposable, suspended, Old World, New Classic, and non-9.2.2 Macs.
pub fn clone_and_upgrade_profile(id: &str, new_name: &str) -> Result<VmProfile, String> {
    let trimmed = new_name.trim();
    if trimmed.is_empty() {
        return Err("Mac name cannot be empty.".to_string());
    }
    if trimmed.chars().any(|c| c.is_control()) {
        return Err("Mac name cannot contain control characters.".to_string());
    }
    clone_bundle_profile(id, trimmed, true)
}

fn clone_bundle_profile(
    id: &str,
    new_name: &str,
    upgrade_to_enhanced: bool,
) -> Result<VmProfile, String> {
    let _lock = lock_storage(id)?;
    settle_disks_for_duplicate(id)?;
    let source = get_profile(id)?;
    let source_dir = vm_library_dir().join(id);
    if upgrade_to_enhanced {
        if source.disposable {
            return Err("A disposable Spare Mac cannot be cloned and upgraded to OS 9.3.".to_string());
        }
        if let Some(reason) = crate::machine_capability::unavailable_reason(&source) {
            return Err(reason.to_string());
        }
        if crate::machine_capability::effective(&source) == crate::machine_capability::ENHANCED {
            return Err(
                "This Mac is already configured for SheepStation OS 9.3 (enhanced).".to_string(),
            );
        }
        if !source.is_native_separate_newworld() {
            return Err(
                "Clone & Upgrade to OS 9.3 requires a Mac with its own standalone NewWorld system disk."
                    .to_string(),
            );
        }
        if source.newworld_boot_role.as_deref() == Some(NEWWORLD_BOOT_TARGET_FAILED) {
            return Err(
                "This Mac's last startup did not finish cleanly. Repair or start it cleanly before cloning and upgrading."
                    .to_string(),
            );
        }
        if !source.is_installed_newworld() {
            return Err(
                "Finish installing Mac OS 9.2.2 and start this Mac once before cloning and upgrading to OS 9.3."
                    .to_string(),
            );
        }
        let target_is_922 = crate::native_target::NativeTarget::declared(source.os_target.as_deref())
            == Ok(crate::native_target::NativeTarget::MacOs922);
        let observed_ok = source
            .os_version
            .as_deref()
            .is_none_or(|ver| ver == "Mac OS 9.2.2");
        if !target_is_922 || !observed_ok {
            return Err("Clone & Upgrade to OS 9.3 is available only for Mac OS 9.2.2 Macs.".to_string());
        }
        if crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(&source_dir))? {
            return Err(
                "Cannot clone and upgrade a suspended Mac. Resume and shut down this Mac first, or delete its Suspended snapshot."
                    .to_string(),
            );
        }
    }
    // #2681: a Mac with an NVRAM device may be duplicated, but its store is NEVER copied
    // (copy_dir_recursive skips `nvram-state`): one device id must name exactly one Store.
    // The copy gets a FRESH device when the source has Remember PRAM settings on, so Mac
    // OS writes factory PRAM defaults on the copy's first start. A source with it off
    // yields a copy without a device (the legacy PRAM file is copied, as before) that keeps
    // the Off: without it, the copy's first start would turn on what its user turned off.
    // An UNBOUND namespace is still unknown state and refuses exactly as before.
    if source.native_nvram_device.is_some() {
        crate::nvram_ownership::require_settled_bundle(&vm_dir_for(id), "Duplicate")?;
    } else {
        crate::nvram_ownership::require_legacy_bundle(&vm_dir_for(id), "Duplicate")?;
    }
    // Finish or roll back an interrupted package install here, so the copy starts from one
    // complete state. The copy cannot recover it: the journal names the source Mac.
    crate::package_install::recover_in_bundle(&source, &source_dir, &_lock)?;
    let copy_gets_device = source.native_nvram_device.is_some() && !source.native_nvram_disabled;
    let mut vms = load_manifest();
    let new_id = make_vm_id(new_name);

    let dest_dir = vm_library_dir().join(&new_id);
    let duplicate_transport = effective_console_transport(&source);

    if fs::symlink_metadata(&dest_dir).is_ok() {
        return Err(format!("'{}' already exists.", dest_dir.display()));
    }
    let mut unpublished = UnpublishedCopy(Some(dest_dir.clone()));
    copy_dir_recursive(&source_dir, &dest_dir).map_err(|e| format!("Failed to copy Mac: {}", e))?;
    crate::package_install::rebind_copied_bundle(&dest_dir, &source.id, &new_id)?;
    // The copy's own new device, under the copy's own (unpublished) lease, held until the
    // manifest publication below. Failure rolls the unpublished copy back, as create does.
    let (copy_device, _copy_lease) = if copy_gets_device {
        match begin_native_nvram_device(&dest_dir) {
            Ok((device, lease)) => (Some(device), Some(lease)),
            Err(error) => return Err(error),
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
    let clone_machine_capability = if upgrade_to_enhanced {
        Some(crate::machine_capability::ENHANCED.to_string())
    } else {
        (crate::machine_capability::effective(&source) == crate::machine_capability::ENHANCED)
            .then(|| crate::machine_capability::ENHANCED.to_string())
    };
    let is_native_separate = source.is_native_separate_newworld();
    let os93_setup_deferred = source.unverified_os93_setup().is_some();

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
        allow_mcp_automation: source.allow_mcp_automation,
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
        machine_capability: clone_machine_capability,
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
        os93_setup: None,
        os93_setup_deferred,
        newworld_boot_detail: source.newworld_boot_detail,
        system_disk_import: source.system_disk_import,
        system_disk_format: source.system_disk_format,
        unclassic: None,
        system_disk_bytes: source.system_disk_bytes,
        startup_sound: source.startup_sound,
        startup_sound_name: source.startup_sound_name,
        // The bundle copy above already gave this Mac its own Work Disk and Library images;
        // name those files, never the source's, so no image has two owners. A copied
        // snapshot needs them too: it refuses to restore without its writable disk.
        writable_volumes: duplicated_volumes(source.writable_volumes, &source_dir, &dest_dir),
        // A copy never inherits an NVRAM device: one device id must name one Store.
        native_nvram_device: copy_device,
        native_nvram_disabled: source.native_nvram_disabled,
        guest_tools_seen: source.guest_tools_seen,
        guest_tools_installed: duplicated_installed,
        guest_tools_prompt_dismissed: source.guest_tools_prompt_dismissed,
        stage_guest_tools_on_next_boot: false,
        console_transport: source.console_transport,
        disposable: false,
        spare_source_id: None,
    };

    let prefs_path = dest_dir.join("prefs");
    if let Ok(content) = fs::read_to_string(&prefs_path) {
        let updated = content.replace(&source_dir_str, &dest_dir_str);
        let mut pf = crate::prefs::PrefsFile::parse(&updated);
        pf.set("title", &display_title(new_name));
        if new_profile.machine_target == "newworld" {
            normalize_newworld_prefs(&mut pf);
            crate::machine_capability::apply_pref(&mut pf, &new_profile);
            if is_native_separate {
                pf.set("nocdrom", "true");
            }
        }
        apply_console_transport_prefs(&mut pf, duplicate_transport);
        crate::prefs::save_prefs(&prefs_path, &pf)?;
    }

    vms.push(new_profile.clone());
    if let Err(error) = save_manifest_checked(&vms) {
        if error.preserve_preparation() {
            // The library may already name the copy, so its files must stay.
            unpublished.0 = None;
        }
        return Err(error.into());
    }
    unpublished.0 = None;
    Ok(new_profile)
}

/// Removes a duplicate's folder unless it reached the library, so a failed copy (a full disk,
/// for example) does not leave gigabytes behind that no Mac owns.
struct UnpublishedCopy(Option<PathBuf>);

impl Drop for UnpublishedCopy {
    fn drop(&mut self) {
        if let Some(dir) = self.0.take() {
            let _ = fs::remove_dir_all(dir);
        }
    }
}

/// Refuse to duplicate a Mac while the host holds, or may hold, one of its disks.
///
/// Its image is then behind the host's folder or half written, and a copy without the disk
/// would carry snapshots that can never be restored. An interrupted transfer is settled first,
/// by the same reconciliation that attaching the disk uses.
fn settle_disks_for_duplicate(id: &str) -> Result<(), String> {
    let vm_dir = vm_dir_for(id);
    let profile = get_profile(id)?;
    if let Some(exchange) = profile.exchange_disk.as_deref() {
        crate::volumes::reconcile_native_recovery(&vm_dir, std::path::Path::new(exchange))?;
        crate::volumes::reconcile_native_recovery(&vm_dir, &vm_dir.join(".exchange.dsk.importing"))?;
    }
    for mut volume in profile.writable_volumes.into_iter().filter(|volume| !volume.session_only) {
        if crate::volumes::reconcile_native_recovery(&vm_dir, std::path::Path::new(&volume.path))? {
            volume.host_ownership_uncertain = false;
            replace_writable_volume(id, &volume)?;
        }
        let label = &volume.label;
        if volume.is_handed_over() {
            return Err(format!("“{label}” is open on this computer. Put it back first, then duplicate this Mac."));
        }
        if volume.has_retained_recovery() {
            return Err(format!("“{label}” has changes that are not back on the disk yet. Put them back or discard them first, then duplicate this Mac."));
        }
        if volume.host_ownership_uncertain {
            return Err(format!("macOS did not confirm that it released “{label}”. Quit SheepStation, detach the image in Disk Utility, then try again."));
        }
    }
    Ok(())
}

/// The writable volumes a duplicate can own: those whose image was copied into its bundle.
///
/// Left out: images outside the source bundle (one file would get two Macs) and session-only
/// disks. `settle_disks_for_duplicate` has already refused disks the host holds; leaving them
/// out here as well keeps a stale image from ever being presented as current. A left-out image
/// is removed from the copy.
fn duplicated_volumes(
    volumes: Vec<WritableVolume>,
    source_dir: &std::path::Path,
    dest_dir: &std::path::Path,
) -> Vec<WritableVolume> {
    volumes
        .into_iter()
        .filter_map(|mut volume| {
            let relative = std::path::Path::new(&volume.path).strip_prefix(source_dir).ok()?;
            if relative.components().any(|part| !matches!(part, std::path::Component::Normal(_))) {
                return None;
            }
            let copy = dest_dir.join(relative);
            if !fs::symlink_metadata(&copy).is_ok_and(|meta| meta.is_file()) {
                return None;
            }
            if volume.session_only || volume.is_handed_over() || volume.host_ownership_uncertain {
                let _ = fs::remove_file(&copy);
                return None;
            }
            volume.path = copy.to_string_lossy().into_owned();
            // Unsaved host changes stay with the source Mac, which still has their folder.
            volume.retained_handover_dir = None;
            volume.retained_baseline_sha256 = None;
            Some(volume)
        })
        .collect()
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

pub(crate) fn copy_dir_recursive(src: &std::path::Path, dst: &std::path::Path) -> std::io::Result<()> {    copy_dir_recursive_inner(src, dst, true)
}

pub(crate) fn copy_dir_recursive_inner(    src: &std::path::Path,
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
                    // Folders the host is working in belong to the source Mac's disks.
                    | "handover"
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

pub fn owned_newworld_disk(profile: &VmProfile) -> Result<PathBuf, String> {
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

pub(crate) fn allocated_bytes(path: &Path) -> Result<u64, String> {    let metadata =
        fs::metadata(path).map_err(|e| format!("Could not inspect {}: {}", path.display(), e))?;
    Ok(metadata.blocks().saturating_mul(512))
}

pub fn disk_sha256(path: &Path) -> Result<String, String> {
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

pub(crate) fn backups_dir(id: &str) -> PathBuf {    vm_dir_for(id).join("backups")
}

// Close-only release is essential when a transition descriptor is inherited:
// LOCK_UN on any duplicate would also release the still-running child's lease.
pub type StorageLock = crate::nvram_ownership::TransitionLease;

pub(crate) fn profile_image_references(profile: &VmProfile) -> Vec<&str> {    profile.disk_paths.iter().map(String::as_str)
        .chain(profile.system_disk.as_deref()).chain(profile.exchange_disk.as_deref())
        .chain(profile.writable_volumes.iter().map(|volume| volume.path.as_str())).collect()
}
pub(crate) fn require_reference_not_foreign_in(id: &str, path: &Path, profiles: &[VmProfile]) -> Result<(), String> {    let resolved = path.canonicalize().unwrap_or_else(|_| path.to_path_buf());
    for other in profiles.iter().filter(|other| other.id != id) {
        let bundle = vm_dir_for(&other.id);
        let bundle = bundle.canonicalize().unwrap_or(bundle);
        if resolved.starts_with(&bundle) {
            return Err(format!("This image belongs to Mac '{}'; copy or import it into this Mac before using it.", other.name));
        }
    }
    Ok(())
}
pub fn require_reference_not_foreign(id: &str, path: &Path) -> Result<(), String> {
    let profiles: ManifestSnapshot = crate::manifest_store::load(&manifest_path()).map_err(|e| e.to_string())?;
    require_reference_not_foreign_in(id, path, &profiles)
}

pub(crate) fn require_profile_references_local_in(profile: &VmProfile, profiles: &[VmProfile]) -> Result<(), String> {    for path in profile_image_references(profile) {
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
pub fn require_profile_references_local(profile: &VmProfile) -> Result<(), String> {
    let profiles: ManifestSnapshot = crate::manifest_store::load(&manifest_path()).map_err(|e| e.to_string())?;
    require_profile_references_local_in(profile, &profiles)
}

// The bundle lease alone says nothing about a caller-supplied external image.
// Admit only this profile's declared disk, then retain the actual inode flock
// through set_len/sync. This closes cross-profile resize while another concrete
// owner holds the image, including an immutable dependency outside VM bundles.
// An interrupted package install is settled first: recovery knows the disk only by its digest.
pub fn resize_declared_disk(id: &str, path: &Path, size_gb: f64) -> Result<(), String> {
    use std::os::fd::AsRawFd;
    use std::os::unix::fs::OpenOptionsExt;
    let storage = lock_storage(id)?;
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
    crate::package_install::recover_in_bundle(&profile, &vm_dir_for(id), &storage)?;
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
pub(crate) fn require_storage_admission(id: &str) -> Result<(), String> {
    require_plain_vm_id(id)?;
    crate::manifest_store::require_settled(&vm_library_dir())?;
    require_no_policy_marker(&vm_dir_for(id))?;
    let profiles: ManifestSnapshot = crate::manifest_store::load(&manifest_path()).map_err(|e| e.to_string())?;
    if let Some(profile) = profiles.iter().find(|profile| profile.id == id) {
        require_profile_references_local_in(profile, &profiles)?;
    }
    Ok(())
}
const STORAGE_NOT_LOCKED: &str = "Another storage transition is active or ownership cannot be validated: ";
/// Whether `detail` is [`lock_storage`] saying that somebody holds this Mac's storage now. That can
/// be the engine of an earlier run, which keeps the lease when the app ends without it. A lease
/// that failed for any other reason (a replaced or unreadable lock file) is not "busy".
pub fn storage_is_busy(detail: &str) -> bool {
    let held = std::io::Error::from_raw_os_error(libc::EWOULDBLOCK);
    detail.contains(&format!("{STORAGE_NOT_LOCKED}{held}"))
}
pub fn lock_storage(id: &str) -> Result<StorageLock, String> {
    require_plain_vm_id(id)?;
    require_storage_admission(id)?;
    let lease=StorageLock::acquire(&vm_dir_for(id)).map_err(|e|format!("{STORAGE_NOT_LOCKED}{e}"))?;
    #[cfg(any(test, feature = "test-support"))]
    TEST_STORAGE_ACQUIRED.with(|hook| {
        if let Some(hook) = hook.borrow_mut().take() { hook(); }
    });
    require_storage_admission(id)?;
    lease.validate_path().map_err(|e| e.to_string())?;
    Ok(lease)
}

pub(crate) fn lock_local_storage(id: &str) -> Result<crate::nvram_ownership::LocalStorageGuard, String> {
    require_plain_vm_id(id)?;
    require_storage_admission(id)?;
    let owner = crate::nvram_ownership::LocalStorageGuard::acquire(&vm_dir_for(id))
        .map_err(|e| format!("Another local storage operation is active or ownership cannot be validated: {e}"))?;
    #[cfg(any(test, feature = "test-support"))]
    TEST_STORAGE_ACQUIRED.with(|hook| {
        if let Some(hook) = hook.borrow_mut().take() { hook(); }
    });
    require_storage_admission(id)?;
    owner.validate().map_err(|e| e.to_string())?;
    Ok(owner)
}
#[cfg(any(test, feature = "test-support"))]
pub(crate) fn test_lock_local_storage(id: &str) -> Result<crate::nvram_ownership::LocalStorageGuard, String> {
    lock_local_storage(id)
}
#[cfg(any(test, feature = "test-support"))]
thread_local! {
    static TEST_STORAGE_ACQUIRED: std::cell::RefCell<Option<Box<dyn FnOnce()>>> = const { std::cell::RefCell::new(None) };
}
pub(crate) fn finish_local_storage<T>(owner: crate::nvram_ownership::LocalStorageGuard, outcome: Result<T, String>) -> Result<T, String> {    match (outcome, owner.finish()) {
        (Ok(value), Ok(())) => Ok(value),
        (Err(error), Ok(())) => Err(error),
        (Ok(_), Err(error)) => Err(format!("Storage operation completed; its published changes remain committed, but local storage release failed: {error}")),
        (Err(error), Err(release)) => Err(format!("{error}. Local storage release also failed: {release}")),
    }
}

pub fn find_host_tool(name: &str) -> Option<PathBuf> {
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


#[path = "vm/exchange.rs"]
mod exchange;
pub use exchange::*;

#[path = "vm/backups.rs"]
mod backups;
pub use backups::*;

#[path = "vm/spare.rs"]
mod spare;
pub use spare::*;

#[path = "vm/native_nvram_start.rs"]
mod native_nvram_start;
pub use native_nvram_start::*;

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


#[cfg(any(test, feature = "test-support"))]
pub fn write_test_script(path: &Path, body: &str) {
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

#[cfg(any(test, feature = "test-support"))]
pub mod test_fixtures;

#[cfg(test)]
#[path = "vm/tests.rs"]
mod tests;
