//! Automated Rust -> TypeScript IPC schema & zero-drift verification (#98 6A).
//!
//! Zero external codegen crates are required: `#[cfg(test)]` compile-time destructuring pins
//! every Rust DTO struct/enum field and type, verifies 1:1 coverage of every command in
//! `main.rs`'s `silicon_sheep_invoke_handler!`, and generates `SheepStation/src/shared/ipc-types.ts`.
//! Regenerate on intentional IPC changes via:
//!   `NS_UPDATE_IPC_TYPES=1 cargo test --bin silicon-sheep ipc_codegen`

#[cfg(test)]
mod codegen {
    use std::collections::BTreeSet;
    use std::path::{Path, PathBuf};

    use crate::{
        acknowledgements::{ThirdPartyAcknowledgements, ThirdPartyManifest, ThirdPartyPackage},
        app_updater::{AffectedVmSnapshots, ReleaseManifest, UpdateSnapshotImpact},
        boot_admission::LaunchQueueState,
        commands::{
            menus::{MacMenuState, OpenMacWindow},
            staging::{CatalogEntry, CatalogResolution, ClassicSoftwareEntry},
            volumes::{
                SharedFolderRoot, SharedFolderSetting, WritableVolumeView, WritableVolumesStatus,
            },
        },
        error::{CommandError, CommandErrorCode},
        guest_tools::{ComponentStatus, GuestToolsStatus, InstalledGuestTools, SeenGuestTools},
        mac_pointer::MacPointerOpenResult,
        media_devices::{HostMediaDevice, HostMediaDevicesSnapshot},
        media_health::{
            MediaHealthIssue, MediaHealthIssueKind, MediaHealthStatus, MediaHealthSummary,
        },
        newclassic_snapshot::NewClassicSnapshot,
        nvram_reset::ResetResult,
        prefs::PrefEntry,
        ram_policy::{GuestVmPolicyDto, RamPolicyDto, RamSizeEligibilityDto, VmPoliciesDto},
        rpc_client::{MediaCaptureStatus, WindowFrame},
        sheepvm_import::{SheepvmImportResult, SheepvmInspectResult},
        shutdown_watch::ShutdownWatchView,
        snapshots::SnapshotSummary,
        software_update::{ScheduleOffer, ScheduleReceipt},
        supervisor::{
            EmulatorStatus, GuestVmRuntimeStatus, LibraryLocation, MachineTypeStatus,
            StagedCacheStatus, TargetSupport, VmConsoleTransport, VmInspectorState, VmLaunchInfo,
            VmLiveStats, VmSignal,
        },
        system_architecture::{
            ArchitectureChoiceDto, NewClassicSnapshotDto, SystemArchitecturePolicyDto,
        },
        unclassic_mac::Installation,
        unclassic_runtime::RuntimeStatus,
        vde_setup::{HostStatus as VdeHostStatus, LaunchReport as VdeLaunchReport},
        vm::{
            BackupPlan, ConsoleTransport, CreateVmRequest, DiskBackup, ExchangeDiskPlan,
            ExchangeTransfer, ImportPlan, MediaRom, RomInfo, SystemDiskImport,
            SystemDiskPreformatCheck, VmProfile, WritableVolume,
        },
        volumes::NameChange,
    };

    /// Compile-time field and type pinning for every exported IPC struct/enum.
    /// Any field added, removed, or retyped in Rust breaks compilation here immediately.
    #[allow(dead_code, unused_variables)]
    fn _pin_rust_ipc_shapes(
        media_rom: MediaRom,
        sys_import: SystemDiskImport,
        writable_vol: WritableVolume,
        seen_gt: SeenGuestTools,
        inst_gt: InstalledGuestTools,
        nc_snap: NewClassicSnapshot,
        unclassic_inst: Installation,
        transport: ConsoleTransport,
        vm_profile: VmProfile,
        preformat: SystemDiskPreformatCheck,
        vm_transport: VmConsoleTransport,
        window_frame: WindowFrame,
        vm_rt: GuestVmRuntimeStatus,
        backup_plan: BackupPlan,
        import_plan: ImportPlan,
        exchange_plan: ExchangeDiskPlan,
        disk_backup: DiskBackup,
        target_support: TargetSupport,
        emu_status: EmulatorStatus,
        rom_info: RomInfo,
        classic_entry: ClassicSoftwareEntry,
        machine_type: MachineTypeStatus,
        snap_summary: SnapshotSummary,
        affected_snaps: AffectedVmSnapshots,
        update_impact: UpdateSnapshotImpact,
        rel_manifest: ReleaseManifest,
        host_dev: HostMediaDevice,
        host_devs: HostMediaDevicesSnapshot,
        media_cap: MediaCaptureStatus,
        err_code: CommandErrorCode,
        cmd_err: CommandError,
        ram_size_dto: RamSizeEligibilityDto,
        guest_vm_dto: GuestVmPolicyDto,
        ram_policy_dto: RamPolicyDto,
        arch_choice_dto: ArchitectureChoiceDto,
        nc_snap_dto: NewClassicSnapshotDto,
        arch_policy_dto: SystemArchitecturePolicyDto,
        vm_policies_dto: VmPoliciesDto,
        create_req: CreateVmRequest,
        pref_entry: PrefEntry,
        media_health_status: MediaHealthStatus,
        media_issue_kind: MediaHealthIssueKind,
        media_issue: MediaHealthIssue,
        media_health: MediaHealthSummary,
        sched_offer: ScheduleOffer,
        sched_receipt: ScheduleReceipt,
        comp_status: ComponentStatus,
        gt_status: GuestToolsStatus,
        reset_res: ResetResult,
        mac_ptr: MacPointerOpenResult,
        inspect_res: SheepvmInspectResult,
        import_res: SheepvmImportResult,
        tp_pkg: ThirdPartyPackage,
        tp_manifest: ThirdPartyManifest,
        tp_ack: ThirdPartyAcknowledgements,
        sw_watch: ShutdownWatchView,
        lq_state: LaunchQueueState,
        ex_xfer: ExchangeTransfer,
        name_chg: NameChange,
        uc_rt: RuntimeStatus,
        wv_view: WritableVolumeView,
        wv_status: WritableVolumesStatus,
        sf_root: SharedFolderRoot,
        sf_setting: SharedFolderSetting,
        sc_status: StagedCacheStatus,
        lib_loc: LibraryLocation,
        cat_entry: CatalogEntry,
        cat_res: CatalogResolution,
        vm_live_stats: VmLiveStats,
        vm_signal: VmSignal,
        vm_inspector: VmInspectorState,
        vm_launch_info: VmLaunchInfo,
        vde_host: VdeHostStatus,
        vde_launch: VdeLaunchReport,
        open_mac_win: OpenMacWindow,
        mac_menu_state: MacMenuState,
    ) {
        let MediaRom {
            path: _, family: _, asset: _, sha256: _, md5: _, source_path: _, source_size: _,
            source_mtime_ns: _, filesystem: _, catalog_path: _, partition_index: _,
            partition_offset_bytes: _, partition_size_bytes: _,
        } = media_rom;
        let SystemDiskImport {
            source_path: _, source_sha256: _, logical_bytes: _, allocated_bytes: _,
            copy_method: _, volume: _, imported_at: _,
        } = sys_import;
        let WritableVolume {
            path: _, kind: _, label: _, read_only: _, attach_at_start: _, handover_dir: _,
            retained_handover_dir: _, retained_baseline_sha256: _, host_ownership_uncertain: _,
            source_path: _, source_sha256: _, bytes: _, session_only: _,
        } = writable_vol;
        let SeenGuestTools { disc_version: _, components: _ } = seen_gt;
        let InstalledGuestTools { disc_version: _, cert_installed: _, tz_installed: _ } = inst_gt;
        let NewClassicSnapshot { taken_at: _ } = nc_snap;
        let Installation { enabled: _, .. } = unclassic_inst;
        let ConsoleTransport::Sdl3 = transport;
        let VmProfile {
            id: _, name: _, rom_path: _, rom_override: _, media_rom: _, ram_mb: _, disk_paths: _,
            cd_path: _, screen: _, shared_disk_warning: _, os_version: _, os_target: _,
            machine_target: _, ati_graphics: _, graphics_adapter: _, graphics_choice_remembered: _,
            r100_graphics: _, graphics_policy_version: _, hosted_opengl: _,
            graphics_adapter_screens: _, seamless: _, microphone_enabled: _, microphone_device: _,
            camera_enabled: _, camera_device: _, host_3d_backend: _, disk_transfer_mode: _,
            auto_confirm_repair: _, printer_open_preview: _, guest_virtual_memory: _,
            system_architecture: _, machine_type: _, newclassic_snapshot: _, description: _,
            created_at: _, last_booted: _, last_modified: _, installer_partition: _,
            installed_partition: _, active_boot_partition: _, storage_topology: _,
            installer_media: _, system_disk: _, runtime_optical_media: _, exchange_disk: _,
            exchange_disk_kind: _, exchange_disk_import: _, newworld_boot_role: _,
            newworld_boot_detail: _, system_disk_import: _, system_disk_format: _,
            system_disk_bytes: _, unclassic: _, startup_sound: _, startup_sound_name: _,
            writable_volumes: _, native_nvram_device: _, native_nvram_disabled: _,
            guest_tools_seen: _, guest_tools_installed: _, guest_tools_prompt_dismissed: _,
            console_transport: _,
        } = vm_profile;
        let SystemDiskPreformatCheck { ready: _, reason: _ } = preformat;
        let VmConsoleTransport { console_transport: _ } = vm_transport;
        let WindowFrame {
            x: _, y: _, width: _, height: _, position_valid: _, fullscreen: _,
            display_width: _, display_height: _,
        } = window_frame;
        let GuestVmRuntimeStatus {
            run_id: _, requested: _, observed: _, observation: _, vm_state: _, vm_policy: _,
        } = vm_rt;
        let BackupPlan {
            disk_name: _, logical_bytes: _, allocated_bytes: _, available_bytes: _,
            worst_case_additional_bytes: _, safety_headroom_bytes: _,
            requires_large_confirmation: _, can_complete_safely: _, retention_count: _,
        } = backup_plan;
        let ImportPlan {
            disk_name: _, volume: _, logical_bytes: _, allocated_bytes: _, available_bytes: _,
            worst_case_additional_bytes: _, safety_headroom_bytes: _,
            requires_large_confirmation: _, can_complete_safely: _,
        } = import_plan;
        let ExchangeDiskPlan {
            logical_bytes: _, available_bytes: _, safety_headroom_bytes: _,
            can_complete_safely: _, disk_name: _, volume: _,
        } = exchange_plan;
        let DiskBackup {
            id: _, vm_id: _, vm_name: _, created_at: _, disk_file: _, logical_bytes: _,
            allocated_bytes: _, sha256: _, copy_method: _, reason: _, cleanup_warning: _,
            storage_topology: _, installer_partition: _, installed_partition: _,
            active_boot_partition: _, newworld_boot_role: _, hosted_opengl: _,
        } = disk_backup;
        let TargetSupport { available: _, rom_path: _, detail: _ } = target_support;
        let EmulatorStatus {
            found: _, path: _, detail: _, source: _, bundled_available: _, identified: _,
            warning: _, sheepssl: _, sheepssl_automatic_on: _, sheepssl_simplify: _,
            sheepssl_simplify_automatic_on: _, printer: _, ghostscript_available: _,
            ghostscript_source: _, ghostscript_managed_installed: _,
            ghostscript_installer_available: _, ghostscript_version: _,
            ghostscript_installer_bytes: _, default_printer_dir: _,
        } = emu_status;
        let RomInfo { valid: _, name: _, sha256: _, status: _ } = rom_info;
        let ClassicSoftwareEntry {
            id: _, title: _, kind: _, credit: _, description: _, default_selected: _,
            license: _, size_bytes: _, source: _, url: _, selectable: _,
        } = classic_entry;
        let MachineTypeStatus {
            configured: _, effective_next_start: _, running_as: _,
            host_has_internal_battery: _,
        } = machine_type;
        let SnapshotSummary {
            id: _, name: _, path: _, snapshot_uuid: _, snapshot_digest: _,
            created_unix_ms: _, ram_size_bytes: _, rom_version: _, profile: _,
            machine_form_factor: _, clock_policy_mode: _, mac_address: _, disk_count: _,
            writable_disk_count: _, graphics_adapter: _, graphics_capability_version: _,
        } = snap_summary;
        let AffectedVmSnapshots {
            vm_id: _, vm_name: _, snapshot_count: _, has_suspended_state: _,
            mismatched_build_ids: _, unreadable_count: _,
        } = affected_snaps;
        let UpdateSnapshotImpact {
            blocking_warning_required: _, affected_vms: _, total_snapshots: _,
            unreadable_manifests: _,
        } = update_impact;
        let ReleaseManifest {
            schema: _, version: _, url: _, sha256: _, build_id: _, notes: _, size_bytes: _,
        } = rel_manifest;
        let HostMediaDevice { id: _, name: _, is_default: _ } = host_dev;
        let HostMediaDevicesSnapshot {
            mic_permission: _, camera_permission: _, microphones: _, cameras: _,
        } = host_devs;
        let MediaCaptureStatus {
            mic_enabled: _, mic_active: _, mic_device: _, camera_enabled: _,
            camera_active: _, camera_device: _, restart_required: _,
        } = media_cap;
        match err_code {
            CommandErrorCode::EmulatorUnavailable
            | CommandErrorCode::Cancelled
            | CommandErrorCode::MacromanUnencodable
            | CommandErrorCode::AlreadyRunning
            | CommandErrorCode::NotRunning
            | CommandErrorCode::NotFound
            | CommandErrorCode::NotMounted
            | CommandErrorCode::Busy
            | CommandErrorCode::StorageTransitionActive
            | CommandErrorCode::OwnershipUncertain
            | CommandErrorCode::PolicyRefused
            | CommandErrorCode::PreflightFailed
            | CommandErrorCode::InvalidInput
            | CommandErrorCode::IoError
            | CommandErrorCode::RpcError
            | CommandErrorCode::Internal => {}
        }
        let CommandError { code: _, message: _ } = cmd_err;
        let RamSizeEligibilityDto {
            mb: _, available: _, unavailable_reason: _,
            requires_qualified_config: _, supports_vm_on: _,
        } = ram_size_dto;
        let GuestVmPolicyDto {
            choice: _, on_available: _, on_unavailable_reason: _, help_text: _,
        } = guest_vm_dto;
        let RamPolicyDto {
            sizes: _, base_unavailable_reason: _, help_text: _,
            requires_256_mb_for_arch_change: _, guest_vm: _,
        } = ram_policy_dto;
        let ArchitectureChoiceDto {
            value: _, title: _, badge: _, option_label: _, description: _,
            available: _, disabled_reason: _,
        } = arch_choice_dto;
        let NewClassicSnapshotDto {
            visible: _, can_revert: _, can_delete: _, taken_at: _,
        } = nc_snap_dto;
        let SystemArchitecturePolicyDto {
            visible: _, effective: _, choices: _, newclassic_unavailable_reason: _,
            requires_256_mb_for_change: _, snapshot: _,
        } = arch_policy_dto;
        let VmPoliciesDto { ram: _, architecture: _ } = vm_policies_dto;
        let CreateVmRequest {
            name: _, rom_path: _, rom_override: _, media_rom: _, ram_mb: _,
            disk_path: _, disk_mode: _, disk_size_gb: _, cd_path: _, screen: _,
            os_target: _, machine_target: _,
            target_disk_mode: _, target_disk_size_gb: _, target_disk_path: _,
            storage_topology: _, confirmed_full_copy: _, system_disk_gib: _,
            install_unclassic: _, native_nvram: _, sheepssl: _, machine_type: _,
        } = create_req;
        let PrefEntry { key: _, value: _, comment: _ } = pref_entry;
        match media_health_status {
            MediaHealthStatus::Healthy
            | MediaHealthStatus::Warning
            | MediaHealthStatus::Error => {}
        }
        match media_issue_kind {
            MediaHealthIssueKind::Missing
            | MediaHealthIssueKind::ReadOnly
            | MediaHealthIssueKind::Unwritable
            | MediaHealthIssueKind::Shared => {}
        }
        let MediaHealthIssue { kind: _, role: _, path: _, detail: _ } = media_issue;
        let MediaHealthSummary { status: _, issues: _ } = media_health;
        let ScheduleOffer { id: _, name: _, days: _, from: _ } = sched_offer;
        let ScheduleReceipt {
            schema: _, state: _, origin: _, updated_at: _, attempts: _, disk: _,
            before_record: _, after_record: _, before_schedule: _, after_schedule: _,
            after_sha256: _, detail: _, operation: _, operation_vm: _,
        } = sched_receipt;
        let ComponentStatus {
            id: _, name: _, version: _, description: _, folder: _, instructions: _,
            guide_url: _, applies: _, note: _, wizard_order: _, wizard_default: _,
            wizard_entry: _, wizard_mode: _,
        } = comp_status;
        let GuestToolsStatus {
            available: _, unavailable_reason: _, volume_name: _, disc_version: _,
            components: _, update_available: _, seen_disc_version: _,
            updated_components: _, holding_older_disc: _, installed_disc_version: _,
            cert_installed: _, tz_installed: _, tools_digest: _,
            unclassic_disk_attached: _,
        } = gt_status;
        let ResetResult { nonce: _, old_device: _, new_device: _, archive: _ } = reset_res;
        let MacPointerOpenResult {
            found: _, id: _, name: _, quarantined: _, warning: _, pointer_name: _,
        } = mac_ptr;
        let SheepvmInspectResult {
            path: _, suggested_name: _, already_in_library: _, existing_id: _,
            existing_name: _, machine_target: _, quarantined: _, quarantine_warning: _,
            in_bundle_files: _, external_files: _,
        } = inspect_res;
        let SheepvmImportResult {
            already_in_library: _, profile: _, quarantined: _, copied_files: _,
        } = import_res;
        let ThirdPartyPackage {
            name: _, version: _, licence: _, dir: _, files: _, override_licence: _,
        } = tp_pkg;
        let ThirdPartyManifest { schema: _, cargo_target: _, cargo: _, npm: _ } = tp_manifest;
        let ThirdPartyAcknowledgements {
            packaged: _, readme: _, manifest: _, warnings: _, fallback_message: _,
        } = tp_ack;
        let ShutdownWatchView {
            requested_at_ms: _, stall_after_ms: _, check_network_time: _,
            dialog_cleared: _, cause: _,
        } = sw_watch;
        let LaunchQueueState {
            waiting: _, purpose: _, reason: _, bound_s: _, max: _, timed_out: _,
            waiting_since_ms: _, failed: _, runtime_failed: _, restart_failed: _,
            exit_code: _, last_line: _, admitted: _,
        } = lq_state;
        let ExchangeTransfer {
            guest_name: _, host_path: _, bytes: _, sha256: _,
        } = ex_xfer;
        let NameChange { folder: _, from: _, to: _ } = name_chg;
        let RuntimeStatus {
            available: _, managed_installed: _, installer_available: _, version: _,
            license: _, license_url: _, source_url: _, installer_bytes: _, path: _,
            backend_krun_available: _, active_unclassic_mac: _,
        } = uc_rt;
        let WritableVolumeView {
            path: _, kind: _, label: _, read_only: _, attach_at_start: _,
            handed_over: _, handover_dir: _, retained_handover_dir: _, bytes: _,
            present: _, mount_state: _, host_window: _, drive: _, volume_name: _,
            session_only: _,
        } = wv_view;
        let WritableVolumesStatus {
            supported: _, reason: _, running: _, measured: _, driver_open: _, refnum: _,
            window_refusals: _, armed_at_launch: _, has_work_disk: _,
            work_disk_default_mb: _, work_disk_min_mb: _, work_disk_max_mb: _,
            volumes: _,
        } = wv_status;
        let SharedFolderRoot {
            path: _, label: _, read_only: _, live_mounted: _, cnid: _, open_handles: _,
        } = sf_root;
        let SharedFolderSetting { connected: _, path: _ } = sf_setting;
        let StagedCacheStatus { path: _, exists: _, entries: _, bytes: _, in_use: _ } = sc_status;
        let LibraryLocation { exists: _, path: _ } = lib_loc;
        let CatalogEntry { id: _, title: _, source: _, url: _, notes: _ } = cat_entry;
        match cat_res {
            CatalogResolution::Fetched { path: _, cached: _ } => {}
            CatalogResolution::Linkout { url: _, reason: _ } => {}
        }
        let VmLiveStats {
            timestamp: _, blocks: _, rate: _, compiled: _, jnk: _, jdr: _,
            jram: _, j2i: _, rss: _, cpu: _, warnings: _,
        } = vm_live_stats;
        let VmSignal { kind: _, payload: _ } = vm_signal;
        let VmInspectorState {
            stats: _, signals: _, log_tail: _, admission_timeout: _,
            snapshot_restore_refusal: _, ..
        } = vm_inspector;
        let VmLaunchInfo { launched_at_ms: _, run_id: _, unclassic_disk_attached: _ } = vm_launch_info;
        let VdeHostStatus { .. } = vde_host;
        let VdeLaunchReport { launch_id: _, .. } = vde_launch;
        let OpenMacWindow { label: _, title: _ } = open_mac_win;
        let MacMenuState {
            vm_name: _, running: _, snapshot_busy: _, can_restart: _,
            can_use_optical: _, has_disc: _, is_console: _, pointer_locked: _,
            is_mac_window: _, can_use_writable_volumes: _, has_work_disk: _,
            work_disk_on_the_mac: _, can_mark_installed: _, can_boot_installer: _,
            expert_mode: _, optical_reason: _, work_disk_reason: _,
            shared_folder_reason: _, open_macs: _,
        } = mac_menu_state;
    }

    #[cfg(feature = "ui-test")]
    fn _pin_ui_acceptance_identity(ui_ident: crate::acceptance_cli::UiAcceptanceIdentity) {
        let crate::acceptance_cli::UiAcceptanceIdentity { library: _, pid: _ } = ui_ident;
    }

    struct CommandDef {
        name: &'static str,
        args_ts: &'static str,
        result_ts: &'static str,
    }

    const IPC_COMMANDS: &[CommandDef] = &[
        CommandDef { name: "list_vms", args_ts: "void", result_ts: "VmProfile[]" },
        CommandDef { name: "get_vm_media_health", args_ts: "{ id: string }", result_ts: "MediaHealthSummary" },
        CommandDef { name: "software_update_offers", args_ts: "void", result_ts: "ScheduleOffer[]" },
        CommandDef { name: "apply_software_update_offer", args_ts: "{ id: string }", result_ts: "ScheduleReceipt" },
        CommandDef { name: "defer_software_update_offer", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "decline_software_update_offer", args_ts: "{ id: string }", result_ts: "ScheduleReceipt" },
        CommandDef { name: "get_vm_launch_times", args_ts: "void", result_ts: "Record<string, VmLaunchInfo>" },
        CommandDef { name: "get_machine_type_status", args_ts: "{ id: string }", result_ts: "MachineTypeStatus" },
        CommandDef { name: "get_guest_vm_runtime_status", args_ts: "{ id: string }", result_ts: "GuestVmRuntimeStatus | null" },
        CommandDef { name: "get_launch_queue_state", args_ts: "{ id: string }", result_ts: "LaunchQueueState | null" },
        CommandDef { name: "get_shutdown_watch", args_ts: "{ id: string }", result_ts: "ShutdownWatchView | null" },
        CommandDef { name: "get_launch_admission_timeout", args_ts: "{ id: string }", result_ts: "LaunchQueueState | null" },
        CommandDef { name: "library_load_error", args_ts: "void", result_ts: "string | null" },
        CommandDef { name: "open_printed_file", args_ts: "{ path: string }", result_ts: "void" },
        CommandDef { name: "reveal_printed_file", args_ts: "{ path: string }", result_ts: "void" },
        CommandDef { name: "list_host_printers", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "print_printed_file", args_ts: "{ path: string; printer: string }", result_ts: "void" },
        CommandDef { name: "install_pdf_converter", args_ts: "void", result_ts: "EmulatorStatus" },
        CommandDef { name: "remove_pdf_converter", args_ts: "void", result_ts: "EmulatorStatus" },
        CommandDef { name: "reveal_vm_library", args_ts: "void", result_ts: "void" },
        CommandDef { name: "library_location", args_ts: "void", result_ts: "LibraryLocation" },
        CommandDef { name: "native_system_disk_bytes", args_ts: "void", result_ts: "number" },
        CommandDef { name: "staged_cache_status", args_ts: "void", result_ts: "StagedCacheStatus" },
        CommandDef { name: "unclassic_runtime_status", args_ts: "void", result_ts: "UnclassicRuntimeStatus" },
        CommandDef { name: "install_unclassic_runtime", args_ts: "void", result_ts: "UnclassicRuntimeStatus" },
        CommandDef { name: "remove_unclassic_runtime", args_ts: "void", result_ts: "UnclassicRuntimeStatus" },
        CommandDef { name: "unclassic_availability", args_ts: "void", result_ts: "string" },
        CommandDef { name: "clear_staged_cache", args_ts: "void", result_ts: "StagedCacheStatus" },
        CommandDef { name: "reveal_staged_cache", args_ts: "void", result_ts: "void" },
        CommandDef { name: "get_developer_tools", args_ts: "void", result_ts: "boolean" },
        CommandDef { name: "sync_mac_menu", args_ts: "{ state: MacMenuState }", result_ts: "void" },
        CommandDef { name: "set_developer_tools", args_ts: "{ enabled: boolean }", result_ts: "void" },
        CommandDef { name: "take_pending_app_quit", args_ts: "void", result_ts: "boolean" },
        CommandDef { name: "get_quit_blocking_vm_ids", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "confirm_app_quit", args_ts: "{ force: boolean }", result_ts: "void" },
        CommandDef { name: "disk_size_gb", args_ts: "{ path: string }", result_ts: "number" },
        CommandDef { name: "create_vm", args_ts: "{ request: CreateVmRequest }", result_ts: "VmProfile" },
        CommandDef { name: "delete_vm", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "duplicate_vm", args_ts: "{ id: string; newName: string }", result_ts: "VmProfile" },
        CommandDef { name: "mark_vm_installed", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "boot_native_installer_again", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "locate_native_installer", args_ts: "{ id: string; path: string }", result_ts: "VmProfile" },
        CommandDef { name: "verify_rom", args_ts: "{ path: string }", result_ts: "RomInfo" },
        CommandDef { name: "set_newworld_rom_override", args_ts: "{ id: string; path: string | null }", result_ts: "VmProfile" },
        CommandDef { name: "get_target_support", args_ts: "{ target: string }", result_ts: "TargetSupport" },
        CommandDef { name: "get_ram_policy", args_ts: "{ id: string }", result_ts: "RamPolicyDto" },
        CommandDef { name: "get_system_architecture_policy", args_ts: "{ id: string; isRunning?: boolean | null }", result_ts: "SystemArchitecturePolicyDto" },
        CommandDef { name: "get_vm_policies", args_ts: "{ id: string; isRunning?: boolean | null }", result_ts: "VmPoliciesDto" },
        CommandDef { name: "get_faq", args_ts: "void", result_ts: "string" },
        CommandDef { name: "get_third_party_acknowledgements", args_ts: "void", result_ts: "ThirdPartyAcknowledgements" },
        CommandDef { name: "preflight_newworld_media", args_ts: "{ path: string; romOverride?: string | null; systemDiskGib?: number | null }", result_ts: "string" },
        CommandDef { name: "check_system_disk_preformat", args_ts: "{ path: string }", result_ts: "SystemDiskPreformatCheck" },
        CommandDef { name: "native_system_disk_choices", args_ts: "void", result_ts: "number[]" },
        CommandDef { name: "check_native_system_disk_capacity", args_ts: "{ gib: number }", result_ts: "string" },
        CommandDef { name: "preflight_newworld_system_disk", args_ts: "{ path: string; romOverride?: string | null }", result_ts: "ImportPlan" },
        CommandDef { name: "stage_software", args_ts: "{ operationId: string; path: string; volumeName?: string | null; allowFile?: boolean | null }", result_ts: "string" },
        CommandDef { name: "begin_software_operation", args_ts: "{ operationId: string }", result_ts: "void" },
        CommandDef { name: "cancel_software_operation", args_ts: "{ operationId: string }", result_ts: "boolean" },
        CommandDef { name: "close_software_cancellation", args_ts: "{ operationId: string }", result_ts: "boolean" },
        CommandDef { name: "finish_software_operation", args_ts: "{ operationId: string }", result_ts: "void" },
        CommandDef { name: "list_catalog", args_ts: "void", result_ts: "CatalogEntry[]" },
        CommandDef { name: "list_classic_software", args_ts: "void", result_ts: "ClassicSoftwareEntry[]" },
        CommandDef { name: "stage_classic_software", args_ts: "{ operationId: string; ids: string[] }", result_ts: "string" },
        CommandDef { name: "list_host_runs", args_ts: "void", result_ts: "unknown" },
        CommandDef { name: "resolve_catalog_entry", args_ts: "{ operationId: string; id: string }", result_ts: "CatalogResolution" },
        CommandDef { name: "insert_runtime_optical", args_ts: "{ id: string; path: string }", result_ts: "VmProfile" },
        CommandDef { name: "eject_runtime_optical", args_ts: "{ id: string; force?: boolean | null }", result_ts: "VmProfile" },
        CommandDef { name: "guest_tools_status", args_ts: "{ id: string }", result_ts: "GuestToolsStatus" },
        CommandDef { name: "insert_guest_tools", args_ts: "{ id: string; expectedRunId?: number | null }", result_ts: "VmProfile" },
        CommandDef { name: "set_guest_tools_prompt_dismissed", args_ts: "{ id: string; dismissed: boolean }", result_ts: "VmProfile" },
        CommandDef { name: "get_writable_volumes", args_ts: "{ id: string }", result_ts: "WritableVolumesStatus" },
        CommandDef { name: "resolve_writable_volume_path", args_ts: "{ path: string }", result_ts: "string" },
        CommandDef { name: "create_work_disk", args_ts: "{ id: string; name: string; sizeMb: number }", result_ts: "VmProfile" },
        CommandDef { name: "attach_library_volume", args_ts: "{ id: string; title: string; stagedPath: string; readOnly: boolean; attachAtStart: boolean; sessionOnly?: boolean | null }", result_ts: "VmProfile" },
        CommandDef { name: "attach_classic_software_volume", args_ts: "{ id: string; stagedPath: string; label?: string | null }", result_ts: "VmProfile" },
        CommandDef { name: "attach_local_writable_volume", args_ts: "{ id: string; sourcePath: string; readOnly: boolean; attachAtStart: boolean }", result_ts: "VmProfile" },
        CommandDef { name: "attach_writable_volume", args_ts: "{ id: string; path: string }", result_ts: "VmProfile" },
        CommandDef { name: "detach_writable_volume", args_ts: "{ id: string; path: string }", result_ts: "VmProfile" },
        CommandDef { name: "forget_writable_volume", args_ts: "{ id: string; path: string; deleteFile: boolean }", result_ts: "VmProfile" },
        CommandDef { name: "discard_retained_handover", args_ts: "{ id: string; path: string }", result_ts: "void" },
        CommandDef { name: "drop_files_on_volume", args_ts: "{ id: string; path: string; files: string[]; applyRenames?: boolean | null }", result_ts: "unknown" },
        CommandDef { name: "preview_drop_name_changes", args_ts: "{ files: string[] }", result_ts: "NameChange[]" },
        CommandDef { name: "preview_put_back_name_changes", args_ts: "{ folder: string }", result_ts: "NameChange[]" },
        CommandDef { name: "apply_put_back_name_changes", args_ts: "{ id: string; folder: string }", result_ts: "NameChange[]" },
        CommandDef { name: "hand_over_volume", args_ts: "{ id: string; path: string; opener?: unknown }", result_ts: "unknown" },
        CommandDef { name: "put_volume_back", args_ts: "{ id: string; path: string; allowDelete?: boolean | null; applyRenames?: boolean | null }", result_ts: "unknown" },
        CommandDef { name: "retry_retained_put_back", args_ts: "{ id: string; path: string; allowDelete?: boolean | null; applyRenames?: boolean | null }", result_ts: "unknown" },
        CommandDef { name: "reveal_volume_folder", args_ts: "{ folder: string }", result_ts: "void" },
        CommandDef { name: "get_exchange_disk_plan", args_ts: "{ id: string }", result_ts: "ExchangeDiskPlan" },
        CommandDef { name: "create_exchange_disk", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "get_removable_disk_import_plan", args_ts: "{ id: string; path: string }", result_ts: "ImportPlan" },
        CommandDef { name: "import_removable_disk", args_ts: "{ id: string; path: string; confirmedFullCopy: boolean }", result_ts: "VmProfile" },
        CommandDef { name: "reconnect_removable_disk", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "disconnect_exchange_disk", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "import_exchange_file", args_ts: "{ id: string; path: string }", result_ts: "ExchangeTransfer" },
        CommandDef { name: "export_exchange_file", args_ts: "{ id: string; guestName: string; destination: string }", result_ts: "ExchangeTransfer" },
        CommandDef { name: "set_newworld_media", args_ts: "{ id: string; path: string }", result_ts: "void" },
        CommandDef { name: "get_vm_prefs", args_ts: "{ id: string }", result_ts: "PrefEntry[]" },
        CommandDef { name: "get_vde_host_status", args_ts: "{ id: string; displayed: string }", result_ts: "VdeHostStatus | null" },
        CommandDef { name: "get_vde_launch_report", args_ts: "{ id: string }", result_ts: "VdeLaunchReport | null" },
        CommandDef { name: "update_vm_setting", args_ts: "{ id: string; key: string; value: string }", result_ts: "void" },
        CommandDef { name: "choose_start_graphics", args_ts: "{ id: string; adapter: string; remember: boolean }", result_ts: "void" },
        CommandDef { name: "reset_native_nvram", args_ts: "{ id: string }", result_ts: "ResetResult" },
        CommandDef { name: "set_startup_sound", args_ts: "{ id: string; path: string | null }", result_ts: "VmProfile" },
        CommandDef { name: "use_default_startup_sound", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "guest_depot", args_ts: "{ id: string; action: string }", result_ts: "unknown" },
        CommandDef { name: "guest_services_status", args_ts: "{ id: string; action?: string | null; token?: string | null; folder?: string | null }", result_ts: "unknown" },
        CommandDef { name: "set_shared_folder", args_ts: "{ id: string; path: string | null }", result_ts: "SharedFolderSetting" },
        CommandDef { name: "list_shared_folder_roots", args_ts: "{ id: string }", result_ts: "SharedFolderRoot[]" },
        CommandDef { name: "add_shared_folder_root", args_ts: "{ id: string; path: string; label?: string | null; readOnly: boolean }", result_ts: "SharedFolderRoot" },
        CommandDef { name: "remove_shared_folder_root", args_ts: "{ id: string; path: string }", result_ts: "void" },
        CommandDef { name: "add_vm_disk", args_ts: "{ id: string; path: string; isCdrom: boolean }", result_ts: "void" },
        CommandDef { name: "resize_disk", args_ts: "{ id: string; path: string; sizeGb: number }", result_ts: "void" },
        CommandDef { name: "remove_vm_disk", args_ts: "{ id: string; index: number }", result_ts: "void" },
        CommandDef { name: "launch_vm", args_ts: "{ id: string; envVars?: Record<string, string> | null; skipUnclassicDisk?: boolean | null }", result_ts: "number" },
        CommandDef { name: "show_vm_window", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "hide_vm_window", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "request_guest_shutdown", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "request_guest_restart", args_ts: "{ id: string }", result_ts: "number" },
        CommandDef { name: "force_stop_vm", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "get_running_vms", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "check_emulator_status", args_ts: "void", result_ts: "EmulatorStatus" },
        CommandDef { name: "set_emulator_binary_path", args_ts: "{ path: string }", result_ts: "EmulatorStatus" },
        CommandDef { name: "use_bundled_emulator", args_ts: "void", result_ts: "EmulatorStatus" },
        CommandDef { name: "import_from_prefs", args_ts: "{ prefsPath: string; name: string }", result_ts: "VmProfile" },
        CommandDef { name: "get_vm_screenshot", args_ts: "{ id: string }", result_ts: "string | null" },
        CommandDef { name: "capture_vm_console_screenshot", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "get_vm_console_transport", args_ts: "{ id: string }", result_ts: "VmConsoleTransport" },
        CommandDef { name: "set_vm_window_title", args_ts: "{ id: string; title: string }", result_ts: "void" },
        CommandDef { name: "set_vm_host_audio_quiet", args_ts: "{ id: string; quiet: boolean }", result_ts: "void" },
        CommandDef { name: "set_vm_sleep", args_ts: "{ id: string; sleeping: boolean }", result_ts: "boolean" },
        CommandDef { name: "get_vm_sleep", args_ts: "{ id: string }", result_ts: "boolean" },
        CommandDef { name: "get_sleeping_vms", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "save_vm_snapshot", args_ts: "{ id: string; name?: string | null }", result_ts: "SnapshotSummary" },
        CommandDef { name: "suspend_vm_to_disk", args_ts: "{ id: string }", result_ts: "SnapshotSummary" },
        CommandDef { name: "list_vm_snapshots", args_ts: "{ id: string }", result_ts: "SnapshotSummary[]" },
        CommandDef { name: "restore_vm_snapshot", args_ts: "{ id: string; snapshotId: string; resyncRtc?: boolean | null }", result_ts: "VmProfile" },
        CommandDef { name: "delete_vm_snapshot", args_ts: "{ id: string; snapshotId: string }", result_ts: "void" },
        CommandDef { name: "assess_update_snapshot_impact", args_ts: "void", result_ts: "UpdateSnapshotImpact" },
        CommandDef { name: "get_vm_window_frame", args_ts: "{ id: string }", result_ts: "WindowFrame" },
        CommandDef { name: "set_vm_window_frame", args_ts: "{ id: string; x?: number | null; y?: number | null; width?: number | null; height?: number | null; fullscreen?: boolean | null }", result_ts: "WindowFrame" },
        CommandDef { name: "set_vm_fullscreen", args_ts: "{ id: string; fullscreen: boolean }", result_ts: "WindowFrame" },
        CommandDef { name: "set_vm_seamless", args_ts: "{ id: string; want?: boolean | null }", result_ts: "boolean" },
        CommandDef { name: "get_vm_seamless", args_ts: "{ id: string }", result_ts: "boolean" },
        CommandDef { name: "list_host_media_devices", args_ts: "void", result_ts: "HostMediaDevicesSnapshot" },
        CommandDef { name: "request_media_permission", args_ts: "{ kind: string }", result_ts: "string" },
        CommandDef { name: "set_vm_media_capture", args_ts: "{ id: string; micEnabled: boolean; micDevice?: string | null; cameraEnabled: boolean; cameraDevice?: string | null }", result_ts: "MediaCaptureStatus" },
        CommandDef { name: "get_vm_media_capture", args_ts: "{ id: string }", result_ts: "MediaCaptureStatus" },
        CommandDef { name: "sync_vm_sdl3_chrome", args_ts: "{ id: string; stateJson: string }", result_ts: "void" },
        CommandDef { name: "activate_host_app_macos", args_ts: "void", result_ts: "void" },
        CommandDef { name: "raise_vm_window", args_ts: "{ id: string; activationToken?: string | null }", result_ts: "void" },
        CommandDef { name: "get_vm_inspector", args_ts: "{ id: string }", result_ts: "VmInspectorState" },
        CommandDef { name: "rpc_set_input_lockout", args_ts: "{ id: string; enabled: boolean }", result_ts: "void" },
        CommandDef { name: "rpc_set_mouse_grab", args_ts: "{ id: string; enabled: boolean }", result_ts: "void" },
        CommandDef { name: "rpc_set_frameskip", args_ts: "{ id: string; value: number }", result_ts: "void" },
        CommandDef { name: "rpc_set_cpu_speed", args_ts: "{ id: string; percent: number }", result_ts: "void" },
        CommandDef { name: "rpc_display_resize", args_ts: "{ id: string; width: number; height: number; reset: boolean; confirm: boolean }", result_ts: "string" },
        CommandDef { name: "rpc_get_stats", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_dump_registers", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_read_memory", args_ts: "{ id: string; addr: number; len: number }", result_ts: "number[]" },
        CommandDef { name: "rpc_ui_snapshot", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_profile", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_fallbacks", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_timing", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_opcode_mix", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_heatmap", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "read_file_contents", args_ts: "{ path: string }", result_ts: "string" },
        CommandDef { name: "save_profile_session", args_ts: "{ session: string }", result_ts: "string" },
        CommandDef { name: "generate_bug_report", args_ts: "{ id: string; screenshotBase64?: string | null }", result_ts: "string" },
        CommandDef { name: "open_vm_logs_folder", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "reveal_vm_in_finder", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "get_vm_backup_plan", args_ts: "{ id: string }", result_ts: "BackupPlan" },
        CommandDef { name: "list_vm_backups", args_ts: "{ id: string }", result_ts: "DiskBackup[]" },
        CommandDef { name: "backup_vm_disk", args_ts: "{ id: string; confirmedFullCopy: boolean }", result_ts: "DiskBackup" },
        CommandDef { name: "restore_vm_backup", args_ts: "{ id: string; backupId: string }", result_ts: "string" },
        CommandDef { name: "revert_newclassic_snapshot", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "delete_newclassic_snapshot", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "clear_quarantine", args_ts: "void", result_ts: "string" },
        CommandDef { name: "check_quarantine", args_ts: "void", result_ts: "boolean" },
        CommandDef { name: "export_mac_pointer", args_ts: "{ id: string; path: string }", result_ts: "string" },
        CommandDef { name: "open_mac_pointer", args_ts: "{ path: string }", result_ts: "MacPointerOpenResult" },
        CommandDef { name: "inspect_sheepvm_bundle", args_ts: "{ path: string }", result_ts: "SheepvmInspectResult" },
        CommandDef { name: "import_sheepvm_bundle", args_ts: "{ path: string; name?: string | null; allowQuarantined?: boolean | null }", result_ts: "SheepvmImportResult" },
        CommandDef { name: "check_file_quarantine", args_ts: "{ path: string }", result_ts: "boolean" },
        CommandDef { name: "take_pending_open_paths", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "ui_acceptance_identity", args_ts: "void", result_ts: "UiAcceptanceIdentity" },
        CommandDef { name: "ui_test_send_sdl3_pointer", args_ts: "{ id: string; x: number; y: number }", result_ts: "void" },
        CommandDef { name: "ui_test_send_sdl3_button", args_ts: "{ id: string; button: number; down: boolean }", result_ts: "void" },
        CommandDef { name: "ui_test_send_sdl3_key", args_ts: "{ id: string; macKeycode: number; down: boolean }", result_ts: "void" },
    ];

    pub fn render_ipc_types_ts() -> String {
        let mut out = String::from(
            r#"// @generated by SheepStation/src-tauri/src/ipc_codegen.rs — DO NOT EDIT BY HAND.
// Regenerate after changing Rust IPC structs/commands with:
//   NS_UPDATE_IPC_TYPES=1 cargo test --bin silicon-sheep ipc_codegen

import { invoke } from "@tauri-apps/api/core";

export type CommandErrorCode =
  | "emulator_unavailable"
  | "cancelled"
  | "macroman_unencodable"
  | "already_running"
  | "not_running"
  | "not_found"
  | "not_mounted"
  | "busy"
  | "storage_transition_active"
  | "ownership_uncertain"
  | "policy_refused"
  | "preflight_failed"
  | "invalid_input"
  | "io_error"
  | "rpc_error"
  | "internal";

export interface CommandError {
  code: CommandErrorCode;
  message: string;
}

export interface RamSizeEligibilityDto {
  mb: number;
  available: boolean;
  unavailableReason?: string | null;
  requiresQualifiedConfig: boolean;
  supportsVmOn: boolean;
}

export interface GuestVmPolicyDto {
  choice: "auto" | "on" | "off" | string;
  onAvailable: boolean;
  onUnavailableReason?: string | null;
  helpText: string;
}

export interface RamPolicyDto {
  sizes: RamSizeEligibilityDto[];
  baseUnavailableReason?: string | null;
  helpText: string;
  requires256MbForArchChange: boolean;
  guestVm: GuestVmPolicyDto;
}

export interface ArchitectureChoiceDto {
  value: "coherent" | "newclassic" | string;
  title: string;
  badge: string;
  optionLabel: string;
  description: string;
  available: boolean;
  disabledReason?: string | null;
}

export interface NewClassicSnapshotDto {
  visible: boolean;
  canRevert: boolean;
  canDelete: boolean;
  takenAt?: string | null;
}

export interface SystemArchitecturePolicyDto {
  visible: boolean;
  effective: "coherent" | "newclassic" | string;
  choices: ArchitectureChoiceDto[];
  newclassicUnavailableReason?: string | null;
  requires256MbForChange: boolean;
  snapshot: NewClassicSnapshotDto;
}

export interface VmPoliciesDto {
  ram: RamPolicyDto;
  architecture: SystemArchitecturePolicyDto;
}

export interface MediaRom {
  path: string;
  family: string;
  asset: string;
  sha256: string;
  md5: string;
  source_path: string;
  source_size: number;
  source_mtime_ns: number;
  filesystem: string;
  catalog_path: string;
  partition_index?: number | null;
  partition_offset_bytes?: number | null;
  partition_size_bytes?: number | null;
}

export interface SystemDiskImport {
  source_path: string;
  source_sha256: string;
  logical_bytes: number;
  allocated_bytes: number;
  copy_method: string;
  volume: string;
  imported_at: string;
}

export interface WritableVolume {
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
}

export interface VmProfile {
  id: string;
  name: string;
  rom_path: string;
  rom_override?: string | null;
  media_rom?: MediaRom | null;
  ram_mb: number;
  disk_paths: string[];
  cd_path: string;
  screen: string;
  shared_disk_warning?: string | null;
  os_version?: string | null;
  os_target?: string | null;
  machine_target: "oldworld" | "newworld";
  ati_graphics: boolean;
  graphics_adapter?: "default" | "rage128" | "r100" | "sheepstation" | string | null;
  graphics_choice_remembered?: boolean;
  r100_graphics?: boolean;
  graphics_policy_version?: number;
  graphics_adapter_screens?: Record<string, string> | null;
  seamless?: boolean;
  microphone_enabled?: boolean;
  microphone_device?: string | null;
  camera_enabled?: boolean;
  camera_device?: string | null;
  host_3d_backend?: "cpu" | null;
  disk_transfer_mode?: "dma" | "cd-dma" | "pio" | null;
  auto_confirm_repair?: boolean | null;
  printer_open_preview?: boolean | null;
  unclassic?: { enabled: boolean } | null;
  guest_virtual_memory?: boolean | null;
  hosted_opengl?: boolean;
  system_architecture?: "newclassic" | null;
  machine_type?: "auto" | "laptop" | "desktop" | null;
  newclassic_snapshot?: { taken_at: string } | null;
  native_nvram_device?: string | null;
  native_nvram_disabled?: boolean | null;
  startup_sound?: string | null;
  startup_sound_name?: string | null;
  description?: string | null;
  created_at?: string | null;
  last_booted?: string | null;
  last_modified?: string | null;
  installer_partition?: number | null;
  installed_partition?: number | null;
  active_boot_partition?: number | null;
  storage_topology?: string | null;
  installer_media?: string | null;
  system_disk?: string | null;
  runtime_optical_media?: string | null;
  exchange_disk?: string | null;
  exchange_disk_kind?: "managed-exchange" | "imported-image" | null;
  exchange_disk_import?: SystemDiskImport | null;
  writable_volumes?: WritableVolume[];
  newworld_boot_role?: "installer" | "target-pending" | "target-failed" | "installed" | null;
  newworld_boot_detail?: string | null;
  system_disk_import?: SystemDiskImport | null;
  system_disk_format?: "preformatted" | "blank" | null;
  system_disk_bytes?: number | null;
  guest_tools_seen?: {
    disc_version: number;
    components: Record<string, number>;
  } | null;
  guest_tools_installed?: {
    disc_version?: number | null;
    cert_installed: boolean;
    tz_installed: boolean;
  } | null;
  guest_tools_prompt_dismissed?: boolean;
  console_transport?: "sdl3" | null;
}

export interface CreateVmRequest {
  name: string;
  rom_path: string;
  rom_override?: string;
  media_rom?: MediaRom | null;
  ram_mb: number;
  disk_path: string;
  disk_mode: string;
  disk_size_gb: number;
  cd_path: string;
  screen: string;
  os_target?: string | null;
  machine_target?: string;
  target_disk_mode?: string;
  target_disk_size_gb?: number;
  target_disk_path?: string;
  storage_topology?: string;
  confirmed_full_copy?: boolean;
  system_disk_gib?: number | null;
  install_unclassic?: boolean;
  native_nvram?: boolean | null;
  sheepssl?: string | null;
  machine_type?: string | null;
}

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

export interface GuestVmRuntimeStatus {
  runId: number;
  requested: boolean;
  observed: boolean;
  observation?: string | null;
  vmState?: string | null;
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
  vmName?: string;
  createdAt: string;
  diskFile: string;
  logicalBytes: number;
  allocatedBytes: number;
  sha256?: string;
  copyMethod: string;
  reason: string;
  cleanupWarning?: string | null;
  storageTopology?: string | null;
  installerPartition?: number | null;
  installedPartition?: number | null;
  activeBootPartition?: number | null;
  newworldBootRole?: string | null;
  hostedOpengl?: boolean;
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
  source?: string;
  bundledAvailable?: boolean;
  identified?: boolean;
  warning?: string | null;
  sheepssl?: boolean;
  sheepsslAutomaticOn?: boolean;
  sheepsslSimplify?: boolean;
  sheepsslSimplifyAutomaticOn?: boolean;
  printer?: boolean;
  ghostscriptAvailable?: boolean;
  ghostscriptSource?: "system" | "managed" | "none" | string;
  ghostscriptManagedInstalled?: boolean;
  ghostscriptInstallerAvailable?: boolean;
  ghostscriptVersion?: string;
  ghostscriptInstallerBytes?: number;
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

export interface PrefEntry {
  key: string;
  value: string;
  comment: string | null;
}

export type MediaHealthStatus = "healthy" | "warning" | "error";
export type MediaHealthIssueKind = "missing" | "read-only" | "unwritable" | "shared";

export interface MediaHealthIssue {
  kind: MediaHealthIssueKind;
  role: string;
  path: string;
  detail: string;
}

export interface MediaHealthSummary {
  status: MediaHealthStatus;
  issues: MediaHealthIssue[];
}

export interface ScheduleOffer {
  id: string;
  name: string;
  days: string[];
  from: string;
}

export interface ScheduleReceipt {
  schema: number;
  state: string;
  origin: string;
  updatedAt: string;
  attempts: number;
  disk?: string | null;
  beforeRecord?: string | null;
  afterRecord?: string | null;
  beforeSchedule?: string | null;
  afterSchedule?: string | null;
  afterSha256?: string | null;
  detail?: string | null;
  operation?: unknown;
  operationVm?: string | null;
}

export interface ComponentStatus {
  id: string;
  name: string;
  version: number;
  description: string;
  folder: string;
  instructions: string | null;
  guideUrl: string | null;
  applies: boolean | null;
  note: string | null;
  wizardOrder?: number | null;
  wizardDefault?: boolean | null;
  wizardEntry?: string | null;
  wizardMode?: string | null;
}

export interface GuestToolsStatus {
  available: boolean;
  unavailableReason: string | null;
  volumeName: string;
  discVersion: number;
  components: ComponentStatus[];
  updateAvailable: boolean;
  seenDiscVersion: number | null;
  updatedComponents: string[];
  holdingOlderDisc: boolean;
  installedDiscVersion: number | null;
  certInstalled: boolean;
  tzInstalled: boolean;
  toolsDigest?: string;
  unclassicDiskAttached: boolean;
}

export interface ResetResult {
  nonce: string;
  oldDevice: string;
  newDevice: string;
  archive: string;
}

export interface MacPointerOpenResult {
  found: boolean;
  id: string;
  name: string;
  quarantined: boolean;
  warning: string | null;
  pointerName: string | null;
}

export interface SheepvmInspectResult {
  path: string;
  suggestedName: string;
  alreadyInLibrary: boolean;
  existingId: string | null;
  existingName: string | null;
  machineTarget: string;
  quarantined: boolean;
  quarantineWarning: string | null;
  inBundleFiles: string[];
  externalFiles: string[];
}

export interface SheepvmImportResult {
  alreadyInLibrary: boolean;
  profile: VmProfile;
  quarantined: boolean;
  copiedFiles: number;
}

export interface ThirdPartyPackage {
  name: string;
  version: string;
  licence: string | null;
  dir: string | null;
  files: string[];
  overrideLicence: string | null;
}

export interface ThirdPartyManifest {
  schema: number | null;
  cargoTarget: string | null;
  cargo: ThirdPartyPackage[];
  npm: ThirdPartyPackage[];
}

export interface ThirdPartyAcknowledgements {
  packaged: boolean;
  readme: string | null;
  manifest: ThirdPartyManifest | null;
  warnings: string[];
  fallbackMessage: string | null;
}

export interface ShutdownWatchView {
  requestedAtMs: number;
  stallAfterMs: number;
  checkNetworkTime: boolean;
  dialogCleared: boolean;
  cause: "software-update" | "unknown" | string;
}

export interface LaunchQueueState {
  waiting: boolean;
  purpose: string | null;
  reason: string | null;
  boundS: number | null;
  max: number | null;
  timedOut: boolean;
  waitingSinceMs: number | null;
  failed: boolean;
  runtimeFailed: boolean;
  restartFailed: boolean;
  exitCode: number | null;
  lastLine: string | null;
}

export interface ExchangeTransfer {
  guestName: string;
  hostPath: string;
  bytes: number;
  sha256: string;
}

export interface NameChange {
  folder: string;
  from: string;
  to: string;
}

export interface UnclassicRuntimeStatus {
  available: boolean;
  managedInstalled: boolean;
  installerAvailable: boolean;
  version: string;
  license: string;
  licenseUrl: string;
  sourceUrl: string;
  installerBytes: number;
  path: string | null;
  backendKrunAvailable: boolean;
  activeUnclassicMac: boolean;
}

export interface WritableVolumeView {
  path: string;
  kind: string;
  label: string;
  readOnly: boolean;
  attachAtStart: boolean;
  handedOver: boolean;
  handoverDir: string | null;
  retainedHandoverDir: string | null;
  bytes: number;
  present: boolean;
  mountState: string;
  hostWindow: boolean;
  drive: number;
  volumeName: string;
  sessionOnly: boolean;
}

export interface WritableVolumesStatus {
  supported: boolean;
  reason: string | null;
  running: boolean;
  measured: boolean;
  driverOpen: boolean;
  refnum: number;
  windowRefusals: number;
  armedAtLaunch: boolean;
  hasWorkDisk: boolean;
  workDiskDefaultMb: number;
  workDiskMinMb: number;
  workDiskMaxMb: number;
  volumes: WritableVolumeView[];
}

export interface SharedFolderRoot {
  path: string;
  label: string | null;
  readOnly: boolean;
  liveMounted: boolean;
  cnid: number | null;
  openHandles: number;
}

export interface SharedFolderSetting {
  connected: boolean;
  path: string | null;
}

export interface StagedCacheStatus {
  path: string;
  exists: boolean;
  entries: number;
  bytes: number;
  inUse: number;
}

export interface LibraryLocation {
  exists: boolean;
  path: string;
}

export interface CatalogEntry {
  id: string;
  title: string;
  source: string;
  url: string;
  notes: string;
}

export type CatalogResolution =
  | { kind: "fetched"; path: string; cached: boolean }
  | { kind: "linkout"; url: string; reason: string };

export interface VmLiveStats {
  timestamp: string;
  blocks: string;
  rate: string;
  compiled: string;
  jnk: string;
  jdr: string;
  jram: string;
  j2i: string;
  rss: string;
  cpu: string;
  warnings: string;
}

export interface VmSignal {
  kind: string;
  payload: string;
}

export interface VmInspectorState {
  stats: VmLiveStats;
  signals: VmSignal[];
  log_tail: string[];
  admission_timeout: LaunchQueueState | null;
  snapshot_restore_refusal: string | null;
}

export interface VmLaunchInfo {
  launchedAtMs: number;
  runId: number;
  unclassicDiskAttached: boolean;
}

export interface VdeHostStatus {
  helperFound: boolean;
  socketFound: boolean | null;
}

export interface VdeLaunchReport {
  launchId: number;
  detail: string | null;
}

export interface OpenMacWindow {
  label: string;
  title: string;
}

export interface MacMenuState {
  vmName: string | null;
  running: boolean;
  snapshotBusy?: boolean;
  canRestart?: boolean;
  canUseOptical: boolean;
  hasDisc: boolean;
  isConsole: boolean;
  pointerLocked?: boolean;
  isMacWindow?: boolean;
  canUseWritableVolumes?: boolean;
  hasWorkDisk?: boolean;
  workDiskOnTheMac?: boolean;
  canMarkInstalled?: boolean;
  canBootInstaller?: boolean;
  expertMode?: boolean;
  opticalReason?: string | null;
  workDiskReason?: string | null;
  sharedFolderReason?: string | null;
  openMacs?: OpenMacWindow[];
}

export interface UiAcceptanceIdentity {
  library: string;
  pid: number;
}

export interface IpcCommandMap {
"#,
        );

        for cmd in IPC_COMMANDS {
            out.push_str(&format!(
                "  {name}: {{ args: {args}; result: {res} }};\n",
                name = cmd.name,
                args = cmd.args_ts,
                res = cmd.result_ts
            ));
        }

        out.push_str(
            r#"}

export type IpcCommandName = keyof IpcCommandMap;
export type IpcCommandArgs<K extends IpcCommandName> = IpcCommandMap[K]["args"];
export type IpcCommandResult<K extends IpcCommandName> = IpcCommandMap[K]["result"];

export function invokeIpc<K extends IpcCommandName>(
  command: K,
  ...args: IpcCommandArgs<K> extends void ? [] : [args: IpcCommandArgs<K>]
): Promise<IpcCommandResult<K>> {
  return args.length === 0
    ? invoke<IpcCommandResult<K>>(command)
    : invoke<IpcCommandResult<K>>(command, args[0] as Record<string, unknown>);
}
"#,
        );

        out
    }

    fn repo_app_root() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR"))
            .parent()
            .expect("src-tauri parent")
            .to_path_buf()
    }

    fn parse_handler_commands_from_main_rs(main_rs_src: &str) -> BTreeSet<String> {
        let macro_start = main_rs_src
            .find("macro_rules! silicon_sheep_invoke_handler")
            .expect("silicon_sheep_invoke_handler macro in main.rs");
        let handler_start = main_rs_src[macro_start..]
            .find("tauri::generate_handler![")
            .map(|rel| macro_start + rel + "tauri::generate_handler![".len())
            .expect("generate_handler! in silicon_sheep_invoke_handler");
        let handler_end = main_rs_src[handler_start..]
            .find("$(, $extra)*")
            .map(|rel| handler_start + rel)
            .expect("$(, $extra)* in silicon_sheep_invoke_handler");

        let mut names = BTreeSet::new();
        for raw in main_rs_src[handler_start..handler_end].lines() {
            let token = raw.trim().trim_end_matches(',').trim();
            if token.is_empty() || token.starts_with("//") {
                continue;
            }
            let cmd = token.rsplit("::").next().unwrap_or(token).to_string();
            names.insert(cmd);
        }

        // Include ui-test feature commands passed to `silicon_sheep_invoke_handler![...]` in main()
        if let Some(ui_idx) = main_rs_src.find("#[cfg(feature = \"ui-test\")]\n    let builder = builder.invoke_handler(silicon_sheep_invoke_handler![") {
            let after = &main_rs_src[ui_idx..];
            let open = after.find("silicon_sheep_invoke_handler![").unwrap() + "silicon_sheep_invoke_handler![".len();
            let close = after[open..].find("]);").unwrap() + open;
            for raw in after[open..close].lines() {
                let token = raw.trim().trim_end_matches(',').trim();
                if token.is_empty() || token.starts_with("//") {
                    continue;
                }
                let cmd = token.rsplit("::").next().unwrap_or(token).to_string();
                names.insert(cmd);
            }
        }
        names
    }

    #[test]
    fn main_rs_commands_match_ipc_command_map() {
        let main_rs_path = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/main.rs");
        let main_rs_src = std::fs::read_to_string(&main_rs_path).unwrap();
        let registered = parse_handler_commands_from_main_rs(&main_rs_src);
        let mapped: BTreeSet<String> = IPC_COMMANDS.iter().map(|c| c.name.to_string()).collect();

        let missing: Vec<_> = registered.difference(&mapped).cloned().collect();
        let extra: Vec<_> = mapped.difference(&registered).cloned().collect();
        assert!(
            missing.is_empty() && extra.is_empty(),
            "IPC_COMMANDS drift vs main.rs handler:\n  missing from IPC_COMMANDS: {missing:?}\n  extra in IPC_COMMANDS: {extra:?}"
        );
    }

    #[test]
    fn generated_ipc_types_ts_has_zero_drift() {
        let ts_path = repo_app_root().join("src/shared/ipc-types.ts");
        let generated = render_ipc_types_ts();
        if std::env::var_os("NS_UPDATE_IPC_TYPES").is_some() {
            std::fs::write(&ts_path, &generated).unwrap();
        }
        let on_disk = std::fs::read_to_string(&ts_path).unwrap_or_default();
        if on_disk != generated {
            panic!(
                "{} is out of date with Rust IPC codegen.\n\
                 Regenerate with: NS_UPDATE_IPC_TYPES=1 cargo test --bin silicon-sheep ipc_codegen",
                ts_path.display()
            );
        }
    }
}
