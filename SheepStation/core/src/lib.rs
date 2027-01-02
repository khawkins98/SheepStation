//! Shared SheepStation domain logic. Window and command handling stay in the app.

pub mod apm;
pub mod app_updater;
pub mod ata_driver;
pub mod boot_admission;
pub mod bug_report;
pub mod console_frame;
pub mod driver;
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
pub mod hfsplus_pkg_fs;
pub mod installed_state;
pub mod mac_pointer;
pub mod mac_roman;
pub mod machine_capability;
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
pub mod package_admission;
pub mod package_install;
pub mod preformat;
pub mod prefs;
pub mod printer;
pub mod ram_policy;
pub mod rpc_client;
pub mod screenshot;
pub mod sheeppkg_v2;
pub mod sheepvm_import;
pub mod shutdown_watch;
pub mod snapshot_state;
pub mod snapshots;
pub mod software_update;
pub mod staging;
pub mod staging_ops;
pub mod system_architecture;
pub mod unclassic_model;
pub mod unclassic_runtime;
pub mod upgrade_disc;
mod upgrade_plan;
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

fn lexical_normalize(path: &std::path::Path) -> std::path::PathBuf {
    let mut out = std::path::PathBuf::new();
    for comp in path.components() {
        match comp {
            std::path::Component::CurDir => {}
            std::path::Component::ParentDir => {
                if !out.pop() {
                    out.push(comp);
                }
            }
            _ => out.push(comp),
        }
    }
    out
}

fn resolve_repo_root(
    cli: Option<&std::ffi::OsStr>,
    exe: Option<&std::path::Path>,
    cwd: Option<&std::path::Path>,
) -> Option<std::path::PathBuf> {
    if let Some(cli) = cli.filter(|v| !v.is_empty()) {
        let cli_path = std::path::Path::new(cli);
        let abs_cli = if cli_path.is_absolute() {
            cli_path.to_path_buf()
        } else if let Some(cwd) = cwd {
            cwd.join(cli_path)
        } else {
            cli_path.to_path_buf()
        };
        let resolved = std::fs::canonicalize(&abs_cli).unwrap_or_else(|_| lexical_normalize(&abs_cli));
        for ancestor in resolved.ancestors() {
            if is_repo_root(ancestor) {
                return Some(ancestor.to_path_buf());
            }
        }
    }
    if let Some(exe) = exe {
        for ancestor in exe.ancestors() {
            if is_repo_root(ancestor) {
                return Some(ancestor.to_path_buf());
            }
        }
    }
    if let Some(cwd) = cwd {
        for ancestor in cwd.ancestors() {
            if is_repo_root(ancestor) {
                return Some(ancestor.to_path_buf());
            }
        }
    }
    None
}

/// Locate the checkout root at runtime without embedding `CARGO_MANIFEST_DIR`,
/// so `sheepstation-core` cache keys remain identical across worktrees.
pub fn runtime_repo_root() -> Option<std::path::PathBuf> {
    let cli = std::env::var_os("NS_SHEEP_CLI");
    let exe = std::env::current_exe().ok();
    let cwd = std::env::current_dir().ok();
    resolve_repo_root(cli.as_deref(), exe.as_deref(), cwd.as_deref())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn runtime_repo_root_finds_checkout_root() {
        let root = runtime_repo_root().expect("runtime_repo_root should locate repo root");
        assert!(root.is_absolute(), "repo root should be absolute: {}", root.display());
        assert!(is_repo_root(&root));
    }

    #[test]
    fn resolve_repo_root_handles_relative_ns_sheep_cli() {
        let tmp = crate::test_support::TempDir::new("ss-repo-root");
        let repo = tmp.path().join("repo");
        std::fs::create_dir_all(repo.join("SheepShaver/tools")).unwrap();
        std::fs::create_dir_all(repo.join("SheepStation")).unwrap();
        let cli = repo.join("SheepShaver/tools/sheep");
        std::fs::write(&cli, b"").unwrap();
        let canonical_repo = std::fs::canonicalize(&repo).unwrap();

        let from_root = resolve_repo_root(
            Some(std::ffi::OsStr::new("SheepShaver/tools/sheep")),
            None,
            Some(&repo),
        )
        .expect("relative from repo root");
        assert!(from_root.is_absolute());
        assert_eq!(from_root, canonical_repo);

        let from_subdir = resolve_repo_root(
            Some(std::ffi::OsStr::new("../SheepShaver/tools/sheep")),
            None,
            Some(&repo.join("SheepStation")),
        )
        .expect("relative with .. from subdir");
        assert!(from_subdir.is_absolute());
        assert_eq!(from_subdir, canonical_repo);
    }
}
