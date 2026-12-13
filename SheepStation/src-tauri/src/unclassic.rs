//! Optional development bridge to a prepared, independent Unclassic workspace.
//! A normal build has no process-launch implementation or workspace discovery.

#[derive(serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub(crate) enum Action {
    Status,
    Setup,
    Enable,
    Disable,
    Open,
    Uninstall,
}

type Response = Result<Option<serde_json::Value>, String>;

#[tauri::command]
pub(crate) async fn unclassic(window: tauri::WebviewWindow, action: Action) -> Response {
    if window.label() != "app-settings" {
        return Err("Open SheepStation Settings to manage Unclassic.".into());
    }
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    {
        let Some(kit) = std::env::var_os("NS_UNCLASSIC_KIT") else {
            return Ok(None);
        };
        tauri::async_runtime::spawn_blocking(move || run(kit, action))
            .await
            .map_err(|_| "Could not read Unclassic settings.")?
    }
    #[cfg(not(all(feature = "unclassic-dev", target_os = "macos")))]
    {
        let _ = action;
        Ok(None)
    }
}

#[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
fn run(kit: std::ffi::OsString, action: Action) -> Response {
    use std::{path::Path, process::Command};
    let controller = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../SheepShaver/tools/unclassic/applications/connection.py");
    let verb = match action {
        Action::Status => "status",
        Action::Setup => "setup",
        Action::Enable => "enable",
        Action::Disable => "disable",
        Action::Open => "open",
        Action::Uninstall => "uninstall",
    };
    if !Path::new(&kit).is_absolute() {
        return Err("Choose an absolute Unclassic kit path in the development launcher.".into());
    }
    // Never inherit diagnostic flags, slot overrides, or another process's
    // claimed boot admission. The workspace must acquire its own host leases.
    let mut command = Command::new("/opt/homebrew/bin/python3");
    command
        .env_clear()
        .env("PATH", "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    for name in ["HOME", "USER", "TMPDIR", "LANG"] {
        if let Some(value) = std::env::var_os(name) {
            command.env(name, value);
        }
    }
    let output = command
        .arg("-I")
        .arg(controller)
        .arg(kit)
        .arg(verb)
        .output()
        .map_err(|_| "Check the Homebrew Python installation for Unclassic.")?;
    if !output.status.success() {
        return Err(
            "Could not update Unclassic. Check the private workspace and refresh Settings.".into(),
        );
    }
    serde_json::from_slice(&output.stdout)
        .map(Some)
        .map_err(|_| "Unexpected Unclassic status.".into())
}
