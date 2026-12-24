use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};

const BINARY_NAME: &str = "SheepShaver";
const OVERRIDE_ENV: &str = "NS_SLOT_BINARY";

fn config_path() -> PathBuf {
    dirs::data_dir()
        .unwrap_or_else(|| PathBuf::from("."))
        .join("SheepStation")
        .join("emulator-path")
}

fn configured_path(path: &Path) -> Option<PathBuf> {
    fs::read_to_string(path)
        .ok()
        .map(|value| PathBuf::from(value.trim()))
        .filter(|value| !value.as_os_str().is_empty())
}

/// Where a release `.app` carries its own emulator: on macOS, inside the Option B helper
/// bundle `Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver` (falling back
/// to `Contents/MacOS/SheepShaver` beside the SheepStation executable).
///
/// Why a separate slot rather than just the first discovery candidate: the maintainer decision
/// on #2529 is "use the bundled engine by default, allow an override". Reporting which slot won
/// lets the app say so, and lets a user who once chose another build go back to the built-in
/// one. A development build has nothing here, so it falls through to the checkout as before.
fn bundled_candidate(executable: Option<&Path>) -> Option<PathBuf> {
    let executable_dir = executable.and_then(Path::parent)?;
    #[cfg(target_os = "macos")]
    {
        let helper = executable_dir
            .join("../Helpers/SheepStation Machine.app/Contents/MacOS")
            .join(BINARY_NAME);
        if helper.exists() {
            return Some(helper);
        }
    }
    Some(executable_dir.join(BINARY_NAME))
}

fn path_candidates(executable: Option<&Path>, cwd: &Path) -> Vec<PathBuf> {
    let mut candidates = Vec::new();

    if let Some(executable_dir) = executable.and_then(Path::parent) {
        // Development bundles live much deeper than debug binaries, so walk ancestors instead
        // of guessing a fixed number of `..` components. At the worktree root this discovers
        // the sibling SheepShaver checkout regardless of target/debug vs .app bundle depth.
        // The bundled slot beside the executable is checked separately, before these.
        for ancestor in executable_dir.ancestors() {
            candidates.push(ancestor.join("SheepShaver/src/Unix/SheepShaver"));
        }
    }

    candidates.push(cwd.join("SheepShaver/src/Unix/SheepShaver"));
    candidates.push(cwd.join("../SheepShaver/src/Unix/SheepShaver"));
    candidates.push(PathBuf::from("/opt/homebrew/bin/SheepShaver"));
    candidates.push(PathBuf::from("/usr/local/bin/SheepShaver"));

    if let Some(path) = std::env::var_os("PATH") {
        candidates.extend(std::env::split_paths(&path).map(|dir| dir.join(BINARY_NAME)));
    }

    let mut seen = HashSet::new();
    candidates
        .into_iter()
        .filter(|path| seen.insert(path.clone()))
        .collect()
}

pub fn validate(path: &Path) -> Result<PathBuf, String> {
    let metadata = path
        .metadata()
        .map_err(|_| format!("SheepShaver binary does not exist: {}", path.display()))?;
    if !metadata.is_file() {
        return Err(format!(
            "Choose the SheepShaver executable itself, not a folder: {}",
            path.display()
        ));
    }

    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if metadata.permissions().mode() & 0o111 == 0 {
            return Err(format!(
                "Selected SheepShaver file is not executable: {}",
                path.display()
            ));
        }
    }

    path.canonicalize()
        .map_err(|error| format!("Cannot resolve SheepShaver binary: {}", error))
}

/// Which rule chose the engine. The order of the variants is the precedence order.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EngineSource {
    /// `$NS_SLOT_BINARY`: a developer or test harness override.
    Environment,
    /// The user's saved **Choose SheepShaver…** selection: the in-app override.
    Chosen,
    /// The copy inside the release `.app`: the default for a downloaded app.
    Bundled,
    /// Found by searching a checkout, Homebrew prefixes or `PATH` (development builds).
    Discovered,
}

impl EngineSource {
    pub fn as_str(self) -> &'static str {
        match self {
            EngineSource::Environment => "environment",
            EngineSource::Chosen => "chosen",
            EngineSource::Bundled => "bundled",
            EngineSource::Discovered => "discovered",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Located {
    pub path: PathBuf,
    pub source: EngineSource,
}

fn locate_with(
    explicit: Option<PathBuf>,
    configured: Option<PathBuf>,
    bundled: Option<PathBuf>,
    candidates: Vec<PathBuf>,
) -> Result<Located, String> {
    if let Some(path) = explicit {
        return validate(&path)
            .map(|path| Located { path, source: EngineSource::Environment })
            .map_err(|detail| format!("${} is invalid. {}", OVERRIDE_ENV, detail));
    }

    // A saved choice beats the bundled engine on purpose: it is the override the #2529
    // decision allows. `forget` removes it, which returns the app to the bundled engine.
    let mut stale_config = None;
    if let Some(path) = configured {
        match validate(&path) {
            Ok(path) => return Ok(Located { path, source: EngineSource::Chosen }),
            Err(detail) => stale_config = Some(detail),
        }
    }

    if let Some(path) = bundled.as_deref().and_then(|path| validate(path).ok()) {
        return Ok(Located { path, source: EngineSource::Bundled });
    }

    for candidate in candidates {
        if let Ok(path) = validate(&candidate) {
            return Ok(Located { path, source: EngineSource::Discovered });
        }
    }

    if let Some(detail) = stale_config {
        return Err(format!(
            "Configured SheepShaver binary is unavailable. {} Choose the current executable.",
            detail
        ));
    }
    // Say what is missing in the user's terms and offer the action they can actually take.
    // "Build it" was the first sentence a new user read, and building from source is not an
    // action available to someone who downloaded an app.
    Err(
        "SheepStation needs the SheepShaver emulator engine before it can run a Mac, and could \
         not find one on this computer. Starting and creating Macs stays unavailable until one \
         is set up."
            .to_string(),
    )
}

pub fn locate_detailed() -> Result<Located, String> {
    let explicit = std::env::var_os(OVERRIDE_ENV).map(PathBuf::from);
    let configured = configured_path(&config_path());
    let executable = std::env::current_exe().ok();
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    locate_with(
        explicit,
        configured,
        bundled_candidate(executable.as_deref()),
        path_candidates(executable.as_deref(), &cwd),
    )
}

pub fn locate() -> Result<PathBuf, String> {
    locate_detailed().map(|located| located.path)
}

/// The bundled engine, when this app carries a usable one. Development builds return `None`.
pub fn bundled() -> Option<PathBuf> {
    let executable = std::env::current_exe().ok();
    bundled_candidate(executable.as_deref()).and_then(|path| validate(&path).ok())
}

fn save_at(config: &Path, resolved: &Path) -> Result<(), String> {
    let parent = config
        .parent()
        .ok_or("Cannot determine SheepStation configuration directory")?;
    fs::create_dir_all(parent)
        .map_err(|error| format!("Cannot create configuration directory: {}", error))?;
    let temporary = config.with_extension(format!("tmp-{}", std::process::id()));
    fs::write(&temporary, format!("{}\n", resolved.display()))
        .map_err(|error| format!("Cannot save SheepShaver path: {}", error))?;
    fs::rename(&temporary, &config)
        .map_err(|error| format!("Cannot install SheepShaver path setting: {}", error))?;
    Ok(())
}

pub fn save(path: &Path) -> Result<PathBuf, String> {
    if std::env::var_os(OVERRIDE_ENV).is_some() {
        return Err(format!(
            "${} overrides the saved app setting. Unset it before choosing a different binary.",
            OVERRIDE_ENV
        ));
    }

    let resolved = validate(path)?;
    save_at(&config_path(), &resolved)?;
    Ok(resolved)
}

fn forget_at(config: &Path) -> Result<(), String> {
    match fs::remove_file(config) {
        Ok(()) => Ok(()),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(format!("Cannot remove the saved SheepShaver choice: {}", error)),
    }
}

/// Drop the saved **Choose SheepShaver…** override so the next lookup uses the bundled engine
/// (or, in a development build, discovery). Refused under `$NS_SLOT_BINARY` for the same reason
/// `save` is: the environment would still win, so the button would appear to do nothing.
pub fn forget() -> Result<(), String> {
    if std::env::var_os(OVERRIDE_ENV).is_some() {
        return Err(format!(
            "${} overrides the saved app setting. Unset it to use the built-in engine.",
            OVERRIDE_ENV
        ));
    }
    forget_at(&config_path())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn test_root(name: &str) -> PathBuf {
        std::env::temp_dir().join(format!(
            "siliconsheep-locator-{}-{}-{}",
            name,
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default()
                .as_nanos()
        ))
    }

    fn make_executable(path: &Path) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        let mut file = fs::File::create(path).unwrap();
        writeln!(file, "#!/bin/sh").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(path, fs::Permissions::from_mode(0o755)).unwrap();
        }
    }

    #[test]
    fn development_app_bundle_discovers_sibling_checkout() {
        let root = test_root("bundle");
        let executable = root.join(
            "SheepStation/src-tauri/target/release/bundle/macos/\
             SheepStation.app/Contents/MacOS/SheepStation",
        );
        let emulator = root.join("SheepShaver/src/Unix/SheepShaver");
        make_executable(&executable);
        make_executable(&emulator);

        let found = locate_with(
            None,
            None,
            bundled_candidate(Some(&executable)),
            path_candidates(Some(&executable), Path::new("/unrelated")),
        )
        .unwrap();
        assert_eq!(found.path, emulator.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Discovered);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn explicit_override_has_precedence() {
        let root = test_root("override");
        let explicit = root.join("explicit/SheepShaver");
        let discovered = root.join("discovered/SheepShaver");
        make_executable(&explicit);
        make_executable(&discovered);

        let found = locate_with(
            Some(explicit.clone()),
            Some(discovered.clone()),
            Some(discovered.clone()),
            vec![discovered],
        )
        .unwrap();
        assert_eq!(found.path, explicit.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Environment);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn stale_saved_path_falls_back_to_discovery() {
        let root = test_root("fallback");
        let discovered = root.join("discovered/SheepShaver");
        make_executable(&discovered);

        let found = locate_with(
            None,
            Some(root.join("moved/SheepShaver")),
            None,
            vec![discovered.clone()],
        )
        .unwrap();
        assert_eq!(found.path, discovered.canonicalize().unwrap());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn configured_path_has_precedence_over_discovery() {
        let root = test_root("configured");
        let configured = root.join("configured/SheepShaver");
        let discovered = root.join("discovered/SheepShaver");
        make_executable(&configured);
        make_executable(&discovered);

        let found = locate_with(None, Some(configured.clone()), None, vec![discovered]).unwrap();
        assert_eq!(found.path, configured.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Chosen);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn saves_selected_binary_for_the_next_launch() {
        let root = test_root("save");
        let selected = root.join("bin/SheepShaver");
        let config = root.join("config/emulator-path");
        make_executable(&selected);
        let resolved = validate(&selected).unwrap();

        save_at(&config, &resolved).unwrap();
        assert_eq!(configured_path(&config), Some(resolved));
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn rejects_non_executable_selection() {
        let root = test_root("permissions");
        let candidate = root.join("SheepShaver");
        fs::create_dir_all(&root).unwrap();
        fs::write(&candidate, "not executable").unwrap();
        assert!(validate(&candidate).unwrap_err().contains("not executable"));
        fs::remove_dir_all(root).unwrap();
    }

    /// The release layout from #2529: an engine inside the app wins over a checkout the app
    /// happens to sit inside and over anything on `PATH`, so a downloaded app never depends on
    /// whatever `SheepShaver` the machine already has.
    #[test]
    fn bundled_engine_beats_checkout_and_path() {
        let root = test_root("bundled");
        let executable = root.join(
            "SheepStation/src-tauri/target/release/bundle/macos/\
             SheepStation.app/Contents/MacOS/SheepStation",
        );
        let bundled = executable.with_file_name("SheepShaver");
        let checkout = root.join("SheepShaver/src/Unix/SheepShaver");
        let on_path = root.join("bin/SheepShaver");
        make_executable(&executable);
        make_executable(&bundled);
        make_executable(&checkout);
        make_executable(&on_path);

        let mut candidates = path_candidates(Some(&executable), Path::new("/unrelated"));
        candidates.insert(0, on_path);
        let found =
            locate_with(None, None, bundled_candidate(Some(&executable)), candidates).unwrap();
        assert_eq!(found.path, bundled.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Bundled);
        fs::remove_dir_all(root).unwrap();
    }

    /// The override half of the decision: a saved choice is honoured over the bundled engine.
    #[test]
    fn saved_choice_overrides_bundled_engine() {
        let root = test_root("override-bundled");
        let bundled = root.join("App.app/Contents/MacOS/SheepShaver");
        let chosen = root.join("dev/SheepShaver");
        make_executable(&bundled);
        make_executable(&chosen);

        let found = locate_with(None, Some(chosen.clone()), Some(bundled), vec![]).unwrap();
        assert_eq!(found.path, chosen.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Chosen);
        fs::remove_dir_all(root).unwrap();
    }

    /// A saved choice that has since disappeared must fall back to the bundled engine rather
    /// than strand a downloaded app on the find-the-emulator screen.
    #[test]
    fn stale_saved_choice_falls_back_to_bundled_engine() {
        let root = test_root("stale-bundled");
        let bundled = root.join("App.app/Contents/MacOS/SheepShaver");
        make_executable(&bundled);

        let found = locate_with(
            None,
            Some(root.join("deleted/SheepShaver")),
            Some(bundled.clone()),
            vec![],
        )
        .unwrap();
        assert_eq!(found.path, bundled.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Bundled);
        fs::remove_dir_all(root).unwrap();
    }

    /// A development build has no bundled engine: an absent slot must not block discovery,
    /// and a non-executable file in the slot is skipped rather than chosen.
    #[test]
    fn unusable_bundled_slot_falls_through_to_discovery() {
        let root = test_root("no-bundled");
        let slot = root.join("App.app/Contents/MacOS/SheepShaver");
        let discovered = root.join("checkout/SheepShaver");
        make_executable(&discovered);
        fs::create_dir_all(slot.parent().unwrap()).unwrap();
        fs::write(&slot, "not executable").unwrap();

        let found = locate_with(None, None, Some(slot), vec![discovered.clone()]).unwrap();
        assert_eq!(found.path, discovered.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Discovered);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn nothing_found_names_the_missing_engine() {
        let root = test_root("nothing");
        let error = locate_with(
            None,
            None,
            Some(root.join("App.app/Contents/MacOS/SheepShaver")),
            vec![root.join("bin/SheepShaver")],
        )
        .unwrap_err();
        assert!(error.contains("needs the SheepShaver emulator engine"), "{error}");
    }

    #[test]
    fn forgetting_a_choice_is_idempotent() {
        let root = test_root("forget");
        let selected = root.join("bin/SheepShaver");
        let config = root.join("config/emulator-path");
        make_executable(&selected);
        save_at(&config, &validate(&selected).unwrap()).unwrap();

        forget_at(&config).unwrap();
        assert_eq!(configured_path(&config), None);
        forget_at(&config).unwrap();
        fs::remove_dir_all(root).unwrap();
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn helper_app_bundle_candidate_is_preferred_over_sibling_fallback() {
        let root = test_root("helper-bundle");
        let executable = root.join(
            "SheepStation.app/Contents/MacOS/SheepStation",
        );
        let helper = root.join(
            "SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver",
        );
        let legacy_sibling = executable.with_file_name("SheepShaver");
        make_executable(&executable);
        make_executable(&helper);
        make_executable(&legacy_sibling);

        let found = locate_with(
            None,
            None,
            bundled_candidate(Some(&executable)),
            vec![],
        )
        .unwrap();
        assert_eq!(found.path, helper.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Bundled);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn bundled_candidate_falls_back_to_sibling_when_helper_is_absent() {
        let root = test_root("helper-fallback");
        let executable = root.join("SheepStation.app/Contents/MacOS/SheepStation");
        let sibling = executable.with_file_name("SheepShaver");
        make_executable(&executable);
        make_executable(&sibling);

        let candidate = bundled_candidate(Some(&executable)).unwrap();
        assert_eq!(candidate, sibling);
        let found = locate_with(None, None, Some(candidate), vec![]).unwrap();
        assert_eq!(found.path, sibling.canonicalize().unwrap());
        assert_eq!(found.source, EngineSource::Bundled);
        fs::remove_dir_all(root).unwrap();
    }
}
