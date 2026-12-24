//! Shared SheepStation domain logic. Window and command handling stay in the app.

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
