//! Optional development bridge to a prepared, independent UnClassic workspace.
//! A normal build has no process-launch implementation or workspace discovery.

#[tauri::command]
pub(crate) async fn unclassic_runtime_status() -> crate::unclassic_runtime::RuntimeStatus {
    crate::unclassic_runtime::runtime_status()
}

#[tauri::command]
pub(crate) async fn install_unclassic_runtime(
    app: tauri::AppHandle,
) -> Result<crate::unclassic_runtime::RuntimeStatus, String> {
    use tauri::Emitter;
    let progress_app = app.clone();
    let status = tauri::async_runtime::spawn_blocking(move || {
        crate::unclassic_runtime::install_unclassic_runtime_with_reporter(|progress| {
            let _ = progress_app.emit("unclassic-runtime-progress", progress);
        })?;
        Ok::<crate::unclassic_runtime::RuntimeStatus, String>(
            crate::unclassic_runtime::runtime_status(),
        )
    })
    .await
    .map_err(|e| format!("UnClassic runtime install task failed: {e}"))??;
    let _ = app.emit("unclassic-runtime-changed", ());
    Ok(status)
}

#[tauri::command]
pub(crate) async fn remove_unclassic_runtime(
    app: tauri::AppHandle,
) -> Result<crate::unclassic_runtime::RuntimeStatus, String> {
    use tauri::Emitter;
    let status = tauri::async_runtime::spawn_blocking(|| {
        crate::unclassic_runtime::remove_unclassic_runtime()?;
        Ok::<crate::unclassic_runtime::RuntimeStatus, String>(
            crate::unclassic_runtime::runtime_status(),
        )
    })
    .await
    .map_err(|e| format!("UnClassic runtime removal task failed: {e}"))??;
    let _ = app.emit("unclassic-runtime-changed", ());
    Ok(status)
}
