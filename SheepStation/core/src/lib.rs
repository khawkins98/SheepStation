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
