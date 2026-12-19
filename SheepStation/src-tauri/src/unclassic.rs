//! Optional development bridge to a prepared, independent UnClassic workspace.
//! A normal build has no process-launch implementation or workspace discovery.

#[tauri::command]
pub(crate) async fn unclassic_runtime_status(
    state: tauri::State<'_, crate::AppState>,
) -> Result<crate::unclassic_runtime::RuntimeStatus, String> {
    let mut status = crate::unclassic_runtime::runtime_status();
    status.active_unclassic_mac = state.has_active_unclassic_mac();
    Ok(status)
}

#[tauri::command]
pub(crate) async fn install_unclassic_runtime(
    app: tauri::AppHandle,
    state: tauri::State<'_, crate::AppState>,
) -> Result<crate::unclassic_runtime::RuntimeStatus, String> {
    use tauri::Emitter;
    if state.has_active_unclassic_mac() {
        return Err(
            "Shut down all running UnClassic Macs before installing or updating the UnClassic Linux Runtime."
                .into(),
        );
    }
    let progress_app = app.clone();
    let mut status = tauri::async_runtime::spawn_blocking(move || {
        use tauri::Manager;
        crate::unclassic_runtime::install_unclassic_runtime_with_reporter(
            || progress_app.try_state::<crate::AppState>()
                .is_none_or(|st| st.has_active_unclassic_mac()),
            |progress| {
                let _ = progress_app.emit("unclassic-runtime-progress", progress);
            },
        )?;
        Ok::<crate::unclassic_runtime::RuntimeStatus, String>(
            crate::unclassic_runtime::runtime_status(),
        )
    })
    .await
    .map_err(|e| format!("UnClassic runtime install task failed: {e}"))??;
    status.active_unclassic_mac = state.has_active_unclassic_mac();
    let _ = app.emit("unclassic-runtime-changed", ());
    Ok(status)
}

#[tauri::command]
pub(crate) async fn remove_unclassic_runtime(
    app: tauri::AppHandle,
    state: tauri::State<'_, crate::AppState>,
) -> Result<crate::unclassic_runtime::RuntimeStatus, String> {
    use tauri::Emitter;
    if state.has_active_unclassic_mac() {
        return Err(
            "Shut down all running UnClassic Macs before removing the UnClassic Linux Runtime."
                .into(),
        );
    }
    let app_for_check = app.clone();
    let mut status = tauri::async_runtime::spawn_blocking(move || {
        use tauri::Manager;
        crate::unclassic_runtime::remove_unclassic_runtime_checked(|| {
            app_for_check
                .try_state::<crate::AppState>()
                .is_some_and(|st| st.has_active_unclassic_mac())
        })?;
        Ok::<crate::unclassic_runtime::RuntimeStatus, String>(
            crate::unclassic_runtime::runtime_status(),
        )
    })
    .await
    .map_err(|e| format!("UnClassic runtime removal task failed: {e}"))??;
    status.active_unclassic_mac = state.has_active_unclassic_mac();
    let _ = app.emit("unclassic-runtime-changed", ());
    Ok(status)
}
