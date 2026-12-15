//! Optional development bridge to a prepared, independent UnClassic workspace.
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
        return Err("Open SheepStation Settings to manage UnClassic.".into());
    }
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    {
        let Some(kit) = std::env::var_os("NS_UNCLASSIC_KIT") else {
            return Ok(None);
        };
        tauri::async_runtime::spawn_blocking(move || run(kit, action))
            .await
            .map_err(|_| "Could not read UnClassic settings.")?
    }
    #[cfg(not(all(feature = "unclassic-dev", target_os = "macos")))]
    {
        let _ = action;
        Ok(None)
    }
}

#[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
fn run(kit: std::ffi::OsString, action: Action) -> Response {
    use std::path::Path;
    let kit_path = Path::new(&kit);
    if !kit_path.is_absolute() {
        return Err("Choose an absolute UnClassic kit path in the development launcher.".into());
    }
    let _provision = env!("UNCLASSIC_DEV_PROVISION");
    let supervisor = kit_path.join("uc-supervisor");
    let appliance = kit_path.join("debian").join("appliance.qcow2");
    let disabled_marker = kit_path.join(".uc-disabled");
    let installed = supervisor.is_file() && appliance.is_file();

    match action {
        Action::Enable => {
            if !installed {
                return Err("Stage uc-supervisor and debian/appliance.qcow2 in NS_UNCLASSIC_KIT first.".into());
            }
            let _ = std::fs::remove_file(&disabled_marker);
        }
        Action::Disable => {
            let _ = std::fs::write(&disabled_marker, b"disabled\n");
        }
        Action::Setup | Action::Uninstall | Action::Open | Action::Status => {}
    }

    let connection = if !installed {
        "absent"
    } else if disabled_marker.exists() {
        "disabled"
    } else {
        "enabled"
    };
    Ok(Some(serde_json::json!({
        "connection": connection,
        "install": installed,
        "ready": installed && connection == "enabled",
        "busy": false,
        "path": kit_path.display().to_string(),
        "problem": if installed { serde_json::Value::Null } else {
            serde_json::Value::String("Missing uc-supervisor or debian/appliance.qcow2".into())
        },
    })))
}
