//! Shared SheepStation domain logic. Window and command handling stay in the app.

pub mod apm;
pub mod ata_driver;
pub mod boot_admission;
pub mod error;
pub mod hfs_classic;
pub mod hfs_receipt;
pub mod mac_roman;
pub mod native_target;
pub mod ns_flock;
pub mod preformat;
pub mod prefs;
#[cfg(test)]
mod shutdown_wait;
pub mod shutdown_watch;
pub mod unclassic_model;

// Test-only overrides must never become part of a production build.
#[cfg(all(feature = "test-support", not(debug_assertions)))]
compile_error!("sheepstation-core test-support requires debug assertions");

#[cfg(any(test, feature = "test-support"))]
pub mod test_support;
