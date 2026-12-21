/**
 * Payload shapes for the Tauri command boundary.
 *
 * These mirror serde structs in src-tauri by hand: there is no codegen, so a change on either side
 * has to be made on both. Collected here (#814) so that a future ts-rs/specta adoption has one file
 * to target instead of a scattered set of declarations inside a 6,000-line module.
 *
 * Moved out of main.ts unchanged.
 */

export interface VmProfile {
  id: string;
  name: string;
  rom_path: string;
  /** Explicit override; absent means discover the selected boot volume. */
  rom_override?: string | null;
  media_rom?: {
    path: string; family: string; asset: string; sha256: string; md5: string;
    source_path: string; source_size: number; source_mtime_ns: number;
    filesystem: string; catalog_path: string;
    partition_index?: number | null;
    partition_offset_bytes?: number | null;
    partition_size_bytes?: number | null;
  } | null;
  ram_mb: number;
  disk_paths: string[];
  cd_path: string;
  screen: string;
  shared_disk_warning?: string | null;
  os_version?: string | null;
  os_target?: string | null;
  machine_target: "oldworld" | "newworld";
  /** Stable legacy key: true maps only to exact Ps, the supported ATI 3D command path. */
  ati_graphics: boolean;
  /** Explicit persisted graphics adapter identifier ("sheepstation", or optional canonical id). */
  graphics_adapter?: "default" | "rage128" | "r100" | "sheepstation" | string | null;
  /** Skip only the fresh-start graphics question; absent means ask each start. */
  graphics_choice_remembered?: boolean;
  /** Separate experimental R100 choice; the legacy Ps key must never migrate to it. */
  r100_graphics?: boolean;
  /** One-time exact-Ps product-default migration marker. */
  graphics_policy_version?: number;
  /** Per-adapter last confirmed `screen` geometry ("win/W/H" or "dga/W/H"). */
  graphics_adapter_screens?: Record<string, string> | null;
  /** Per-Mac opt-in to start in Seamless windowing mode (macOS); default false. */
  seamless?: boolean;
  /** Per-Mac opt-in for microphone capture (.AppleSoundInput) and preferred host device. */
  microphone_enabled?: boolean;
  microphone_device?: string | null;
  /** Per-Mac opt-in for camera capture (follow-up vdig) and preferred host device. */
  camera_enabled?: boolean;
  camera_device?: string | null;
  /** Absent means capability-detected Automatic; "cpu" is the compatibility override. */
  host_3d_backend?: "cpu" | null;
  /** Per-Mac NewWorld KeyLargo ATA/ATAPI transfer mode; absent means Automatic (emulator default). */
  disk_transfer_mode?: "dma" | "cd-dma" | "pio" | null;
  // Unset/null means "inherit the emulator's own default" (on). Only an explicit false
  // opt-out is pushed into the launch env.
  auto_confirm_repair?: boolean | null;
  /** Issue #13: open finished guest PDFs in Preview automatically after printing. */
  printer_open_preview?: boolean | null;
  unclassic?: { enabled: boolean } | null;
  /**
   * #2503/#3451: absent is Follow Mac OS (the default), true is On, false is Off. See
   * settings/guest-vm-choice.ts for what each one writes at launch.
   */
  guest_virtual_memory?: boolean | null;
  hosted_opengl?: boolean;
  /** #2871: Settings → Advanced → System architecture. Absent is Coherent Memory, the default. */
  system_architecture?: "newclassic" | null;
  /** Per-Mac Machine type (`auto`, `laptop`, `desktop`). Absent legacy manifests stay Desktop. */
  machine_type?: "auto" | "laptop" | "desktop" | null;
  /** #2871: the APFS snapshot taken before the latest New Classic session. Absent when there is none. */
  newclassic_snapshot?: { taken_at: string } | null;
  /** #2681: native NVRAM device bound at creation (experimental). Absent on every other Mac. */
  native_nvram_device?: string | null;
  /** #2681: explicit Remember PRAM settings Off; the device and its store are retained. */
  native_nvram_disabled?: boolean | null;
  /** Bundle-local host-timed recording; absent means no startup chime. */
  startup_sound?: string | null;
  startup_sound_name?: string | null;
  description?: string | null;
  created_at?: string | null;
  last_booted?: string | null;
  last_modified?: string | null;
  // Legacy combined-disk compatibility metadata. Native separate profiles use
  // storage_topology, installer_media, system_disk, and newworld_boot_role instead.
  installer_partition?: number | null;
  installed_partition?: number | null;
  active_boot_partition?: number | null;
  storage_topology?: string | null;
  installer_media?: string | null;
  system_disk?: string | null;
  runtime_optical_media?: string | null;
  exchange_disk?: string | null;
  exchange_disk_kind?: "managed-exchange" | "imported-image" | null;
  exchange_disk_import?: {
    source_path: string;
    source_sha256: string;
    logical_bytes: number;
    allocated_bytes: number;
    copy_method: string;
    volume: string;
    imported_at: string;
  } | null;
  /**
   * Writable volumes presented through the HLE .Disk driver (#1012). Absent on every VM
   * created before the feature; an empty list serialises away, so there is no migration.
   * Live state (mounted / not / cannot-measure) is NOT here -- it comes from
   * `get_writable_volumes`, because only the guest can answer it.
   */
  writable_volumes?: {
    path: string;
    kind: "work-disk" | "library" | "local";
    label: string;
    read_only: boolean;
    attach_at_start: boolean;
    handover_dir?: string | null;
    retained_handover_dir?: string | null;
    retained_baseline_sha256?: string | null;
    host_ownership_uncertain?: boolean;
    source_path?: string | null;
    source_sha256?: string | null;
    bytes: number;
    session_only?: boolean;
  }[];
  newworld_boot_role?: "installer" | "target-pending" | "target-failed" | "installed" | null;
  newworld_boot_detail?: string | null;
  system_disk_import?: {
    source_path: string;
    source_sha256: string;
    logical_bytes: number;
    allocated_bytes: number;
    copy_method: string;
    volume: string;
    imported_at: string;
  } | null;
  /** #2640: how a Fresh Install's disk was made. Absent on imports and pre-#2640 Macs. */
  system_disk_format?: "preformatted" | "blank" | null;
  /** Logical size SheepStation created the Fresh Install system disk at; absent on imports and older Macs. */
  system_disk_bytes?: number | null;
  /** #3769: last Guest Tools disc and component versions inserted into this Mac. */
  guest_tools_seen?: {
    disc_version: number;
    components: Record<string, number>;
  } | null;
  /** Guest-reported Guest Tools installation state from the in-guest handshake. */
  guest_tools_installed?: {
    disc_version?: number | null;
    cert_installed: boolean;
    tz_installed: boolean;
  } | null;
  /** User chose "Don't ask again for this Mac" on the first-run Guest Tools setup prompt. */
  guest_tools_prompt_dismissed?: boolean;
  /** #3814/#3815: per-profile console transport field (legacy `"novnc"` migrates to `"sdl3"` on backend load). */
  console_transport?: "sdl3" | null;
}

/** #2640: whether a Fresh Install from this installer will get a pre-formatted disk. */
export interface SystemDiskPreformatCheck {
  ready: boolean;
  reason: string | null;
}

export interface VmConsoleTransport {
  consoleTransport: "sdl3";
}

export interface WindowFrame {
  x: number;
  y: number;
  width: number;
  height: number;
  position_valid: boolean;
  fullscreen: boolean;
  display_width?: number | null;
  display_height?: number | null;
}

export type Sdl3ConsoleEvent =
  | { event: "close_requested"; seq: number }
  | { event: "resize_requested"; seq: number; width: number; height: number }
  | { event: "files_dropped"; seq: number; paths: string[] }
  | { event: "focus_changed"; seq: number; focused: boolean }
  | { event: "menu_action"; seq: number; action: string }
  | {
      event: "guest_settings_action";
      seq: number;
      kind: string;
      target: string;
      value?: boolean | null;
      value_str?: string | null;
    }
  | { event: "hibernate_requested"; seq: number }
  | { event: "guest_ready"; seq: number; ticks?: number }
  | { event: "guest_tools_installed"; seq: number; disc: number; cert: boolean; tz: boolean }
  | { event: "sleep_state"; seq: number; sleeping: boolean }
  | { event: "hang_state"; seq: number; hanging: boolean; reason: string };

export interface Sdl3ConsoleEventEnvelope {
  id: string;
  event: Sdl3ConsoleEvent;
}

/** Per-supervised-run evidence for the Guest Virtual Memory setting. */
export interface GuestVmRuntimeStatus {
  /** Supervisor launch identity; a reply from another run is discarded by the frontend. */
  runId: number;
  /**
   * An explicit `NS_M18_GUEST_VM_OFF=0` (On) was forwarded for this launch. False under Follow
   * Mac OS too, where the emulator's default may still be guest-controlled (#3451); `vmState`
   * is the authority once it arrives.
   */
  requested: boolean;
  /** NewSheep emitted its existing VM-shadow publication receipt. */
  observed: boolean;
  observation?: string | null;
  /**
   * #1897: the emulator's `[VM-STATE] state=` name for this run (`guest-controlled`, `hybrid`,
   * `switched-off` or the diagnostic `forced-zero`). The backend keeps only the name, so the
   * #3451 `source=default(...)` forms read the same as the older ones. `forced-zero` is not
   * "VM off" but the failed-VM state, with extensions disabled.
   */
  vmState?: string | null;
  /**
   * #3451: the emulator's startup `[VM-STATE] policy=` name (`guest-controlled` or `hybrid`),
   * printed before the first guest instruction and before StartVM emits `state=`. Used to
   * display pre-StartVM status cleanly instead of falling back to "Unknown".
   */
  vmPolicy?: string | null;
}

export interface BackupPlan {
  diskName: string;
  logicalBytes: number;
  allocatedBytes: number;
  availableBytes: number;
  worstCaseAdditionalBytes: number;
  safetyHeadroomBytes: number;
  requiresLargeConfirmation: boolean;
  canCompleteSafely: boolean;
  retentionCount: number;
}

export interface ImportPlan {
  diskName: string;
  volume: string;
  logicalBytes: number;
  allocatedBytes: number;
  availableBytes: number;
  worstCaseAdditionalBytes: number;
  safetyHeadroomBytes: number;
  requiresLargeConfirmation: boolean;
  canCompleteSafely: boolean;
}

export interface ExchangeDiskPlan {
  logicalBytes: number;
  availableBytes: number;
  safetyHeadroomBytes: number;
  canCompleteSafely: boolean;
  diskName: string;
  volume: string;
}

export interface DiskBackup {
  id: string;
  vmId: string;
  createdAt: string;
  diskFile: string;
  logicalBytes: number;
  allocatedBytes: number;
  copyMethod: string;
  reason: string;
  cleanupWarning?: string | null;
  newworldBootRole?: string | null;
}

export interface TargetSupport {
  available: boolean;
  romPath: string;
  detail: string;
}

export interface EmulatorStatus {
  found: boolean;
  path: string;
  detail: string;
  /** Which rule chose the engine (#2529): `bundled`, `chosen`, `environment` or `discovered`. */
  source?: string;
  /** Whether this app carries its own engine, so the UI can offer to return to it. */
  bundledAvailable?: boolean;
  /** Whether the engine carries the NewSheep marker (#2529). */
  identified?: boolean;
  /** Plain-language warning when it does not. Shown, never enforced. */
  warning?: string | null;
  /** Whether the engine was built with the SheepSSL bridge (`--with-sheepssl`, #3725). */
  sheepssl?: boolean;
  /** Whether that engine turns SheepSSL on for a Mac left on Automatic (#3757). */
  sheepsslAutomaticOn?: boolean;
  /** Whether the engine reads the per-Mac `sheepssl_simplify` pref (#47). */
  sheepsslSimplify?: boolean;
  /** Whether that engine simplifies pages for a Mac left on Automatic (#47). */
  sheepsslSimplifyAutomaticOn?: boolean;
  /** Whether the engine includes the in-process PDF printer (Issue #13). */
  printer?: boolean;
  /** Whether Ghostscript (`gs`) is available on this host for PDF conversion. */
  ghostscriptAvailable?: boolean;
  /** Where Ghostscript was found: `"system"`, `"managed"`, or `"none"`. */
  ghostscriptSource?: "system" | "managed" | "none" | string;
  /** Whether SheepStation's managed Ghostscript converter is installed on disk. */
  ghostscriptManagedInstalled?: boolean;
  /** Whether the bundled converter manifest has a pinned download for this host. */
  ghostscriptInstallerAvailable?: boolean;
  /** Version of the installed or available standalone Ghostscript converter. */
  ghostscriptVersion?: string;
  /** Expected download size in bytes for the standalone Ghostscript converter archive. */
  ghostscriptInstallerBytes?: number;
  /** Default host directory where finished PDFs/PS files are saved. */
  defaultPrinterDir?: string;
}

export interface RomInfo {
  valid: boolean;
  name: string;
  sha256: string;
  status: string;
}

export type ClassicSoftwareKind = "app" | "theme" | "control-panel" | "extension" | "link-out";
export type ClassicSoftwareSource = "publisher" | "internet-archive" | "macintosh-garden";

export interface ClassicSoftwareEntry {
  id: string;
  title: string;
  kind: ClassicSoftwareKind;
  credit: string;
  description: string;
  default_selected: boolean;
  license: string;
  size_bytes: number | null;
  source: ClassicSoftwareSource;
  url: string;
  selectable: boolean;
}

export interface MachineTypeStatus {
  configured: "auto" | "laptop" | "desktop";
  effectiveNextStart: "laptop" | "desktop";
  runningAs?: "laptop" | "desktop" | null;
  hostHasInternalBattery: boolean;
}

export interface SnapshotSummary {
  id: string;
  name?: string | null;
  path: string;
  snapshotUuid: string;
  snapshotDigest: string;
  createdUnixMs: number;
  ramSizeBytes: number;
  romVersion: string;
  profile: string;
  machineFormFactor: string;
  clockPolicyMode: string;
  macAddress: string;
  diskCount: number;
  writableDiskCount: number;
  graphicsAdapter?: string | null;
  graphicsCapabilityVersion?: number | null;
}

export interface AffectedVmSnapshots {
  vmId: string;
  vmName: string;
  snapshotCount: number;
  hasSuspendedState: boolean;
  mismatchedBuildIds: string[];
  unreadableCount: number;
}

export interface UpdateSnapshotImpact {
  blockingWarningRequired: boolean;
  affectedVms: AffectedVmSnapshots[];
  totalSnapshots: number;
  unreadableManifests: number;
}

export interface ReleaseManifest {
  schema: number;
  version: string;
  url: string;
  sha256: string;
  buildId?: string | null;
  notes?: string | null;
  sizeBytes?: number | null;
}

export interface HostMediaDevice {
  id: string;
  name: string;
  is_default: boolean;
}

export interface HostMediaDevicesSnapshot {
  mic_permission: string;
  camera_permission: string;
  microphones: HostMediaDevice[];
  cameras: HostMediaDevice[];
}

export interface MediaCaptureStatus {
  mic_enabled: boolean;
  mic_active: boolean;
  mic_device: string;
  camera_enabled: boolean;
  camera_active?: boolean;
  camera_device: string;
  restart_required?: boolean;
}
