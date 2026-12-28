//! Desktop app Tauri command handlers for Hybrid Applications approvals.

use crate::error::CommandError;
use crate::hybrid_approvals::{
    self, ApprovePackageRequest, HybridPolicyView, TrustPublisherRequest,
};

async fn run_blocking<F>(label: &'static str, f: F) -> Result<HybridPolicyView, CommandError>
where
    F: FnOnce() -> Result<HybridPolicyView, String> + Send + 'static,
{
    tauri::async_runtime::spawn_blocking(move || f().map_err(CommandError::from))
        .await
        .map_err(|e| CommandError::from(format!("failed to run hybrid {label} task: {e}")))?
}

#[tauri::command]
pub async fn get_hybrid_policy() -> Result<HybridPolicyView, CommandError> {
    run_blocking("policy load", || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::load_policy(&path)
    })
    .await
}

#[tauri::command]
pub async fn approve_hybrid_package(
    package_digest: String,
    package_id: String,
    trust_tier: String,
    max_mem_mib: u32,
    max_timeout_ms: u32,
    allow_tiles: bool,
) -> Result<HybridPolicyView, CommandError> {
    run_blocking("package approval", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::approve_package(
            &path,
            ApprovePackageRequest {
                package_digest,
                package_id,
                trust_tier,
                max_mem_mib,
                max_timeout_ms,
                allow_tiles,
            },
        )
    })
    .await
}

#[tauri::command]
pub async fn trust_hybrid_publisher(
    publisher_id: String,
    pubkey_sha256: String,
    trust_tier: String,
    max_mem_mib: u32,
    max_timeout_ms: u32,
    allow_tiles: bool,
) -> Result<HybridPolicyView, CommandError> {
    run_blocking("publisher trust", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::trust_publisher(
            &path,
            TrustPublisherRequest {
                publisher_id,
                pubkey_sha256,
                trust_tier,
                max_mem_mib,
                max_timeout_ms,
                allow_tiles,
            },
        )
    })
    .await
}

#[tauri::command]
pub async fn revoke_hybrid_entry(package_digest: String) -> Result<HybridPolicyView, CommandError> {
    run_blocking("entry revoke", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::revoke_entry(&path, &package_digest)
    })
    .await
}

#[tauri::command]
pub async fn remove_hybrid_entry(package_digest: String) -> Result<HybridPolicyView, CommandError> {
    run_blocking("entry removal", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::remove_entry(&path, &package_digest)
    })
    .await
}

#[tauri::command]
pub async fn revoke_hybrid_publisher(target: String) -> Result<HybridPolicyView, CommandError> {
    run_blocking("publisher revoke", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::revoke_publisher(&path, &target)
    })
    .await
}

#[tauri::command]
pub async fn unrevoke_hybrid_publisher(target: String) -> Result<HybridPolicyView, CommandError> {
    run_blocking("publisher unrevoke", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::unrevoke_publisher(&path, &target)
    })
    .await
}

#[tauri::command]
pub async fn set_hybrid_kill_switch(active: bool) -> Result<HybridPolicyView, CommandError> {
    run_blocking("kill-switch update", move || {
        let path = hybrid_approvals::resolve_default_path()?;
        hybrid_approvals::set_kill_switch(&path, active)
    })
    .await
}
