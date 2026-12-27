//! Shared SheepStation domain logic. Window and command handling stay in the app.

pub mod apm;
pub mod app_updater;
pub mod ata_driver;
pub mod boot_admission;
pub mod bug_report;
pub mod console_frame;
pub mod emulator_locator;
pub mod engine_identity;
pub mod error;
pub mod full_state;
pub mod guest_services;
pub mod guest_settings;
pub mod guest_su_editor;
pub mod guest_tools;
pub mod hfs_classic;
pub mod hfs_receipt;
pub mod mac_pointer;
pub mod mac_roman;
pub mod machine_type;
pub mod manifest_store;
pub mod mcp;
pub mod media_devices;
pub mod media_health;
pub mod media_ops;
pub mod native_launcher;
pub mod native_target;
pub mod newclassic_snapshot;
pub mod ns_flock;
pub mod nvram_cli;
pub mod nvram_ownership;
pub mod nvram_reset;
pub mod preformat;
pub mod prefs;
pub mod printer;
pub mod ram_policy;
pub mod rpc_client;
pub mod sheepvm_import;
pub mod shutdown_watch;
pub mod snapshots;
pub mod software_update;
pub mod staging;
pub mod staging_ops;
pub mod system_architecture;
pub mod unclassic_model;
pub mod unclassic_runtime;
pub mod vde_setup;
pub mod vm;
pub mod volumes;

#[cfg(target_os = "macos")]
pub mod host_power;
#[cfg(test)]
mod shutdown_wait;
#[cfg(any(test, feature = "test-support"))]
pub mod test_support;

pub const SAMEPID_RESTART_RECEIPT: &str = "[RESTART] machine reset/rebind complete";

fn is_repo_root(dir: &std::path::Path) -> bool {
    dir.join("SheepShaver").is_dir() && dir.join("SheepStation").is_dir()
}

/// Locate the checkout root at runtime without embedding `CARGO_MANIFEST_DIR`,
/// so `sheepstation-core` cache keys remain identical across worktrees.
pub fn runtime_repo_root() -> Option<std::path::PathBuf> {
    if let Some(cli) = std::env::var_os("NS_SHEEP_CLI").filter(|v| !v.is_empty()) {
        for ancestor in std::path::Path::new(&cli).ancestors() {
            if is_repo_root(ancestor) {
                return Some(ancestor.to_path_buf());
            }
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        for ancestor in exe.ancestors() {
            if is_repo_root(ancestor) {
                return Some(ancestor.to_path_buf());
            }
        }
    }
    if let Ok(cwd) = std::env::current_dir() {
        for ancestor in cwd.ancestors() {
            if is_repo_root(ancestor) {
                return Some(ancestor.to_path_buf());
            }
        }
    }
    None
}
