//! Repeated looks at the front application: `wait_for`, and `verify` after a gesture. What a snapshot means is decided in
//! `driver::observe`.

use super::auth::AuthenticatedClient;
use super::consent::{McpCapability, McpCapabilityTier};
use super::gestures::SessionSnapshot;
use super::tools::{
    check_authority, check_bound_before, check_connection, check_not_paused, optional_name,
    required_name, text_tool_result, verify_bound_after, ClientSessionState, ToolError,
    ToolServices, MCP_ERR_INTERNAL, TEMPORARY_SNAPSHOT_REASONS,
};
use crate::driver::observe::{Condition, Effect, Fresh, Judgement, Progress, Wait};
use serde_json::{json, Value};
use std::thread;
use std::time::{Duration, Instant};

const FOREGROUND_UNQUALIFIED: &str = "foreground-unqualified";
pub(super) const DEFAULT_WAIT_MS: u64 = 10_000;
pub(super) const MAX_WAIT_MS: u64 = 30_000;
/// Also how long a pause, revocation or disconnect can go unnoticed between two looks.
const POLL: Duration = Duration::from_millis(250);
/// The last look starts this long before the deadline, or it could not be back in time.
const LAST_LOOK_LEAD: Duration = Duration::from_millis(250);

/// How long a gesture's effect may take to show.
const EFFECT_TIMEOUT: Duration = Duration::from_secs(3);

#[derive(Default)]
struct Watched {
    met: bool,
    samples: u32,
    unreadable: u32,
}

/// The front application's UI, or `None` if the guest was too busy to report it.
fn look(services: &ToolServices, vm_id: &str) -> Result<Option<Value>, ToolError> {
    match services.backend.ui_snapshot(vm_id, "foreground", None) {
        // Plain snapshots cannot stand in: a background process has other windows, or none, and
        // would look like a window that closed.
        Ok(snap) if snap["uiOwnership"]["reason"] == "disabled" => Err(ToolError::new(
            MCP_ERR_INTERNAL,
            FOREGROUND_UNQUALIFIED,
            "This Mac was started without foreground snapshots; use Shut Down, then Start",
        )),
        Ok(snap) => Ok(Some(snap)),
        Err(e) if TEMPORARY_SNAPSHOT_REASONS.contains(&e.reason.as_str()) => Ok(None),
        Err(e) => Err(e),
    }
}

/// Look until `judge` is satisfied or `timeout` has passed. A zero `timeout` means one look,
/// or two if the first needs confirming. Takes no control lease and no lock between looks.
fn watch(
    services: &ToolServices,
    vm_id: &str,
    before: &SessionSnapshot,
    timeout: Duration,
    check: &dyn Fn() -> Result<(), ToolError>,
    judge: &mut dyn FnMut(Option<&Value>) -> Progress,
) -> Result<Watched, ToolError> {
    let deadline = Instant::now() + timeout;
    let last_look = deadline - LAST_LOOK_LEAD.min(timeout / 4);
    let mut watched = Watched::default();
    loop {
        check()?;
        let began = Instant::now();
        let snapshot = look(services, vm_id)?;
        let late = !timeout.is_zero() && Instant::now() >= deadline;
        verify_bound_after(&*services.backend, before, vm_id, false)?;
        check()?;
        watched.samples += 1;
        if late {
            return Ok(watched);
        }
        match judge(snapshot.as_ref()) {
            Progress::Met => {
                watched.met = true;
                return Ok(watched);
            }
            Progress::Confirming if timeout.is_zero() => {
                thread::sleep(POLL);
                continue;
            }
            Progress::Unreadable => watched.unreadable += 1,
            Progress::Confirming | Progress::NotMet => {}
        }
        let now = Instant::now();
        if began >= last_look || now >= deadline {
            return Ok(watched);
        }
        thread::sleep(last_look.saturating_duration_since(now).min(POLL));
    }
}

fn parse_condition(arguments: &Value) -> Result<(Condition, &str), ToolError> {
    let name = required_name(arguments, "condition")?;
    let owned = |key| required_name(arguments, key).map(str::to_string);
    let maybe = |key| optional_name(arguments, key).map(|v| v.map(str::to_string));
    let (condition, used): (_, &[&str]) = match name {
        "window_present" => {
            (Condition::WindowPresent { title: owned("window_title")? }, &["window_title"])
        }
        "window_absent" => {
            (Condition::WindowAbsent { title: owned("window_title")? }, &["window_title"])
        }
        "menu_ready" => (
            Condition::MenuReady {
                menu: owned("menu_title")?,
                item: owned("item_title")?,
                submenu_item: maybe("submenu_item_title")?,
            },
            &["menu_title", "item_title", "submenu_item_title"],
        ),
        "control_actionable" => (
            Condition::ControlActionable {
                title: owned("title")?,
                window: maybe("window_title")?,
            },
            &["title", "window_title"],
        ),
        _ => {
            return Err(ToolError::invalid_params(format!(
                "Parameter 'condition' must be one of: {}", Condition::NAMES.join(", ")
            )))
        }
    };
    // Dropping a name would wait for something other than what the client meant.
    for key in ["window_title", "menu_title", "item_title", "submenu_item_title", "title"] {
        if !used.contains(&key) && !arguments[key].is_null() {
            return Err(ToolError::invalid_params(format!("'{name}' does not take '{key}'")));
        }
    }
    Ok((condition, name))
}

pub(super) fn wait_for(
    services: &ToolServices,
    client: &AuthenticatedClient,
    session: &ClientSessionState,
    vm_id: &str,
    arguments: &Value,
    disconnected: &dyn Fn() -> bool,
) -> Result<Value, ToolError> {
    let (condition, name) = parse_condition(arguments)?;
    let timeout_ms = match &arguments["timeout_ms"] {
        Value::Null => DEFAULT_WAIT_MS,
        v => v.as_u64().filter(|ms| *ms <= MAX_WAIT_MS).ok_or_else(|| {
            ToolError::invalid_params(format!(
                "Parameter 'timeout_ms' must be an integer between 0 and {MAX_WAIT_MS}"
            ))
        })?,
    };
    let check = || {
        check_connection(disconnected)?;
        check_authority(services, client, vm_id, McpCapability::ObserveUi)?;
        // A single look is allowed during Pause, but a wait is work the user asked to stop. It
        // stops for the same pauses as captures: the user's own input does not end it.
        check_not_paused(services, vm_id, McpCapability::ShareScreen)
    };
    let started = Instant::now();
    let before = check_bound_before(&*services.backend, session, vm_id, false)?;
    let mut wait = Wait::new(condition);
    let timeout = Duration::from_millis(timeout_ms);
    let watched = watch(services, vm_id, &before, timeout, &check, &mut |snap| wait.look(snap))?;
    Ok(text_tool_result(&json!({
        "vm_id": vm_id,
        "tier": McpCapabilityTier::HostInitiatedGuestQuery.as_str(),
        "condition": name,
        "met": watched.met,
        "elapsed_ms": started.elapsed().as_millis() as u64,
        "samples": watched.samples,
        // Without this, a guest too busy to answer would look like a condition that is false.
        "unreadable_samples": watched.unreadable,
    })))
}

/// What a gesture changed, with the evidence. Never an error, as the gesture was already sent.
pub(super) fn watch_effect(
    services: &ToolServices,
    vm_id: &str,
    session: &SessionSnapshot,
    before: &Value,
    check: &dyn Fn() -> Result<(), ToolError>,
    judge: &dyn Fn(&Value) -> Judgement,
) -> (Effect, &'static str) {
    const UNREADABLE: (Effect, &str) = (Effect::Unknown, "ui-unreadable");
    let mut fresh = Fresh::after(before);
    let mut seen = UNREADABLE;
    let watched = watch(services, vm_id, session, EFFECT_TIMEOUT, check, &mut |snap| {
        let Some(snap) = fresh.admit(snap) else {
            // The change may have come since the last good look.
            seen = UNREADABLE;
            return Progress::Unreadable;
        };
        let judgement = judge(snap);
        seen = (judgement.effect, judgement.evidence);
        if judgement.settled { Progress::Met } else { Progress::NotMet }
    });
    match watched {
        Ok(_) => seen,
        Err(e) if e.reason == FOREGROUND_UNQUALIFIED => UNREADABLE,
        Err(_) => (Effect::Unknown, "interrupted"),
    }
}
