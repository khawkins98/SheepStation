//! Non-GUI transport for the app's actual new-device and launch boundaries.
//! This owns no Store codec, bank bytes, defaults, recovery or guest judgment.
use crate::nvram_ownership::{self, DeviceId, TransitionLease, CONTEXT_DIGEST};
use std::os::unix::process::ExitStatusExt;
use std::path::PathBuf;
use std::process::Command;

pub const HANDOFF_ENV: &str = "SHEEP_NVRAM_HANDOFF";
const USAGE: &str = "usage: silicon-sheep --nvram-exec --bundle ABSOLUTE_DIR \
    (--create | --device ID | --legacy) -- PROGRAM [ARG ...]";

#[derive(Debug, PartialEq, Eq)]
enum Selection {
    Create,
    Device(String),
    Legacy,
}
#[derive(Debug)]
struct Options {
    bundle: PathBuf,
    selection: Selection,
    child: Vec<String>,
}
fn parse(args: &[String]) -> Result<Options, String> {
    let split = args.iter().position(|s| s == "--").ok_or(USAGE)?;
    let child = args[split + 1..].to_vec();
    if child.is_empty() || child[0].is_empty() {
        return Err(USAGE.into());
    }
    let mut bundle = None;
    let mut selection = None;
    let mut i = 0;
    while i < split {
        match args[i].as_str() {
            "--bundle" if bundle.is_none() && i + 1 < split => {
                bundle = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "--device" if selection.is_none() && i + 1 < split => {
                DeviceId::parse(&args[i + 1])?;
                selection = Some(Selection::Device(args[i + 1].clone()));
                i += 2;
            }
            "--create" | "--legacy" if selection.is_none() => {
                selection = Some(if args[i] == "--create" {
                    Selection::Create
                } else {
                    Selection::Legacy
                });
                i += 1;
            }
            _ => return Err(USAGE.into()),
        }
    }
    let bundle = bundle.ok_or(USAGE)?;
    if !bundle.is_absolute() {
        return Err("NVRAM bundle must be an absolute existing directory".into());
    }
    Ok(Options {
        bundle,
        selection: selection.ok_or(USAGE)?,
        child,
    })
}

/// The child receives a versioned JSON argv array, not shell text. It must pass
/// that array and its named FD through its launchers; the engine still validates
/// the lock, Store and receipt. Holding the lease here bridges multiple child
/// launches without an unlock window. Close-only Drop also preserves a surviving
/// child's inherited ownership if this supervisor dies (flock's shared OFD).
pub fn run(args: &[String]) -> Result<i32, String> {
    let options = parse(args)?;
    let fail = |e: std::io::Error| e.to_string();
    let named = std::fs::symlink_metadata(&options.bundle).map_err(fail)?;
    if !named.is_dir() || std::fs::canonicalize(&options.bundle).map_err(fail)? != options.bundle {
        return Err("NVRAM bundle must name its canonical directory, without symlinks".into());
    }
    let lease = TransitionLease::acquire(&options.bundle).map_err(fail)?;
    let binding = match options.selection {
        Selection::Create => Some(
            lease
                .begin_new_device(&options.bundle, CONTEXT_DIGEST)
                .map_err(fail)?
                .identity
                .id
                .as_str()
                .to_string(),
        ),
        Selection::Device(id) => Some(id),
        Selection::Legacy => None,
    };
    let native = nvram_ownership::admit_launch(&options.bundle, binding.as_deref())?;
    let mut command = Command::new(&options.child[0]);
    command.args(&options.child[1..]);
    let engine_args = match &native {
        Some(native) => native.engine_args(lease.inherit_for_command(&mut command).map_err(fail)?),
        None => Vec::new(),
    };
    command.env(
        HANDOFF_ENV,
        serde_json::json!({
            "schema": 1,
            "bundle": options.bundle,
            "device": binding,
            "engine_args": engine_args,
        })
        .to_string(),
    );
    // No success receipt is emitted here: only the engine can attest genesis
    // and durable commits. Even a child exit 0 proves no guest outcome.
    let status = command.status().map_err(fail)?;
    lease.validate_path().map_err(fail)?;
    Ok(status
        .code()
        .unwrap_or_else(|| 128 + status.signal().unwrap_or(1)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::fd::AsRawFd;
    use std::sync::atomic::{AtomicU64, Ordering};
    static NEXT: AtomicU64 = AtomicU64::new(0);
    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            let path = std::env::temp_dir().join(format!(
                "ns-nvram-cli-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::create_dir(&path).unwrap();
            Self(std::fs::canonicalize(path).unwrap())
        }
        fn args(&self, selection: &[&str]) -> Vec<String> {
            let mut args = vec!["--bundle".into(), self.0.to_str().unwrap().into()];
            args.extend(selection.iter().map(|s| s.to_string()));
            args.extend([
                "--".into(),
                std::env::current_exe().unwrap().to_str().unwrap().into(),
                "--ignored".into(),
                "--exact".into(),
                "nvram_cli::tests::child_probe".into(),
            ]);
            args
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }
    #[test]
    fn selection_is_explicit_and_child_argv_is_not_parsed() {
        for selection in [
            vec![],
            vec!["--create", "--legacy"],
            vec!["--device", "bad"],
        ] {
            assert!(parse(&Temp::new().args(&selection)).is_err());
        }
        let temp = Temp::new();
        let mut args = temp.args(&["--create"]);
        args.extend(["--create".into(), "literal $() `data`".into()]);
        let options = parse(&args).unwrap();
        assert_eq!(options.child.last().unwrap(), "literal $() `data`");
    }
    #[test]
    fn create_and_relaunch_share_creator_custody_without_store_writes() {
        // #2739: unrelated parallel forks can retain a close-only OFD until
        // exec. Isolate this custody lifetime; never weaken production locking.
        crate::manifest_store::test_run_isolated_fork_control("nvram_cli::tests::create_and_relaunch_share_creator_custody_without_store_writes_isolated_worker");
    }
    #[test]
    #[ignore = "isolated CLI lease custody; invoked by its owning wrapper"]
    fn create_and_relaunch_share_creator_custody_without_store_writes_isolated_worker() {
        let temp = Temp::new();
        assert_eq!(run(&temp.args(&["--create"])).unwrap(), 17);
        let state = temp.0.join(nvram_ownership::STATE_DIR);
        let mut names = std::fs::read_dir(&state)
            .unwrap()
            .map(|e| e.unwrap().file_name())
            .collect::<Vec<_>>();
        names.sort();
        assert_eq!(
            names,
            ["creation.intent.v1", "creation.json", "identity.json"]
        );
        let before = std::fs::read(state.join("creation.intent.v1")).unwrap();
        let pending = nvram_ownership::decode_intent(&before).unwrap();
        assert!(run(&temp.args(&["--create"])).is_err());
        assert!(run(&temp.args(&["--legacy"])).is_err());
        assert!(run(&temp.args(&["--device", "00000000000000000000000000000000"])).is_err());
        assert_eq!(
            run(&temp.args(&["--device", pending.identity.id.as_str()])).unwrap(),
            17
        );
        assert_eq!(
            std::fs::read(state.join("creation.intent.v1")).unwrap(),
            before
        );
        // Child completion closes the last transferred holder; another owner
        // can now acquire the same inode. No LOCK_UN was needed.
        TransitionLease::acquire(&temp.0).unwrap();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn legacy_creates_no_namespace_and_does_not_import_xpram() {
        // #2739: unrelated parallel forks can retain a close-only OFD until
        // exec. Isolate this custody lifetime; never weaken production locking.
        crate::manifest_store::test_run_isolated_fork_control("nvram_cli::tests::legacy_creates_no_namespace_and_does_not_import_xpram_isolated_worker");
    }
    #[test]
    #[ignore = "isolated CLI lease custody; invoked by its owning wrapper"]
    fn legacy_creates_no_namespace_and_does_not_import_xpram_isolated_worker() {
        let temp = Temp::new();
        std::fs::write(temp.0.join(".sheepshaver_nvram"), b"legacy sentinel").unwrap();
        assert_eq!(run(&temp.args(&["--legacy"])).unwrap(), 17);
        assert!(!temp.0.join(nvram_ownership::STATE_DIR).exists());
        assert_eq!(
            std::fs::read(temp.0.join(".sheepshaver_nvram")).unwrap(),
            b"legacy sentinel"
        );
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn refuses_busy_and_unsettled_bundles_before_creation() {
        // #2739: unrelated parallel forks can retain a close-only OFD until
        // exec. Isolate this custody lifetime; never weaken production locking.
        crate::manifest_store::test_run_isolated_fork_control("nvram_cli::tests::refuses_busy_and_unsettled_bundles_before_creation_isolated_worker");
    }
    #[test]
    #[ignore = "isolated CLI lease custody; invoked by its owning wrapper"]
    fn refuses_busy_and_unsettled_bundles_before_creation_isolated_worker() {
        let temp = Temp::new();
        let lease = TransitionLease::acquire(&temp.0).unwrap();
        assert!(run(&temp.args(&["--create"])).is_err());
        drop(lease);
        std::fs::write(temp.0.join(".storage-transition.pending"), b"partial").unwrap();
        assert!(run(&temp.args(&["--create"])).is_err());
        assert!(!temp.0.join(nvram_ownership::STATE_DIR).exists());
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    #[ignore = "subprocess fixture; invoked by nvram_cli tests"]
    fn child_probe() {
        let value: serde_json::Value =
            serde_json::from_str(&std::env::var(HANDOFF_ENV).unwrap()).unwrap();
        assert_eq!(value["schema"], 1);
        let bundle = PathBuf::from(value["bundle"].as_str().unwrap());
        let args = value["engine_args"].as_array().unwrap();
        // A separate open-file description cannot acquire the supervisor's lock.
        assert!(TransitionLease::acquire(&bundle).is_err());
        if !args.is_empty() {
            let index = args
                .iter()
                .position(|a| a == "--nvram-transition-fd")
                .unwrap();
            let fd: i32 = args[index + 1].as_str().unwrap().parse().unwrap();
            assert!(fd >= 64);
            assert!(unsafe { libc::fcntl(fd, libc::F_GETFD) } >= 0);
            let named = std::fs::File::open(bundle.join(".storage.lock")).unwrap();
            let mut held: libc::stat = unsafe { std::mem::zeroed() };
            let mut other: libc::stat = unsafe { std::mem::zeroed() };
            assert_eq!(unsafe { libc::fstat(fd, &mut held) }, 0);
            assert_eq!(unsafe { libc::fstat(named.as_raw_fd(), &mut other) }, 0);
            assert_eq!((held.st_dev, held.st_ino), (other.st_dev, other.st_ino));
        }
        std::process::exit(17);
    }
}
