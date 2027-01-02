pub use sheepstation_core::{
    app_updater, boot_admission, bug_report, console_frame, emulator_locator, engine_identity,
    error, full_state, guest_services, guest_settings, guest_tools, hfsplus_pkg_fs, installed_state,
    mac_pointer, machine_capability, machine_type, manifest_store, mcp, media_devices, media_health,
    media_ops, native_launcher, native_target, newclassic_snapshot, ns_flock, nvram_cli, nvram_ownership,
    nvram_reset, package_admission, package_install, prefs, printer, ram_policy, rpc_client,
    sheeppkg_v2, sheepvm_import, shutdown_watch, snapshot_state, snapshots,
    software_update, staging_ops, system_architecture, unclassic_model, unclassic_runtime, upgrade_disc,
    vde_setup, volumes,
};

pub mod unclassic;
pub mod unclassic_mac;
// Keep the supervisor-dependent worker tests in this library crate so their
// existing --exact self-exec names continue to select the same tests.
pub mod vm {
    pub use sheepstation_core::vm::*;
    #[cfg(test)]
    mod tests;
}
pub mod dock_emblem;
pub mod acknowledgements;
pub mod host_services;
pub mod hybrid_approvals;
pub mod ipc_codegen;
pub mod secure_json_store;
pub mod supervisor;
pub use supervisor::AppState;
pub mod acceptance_cli;
pub mod commands;
#[cfg(test)]
use std::collections::{HashMap, HashSet};
#[cfg(test)]
use std::process::{Command, Stdio};
#[cfg(test)]
use std::sync::{atomic::{AtomicBool, AtomicU64, Ordering}, Arc, Mutex};
#[cfg(test)]
use boot_admission::LaunchQueueState;
#[cfg(test)]
use vm::VmProfile;
#[cfg(test)]
use acceptance_cli::*;
#[cfg(test)]
use commands::menus::*;
#[cfg(test)]
use commands::{lifecycle::*, optical::*, rpc::*, snapshots::*, staging::*, volumes::*};
#[cfg(test)]
use supervisor::*;

#[cfg(test)]
#[path = "main_tests.rs"]
mod main_tests;
#[cfg(test)]
#[path = "lifecycle_drop_tests.rs"]
mod lifecycle_drop_tests;

/// The public source repository, the one place the backend names it (#3651).
///
/// WHY (technical): the frontend twin is `PROJECT_REPO_URL` in `src/shared/project-links.ts`;
/// keep the two identical. The private development repository (`khawkins98/NewSheep`) is not
/// reachable by public users, so nothing the app writes or shows may name it.
/// WHY (plain): a bug report that tells the user where to file it must name a page they can open.
///
/// Limit: the public repository is created at the cutover (#3646). Until then this URL 404s,
/// including for the maintainer.
pub const PROJECT_REPO_URL: &str = "https://github.com/khawkins98/SheepStation";
