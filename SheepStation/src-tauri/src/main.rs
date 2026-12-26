#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use sheepstation_core::{
    app_updater, boot_admission, bug_report, console_frame, emulator_locator, engine_identity,
    error, full_state, guest_services, guest_settings, guest_tools,
    mac_pointer, machine_type, manifest_store, mcp, media_devices, media_health,
    media_ops, native_launcher, native_target, newclassic_snapshot, ns_flock, nvram_cli, nvram_ownership,
    nvram_reset, prefs, printer, ram_policy, rpc_client, sheepvm_import, shutdown_watch, snapshots,
    software_update, staging_ops, system_architecture, unclassic_model, unclassic_runtime,
    vde_setup, volumes,
};

mod unclassic;
mod unclassic_mac;
// Keep the supervisor-dependent worker tests in this executable so their
// existing --exact self-exec names continue to select the same tests.
mod vm {
    pub use sheepstation_core::vm::*;
    #[cfg(test)]
    mod tests;
}
mod dock_emblem;
mod acknowledgements;
mod ipc_codegen;
mod supervisor;
mod acceptance_cli;
mod commands;
#[cfg(test)]
#[path = "main_tests.rs"]
mod main_tests;
#[cfg(test)]
#[path = "lifecycle_drop_tests.rs"]
mod lifecycle_drop_tests;

use std::collections::{HashMap, HashSet};
#[cfg(test)]
use std::process::{Command, Stdio};
#[cfg(test)]
use vm::VmProfile;
#[cfg(test)]
use boot_admission::LaunchQueueState;
use std::sync::{atomic::{AtomicBool, AtomicU64, Ordering}, Arc, Mutex};
use tauri::{Emitter, Manager, State};

use acceptance_cli::*;
use commands::menus::*;
use commands::staging::StageOperations;
use error::CommandError;
use supervisor::*;

/// The public source repository, the one place the backend names it (#3651).
///
/// WHY (technical): the frontend twin is `PROJECT_REPO_URL` in `src/shared/project-links.ts`;
/// keep the two identical. The private development repository (`khawkins98/NewSheep`) is not
/// reachable by public users, so nothing the app writes or shows may name it.
/// WHY (plain): a bug report that tells the user where to file it must name a page they can open.
///
/// Limit: the public repository is created at the cutover (#3646). Until then this URL 404s,
/// including for the maintainer.
pub(crate) const PROJECT_REPO_URL: &str = "https://github.com/khawkins98/SheepStation";

// Thin Tauri command delegates retained here so existing cross-layer contract tests
// (`test_extfs_multiroot.py`, `test_seamless_live_toggle.py`) continue to verify handler wiring.
#[tauri::command]
fn list_shared_folder_roots(
    id: String,
    state: State<AppState>,
) -> Result<Vec<commands::volumes::SharedFolderRoot>, CommandError> {
    commands::volumes::list_shared_folder_roots_impl(id, state).map_err(CommandError::from)
}

#[tauri::command]
fn add_shared_folder_root(
    id: String,
    path: String,
    label: Option<String>,
    read_only: bool,
    state: State<AppState>,
) -> Result<commands::volumes::SharedFolderRoot, CommandError> {
    commands::volumes::add_shared_folder_root_impl(id, path, label, read_only, state).map_err(CommandError::from)
}

#[tauri::command]
fn remove_shared_folder_root(
    id: String,
    path: String,
    state: State<AppState>,
) -> Result<(), CommandError> {
    commands::volumes::remove_shared_folder_root_impl(id, path, state).map_err(CommandError::from)
}

#[tauri::command]
async fn set_vm_seamless(
    id: String,
    want: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, CommandError> {
    commands::lifecycle::set_vm_seamless_impl(id, want, state, app).await
}

#[tauri::command]
async fn get_vm_seamless(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, CommandError> {
    commands::lifecycle::get_vm_seamless_impl(id, state, app).await
}

#[allow(dead_code)]
fn apply_seamless_setting_dispatch(pf: &mut prefs::PrefsFile, key: &str, value: &str) -> bool {
    if key == "seamless" {
        pf.remove_all("seamless");
        if value == "true" {
            pf.set("seamless", "true");
        }
        return true;
    }
    false
}

#[cfg(test)]
use commands::{lifecycle::*, optical::*, rpc::*, snapshots::*, staging::*, volumes::*};

macro_rules! silicon_sheep_invoke_handler {
    ($($extra:path),* $(,)?) => {
        tauri::generate_handler![
            commands::lifecycle::list_vms,
            commands::lifecycle::get_vm_media_health,
            commands::staging::software_update_offers,
            commands::staging::apply_software_update_offer,
            commands::staging::defer_software_update_offer,
            commands::staging::decline_software_update_offer,
            commands::lifecycle::get_vm_launch_times,
            commands::lifecycle::get_machine_type_status,
            commands::lifecycle::get_ram_policy,
            commands::lifecycle::get_system_architecture_policy,
            commands::lifecycle::get_vm_policies,
            commands::lifecycle::get_guest_vm_runtime_status,
            commands::lifecycle::get_launch_queue_state,
            commands::lifecycle::get_shutdown_watch,
            commands::lifecycle::get_launch_admission_timeout,
            commands::lifecycle::library_load_error,
            commands::staging::open_printed_file,
            commands::staging::reveal_printed_file,
            commands::staging::list_host_printers,
            commands::staging::print_printed_file,
            commands::staging::install_pdf_converter,
            commands::staging::remove_pdf_converter,
            commands::volumes::reveal_vm_library,
            commands::volumes::library_location,
            commands::volumes::native_system_disk_bytes,
            commands::staging::staged_cache_status,
            unclassic::unclassic_runtime_status,
            unclassic::install_unclassic_runtime,
            unclassic::remove_unclassic_runtime,
            unclassic_mac::unclassic_availability,
            commands::staging::clear_staged_cache,
            commands::staging::reveal_staged_cache,
            commands::staging::get_developer_tools,
            commands::menus::sync_mac_menu,
            commands::staging::set_developer_tools,
            commands::lifecycle::take_pending_app_quit,
            commands::lifecycle::get_quit_blocking_vm_ids,
            commands::lifecycle::confirm_app_quit,
            commands::volumes::disk_size_gb,
            commands::lifecycle::create_vm,
            commands::lifecycle::delete_vm,
            commands::lifecycle::duplicate_vm,
            commands::lifecycle::mark_vm_installed,
            commands::lifecycle::boot_native_installer_again,
            commands::lifecycle::locate_native_installer,
            commands::lifecycle::verify_rom,
            commands::lifecycle::set_newworld_rom_override,
            commands::lifecycle::get_target_support,
            commands::staging::get_faq,
            acknowledgements::get_third_party_acknowledgements,
            commands::lifecycle::preflight_newworld_media,
            commands::lifecycle::check_system_disk_preformat,
            commands::volumes::native_system_disk_choices,
            commands::volumes::check_native_system_disk_capacity,
            commands::lifecycle::preflight_newworld_system_disk,
            commands::staging::stage_software,
            commands::staging::begin_software_operation,
            commands::staging::cancel_software_operation,
            commands::staging::close_software_cancellation,
            commands::staging::finish_software_operation,
            commands::staging::list_catalog,
            commands::staging::list_classic_software,
            commands::staging::stage_classic_software,
            commands::staging::list_host_runs,
            commands::staging::resolve_catalog_entry,
            commands::optical::insert_runtime_optical,
            commands::optical::eject_runtime_optical,
            commands::optical::guest_tools_status,
            commands::optical::insert_guest_tools,
            commands::optical::set_guest_tools_prompt_dismissed,
            commands::volumes::get_writable_volumes,
            commands::volumes::resolve_writable_volume_path,
            commands::volumes::create_work_disk,
            commands::volumes::attach_library_volume,
            commands::volumes::attach_classic_software_volume,
            commands::volumes::attach_local_writable_volume,
            commands::volumes::attach_writable_volume,
            commands::volumes::detach_writable_volume,
            commands::volumes::forget_writable_volume,
            commands::volumes::discard_retained_handover,
            commands::volumes::drop_files_on_volume,
            commands::volumes::preview_drop_name_changes,
            commands::volumes::preview_put_back_name_changes,
            commands::volumes::apply_put_back_name_changes,
            commands::volumes::hand_over_volume,
            commands::volumes::put_volume_back,
            commands::volumes::retry_retained_put_back,
            commands::volumes::reveal_volume_folder,
            commands::volumes::get_exchange_disk_plan,
            commands::volumes::create_exchange_disk,
            commands::volumes::get_removable_disk_import_plan,
            commands::volumes::import_removable_disk,
            commands::volumes::reconnect_removable_disk,
            commands::volumes::disconnect_exchange_disk,
            commands::volumes::import_exchange_file,
            commands::volumes::export_exchange_file,
            commands::optical::set_newworld_media,
            commands::volumes::get_vm_prefs,
            commands::volumes::get_vde_host_status,
            commands::rpc::get_vde_launch_report,
            commands::lifecycle::update_vm_setting,
            commands::lifecycle::choose_start_graphics,
            commands::volumes::reset_native_nvram,
            commands::lifecycle::set_startup_sound,
            commands::lifecycle::use_default_startup_sound,
            commands::volumes::guest_depot,
            commands::volumes::guest_services_status,
            commands::volumes::set_shared_folder,
            list_shared_folder_roots,
            add_shared_folder_root,
            remove_shared_folder_root,
            commands::volumes::add_vm_disk,
            commands::volumes::resize_disk,
            commands::volumes::remove_vm_disk,
            commands::lifecycle::launch_vm,
            commands::lifecycle::show_vm_window,
            commands::lifecycle::hide_vm_window,
            commands::lifecycle::request_guest_shutdown,
            commands::lifecycle::request_guest_restart,
            commands::lifecycle::force_stop_vm,
            commands::lifecycle::get_running_vms,
            commands::staging::check_emulator_status,
            commands::staging::set_emulator_binary_path,
            commands::staging::use_bundled_emulator,
            commands::volumes::import_from_prefs,
            commands::lifecycle::get_vm_screenshot,
            commands::lifecycle::capture_vm_console_screenshot,
            commands::lifecycle::get_vm_console_transport,
            commands::lifecycle::set_vm_window_title,
            commands::lifecycle::set_vm_host_audio_quiet,
            commands::lifecycle::set_vm_sleep,
            commands::lifecycle::get_vm_sleep,
            commands::lifecycle::get_sleeping_vms,
            commands::snapshots::save_vm_snapshot,
            commands::snapshots::suspend_vm_to_disk,
            commands::snapshots::list_vm_snapshots,
            commands::snapshots::restore_vm_snapshot,
            commands::snapshots::delete_vm_snapshot,
            commands::snapshots::assess_update_snapshot_impact,
            commands::lifecycle::get_vm_window_frame,
            commands::lifecycle::set_vm_window_frame,
            commands::lifecycle::set_vm_fullscreen,
            set_vm_seamless,
            get_vm_seamless,
            commands::volumes::list_host_media_devices,
            commands::volumes::request_media_permission,
            commands::volumes::set_vm_media_capture,
            commands::volumes::get_vm_media_capture,
            commands::lifecycle::sync_vm_sdl3_chrome,
            commands::lifecycle::activate_host_app_macos,
            commands::lifecycle::raise_vm_window,
            commands::rpc::get_vm_inspector,
            commands::rpc::rpc_set_input_lockout,
            commands::rpc::rpc_set_mouse_grab,
            commands::rpc::rpc_set_frameskip,
            commands::rpc::rpc_set_cpu_speed,
            commands::rpc::rpc_display_resize,
            commands::rpc::rpc_get_stats,
            commands::rpc::rpc_dump_registers,
            commands::rpc::rpc_read_memory,
            commands::rpc::rpc_ui_snapshot,
            commands::rpc::rpc_get_profile,
            commands::rpc::rpc_get_fallbacks,
            commands::rpc::rpc_get_timing,
            commands::rpc::rpc_get_opcode_mix,
            commands::rpc::rpc_get_heatmap,
            commands::rpc::read_file_contents,
            commands::rpc::save_profile_session,
            commands::rpc::generate_bug_report,
            commands::volumes::open_vm_logs_folder,
            commands::volumes::reveal_vm_in_finder,
            commands::snapshots::get_vm_backup_plan,
            commands::snapshots::list_vm_backups,
            commands::snapshots::backup_vm_disk,
            commands::snapshots::restore_vm_backup,
            commands::snapshots::revert_newclassic_snapshot,
            commands::snapshots::delete_newclassic_snapshot,
            commands::staging::clear_quarantine,
            commands::staging::check_quarantine,
            commands::volumes::export_mac_pointer,
            commands::volumes::open_mac_pointer,
            commands::volumes::inspect_sheepvm_bundle,
            commands::volumes::import_sheepvm_bundle,
            commands::volumes::check_file_quarantine,
            commands::staging::take_pending_open_paths,
            commands::mcp::mcp_get_status,
            commands::mcp::mcp_list_clients,
            commands::mcp::mcp_pair_client,
            commands::mcp::mcp_rotate_client_token,
            commands::mcp::mcp_revoke_client,
            commands::mcp::mcp_revoke_all_clients,
            commands::mcp::mcp_revoke_client_grant,
            commands::mcp::mcp_pending_consents,
            commands::mcp::mcp_respond_consent,
            commands::mcp::mcp_list_control_statuses,
            commands::mcp::mcp_stop_control,
            commands::mcp::mcp_pause_control,
            commands::mcp::mcp_resume_control,
            commands::mcp::mcp_query_audit,
            commands::mcp::mcp_clear_audit,
            commands::mcp::mcp_export_audit
            $(, $extra)*
        ]
    };
}


fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.get(1).is_some_and(|arg| arg == "--nvram-exec") {
        std::process::exit(nvram_cli::run(&args[2..]).unwrap_or_else(|detail| {
            eprintln!("NVRAM-EXEC: REFUSED {detail}");
            2
        }));
    }
    if args.get(1).is_some_and(|arg| arg == "--acceptance") {
        let code = match run_acceptance_cli(&args[2..]) {
            Ok(code) => code,
            Err(detail) => {
                acceptance_emit(serde_json::json!({"event": "error", "detail": detail}));
                2
            }
        };
        std::process::exit(code);
    }

    let initial_open_paths = match parse_open_paths_from_args(&args) {
        Ok(paths) => paths,
        Err(detail) => {
            eprintln!("{}", detail);
            std::process::exit(2);
        }
    };

    let ui_acceptance = match parse_ui_acceptance_library(&args) {
        Err(detail) => {
            eprintln!("{}", detail);
            std::process::exit(2);
        }
        Ok(None) => false,
        Ok(Some(library)) => {
            #[cfg(feature = "ui-test")]
            {
                if let Err(detail) = vm::set_acceptance_vm_library(std::path::Path::new(library).into()) {
                    eprintln!("ui acceptance refused: {}", detail);
                    std::process::exit(2);
                }
                // #3712: say where this test process keeps its data, so a log shows at once
                // whether WebKit storage was redirected (CFFIXED_USER_HOME, set by the WebDriver
                // harness) or would land in the real app's ~/Library folders.
                eprintln!(
                    "[ui-test] library={} staged={} webkit-home={}",
                    library,
                    staged_cache_dir().display(),
                    std::env::var("CFFIXED_USER_HOME").unwrap_or_else(|_| "UNSET (real ~/Library)".into())
                );
                true
            }
            #[cfg(not(feature = "ui-test"))]
            {
                let _ = library;
                eprintln!("ui acceptance is unavailable in this build");
                std::process::exit(2);
            }
        }
    };

    let builder = tauri::Builder::default()
        .plugin(tauri_plugin_shell::init())
        .plugin(tauri_plugin_dialog::init());
    #[cfg(feature = "ui-test")]
    let builder = if ui_acceptance {
        builder
            .plugin(tauri_plugin_wdio::init())
            .plugin(tauri_plugin_wdio_webdriver::init())
    } else {
        builder
    };
    #[cfg(not(feature = "ui-test"))]
    let builder = {
        debug_assert!(!ui_acceptance);
        builder
    };

    let mcp_dir = mcp::bridge::default_mcp_dir();
    let mcp_runtime = Arc::new(
        mcp::McpRuntime::open(&mcp_dir).unwrap_or_else(|err| {
            eprintln!("[MCP] Falling back to temp dir for MCP runtime: {err}");
            let fallback = std::env::temp_dir().join(format!("ss-mcp-runtime-{}", std::process::id()));
            mcp::McpRuntime::open(&fallback).expect("open fallback MCP runtime")
        }),
    );

    let builder = builder
        .manage(StageOperations::default())
        .manage(PendingOpenQueue::new(initial_open_paths))
        .manage(WebviewZoomState::default())
        .manage(AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: AtomicBool::new(false),
            library_ready: AtomicBool::new(false),
            app_quitting: AtomicBool::new(false),
            mcp: mcp_runtime,
            mcp_frame_tracker: Arc::new(mcp::rpc_backend::RpcFrameTracker::default()),
        })
        .setup(|app| {
            use tauri::menu::{MenuBuilder, MenuItemBuilder, PredefinedMenuItem, SubmenuBuilder};

            // Accelerators are assigned only where they are unambiguous. Force Stop deliberately
            // has none: it is host termination of a running guest, and a destructive verb should
            // not be one keystroke away from a verb beside it in the same menu.
            let start = MenuItemBuilder::with_id("mac.start", "Start")
                .accelerator("CmdOrCtrl+Shift+R")
                .build(app)?;
            let shut_down = MenuItemBuilder::with_id("mac.shutdown", "Shut Down")
                .accelerator("CmdOrCtrl+Shift+D")
                .build(app)?;
            let restart = MenuItemBuilder::with_id("mac.restart", "Restart").build(app)?;
            let save_snapshot =
                MenuItemBuilder::with_id("mac.savesnapshot", "Save Snapshot").build(app)?;
            let suspend = MenuItemBuilder::with_id("mac.suspend", "Suspend & Close").build(app)?;
            let force_stop = MenuItemBuilder::with_id("mac.forcestop", "Force Stop").build(app)?;
            // No accelerator. Cmd-comma is the macOS shortcut for APP settings, and it used to
            // open a per-Mac document window instead -- see the IA spec, section 3.1.
            let configure = MenuItemBuilder::with_id("mac.configure", "Mac Settings…").build(app)?;
            let insert_disc =
                MenuItemBuilder::with_id("devices.insertdisc", "Insert Disc…").build(app)?;
            // No accelerator, matching insert_disc/eject_disc beside it -- none of the three
            // optical-drive items claims a keystroke.
            let software_library =
                MenuItemBuilder::with_id("devices.softwarelibrary", "Software Library…")
                    .build(app)?;
            let eject_disc =
                MenuItemBuilder::with_id("devices.ejectdisc", "Eject Disc").build(app)?;
            let attach_work_disk =
                MenuItemBuilder::with_id("devices.workdisk.attach", "Create Work Disk\u{2026}")
                    .build(app)?;
            let attach_writable_disk_image = MenuItemBuilder::with_id(
                "devices.workdisk.attachimage",
                "Attach Writable Disk Image\u{2026}",
            )
            .build(app)?;
            let detach_work_disk =
                MenuItemBuilder::with_id("devices.workdisk.detach", "Detach Work Disk")
                    .build(app)?;
            // No accelerator here on purpose. The release chord is owned by the `hotkey`
            // pref (a bitmask, default Ctrl), which the in-guest overlay already derives its
            // text from. Hardcoding Cmd-Shift-F5 gave the one verb three different spellings
            // -- this item, the toolbar tooltip, and the overlay -- and put it one modifier
            // from the system VoiceOver toggle, needing `fn` on every Mac shipped this decade.
            let lock_input =
                MenuItemBuilder::with_id("devices.lockinput", "Lock Input to Window").build(app)?;
            let release_input =
                MenuItemBuilder::with_id("devices.release", "Release Input").build(app)?;
            let full_screen = MenuItemBuilder::with_id("view.fullscreen", "Full Screen")
                .accelerator("CmdOrCtrl+Ctrl+F")
                .build(app)?;
            let seamless = MenuItemBuilder::with_id("view.seamless", "Seamless Mode")
                .build(app)?;
            let zoom_in = MenuItemBuilder::with_id("view.zoom_in", "Zoom In")
                .accelerator("CmdOrCtrl+Shift+=")
                .build(app)?;
            let zoom_out = MenuItemBuilder::with_id("view.zoom_out", "Zoom Out")
                .accelerator("CmdOrCtrl+Shift+-")
                .build(app)?;
            let zoom_reset = MenuItemBuilder::with_id("view.zoom_reset", "Actual Size")
                .accelerator("CmdOrCtrl+Shift+0")
                .build(app)?;

            // Additional per-Mac and library verbs that previously existed only as buttons.
            // The whole management layer was unreachable by keyboard or menu -- New Mac,
            // Import, Duplicate, Show Files, Bug Report and Delete were Library buttons only.
            let new_mac = MenuItemBuilder::with_id("file.newmac", "New Mac\u{2026}")
                .accelerator("CmdOrCtrl+Shift+N")
                .build(app)?;
            let import_settings =
                MenuItemBuilder::with_id("file.import", "Import SheepShaver Settings\u{2026}").build(app)?;
            let open_mac = MenuItemBuilder::with_id("file.openmac", "Open Mac").build(app)?;
            let rename = MenuItemBuilder::with_id("mac.rename", "Rename\u{2026}").build(app)?;
            let duplicate = MenuItemBuilder::with_id("mac.duplicate", "Duplicate").build(app)?;
            let show_files =
                MenuItemBuilder::with_id("mac.showfiles", "Show Files in Finder").build(app)?;
            let mark_installed =
                MenuItemBuilder::with_id("mac.markinstalled", "Finish Installation\u{2026}")
                    .build(app)?;
            let boot_installer =
                MenuItemBuilder::with_id("mac.bootinstaller", "Boot Installer Again").build(app)?;
            // No accelerator, ever. It is the one verb that destroys a Mac and its disks, and
            // it sits next to harmless neighbours.
            let delete_mac = MenuItemBuilder::with_id("mac.delete", "Delete\u{2026}").build(app)?;
            let emulator_window =
                MenuItemBuilder::with_id("view.emulatorwindow", "Show Emulator Window")
                    .build(app)?;
            let hide_emulator_window =
                MenuItemBuilder::with_id("view.hideemulatorwindow", "Hide Emulator Window")
                    .build(app)?;
            let inspector = MenuItemBuilder::with_id("view.inspector", "Inspector").build(app)?;
            let shared_folder =
                MenuItemBuilder::with_id("devices.sharedfolder", "Shared Folder\u{2026}")
                    .build(app)?;
            let bug_report =
                MenuItemBuilder::with_id("help.bugreport", "Create Bug Report\u{2026}")
                    .build(app)?;
            // Feedback lives in Help on macOS -- Safari's Report an Issue, Xcode's Report an
            // Issue -- not in File.
            let help_faq = MenuItemBuilder::with_id("help.faq", "SheepStation Help").build(app)?;
            let help_acknowledgements =
                MenuItemBuilder::with_id("help.acknowledgements", "Third-Party Acknowledgements\u{2026}")
                    .build(app)?;

            // File is library-global; every Machine item acts on one Mac. Splitting on that
            // line is what makes the target rule uniform.
            let file_menu = SubmenuBuilder::new(app, "File")
                .item(&new_mac)
                .item(&import_settings)
                .separator()
                .item(&open_mac)
                .item(&PredefinedMenuItem::close_window(app, None)?)
                .build()?;

            let machine_menu = SubmenuBuilder::new(app, "Machine")
                .item(&start)
                .item(&shut_down)
                .item(&restart)
                .separator()
                .item(&save_snapshot)
                .item(&suspend)
                .separator()
                .item(&force_stop)
                .separator()
                .item(&configure)
                .item(&rename)
                .item(&duplicate)
                .item(&show_files)
                .separator()
                .item(&mark_installed)
                .item(&boot_installer)
                .separator()
                .item(&delete_mac)
                .build()?;

            let view_menu = SubmenuBuilder::new(app, "View")
                .item(&full_screen)
                .item(&seamless)
                .separator()
                .item(&zoom_in)
                .item(&zoom_out)
                .item(&zoom_reset)
                .separator()
                .item(&emulator_window)
                .item(&hide_emulator_window)
                .item(&inspector)
                .build()?;

            // One submenu per device, each owning that device's whole lifecycle -- and, when
            // the device cannot be used, saying why at the point the user asks rather than in
            // a paragraph elsewhere. See the IA spec, section 3.9.3.
            //
            // The reason rows are built disabled and are added and removed by `sync_mac_menu`,
            // because a permanently present empty row reads as a broken menu.
            let optical_reason_item = MenuItemBuilder::with_id("devices.optical.reason", " ")
                .enabled(false)
                .build(app)?;
            let work_disk_reason_item = MenuItemBuilder::with_id("devices.workdisk.reason", " ")
                .enabled(false)
                .build(app)?;
            let shared_folder_reason_item =
                MenuItemBuilder::with_id("devices.sharedfolder.reason", " ")
                    .enabled(false)
                    .build(app)?;

            let insert_folder =
                MenuItemBuilder::with_id("devices.insertfolder", "Insert Folder\u{2026}")
                    .build(app)?;
            let optical_menu = SubmenuBuilder::new(app, "Optical Drive")
                .item(&insert_disc)
                .item(&software_library)
                .item(&insert_folder)
                .item(&eject_disc)
                .build()?;
            let work_disk_menu = SubmenuBuilder::new(app, "Work Disk")
                .item(&attach_work_disk)
                .item(&attach_writable_disk_image)
                .item(&detach_work_disk)
                .build()?;
            let shared_folder_menu = SubmenuBuilder::new(app, "Shared Folder")
                .item(&shared_folder)
                .build()?;

            let devices_menu = SubmenuBuilder::new(app, "Devices")
                .item(&optical_menu)
                .item(&work_disk_menu)
                .item(&shared_folder_menu)
                .separator()
                .item(&lock_input)
                .item(&release_input)
                .build()?;

            let help_menu = SubmenuBuilder::new(app, "Help")
                .item(&help_faq)
                .item(&help_acknowledgements)
                .separator()
                .item(&bug_report)
                .build()?;

            let app_settings = MenuItemBuilder::with_id("app.settings", "Settings\u{2026}")
                .accelerator("CmdOrCtrl+,")
                .build(app)?;
            let app_menu = SubmenuBuilder::new(app, "SheepStation")
                .item(&PredefinedMenuItem::about(app, None, None)?)
                .separator()
                .item(&app_settings)
                .separator()
                .item(&PredefinedMenuItem::services(app, None)?)
                .separator()
                .item(&PredefinedMenuItem::hide(app, None)?)
                .item(&PredefinedMenuItem::hide_others(app, None)?)
                .item(&PredefinedMenuItem::show_all(app, None)?)
                .separator()
                .item(
                    &MenuItemBuilder::with_id("app.quit", "Quit SheepStation")
                        .accelerator("CmdOrCtrl+Q")
                        .build(app)?,
                )
                .build()?;
            let edit_menu = SubmenuBuilder::new(app, "Edit")
                .item(&PredefinedMenuItem::undo(app, None)?)
                .item(&PredefinedMenuItem::redo(app, None)?)
                .separator()
                .item(&PredefinedMenuItem::cut(app, None)?)
                .item(&PredefinedMenuItem::copy(app, None)?)
                .item(&PredefinedMenuItem::paste(app, None)?)
                .item(&PredefinedMenuItem::select_all(app, None)?)
                .build()?;
            // No accelerator. Cmd-0 is a keystroke Classic Mac OS may want, and the host menu
            // bar would take it before the guest ever saw it -- macOS dispatches menu key
            // equivalents ahead of the responder chain. Reaching the Library is one click in
            // the Window menu, which is a far smaller cost than silently eating a guest key.
            let library = MenuItemBuilder::with_id("window.library", "Mac List").build(app)?;
            let window_menu = SubmenuBuilder::new(app, "Window")
                .item(&PredefinedMenuItem::minimize(app, None)?)
                .item(&PredefinedMenuItem::close_window(app, None)?)
                .separator()
                .item(&PredefinedMenuItem::bring_all_to_front(app, None)?)
                .separator()
                .item(&library)
                .build()?;

            let menu = MenuBuilder::new(app)
                .item(&app_menu)
                .item(&file_menu)
                .item(&edit_menu)
                .item(&machine_menu)
                .item(&view_menu)
                .item(&devices_menu)
                .item(&window_menu)
                .item(&help_menu)
                .build()?;
            app.set_menu(menu)?;

            app.manage(MacMenuItems {
                start,
                shut_down,
                restart,
                save_snapshot,
                suspend,
                force_stop,
                configure,
                insert_disc,
                software_library,
                insert_folder,
                eject_disc,
                attach_work_disk,
                attach_writable_disk_image,
                detach_work_disk,
                lock_input,
                release_input,
                full_screen,
                seamless,
                edit_menu,
                open_mac,
                rename,
                duplicate,
                show_files,
                mark_installed,
                boot_installer,
                delete_mac,
                emulator_window,
                hide_emulator_window,
                inspector,
                shared_folder,
                bug_report,
                optical_menu,
                optical_reason_item,
                work_disk_menu,
                work_disk_reason_item,
                shared_folder_menu,
                shared_folder_reason_item,
                window_menu: window_menu.clone(),
                window_items: std::sync::Mutex::new(Vec::new()),
            });

            // The menu acts on the front window, so the command goes to the focused window and is
            // dispatched by the same handler its buttons use -- the menu adds a route, not a
            // second implementation.
            app.on_menu_event(|app, event| {
                let id = event.id().0.clone();
                if id == "window.library" {
                    show_library_window(app);
                    return;
                }
                if let Some(label) = id.strip_prefix("window.focus.") {
                    // Offload RPC + process-tree inspection so the AppKit menu callback returns
                    // immediately, then activate on the main thread once the target PID is known.
                    let app_handle = app.clone();
                    let label = label.to_string();
                    tauri::async_runtime::spawn(async move {
                        let app_for_blocking = app_handle.clone();
                        let label_for_blocking = label.clone();
                        let pid = tauri::async_runtime::spawn_blocking(move || {
                            let app_state = app_for_blocking.state::<AppState>();
                            focus_running_vm_pid_for_menu(&label_for_blocking, &app_state)
                        })
                        .await
                        .ok()
                        .flatten();
                        let app_for_main = app_handle.clone();
                        let _ = app_handle.run_on_main_thread(move || {
                            if let Some(pid) = pid {
                                let _ = activate_macos_process_pid(pid);
                            } else if let Some(window) = app_for_main.get_webview_window(&label) {
                                let _ = window.show();
                                let _ = window.unminimize();
                                let _ = window.set_focus();
                            }
                        });
                    });
                    return;
                }
                if matches!(id.as_str(), "app.settings" | "file.import" | "file.newmac" | "help.faq" | "help.acknowledgements") {
                    // App-global: it must work with every window minimised and the app
                    // activated from the Dock, which is exactly when no window is focused.
                    //
                    // Import also belongs to the Library, even while Help is focused.
                    // Emit to the Library alone: every window listens for menu-command,
                    // so an app-wide broadcast had the Library
                    // and every open Console each racing to create the same single window, and
                    // whichever lost got "a window with label `app-settings` already exists".
                    show_library_window_for_command(app, Some(&id));
                    return;
                }
                if id == "app.quit" {
                    let idle = {
                        let app_state = app.state::<AppState>();
                        try_begin_app_quit_if_idle(&app_state).is_ok()
                    };
                    if idle {
                        // Programmatic exit, so ExitRequested carries a code and the keep-alive
                        // below stands aside. app_quitting is already true so no new launch can race.
                        app.exit(0);
                    } else {
                        // Do not orphan running Macs: raise/open Library to confirm stopping them.
                        show_library_window_for_command(app, Some("app.quit"));
                    }
                    return;
                }
                if let Some(action) = webview_zoom_action_for_menu_id(&id) {
                    if let Some((_, window)) = app
                        .webview_windows()
                        .into_iter()
                        .find(|(_, window)| window.is_focused().unwrap_or(false))
                    {
                        let zoom = app.state::<WebviewZoomState>().apply(window.label(), action);
                        let _ = window.set_zoom(zoom);
                    }
                    return;
                }
                if !frontend_menu_command(&id) {
                    return;
                }
                let target = app
                    .webview_windows()
                    .into_iter()
                    .find(|(_, window)| window.is_focused().unwrap_or(false))
                    .map(|(_, window)| window);
                if let Some(window) = target {
                    let _ = window.emit("menu-command", id);
                } else {
                    let (sdl3_vm_id, reaped_threads) = {
                        let app_state = app.state::<AppState>();
                        let preferred = app_state
                            .last_focused_sdl3_vm_id
                            .lock()
                            .ok()
                            .and_then(|guard| guard.clone());
                        let mut running = app_state
                            .running
                            .lock()
                            .unwrap_or_else(|e| e.into_inner());
                        let (_, threads) = refresh_running_vms_collecting(&mut running, &app_state.inspector);
                        let found = preferred
                            .filter(|vm_id| {
                                running.get(vm_id).is_some_and(|vm| {
                                    vm.console_transport == vm::ConsoleTransport::Sdl3
                                })
                            })
                            .or_else(|| {
                                let mut ids: Vec<_> = running
                                    .iter()
                                    .filter(|(_, vm)| {
                                        vm.console_transport == vm::ConsoleTransport::Sdl3
                                    })
                                    .map(|(vm_id, _)| vm_id.clone())
                                    .collect();
                                ids.sort();
                                ids.into_iter().next()
                            });
                        (found, threads)
                    };
                    join_reaped_threads(reaped_threads);
                    if let Some(vm_id) = sdl3_vm_id {
                        if let Some(main_win) = app.get_webview_window("main") {
                            let _ = main_win.emit(
                                "sdl3-menu-command",
                                serde_json::json!({ "id": vm_id, "menuId": id }),
                            );
                        }
                    }
                }
            });
            #[cfg(target_os = "macos")]
            {
                let app_handle_ptr =
                    Box::into_raw(Box::new(app.handle().clone())) as *mut libc::c_void;
                unsafe {
                    let _ = ns_host_power_watch_start(on_host_power_event, app_handle_ptr);
                }
            }
            {
                let app_state = app.state::<AppState>();
                app_state
                    .mcp
                    .set_backend(Arc::new(commands::mcp::AppMcpBackend::new(
                        app.handle().clone(),
                    )));
                let consent_app = app.handle().clone();
                app_state.mcp.consent.set_on_change(move || {
                    #[cfg(target_os = "macos")]
                    {
                        let app = consent_app.clone();
                        // Recheck on the main thread. A queued cancellation must
                        // never reopen the Library after the last prompt is gone.
                        let _ = consent_app.run_on_main_thread(move || {
                            if app.get_webview_window("main").is_none()
                                && !app.state::<AppState>().mcp.consent.pending_prompts().is_empty()
                            {
                                show_library_window(&app);
                            }
                        });
                    }
                    let _ = consent_app.emit("mcp-consent-changed", serde_json::json!({}));
                });
                let control_app = app.handle().clone();
                app_state.mcp.control.set_on_change(move || {
                    let _ = control_app.emit("mcp-control-changed", serde_json::json!({}));
                });
                let any_enabled = vm::list_profiles()
                    .iter()
                    .any(|p| p.allow_mcp_automation);
                if let Err(err) = app_state.mcp.sync_listener(any_enabled) {
                    eprintln!("[MCP] Failed to initialize listener: {err}");
                }
            }
            Ok(())
        });

    #[cfg(feature = "ui-test")]
    let builder = builder.invoke_handler(silicon_sheep_invoke_handler![
        acceptance_cli::ui_acceptance_identity,
        acceptance_cli::ui_test_send_sdl3_pointer,
        acceptance_cli::ui_test_send_sdl3_button,
        acceptance_cli::ui_test_send_sdl3_key
    ]);
    #[cfg(not(feature = "ui-test"))]
    let builder = builder.invoke_handler(silicon_sheep_invoke_handler![]);

    let context = tauri::generate_context!();
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    let context = {
        let mut context = context;
        // The dedicated launcher opens Settings or New Mac via the same
        // cold-window handoff as the File menu. No installation or guest
        // launch happens until the user selects the corresponding button.
        if std::env::var_os("NS_UNCLASSIC_KIT").is_some() && !ui_acceptance {
            if let Some(main) = context.config_mut().app.windows.iter_mut().find(|w| w.label == "main") {
                let command = if std::env::args_os().any(|arg| arg == "--new-mac") { "file.newmac" } else { "app.settings" };
                main.url = tauri::WebviewUrl::App(library_window_url(Some(command)).into());
            }
        }
        context
    };
    builder
        .build(context)
        .expect("error while building SheepStation")
        .run(|app, event| {
            if let tauri::RunEvent::WindowEvent {
                label,
                event: tauri::WindowEvent::Destroyed,
                ..
            } = &event
            {
                app.state::<WebviewZoomState>().remove(label);
                if label == "main" {
                    app.state::<AppState>()
                        .library_ready
                        .store(false, Ordering::Release);
                }
            }
            #[cfg(target_os = "macos")]
            match event {
                // Clicking the Dock icon is the first thing a Mac user tries after closing a
                // window, and until now it did nothing.
                tauri::RunEvent::Reopen { .. } => show_library_window(app),
                tauri::RunEvent::Opened { urls } => handle_run_event_opened(app, urls),
                // Closing the last window must not end the session. tao exits when the window
                // count reaches zero, which on macOS is wrong twice over: the app vanishes from
                // the Dock, and with it the menu bar that is the only remaining way back.
                //
                // `code` is None only for a user-driven exit -- closing windows -- and Some for a
                // programmatic one. Quit is explicit (app.quit calls app.exit(0)), so this cannot
                // make the app unquittable: that path always carries a code.
                tauri::RunEvent::ExitRequested {
                    code: None, api, ..
                } => api.prevent_exit(),
                tauri::RunEvent::ExitRequested {
                    code: Some(_), ..
                } => {
                    app.state::<AppState>().mcp.shutdown();
                    dock_emblem::apply_dock_emblem(app, None);
                }
                _ => {}
            }
            #[cfg(not(target_os = "macos"))]
            {
                let _ = (app, event);
            }
        });
}

