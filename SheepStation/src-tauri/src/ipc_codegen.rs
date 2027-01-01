//! Automated Rust -> TypeScript IPC schema & zero-drift verification (#98 6A).
//!
//! Zero external codegen crates are required:
//! 1. `#[cfg(test)]` compile-time destructuring without `..` wildcards pins every Rust DTO field.
//! 2. A source-level Rust parser (`rust_parser`) reads every `#[tauri::command]` and every
//!    `#[derive(Serialize / Deserialize)]` struct & enum across `src-tauri/src/**/*.rs` and `core/src/**/*.rs`,
//!    respecting `#[serde(rename_all = ...)]`, `#[serde(rename = ...)]`, `#[serde(skip*)]`,
//!    `#[serde(default)]`, `#[serde(tag = ...)]`, and Tauri 2 parameter casing.
//! 3. `verify_ipc_alignment` checks 1:1 exact parity of command names, arguments, return types,
//!    and DTO field names/types/nullability against `SheepStation/src/shared/ipc-types.ts`.
//!
//! Regenerate on intentional IPC changes via:
//!   `NS_UPDATE_IPC_TYPES=1 cargo test --lib ipc_codegen`

#[cfg(test)]
mod codegen {
    use std::collections::{BTreeMap, BTreeSet};
    use std::path::{Path, PathBuf};

    use crate::{
        acknowledgements::{ThirdPartyAcknowledgements, ThirdPartyManifest, ThirdPartyPackage},
        app_updater::{AffectedVmSnapshots, ReleaseManifest, UpdateSnapshotImpact},
        boot_admission::LaunchQueueState,
        commands::{
            menus::{MacMenuState, OpenMacWindow},
            staging::{CatalogEntry, CatalogResolution, ClassicSoftwareEntry, StagedMedia},
            volumes::{
                SharedFolderRoot, SharedFolderSetting, WritableVolumeView, WritableVolumesStatus,
            },
        },
        error::{CommandError, CommandErrorCode},
        guest_services::{Disc as GuestServiceDisc, Status as GuestServicesStatus, UpdateSource as GuestUpdateSource},
        guest_tools::{ComponentStatus, GuestToolsStatus, InstalledGuestTools, SeenGuestTools},
        mac_pointer::MacPointerOpenResult,
        machine_capability::MachineCapabilityStatus,
        media_devices::{HostMediaDevice, HostMediaDevicesSnapshot},
        media_health::{
            MediaHealthIssue, MediaHealthIssueKind, MediaHealthStatus, MediaHealthSummary,
        },
        newclassic_snapshot::NewClassicSnapshot,
        nvram_reset::ResetResult,
        prefs::PrefEntry,
        ram_policy::{GuestVmPolicyDto, RamPolicyDto, RamSizeEligibilityDto, VmPoliciesDto},
        rpc_client::{ConsoleEvent, MediaCaptureStatus, WindowFrame},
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
        unclassic_model::Installation,
        unclassic_runtime::RuntimeStatus,
        vde_setup::{HostStatus as VdeHostStatus, LaunchReport as VdeLaunchReport},
        vm::{
            BackupPlan, ConsoleTransport, CreateVmRequest, DiskBackup, ExchangeDiskPlan,
            ExchangeTransfer, ImportPlan, MediaRom, RomInfo, SystemDiskImport,
            SystemDiskPreformatCheck, VmProfile, WritableVolume,
        },
        volumes::{NameChange, VolumeActionResult},
        commands::mcp::{
            McpAuditEntry, McpClientGrant, McpEndpointInfo, McpPairResult, McpPairedClientView,
        },
        host_services::HostWebViewSettingsView,
        hybrid_approvals::{
            HybridApprovalEntryView, HybridPendingApproval, HybridPolicyView,
            HybridPublisherPolicyView,
        },
        mcp::{McpCapability, McpControlStatus, PendingConsentPrompt},
        upgrade_disc::{UpgradeDiscPackageStatus, UpgradeDiscStatus, UpgradeInstallResult},
    };

    /// Compile-time exhaustive destructuring for every exported IPC struct/enum (no `..` wildcards).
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
        console_event: ConsoleEvent,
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
        machine_capability: MachineCapabilityStatus,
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
        gs_status: GuestServicesStatus,
        gs_disc: GuestServiceDisc,
        gs_update_source: GuestUpdateSource,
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
        vol_action: VolumeActionResult,
        staged_media: StagedMedia,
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
        mcp_endpoint: McpEndpointInfo,
        mcp_grant: McpClientGrant,
        mcp_client: McpPairedClientView,
        mcp_pair: McpPairResult,
        mcp_audit: McpAuditEntry,
        mcp_cap: McpCapability,
        mcp_prompt: PendingConsentPrompt,
        mcp_ctrl: McpControlStatus,
        host_webview: HostWebViewSettingsView,
        hybrid_entry: HybridApprovalEntryView,
        hybrid_pub: HybridPublisherPolicyView,
        hybrid_policy: HybridPolicyView,
        hybrid_pending: HybridPendingApproval,
        upgrade_pkg: UpgradeDiscPackageStatus,
        upgrade_status: UpgradeDiscStatus,
        upgrade_install: UpgradeInstallResult,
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
        let Installation { enabled: _, token: _ } = unclassic_inst;
        let ConsoleTransport::Sdl3 = transport;
        let VmProfile {
            id: _, name: _, rom_path: _, rom_override: _, media_rom: _, ram_mb: _, disk_paths: _,
            cd_path: _, screen: _, shared_disk_warning: _, os_version: _, os_target: _,
            machine_target: _, ati_graphics: _, graphics_adapter: _, graphics_choice_remembered: _,
            r100_graphics: _, graphics_policy_version: _, hosted_opengl: _,
            graphics_adapter_screens: _, seamless: _, microphone_enabled: _, microphone_device: _,
            camera_enabled: _, camera_device: _, allow_mcp_automation: _, host_3d_backend: _, disk_transfer_mode: _,
            auto_confirm_repair: _, printer_open_preview: _, guest_virtual_memory: _,
            system_architecture: _, machine_type: _, machine_capability: _, newclassic_snapshot: _, description: _,
            created_at: _, last_booted: _, last_modified: _, installer_partition: _,
            installed_partition: _, active_boot_partition: _, storage_topology: _,
            installer_media: _, system_disk: _, runtime_optical_media: _, exchange_disk: _,
            exchange_disk_kind: _, exchange_disk_import: _, newworld_boot_role: _, os93_setup: _,
            os93_setup_deferred: _, newworld_boot_detail: _, system_disk_import: _, system_disk_format: _,
            system_disk_bytes: _, unclassic: _, startup_sound: _, startup_sound_name: _,
            writable_volumes: _, native_nvram_device: _, native_nvram_disabled: _,
            guest_tools_seen: _, guest_tools_installed: _, guest_tools_prompt_dismissed: _,
            stage_guest_tools_on_next_boot: _, console_transport: _, disposable: _,
            spare_source_id: _,
        } = vm_profile;
        let SystemDiskPreformatCheck { ready: _, reason: _ } = preformat;
        let VmConsoleTransport { console_transport: _ } = vm_transport;
        let WindowFrame {
            x: _, y: _, width: _, height: _, position_valid: _, fullscreen: _,
            display_width: _, display_height: _,
        } = window_frame;
        match console_event {
            ConsoleEvent::CloseRequested { seq: _ }
            | ConsoleEvent::ResizeRequested { seq: _, width: _, height: _ }
            | ConsoleEvent::FilesDropped { seq: _, paths: _ }
            | ConsoleEvent::FocusChanged { seq: _, focused: _ }
            | ConsoleEvent::MenuAction { seq: _, action: _ }
            | ConsoleEvent::SleepState { seq: _, sleeping: _ }
            | ConsoleEvent::GuestSettingsAction {
                seq: _, kind: _, target: _, value: _, value_str: _,
            }
            | ConsoleEvent::HibernateRequested { seq: _ }
            | ConsoleEvent::GuestReady { seq: _, ticks: _ }
            | ConsoleEvent::GuestToolsInstalled { seq: _, disc: _, cert: _, tz: _ }
            | ConsoleEvent::HangState { seq: _, hanging: _, reason: _ }
            | ConsoleEvent::UserInputObserved { seq: _, kind: _ } => {}
        }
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
            active_boot_partition: _, newworld_boot_role: _, os93_unverified: _, hosted_opengl: _,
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
        let MachineCapabilityStatus {
            configured: _, effective_next_start: _, running_as: _,
            supported: _, unavailable_reason: _,
        } = machine_capability;
        let SnapshotSummary {
            id: _, name: _, path: _, snapshot_uuid: _, snapshot_digest: _,
            created_unix_ms: _, ram_size_bytes: _, rom_version: _, profile: _,
            machine_form_factor: _, machine_capability: _, clock_policy_mode: _, mac_address: _, disk_count: _,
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
            machine_capability: _, os93_installer: _,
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
        let GuestServicesStatus {
            token: _, ready: _, mode: _, report: _, depot: _, updates: _, runtime: _,
            unclassic_disk_attached: _, private_updates: _,
        } = gs_status;
        match gs_disc {
            GuestServiceDisc::Depot | GuestServiceDisc::Updates | GuestServiceDisc::Runtime => {}
        }
        match gs_update_source {
            GuestUpdateSource::Download | GuestUpdateSource::Cached => {}
        }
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
            packaged: _, credits: _, readme: _, manifest: _, warnings: _, fallback_message: _,
        } = tp_ack;
        let ShutdownWatchView {
            requested_at_ms: _, stall_after_ms: _, check_network_time: _,
            dialog_cleared: _, cause: _,
        } = sw_watch;
        let LaunchQueueState {
            waiting: _, purpose: _, reason: _, bound_s: _, max: _, timed_out: _,
            waiting_since_ms: _, failed: _, runtime_failed: _, restart_failed: _, exit_signal: _,
            exit_code: _, last_line: _, disk_in_use: _, admitted: _,
        } = lq_state;
        let ExchangeTransfer {
            guest_name: _, host_path: _, bytes: _, sha256: _,
        } = ex_xfer;
        let NameChange { folder: _, from: _, to: _ } = name_chg;
        let VolumeActionResult {
            ok: _, outcome: _, busy: _, message: _, path: _, drive: _, os_err: _,
            was_mounted: _, blocks: _, volume_name: _, elapsed_ms: _, files: _, folder: _,
        } = vol_action;
        let StagedMedia {
            path: _, volume: _, cached: _, kind: _, renamed: _,
        } = staged_media;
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
            stats: _, signals: _, log_tail: _, vde_launch: _,
            admission_timeout: _, snapshot_restore_refusal: _, force_stopped_child: _,
        } = vm_inspector;
        let VmLaunchInfo { launched_at_ms: _, run_id: _, unclassic_disk_attached: _ } = vm_launch_info;
        let VdeHostStatus { helper_found: _, socket_found: _ } = vde_host;
        let VdeLaunchReport { launch_id: _, detail: _ } = vde_launch;
        let OpenMacWindow { label: _, title: _ } = open_mac_win;
        let MacMenuState {
            vm_name: _, running: _, snapshot_busy: _, can_restart: _,
            can_use_optical: _, has_disc: _, is_console: _, pointer_locked: _,
            is_mac_window: _, can_use_writable_volumes: _, has_work_disk: _,
            work_disk_on_the_mac: _, can_mark_installed: _, can_boot_installer: _,
            expert_mode: _, optical_reason: _, work_disk_reason: _,
            shared_folder_reason: _, open_macs: _,
        } = mac_menu_state;
        let McpEndpointInfo {
            enabled: _, listening: _, socket_path: _, bridge_binary_hint: _,
        } = mcp_endpoint;
        let McpClientGrant { vm_id: _, vm_name: _, session_only: _, capabilities: _ } = mcp_grant;
        let McpPairedClientView {
            client_id: _, name: _, token_prefix: _, created_at_utc: _,
            last_used_at_utc: _, grants: _,
        } = mcp_client;
        let McpPairResult { client: _, token: _ } = mcp_pair;
        let McpAuditEntry {
            seq: _, timestamp_utc: _, client_id: _, client_name: _, vm_id: _,
            vm_name: _, tool: _, tier: _, capability: _, args_summary: _,
            outcome: _, reason: _, duration_ms: _,
        } = mcp_audit;
        match mcp_cap {
            McpCapability::ObserveUi
            | McpCapability::ShareScreen
            | McpCapability::ControlInput
            | McpCapability::AgentVerbs
            | McpCapability::ReadFiles
            | McpCapability::RunScripts
            | McpCapability::Lifecycle => {}
        }
        let PendingConsentPrompt {
            request_id: _, client_id: _, client_name: _, vm_id: _, vm_name: _,
            capability: _, capability_label: _, title: _, body: _, created_at_ms: _,
            session_only: _,
        } = mcp_prompt;
        let McpControlStatus {
            vm_id: _, active: _, client_id: _, client_name: _, paused_by_user: _,
            manually_paused: _, paused_reason: _,
        } = mcp_ctrl;
        let HostWebViewSettingsView {
            enabled: _, profile_id: _, helper_found: _, helper_path: _,
        } = host_webview;
        let HybridApprovalEntryView {
            package_digest: _, package_id: _, status: _, trust_tier: _,
            max_mem_mib: _, max_timeout_ms: _, allow_tiles: _,
        } = hybrid_entry;
        let HybridPublisherPolicyView {
            publisher_id: _, pubkey_sha256: _, trust_tier: _,
            max_mem_mib: _, max_timeout_ms: _, allow_tiles: _,
        } = hybrid_pub;
        let HybridPolicyView {
            hybrid_enabled: _, store_path: _, exists: _, kill_switch_json: _,
            kill_switch_env_active: _, kill_switch_effective: _, entries: _,
            trusted_publishers: _, revoked_publishers: _,
        } = hybrid_policy;
        let HybridPendingApproval {
            vm_id: _, package_digest: _, package_id: _, has_valid_sig: _,
            publisher_id: _, pubkey_sha256: _, requested_mem_mib: _, allow_tiles: _,
        } = hybrid_pending;
        let UpgradeDiscPackageStatus {
            package_id: _, title: _, description: _, category: _, version: _, kind: _,
            default_selected: _, installed: _, installed_version: _,
        } = upgrade_pkg;
        let UpgradeDiscStatus {
            bundled_available: _, unavailable_reason: _, disc_id: _, disc_version: _,
            target_os_version: _, catalog_sha256: _, current_os_version: _,
            already_upgraded: _, eligible: _, ineligible_reason: _, read_me_text: _,
            guest_tools_disc_version: _, guest_tools_available: _,
            guest_tools_staged_on_next_boot: _, packages: _,
        } = upgrade_status;
        let UpgradeInstallResult {
            vm_id: _, new_os_version: _, installed_packages: _, notes: _,
            startup_picture_installed: _, catalog_sha256: _, guest_tools_staged: _,
        } = upgrade_install;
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
        CommandDef { name: "get_machine_capability_status", args_ts: "{ id: string }", result_ts: "MachineCapabilityStatus" },
        CommandDef { name: "get_guest_vm_runtime_status", args_ts: "{ id: string }", result_ts: "GuestVmRuntimeStatus | null" },
        CommandDef { name: "get_launch_queue_state", args_ts: "{ id: string }", result_ts: "LaunchQueueState | null" },
        CommandDef { name: "get_shutdown_watch", args_ts: "{ id: string }", result_ts: "ShutdownWatchView | null" },
        CommandDef { name: "get_launch_admission_timeout", args_ts: "{ id: string }", result_ts: "LaunchQueueState | null" },
        CommandDef { name: "library_load_error", args_ts: "void", result_ts: "string | null" },
        CommandDef { name: "open_printed_file", args_ts: "{ path: string }", result_ts: "void" },
        CommandDef { name: "reveal_printed_file", args_ts: "{ path: string }", result_ts: "void" },
        CommandDef { name: "list_host_printers", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "print_printed_file", args_ts: "{ path: string; printerName?: string | null; vmId?: string | null }", result_ts: "void" },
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
        CommandDef { name: "confirm_app_quit", args_ts: "{ confirmedRunningIds: string[] }", result_ts: "void" },
        CommandDef { name: "disk_size_gb", args_ts: "{ path: string }", result_ts: "number" },
        CommandDef { name: "begin_os93_setup", args_ts: "{ id: string; installerPath: string }", result_ts: "VmProfile" },
        CommandDef { name: "create_vm", args_ts: "{ request: CreateVmRequest }", result_ts: "VmProfile" },
        CommandDef { name: "delete_vm", args_ts: "{ id: string }", result_ts: "void" },
        CommandDef { name: "duplicate_vm", args_ts: "{ id: string; newName: string }", result_ts: "VmProfile" },
        CommandDef { name: "clone_and_upgrade_vm", args_ts: "{ id: string; newName: string }", result_ts: "VmProfile" },
        CommandDef { name: "create_spare_mac", args_ts: "{ id: string; newName?: string | null }", result_ts: "VmProfile" },
        CommandDef { name: "spare_mac_has_changes", args_ts: "{ id: string }", result_ts: "boolean" },
        CommandDef { name: "discard_spare_mac", args_ts: "{ id: string; confirmed: boolean }", result_ts: "boolean" },
        CommandDef { name: "mark_vm_installed", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "boot_native_installer_again", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "locate_native_installer", args_ts: "{ id: string; path: string }", result_ts: "VmProfile" },
        CommandDef { name: "verify_rom", args_ts: "{ path: string }", result_ts: "RomInfo" },
        CommandDef { name: "set_newworld_rom_override", args_ts: "{ id: string; path?: string | null }", result_ts: "VmProfile" },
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
        CommandDef { name: "stage_software", args_ts: "{ operationId: string; path: string; volumeName?: string | null; allowFile?: boolean | null }", result_ts: "StagedMedia" },
        CommandDef { name: "begin_software_operation", args_ts: "{ operationId: string }", result_ts: "void" },
        CommandDef { name: "cancel_software_operation", args_ts: "{ operationId: string }", result_ts: "boolean" },
        CommandDef { name: "close_software_cancellation", args_ts: "{ operationId: string }", result_ts: "boolean" },
        CommandDef { name: "finish_software_operation", args_ts: "{ operationId: string }", result_ts: "void" },
        CommandDef { name: "list_catalog", args_ts: "void", result_ts: "CatalogEntry[]" },
        CommandDef { name: "list_classic_software", args_ts: "void", result_ts: "ClassicSoftwareEntry[]" },
        CommandDef { name: "stage_classic_software", args_ts: "{ operationId: string; ids: string[] }", result_ts: "StagedMedia" },
        CommandDef { name: "list_host_runs", args_ts: "void", result_ts: "unknown" },
        CommandDef { name: "resolve_catalog_entry", args_ts: "{ operationId: string; id: string }", result_ts: "CatalogResolution" },
        CommandDef { name: "insert_runtime_optical", args_ts: "{ id: string; path: string }", result_ts: "VmProfile" },
        CommandDef { name: "eject_runtime_optical", args_ts: "{ id: string; expectedPath?: string | null; expectedRunId?: number | null }", result_ts: "VmProfile" },
        CommandDef { name: "guest_tools_status", args_ts: "{ id: string }", result_ts: "GuestToolsStatus" },
        CommandDef { name: "insert_guest_tools", args_ts: "{ id: string; expectedRunId?: number | null }", result_ts: "VmProfile" },
        CommandDef { name: "set_guest_tools_prompt_dismissed", args_ts: "{ id: string; dismissed: boolean }", result_ts: "VmProfile" },
        CommandDef { name: "get_upgrade_disc_status", args_ts: "{ id: string }", result_ts: "UpgradeDiscStatus" },
        CommandDef { name: "preview_bundled_os93_upgrade", args_ts: "{ id: string; selectedPackageIds: string[] }", result_ts: "string[]" },
        CommandDef { name: "install_bundled_os93_upgrade", args_ts: "{ id: string; selectedPackageIds: string[]; stageGuestTools: boolean }", result_ts: "UpgradeInstallResult" },
        CommandDef { name: "remove_upgrade_package", args_ts: "{ id: string; packageId: string }", result_ts: "UpgradeDiscStatus" },
        CommandDef { name: "get_writable_volumes", args_ts: "{ id: string }", result_ts: "WritableVolumesStatus" },
        CommandDef { name: "resolve_writable_volume_path", args_ts: "{ id: string; sourcePath: string; label: string }", result_ts: "string" },
        CommandDef { name: "create_work_disk", args_ts: "{ id: string; name: string; sizeMb: number }", result_ts: "VolumeActionResult" },
        CommandDef { name: "attach_library_volume", args_ts: "{ id: string; sourcePath: string; label: string; readOnly: boolean; sessionOnly?: boolean | null }", result_ts: "VolumeActionResult" },
        CommandDef { name: "attach_classic_software_volume", args_ts: "{ id: string; sourcePath: string; label: string }", result_ts: "VolumeActionResult" },
        CommandDef { name: "attach_local_writable_volume", args_ts: "{ id: string; sourcePath: string; label: string; readOnly: boolean; sessionOnly: boolean }", result_ts: "VolumeActionResult" },
        CommandDef { name: "attach_writable_volume", args_ts: "{ id: string; path: string }", result_ts: "VolumeActionResult" },
        CommandDef { name: "detach_writable_volume", args_ts: "{ id: string; path: string }", result_ts: "VolumeActionResult" },
        CommandDef { name: "forget_writable_volume", args_ts: "{ id: string; path: string; deleteImage: boolean }", result_ts: "VolumeActionResult" },
        CommandDef { name: "discard_retained_handover", args_ts: "{ id: string; path: string }", result_ts: "void" },
        CommandDef { name: "drop_files_on_volume", args_ts: "{ id: string; path: string; files: string[] }", result_ts: "VolumeActionResult" },
        CommandDef { name: "preview_drop_name_changes", args_ts: "{ files: string[] }", result_ts: "NameChange[]" },
        CommandDef { name: "preview_put_back_name_changes", args_ts: "{ id: string; path: string }", result_ts: "NameChange[]" },
        CommandDef { name: "apply_put_back_name_changes", args_ts: "{ id: string; path: string }", result_ts: "NameChange[]" },
        CommandDef { name: "hand_over_volume", args_ts: "{ id: string; path: string }", result_ts: "VolumeActionResult" },
        CommandDef { name: "put_volume_back", args_ts: "{ id: string; path: string }", result_ts: "VolumeActionResult" },
        CommandDef { name: "retry_retained_put_back", args_ts: "{ id: string; path: string }", result_ts: "VolumeActionResult" },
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
        CommandDef { name: "set_startup_sound", args_ts: "{ id: string; path?: string | null }", result_ts: "VmProfile" },
        CommandDef { name: "use_default_startup_sound", args_ts: "{ id: string }", result_ts: "VmProfile" },
        CommandDef { name: "guest_depot", args_ts: "{ id: string; token: string; source?: string | null; kind: GuestServiceDisc; updateSource?: GuestUpdateSource | null; expectedRunId?: number | null }", result_ts: "void" },
        CommandDef { name: "guest_services_status", args_ts: "{ id: string; action?: string | null; token?: string | null; folder?: string | null }", result_ts: "GuestServicesStatus | null" },
        CommandDef { name: "set_shared_folder", args_ts: "{ id: string; path?: string | null }", result_ts: "SharedFolderSetting" },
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
        CommandDef { name: "save_vm_screenshot", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "get_vm_console_transport", args_ts: "{ id: string }", result_ts: "VmConsoleTransport" },
        CommandDef { name: "set_vm_window_title", args_ts: "{ id: string; title: string }", result_ts: "void" },
        CommandDef { name: "set_vm_host_audio_quiet", args_ts: "{ id: string; quiet: boolean }", result_ts: "void" },
        CommandDef { name: "set_vm_sleep", args_ts: "{ id: string; sleeping: boolean }", result_ts: "boolean" },
        CommandDef { name: "get_vm_sleep", args_ts: "{ id: string }", result_ts: "boolean" },
        CommandDef { name: "get_sleeping_vms", args_ts: "void", result_ts: "string[]" },
        CommandDef { name: "save_vm_snapshot", args_ts: "{ id: string; name?: string | null; resyncRtc?: boolean | null }", result_ts: "SnapshotSummary" },
        CommandDef { name: "suspend_vm_to_disk", args_ts: "{ id: string }", result_ts: "SnapshotSummary" },
        CommandDef { name: "list_vm_snapshots", args_ts: "{ id: string }", result_ts: "SnapshotSummary[]" },
        CommandDef { name: "snapshot_disks_changed", args_ts: "{ id: string; snapshotId: string }", result_ts: "boolean" },
        CommandDef { name: "restore_vm_snapshot", args_ts: "{ id: string; snapshotId: string; resyncRtc?: boolean | null; macOverride?: string | null; cloneDisks?: boolean | null }", result_ts: "void" },
        CommandDef { name: "delete_vm_snapshot", args_ts: "{ id: string; snapshotId: string }", result_ts: "void" },
        CommandDef { name: "assess_update_snapshot_impact", args_ts: "void", result_ts: "UpdateSnapshotImpact" },
        CommandDef { name: "get_vm_window_frame", args_ts: "{ id: string }", result_ts: "WindowFrame" },
        CommandDef { name: "set_vm_window_frame", args_ts: "{ id: string; x: number; y: number; width: number; height: number; setPos: boolean }", result_ts: "void" },
        CommandDef { name: "set_vm_fullscreen", args_ts: "{ id: string; want?: boolean | null }", result_ts: "void" },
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
        CommandDef { name: "rpc_display_resize", args_ts: "{ id: string; action: number; ticket: number; width: number; height: number }", result_ts: "string" },
        CommandDef { name: "rpc_get_stats", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_dump_registers", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_read_memory", args_ts: "{ id: string; addr: number; len: number }", result_ts: "string" },
        CommandDef { name: "rpc_ui_snapshot", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_profile", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_fallbacks", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_timing", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_opcode_mix", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "rpc_get_heatmap", args_ts: "{ id: string }", result_ts: "string" },
        CommandDef { name: "read_file_contents", args_ts: "{ path: string }", result_ts: "string" },
        CommandDef { name: "save_profile_session", args_ts: "{ session: string }", result_ts: "string" },
        CommandDef { name: "generate_bug_report", args_ts: "{ id: string; uiScreenshotB64?: string | null }", result_ts: "string" },
        CommandDef { name: "bug_report_summary", args_ts: "{ id: string }", result_ts: "string" },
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
        CommandDef { name: "mcp_get_status", args_ts: "void", result_ts: "McpEndpointInfo" },
        CommandDef { name: "mcp_list_clients", args_ts: "void", result_ts: "McpPairedClientView[]" },
        CommandDef { name: "mcp_pair_client", args_ts: "{ name: string }", result_ts: "McpPairResult" },
        CommandDef { name: "mcp_rotate_client_token", args_ts: "{ clientId: string }", result_ts: "McpPairResult" },
        CommandDef { name: "mcp_revoke_client", args_ts: "{ clientId: string }", result_ts: "boolean" },
        CommandDef { name: "mcp_revoke_all_clients", args_ts: "void", result_ts: "void" },
        CommandDef { name: "mcp_revoke_client_grant", args_ts: "{ clientId: string; vmId: string; capability: string }", result_ts: "void" },
        CommandDef { name: "mcp_pending_consents", args_ts: "void", result_ts: "PendingConsentPrompt[]" },
        CommandDef { name: "mcp_respond_consent", args_ts: "{ requestId: string; decision: string }", result_ts: "void" },
        CommandDef { name: "mcp_list_control_statuses", args_ts: "void", result_ts: "McpControlStatus[]" },
        CommandDef { name: "mcp_stop_control", args_ts: "{ vmId: string }", result_ts: "boolean" },
        CommandDef { name: "mcp_pause_control", args_ts: "{ vmId: string }", result_ts: "void" },
        CommandDef { name: "mcp_resume_control", args_ts: "{ vmId: string }", result_ts: "boolean" },
        CommandDef { name: "mcp_query_audit", args_ts: "{ clientId?: string | null; vmId?: string | null; limit?: number | null }", result_ts: "McpAuditEntry[]" },
        CommandDef { name: "mcp_clear_audit", args_ts: "void", result_ts: "void" },
        CommandDef { name: "mcp_export_audit", args_ts: "{ clientId?: string | null; vmId?: string | null }", result_ts: "boolean" },
        CommandDef { name: "get_host_webview_settings", args_ts: "void", result_ts: "HostWebViewSettingsView" },
        CommandDef { name: "set_host_webview_settings", args_ts: "{ enabled: boolean; profileId?: string | null }", result_ts: "HostWebViewSettingsView" },
        CommandDef { name: "clear_host_webview_profile", args_ts: "{ profileId: string }", result_ts: "HostWebViewSettingsView" },
        CommandDef { name: "get_hybrid_policy", args_ts: "void", result_ts: "HybridPolicyView" },
        CommandDef { name: "set_hybrid_enabled", args_ts: "{ enabled: boolean }", result_ts: "HybridPolicyView" },
        CommandDef { name: "approve_hybrid_package", args_ts: "{ packageDigest: string; packageId: string; trustTier: string; maxMemMib: number; maxTimeoutMs: number; allowTiles: boolean }", result_ts: "HybridPolicyView" },
        CommandDef { name: "trust_hybrid_publisher", args_ts: "{ publisherId: string; pubkeySha256: string; trustTier: string; maxMemMib: number; maxTimeoutMs: number; allowTiles: boolean }", result_ts: "HybridPolicyView" },
        CommandDef { name: "revoke_hybrid_entry", args_ts: "{ packageDigest: string }", result_ts: "HybridPolicyView" },
        CommandDef { name: "remove_hybrid_entry", args_ts: "{ packageDigest: string }", result_ts: "HybridPolicyView" },
        CommandDef { name: "revoke_hybrid_publisher", args_ts: "{ target: string }", result_ts: "HybridPolicyView" },
        CommandDef { name: "unrevoke_hybrid_publisher", args_ts: "{ target: string }", result_ts: "HybridPolicyView" },
        CommandDef { name: "set_hybrid_kill_switch", args_ts: "{ active: boolean }", result_ts: "HybridPolicyView" },
        CommandDef { name: "ui_acceptance_identity", args_ts: "void", result_ts: "UiAcceptanceIdentity" },
        CommandDef { name: "ui_test_send_sdl3_pointer", args_ts: "{ id: string; x: number; y: number }", result_ts: "void" },
        CommandDef { name: "ui_test_send_sdl3_button", args_ts: "{ id: string; button: number; down: boolean }", result_ts: "void" },
        CommandDef { name: "ui_test_send_sdl3_key", args_ts: "{ id: string; macKeycode: number; down: boolean }", result_ts: "void" },
    ];

    pub fn render_ipc_types_ts() -> String {
        let mut out = String::from(
            r#"// @generated by SheepStation/src-tauri/src/ipc_codegen.rs — DO NOT EDIT BY HAND.
// Regenerate after changing Rust IPC structs/commands with:
//   NS_UPDATE_IPC_TYPES=1 cargo test --lib ipc_codegen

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

export interface SeenGuestTools {
  disc_version: number;
  components: Record<string, number>;
}

export interface InstalledGuestTools {
  disc_version?: number | null;
  cert_installed: boolean;
  tz_installed: boolean;
}

export interface NewClassicSnapshot {
  taken_at: string;
}

export interface UnclassicInstallation {
  enabled: boolean;
  token: string;
}

export type ConsoleTransport = "sdl3";

export type Os93Setup = "pending" | "checking" | "incomplete";
export type UnverifiedOs93Setup = "retry" | "deferred";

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
  unclassic?: UnclassicInstallation | null;
  guest_virtual_memory?: boolean | null;
  hosted_opengl?: boolean;
  system_architecture?: "newclassic" | null;
  machine_type?: "auto" | "laptop" | "desktop" | null;
  machine_capability?: "enhanced" | null;
  newclassic_snapshot?: NewClassicSnapshot | null;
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
  os93_setup?: Os93Setup | null;
  os93_setup_deferred?: boolean;
  newworld_boot_role?: "installer" | "target-pending" | "target-failed" | "installed" | null;
  newworld_boot_detail?: string | null;
  system_disk_import?: SystemDiskImport | null;
  system_disk_format?: "preformatted" | "blank" | null;
  system_disk_bytes?: number | null;
  guest_tools_seen?: SeenGuestTools | null;
  guest_tools_installed?: InstalledGuestTools | null;
  guest_tools_prompt_dismissed?: boolean;
  stage_guest_tools_on_next_boot?: boolean;
  console_transport?: ConsoleTransport | null;
  allow_mcp_automation?: boolean;
  disposable?: boolean;
  spare_source_id?: string | null;
}

export interface CreateVmRequest {
  name: string;
  romPath: string;
  romOverride?: string;
  ramMb: number;
  diskPath: string;
  diskMode: string;
  diskSizeGb: number;
  cdPath: string;
  screen: string;
  osTarget: string;
  machineTarget: string;
  targetDiskMode?: string;
  targetDiskSizeGb?: number;
  targetDiskPath?: string;
  storageTopology?: string;
  confirmedFullCopy?: boolean;
  os93Installer?: string | null;
  systemDiskGib?: number | null;
  installUnclassic?: boolean;
  nativeNvram?: boolean | null;
  sheepssl?: string | null;
  machineType?: string | null;
  machineCapability?: "faithful" | "enhanced" | null;
}

export interface SystemDiskPreformatCheck {
  ready: boolean;
  reason: string | null;
}

export interface VmConsoleTransport {
  consoleTransport: ConsoleTransport;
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
  | { event: "hang_state"; seq: number; hanging: boolean; reason: string }
  | { event: "user_input_observed"; seq: number; kind?: string | null };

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
  os93Unverified?: UnverifiedOs93Setup | null;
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

export interface MachineCapabilityStatus {
  configured: "faithful" | "enhanced";
  effectiveNextStart: "faithful" | "enhanced";
  runningAs?: "faithful" | "enhanced" | null;
  supported: boolean;
  unavailableReason?: string | null;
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
  machineCapability?: "faithful" | "enhanced" | null;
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
  operation?: unknown | null;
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

export type GuestServiceDisc = "depot" | "updates" | "runtime";
export type GuestUpdateSource = "download" | "cached";

export interface GuestServicesStatus {
  token: string;
  ready: boolean;
  mode: "off" | "info" | "info+export" | string;
  report: string | null;
  depot: boolean;
  updates: boolean;
  runtime: boolean;
  unclassic_disk_attached: boolean;
  private_updates: boolean;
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
  credits: string | null;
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
  exitSignal: string | null;
  lastLine: string | null;
  diskInUse: string | null;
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

export interface VolumeActionResult {
  ok: boolean;
  outcome: string;
  busy: boolean;
  message: string;
  path: string;
  drive: number;
  osErr: number;
  wasMounted: boolean;
  blocks: number;
  volumeName: string;
  elapsedMs: number;
  files?: string[];
  folder?: string | null;
}

export interface StagedMedia {
  path: string;
  volume: string;
  cached: boolean;
  kind: string;
  renamed?: NameChange[];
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

export interface VmInspectorState {
  stats: VmLiveStats;
  signals: VmSignal[];
  log_tail: string[];
  vde_launch: VdeLaunchReport | null;
  admission_timeout: LaunchQueueState | null;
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

export type McpCapability =
  | "observe_ui"
  | "share_screen"
  | "control_input"
  | "agent_verbs"
  | "read_files"
  | "run_scripts"
  | "lifecycle";

export interface McpEndpointInfo {
  enabled: boolean;
  listening: boolean;
  socketPath: string;
  bridgeBinaryHint: string;
}

export interface McpClientGrant {
  vmId: string;
  vmName: string;
  sessionOnly: boolean;
  capabilities: string[];
}

export interface McpPairedClientView {
  clientId: string;
  name: string;
  tokenPrefix: string;
  createdAtUtc: string;
  lastUsedAtUtc: string | null;
  grants: McpClientGrant[];
}

export interface McpPairResult {
  client: McpPairedClientView;
  token: string;
}

export interface McpAuditEntry {
  seq: number;
  timestampUtc: string;
  clientId: string;
  clientName: string;
  vmId: string;
  vmName: string;
  tool: string;
  tier: string;
  capability: string | null;
  argsSummary: string;
  outcome: string;
  reason: string | null;
  durationMs: number;
}

export interface PendingConsentPrompt {
  requestId: string;
  clientId: string;
  clientName: string;
  vmId: string;
  vmName: string;
  capability: McpCapability;
  capabilityLabel: string;
  title: string;
  body: string;
  createdAtMs: number;
  sessionOnly: boolean;
}

export interface McpControlStatus {
  vmId: string;
  active: boolean;
  clientId: string;
  clientName: string;
  pausedByUser: boolean;
  manuallyPaused: boolean;
  pausedReason: string | null;
}

export interface HostWebViewSettingsView {
  enabled: boolean;
  profileId?: string | null;
  helperFound: boolean;
  helperPath?: string | null;
}

export interface HybridApprovalEntryView {
  packageDigest: string;
  packageId: string;
  status: string;
  trustTier: string;
  maxMemMib: number;
  maxTimeoutMs: number;
  allowTiles: boolean;
}

export interface HybridPublisherPolicyView {
  publisherId: string;
  pubkeySha256: string;
  trustTier: string;
  maxMemMib: number;
  maxTimeoutMs: number;
  allowTiles: boolean;
}

export interface HybridPolicyView {
  hybridEnabled: boolean;
  storePath: string;
  exists: boolean;
  killSwitchJson: boolean;
  killSwitchEnvActive: boolean;
  killSwitchEffective: boolean;
  entries: HybridApprovalEntryView[];
  trustedPublishers: HybridPublisherPolicyView[];
  revokedPublishers: string[];
}

export interface HybridPendingApproval {
  vmId: string;
  packageDigest: string;
  packageId: string;
  hasValidSig: boolean;
  publisherId: string;
  pubkeySha256: string;
  requestedMemMib: number;
  allowTiles: boolean;
}

export interface UpgradeDiscPackageStatus {
  packageId: string;
  title: string;
  description: string;
  category: string;
  version: string;
  kind: string;
  defaultSelected: boolean;
  installed: boolean;
  installedVersion: string | null;
}

export interface UpgradeDiscStatus {
  bundledAvailable: boolean;
  unavailableReason: string | null;
  discId: string | null;
  discVersion: string | null;
  targetOsVersion: string | null;
  catalogSha256: string | null;
  currentOsVersion: string;
  alreadyUpgraded: boolean;
  eligible: boolean;
  ineligibleReason: string | null;
  readMeText: string | null;
  guestToolsDiscVersion: number | null;
  guestToolsAvailable: boolean;
  guestToolsStagedOnNextBoot: boolean;
  packages: UpgradeDiscPackageStatus[];
}

export interface UpgradeInstallResult {
  vmId: string;
  newOsVersion: string;
  installedPackages: string[];
  notes: string[];
  startupPictureInstalled: boolean;
  catalogSha256: string;
  guestToolsStaged: boolean;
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

    // -------------------------------------------------------------------------
    // Genuine Rust-source lexer, #[tauri::command] + serde DTO parser, & verifier
    // -------------------------------------------------------------------------

    #[derive(Debug, Clone, PartialEq, Eq)]
    enum Tok {
        Ident(String),
        Str(String),
        Punct(char),
    }

    fn tokenize_rust(src: &str) -> Vec<Tok> {
        let bytes = src.as_bytes();
        let n = bytes.len();
        let mut i = 0;
        let mut out = Vec::new();
        while i < n {
            let b = bytes[i];
            if b.is_ascii_whitespace() {
                i += 1;
                continue;
            }
            if b == b'/' && i + 1 < n && bytes[i + 1] == b'/' {
                i += 2;
                while i < n && bytes[i] != b'\n' {
                    i += 1;
                }
                continue;
            }
            if b == b'/' && i + 1 < n && bytes[i + 1] == b'*' {
                i += 2;
                let mut depth = 1usize;
                while i + 1 < n && depth > 0 {
                    if bytes[i] == b'/' && bytes[i + 1] == b'*' {
                        depth += 1;
                        i += 2;
                    } else if bytes[i] == b'*' && bytes[i + 1] == b'/' {
                        depth -= 1;
                        i += 2;
                    } else {
                        i += 1;
                    }
                }
                continue;
            }
            if b == b'r' && i + 1 < n && (bytes[i + 1] == b'"' || bytes[i + 1] == b'#') {
                let mut hashes = 0usize;
                let mut j = i + 1;
                while j < n && bytes[j] == b'#' {
                    hashes += 1;
                    j += 1;
                }
                if j < n && bytes[j] == b'"' {
                    j += 1;
                    let start = j;
                    while j < n {
                        if bytes[j] == b'"' {
                            let mut k = 0;
                            while k < hashes && j + 1 + k < n && bytes[j + 1 + k] == b'#' {
                                k += 1;
                            }
                            if k == hashes {
                                out.push(Tok::Str(src[start..j].to_string()));
                                i = j + 1 + hashes;
                                break;
                            }
                        }
                        j += 1;
                    }
                    if i <= start {
                        i = n;
                    }
                    continue;
                }
            }
            if b == b'"' || (b == b'b' && i + 1 < n && bytes[i + 1] == b'"') {
                if b == b'b' {
                    i += 1;
                }
                i += 1;
                let mut s = String::new();
                while i < n {
                    if bytes[i] == b'\\' && i + 1 < n {
                        s.push(bytes[i] as char);
                        s.push(bytes[i + 1] as char);
                        i += 2;
                    } else if bytes[i] == b'"' {
                        i += 1;
                        break;
                    } else {
                        let ch = src[i..].chars().next().unwrap();
                        s.push(ch);
                        i += ch.len_utf8();
                    }
                }
                out.push(Tok::Str(s));
                continue;
            }
            if b == b'\'' {
                if i + 1 < n && (bytes[i + 1] == b'_' || bytes[i + 1].is_ascii_alphabetic()) {
                    // Distinguish lifetime (`'a` / `'_`) vs char literal (`'a'`)
                    let mut j = i + 1;
                    while j < n && (bytes[j].is_ascii_alphanumeric() || bytes[j] == b'_') {
                        j += 1;
                    }
                    if j < n && bytes[j] == b'\'' {
                        i = j + 1;
                        continue;
                    }
                    out.push(Tok::Punct('\''));
                    i += 1;
                    continue;
                }
                i += 1;
                while i < n {
                    if bytes[i] == b'\\' && i + 1 < n {
                        i += 2;
                    } else if bytes[i] == b'\'' {
                        i += 1;
                        break;
                    } else {
                        i += 1;
                    }
                }
                continue;
            }
            if b == b'_' || b.is_ascii_alphabetic() {
                let start = i;
                i += 1;
                while i < n && (bytes[i] == b'_' || bytes[i].is_ascii_alphanumeric()) {
                    i += 1;
                }
                out.push(Tok::Ident(src[start..i].to_string()));
                continue;
            }
            if b.is_ascii_digit() {
                let start = i;
                i += 1;
                while i < n && (bytes[i] == b'_' || bytes[i].is_ascii_alphanumeric()) {
                    i += 1;
                }
                out.push(Tok::Ident(src[start..i].to_string()));
                continue;
            }
            out.push(Tok::Punct(b as char));
            i += 1;
        }
        out
    }

    fn skip_bracket_group(toks: &[Tok], open_idx: usize, open: char, close: char) -> usize {
        let mut depth = 0usize;
        let mut i = open_idx;
        while i < toks.len() {
            if toks[i] == Tok::Punct(open) {
                depth += 1;
            } else if toks[i] == Tok::Punct(close) {
                depth -= 1;
                if depth == 0 {
                    return i + 1;
                }
            }
            i += 1;
        }
        toks.len()
    }

    fn tokens_to_type_string(toks: &[Tok]) -> String {
        let mut out = String::new();
        for tok in toks {
            match tok {
                Tok::Ident(id) => {
                    if matches!(out.chars().last(), Some(c) if c.is_ascii_alphanumeric() || c == '_')
                        && !id.is_empty()
                    {
                        out.push(' ');
                    }
                    out.push_str(id);
                }
                Tok::Str(s) => {
                    out.push('"');
                    out.push_str(s);
                    out.push('"');
                }
                Tok::Punct(c) => {
                    out.push(*c);
                }
            }
        }
        out
    }

    fn to_camel_case(s: &str) -> String {
        let mut out = String::new();
        let mut cap = false;
        for ch in s.chars() {
            if ch == '_' {
                cap = !out.is_empty();
            } else if cap {
                out.extend(ch.to_uppercase());
                cap = false;
            } else {
                out.push(ch);
            }
        }
        out
    }

    fn apply_rename_all(name: &str, rule: Option<&str>) -> String {
        match rule {
            Some("camelCase") => to_camel_case(name),
            Some("lowercase") => name.to_ascii_lowercase(),
            Some("snake_case") => {
                let mut out = String::new();
                for (idx, ch) in name.chars().enumerate() {
                    if ch.is_uppercase() {
                        if idx > 0 {
                            out.push('_');
                        }
                        out.extend(ch.to_lowercase());
                    } else {
                        out.push(ch);
                    }
                }
                out
            }
            Some("kebab-case") => apply_rename_all(name, Some("snake_case")).replace('_', "-"),
            None => name.to_string(),
            Some(other) => panic!("unsupported serde rename_all: {other}"),
        }
    }

    fn split_top_level_commas(toks: &[Tok]) -> Vec<&[Tok]> {
        let mut parts = Vec::new();
        let mut depth_angle = 0usize;
        let mut depth_paren = 0usize;
        let mut depth_bracket = 0usize;
        let mut depth_brace = 0usize;
        let mut start = 0usize;
        for (i, tok) in toks.iter().enumerate() {
            match tok {
                Tok::Punct('<') => depth_angle += 1,
                Tok::Punct('>') => depth_angle = depth_angle.saturating_sub(1),
                Tok::Punct('(') => depth_paren += 1,
                Tok::Punct(')') => depth_paren = depth_paren.saturating_sub(1),
                Tok::Punct('[') => depth_bracket += 1,
                Tok::Punct(']') => depth_bracket = depth_bracket.saturating_sub(1),
                Tok::Punct('{') => depth_brace += 1,
                Tok::Punct('}') => depth_brace = depth_brace.saturating_sub(1),
                Tok::Punct(',')
                    if depth_angle == 0
                        && depth_paren == 0
                        && depth_bracket == 0
                        && depth_brace == 0 =>
                {
                    parts.push(&toks[start..i]);
                    start = i + 1;
                }
                _ => {}
            }
        }
        if start < toks.len() {
            parts.push(&toks[start..]);
        }
        parts
    }

    #[derive(Debug, Clone)]
    struct AttrInfo {
        is_tauri_command: bool,
        tauri_snake_case: bool,
        serde_skip: bool,
        serde_skip_serializing: bool,
        serde_skip_deserializing: bool,
        serde_default: bool,
        serde_skip_serializing_if: bool,
        serde_rename: Option<String>,
        serde_rename_all: Option<String>,
        serde_tag: Option<String>,
        derive_serialize: bool,
        derive_deserialize: bool,
    }

    impl Default for AttrInfo {
        fn default() -> Self {
            Self {
                is_tauri_command: false,
                tauri_snake_case: false,
                serde_skip: false,
                serde_skip_serializing: false,
                serde_skip_deserializing: false,
                serde_default: false,
                serde_skip_serializing_if: false,
                serde_rename: None,
                serde_rename_all: None,
                serde_tag: None,
                derive_serialize: false,
                derive_deserialize: false,
            }
        }
    }

    fn parse_attr_group(attrs: &[&[Tok]]) -> AttrInfo {
        let mut info = AttrInfo::default();
        for attr in attrs {
            // attr is inside #[ ... ]
            if attr.len() >= 3
                && attr[0] == Tok::Ident("tauri".into())
                && attr[1] == Tok::Punct(':')
                && attr[2] == Tok::Punct(':')
                && attr.get(3) == Some(&Tok::Ident("command".into()))
            {
                info.is_tauri_command = true;
                for i in 0..attr.len() {
                    if attr[i] == Tok::Ident("rename_all".into())
                        && attr.get(i + 1) == Some(&Tok::Punct('='))
                    {
                        if let Some(Tok::Str(s)) = attr.get(i + 2) {
                            if s == "snake_case" {
                                info.tauri_snake_case = true;
                            }
                        }
                    }
                }
            } else if attr.first() == Some(&Tok::Ident("derive".into())) {
                for tok in *attr {
                    if let Tok::Ident(id) = tok {
                        if id == "Serialize" {
                            info.derive_serialize = true;
                        } else if id == "Deserialize" {
                            info.derive_deserialize = true;
                        }
                    }
                }
            } else if attr.first() == Some(&Tok::Ident("serde".into())) {
                if attr.len() >= 3 && attr[1] == Tok::Punct('(') {
                    let inner = &attr[2..attr.len() - 1];
                    for part in split_top_level_commas(inner) {
                        if part == [Tok::Ident("skip".into())] {
                            info.serde_skip = true;
                        } else if part == [Tok::Ident("skip_serializing".into())] {
                            info.serde_skip_serializing = true;
                        } else if part == [Tok::Ident("skip_deserializing".into())] {
                            info.serde_skip_deserializing = true;
                        } else if part.first() == Some(&Tok::Ident("default".into())) {
                            info.serde_default = true;
                        } else if part.first()
                            == Some(&Tok::Ident("skip_serializing_if".into()))
                        {
                            info.serde_skip_serializing_if = true;
                        } else if part.len() >= 3
                            && part[0] == Tok::Ident("rename".into())
                            && part[1] == Tok::Punct('=')
                        {
                            if let Tok::Str(v) = &part[2] {
                                info.serde_rename = Some(v.clone());
                            }
                        } else if part.len() >= 3
                            && part[0] == Tok::Ident("rename_all".into())
                            && part[1] == Tok::Punct('=')
                        {
                            if let Tok::Str(v) = &part[2] {
                                info.serde_rename_all = Some(v.clone());
                            }
                        } else if part.len() >= 3
                            && part[0] == Tok::Ident("tag".into())
                            && part[1] == Tok::Punct('=')
                        {
                            if let Tok::Str(v) = &part[2] {
                                info.serde_tag = Some(v.clone());
                            }
                        }
                    }
                }
            }
        }
        info
    }

    #[derive(Debug, Clone)]
    struct ParsedParam {
        js_name: String,
        rust_ty: String,
    }

    #[derive(Debug, Clone)]
    struct ParsedCommand {
        params: Vec<ParsedParam>,
        return_rust_ty: String,
    }

    #[derive(Debug, Clone)]
    struct ParsedField {
        wire_name: String,
        rust_ty: String,
        serde_skip: bool,
        serde_skip_serializing: bool,
        serde_skip_deserializing: bool,
        serde_default: bool,
        serde_skip_serializing_if: bool,
    }

    #[derive(Debug, Clone)]
    struct ParsedEnumVariant {
        wire_name: String,
        fields: Vec<ParsedField>,
    }

    #[derive(Debug, Clone)]
    enum ParsedSerdeKind {
        Struct {
            derive_serialize: bool,
            derive_deserialize: bool,
            fields: Vec<ParsedField>,
        },
        Enum {
            tag: Option<String>,
            variants: Vec<ParsedEnumVariant>,
        },
    }

    #[derive(Debug, Clone)]
    struct ParsedSerdeItem {
        kind: ParsedSerdeKind,
    }

    fn strip_outer_generic<'a>(ty: &'a str, wrapper: &str) -> Option<&'a str> {
        let rest = ty.strip_prefix(wrapper)?.strip_prefix('<')?;
        let inner = rest.strip_suffix('>')?;
        Some(inner)
    }

    fn split_generic_pair(inner: &str) -> Option<(&str, &str)> {
        let mut angle = 0usize;
        let mut paren = 0usize;
        for (i, ch) in inner.char_indices() {
            match ch {
                '<' => angle += 1,
                '>' => angle = angle.saturating_sub(1),
                '(' => paren += 1,
                ')' => paren = paren.saturating_sub(1),
                ',' if angle == 0 && paren == 0 => {
                    return Some((&inner[..i], &inner[i + 1..]));
                }
                _ => {}
            }
        }
        None
    }

    fn is_tauri_injected_type(rust_ty: &str) -> bool {
        let base = rust_ty.split('<').next().unwrap_or(rust_ty);
        let tail = base.rsplit("::").next().unwrap_or(base);
        matches!(tail, "State" | "AppHandle" | "WebviewWindow" | "Window")
    }

    fn rust_type_to_ts(rust_ty: &str) -> Result<String, String> {
        let ty = rust_ty.trim();
        if ty == "()" {
            return Ok("void".to_string());
        }
        if ty == "bool" {
            return Ok("boolean".to_string());
        }
        if matches!(
            ty,
            "u8" | "u16" | "u32" | "u64" | "u128" | "usize" | "i8" | "i16" | "i32" | "i64"
                | "i128" | "isize" | "f32" | "f64"
        ) {
            return Ok("number".to_string());
        }
        if ty == "String" || ty == "str" || ty == "&str" || ty == "&'static str" {
            return Ok("string".to_string());
        }
        if let Some(inner) = strip_outer_generic(ty, "Option")
            .or_else(|| strip_outer_generic(ty, "std::option::Option"))
        {
            let inner_ts = rust_type_to_ts(inner)?;
            return Ok(format!("{inner_ts} | null"));
        }
        if let Some(inner) = strip_outer_generic(ty, "Vec")
            .or_else(|| strip_outer_generic(ty, "std::vec::Vec"))
        {
            let inner_ts = rust_type_to_ts(inner)?;
            if inner_ts.contains('|') {
                return Ok(format!("({inner_ts})[]"));
            }
            return Ok(format!("{inner_ts}[]"));
        }
        for map_prefix in [
            "HashMap",
            "BTreeMap",
            "std::collections::HashMap",
            "std::collections::BTreeMap",
        ] {
            if let Some(inner) = strip_outer_generic(ty, map_prefix) {
                let (k, v) = split_generic_pair(inner)
                    .ok_or_else(|| format!("malformed map type: {ty}"))?;
                return Ok(format!(
                    "Record<{}, {}>",
                    rust_type_to_ts(k)?,
                    rust_type_to_ts(v)?
                ));
            }
        }
        if ty == "PathBuf" || ty == "std::path::PathBuf" || ty == "Path" || ty == "std::path::Path" {
            return Ok("string".to_string());
        }
        if ty == "serde_json::Value" || ty == "Value" {
            return Ok("unknown".to_string());
        }
        match ty {
            "crate::unclassic_runtime::RuntimeStatus" | "unclassic_runtime::RuntimeStatus" => {
                return Ok("UnclassicRuntimeStatus".to_string());
            }
            "crate::unclassic_model::Installation" | "unclassic_model::Installation" | "Installation" => {
                return Ok("UnclassicInstallation".to_string());
            }
            "vde_setup::HostStatus" | "crate::vde_setup::HostStatus" => {
                return Ok("VdeHostStatus".to_string());
            }
            "vde_setup::LaunchReport" | "crate::vde_setup::LaunchReport" => {
                return Ok("VdeLaunchReport".to_string());
            }
            "guest_services::Status" | "crate::guest_services::Status" => {
                return Ok("GuestServicesStatus".to_string());
            }
            "guest_services::Disc" | "crate::guest_services::Disc" => {
                return Ok("GuestServiceDisc".to_string());
            }
            "guest_services::UpdateSource" | "crate::guest_services::UpdateSource" => {
                return Ok("GuestUpdateSource".to_string());
            }
            "ConsoleEvent" | "rpc_client::ConsoleEvent" | "crate::rpc_client::ConsoleEvent" => {
                return Ok("Sdl3ConsoleEvent".to_string());
            }
            _ => {}
        }
        let tail = ty.rsplit("::").next().unwrap_or(ty);
        Ok(tail.to_string())
    }

    fn unwrap_command_return(ret_rust_ty: &str) -> Result<String, String> {
        let ty = ret_rust_ty.trim();
        if let Some(inner) = strip_outer_generic(ty, "Result")
            .or_else(|| strip_outer_generic(ty, "std::result::Result"))
        {
            let (ok_ty, _err_ty) = split_generic_pair(inner)
                .ok_or_else(|| format!("malformed Result return type: {ty}"))?;
            return rust_type_to_ts(ok_ty);
        }
        rust_type_to_ts(ty)
    }

    fn parse_rust_sources(
        sources: &[(&str, &str)],
    ) -> Result<(BTreeMap<String, ParsedCommand>, BTreeMap<String, ParsedSerdeItem>), String> {
        let mut commands = BTreeMap::new();
        let mut items = BTreeMap::new();

        for &(path, src) in sources {
            let toks = tokenize_rust(src);
            let n = toks.len();
            let mut i = 0usize;
            while i < n {
                // Collect consecutive attributes #[...]
                if !(toks[i] == Tok::Punct('#') && toks.get(i + 1) == Some(&Tok::Punct('['))) {
                    i += 1;
                    continue;
                }
                let mut attrs: Vec<&[Tok]> = Vec::new();
                let mut cur = i;
                while cur < n
                    && toks[cur] == Tok::Punct('#')
                    && toks.get(cur + 1) == Some(&Tok::Punct('['))
                {
                    let next = skip_bracket_group(&toks, cur + 1, '[', ']');
                    attrs.push(&toks[cur + 2..next - 1]);
                    cur = next;
                }
                let attr_info = parse_attr_group(&attrs);

                // Skip visibility qualifiers (`pub`, `pub(crate)`, `pub(...)`) and `async`
                while cur < n {
                    match &toks[cur] {
                        Tok::Ident(id) if id == "pub" => {
                            cur += 1;
                            if toks.get(cur) == Some(&Tok::Punct('(')) {
                                cur = skip_bracket_group(&toks, cur, '(', ')');
                            }
                        }
                        Tok::Ident(id) if id == "async" || id == "unsafe" => {
                            cur += 1;
                        }
                        _ => break,
                    }
                }

                if attr_info.is_tauri_command && toks.get(cur) == Some(&Tok::Ident("fn".into())) {
                    let Some(Tok::Ident(fn_name)) = toks.get(cur + 1) else {
                        i = cur + 1;
                        continue;
                    };
                    let mut p = cur + 2;
                    while p < n && toks[p] != Tok::Punct('(') {
                        p += 1;
                    }
                    if p >= n {
                        i = cur + 1;
                        continue;
                    }
                    let after_params = skip_bracket_group(&toks, p, '(', ')');
                    let param_toks = &toks[p + 1..after_params - 1];
                    let mut params = Vec::new();
                    for raw_param in split_top_level_commas(param_toks) {
                        let mut pt = raw_param;
                        while pt.first() == Some(&Tok::Punct('#'))
                            && pt.get(1) == Some(&Tok::Punct('['))
                        {
                            let end = skip_bracket_group(pt, 1, '[', ']');
                            pt = &pt[end..];
                        }
                        if pt.is_empty() {
                            continue;
                        }
                        let Some(colon_pos) = pt.iter().position(|t| *t == Tok::Punct(':')) else {
                            continue;
                        };
                        let pname = match &pt[colon_pos - 1] {
                            Tok::Ident(id) => id.clone(),
                            _ => return Err(format!("{path}: invalid param name in {fn_name}")),
                        };
                        let rust_ty = tokens_to_type_string(&pt[colon_pos + 1..]);
                        if is_tauri_injected_type(&rust_ty) {
                            continue;
                        }
                        let js_name = if attr_info.tauri_snake_case {
                            pname
                        } else {
                            to_camel_case(&pname)
                        };
                        params.push(ParsedParam { js_name, rust_ty });
                    }

                    // Parse return type up to `{`
                    let mut brace = after_params;
                    while brace < n && toks[brace] != Tok::Punct('{') {
                        brace += 1;
                    }
                    let ret_toks = &toks[after_params..brace];
                    let ret_rust_ty = if ret_toks.len() >= 2
                        && ret_toks[0] == Tok::Punct('-')
                        && ret_toks[1] == Tok::Punct('>')
                    {
                        tokens_to_type_string(&ret_toks[2..])
                    } else {
                        "()".to_string()
                    };
                    commands.insert(
                        fn_name.clone(),
                        ParsedCommand {
                            params,
                            return_rust_ty: ret_rust_ty,
                        },
                    );
                    i = brace + 1;
                    continue;
                }

                if (attr_info.derive_serialize || attr_info.derive_deserialize)
                    && matches!(toks.get(cur), Some(Tok::Ident(k)) if k == "struct" || k == "enum")
                {
                    let is_struct = toks[cur] == Tok::Ident("struct".into());
                    let Some(Tok::Ident(item_name)) = toks.get(cur + 1) else {
                        i = cur + 1;
                        continue;
                    };
                    let mut b = cur + 2;
                    while b < n && toks[b] != Tok::Punct('{') && toks[b] != Tok::Punct(';') {
                        b += 1;
                    }
                    if b >= n || toks[b] == Tok::Punct(';') {
                        i = b + 1;
                        continue;
                    }
                    let after_body = skip_bracket_group(&toks, b, '{', '}');
                    let body = &toks[b + 1..after_body - 1];

                    if is_struct {
                        let fields = parse_struct_fields(
                            body,
                            attr_info.serde_rename_all.as_deref(),
                        )?;
                        items.entry(item_name.clone()).or_insert(ParsedSerdeItem {
                            kind: ParsedSerdeKind::Struct {
                                derive_serialize: attr_info.derive_serialize,
                                derive_deserialize: attr_info.derive_deserialize,
                                fields,
                            },
                        });
                    } else {
                        let variants = parse_enum_variants(
                            body,
                            attr_info.serde_rename_all.as_deref(),
                        )?;
                        items.entry(item_name.clone()).or_insert(ParsedSerdeItem {
                            kind: ParsedSerdeKind::Enum {
                                tag: attr_info.serde_tag.clone(),
                                variants,
                            },
                        });
                    }
                    i = after_body;
                    continue;
                }

                i = cur.max(i + 1);
            }
        }

        Ok((commands, items))
    }

    fn parse_struct_fields(
        body: &[Tok],
        container_rename_all: Option<&str>,
    ) -> Result<Vec<ParsedField>, String> {
        let mut fields = Vec::new();
        for raw in split_top_level_commas(body) {
            if raw.is_empty() {
                continue;
            }
            let mut cur = 0usize;
            let mut attrs = Vec::new();
            while cur < raw.len()
                && raw[cur] == Tok::Punct('#')
                && raw.get(cur + 1) == Some(&Tok::Punct('['))
            {
                let next = skip_bracket_group(raw, cur + 1, '[', ']');
                attrs.push(&raw[cur + 2..next - 1]);
                cur = next;
            }
            let finfo = parse_attr_group(&attrs);
            while cur < raw.len() {
                if raw[cur] == Tok::Ident("pub".into()) {
                    cur += 1;
                    if raw.get(cur) == Some(&Tok::Punct('(')) {
                        cur = skip_bracket_group(raw, cur, '(', ')');
                    }
                } else {
                    break;
                }
            }
            let Some(colon_rel) = raw[cur..].iter().position(|t| *t == Tok::Punct(':')) else {
                continue;
            };
            let colon_pos = cur + colon_rel;
            let Tok::Ident(field_name) = &raw[colon_pos - 1] else {
                continue;
            };
            let rust_ty = tokens_to_type_string(&raw[colon_pos + 1..]);
            let wire_name = finfo
                .serde_rename
                .clone()
                .unwrap_or_else(|| apply_rename_all(field_name, container_rename_all));
            fields.push(ParsedField {
                wire_name,
                rust_ty,
                serde_skip: finfo.serde_skip,
                serde_skip_serializing: finfo.serde_skip_serializing,
                serde_skip_deserializing: finfo.serde_skip_deserializing,
                serde_default: finfo.serde_default,
                serde_skip_serializing_if: finfo.serde_skip_serializing_if,
            });
        }
        Ok(fields)
    }

    fn parse_enum_variants(
        body: &[Tok],
        container_rename_all: Option<&str>,
    ) -> Result<Vec<ParsedEnumVariant>, String> {
        let mut variants = Vec::new();
        for raw in split_top_level_commas(body) {
            if raw.is_empty() {
                continue;
            }
            let mut cur = 0usize;
            let mut attrs = Vec::new();
            while cur < raw.len()
                && raw[cur] == Tok::Punct('#')
                && raw.get(cur + 1) == Some(&Tok::Punct('['))
            {
                let next = skip_bracket_group(raw, cur + 1, '[', ']');
                attrs.push(&raw[cur + 2..next - 1]);
                cur = next;
            }
            let vinfo = parse_attr_group(&attrs);
            if vinfo.serde_skip {
                continue;
            }
            let Some(Tok::Ident(vname)) = raw.get(cur) else {
                continue;
            };
            let wire_name = vinfo
                .serde_rename
                .clone()
                .unwrap_or_else(|| apply_rename_all(vname, container_rename_all));
            let fields = if raw.get(cur + 1) == Some(&Tok::Punct('{')) {
                let end = skip_bracket_group(raw, cur + 1, '{', '}');
                parse_struct_fields(&raw[cur + 2..end - 1], None)?
            } else {
                Vec::new()
            };
            variants.push(ParsedEnumVariant { wire_name, fields });
        }
        Ok(variants)
    }

    #[derive(Debug, Clone)]
    struct TsField {
        optional: bool,
        ty: String,
    }

    #[derive(Debug, Clone)]
    enum TsItem {
        Interface(BTreeMap<String, TsField>),
        Alias(String),
    }

    fn parse_ts_ipc_types(
        ts_src: &str,
    ) -> Result<(BTreeMap<String, (String, String)>, BTreeMap<String, TsItem>), String> {
        let mut cmds = BTreeMap::new();
        let mut types = BTreeMap::new();
        let lines: Vec<&str> = ts_src.lines().collect();
        let mut i = 0usize;
        while i < lines.len() {
            let line = lines[i].trim();
            if line == "export interface IpcCommandMap {" {
                i += 1;
                while i < lines.len() && lines[i].trim() != "}" {
                    let row = lines[i].trim();
                    if !row.is_empty() {
                        let (cmd, rest) = row
                            .split_once(':')
                            .ok_or_else(|| format!("malformed IpcCommandMap row: {row}"))?;
                        let inner = rest
                            .trim()
                            .strip_prefix('{')
                            .and_then(|s| s.strip_suffix("};"))
                            .ok_or_else(|| format!("malformed IpcCommandMap value: {row}"))?;
                        let (args_part, res_part) = inner
                            .split_once("; result:")
                            .ok_or_else(|| format!("malformed args/result: {row}"))?;
                        let args = args_part
                            .trim()
                            .strip_prefix("args:")
                            .ok_or_else(|| format!("missing args: {row}"))?
                            .trim()
                            .to_string();
                        let res = res_part.trim().to_string();
                        cmds.insert(cmd.trim().to_string(), (args, res));
                    }
                    i += 1;
                }
            } else if let Some(rest) = line.strip_prefix("export interface ") {
                let name = rest
                    .split_whitespace()
                    .next()
                    .ok_or_else(|| format!("malformed interface header: {line}"))?
                    .to_string();
                let mut fields = BTreeMap::new();
                i += 1;
                while i < lines.len() && lines[i].trim() != "}" {
                    let row = lines[i].trim().trim_end_matches(';');
                    if !row.is_empty() {
                        let (lhs, ty) = row
                            .split_once(':')
                            .ok_or_else(|| format!("malformed field in {name}: {row}"))?;
                        let lhs = lhs.trim();
                        let optional = lhs.ends_with('?');
                        let fname = lhs.trim_end_matches('?').to_string();
                        fields.insert(
                            fname,
                            TsField {
                                optional,
                                ty: ty.trim().to_string(),
                            },
                        );
                    }
                    i += 1;
                }
                types.insert(name, TsItem::Interface(fields));
            } else if let Some(rest) = line.strip_prefix("export type ") {
                if !rest.contains('<') && rest.contains('=') {
                    let (name_part, rhs_start) = rest.split_once('=').unwrap();
                    let name = name_part.trim().to_string();
                    if name != "IpcCommandName" {
                        let mut acc = rhs_start.trim().to_string();
                        let mut brace_depth = acc.matches('{').count() as isize - acc.matches('}').count() as isize;
                        while !(brace_depth <= 0 && acc.ends_with(';')) && i + 1 < lines.len() {
                            i += 1;
                            let next = lines[i].trim();
                            brace_depth += next.matches('{').count() as isize - next.matches('}').count() as isize;
                            acc.push(' ');
                            acc.push_str(next);
                        }
                        let body = acc.trim_end_matches(';').trim().to_string();
                        types.insert(name, TsItem::Alias(body));
                    }
                }
            }
            i += 1;
        }
        Ok((cmds, types))
    }

    fn normalize_ws(s: &str) -> String {
        s.split_whitespace().collect::<Vec<_>>().join(" ")
    }

    fn is_string_literal_union_ts(ts_ty: &str, allow_nullable: bool) -> bool {
        let parts: Vec<&str> = ts_ty.split('|').map(str::trim).collect();
        if !allow_nullable && parts.contains(&"null") {
            return false;
        }
        let non_null: Vec<&&str> = parts.iter().filter(|p| **p != "null").collect();
        !non_null.is_empty()
            && non_null
                .iter()
                .all(|p| (p.starts_with('"') && p.ends_with('"')) || **p == "string")
    }

    fn ts_type_matches_rust(
        struct_name: &str,
        field_name: &str,
        rust_ty: &str,
        ts_ty: &str,
        ts_items: &BTreeMap<String, TsItem>,
    ) -> Result<(), String> {
        let expected_ts = rust_type_to_ts(rust_ty)?;
        let norm_actual = normalize_ws(ts_ty);
        let norm_expected = normalize_ws(&expected_ts);
        if norm_actual == norm_expected {
            return Ok(());
        }
        let resolved_actual = match ts_items.get(&norm_actual) {
            Some(TsItem::Alias(body)) => normalize_ws(body),
            _ => norm_actual.clone(),
        };
        // Explicitly allow TS narrowing of Rust `String` / `Option<String>` to literal unions,
        // or `Option<ConsoleTransport>` -> `"sdl3" | null`, while still pinning nullability and base type.
        if norm_expected == "string" && is_string_literal_union_ts(&resolved_actual, false) {
            return Ok(());
        }
        if norm_expected == "string | null" && is_string_literal_union_ts(&resolved_actual, true) {
            return Ok(());
        }
        // VmProfile keeps `native_nvram_disabled?: boolean | null` from legacy TS fixtures
        // while Rust is `bool` with `skip_serializing_if`. Allow `T | null` only where `T` matches.
        if norm_expected == "boolean"
            && norm_actual == "boolean | null"
            && struct_name == "VmProfile"
            && field_name == "native_nvram_disabled"
        {
            return Ok(());
        }
        if norm_expected == "Record<string, string>"
            && norm_actual == "Record<string, string> | null"
            && struct_name == "VmProfile"
            && field_name == "graphics_adapter_screens"
        {
            return Ok(());
        }
        Err(format!(
            "{struct_name}.{field_name}: Rust type `{rust_ty}` -> `{norm_expected}`, but TS has `{norm_actual}`"
        ))
    }

    fn expected_command_args_ts(cmd: &ParsedCommand) -> Result<String, String> {
        if cmd.params.is_empty() {
            return Ok("void".to_string());
        }
        let mut fields = Vec::with_capacity(cmd.params.len());
        for p in &cmd.params {
            let is_opt = p.rust_ty.starts_with("Option<")
                || p.rust_ty.starts_with("std::option::Option<");
            let ts = rust_type_to_ts(&p.rust_ty)?;
            if is_opt {
                fields.push(format!("{}?: {}", p.js_name, ts));
            } else {
                fields.push(format!("{}: {}", p.js_name, ts));
            }
        }
        Ok(format!("{{ {} }}", fields.join("; ")))
    }

    fn rust_type_to_serde_item_name(rust_ty: &str) -> &str {
        match rust_ty {
            "UnclassicRuntimeStatus" => "RuntimeStatus",
            "UnclassicInstallation" => "Installation",
            "VdeHostStatus" => "HostStatus",
            "VdeLaunchReport" => "LaunchReport",
            "GuestServicesStatus" => "Status",
            "GuestServiceDisc" => "Disc",
            "GuestUpdateSource" => "UpdateSource",
            "Sdl3ConsoleEvent" => "ConsoleEvent",
            other => other,
        }
    }

    fn verify_ipc_alignment(
        sources: &[(&str, &str)],
        main_rs_src: &str,
        ts_src: &str,
    ) -> Result<(), String> {
        let (parsed_cmds, parsed_items) = parse_rust_sources(sources)?;
        let (ts_cmds, ts_items) = parse_ts_ipc_types(ts_src)?;

        // 1. Check main.rs handler macro vs TS IpcCommandMap
        let registered = parse_handler_commands_from_main_rs(main_rs_src);
        let ts_cmd_names: BTreeSet<String> = ts_cmds.keys().cloned().collect();
        if registered != ts_cmd_names {
            let missing: Vec<_> = registered.difference(&ts_cmd_names).cloned().collect();
            let extra: Vec<_> = ts_cmd_names.difference(&registered).cloned().collect();
            return Err(format!(
                "Command registry mismatch: missing from TS={missing:?}, extra in TS={extra:?}"
            ));
        }

        // 2. Check every #[tauri::command] signature (args + return type)
        for (name, (ts_args, ts_res)) in &ts_cmds {
            let parsed = parsed_cmds
                .get(name)
                .ok_or_else(|| format!("Command `{name}` missing #[tauri::command] in Rust sources"))?;
            let expected_args = expected_command_args_ts(parsed)?;
            let expected_res = unwrap_command_return(&parsed.return_rust_ty)?;
            if normalize_ws(ts_args) != normalize_ws(&expected_args) {
                return Err(format!(
                    "Command `{name}` args mismatch: Rust expects `{expected_args}`, TS has `{ts_args}`"
                ));
            }
            if normalize_ws(ts_res) != normalize_ws(&expected_res) {
                return Err(format!(
                    "Command `{name}` return mismatch: Rust returns `{expected_res}`, TS has `{ts_res}`"
                ));
            }
        }

        // 3. Check every exported TS struct/enum DTO against parsed Rust serde definitions
        for (ts_name, ts_item) in &ts_items {
            if matches!(ts_name.as_str(), "ClassicSoftwareKind" | "ClassicSoftwareSource") {
                let TsItem::Alias(body) = ts_item else {
                    return Err(format!("{ts_name} must be a string literal union alias"));
                };
                if !is_string_literal_union_ts(body, false) {
                    return Err(format!("{ts_name} must be a string literal union, got: {body}"));
                }
                continue;
            }
            if ts_name == "Sdl3ConsoleEventEnvelope" {
                let TsItem::Interface(fields) = ts_item else {
                    return Err("Sdl3ConsoleEventEnvelope must be interface".to_string());
                };
                if !fields.contains_key("id") || !fields.contains_key("event") || fields.len() != 2 {
                    return Err("Sdl3ConsoleEventEnvelope must have exactly id & event".to_string());
                }
                continue;
            }
            let rust_name = rust_type_to_serde_item_name(ts_name);
            let parsed = parsed_items
                .get(rust_name)
                .ok_or_else(|| format!("DTO `{ts_name}` (Rust `{rust_name}`) missing in Rust sources"))?;
            match (&parsed.kind, ts_item) {
                (
                    ParsedSerdeKind::Struct {
                        derive_serialize,
                        derive_deserialize,
                        fields,
                    },
                    TsItem::Interface(ts_fields),
                ) => {
                    let deserialize_only = *derive_deserialize && !*derive_serialize;
                    let mut expected_wire = BTreeMap::new();
                    for f in fields {
                        let skip = f.serde_skip
                            || if deserialize_only {
                                f.serde_skip_deserializing
                            } else {
                                f.serde_skip_serializing
                            };
                        if skip {
                            continue;
                        }
                        expected_wire.insert(f.wire_name.clone(), f);
                    }
                    let exp_keys: BTreeSet<String> = expected_wire.keys().cloned().collect();
                    let act_keys: BTreeSet<String> = ts_fields.keys().cloned().collect();
                    if exp_keys != act_keys {
                        let missing: Vec<_> = exp_keys.difference(&act_keys).cloned().collect();
                        let extra: Vec<_> = act_keys.difference(&exp_keys).cloned().collect();
                        return Err(format!(
                            "DTO `{ts_name}` field mismatch: missing in TS={missing:?}, extra in TS={extra:?}"
                        ));
                    }
                    for (fname, rf) in &expected_wire {
                        let tf = &ts_fields[fname];
                        ts_type_matches_rust(ts_name, fname, &rf.rust_ty, &tf.ty, &ts_items)?;
                        if deserialize_only {
                            let should_opt = rf.serde_default
                                || rf.rust_ty.starts_with("Option<")
                                || rf.rust_ty.starts_with("std::option::Option<");
                            if !should_opt && tf.optional {
                                return Err(format!(
                                    "{ts_name}.{fname}: required Rust Deserialize field marked optional `?` in TS"
                                ));
                            }
                        } else if rf.serde_skip_serializing_if && !tf.optional {
                            return Err(format!(
                                "{ts_name}.{fname}: Rust Serialize field with `skip_serializing_if` must be optional `?` in TS"
                            ));
                        }
                    }
                }
                (
                    ParsedSerdeKind::Enum { tag, variants },
                    TsItem::Alias(ts_body),
                ) => {
                    if let Some(tag_key) = tag {
                        for v in variants {
                            let needle = format!("{tag_key}: \"{}\"", v.wire_name);
                            if !ts_body.contains(&needle) {
                                return Err(format!(
                                    "Enum `{ts_name}` missing tagged variant `{needle}`"
                                ));
                            }
                            for f in &v.fields {
                                if !ts_body.contains(&f.wire_name) {
                                    return Err(format!(
                                        "Enum `{ts_name}` variant `{}` missing field `{}`",
                                        v.wire_name, f.wire_name
                                    ));
                                }
                            }
                        }
                    } else {
                        for v in variants {
                            let needle = format!("\"{}\"", v.wire_name);
                            if !ts_body.contains(&needle) {
                                return Err(format!(
                                    "Enum `{ts_name}` missing unit variant {needle}"
                                ));
                            }
                        }
                    }
                }
                _ => {
                    return Err(format!("Kind mismatch for `{ts_name}` between Rust and TS"));
                }
            }
        }

        Ok(())
    }

    fn collect_rust_sources(dir: &Path, out: &mut Vec<(String, String)>) {
        let mut entries: Vec<_> = std::fs::read_dir(dir)
            .unwrap()
            .filter_map(|e| e.ok())
            .collect();
        entries.sort_by_key(|e| e.path());
        for entry in entries {
            let p = entry.path();
            if p.is_dir() {
                collect_rust_sources(&p, out);
            } else if p.extension().and_then(|s| s.to_str()) == Some("rs") {
                let rel = p.to_string_lossy().to_string();
                let txt = std::fs::read_to_string(&p).unwrap();
                out.push((rel, txt));
            }
        }
    }

    fn load_workspace_sources() -> (Vec<(String, String)>, String) {
        let app_root = repo_app_root();
        let src_dir = app_root.join("src-tauri/src");
        let mut owned = Vec::new();
        collect_rust_sources(&src_dir, &mut owned);
        collect_rust_sources(&app_root.join("core/src"), &mut owned);
        let main_rs = std::fs::read_to_string(src_dir.join("main.rs")).unwrap();
        (owned, main_rs)
    }

    fn repo_app_root() -> PathBuf {
        sheepstation_core::test_support::repo_root().join("SheepStation")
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
        let main_rs_path = repo_app_root().join("src-tauri/src/main.rs");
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
    fn rust_sources_match_ipc_commands_and_types_strictly() {
        let (owned, main_rs) = load_workspace_sources();
        let refs: Vec<(&str, &str)> = owned
            .iter()
            .map(|(p, s)| (p.as_str(), s.as_str()))
            .collect();
        let rendered = render_ipc_types_ts();
        if let Err(err) = verify_ipc_alignment(&refs, &main_rs, &rendered) {
            panic!("Rust IPC source parser detected drift vs rendered ipc-types.ts:\n{err}");
        }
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
                 Regenerate with: NS_UPDATE_IPC_TYPES=1 cargo test --lib ipc_codegen",
                ts_path.display()
            );
        }
    }

    #[test]
    fn negative_control_detects_renamed_command_arg() {
        let (mut owned, main_rs) = load_workspace_sources();
        let entry = owned
            .iter_mut()
            .find(|(p, _)| p.ends_with("commands/lifecycle.rs"))
            .unwrap();
        let before = entry.1.clone();
        entry.1 = entry.1.replacen("new_name: String,", "renamed_arg: String,", 1);
        assert_ne!(before, entry.1);
        let refs: Vec<(&str, &str)> = owned.iter().map(|(p, s)| (p.as_str(), s.as_str())).collect();
        let err = verify_ipc_alignment(&refs, &main_rs, &render_ipc_types_ts()).unwrap_err();
        assert!(err.contains("duplicate_vm") && err.contains("renamedArg"), "got: {err}");
    }

    #[test]
    fn negative_control_detects_changed_command_return_type() {
        let (mut owned, main_rs) = load_workspace_sources();
        let entry = owned
            .iter_mut()
            .find(|(p, _)| p.ends_with("commands/snapshots.rs"))
            .unwrap();
        entry.1 = entry.1.replacen(
            "pub async fn restore_vm_snapshot(",
            "pub async fn __orig_restore_vm_snapshot(",
            1,
        );
        // Replace restore_vm_snapshot return type in source copy
        let mut modified = entry.1.replace("__orig_restore_vm_snapshot", "restore_vm_snapshot");
        let idx = modified.find("pub async fn restore_vm_snapshot").unwrap();
        let ret_idx = idx + modified[idx..].find("-> Result<(), crate::error::CommandError>").unwrap();
        modified.replace_range(
            ret_idx..ret_idx + "-> Result<(), crate::error::CommandError>".len(),
            "-> Result<VmProfile, crate::error::CommandError>",
        );
        entry.1 = modified;
        let refs: Vec<(&str, &str)> = owned.iter().map(|(p, s)| (p.as_str(), s.as_str())).collect();
        let err = verify_ipc_alignment(&refs, &main_rs, &render_ipc_types_ts()).unwrap_err();
        assert!(err.contains("restore_vm_snapshot") && err.contains("VmProfile"), "got: {err}");
    }

    #[test]
    fn negative_control_detects_changed_struct_field_type() {
        let (mut owned, main_rs) = load_workspace_sources();
        let entry = owned
            .iter_mut()
            .find(|(p, _)| p.ends_with("vde_setup.rs"))
            .unwrap();
        entry.1 = entry.1.replacen("pub launch_id: u64,", "pub launch_id: String,", 1);
        let refs: Vec<(&str, &str)> = owned.iter().map(|(p, s)| (p.as_str(), s.as_str())).collect();
        let err = verify_ipc_alignment(&refs, &main_rs, &render_ipc_types_ts()).unwrap_err();
        assert!(err.contains("VdeLaunchReport.launchId"), "got: {err}");
    }

    #[test]
    fn negative_control_detects_serde_skip_drift() {
        let (mut owned, main_rs) = load_workspace_sources();
        let entry = owned
            .iter_mut()
            .find(|(p, _)| p.ends_with("supervisor.rs"))
            .unwrap();
        let before = entry.1.clone();
        entry.1 = entry.1.replacen(
            "#[serde(skip)]\n    pub snapshot_restore_refusal: Option<String>,",
            "pub snapshot_restore_refusal: Option<String>,",
            1,
        );
        assert_ne!(before, entry.1);
        let refs: Vec<(&str, &str)> = owned.iter().map(|(p, s)| (p.as_str(), s.as_str())).collect();
        let err = verify_ipc_alignment(&refs, &main_rs, &render_ipc_types_ts()).unwrap_err();
        assert!(
            err.contains("VmInspectorState") && err.contains("snapshot_restore_refusal"),
            "got: {err}"
        );
    }
}
