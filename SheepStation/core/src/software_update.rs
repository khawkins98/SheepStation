//! Turn Mac OS 9's weekly Software Update schedule off on a Mac this app made (#3013).
//!
//! WHY (technical): Mac OS 9.2.2 creates `System Folder:Preferences:Software Update Preferences`
//! at the installed system's FIRST boot with a weekly schedule enabled (resource 'scpp' 1756). On
//! the scheduled evening its background "Software Update Engine" runs and does not finish, and
//! while it runs a confirmed Shut Down clears the dialog and the Mac keeps running (measured,
//! #3011/#3013). The maintainer decided (2026-11-15) that the install journey turns the schedule
//! off on new Macs. WHY (plain): a Mac made by the supported journey otherwise refuses to shut
//! down one evening a week, and Force Stop leaves its disk not cleanly unmounted.
//!
//! ONE implementation of the byte edit: the bundled `SheepShaver/e2e/sse2e/guest_software_update.py`,
//! the same file the e2e harness imports and tests (synthetic fixtures, plus a local test on a
//! copy of a real library disk that `cmp` checks byte by byte). This module decides only WHEN
//! the edit may run and records what it did; it never interprets HFS+ or the record itself.
//!
//! When: the record does not exist until the installed system's first boot, so the edit cannot
//! be applied during installation. It runs at a STOP of a journey Mac (one created from the
//! installer, marked `pending` at creation) once its installed role is committed: after the Mac
//! process has been reaped, with this Mac's storage lease held, on the disk inside its own
//! bundle. Same-PID Restarts are not stops. If the file or record is absent at that stop the
//! receipt says `absent` and the step retries at the next stops, at most
//! [`MAX_ABSENT_ATTEMPTS`] times, rather than never or forever.
//!
//! What this does NOT do: it never edits a Mac without a `pending` journey receipt (existing
//! library Macs are offered the change with consent instead, #3013 part 3), never an imported
//! or external disk, never while the Mac runs, and never the installer ISO or any asset. It does
//! not verify that Mac OS honours a cleared mask beyond the one pinned-clock boot of #3011.
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// The receipt, in the Mac's bundle beside its disk. Separate from the library manifest so a
/// failed or retried edit never touches the manifest's publication machinery.
pub const RECEIPT_FILE: &str = "software-update-schedule.json";
pub const SCHEMA: u32 = 2;
pub const STATE_PREPARED: &str = "prepared";
pub const STATE_NOT_APPLIED: &str = "not-applied";
pub const STATE_UNRESOLVED: &str = "unresolved";
/// Stops at which an absent record is retried before the step gives up (`gave-up`).
pub const MAX_ABSENT_ATTEMPTS: u32 = 3;
pub const ORIGIN_JOURNEY: &str = "install-journey";

pub const STATE_PENDING: &str = "pending";
pub const STATE_DISABLED: &str = "disabled";
pub const STATE_ALREADY_OFF: &str = "already-off";
pub const STATE_ABSENT: &str = "absent";
pub const STATE_GAVE_UP: &str = "gave-up";
pub const STATE_REFUSED: &str = "refused";

#[derive(Serialize, Deserialize, Clone, Debug, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct ScheduleReceipt {
    pub schema: u32,
    pub state: String,
    pub origin: String,
    pub updated_at: String,
    /// Stops at which the record was looked for and not found.
    #[serde(default)]
    pub attempts: u32,
    /// Disk file name inside the bundle (not a full path).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub disk: Option<String>,
    /// The original 20-byte record, hex: enough to restore it exactly.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub before_record: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub after_record: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub before_schedule: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub after_schedule: Option<String>,
    /// First 16 hex digits of sha256 of the record after the edit.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub after_sha256: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub detail: Option<String>,
    /// Immutable helper plan, including full before/after and image/resource binding.
    /// Terminal unresolved is a permanent barrier, not permission to try again.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub operation: Option<serde_json::Value>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub operation_vm: Option<String>,
}

pub fn receipt_path(vm_dir: &Path) -> PathBuf {
    vm_dir.join(RECEIPT_FILE)
}

pub fn load_receipt(vm_dir: &Path) -> Result<Option<ScheduleReceipt>, String> {
    let path = receipt_path(vm_dir);
    match std::fs::read(&path) {
        Ok(bytes) if bytes.len() <= 32768 => {
            let r: ScheduleReceipt = serde_json::from_slice(&bytes)
                .map_err(|e| format!("Software Update receipt is unreadable: {e}"))?;
            if !matches!(r.schema, 1 | SCHEMA) || ![STATE_PENDING, STATE_ABSENT, STATE_GAVE_UP,
                STATE_REFUSED, STATE_DISABLED, STATE_ALREADY_OFF, STATE_PREPARED,
                STATE_NOT_APPLIED, STATE_UNRESOLVED, STATE_DECLINED].contains(&r.state.as_str()) {
                return Err("Software Update receipt has an unknown schema or state".into());
            }
            Ok(Some(r))
        }
        Ok(_) => Err("Software Update receipt is too large".into()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(format!("Software Update receipt could not be read: {e}")),
    }
}

#[cfg(any(test, feature = "test-support"))]
thread_local! { static PUBLICATION_FAULT: std::cell::RefCell<Option<&'static str>> = const { std::cell::RefCell::new(None) }; }
#[cfg(any(test, feature = "test-support"))]
fn publication_fault(stage: &str) -> std::io::Result<()> {
    if PUBLICATION_FAULT.with(|f| *f.borrow() == Some(stage)) {
        Err(std::io::Error::other(format!("injected receipt {stage}")))
    } else { Ok(()) }
}

/// Write-then-rename in the same directory, synced, so a crash leaves the old or the new
/// receipt and never a torn one.
pub fn save_receipt(vm_dir: &Path, receipt: &ScheduleReceipt) -> Result<(), String> {
    use std::io::Write;
    let path = receipt_path(vm_dir);
    let nonce = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)
        .map_err(|e| e.to_string())?.as_nanos();
    let tmp = vm_dir.join(format!(".{RECEIPT_FILE}.{}.{nonce}.tmp", std::process::id()));
    let body = serde_json::to_vec_pretty(receipt).map_err(|e| e.to_string())?;
    use std::os::unix::fs::OpenOptionsExt;
    let mut created = false;
    let mut publish = || -> std::io::Result<()> {
        #[cfg(any(test, feature = "test-support"))] publication_fault("create")?;
        let mut file = std::fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(&tmp)?;
        created = true;
        #[cfg(any(test, feature = "test-support"))] publication_fault("write")?;
        file.write_all(&body)?;
        file.write_all(b"\n")?;
        #[cfg(any(test, feature = "test-support"))] publication_fault("file-sync")?;
        file.sync_all()?;
        #[cfg(any(test, feature = "test-support"))] publication_fault("rename")?;
        std::fs::rename(&tmp, &path)?;
        // Rename visibility is not durable publication. A failed directory sync must not
        // authorize a byte write or let a guest run past an uncertain recovery barrier.
        #[cfg(any(test, feature = "test-support"))] publication_fault("dir-open")?;
        let dir = std::fs::File::open(vm_dir)?;
        #[cfg(any(test, feature = "test-support"))] publication_fault("dir-sync")?;
        dir.sync_all()
    };
    let result = publish();
    if created { let _ = std::fs::remove_file(&tmp); }
    result.map_err(|e| format!("Could not durably publish the Software Update receipt: {e}"))?;
    Ok(())
}

pub fn pending_journey_receipt(now: &str) -> ScheduleReceipt {
    ScheduleReceipt {
        schema: SCHEMA,
        state: STATE_PENDING.into(),
        origin: ORIGIN_JOURNEY.into(),
        updated_at: now.into(),
        ..Default::default()
    }
}

/// Schedule editing is qualified only for the 9.2.2 install journey. An
/// observed version that disagrees with the declaration must refuse the edit.
pub(crate) fn journey_target_is_922(declared: Option<&str>, observed: Option<&str>) -> bool {
    use crate::native_target::NativeTarget;
    NativeTarget::declared(declared) == Ok(NativeTarget::MacOs922)
        && observed.is_none_or(|name| name == NativeTarget::MacOs922.name())
}

/// Whether this stop should run the journey step. Pure, so every refusal is testable.
///
/// Requires a journey receipt that is `pending` or `absent` under the retry bound, AND a
/// native-separate Mac whose installed role is committed (before that the installed system has
/// not booted, so the record cannot exist), AND a Mac created from the installer rather than an
/// imported disk. Everything else, including no receipt at all (an existing library Mac),
/// returns false: those are part 3's consent offer, never a silent edit.
pub fn journey_step_due(profile: &crate::vm::VmProfile, receipt: Option<&ScheduleReceipt>) -> bool {
    let Some(receipt) = receipt else { return false };
    if !matches!(receipt.schema, 1 | SCHEMA) || receipt.origin != ORIGIN_JOURNEY {
        return false;
    }
    let state_due = receipt.state == STATE_PENDING
        || (receipt.state == STATE_ABSENT && receipt.attempts < MAX_ABSENT_ATTEMPTS);
    state_due
        && journey_target_is_922(profile.os_target.as_deref(), profile.os_version.as_deref())
        && profile.is_native_separate_newworld()
        && profile.newworld_boot_role.as_deref() == Some(crate::vm::NEWWORLD_BOOT_INSTALLED)
        && profile.system_disk_import.is_none()
        && profile.installer_media.as_deref().is_some_and(|m| !m.is_empty())
}

/// What the bundled script reported.
#[derive(Debug, Clone, PartialEq)]
pub enum EditOutcome {
    /// Edited, or already off; carries the script's receipt object.
    Edited { changed: bool, receipt: serde_json::Value },
    Absent { token: String, reason: String },
    Refused { detail: String },
}

/// Parse the script's single JSON line. Anything unexpected is a refusal, never a success.
pub fn parse_tool_output(exit_ok: bool, stdout: &str) -> EditOutcome {
    let line = stdout.lines().rev().find(|l| !l.trim().is_empty()).unwrap_or("");
    let value: serde_json::Value = match serde_json::from_str(line) {
        Ok(v) => v,
        Err(_) => return EditOutcome::Refused { detail: "the Software Update helper gave no readable answer".into() },
    };
    let ok = value.get("ok").and_then(|v| v.as_bool()) == Some(true);
    if !exit_ok || !ok {
        let detail = value.get("error").and_then(|v| v.as_str()).unwrap_or("the helper refused").to_string();
        return EditOutcome::Refused { detail };
    }
    if let Some(token) = value.get("absent").and_then(|v| v.as_str()) {
        let reason = value.get("reason").and_then(|v| v.as_str()).unwrap_or("").to_string();
        return EditOutcome::Absent { token: token.into(), reason };
    }
    match value.get("receipt") {
        Some(receipt) if receipt.get("before").is_some() && receipt.get("after").is_some() => {
            // The edit's own contract: after == before with the two mask bytes zeroed.
            let before = receipt["before"].as_str().unwrap_or("");
            let after = receipt["after"].as_str().unwrap_or("");
            if before.len() != 40 || after.len() != 40 || !before.bytes().all(|b| b.is_ascii_hexdigit()) || !after.bytes().all(|b| b.is_ascii_hexdigit()) || before[..8] != after[..8] || before[12..] != after[12..] || &after[8..12] != "0000" {
                return EditOutcome::Refused { detail: "the helper's receipt does not describe a mask-only edit".into() };
            }
            EditOutcome::Edited { changed: before != after, receipt: receipt.clone() }
        }
        _ => EditOutcome::Refused { detail: "the helper's answer had no receipt".into() },
    }
}

/// The next receipt after one attempt. Pure.
pub fn next_receipt(prev: &ScheduleReceipt, outcome: &EditOutcome, disk: &str, now: &str) -> ScheduleReceipt {
    let mut next = ScheduleReceipt {
        schema: SCHEMA,
        origin: prev.origin.clone(),
        updated_at: now.into(),
        attempts: prev.attempts,
        disk: Some(disk.into()),
        ..Default::default()
    };
    let text = |v: &serde_json::Value, k: &str| v.get(k).and_then(|x| x.as_str()).map(str::to_string);
    match outcome {
        EditOutcome::Edited { changed, receipt } => {
            next.state = if *changed { STATE_DISABLED } else { STATE_ALREADY_OFF }.into();
            next.before_record = text(receipt, "before");
            next.after_record = text(receipt, "after");
            next.before_schedule = text(receipt, "before_schedule");
            next.after_schedule = text(receipt, "after_schedule");
            next.after_sha256 = text(receipt, "after_sha256");
        }
        EditOutcome::Absent { token, .. } => {
            next.attempts = prev.attempts + 1;
            next.state = if next.attempts >= MAX_ABSENT_ATTEMPTS { STATE_GAVE_UP } else { STATE_ABSENT }.into();
            next.detail = Some(token.clone());
        }
        EditOutcome::Refused { detail } => {
            next.state = STATE_REFUSED.into();
            next.detail = Some(detail.chars().take(300).collect());
        }
    }
    next
}

/// Run `read` or `disable` on `image` via pure-Rust `guest_su_editor`.
#[cfg(any(test, feature = "test-support"))]
fn run_tool(action: &str, image: &Path) -> EditOutcome {
    if action == "disable" {
        let prep = match crate::guest_su_editor::transaction(image, "prepare", None) {
            Ok(v) => v,
            Err(detail) => return EditOutcome::Refused { detail },
        };
        if let Some(tok) = prep["absent"].as_str() {
            return EditOutcome::Absent {
                token: tok.into(),
                reason: prep["reason"].as_str().unwrap_or("").into(),
            };
        }
        let plan = prep["plan"].clone();
        if let Err(detail) = crate::guest_su_editor::transaction(image, "apply", Some(&plan)) {
            return EditOutcome::Refused { detail };
        }
        return parse_tool_output(
            true,
            &serde_json::json!({"ok": true, "receipt": plan}).to_string(),
        );
    }
    EditOutcome::Refused {
        detail: format!("unsupported test action {action}"),
    }
}

/// Run `prepare`, `apply`, or `recover` directly inside the caller's `StorageLock`
/// via pure-Rust `guest_su_editor` (zero Python subprocesses).
fn run_operation(
    action: &str,
    image: &Path,
    plan: Option<&serde_json::Value>,
    lease: &crate::vm::StorageLock,
    vm_dir: &Path,
) -> Result<serde_json::Value, String> {
    lease.owns_bundle(vm_dir).map_err(|e| e.to_string())?;
    crate::guest_su_editor::transaction(image, action, plan)
}

/// Holds the disk image's own lock while its bytes are edited, as the engine does while a Mac runs.
///
/// The storage lease covers only this Mac's bundle. macOS (an attached image), a Mac that shares
/// the image, or an engine started without the app can hold the disk itself, and an edit under any
/// of them can damage it.
pub(crate) struct ImageLock(std::fs::File);

impl ImageLock {
    /// An error only when somebody holds the disk, and before the receipt changes, so a step that
    /// was due stays due. `None` when there is nothing to hold: an image that cannot be opened is
    /// the editor's to report, and a volume without locks is edited unprotected, as the engine
    /// also runs there.
    pub(crate) fn acquire(image: &Path) -> Result<Option<Self>, String> {
        use std::os::{fd::AsRawFd, unix::fs::OpenOptionsExt};
        let Ok(file) = std::fs::OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
            .open(image)
        else {
            return Ok(None);
        };
        if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 {
            return Ok(Some(Self(file)));
        }
        match std::io::Error::last_os_error().raw_os_error() {
            Some(libc::EWOULDBLOCK) => {
                Err("This Mac's disk is in use by another program. Nothing was changed.".into())
            }
            _ => Ok(None),
        }
    }
}

impl Drop for ImageLock {
    fn drop(&mut self) {
        use std::os::fd::AsRawFd;
        // Closing is not enough: a child forked at this moment has a copy until it calls exec.
        unsafe { libc::flock(self.0.as_raw_fd(), libc::LOCK_UN) };
    }
}

/// One operation; the injected runner/publication seam is also exercised by fault tests.
/// No possible-write failure may replace the immutable before-image with a fresh observation.
fn edit_operation(prev: &ScheduleReceipt, id: &str, disk: &Path,
    mut run: impl FnMut(&str, Option<&serde_json::Value>) -> Result<serde_json::Value, String>,
    mut publish: impl FnMut(&ScheduleReceipt) -> Result<(), String>) -> Result<ScheduleReceipt, String> {
    let name = disk.file_name().and_then(|s| s.to_str()).unwrap_or_default();
    let now = crate::vm::now_timestamp();
    let answer = match run("prepare", None) {
        Ok(answer) => answer,
        Err(detail) => {
            let r = next_receipt(prev, &EditOutcome::Refused { detail }, name, &now);
            publish(&r)?;
            return Ok(r);
        }
    };
    if let Some(token) = answer["absent"].as_str() {
        let r = next_receipt(prev, &EditOutcome::Absent { token: token.into(), reason: String::new() }, name, &now);
        publish(&r)?;
        return Ok(r);
    }
    let plan = answer.get("plan").ok_or("setting helper returned no plan")?;
    if plan["schema"] != 1 || !plan["binding"].is_object() { return Err("invalid setting plan".into()); }
    let outcome = parse_tool_output(true, &serde_json::json!({"ok": true, "receipt": plan}).to_string());
    if !matches!(outcome, EditOutcome::Edited { .. }) { return Err("invalid setting before/after plan".into()); }
    let mut r = next_receipt(prev, &outcome, name, &now);
    r.state = STATE_PREPARED.into();
    r.operation_vm = Some(id.into());
    r.operation = Some(plan.clone());
    publish(&r)?; // The only permission to apply: the original is durably published first.
    match run("apply", r.operation.as_ref()) {
        Ok(out) if [STATE_DISABLED, STATE_ALREADY_OFF].contains(&out["state"].as_str().unwrap_or("")) => {
            r.state = out["state"].as_str().unwrap().into();
        }
        _ => {
            // A failed helper may already have written. Preserve prepared; before any guest
            // runs, the prelaunch seam will classify it under the same storage reservation.
            r.detail = Some("The setting could not be confirmed; its original record was retained.".into());
        }
    }
    publish(&r)?;
    Ok(r)
}

/// Must run before ANY next guest launch, under the bundle's storage lease.
/// Terminal unresolved is never observed/retried again: guest writes cannot certify an old edit.
pub fn recover_before_start(id: &str, lease: &crate::vm::StorageLock) -> Result<(), String> {
    let vm_dir = crate::vm::vm_dir_for(id);
    lease.owns_bundle(&vm_dir).map_err(|e| e.to_string())?;
    let Some(mut r) = load_receipt(&vm_dir)? else { return Ok(()) };
    if r.state != STATE_PREPARED {
        if r.operation.is_some() {
            // Also establish publication after a prior rename succeeded but dir sync failed.
            std::fs::File::open(receipt_path(&vm_dir)).and_then(|f| f.sync_all())
                .and_then(|_| {
                    let dir = std::fs::File::open(&vm_dir)?;
                    #[cfg(any(test, feature = "test-support"))] publication_fault("dir-sync")?;
                    dir.sync_all()
                }).map_err(|e| e.to_string())?;
        }
        return Ok(());
    }
    let plan = r.operation.as_ref().ok_or("Prepared setting receipt has no original plan")?;
    if r.schema != SCHEMA || r.operation_vm.as_deref() != Some(id)
        || r.before_record.as_deref() != plan["before"].as_str()
        || r.after_record.as_deref() != plan["after"].as_str() {
        return Err("Prepared setting receipt has inconsistent ownership or original bytes".into());
    }
    lease.owns_bundle(&vm_dir).map_err(|e| e.to_string())?;
    let observed = crate::vm::get_profile(id).and_then(|p| crate::vm::owned_newworld_disk(&p))
        .and_then(|disk| {
            if disk.file_name().and_then(|s| s.to_str()) != r.disk.as_deref() {
                return Err("The setting image name changed".into());
            }
            run_operation("recover", &disk, Some(plan), lease, &vm_dir)
        });
    r.state = match observed.as_ref().ok().and_then(|v| v["state"].as_str()) {
        Some(STATE_DISABLED) => STATE_DISABLED,
        Some(STATE_ALREADY_OFF) => STATE_ALREADY_OFF,
        Some(STATE_NOT_APPLIED) => STATE_NOT_APPLIED,
        _ => STATE_UNRESOLVED,
    }.into();
    if r.state == STATE_UNRESOLVED {
        r.detail = Some("The setting could not be confirmed; its original record was retained. Automatic changes are disabled.".into());
    }
    // Failure defers launch. Success, including terminal unresolved, permits ordinary startup.
    save_receipt(&vm_dir, &r)
}

/// The journey step at a stop. `Ok(None)` when nothing was due. Holds the storage lease for the
/// whole read-edit-receipt sequence; a lease that cannot be taken (the Mac was started again at
/// once) leaves the receipt as it was, so the next stop retries without spending an attempt.
pub fn after_stop(id: &str) -> Result<Option<ScheduleReceipt>, String> {
    let vm_dir = crate::vm::vm_dir_for(id);
    if is_suspended(&vm_dir)? {
        return Ok(None); // Still pending: the next real stop applies it.
    }
    let profile = crate::vm::get_profile(id)?;
    if !journey_step_due(&profile, load_receipt(&vm_dir)?.as_ref()) {
        return Ok(None);
    }
    let lease = crate::vm::lock_storage(id)?;
    // Re-read under the lease: the profile or receipt may have changed since the check.
    let profile = crate::vm::get_profile(id)?;
    let Some(prev) = load_receipt(&vm_dir)? else { return Ok(None) };
    if !journey_step_due(&profile, Some(&prev)) {
        return Ok(None);
    }
    let disk = crate::package_install::settled_system_disk(&profile, &vm_dir, &lease)?;
    let _image = ImageLock::acquire(&disk)?;
    let next = edit_operation(&prev, id, &disk,
        |action, plan| run_operation(action, &disk, plan, &lease, &vm_dir),
        |r| save_receipt(&vm_dir, r))?;
    Ok(Some(next))
}

// ---------------------------------------------------------------------------------------------
// #3013 part 3: existing library Macs are OFFERED the same edit, and get it only on consent.
//
// Technical: a Mac with no receipt at all predates the journey step (or was imported). The app
// reads its schedule (read-only, under the storage lease) and, if it is on, asks once. Turn Off
// runs the same bundled edit under the lease and records a receipt with origin
// `existing-mac-offer`; Don't Ask Again records `declined`; Not Now records nothing on disk and is
// remembered only by this app process, so the next launch asks again. Plain: nobody's Mac is
// changed without being asked, and nobody is asked twice after saying "don't ask".
// Limits: offered only for a stopped, installed NewWorld Mac reporting Mac OS 9.2.2 whose system
// disk is inside its own bundle (an imported disk is the app's own copy there and is included);
// a disk without the preferences file, a schedule already off, or any reader refusal is no offer.

pub const ORIGIN_OFFER: &str = "existing-mac-offer";
pub const STATE_DECLINED: &str = "declined";

#[derive(Serialize, Clone, Debug, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct ScheduleOffer {
    pub id: String,
    pub name: String,
    /// Firing weekdays, e.g. ["Tue"].
    pub days: Vec<String>,
    /// Time of day it fires from, "HH:MM".
    pub from: String,
}

/// Resuming a suspended Mac puts its disk back, so an edit made meanwhile would be undone while its
/// receipt still says it was done.
fn is_suspended(vm_dir: &Path) -> Result<bool, String> {
    crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(vm_dir))
}

/// Whether a library Mac may be offered the edit at all, before reading its disk. Pure.
pub fn offer_candidate(profile: &crate::vm::VmProfile, receipt: Option<&ScheduleReceipt>) -> bool {
    if receipt.is_some() {
        // Any receipt (journey pending or done, an earlier Turn Off, Don't Ask Again) settles it.
        return false;
    }
    let is_922 = match profile.os_version.as_deref() {
        Some(seen) => seen == "Mac OS 9.2.2",
        None => profile.os_target.as_deref() == Some("macos922"),
    };
    is_922 && profile.is_installed_newworld()
}

/// The schedule as the script's `read` reports it: Some((days, from)) when it is on.
pub fn parse_read_output(exit_ok: bool, stdout: &str) -> Option<(Vec<String>, String)> {
    let line = stdout.lines().rev().find(|l| !l.trim().is_empty())?;
    let value: serde_json::Value = serde_json::from_str(line).ok()?;
    if !exit_ok || value.get("ok").and_then(|v| v.as_bool()) != Some(true) {
        return None;
    }
    let schedule = value.get("schedule")?;
    if schedule.get("on").and_then(|v| v.as_bool()) != Some(true) {
        return None;
    }
    let days: Vec<String> = schedule.get("days")?.as_array()?
        .iter().filter_map(|d| d.as_str().map(str::to_string)).collect();
    let from = schedule.get("from")?.as_str()?.to_string();
    if days.is_empty() { None } else { Some((days, from)) }
}

fn read_tool(image: &Path) -> Option<(Vec<String>, String)> {
    crate::guest_su_editor::read_schedule(image).ok().flatten()
}

/// The offer for one Mac, or None. Takes and releases the storage lease around the read, so a
/// running Mac (which holds its lease) is never read, let alone offered.
pub fn offer_for(id: &str) -> Option<ScheduleOffer> {
    let _lease = crate::vm::lock_storage(id).ok()?;
    let profile = crate::vm::get_profile(id).ok()?;
    let vm_dir = crate::vm::vm_dir_for(id);
    if !offer_candidate(&profile, load_receipt(&vm_dir).ok()?.as_ref()) {
        return None;
    }
    let disk = crate::vm::owned_newworld_disk(&profile).ok()?;
    let (days, from) = read_tool(&disk)?;
    Some(ScheduleOffer { id: id.into(), name: profile.name.clone(), days, from })
}

/// Every Mac to ask about now, skipping running ones and ones deferred ("Not Now") this launch.
pub fn offers(running: &std::collections::HashSet<String>, deferred: &std::collections::HashSet<String>) -> Vec<ScheduleOffer> {
    crate::vm::list_profiles().into_iter()
        .filter(|p| !running.contains(&p.id) && !deferred.contains(&p.id))
        .filter(|p| !is_suspended(&crate::vm::vm_dir_for(&p.id)).unwrap_or(true))
        .filter_map(|p| offer_for(&p.id))
        .collect()
}

/// Turn Off, on the user's consent. Refuses a running Mac, and anything that is no longer a
/// candidate (another window already answered). The receipt keeps the original record.
pub fn apply_offer(id: &str, running: bool) -> Result<ScheduleReceipt, String> {
    if running {
        return Err("Shut this Mac down first; its settings can be changed only while it is stopped.".into());
    }
    let lease = crate::vm::lock_storage(id)?;
    let profile = crate::vm::get_profile(id)?;
    let vm_dir = crate::vm::vm_dir_for(id);
    if is_suspended(&vm_dir)? {
        return Err("This Mac is suspended. Resume it and shut it down first.".into());
    }
    if !offer_candidate(&profile, load_receipt(&vm_dir)?.as_ref()) {
        return Err("This Mac's Software Update setting was already handled.".into());
    }
    let disk = crate::package_install::settled_system_disk(&profile, &vm_dir, &lease)?;
    let _image = ImageLock::acquire(&disk)?;
    let prev = ScheduleReceipt { schema: SCHEMA, origin: ORIGIN_OFFER.into(), ..Default::default() };
    // Use the journey's durable transaction. An error after writing can leave
    // the disk changed, so the UI must report uncertainty and let prelaunch
    // recovery classify the retained intent under the same storage lease.
    let uncertain = "Check the setting in Control Panels > Software Update inside Mac OS. SheepStation could not confirm the result.";
    let next = edit_operation(&prev, id, &disk,
        |action, plan| run_operation(action, &disk, plan, &lease, &vm_dir),
        |receipt| save_receipt(&vm_dir, receipt)).map_err(|detail| {
            eprintln!("[software-update] offer edit could not finish: {detail}");
            uncertain.to_string()
        })?;
    match next.state.as_str() {
        STATE_DISABLED | STATE_ALREADY_OFF => Ok(next),
        _ => Err(uncertain.into()),
    }
}

/// Don't Ask Again: recorded in the Mac's bundle, so no later launch asks.
pub fn decline_offer(id: &str) -> Result<ScheduleReceipt, String> {
    let _lease = crate::vm::lock_storage(id)?;
    let vm_dir = crate::vm::vm_dir_for(id);
    if let Some(existing) = load_receipt(&vm_dir)? {
        return Ok(existing);
    }
    let receipt = ScheduleReceipt {
        schema: SCHEMA, state: STATE_DECLINED.into(), origin: ORIGIN_OFFER.into(),
        updated_at: crate::vm::now_timestamp(), ..Default::default()
    };
    save_receipt(&vm_dir, &receipt)?;
    Ok(receipt)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Leave a suspended session in the Mac's folder; the returned folder is what makes it one.
    fn suspend(vm_dir: &Path) -> PathBuf {
        let root = crate::snapshots::snapshots_root(vm_dir);
        let session = root.join("snap-1-suspended");
        std::fs::create_dir_all(&session).unwrap();
        crate::snapshots::set_snapshot_label(&root, "snap-1-suspended", crate::snapshots::SUSPENDED_SNAPSHOT_NAME)
            .unwrap();
        session
    }

    fn journey_profile() -> crate::vm::VmProfile {
        let mut p: crate::vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": "m", "name": "M", "rom_path": "", "ram_mb": 512, "disk_paths": ["/x/M.dsk"],
            "cd_path": "", "screen": "win/800/600", "machine_target": "newworld",
        })).unwrap();
        p.storage_topology = Some(crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.into());
        p.newworld_boot_role = Some(crate::vm::NEWWORLD_BOOT_INSTALLED.into());
        p.installer_media = Some("/media/922.iso".into());
        p
    }

    fn pending() -> ScheduleReceipt {
        pending_journey_receipt("t0")
    }

    const G1: &str = "0000c000004007ea000b00060012002900180006";
    const G1_OFF: &str = "0000c000000007ea000b00060012002900180006";

    fn edited_json(before: &str, after: &str) -> String {
        format!(r#"{{"ok": true, "receipt": {{"before": "{before}", "after": "{after}", "before_schedule": "weekly Sun from 18:41", "after_schedule": "weekly none from 18:41", "after_sha256": "abcd", "changed": true}}}}"#)
    }

    #[test]
    fn journey_mac_is_due_only_once_installed() {
        let mut p = journey_profile();
        assert!(journey_step_due(&p, Some(&pending())));
        for role in [crate::vm::NEWWORLD_BOOT_INSTALLER, crate::vm::NEWWORLD_BOOT_TARGET_PENDING] {
            p.newworld_boot_role = Some(role.into());
            assert!(!journey_step_due(&p, Some(&pending())), "{role}");
        }
    }

    #[test]
    fn journey_schedule_edit_refuses_921_and_disagreeing_boot_versions() {
        let mut profile = journey_profile();
        let receipt = pending_journey_receipt("t0");
        profile.os_target = Some("macos921".into());
        assert!(!journey_step_due(&profile, Some(&receipt)));
        profile.os_version = Some("Mac OS 9.2.2".into());
        assert!(!journey_step_due(&profile, Some(&receipt)));
        profile.os_target = Some("macos922".into());
        assert!(journey_step_due(&profile, Some(&receipt)));
        profile.os_version = Some("Mac OS 9.2.1".into());
        assert!(!journey_step_due(&profile, Some(&receipt)));
        assert!(!journey_target_is_922(Some("unknown"), None));
    }

    #[test]
    fn existing_macs_without_a_journey_receipt_are_never_edited_silently() {
        let p = journey_profile();
        assert!(!journey_step_due(&p, None));
        let mut other = pending();
        other.origin = "existing-mac-offer".into();
        assert!(!journey_step_due(&p, Some(&other)));
    }

    #[test]
    fn imported_and_non_native_macs_are_not_due() {
        let mut p = journey_profile();
        p.system_disk_import = Some(crate::vm::SystemDiskImport {
            source_path: "/elsewhere.dsk".into(), source_sha256: "x".into(), logical_bytes: 1,
            allocated_bytes: 1, copy_method: "clone".into(), volume: "M".into(), imported_at: "t".into(),
        });
        assert!(!journey_step_due(&p, Some(&pending())));
        p.system_disk_import = None;
        p.installer_media = None;
        assert!(!journey_step_due(&p, Some(&pending())));
        let mut q = journey_profile();
        q.storage_topology = Some(crate::vm::NEWWORLD_STORAGE_LEGACY_COMBINED_V1.into());
        assert!(!journey_step_due(&q, Some(&pending())));
    }

    #[test]
    fn finished_states_are_not_retried_and_absent_is_bounded() {
        let p = journey_profile();
        for state in [STATE_DISABLED, STATE_ALREADY_OFF, STATE_REFUSED, STATE_GAVE_UP] {
            let mut r = pending();
            r.state = state.into();
            assert!(!journey_step_due(&p, Some(&r)), "{state}");
        }
        let mut r = pending();
        let absent = EditOutcome::Absent { token: "no-prefs-file".into(), reason: String::new() };
        for attempt in 1..=MAX_ABSENT_ATTEMPTS {
            r = next_receipt(&r, &absent, "M.dsk", "t");
            assert_eq!(r.attempts, attempt);
            assert_eq!(journey_step_due(&p, Some(&r)), attempt < MAX_ABSENT_ATTEMPTS);
        }
        assert_eq!(r.state, STATE_GAVE_UP);
    }

    #[test]
    fn an_edit_records_the_original_record_for_exact_restore() {
        let out = parse_tool_output(true, &edited_json(G1, G1_OFF));
        let r = next_receipt(&pending(), &out, "M.dsk", "t1");
        assert_eq!(r.state, STATE_DISABLED);
        assert_eq!(r.before_record.as_deref(), Some(G1));
        assert_eq!(r.after_record.as_deref(), Some(G1_OFF));
        assert_eq!(r.disk.as_deref(), Some("M.dsk"));
        assert_eq!(r.origin, ORIGIN_JOURNEY);
        let again = parse_tool_output(true, &edited_json(G1_OFF, G1_OFF));
        assert_eq!(next_receipt(&r, &again, "M.dsk", "t2").state, STATE_ALREADY_OFF);
    }

    #[test]
    fn anything_but_a_mask_only_receipt_is_a_refusal() {
        // A byte changed outside the mask, a non-zero after-mask, a short record, garbage.
        for bad in [
            edited_json(G1, "0000c001000007ea000b00060012002900180006"),
            edited_json(G1, G1),
            edited_json(G1, "0000c000000107ea000b00060012002900180006"),
            edited_json("00", "00"),
            "not json".to_string(),
            r#"{"ok": true}"#.to_string(),
        ] {
            assert!(matches!(parse_tool_output(true, &bad), EditOutcome::Refused { .. }), "{bad}");
        }
        assert!(matches!(parse_tool_output(false, &edited_json(G1, G1_OFF)), EditOutcome::Refused { .. }));
        let refused = parse_tool_output(false, r#"{"ok": false, "error": "not a readable HFS+ image: x"}"#);
        let r = next_receipt(&pending(), &refused, "M.dsk", "t");
        assert_eq!(r.state, STATE_REFUSED);
        assert!(r.detail.unwrap().contains("HFS+"));
    }

    #[test]
    fn receipt_round_trips_through_the_bundle_file() {
        let dir = std::env::temp_dir().join(format!("ss-su-receipt-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&dir).unwrap();
        assert_eq!(load_receipt(&dir).unwrap(), None);
        let r = next_receipt(&pending(), &parse_tool_output(true, &edited_json(G1, G1_OFF)), "M.dsk", "t");
        save_receipt(&dir, &r).unwrap();
        assert_eq!(load_receipt(&dir).unwrap(), Some(r));
        assert!(!dir.join(format!(".{RECEIPT_FILE}.tmp")).exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn bundled_script_refuses_a_non_hfs_image_without_writing() {
        // The real helper through the same interpreter selection the app uses.
        let dir = std::env::temp_dir().join(format!("ss-su-tool-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let image = dir.join("junk.dsk");
        std::fs::write(&image, vec![0u8; 8192]).unwrap();
        match run_tool("disable", &image) {
            EditOutcome::Refused { detail } => assert!(!detail.is_empty()),
            other => panic!("expected a refusal, got {other:?}"),
        }
        assert_eq!(std::fs::read(&image).unwrap(), vec![0u8; 8192]);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    // Takes, drops and retakes this Mac's close-only TransitionLease and spawns the helper: run
    // its body in a fresh single-threaded process (#2739), so another test's fork cannot hold a
    // copy of the lease descriptor at the wrong moment (tools/check_rust_lease_isolation.py).
    fn after_stop_never_edits_while_the_mac_holds_its_lease_and_records_every_outcome() {
        crate::manifest_store::test_run_isolated_fork_control(
            "software_update::tests::after_stop_never_edits_while_the_mac_holds_its_lease_and_records_every_outcome_isolated_worker",
        );
    }

    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn after_stop_never_edits_while_the_mac_holds_its_lease_and_records_every_outcome_isolated_worker() {
        let root = std::env::temp_dir().join(format!("ss-su-lib-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&root).unwrap();
        crate::vm::test_with_library_root(&root, || {
            let mut p = journey_profile();
            p.id = "su-journey".into();
            let vm_dir = crate::vm::vm_dir_for(&p.id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("M.dsk");
            std::fs::write(&disk, vec![0u8; 8192]).unwrap();
            p.disk_paths = vec![disk.to_string_lossy().into()];
            p.system_disk = Some(disk.to_string_lossy().into());
            crate::vm::save_test_manifest(&[p.clone()]).unwrap();
            save_receipt(&vm_dir, &pending()).unwrap();

            // A running Mac holds its storage lease for its whole run: the step must not run.
            let held = crate::vm::lock_storage(&p.id).unwrap();
            assert!(crate::vm::storage_is_busy(&after_stop(&p.id).unwrap_err()));
            assert_eq!(load_receipt(&vm_dir).unwrap().unwrap().state, STATE_PENDING);
            drop(held);
            // A lease refused for another reason (its file is linked twice) is not a busy Mac.
            let twin = vm_dir.join("twin");
            std::fs::hard_link(vm_dir.join(".storage.lock"), &twin).unwrap();
            assert!(!crate::vm::storage_is_busy(&after_stop(&p.id).unwrap_err()));
            std::fs::remove_file(twin).unwrap();

            // Somebody else has the disk itself. The step waits; it is not recorded as refused.
            let disk_held = ImageLock::acquire(&disk).unwrap().expect("this volume has locks");
            assert!(after_stop(&p.id).unwrap_err().contains("in use"));
            assert_eq!(load_receipt(&vm_dir).unwrap().unwrap().state, STATE_PENDING);
            // Let go at once, even while a program that is just being started has a copy.
            let copy = disk_held.0.try_clone().unwrap();
            drop(disk_held);
            assert!(ImageLock::acquire(&disk).unwrap().is_some());
            drop(copy);

            // Suspended is not stopped: Resume would undo the edit, so it waits for a real stop.
            let session = suspend(&vm_dir);
            assert_eq!(after_stop(&p.id).unwrap(), None);
            assert_eq!(load_receipt(&vm_dir).unwrap().unwrap().state, STATE_PENDING);
            std::fs::remove_dir_all(session).unwrap();

            // Stopped: the step runs; this disk is not HFS+, so it is refused and recorded.
            let r = after_stop(&p.id).unwrap().expect("due at this stop");
            assert_eq!(r.state, STATE_REFUSED);
            assert_eq!(load_receipt(&vm_dir).unwrap(), Some(r));
            assert_eq!(std::fs::read(&disk).unwrap(), vec![0u8; 8192]);
            // A refusal is final for the silent step: no retry at later stops.
            assert_eq!(after_stop(&p.id).unwrap(), None);
        });
        let _ = std::fs::remove_dir_all(&root);
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn a_mac_without_a_journey_receipt_is_untouched_at_stop() {
        let root = std::env::temp_dir().join(format!("ss-su-lib2-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&root).unwrap();
        crate::vm::test_with_library_root(&root, || {
            let mut p = journey_profile();
            p.id = "su-existing".into();
            let vm_dir = crate::vm::vm_dir_for(&p.id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            crate::vm::save_test_manifest(&[p.clone()]).unwrap();
            assert_eq!(after_stop(&p.id).unwrap(), None);
            assert!(!receipt_path(&vm_dir).exists());
        });
        let _ = std::fs::remove_dir_all(&root);
    }

    fn existing_profile() -> crate::vm::VmProfile {
        let mut p = journey_profile();
        p.os_version = Some("Mac OS 9.2.2".into());
        p
    }

    #[test]
    fn offer_needs_no_receipt_an_installed_922_mac() {
        let p = existing_profile();
        assert!(offer_candidate(&p, None));
        let mut declined = pending();
        declined.origin = ORIGIN_OFFER.into();
        declined.state = STATE_DECLINED.into();
        assert!(!offer_candidate(&p, Some(&declined)), "Don't Ask Again must stick");
        assert!(!offer_candidate(&p, Some(&pending())), "journey Macs are handled at a stop");
        let mut old = existing_profile();
        old.os_version = Some("Mac OS 9.2.1".into());
        assert!(!offer_candidate(&old, None));
        let mut eight = existing_profile();
        eight.os_version = Some("Mac OS 8.6.0".into());
        eight.machine_target = "oldworld".into();
        assert!(!offer_candidate(&eight, None));
        let mut installing = existing_profile();
        installing.newworld_boot_role = Some(crate::vm::NEWWORLD_BOOT_INSTALLER.into());
        assert!(!offer_candidate(&installing, None));
    }

    #[test]
    fn read_output_offers_only_an_enabled_schedule() {
        let on = r#"{"ok": true, "schedule": {"on": true, "days": ["Tue"], "from": "19:15", "mask": 2}}"#;
        assert_eq!(parse_read_output(true, on), Some((vec!["Tue".to_string()], "19:15".to_string())));
        let off = r#"{"ok": true, "schedule": {"on": false, "days": [], "from": "19:15", "mask": 0}}"#;
        assert_eq!(parse_read_output(true, off), None);
        assert_eq!(parse_read_output(true, r#"{"ok": true, "absent": "no-prefs-file"}"#), None);
        assert_eq!(parse_read_output(false, r#"{"ok": false, "error": "x"}"#), None);
        assert_eq!(parse_read_output(true, "garbage"), None);
    }

    #[test]
    // Takes, drops and retakes this Mac's close-only TransitionLease and spawns the helper: run
    // its body in a fresh single-threaded process (#2739), so another test's fork cannot hold a
    // copy of the lease descriptor at the wrong moment (tools/check_rust_lease_isolation.py).
    fn offer_answers_are_recorded_under_the_lease() {
        crate::manifest_store::test_run_isolated_fork_control(
            "software_update::tests::offer_answers_are_recorded_under_the_lease_isolated_worker",
        );
    }

    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn offer_answers_are_recorded_under_the_lease_isolated_worker() {
        let root = std::env::temp_dir().join(format!("ss-su-offer-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&root).unwrap();
        crate::vm::test_with_library_root(&root, || {
            let mut p = existing_profile();
            p.id = "su-existing-offer".into();
            let vm_dir = crate::vm::vm_dir_for(&p.id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("M.dsk");
            std::fs::write(&disk, vec![0u8; 8192]).unwrap();
            p.disk_paths = vec![disk.to_string_lossy().into()];
            p.system_disk = Some(disk.to_string_lossy().into());
            crate::vm::save_test_manifest(&[p.clone()]).unwrap();

            // A running Mac is refused before anything is read or written.
            assert!(apply_offer(&p.id, true).is_err());
            assert!(!receipt_path(&vm_dir).exists());
            // Its lease held (as a run holds it): no offer is even computed.
            let held = crate::vm::lock_storage(&p.id).unwrap();
            assert_eq!(offer_for(&p.id), None);
            assert!(decline_offer(&p.id).is_err());
            drop(held);
            // Not a readable HFS+ disk: no offer (the reader refuses), and nothing is written.
            assert_eq!(offer_for(&p.id), None);
            assert!(!receipt_path(&vm_dir).exists());
            // Turn Off on an unreadable disk: refused, recorded, disk untouched, never asked again.
            assert!(apply_offer(&p.id, false).is_err());
            let r = load_receipt(&vm_dir).unwrap().unwrap();
            assert_eq!((r.state.as_str(), r.origin.as_str()), (STATE_REFUSED, ORIGIN_OFFER));
            assert_eq!(std::fs::read(&disk).unwrap(), vec![0u8; 8192]);
            assert!(!offer_candidate(&p, Some(&r)));
            // Don't Ask Again on a fresh Mac records `declined`.
            std::fs::remove_file(receipt_path(&vm_dir)).unwrap();
            let d = decline_offer(&p.id).unwrap();
            assert_eq!(d.state, STATE_DECLINED);
            assert!(!offer_candidate(&p, load_receipt(&vm_dir).unwrap().as_ref()));
            // The journey step never acts on an offer receipt.
            assert!(!journey_step_due(&p, Some(&d)));
            let lease = crate::vm::lock_storage(&p.id).unwrap();
            recover_before_start(&p.id, &lease).unwrap();
            let legacy = ScheduleReceipt { schema: 1, ..d };
            save_receipt(&vm_dir, &legacy).unwrap();
            recover_before_start(&p.id, &lease).unwrap();
            drop(lease);

            // Start over on the private synthetic image and exercise the real
            // Turn Off command, not a direct call to the shared transaction.
            std::fs::remove_file(receipt_path(&vm_dir)).unwrap();
            super::recovery_tests::image(&disk);
            let before = std::fs::read(&disk).unwrap();
            let nobody = std::collections::HashSet::new();
            assert_eq!(offers(&nobody, &nobody).len(), 1);
            let session = suspend(&vm_dir);
            assert!(offers(&nobody, &nobody).is_empty());
            assert!(apply_offer(&p.id, false).unwrap_err().contains("suspended"));
            assert_eq!(std::fs::read(&disk).unwrap(), before);
            std::fs::remove_dir_all(session).unwrap();
            // Nor while macOS or another program has the disk. The offer can be accepted later.
            let disk_held = ImageLock::acquire(&disk).unwrap();
            assert!(apply_offer(&p.id, false).unwrap_err().contains("in use"));
            assert_eq!(std::fs::read(&disk).unwrap(), before);
            assert!(!receipt_path(&vm_dir).exists());
            drop(disk_held);
            let edited = apply_offer(&p.id, false).unwrap();
            assert_eq!((edited.state.as_str(), edited.origin.as_str()), (STATE_DISABLED, ORIGIN_OFFER));
            assert_eq!(edited.operation_vm.as_deref(), Some(p.id.as_str()));
            assert_eq!(edited.before_record.as_deref(), Some(G1));
            assert_eq!(load_receipt(&vm_dir).unwrap(), Some(edited.clone()));
            let after = std::fs::read(&disk).unwrap();
            assert_eq!(before.iter().zip(&after).filter(|(a, b)| a != b).count(), 1);
            assert!(apply_offer(&p.id, false).is_err());
            let lease = crate::vm::lock_storage(&p.id).unwrap();
            recover_before_start(&p.id, &lease).unwrap();
            assert_eq!(load_receipt(&vm_dir).unwrap(), Some(edited));
        });
        let _ = std::fs::remove_dir_all(&root);
        crate::manifest_store::test_fork_control_complete();
    }
}

#[cfg(test)]
#[path = "software_update_recovery_tests.rs"]
mod recovery_tests;
