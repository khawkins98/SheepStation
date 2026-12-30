#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{lifecycle::*, optical::*, rpc::*, snapshots::*, staging::*, volumes::*};
use crate::error::{
    CommandError, CommandErrorCode, LaunchError, RpcOpError, SnapshotOpError, StagingOpError,
    VolumeOpError,
};
use crate::supervisor::*;
use crate::vm::{CreateVmRequest, VmProfile};
use crate::PROJECT_REPO_URL;
use crate::{
    acknowledgements, app_updater, boot_admission, bug_report, console_frame, dock_emblem,
    emulator_locator, engine_identity, full_state, guest_services, guest_settings, guest_tools,
    mac_pointer, machine_type, manifest_store, media_devices, media_health, native_target,
    newclassic_snapshot, nvram_cli, nvram_ownership, nvram_reset, prefs, printer,
    ram_policy, rpc_client, sheepvm_import, shutdown_watch, snapshots, software_update,
    system_architecture, unclassic, unclassic_mac, unclassic_runtime, vde_setup, vm, volumes,
};
use std::collections::{HashMap, HashSet};
use std::io::{BufRead, BufReader, Read};
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, Ordering},
    Arc, Condvar, Mutex,
};
use tauri::{Emitter, Manager, State};

/// The Mac menu's items, kept so their enabled state can follow the front window.
///
/// Tauri rebuilds nothing for us: a menu is constructed once and mutated afterwards, so the handles
/// have to outlive `setup`. They live in app state alongside the running map.
pub struct MacMenuItems {
    pub start: tauri::menu::MenuItem<tauri::Wry>,
    pub shut_down: tauri::menu::MenuItem<tauri::Wry>,
    pub restart: tauri::menu::MenuItem<tauri::Wry>,
    pub save_snapshot: tauri::menu::MenuItem<tauri::Wry>,
    pub suspend: tauri::menu::MenuItem<tauri::Wry>,
    pub force_stop: tauri::menu::MenuItem<tauri::Wry>,
    pub configure: tauri::menu::MenuItem<tauri::Wry>,
    pub insert_disc: tauri::menu::MenuItem<tauri::Wry>,
    pub software_library: tauri::menu::MenuItem<tauri::Wry>,
    pub insert_folder: tauri::menu::MenuItem<tauri::Wry>,
    pub attach_work_disk: tauri::menu::MenuItem<tauri::Wry>,
    pub attach_writable_disk_image: tauri::menu::MenuItem<tauri::Wry>,
    pub detach_work_disk: tauri::menu::MenuItem<tauri::Wry>,
    pub eject_disc: tauri::menu::MenuItem<tauri::Wry>,
    pub lock_input: tauri::menu::MenuItem<tauri::Wry>,
    pub release_input: tauri::menu::MenuItem<tauri::Wry>,
    pub full_screen: tauri::menu::MenuItem<tauri::Wry>,
    pub seamless: tauri::menu::MenuItem<tauri::Wry>,
    pub open_mac: tauri::menu::MenuItem<tauri::Wry>,
    pub rename: tauri::menu::MenuItem<tauri::Wry>,
    pub duplicate: tauri::menu::MenuItem<tauri::Wry>,
    pub create_spare: tauri::menu::MenuItem<tauri::Wry>,
    pub show_files: tauri::menu::MenuItem<tauri::Wry>,
    pub mark_installed: tauri::menu::MenuItem<tauri::Wry>,
    pub boot_installer: tauri::menu::MenuItem<tauri::Wry>,
    pub delete_mac: tauri::menu::MenuItem<tauri::Wry>,
    pub emulator_window: tauri::menu::MenuItem<tauri::Wry>,
    pub hide_emulator_window: tauri::menu::MenuItem<tauri::Wry>,
    pub inspector: tauri::menu::MenuItem<tauri::Wry>,
    pub shared_folder: tauri::menu::MenuItem<tauri::Wry>,
    pub bug_report: tauri::menu::MenuItem<tauri::Wry>,
    /// Per-device submenus, and the disabled leading row each uses to say why it is grey.
    ///
    /// The PARENT stays enabled and its ITEMS are disabled, never the reverse: a disabled
    /// parent submenu cannot be opened on macOS, so an explanation inside one is unreachable
    /// by construction. Apple's own menus use this shape -- "No Recent Items".
    pub optical_menu: tauri::menu::Submenu<tauri::Wry>,
    pub optical_reason_item: tauri::menu::MenuItem<tauri::Wry>,
    pub work_disk_menu: tauri::menu::Submenu<tauri::Wry>,
    pub work_disk_reason_item: tauri::menu::MenuItem<tauri::Wry>,
    pub shared_folder_menu: tauri::menu::Submenu<tauri::Wry>,
    pub shared_folder_reason_item: tauri::menu::MenuItem<tauri::Wry>,
    /// The Window menu, and the Mac-window entries currently listed in it.
    ///
    /// macOS normally fills this itself through `NSApp.windowsMenu`, and Tauri exposes no way
    /// to claim that role -- so the list is maintained by hand and can drift if this is not
    /// kept in step with the windows that actually exist.
    pub window_menu: tauri::menu::Submenu<tauri::Wry>,
    pub window_items: std::sync::Mutex<Vec<tauri::menu::MenuItem<tauri::Wry>>>,
    /// Held so it can be disabled while a Mac window is key.
    ///
    /// Its six items are `PredefinedMenuItem`s, which expose no `set_enabled` -- only the
    /// submenu itself can be disabled, so it is the submenu that is held. See `sync_mac_menu`.
    pub edit_menu: tauri::menu::Submenu<tauri::Wry>,
}

pub(crate) const WEBVIEW_ZOOM_MIN: f64 = 0.75;
pub(crate) const WEBVIEW_ZOOM_MAX: f64 = 2.0;
pub(crate) const WEBVIEW_ZOOM_DEFAULT: f64 = 1.0;
pub(crate) const WEBVIEW_ZOOM_STEP: f64 = 0.125;
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WebviewZoomAction {
    In,
    Out,
    Reset,
}

#[derive(Default)]
pub struct WebviewZoomState(Mutex<HashMap<String, f64>>);
impl WebviewZoomState {
    pub fn apply(&self, label: &str, action: WebviewZoomAction) -> f64 {
        let mut guard = self.0.lock().unwrap_or_else(|e| e.into_inner());
        let current = guard.get(label).copied().unwrap_or(WEBVIEW_ZOOM_DEFAULT);
        let next = next_webview_zoom(current, action);
        if (next - WEBVIEW_ZOOM_DEFAULT).abs() < f64::EPSILON {
            guard.remove(label);
        } else {
            guard.insert(label.to_string(), next);
        }
        next
    }

    pub fn remove(&self, label: &str) {
        if let Ok(mut guard) = self.0.lock() {
            guard.remove(label);
        }
    }
}

// Clamp WebView zoom to safe bounds so repeated CmdOrCtrl+Shift+= / CmdOrCtrl+Shift+-
// steps remain legible and recoverable via Actual Size (CmdOrCtrl+Shift+0).
// Two-modifier shortcuts preserve IA spec 3.9.1 (the guest owns bare Command keys).
// Design reference: utmapp/UTM (VMWizardView.swift, Apache-2.0) and
// insidegui/VirtualBuddy (VirtualBuddyGuest/GuestAppDelegate.swift, BSD-2-Clause),
// with original Rust implementation in SheepStation.
pub(crate) fn next_webview_zoom(current: f64, action: WebviewZoomAction) -> f64 {
    let raw = match action {
        WebviewZoomAction::In => current + WEBVIEW_ZOOM_STEP,
        WebviewZoomAction::Out => current - WEBVIEW_ZOOM_STEP,
        WebviewZoomAction::Reset => WEBVIEW_ZOOM_DEFAULT,
    };
    raw.clamp(WEBVIEW_ZOOM_MIN, WEBVIEW_ZOOM_MAX)
}

pub fn webview_zoom_action_for_menu_id(id: &str) -> Option<WebviewZoomAction> {
    match id {
        "view.zoom_in" => Some(WebviewZoomAction::In),
        "view.zoom_out" => Some(WebviewZoomAction::Out),
        "view.zoom_reset" => Some(WebviewZoomAction::Reset),
        _ => None,
    }
}

// The frontend's closed command table remains authoritative for individual ids.
// Admit each routed namespace here: a mac-only filter silently drops View and
// Devices before their existing JavaScript actions can run.
pub(crate) const FRONTEND_MENU_NAMESPACES: &[&str] =
    &["file.", "mac.", "view.", "devices.", "help."];
pub fn frontend_menu_command(id: &str) -> bool {
    !id.ends_with(".reason")
        && webview_zoom_action_for_menu_id(id).is_none()
        && FRONTEND_MENU_NAMESPACES
            .iter()
            .any(|prefix| id.starts_with(prefix))
}

/// What the front window can currently do, as the frontend sees it.
#[derive(serde::Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct MacMenuState {
    pub(crate) vm_name: Option<String>,
    pub(crate) running: bool,
    #[serde(default)]
    pub(crate) snapshot_busy: bool,
    #[serde(default)]
    pub(crate) can_restart: bool,
    pub(crate) can_use_optical: bool,
    pub(crate) has_disc: bool,
    pub(crate) is_console: bool,
    #[serde(default)]
    pub(crate) pointer_locked: bool,
    /// Whether the window reporting this is a Mac window.
    ///
    /// Distinct from `is_console` in intent even though they agree today: `is_console` says
    /// "there is a guest surface here to act on", this says "the guest owns the keyboard
    /// here". They diverge once settings move into the Mac window.
    #[serde(default)]
    pub(crate) is_mac_window: bool,
    /// This Mac can have writable volumes at all (#1012). Independent of the optical
    /// flags beside it: the HLE `.Disk` driver needs no ATA device and no CD tray, which
    /// is the point -- a Work Disk and an inserted disc coexist.
    #[serde(default)]
    pub(crate) can_use_writable_volumes: bool,
    #[serde(default)]
    pub(crate) has_work_disk: bool,
    #[serde(default)]
    pub(crate) work_disk_on_the_mac: bool,
    #[serde(default)]
    pub(crate) can_mark_installed: bool,
    #[serde(default)]
    pub(crate) can_boot_installer: bool,
    #[serde(default)]
    pub(crate) expert_mode: bool,
    /// Why each device cannot be used, or absent when it can.
    ///
    /// Supplied by the frontend rather than restated here, so the wording has ONE source
    /// (`src/shared/refusals.ts`). The Rust backend already had its own copy of the optical
    /// reason once, and the two drifted -- see `optical_device_topology_reason` in vm.rs.
    #[serde(default)]
    pub(crate) optical_reason: Option<String>,
    #[serde(default)]
    pub(crate) work_disk_reason: Option<String>,
    #[serde(default)]
    pub(crate) shared_folder_reason: Option<String>,
    /// Mac windows currently open, newest last. Reported by the frontend, which is the only
    /// participant that knows which window belongs to which Mac.
    #[serde(default)]
    pub(crate) open_macs: Vec<OpenMacWindow>,
}

#[derive(serde::Deserialize, Default, Clone)]
#[serde(rename_all = "camelCase")]
pub(crate) struct OpenMacWindow {
    pub(crate) label: String,
    pub(crate) title: String,
}

/// Tell the menu what the front window is looking at.
///
/// The frontend owns this knowledge -- which Mac is selected, whether it is running, whether its
/// optical controls apply -- and each window has its own copy of it, so the menu is only ever as
/// correct as the window that last reported. That is the right trade: a menu item that acts on the
/// front Mac must be enabled by the front window, not by a global guess.
#[tauri::command]
pub fn sync_mac_menu(
    app: tauri::AppHandle,
    state: MacMenuState,
    items: State<MacMenuItems>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let named = |verb: &str| match state.vm_name.as_deref() {
            Some(name) if !name.is_empty() => format!("{} \u{201c}{}\u{201d}", verb, name),
            _ => verb.to_string(),
        };
        let set = |item: &tauri::menu::MenuItem<tauri::Wry>, enabled: bool| {
            let _ = item.set_enabled(enabled);
        };

        let _ = items.start.set_text(named("Start"));
        let _ = items.shut_down.set_text(named("Shut Down"));
        let _ = items.force_stop.set_text(named("Force Stop"));

        let has_vm = state.vm_name.is_some();
        set(&items.start, has_vm && !state.running);
        set(&items.shut_down, state.running);
        set(&items.restart, state.running && state.can_restart);
        set(&items.save_snapshot, state.running && !state.snapshot_busy);
        set(&items.suspend, state.running && !state.snapshot_busy);
        set(&items.force_stop, state.running);
        set(&items.configure, has_vm);
        // Optical controls exist only for a Mac whose topology has a runtime optical device. The
        // Software Library is driven the same way as Insert Disc, which sits beside it in the
        // toolbar and shares its eligibility: both need a running, managed NewWorld Mac with no
        // conflicting removable disk.
        set(&items.insert_disc, state.running && state.can_use_optical);
        set(
            &items.software_library,
            state.running && state.can_use_optical,
        );
        set(&items.insert_folder, state.running && state.can_use_optical);
        set(
            &items.eject_disc,
            state.running && state.can_use_optical && state.has_disc,
        );
        // The Work Disk deliberately does NOT share the optical eligibility above: it takes
        // no ATA device and no CD tray, so "a disc is in the drive" is not a reason to
        // disable it. Creating one is offered while the Mac is stopped as well as running.
        let _ = items.attach_work_disk.set_text(if state.has_work_disk {
            "Attach Work Disk"
        } else {
            "Create Work Disk\u{2026}"
        });
        set(
            &items.attach_work_disk,
            state.can_use_writable_volumes && !state.work_disk_on_the_mac,
        );
        set(
            &items.attach_writable_disk_image,
            state.can_use_writable_volumes,
        );
        set(
            &items.detach_work_disk,
            state.can_use_writable_volumes && state.work_disk_on_the_mac,
        );
        // Cut/Copy/Paste/Select All/Undo/Redo have no host text field to serve in a Mac window,
        // while their accelerators intercept the guest's five most-used keystrokes: macOS
        // dispatches menu key equivalents before the responder chain, so the host wins before the
        // webview ever sees them. The items are PredefinedMenuItems and expose no set_enabled, so
        // the whole submenu is disabled instead.
        //
        // NOT YET MEASURED: whether AppKit declines to fire a key equivalent belonging to a
        // disabled submenu. That needs a physical keyboard against a running guest -- WebDriver
        // synthesises into web content and never traverses AppKit, so no harness here can answer
        // it. See the IA spec, section 3.9.1.
        let _ = items.edit_menu.set_enabled(!state.is_mac_window);
        // Input and view act on the guest surface, which only the Console has.
        set(&items.lock_input, state.running && state.is_console);
        let _ = items.lock_input.set_text(if state.pointer_locked {
            "Release Input"
        } else {
            "Lock Input to Window"
        });
        set(&items.release_input, state.running && state.is_console);
        set(&items.full_screen, state.is_console);
        set(&items.seamless, state.running && state.is_console);
        set(&items.emulator_window, state.running && state.is_console);
        set(
            &items.hide_emulator_window,
            state.running && state.is_console,
        );
        set(&items.open_mac, has_vm && state.running);

        // Per-Mac management. Duplicate and Show Files need a Mac but not a running one.
        set(&items.rename, has_vm);
        set(&items.duplicate, has_vm);
        set(&items.create_spare, has_vm && !state.running);
        set(&items.show_files, has_vm);
        set(&items.mark_installed, has_vm && state.can_mark_installed);
        set(&items.boot_installer, has_vm && state.can_boot_installer);
        // Deleting a Mac deletes its disks. Offered only from the Library, never from a window
        // showing the Mac it would destroy, and never while it is running.
        set(
            &items.delete_mac,
            has_vm && !state.is_mac_window && !state.running,
        );
        // A stopped-only setting: the backend refuses a shared-folder change while running.
        set(&items.shared_folder, has_vm && !state.running);
        set(&items.bug_report, has_vm);
        // Expert-only, matching where it is offered in the actions menu.
        set(&items.inspector, has_vm && state.expert_mode);

        // A device that cannot be used says so INSIDE its own menu, which stays openable. The row
        // is removed rather than blanked when there is nothing to explain, because an empty
        // disabled row reads as a broken menu rather than a healthy one.
        let explain = |menu: &tauri::menu::Submenu<tauri::Wry>,
                       item: &tauri::menu::MenuItem<tauri::Wry>,
                       reason: &Option<String>| {
            let _ = menu.remove(item);
            if let Some(text) = reason.as_deref().filter(|t| !t.trim().is_empty()) {
                let _ = item.set_text(text);
                let _ = menu.prepend(item);
            }
        };
        explain(
            &items.optical_menu,
            &items.optical_reason_item,
            &state.optical_reason,
        );
        explain(
            &items.work_disk_menu,
            &items.work_disk_reason_item,
            &state.work_disk_reason,
        );
        explain(
            &items.shared_folder_menu,
            &items.shared_folder_reason_item,
            &state.shared_folder_reason,
        );

        // Rebuild the Window menu's list of open Macs. Cheap because `sync_mac_menu` is already
        // deduped on a state key upstream, so this runs when the set of windows changes rather
        // than on every render.
        if let Ok(mut listed) = items.window_items.lock() {
            for item in listed.iter() {
                let _ = items.window_menu.remove(item);
            }
            listed.clear();
            for open in &state.open_macs {
                let id = format!("window.focus.{}", open.label);
                if let Ok(item) = tauri::menu::MenuItemBuilder::with_id(id, &open.title).build(&app)
                {
                    if items.window_menu.append(&item).is_ok() {
                        listed.push(item);
                    }
                }
            }
        }

        // Every item above names its target where one exists, so that with several Mac windows
        // open what a menu item will do is never ambiguous.
        let _ = items.duplicate.set_text(named("Duplicate"));
        let _ = items.create_spare.set_text(match state.vm_name.as_deref() {
            Some(name) if !name.is_empty() => format!("New Spare Mac from \u{201c}{}\u{201d}\u{2026}", name),
            _ => "New Spare Mac\u{2026}".to_string(),
        });
        let _ = items.rename.set_text(match state.vm_name.as_deref() {
            Some(name) if !name.is_empty() => format!("Rename \u{201c}{}\u{201d}\u{2026}", name),
            _ => "Rename\u{2026}".to_string(),
        });
        let _ = items.delete_mac.set_text(match state.vm_name.as_deref() {
            Some(name) if !name.is_empty() => format!("Delete \u{201c}{}\u{201d}\u{2026}", name),
            _ => "Delete\u{2026}".to_string(),
        });
        Ok(())
    })();
    result.map_err(crate::error::CommandError::from)
}
