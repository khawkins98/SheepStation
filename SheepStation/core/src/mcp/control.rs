//! Single-writer input control lease and user-input-wins priority latch (#160 D1 §6-7).

use serde::{Deserialize, Serialize};
use std::collections::{BTreeSet, HashMap};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant};

pub const DEFAULT_USER_PAUSE_QUIET_WINDOW: Duration = Duration::from_secs(5);

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct McpControlStatus {
    pub vm_id: String,
    /// A client holds the lease. False with `manually_paused` set when the user's pause has
    /// outlived the client; the client fields are then empty.
    pub active: bool,
    pub client_id: String,
    pub client_name: String,
    pub paused_by_user: bool,
    pub manually_paused: bool,
    pub paused_reason: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ControlConflict {
    Busy { holder_client_name: String },
    PausedByUser { reason: String },
}

/// Where a held button can come up without doing anything, such as an open menu's title.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ReleasePoint {
    pub canvas: (i32, i32),
    pub guest: (i32, i32),
    /// The point means nothing once either of these changes.
    pub canvas_size: (i32, i32),
    pub peer_pid: u32,
}

#[derive(Debug, Default, Clone)]
pub struct PressedInputState {
    pub buttons: BTreeSet<i32>,
    pub keys: BTreeSet<i32>,
    pub release_at: Option<ReleasePoint>,
}

impl PressedInputState {
    fn remove_button(&mut self, button: i32) -> bool {
        let removed = self.buttons.remove(&button);
        if self.buttons.is_empty() {
            self.release_at = None;
        }
        removed
    }
}

struct LeaseEntry {
    lease_epoch: u64,
    client_id: String,
    client_name: String,
    pressed: PressedInputState,
    in_flight_keys: HashMap<u64, i32>,
    in_flight_buttons: HashMap<u64, i32>,
}

const USER_INPUT_PAUSE_REASON: &str = "User is interacting with the Mac; automation paused";
const MANUAL_PAUSE_REASON: &str = "Automation paused by user";
const STOP_PAUSE_REASON: &str = "Automation stopped by user; click Resume in SheepStation to allow it";

/// The user's claim on one Mac. Kept apart from the lease because a client can drop its lease
/// at will by reconnecting, and that must never undo what the user did.
#[derive(Default)]
struct UserPause {
    /// Set by Pause or Stop Control. Outlasts the quiet window: only `resume` or the end of
    /// the Mac's run clears it.
    manual: bool,
    last_user_input_at: Option<Instant>,
    reason: String,
}

#[derive(Default)]
struct LeaseState {
    next_epoch: u64,
    next_token: u64,
    leases: HashMap<String, LeaseEntry>,
    /// An entry means paused. An expired input pause stays until the next `acquire_for_tool`,
    /// so a tool already running when the user stepped in cannot carry on by outwaiting it.
    pauses: HashMap<String, UserPause>,
    /// Macs whose physical input is being reported to `on_user_input`, by observer token.
    observers: HashMap<String, u64>,
    /// Gestures the engine may still be running, counted per Mac.
    active_gestures: HashMap<String, usize>,
    interrupted_tokens: BTreeSet<u64>,
}

impl LeaseState {
    fn pause_manually(&mut self, vm_id: &str, reason: &str) -> bool {
        let pause = self.pauses.entry(vm_id.to_string()).or_default();
        let changed = !pause.manual;
        pause.manual = true;
        pause.reason = reason.to_string();
        changed
    }

    fn status(&self, vm_id: &str) -> Option<McpControlStatus> {
        let lease = self.leases.get(vm_id);
        let pause = self.pauses.get(vm_id);
        // Without a client only a manual pause is worth showing. Input pauses happen on every
        // Mac anyone types in, automated or not, and lapse by themselves.
        if lease.is_none() && !pause.is_some_and(|p| p.manual) {
            return None;
        }
        Some(McpControlStatus {
            vm_id: vm_id.to_string(),
            active: lease.is_some(),
            client_id: lease.map(|e| e.client_id.clone()).unwrap_or_default(),
            client_name: lease.map(|e| e.client_name.clone()).unwrap_or_default(),
            paused_by_user: pause.is_some(),
            manually_paused: pause.is_some_and(|p| p.manual),
            paused_reason: pause.map(|p| p.reason.clone()),
        })
    }
}

fn drain_entry_pressed(
    entry: &mut LeaseEntry,
    interrupted: &mut BTreeSet<u64>,
) -> PressedInputState {
    let mut pressed = std::mem::take(&mut entry.pressed);
    for (token, keycode) in entry.in_flight_keys.drain() {
        pressed.keys.remove(&keycode);
        interrupted.insert(token);
    }
    for (token, button) in entry.in_flight_buttons.drain() {
        pressed.buttons.remove(&button);
        interrupted.insert(token);
    }
    pressed
}

pub struct ControlCoordinator {
    state: Mutex<LeaseState>,
    quiet_window: Duration,
    on_change: Mutex<Option<Box<dyn Fn() + Send + Sync>>>,
    /// Mac id to the number of clean-ups still talking to its engine.
    cleanups: Mutex<HashMap<String, usize>>,
    cleanup_done: Condvar,
}

/// Held while input taken from a client is being released in the engine. Ends on drop, so a
/// panic or a thread that cannot start does not leave the Mac busy for good.
pub struct PendingCleanup {
    control: Arc<ControlCoordinator>,
    vm_id: String,
}

impl PendingCleanup {
    pub fn vm_id(&self) -> &str {
        &self.vm_id
    }
}

impl Drop for PendingCleanup {
    fn drop(&mut self) {
        let mut cleanups = self.control.lock_cleanups();
        if let Some(count) = cleanups.get_mut(&self.vm_id) {
            *count -= 1;
            if *count == 0 {
                cleanups.remove(&self.vm_id);
            }
        }
        self.control.cleanup_done.notify_all();
    }
}

pub struct ActiveGesture<'a> {
    control: &'a ControlCoordinator,
    vm_id: String,
}

impl Drop for ActiveGesture<'_> {
    fn drop(&mut self) {
        let mut st = self
            .control
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        if let Some(count) = st.active_gestures.get_mut(&self.vm_id) {
            *count -= 1;
            if *count == 0 {
                st.active_gestures.remove(&self.vm_id);
            }
        }
    }
}

impl Default for ControlCoordinator {
    fn default() -> Self {
        Self::new(DEFAULT_USER_PAUSE_QUIET_WINDOW)
    }
}

impl ControlCoordinator {
    pub fn new(quiet_window: Duration) -> Self {
        Self {
            state: Mutex::new(LeaseState::default()),
            quiet_window,
            on_change: Mutex::new(None),
            cleanups: Mutex::new(HashMap::new()),
            cleanup_done: Condvar::new(),
        }
    }

    fn lock_cleanups(&self) -> MutexGuard<'_, HashMap<String, usize>> {
        self.cleanups.lock().unwrap_or_else(|poison| poison.into_inner())
    }

    /// Begin before taking control away, so that whoever gets it next sees the clean-up.
    pub fn begin_cleanup(self: &Arc<Self>, vm_id: &str) -> PendingCleanup {
        *self.lock_cleanups().entry(vm_id.to_string()).or_default() += 1;
        PendingCleanup { control: Arc::clone(self), vm_id: vm_id.to_string() }
    }

    /// Whether every clean-up for `vm_id` finished within `timeout`.
    pub fn wait_for_cleanup(&self, vm_id: &str, timeout: Duration) -> bool {
        let (_guard, result) = self
            .cleanup_done
            .wait_timeout_while(self.lock_cleanups(), timeout, |c| c.contains_key(vm_id))
            .unwrap_or_else(|poison| poison.into_inner());
        !result.timed_out()
    }

    pub fn set_on_change(&self, cb: impl Fn() + Send + Sync + 'static) {
        if let Ok(mut guard) = self.on_change.lock() {
            *guard = Some(Box::new(cb));
        }
    }

    pub(crate) fn notify_change(&self) {
        if let Ok(guard) = self.on_change.lock() {
            if let Some(cb) = guard.as_ref() {
                cb();
            }
        }
    }

    /// Acquire or re-validate the single-writer control lease for `vm_id`.
    ///
    /// Called before any `control_input`, `agent_verbs`, or `share_screen` tool runs.
    /// `enforce_user_pause` pauses `control_input` and `agent_verbs` when the user is
    /// interacting with the Mac (`#160` D1 §7). A manual pause refuses every caller.
    pub fn acquire_for_tool(
        &self,
        vm_id: &str,
        client_id: &str,
        client_name: &str,
        enforce_user_pause: bool,
    ) -> Result<(), ControlConflict> {
        let mut changed = false;
        let res = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let now = Instant::now();
            if let Some(entry) = st.leases.get(vm_id) {
                if entry.client_id != client_id {
                    return Err(ControlConflict::Busy {
                        holder_client_name: entry.client_name.clone(),
                    });
                }
            }
            if let Some(pause) = st.pauses.get(vm_id) {
                let quiet_elapsed = pause
                    .last_user_input_at
                    .is_some_and(|ts| now.duration_since(ts) >= self.quiet_window);
                if !pause.manual && quiet_elapsed {
                    st.pauses.remove(vm_id);
                    changed = true;
                } else if enforce_user_pause || pause.manual {
                    return Err(ControlConflict::PausedByUser {
                        reason: pause.reason.clone(),
                    });
                }
            }
            if st.leases.contains_key(vm_id) {
                Ok(())
            } else {
                st.next_epoch += 1;
                let lease_epoch = st.next_epoch;
                st.leases.insert(
                    vm_id.to_string(),
                    LeaseEntry {
                        lease_epoch,
                        client_id: client_id.to_string(),
                        client_name: client_name.to_string(),
                        pressed: PressedInputState::default(),
                        in_flight_keys: HashMap::new(),
                        in_flight_buttons: HashMap::new(),
                    },
                );
                changed = true;
                Ok(())
            }
        };
        if changed {
            self.notify_change();
        }
        res
    }

    pub fn lease_epoch(&self, vm_id: &str, client_id: &str) -> Option<u64> {
        let st = self.state.lock().ok()?;
        st.leases
            .get(vm_id)
            .filter(|e| e.client_id == client_id && !st.pauses.contains_key(vm_id))
            .map(|e| e.lease_epoch)
    }

    pub fn is_paused_by_user(&self, vm_id: &str) -> bool {
        self.pause_reason(vm_id).is_some()
    }

    /// Why automation is paused, or `None` when it is not.
    pub fn pause_reason(&self, vm_id: &str) -> Option<String> {
        // Fail closed: this answer gates agent input, and a poisoned lock means the pause
        // table can no longer be read. Reporting "not paused" would let an agent keep
        // driving a Mac the user had taken back.
        let Ok(st) = self.state.lock() else {
            return Some(USER_INPUT_PAUSE_REASON.to_string());
        };
        st.pauses.get(vm_id).map(|p| p.reason.clone())
    }

    /// Record that physical input on this Mac now reaches `on_user_input`. The token lets a
    /// finished run's observer sign off without cancelling its successor.
    pub fn begin_observing(&self, vm_id: &str) -> u64 {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        st.next_token += 1;
        let token = st.next_token;
        st.observers.insert(vm_id.to_string(), token);
        token
    }

    pub fn end_observing(&self, vm_id: &str, token: u64) {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        if st.observers.get(vm_id) == Some(&token) {
            st.observers.remove(vm_id);
        }
    }

    pub fn is_observed(&self, vm_id: &str) -> bool {
        self.state
            .lock()
            .is_ok_and(|st| st.observers.contains_key(vm_id))
    }

    /// Mark a gesture as running until the returned guard drops, however its worker ends.
    pub fn begin_gesture(&self, vm_id: &str) -> ActiveGesture<'_> {
        *self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner())
            .active_gestures
            .entry(vm_id.to_string())
            .or_default() += 1;
        ActiveGesture { control: self, vm_id: vm_id.to_string() }
    }

    /// Whether input may be in progress on this Mac: a client holds the lease, or a gesture is
    /// still finishing after losing it.
    pub fn may_have_input_in_progress(&self, vm_id: &str) -> bool {
        let st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        st.leases.contains_key(vm_id) || st.active_gestures.contains_key(vm_id)
    }

    /// The reason for a Pause or Stop Control still in force. Unlike the automatic pause, these
    /// also hold back screen sharing and lifecycle tools.
    pub fn manual_pause_reason(&self, vm_id: &str) -> Option<String> {
        // Fail closed, as in `pause_reason`.
        let Ok(st) = self.state.lock() else {
            return Some(MANUAL_PAUSE_REASON.to_string());
        };
        st.pauses.get(vm_id).filter(|p| p.manual).map(|p| p.reason.clone())
    }

    pub fn record_button_state(&self, vm_id: &str, client_id: &str, button: i32, down: bool) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st.leases.get_mut(vm_id).filter(|e| e.client_id == client_id) {
                if down {
                    entry.pressed.buttons.insert(button);
                } else {
                    entry.pressed.remove_button(button);
                }
            }
        }
    }

    pub fn record_key_state(&self, vm_id: &str, client_id: &str, keycode: i32, down: bool) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st.leases.get_mut(vm_id).filter(|e| e.client_id == client_id) {
                if down {
                    entry.pressed.keys.insert(keycode);
                } else {
                    entry.pressed.keys.remove(&keycode);
                }
            }
        }
    }

    /// Reserve an in-flight key-down only if `(vm_id, client_id, epoch)` is still active.
    pub fn begin_key_down(&self, vm_id: &str, client_id: &str, epoch: u64, keycode: i32) -> Option<u64> {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        let entry = st.leases.get(vm_id)?;
        if entry.client_id != client_id
            || entry.lease_epoch != epoch
            || st.pauses.contains_key(vm_id)
        {
            return None;
        }
        st.next_token += 1;
        let token = st.next_token;
        let entry = st.leases.get_mut(vm_id)?;
        entry.pressed.keys.insert(keycode);
        entry.in_flight_keys.insert(token, keycode);
        Some(token)
    }

    /// Finalize an in-flight key-down. Returns `true` when the lease was interrupted
    /// mid-call and the caller must send a single compensating key-up (without stomping
    /// a newer lease that holds the same key).
    pub fn finish_key_down(
        &self,
        vm_id: &str,
        client_id: &str,
        epoch: u64,
        token: u64,
        keycode: i32,
        succeeded: bool,
    ) -> bool {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        let was_interrupted = st.interrupted_tokens.remove(&token);
        if let Some(entry) = st
            .leases
            .get_mut(vm_id)
            .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
        {
            entry.in_flight_keys.remove(&token);
            if !succeeded {
                entry.pressed.keys.remove(&keycode);
                return false;
            }
        }
        if succeeded && was_interrupted {
            return st
                .leases
                .get(vm_id)
                .is_none_or(|e| !e.pressed.keys.contains(&keycode));
        }
        false
    }

    pub fn release_key_for_epoch(&self, vm_id: &str, client_id: &str, epoch: u64, keycode: i32) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st
                .leases
                .get_mut(vm_id)
                .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
            {
                entry.pressed.keys.remove(&keycode);
            }
        }
    }

    pub fn claim_drop_release_key(&self, vm_id: &str, client_id: &str, epoch: u64, keycode: i32) -> bool {
        let Ok(mut st) = self.state.lock() else {
            return false;
        };
        st.leases
            .get_mut(vm_id)
            .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
            .is_some_and(|e| e.pressed.keys.remove(&keycode))
    }

    /// Reserve an in-flight button-down only if `(vm_id, client_id, epoch)` is still active.
    pub fn begin_button_down(&self, vm_id: &str, client_id: &str, epoch: u64, button: i32) -> Option<u64> {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        let entry = st.leases.get(vm_id)?;
        if entry.client_id != client_id
            || entry.lease_epoch != epoch
            || st.pauses.contains_key(vm_id)
        {
            return None;
        }
        st.next_token += 1;
        let token = st.next_token;
        let entry = st.leases.get_mut(vm_id)?;
        entry.pressed.buttons.insert(button);
        entry.in_flight_buttons.insert(token, button);
        Some(token)
    }

    /// Finalize an in-flight button-down. Returns `true` when the lease was interrupted
    /// mid-call and the caller must send a single compensating button-up (without stomping
    /// a newer lease that holds the same button).
    pub fn finish_button_down(
        &self,
        vm_id: &str,
        client_id: &str,
        epoch: u64,
        token: u64,
        button: i32,
        succeeded: bool,
    ) -> bool {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        let was_interrupted = st.interrupted_tokens.remove(&token);
        if let Some(entry) = st
            .leases
            .get_mut(vm_id)
            .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
        {
            entry.in_flight_buttons.remove(&token);
            if !succeeded {
                entry.pressed.remove_button(button);
                return false;
            }
        }
        if succeeded && was_interrupted {
            return st
                .leases
                .get(vm_id)
                .is_none_or(|e| !e.pressed.buttons.contains(&button));
        }
        false
    }

    /// Say where the button this client holds must come up if anything cuts the gesture short.
    pub fn set_release_point(&self, vm_id: &str, client_id: &str, epoch: u64, point: ReleasePoint) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st.leases.get_mut(vm_id).filter(|e| {
                e.client_id == client_id && e.lease_epoch == epoch && !e.pressed.buttons.is_empty()
            }) {
                entry.pressed.release_at = Some(point);
            }
        }
    }

    pub fn release_button_for_epoch(&self, vm_id: &str, client_id: &str, epoch: u64, button: i32) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st
                .leases
                .get_mut(vm_id)
                .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
            {
                entry.pressed.remove_button(button);
            }
        }
    }

    pub fn claim_drop_release_button(
        &self,
        vm_id: &str,
        client_id: &str,
        epoch: u64,
        button: i32,
    ) -> bool {
        let Ok(mut st) = self.state.lock() else {
            return false;
        };
        st.leases
            .get_mut(vm_id)
            .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
            .is_some_and(|e| e.pressed.remove_button(button))
    }

    pub fn take_pressed_inputs(&self, vm_id: &str) -> PressedInputState {
        let Ok(mut st) = self.state.lock() else {
            return PressedInputState::default();
        };
        let LeaseState {
            leases,
            interrupted_tokens,
            ..
        } = &mut *st;
        leases
            .get_mut(vm_id)
            .map(|entry| drain_entry_pressed(entry, interrupted_tokens))
            .unwrap_or_default()
    }

    fn drain_vm(st: &mut LeaseState, vm_id: &str) -> PressedInputState {
        st.leases
            .get_mut(vm_id)
            .map(|entry| drain_entry_pressed(entry, &mut st.interrupted_tokens))
            .unwrap_or_default()
    }

    /// Physical user input pauses MCP control of the Mac immediately, whether or not a client
    /// is connected, and returns pressed buttons/keys that must be released cleanly
    /// (`#160` D1 §7).
    pub fn on_user_input(&self, vm_id: &str, reason: Option<&str>) -> PressedInputState {
        let (changed, pressed) = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let changed = !st.pauses.contains_key(vm_id) && st.leases.contains_key(vm_id);
            let pause = st.pauses.entry(vm_id.to_string()).or_default();
            pause.last_user_input_at = Some(Instant::now());
            if !pause.manual {
                pause.reason = reason.unwrap_or(USER_INPUT_PAUSE_REASON).to_string();
            }
            (changed, Self::drain_vm(&mut st, vm_id))
        };
        if changed {
            self.notify_change();
        }
        pressed
    }

    pub fn manual_pause(&self, vm_id: &str) -> PressedInputState {
        let (changed, pressed) = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let changed = st.pause_manually(vm_id, MANUAL_PAUSE_REASON);
            (changed, Self::drain_vm(&mut st, vm_id))
        };
        if changed {
            self.notify_change();
        }
        pressed
    }

    /// The user's explicit Resume. Also called when the Mac's run ends, because a pause
    /// belongs to the run it was made in.
    pub fn resume(&self, vm_id: &str) -> bool {
        let changed = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner())
            .pauses
            .remove(vm_id)
            .is_some();
        if changed {
            self.notify_change();
        }
        changed
    }

    /// Take the lease away. Any user pause stays in force.
    pub fn stop_vm_control(&self, vm_id: &str) -> (bool, PressedInputState) {
        self.remove_lease(vm_id, None, false)
    }

    /// The user's Stop Control: take the lease away and leave the Mac paused in one step, so
    /// a client that still has its grant cannot slip back in by reconnecting.
    pub fn stop_and_pause(&self, vm_id: &str) -> (bool, PressedInputState) {
        self.remove_lease(vm_id, None, true)
    }

    /// Take the lease away only if `client_id` holds it, paused or not.
    pub fn stop_client_control(&self, vm_id: &str, client_id: &str) -> (bool, PressedInputState) {
        self.remove_lease(vm_id, Some(client_id), false)
    }

    fn remove_lease(
        &self,
        vm_id: &str,
        only_client: Option<&str>,
        pause: bool,
    ) -> (bool, PressedInputState) {
        let (removed, changed, pressed) = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            if only_client.is_some_and(|id| st.leases.get(vm_id).is_none_or(|e| e.client_id != id)) {
                return (false, PressedInputState::default());
            }
            let paused = pause && st.pause_manually(vm_id, STOP_PAUSE_REASON);
            let pressed = Self::drain_vm(&mut st, vm_id);
            let removed = st.leases.remove(vm_id).is_some();
            (removed, removed || paused, pressed)
        };
        if changed {
            self.notify_change();
        }
        (removed, pressed)
    }

    pub fn client_holds_control(&self, vm_id: &str, client_id: &str) -> bool {
        self.state
            .lock()
            .map(|st| {
                st.leases
                    .get(vm_id)
                    .is_some_and(|entry| entry.client_id == client_id)
                    && !st.pauses.contains_key(vm_id)
            })
            .unwrap_or(false)
    }

    /// Every affected Mac is reserved for its clean-up in the same step that frees its lease, so
    /// no other client can be sent this one's late key-ups.
    pub(crate) fn release_client_silent(
        self: &Arc<Self>,
        client_id: &str,
    ) -> Vec<(PendingCleanup, PressedInputState)> {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        let LeaseState {
            leases,
            interrupted_tokens,
            ..
        } = &mut *st;
        let mut out = Vec::new();
        let matching: Vec<String> = leases
            .iter()
            .filter(|(_, entry)| entry.client_id == client_id)
            .map(|(vm_id, _)| vm_id.clone())
            .collect();
        for vm_id in matching {
            if let Some(mut entry) = leases.remove(&vm_id) {
                let pending = self.begin_cleanup(&vm_id);
                out.push((pending, drain_entry_pressed(&mut entry, interrupted_tokens)));
            }
        }
        out
    }

    pub fn release_client(
        self: &Arc<Self>,
        client_id: &str,
    ) -> Vec<(PendingCleanup, PressedInputState)> {
        let released = self.release_client_silent(client_id);
        if !released.is_empty() {
            self.notify_change();
        }
        released
    }

    /// Drop every lease. User pauses stay in force.
    pub fn clear_all(&self) {
        let had = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let had = !st.leases.is_empty();
            let LeaseState {
                leases,
                interrupted_tokens,
                ..
            } = &mut *st;
            for entry in leases.values_mut() {
                let _ = drain_entry_pressed(entry, interrupted_tokens);
            }
            leases.clear();
            had
        };
        if had {
            self.notify_change();
        }
    }

    pub fn status_for_vm(&self, vm_id: &str) -> Option<McpControlStatus> {
        let st = self.state.lock().ok()?;
        st.status(vm_id)
    }

    pub fn all_statuses(&self) -> Vec<McpControlStatus> {
        let Ok(st) = self.state.lock() else {
            return Vec::new();
        };
        let vm_ids: BTreeSet<&String> = st.leases.keys().chain(st.pauses.keys()).collect();
        vm_ids.into_iter().filter_map(|vm_id| st.status(vm_id)).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn poisoned_lease_lock_reports_paused() {
        let coord = std::sync::Arc::new(ControlCoordinator::new(Duration::from_millis(40)));
        assert!(!coord.is_paused_by_user("mac1"));
        let poisoner = std::sync::Arc::clone(&coord);
        let _ = std::thread::spawn(move || {
            let _guard = poisoner.state.lock().unwrap();
            panic!("poison the lease lock");
        })
        .join();
        assert!(coord.is_paused_by_user("mac1"));
    }

    #[test]
    fn single_writer_and_user_input_pause_behave_correctly() {
        let coord = ControlCoordinator::new(Duration::from_millis(40));
        coord
            .acquire_for_tool("mac1", "c1", "Claude", true)
            .unwrap();

        // Second client is refused with control-busy.
        let busy = coord
            .acquire_for_tool("mac1", "c2", "Cursor", true)
            .unwrap_err();
        assert_eq!(
            busy,
            ControlConflict::Busy {
                holder_client_name: "Claude".to_string()
            }
        );

        // Track pressed inputs during an active gesture.
        coord.record_button_state("mac1", "c1", 0, true);
        coord.record_key_state("mac1", "c1", 55, true);

        // Physical user input pauses client and yields pressed inputs for release.
        let to_release = coord.on_user_input("mac1", None);
        assert!(to_release.buttons.contains(&0));
        assert!(to_release.keys.contains(&55));

        let paused = coord
            .acquire_for_tool("mac1", "c1", "Claude", true)
            .unwrap_err();
        assert!(matches!(paused, ControlConflict::PausedByUser { .. }));

        // Observe-only (non-control) isn't blocked if enforce_user_pause=false,
        // while control_input resumes after quiet window expires.
        std::thread::sleep(Duration::from_millis(50));
        coord
            .acquire_for_tool("mac1", "c1", "Claude", true)
            .unwrap();
    }

    #[test]
    fn command_period_releases_on_physical_takeover_mid_chord() {
        const MAC_KEY_COMMAND: i32 = 0x37;
        const MAC_KEY_PERIOD: i32 = 0x2f;

        let coord = ControlCoordinator::new(Duration::from_millis(40));
        coord
            .acquire_for_tool("mac1", "c1", "Automation", true)
            .unwrap();
        let epoch = coord.lease_epoch("mac1", "c1").unwrap();

        // Case 1: Physical user takeover occurs while Command (0x37) key-down is in flight.
        let tok = coord
            .begin_key_down("mac1", "c1", epoch, MAC_KEY_COMMAND)
            .expect("Command key-down should be admitted before takeover");
        let drained = coord.on_user_input("mac1", Some("physical user takeover"));
        assert!(coord.is_paused_by_user("mac1"));
        // In-flight Command key-down must NOT emit a premature key-up before the RPC returns;
        // instead its token is marked interrupted so finish_key_down emits the single
        // compensating key-up once the RPC completes.
        assert!(
            !drained.keys.contains(&MAC_KEY_COMMAND),
            "in-flight Command key-down must defer to compensating release in finish_key_down"
        );
        assert!(
            coord.finish_key_down("mac1", "c1", epoch, tok, MAC_KEY_COMMAND, true),
            "interrupted in-flight Command key-down must trigger compensating key-up"
        );
        assert!(
            coord
                .begin_key_down("mac1", "c1", epoch, MAC_KEY_PERIOD)
                .is_none(),
            "Period key-down must be aborted after physical takeover"
        );

        // Case 2: Both Command and Period are already held when takeover fires; both must drain.
        std::thread::sleep(Duration::from_millis(50));
        coord
            .acquire_for_tool("mac1", "c1", "Automation", true)
            .unwrap();
        let epoch2 = coord.lease_epoch("mac1", "c1").unwrap();
        let t_cmd = coord
            .begin_key_down("mac1", "c1", epoch2, MAC_KEY_COMMAND)
            .unwrap();
        assert!(!coord.finish_key_down("mac1", "c1", epoch2, t_cmd, MAC_KEY_COMMAND, true));
        let t_per = coord
            .begin_key_down("mac1", "c1", epoch2, MAC_KEY_PERIOD)
            .unwrap();
        assert!(!coord.finish_key_down("mac1", "c1", epoch2, t_per, MAC_KEY_PERIOD, true));

        let drained2 = coord.on_user_input("mac1", Some("physical takeover during chord"));
        assert!(drained2.keys.contains(&MAC_KEY_COMMAND));
        assert!(drained2.keys.contains(&MAC_KEY_PERIOD));
        assert!(coord.is_paused_by_user("mac1"));
    }

    fn assert_paused(coord: &ControlCoordinator) {
        assert!(matches!(
            coord.acquire_for_tool("mac1", "c1", "Claude", true),
            Err(ControlConflict::PausedByUser { .. })
        ));
        assert!(coord.is_paused_by_user("mac1"));
        assert!(!coord.client_holds_control("mac1", "c1"));
    }

    #[test]
    fn manual_pause_survives_disconnect_and_quiet_window_until_resume() {
        let coord = Arc::new(ControlCoordinator::new(Duration::from_millis(1)));
        coord.acquire_for_tool("mac1", "c1", "Claude", true).unwrap();
        coord.manual_pause("mac1");
        coord.release_client("c1");
        std::thread::sleep(Duration::from_millis(5));
        assert_paused(&coord);

        // The user can still see the pause, and lift it, with no client attached.
        let status = coord.status_for_vm("mac1").expect("pause stays visible");
        assert!(!status.active && status.manually_paused && status.paused_by_user);
        assert_eq!(coord.all_statuses(), vec![status]);
        assert!(coord.resume("mac1"));
        assert!(coord.status_for_vm("mac1").is_none());
        coord.acquire_for_tool("mac1", "c1", "Claude", true).unwrap();
    }

    #[test]
    fn manual_pause_without_a_lease_blocks_the_next_client() {
        let coord = ControlCoordinator::new(Duration::from_millis(1));
        coord.manual_pause("mac1");
        // Physical input during a manual pause must not turn it into one that times out.
        coord.on_user_input("mac1", None);
        std::thread::sleep(Duration::from_millis(5));
        assert_paused(&coord);
        // Screen sharing is held back too, and gets no lease.
        assert!(coord.acquire_for_tool("mac1", "c1", "Claude", false).is_err());
        assert!(!coord.status_for_vm("mac1").unwrap().active);
        coord.acquire_for_tool("mac2", "c1", "Claude", true).unwrap();
    }

    #[test]
    fn user_input_without_a_lease_pauses_for_the_quiet_window() {
        // One window that cannot run out during the test, and one that always does.
        let coord = Arc::new(ControlCoordinator::new(Duration::from_secs(3600)));
        coord.on_user_input("mac1", None);
        assert_paused(&coord);
        // Ordinary use of a Mac nobody automates must not raise a banner.
        assert!(coord.status_for_vm("mac1").is_none());
        assert!(coord.all_statuses().is_empty());
        coord.resume("mac1");
        coord.acquire_for_tool("mac1", "c1", "Claude", true).unwrap();
        coord.on_user_input("mac1", None);
        coord.release_client("c1");
        assert_paused(&coord);

        let coord = ControlCoordinator::new(Duration::from_millis(1));
        coord.on_user_input("mac1", None);
        std::thread::sleep(Duration::from_millis(5));
        coord.acquire_for_tool("mac1", "c1", "Claude", true).unwrap();
        assert!(!coord.is_paused_by_user("mac1"));
    }

    #[test]
    fn cleanup_ends_even_if_its_thread_panics() {
        let coord = Arc::new(ControlCoordinator::default());
        coord.acquire_for_tool("mac1", "c1", "Claude", true).unwrap();
        let released = coord.release_client("c1");
        assert!(!coord.wait_for_cleanup("mac1", Duration::ZERO));
        let worker = std::thread::spawn(move || {
            let _released = released;
            panic!("expected by this test");
        });
        assert!(worker.join().is_err());
        assert!(coord.wait_for_cleanup("mac1", Duration::ZERO));
    }

    #[test]
    fn old_observer_cannot_end_its_successor() {
        let coord = ControlCoordinator::default();
        assert!(!coord.is_observed("mac1"));
        let old = coord.begin_observing("mac1");
        let new = coord.begin_observing("mac1");
        coord.end_observing("mac1", old);
        assert!(coord.is_observed("mac1"));
        coord.end_observing("mac1", new);
        assert!(!coord.is_observed("mac1"));
    }
}
