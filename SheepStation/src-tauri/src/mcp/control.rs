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
    client_id: String,
    client_name: String,
    paused_by_user: bool,
    manually_paused: bool,
    paused_reason: Option<String>,
    last_user_input_at: Option<Instant>,
    pressed: PressedInputState,
}

pub struct ControlCoordinator {
    leases: Mutex<HashMap<String, LeaseEntry>>,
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
            leases: Mutex::new(HashMap::new()),
            quiet_window,
            on_change: Mutex::new(None),
        }
    }

    pub fn set_on_change(&self, cb: impl Fn() + Send + Sync + 'static) {
        if let Ok(mut guard) = self.on_change.lock() {
            *guard = Some(Box::new(cb));
        }
    }

    fn notify_change(&self) {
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
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let now = Instant::now();
            if let Some(entry) = guard.get_mut(vm_id) {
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
                guard.insert(
                    vm_id.to_string(),
                    LeaseEntry {
                        client_id: client_id.to_string(),
                        client_name: client_name.to_string(),
                        paused_by_user: false,
                        manually_paused: false,
                        paused_reason: None,
                        last_user_input_at: None,
                        pressed: PressedInputState::default(),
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

    pub fn is_paused_by_user(&self, vm_id: &str) -> bool {
        let Ok(guard) = self.leases.lock() else {
            return false;
        };
        guard.get(vm_id).is_some_and(|e| e.paused_by_user)
    }

    pub fn record_button_state(&self, vm_id: &str, client_id: &str, button: i32, down: bool) {
        if let Ok(mut guard) = self.leases.lock() {
            if let Some(entry) = guard.get_mut(vm_id).filter(|e| e.client_id == client_id) {
                if down {
                    entry.pressed.buttons.insert(button);
                } else {
                    entry.pressed.buttons.remove(&button);
                }
            }
        }
    }

    pub fn record_key_state(&self, vm_id: &str, client_id: &str, keycode: i32, down: bool) {
        if let Ok(mut guard) = self.leases.lock() {
            if let Some(entry) = guard.get_mut(vm_id).filter(|e| e.client_id == client_id) {
                if down {
                    entry.pressed.keys.insert(keycode);
                } else {
                    entry.pressed.keys.remove(&keycode);
                }
            }
        }
    }

    pub fn take_pressed_inputs(&self, vm_id: &str) -> PressedInputState {
        let Ok(mut guard) = self.leases.lock() else {
            return PressedInputState::default();
        };
        guard
            .get_mut(vm_id)
            .map(|entry| std::mem::take(&mut entry.pressed))
            .unwrap_or_default()
    }

    /// Physical user input pauses any active MCP control immediately and returns pressed
    /// buttons/keys that must be released cleanly (`#160` D1 §7).
    pub fn on_user_input(&self, vm_id: &str, reason: Option<&str>) -> PressedInputState {
        let (changed, pressed) = {
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let Some(entry) = guard.get_mut(vm_id) else {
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
            (!was_paused, std::mem::take(&mut entry.pressed))
        };
        if changed {
            self.notify_change();
        }
        pressed
    }

    pub fn manual_pause(&self, vm_id: &str) -> PressedInputState {
        let (changed, pressed) = {
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let Some(entry) = guard.get_mut(vm_id) else {
                return PressedInputState::default();
            };
            let changed = !entry.paused_by_user || !entry.manually_paused;
            entry.paused_by_user = true;
            entry.manually_paused = true;
            entry.last_user_input_at = Some(Instant::now());
            entry.paused_reason = Some("Automation paused by user".to_string());
            (changed, std::mem::take(&mut entry.pressed))
        };
        if changed {
            self.notify_change();
        }
        pressed
    }

    pub fn resume(&self, vm_id: &str) -> bool {
        let changed = {
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            if let Some(entry) = guard.get_mut(vm_id) {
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
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            match guard.remove(vm_id) {
                Some(entry) => (true, entry.pressed),
                None => (false, PressedInputState::default()),
            }
        };
        if removed {
            self.notify_change();
        }
        (removed, pressed)
    }

    pub fn client_holds_control(&self, vm_id: &str, client_id: &str) -> bool {
        self.leases
            .lock()
            .map(|guard| {
                guard
                    .get(vm_id)
                    .is_some_and(|entry| entry.client_id == client_id && !entry.paused_by_user)
            })
            .unwrap_or(false)
    }

    pub fn release_client(&self, client_id: &str) -> Vec<(String, PressedInputState)> {
        let released = {
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let mut out = Vec::new();
            let matching: Vec<String> = guard
                .iter()
                .filter(|(_, entry)| entry.client_id == client_id)
                .map(|(vm_id, _)| vm_id.clone())
                .collect();
            for vm_id in matching {
                if let Some(entry) = guard.remove(&vm_id) {
                    out.push((vm_id, entry.pressed));
                }
            }
            out
        };
        if !released.is_empty() {
            self.notify_change();
        }
        released
    }

    pub fn clear_all(&self) {
        let had = {
            let mut guard = self
                .leases
                .lock()
                .unwrap_or_else(|poison| poison.into_inner());
            let had = !guard.is_empty();
            guard.clear();
            had
        };
        if had {
            self.notify_change();
        }
    }

    pub fn status_for_vm(&self, vm_id: &str) -> Option<McpControlStatus> {
        let guard = self.leases.lock().ok()?;
        guard.get(vm_id).map(|entry| McpControlStatus {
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
        let Ok(guard) = self.leases.lock() else {
            return Vec::new();
        };
        let mut out: Vec<McpControlStatus> = guard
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
}
