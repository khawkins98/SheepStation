//! Shared staging records and cancellation state. The shell owns command dispatch.
use crate::volumes;
use std::collections::HashMap;
use std::sync::{Arc, Mutex};

#[derive(serde::Serialize, serde::Deserialize)]
pub struct StagedMedia {
    pub path: String,
    pub volume: String,
    pub cached: bool,
    pub kind: String,
    /// What `sheep stage` had to shorten to fit HFS's 31-character filenames.
    ///
    /// The Library path shortens instead of offering (the user did not author the
    /// names inside a downloaded archive and cannot reach into it to change them),
    /// so this is how the shortening reaches them at all -- the frontend says it
    /// after the Get, including the caveat that a classic application finds its
    /// files by name and may not survive one being renamed.
    ///
    /// `#[serde(default)]` so an older `sheep` beside a newer app still parses:
    /// nothing renamed is the honest reading of a producer that cannot report it,
    /// and it is not worth failing an otherwise complete stage over.
    #[serde(default)]
    pub renamed: Vec<volumes::NameChange>,
}

#[derive(Default, Clone)]
pub struct StageOperations(pub Arc<Mutex<HashMap<String, StageOperation>>>);
pub struct StageOperation {
    pub pgid: Option<i32>,
    pub cancelled: bool,
    pub next_child_allowed: bool,
}

pub fn begin_stage_operation(
    operations: &StageOperations,
    operation_id: &str,
) -> Result<(), String> {
    if operation_id.is_empty() {
        return Err("software operation id is empty".to_string());
    }
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    if active.contains_key(operation_id) {
        return Err("software operation id is already active".to_string());
    }
    // The lease outlives either child. In particular, the cancelled tombstone remains while the
    // frontend crosses fetch -> prepare, so a click in that gap cannot be mistaken for "not found"
    // and then allow preparation to start behind a disabled Cancelling overlay.
    active.insert(
        operation_id.to_string(),
        StageOperation {
            pgid: None,
            cancelled: false,
            next_child_allowed: true,
        },
    );
    Ok(())
}

pub fn finish_stage_operation(
    operations: &StageOperations,
    operation_id: &str,
) -> Result<(), String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    match active.get(operation_id) {
        Some(StageOperation { pgid: Some(_), .. }) => {
            return Err("cannot finish a software operation while its child is active".to_string());
        }
        Some(_) => {}
        None => return Err("software operation id is not active".to_string()),
    }
    active.remove(operation_id);
    Ok(())
}

pub fn claim_stage_child(
    operations: &StageOperations,
    operation_id: &str,
    pgid: i32,
) -> Result<bool, String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active
        .get_mut(operation_id)
        .ok_or("software operation id is not active")?;
    if operation.cancelled {
        return Ok(false);
    }
    if !operation.next_child_allowed {
        return Err("software operation no longer accepts a staging child".to_string());
    }
    if operation.pgid.is_some() {
        return Err("software operation already owns a child".to_string());
    }
    operation.pgid = Some(pgid);
    Ok(true)
}

pub fn close_stage_cancellation(
    operations: &StageOperations,
    operation_id: &str,
) -> Result<bool, String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active
        .get_mut(operation_id)
        .ok_or("software operation id is not active")?;
    if operation.pgid.is_some() {
        return Err("cannot close software cancellation while its child is active".to_string());
    }
    // This is the atomic prepare-complete boundary. If Cancel won the lock, the caller must not
    // begin attachment; otherwise no future child exists and pgid=None must mean non-cancellable.
    // Keeping those meanings explicit prevents reporting accepted while a copy/insert continues.
    if operation.cancelled {
        return Ok(false);
    }
    operation.next_child_allowed = false;
    Ok(true)
}

pub fn release_stage_child(
    operations: &StageOperations,
    operation_id: &str,
    pgid: i32,
) -> Result<(), String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active
        .get_mut(operation_id)
        .ok_or("software operation ownership disappeared before child completion")?;
    if operation.pgid != Some(pgid) {
        return Err("software operation child ownership changed before reap".to_string());
    }
    operation.pgid = None;
    Ok(())
}

pub fn request_stage_cancellation<F>(
    operations: &StageOperations,
    operation_id: &str,
    signal_group: F,
) -> Result<bool, String>
where
    F: FnOnce(i32) -> Result<(), String>,
{
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let Some(operation) = active.get_mut(operation_id) else {
        return Ok(false);
    };
    match operation.pgid {
        Some(pgid) => signal_group(pgid).map(|()| {
            operation.cancelled = true;
            true
        }),
        // Accepted only while another staging child can still be claimed. After preparation the
        // remaining attachment/insertion has no cancellation owner, so it must return false.
        None if operation.next_child_allowed => {
            operation.cancelled = true;
            Ok(true)
        }
        None => Ok(false),
    }
}

#[derive(Clone, serde::Serialize, serde::Deserialize, Debug, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct StageProgress {
    pub version: u8,
    pub phase: String,
    pub completed: Option<u64>,
    pub total: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item_index: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item_total: Option<u64>,
}

#[derive(serde::Serialize, serde::Deserialize)]
pub struct ClassicSoftwareEntry {
    pub id: String,
    pub title: String,
    pub kind: String,
    pub credit: String,
    pub description: String,
    pub default_selected: bool,
    pub license: String,
    pub size_bytes: Option<u64>,
    pub source: String,
    pub url: String,
    pub selectable: bool,
}

#[derive(serde::Serialize, serde::Deserialize)]
pub struct CatalogEntry {
    pub id: String,
    pub title: String,
    pub source: String,
    pub url: String,
    pub notes: String,
}

#[derive(serde::Serialize, serde::Deserialize)]
#[serde(tag = "kind", rename_all = "lowercase")]
pub enum CatalogResolution {
    Fetched { path: String, cached: bool },
    Linkout { url: String, reason: String },
}
