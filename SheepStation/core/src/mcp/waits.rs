//! Sample the front application or screen for `wait_for`, or check `verify` after a gesture.
//! `driver::observe` decides what each sample means.

use super::auth::AuthenticatedClient;
use super::capture::{frame_signature, parse_since};
use super::consent::{McpCapability, McpCapabilityTier};
use super::gestures::{map_region_to_canvas, SessionSnapshot};
use super::tools::{
    check_authority, check_bound_before, check_connection, check_not_paused, optional_name,
    parse_region, required_name, text_tool_result, verify_bound_after, ClientSessionState, ToolError,
    ToolServices, MCP_ERR_CONTROL_BUSY, MCP_ERR_INTERNAL, TEMPORARY_SNAPSHOT_REASONS,
};
use crate::driver::lookup::screen_size;
use crate::driver::observe::{Condition, Effect, FrameStability, Fresh, Judgement, Progress, Wait};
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

const FRAME_STABLE: &str = "frame_stable";

pub(super) fn condition_names() -> impl Iterator<Item = &'static str> {
    Condition::NAMES.into_iter().chain([FRAME_STABLE])
}

enum Target {
    Ui(Condition),
    Frame { region: Option<[i32; 4]>, since: Option<String> },
}

/// Parse once, before consent. The condition that requests screen access must
/// be the very same one that selects the frame sampler.
pub(super) struct Request<'a> {
    name: &'a str,
    timeout: Duration,
    target: Target,
}

pub(super) fn parse(arguments: &Value) -> Result<Request<'_>, ToolError> {
    let name = required_name(arguments, "condition")?;
    let timeout_ms = match &arguments["timeout_ms"] {
        Value::Null => DEFAULT_WAIT_MS,
        v => v.as_u64().filter(|ms| *ms <= MAX_WAIT_MS).ok_or_else(|| {
            ToolError::invalid_params(format!(
                "Parameter 'timeout_ms' must be an integer between 0 and {MAX_WAIT_MS}"
            ))
        })?,
    };
    let (target, used): (_, &[&str]) = if name == FRAME_STABLE {
        let target = Target::Frame { region: parse_region(arguments)?, since: parse_since(arguments)? };
        (target, &["x", "y", "width", "height", "since"])
    } else {
        let (condition, used) = parse_ui_condition(name, arguments)?;
        (Target::Ui(condition), used)
    };
    // Keep ignoring extensions to the original UI calls. For a screen wait,
    // a misspelt rectangle must never silently select the whole display.
    if let Some(fields) = arguments.as_object() {
        for (key, value) in fields {
            let key = key.as_str();
            let known = matches!(key, "window_title" | "menu_title" | "item_title"
                | "submenu_item_title" | "title" | "x" | "y" | "width" | "height" | "since");
            if (name == FRAME_STABLE || known)
                && !matches!(key, "vm_id" | "condition" | "timeout_ms")
                && !used.contains(&key) && !value.is_null()
            {
                return Err(ToolError::invalid_params(format!("'{name}' does not take '{key}'")));
            }
        }
    }
    Ok(Request { name, timeout: Duration::from_millis(timeout_ms), target })
}

fn parse_ui_condition(name: &str, arguments: &Value) -> Result<(Condition, &'static [&'static str]), ToolError> {
    let owned = |key| required_name(arguments, key).map(str::to_string);
    let maybe = |key| optional_name(arguments, key).map(|v| v.map(str::to_string));
    Ok(match name {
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
                "Parameter 'condition' must be one of: {}", condition_names().collect::<Vec<_>>().join(", ")
            )))
        }
    })
}

impl Request<'_> {
    pub(super) fn needs_screen(&self) -> bool {
        matches!(self.target, Target::Frame { .. })
    }

    pub(super) fn tier(&self) -> McpCapabilityTier {
        if self.needs_screen() {
            McpCapabilityTier::HostObservedReadonly
        } else {
            McpCapabilityTier::HostInitiatedGuestQuery
        }
    }

    pub(super) fn run(
        self,
        services: &ToolServices,
        client: &AuthenticatedClient,
        session: &ClientSessionState,
        vm_id: &str,
        disconnected: &dyn Fn() -> bool,
    ) -> Result<Value, ToolError> {
        let visual = self.needs_screen();
        let tier = self.tier();
        let check = || {
            check_connection(disconnected)?;
            check_authority(services, client, vm_id, McpCapability::ObserveUi)?;
            // A wait stops for the same pauses as a capture. Only a pixel
            // comparison needs the additional screen-sharing grant.
            if visual {
                check_authority(services, client, vm_id, McpCapability::ShareScreen)?;
                // Revoking input can also release a shared lease. Ordinary
                // physical input leaves it active and does not stop capture.
                let owner = services.control.status_for_vm(vm_id);
                if !owner.is_some_and(|s| s.active && s.client_id == client.client_id) {
                    return Err(ToolError::new(
                        MCP_ERR_CONTROL_BUSY, "control-stopped", "Screen sharing was stopped",
                    ));
                }
                Ok(())
            } else {
                check_not_paused(services, vm_id, McpCapability::ShareScreen)
            }
        };
        let started = Instant::now();
        let watched = match self.target {
            Target::Ui(condition) => {
                let before = check_bound_before(&*services.backend, session, vm_id, false)?;
                let mut wait = Wait::new(condition);
                watch(services, vm_id, &before, self.timeout, &check, &mut |snap| wait.look(snap))?
            }
            Target::Frame { region, since } => {
                watch_frames(services, session, vm_id, self.timeout, &check, region, since.as_deref())?
            }
        };
        Ok(text_tool_result(&json!({
            "vm_id": vm_id,
            "tier": tier.as_str(),
            "condition": self.name,
            "met": watched.met,
            "elapsed_ms": started.elapsed().as_millis() as u64,
            "samples": watched.samples,
            "unreadable_samples": watched.unreadable,
        })))
    }
}

/// Keep a full poll interval between samples. A final pair of captures
/// squeezed together at the deadline would make a redraw look settled.
fn watch_frames(
    services: &ToolServices,
    session: &ClientSessionState,
    vm_id: &str,
    timeout: Duration,
    check: &dyn Fn() -> Result<(), ToolError>,
    region: Option<[i32; 4]>,
    since: Option<&str>,
) -> Result<Watched, ToolError> {
    let backend = &*services.backend;
    let deadline = Instant::now() + timeout;
    let mut before = check_bound_before(backend, session, vm_id, region.is_some())?;
    let mut watched = Watched::default();
    let mut frames = FrameStability::default();
    let mut dimensions = None;
    loop {
        if watched.samples > 0 {
            if !timeout.is_zero() && Instant::now() + POLL >= deadline {
                break;
            }
            thread::sleep(POLL);
            check()?;
            before = verify_bound_after(backend, &before, vm_id, true)?;
            session.update_snapshot(vm_id, before.clone());
        } else {
            check()?;
        }
        if !timeout.is_zero() && Instant::now() >= deadline {
            break;
        }
        let guest = if region.is_some() {
            // A busy guest may not report its screen size during a redraw.
            // Never compare a crop in two different coordinate systems.
            let size = match backend.ui_snapshot(vm_id, "plain", None) {
                Ok(snap) => screen_size(&snap),
                Err(e) if TEMPORARY_SNAPSHOT_REASONS.contains(&e.reason.as_str()) => None,
                Err(e) => return Err(e),
            };
            check()?;
            if size.is_none() {
                let after = verify_bound_after(backend, &before, vm_id, true)?;
                check()?;
                before = after;
                session.update_snapshot(vm_id, before.clone());
                watched.samples += 1;
                watched.unreadable += 1;
                frames = FrameStability::default();
                if timeout.is_zero() {
                    break;
                }
                continue;
            }
            if !timeout.is_zero() && Instant::now() >= deadline {
                break;
            }
            size
        } else {
            None
        };
        let frame = backend.capture_frame(vm_id)?;
        check()?;
        // A replay of the same acquisition cannot confirm a quiet screen.
        let size = (frame.width, frame.height);
        if frame.generation == 0 || frame.sequence <= before.sequence
            || dimensions.replace((size, guest)).is_some_and(|old| old != (size, guest))
        {
            return Err(ToolError::stale("stale-session", "Display changed or repeated a frame"));
        }
        let crop = match region {
            Some([x, y, w, h]) => map_region_to_canvas([x, y, x + w, y + h], guest, size)
                .map_err(ToolError::invalid_params)?.0,
            None => [0, 0, frame.width, frame.height],
        };
        let signature = frame_signature(&frame, crop)?;
        // The first capture can establish the display generation. A different
        // client can advance the shared tracker further while we decode.
        let after = verify_bound_after(backend, &before, vm_id, true)?;
        if frame.generation != after.generation || after.sequence < frame.sequence {
            return Err(ToolError::stale("stale-session", "Display changed during capture"));
        }
        check()?;
        session.update_snapshot(vm_id, after.clone());
        before = after;
        watched.samples += 1;
        if !timeout.is_zero() && Instant::now() >= deadline {
            break;
        }
        match frames.look(signature, since) {
            Progress::Met => {
                watched.met = true;
                break;
            }
            Progress::NotMet if timeout.is_zero() => break,
            _ => {}
        }
    }
    Ok(watched)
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
