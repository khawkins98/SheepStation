//! Desktop app Tauri command handlers for host-owned service settings.

use crate::error::CommandError;
use crate::host_services::{self, HostWebViewSettingsView};
use crate::supervisor::find_emulator_binary;
use std::path::PathBuf;

fn resolve_helper_path() -> Option<PathBuf> {
    let engine_path = find_emulator_binary().ok().map(PathBuf::from);
    host_services::resolve_webview_helper_path(engine_path.as_deref())
}

#[tauri::command]
pub fn get_host_webview_settings() -> Result<HostWebViewSettingsView, CommandError> {
    let path = host_services::resolve_default_path().map_err(CommandError::from)?;
    let (cfg, _) = host_services::load_config_from_path(&path).map_err(CommandError::from)?;
    let helper = resolve_helper_path();
    Ok(host_services::to_webview_settings_view(&cfg, helper.as_deref()))
}

#[tauri::command]
pub fn set_host_webview_settings(
    enabled: bool,
    profile_id: Option<String>,
) -> Result<HostWebViewSettingsView, CommandError> {
    let normalized_profile_id = profile_id.and_then(|s| if s.is_empty() { None } else { Some(s) });
    let path = host_services::resolve_default_path().map_err(CommandError::from)?;
    let cfg = host_services::set_webview_settings(&path, enabled, normalized_profile_id)
        .map_err(CommandError::from)?;
    let helper = resolve_helper_path();
    Ok(host_services::to_webview_settings_view(&cfg, helper.as_deref()))
}

#[tauri::command]
pub async fn clear_host_webview_profile(
    profile_id: String,
) -> Result<HostWebViewSettingsView, CommandError> {
    host_services::validate_profile_id(&profile_id).map_err(CommandError::from)?;
    tauri::async_runtime::spawn_blocking(move || {
        let helper = resolve_helper_path().ok_or_else(|| {
            CommandError::from("sheepstation-web-helper was not found.".to_string())
        })?;
        host_services::clear_webview_profile(&helper, &profile_id).map_err(CommandError::from)?;
        let path = host_services::resolve_default_path().map_err(CommandError::from)?;
        let (cfg, _) = host_services::load_config_from_path(&path).map_err(CommandError::from)?;
        Ok(host_services::to_webview_settings_view(&cfg, Some(&helper)))
    })
    .await
    .map_err(|e| CommandError::from(format!("failed to run browser data cleanup task: {e}")))?
}
