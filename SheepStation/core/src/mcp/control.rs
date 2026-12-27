//! Single-writer input control lease and user-input-wins priority latch (#160 D1 §6-7).

use serde::{Deserialize, Serialize};
use std::collections::{BTreeSet, HashMap};
use std::sync::Mutex;
use std::time::{Duration, Instant};

pub const DEFAULT_USER_PAUSE_QUIET_WINDOW: Duration = Duration::from_secs(5);

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct McpControlStatus {
    pub vm_id: String,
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

#[derive(Debug, Default, Clone)]
pub struct PressedInputState {
    pub buttons: BTreeSet<i32>,
    pub keys: BTreeSet<i32>,
}

struct LeaseEntry {
    lease_epoch: u64,
    client_id: String,
    client_name: String,
    paused_by_user: bool,
    manually_paused: bool,
    paused_reason: Option<String>,
    last_user_input_at: Option<Instant>,
    pressed: PressedInputState,
    in_flight_keys: HashMap<u64, i32>,
    in_flight_buttons: HashMap<u64, i32>,
}

#[derive(Default)]
struct LeaseState {
    next_epoch: u64,
    next_token: u64,
    leases: HashMap<String, LeaseEntry>,
    interrupted_tokens: BTreeSet<u64>,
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
        }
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
    /// interacting with the Mac (`#160` D1 §7).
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
            if let Some(entry) = st.leases.get_mut(vm_id) {
                if entry.client_id != client_id {
                    return Err(ControlConflict::Busy {
                        holder_client_name: entry.client_name.clone(),
                    });
                }
                if entry.paused_by_user {
                    let quiet_elapsed = entry
                        .last_user_input_at
                        .is_some_and(|ts| now.duration_since(ts) >= self.quiet_window);
                    if !entry.manually_paused && quiet_elapsed {
                        entry.paused_by_user = false;
                        entry.paused_reason = None;
                        changed = true;
                    } else if enforce_user_pause {
                        return Err(ControlConflict::PausedByUser {
                            reason: entry.paused_reason.clone().unwrap_or_else(|| {
                                "User is interacting with the Mac; automation paused".to_string()
                            }),
                        });
                    }
                }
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
                        paused_by_user: false,
                        manually_paused: false,
                        paused_reason: None,
                        last_user_input_at: None,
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
            .filter(|e| e.client_id == client_id && !e.paused_by_user)
            .map(|e| e.lease_epoch)
    }

    pub fn is_paused_by_user(&self, vm_id: &str) -> bool {
        // Fail closed: this answer gates agent input, and a poisoned lock means the lease
        // table can no longer be read. Reporting "not paused" would let an agent keep
        // driving a Mac the user had taken back.
        let Ok(st) = self.state.lock() else {
            return true;
        };
        st.leases.get(vm_id).is_some_and(|e| e.paused_by_user)
    }

    pub fn record_button_state(&self, vm_id: &str, client_id: &str, button: i32, down: bool) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st.leases.get_mut(vm_id).filter(|e| e.client_id == client_id) {
                if down {
                    entry.pressed.buttons.insert(button);
                } else {
                    entry.pressed.buttons.remove(&button);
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
        let entry = st.leases.get_mut(vm_id)?;
        if entry.client_id != client_id || entry.lease_epoch != epoch || entry.paused_by_user {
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
        let entry = st.leases.get_mut(vm_id)?;
        if entry.client_id != client_id || entry.lease_epoch != epoch || entry.paused_by_user {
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
                entry.pressed.buttons.remove(&button);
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

    pub fn release_button_for_epoch(&self, vm_id: &str, client_id: &str, epoch: u64, button: i32) {
        if let Ok(mut st) = self.state.lock() {
            if let Some(entry) = st
                .leases
                .get_mut(vm_id)
                .filter(|e| e.client_id == client_id && e.lease_epoch == epoch)
            {
                entry.pressed.buttons.remove(&button);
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
            .is_some_and(|e| e.pressed.buttons.remove(&button))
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

    /// Physical user input pauses any active MCP control immediately and returns pressed
    /// buttons/keys that must be released cleanly (`#160` D1 §7).
    pub fn on_user_input(&self, vm_id: &str, reason: Option<&str>) -> PressedInputState {
        let (changed, pressed) = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let LeaseState {
                leases,
                interrupted_tokens,
                ..
            } = &mut *st;
            let Some(entry) = leases.get_mut(vm_id) else {
                return PressedInputState::default();
            };
            let was_paused = entry.paused_by_user;
            entry.paused_by_user = true;
            entry.last_user_input_at = Some(Instant::now());
            entry.paused_reason = Some(
                reason
                    .unwrap_or("User is interacting with the Mac; automation paused")
                    .to_string(),
            );
            (!was_paused, drain_entry_pressed(entry, interrupted_tokens))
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
            let LeaseState {
                leases,
                interrupted_tokens,
                ..
            } = &mut *st;
            let Some(entry) = leases.get_mut(vm_id) else {
                return PressedInputState::default();
            };
            let changed = !entry.paused_by_user || !entry.manually_paused;
            entry.paused_by_user = true;
            entry.manually_paused = true;
            entry.last_user_input_at = Some(Instant::now());
            entry.paused_reason = Some("Automation paused by user".to_string());
            (changed, drain_entry_pressed(entry, interrupted_tokens))
        };
        if changed {
            self.notify_change();
        }
        pressed
    }

    pub fn resume(&self, vm_id: &str) -> bool {
        let changed = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            if let Some(entry) = st.leases.get_mut(vm_id) {
                let changed = entry.paused_by_user || entry.manually_paused;
                entry.paused_by_user = false;
                entry.manually_paused = false;
                entry.paused_reason = None;
                entry.last_user_input_at = None;
                changed
            } else {
                false
            }
        };
        if changed {
            self.notify_change();
        }
        changed
    }

    pub fn stop_vm_control(&self, vm_id: &str) -> (bool, PressedInputState) {
        let (removed, pressed) = {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let LeaseState {
                leases,
                interrupted_tokens,
                ..
            } = &mut *st;
            match leases.remove(vm_id) {
                Some(mut entry) => (true, drain_entry_pressed(&mut entry, interrupted_tokens)),
                None => (false, PressedInputState::default()),
            }
        };
        if removed {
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
                    .is_some_and(|entry| entry.client_id == client_id && !entry.paused_by_user)
            })
            .unwrap_or(false)
    }

    pub(crate) fn release_client_silent(&self, client_id: &str) -> Vec<(String, PressedInputState)> {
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
                out.push((vm_id, drain_entry_pressed(&mut entry, interrupted_tokens)));
            }
        }
        out
    }

    pub fn release_client(&self, client_id: &str) -> Vec<(String, PressedInputState)> {
        let released = self.release_client_silent(client_id);
        if !released.is_empty() {
            self.notify_change();
        }
        released
    }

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
        st.leases.get(vm_id).map(|entry| McpControlStatus {
            vm_id: vm_id.to_string(),
            active: true,
            client_id: entry.client_id.clone(),
            client_name: entry.client_name.clone(),
            paused_by_user: entry.paused_by_user,
            manually_paused: entry.manually_paused,
            paused_reason: entry.paused_reason.clone(),
        })
    }

    pub fn all_statuses(&self) -> Vec<McpControlStatus> {
        let Ok(st) = self.state.lock() else {
            return Vec::new();
        };
        let mut out: Vec<McpControlStatus> = st
            .leases
            .iter()
            .map(|(vm_id, entry)| McpControlStatus {
                vm_id: vm_id.clone(),
                active: true,
                client_id: entry.client_id.clone(),
                client_name: entry.client_name.clone(),
                paused_by_user: entry.paused_by_user,
                manually_paused: entry.manually_paused,
                paused_reason: entry.paused_reason.clone(),
            })
            .collect();
        out.sort_by(|a, b| a.vm_id.cmp(&b.vm_id));
        out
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
}
