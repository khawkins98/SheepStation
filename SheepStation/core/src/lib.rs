//! Shared SheepStation domain logic. Window and command handling stay in the app.

pub mod console_frame;
pub mod mcp;
pub mod rpc_client;
pub mod apm;
pub mod ata_driver;
pub mod boot_admission;
pub mod error;
pub mod guest_su_editor;
pub mod hfs_classic;
pub mod hfs_receipt;
pub mod mac_roman;
pub mod media_ops;
pub mod native_target;
pub mod ns_flock;
pub mod preformat;
pub mod prefs;
#[cfg(test)]
mod shutdown_wait;
pub mod shutdown_watch;
pub mod unclassic_model;

#[cfg(any(test, feature = "test-support"))]
pub mod test_support;

pub const SAMEPID_RESTART_RECEIPT: &str = "[RESTART] machine reset/rebind complete";
pub mod emulator_locator;
pub mod engine_identity;
pub mod staging_ops;
pub mod vde_setup;
pub mod printer;
pub mod snapshots;
pub mod app_updater;
pub mod bug_report;
pub mod guest_services;
pub mod guest_settings;
pub mod mac_pointer;
pub mod sheepvm_import;
pub mod media_health;
pub mod media_devices;
pub mod unclassic_runtime;
pub mod staging;
#[cfg(target_os = "macos")]
pub mod host_power;
pub mod full_state;
pub mod guest_tools;
pub mod machine_type;
pub mod manifest_store;
pub mod native_launcher;
pub mod newclassic_snapshot;
pub mod nvram_ownership;
pub mod nvram_reset;
pub mod ram_policy;
pub mod software_update;
pub mod system_architecture;
pub mod vm;
pub mod volumes;
