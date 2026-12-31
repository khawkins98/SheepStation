//! Capability consent definitions and single-flight prompt broker (#160 D1 §3, #161, #162).

use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashMap};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

/// Distinct user-consent capabilities per `(client_id, vm_id)`.
///
/// Screen content (`ShareScreen`) is kept separate from UI structure observation (`ObserveUi`)
/// per pre-approved default Q2 (`099b6ace`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum McpCapability {
    ObserveUi,
    ShareScreen,
    ControlInput,
    AgentVerbs,
    /// Separate from `AgentVerbs`, so an existing "Always Allow" for that one gains nothing (#353).
    ReadFiles,
    /// Separate from `AgentVerbs` and `ReadFiles`; session-only (#353).
    RunScripts,
    Lifecycle,
}

impl McpCapability {
    pub const ALL: [McpCapability; 7] = [
        McpCapability::ObserveUi,
        McpCapability::ShareScreen,
        McpCapability::ControlInput,
        McpCapability::AgentVerbs,
        McpCapability::ReadFiles,
        McpCapability::RunScripts,
        McpCapability::Lifecycle,
    ];

    /// Never kept beyond the session: "Always Allow" is refused here, not only hidden in the app.
    /// Saving one would also make `clients.json` unreadable to releases that do not know the name,
    /// and they would then let no client connect.
    pub fn session_only(self) -> bool {
        matches!(self, McpCapability::ReadFiles | McpCapability::RunScripts)
    }

    pub fn as_str(self) -> &'static str {
        match self {
            McpCapability::ObserveUi => "observe_ui",
            McpCapability::ShareScreen => "share_screen",
            McpCapability::ControlInput => "control_input",
            McpCapability::AgentVerbs => "agent_verbs",
            McpCapability::ReadFiles => "read_files",
            McpCapability::RunScripts => "run_scripts",
            McpCapability::Lifecycle => "lifecycle",
        }
    }

    pub fn parse(raw: &str) -> Option<Self> {
        match raw.trim() {
            "observe_ui" => Some(McpCapability::ObserveUi),
            "share_screen" => Some(McpCapability::ShareScreen),
            "control_input" => Some(McpCapability::ControlInput),
            "agent_verbs" => Some(McpCapability::AgentVerbs),
            "read_files" => Some(McpCapability::ReadFiles),
            "run_scripts" => Some(McpCapability::RunScripts),
            "lifecycle" => Some(McpCapability::Lifecycle),
            _ => None,
        }
    }

    pub fn display_name(self) -> &'static str {
        match self {
            McpCapability::ObserveUi => "Observe UI structure",
            McpCapability::ShareScreen => "Share screen content",
            McpCapability::ControlInput => "Control keyboard and mouse",
            McpCapability::AgentVerbs => "Run Guest Agent actions",
            McpCapability::ReadFiles => "Read files in Mac OS 9",
            McpCapability::RunScripts => "Run AppleScript in Mac OS 9",
            McpCapability::Lifecycle => "Control Mac lifecycle",
        }
    }

    pub fn prompt_phrase(self) -> &'static str {
        match self {
            McpCapability::ObserveUi => "observe UI structure",
            McpCapability::ShareScreen => "share screen content",
            McpCapability::ControlInput => "control keyboard and mouse",
            McpCapability::AgentVerbs => "run Guest Agent actions",
            McpCapability::ReadFiles => "read files in Mac OS 9",
            McpCapability::RunScripts => "run AppleScript in Mac OS 9",
            McpCapability::Lifecycle => "control Mac lifecycle",
        }
    }

    /// Whether holding this capability triggers the visible active-control indicator in the
    /// running Mac window chrome and library card (`#160` D1 §7).
    pub fn shows_control_indicator(self) -> bool {
        matches!(
            self,
            McpCapability::ControlInput
                | McpCapability::AgentVerbs
                | McpCapability::ReadFiles
                | McpCapability::RunScripts
                | McpCapability::ShareScreen
        )
    }
}

/// Trust tier matching `#154` / `tools/rpc_schema.json`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum McpCapabilityTier {
    HostObservedReadonly,
    HostInitiatedGuestQuery,
    HostControl,
    GuestCooperative,
    #[cfg(feature = "mcp-dev-tools")]
    DevOnly,
}

impl McpCapabilityTier {
    pub fn as_str(self) -> &'static str {
        match self {
            McpCapabilityTier::HostObservedReadonly => "host-observed",
            McpCapabilityTier::HostInitiatedGuestQuery => "host-initiated-query",
            McpCapabilityTier::HostControl => "host-control",
            McpCapabilityTier::GuestCooperative => "guest-cooperative",
            #[cfg(feature = "mcp-dev-tools")]
            McpCapabilityTier::DevOnly => "dev-only",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ConsentDecision {
    Deny,
    DenySession,
    AllowSession,
    AllowAlways,
}

impl ConsentDecision {
    pub fn parse(raw: &str) -> Option<Self> {
        match raw.trim() {
            "deny" => Some(ConsentDecision::Deny),
            "deny_session" => Some(ConsentDecision::DenySession),
            "allow_session" => Some(ConsentDecision::AllowSession),
            "allow_always" => Some(ConsentDecision::AllowAlways),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct PendingConsentPrompt {
    pub request_id: String,
    pub client_id: String,
    pub client_name: String,
    pub vm_id: String,
    pub vm_name: String,
    pub capability: McpCapability,
    pub capability_label: String,
    pub title: String,
    pub body: String,
    pub created_at_ms: u64,
    /// "Always Allow" is not offered, and `respond` refuses it.
    pub session_only: bool,
}

pub(super) fn session_only_error(capability: McpCapability) -> String {
    format!("'{}' can only be allowed for this session.", capability.display_name())
}

/// Build user-facing consent title and body matching D1 §3.2 (`099b6ace`).
pub fn prompt_copy(
    client_name: &str,
    vm_name: &str,
    capability: McpCapability,
) -> (String, String) {
    let title = format!(
        "\"{client_name}\" wants to {} on \"{vm_name}\"",
        capability.prompt_phrase()
    );
    let body = match capability {
        McpCapability::ObserveUi => format!(
            "This lets {client_name} read open window titles, menus, button labels, and running application names on {vm_name}. Window titles or dialog boxes may contain document names, and this text will be sent outside SheepStation to {client_name}. It does not share screen images."
        ),
        McpCapability::ShareScreen => format!(
            "This lets {client_name} capture images of what is currently on {vm_name}'s screen. Screen images can contain open documents, files, or private information, and will be sent outside SheepStation to {client_name}."
        ),
        McpCapability::ControlInput => format!(
            "This lets {client_name} move the pointer, click, and type on {vm_name}. It can interact with any open classic Mac application or Finder window. Your physical mouse or keyboard input always pauses {client_name}."
        ),
        McpCapability::AgentVerbs => format!(
            "This lets {client_name} run allowlisted Guest Agent actions (open, quit, activate, or list Finder windows) on {vm_name}. Actions run cooperatively inside Mac OS and results are sent to {client_name}."
        ),
        McpCapability::ReadFiles => format!(
            "This lets {client_name} list and read any file on {vm_name}'s own disks, including the System Folder. Those files can include mail, saved passwords, and private documents, and what is read will be sent outside SheepStation to {client_name}. It cannot change files or read Shared Folders."
        ),
        McpCapability::RunScripts => format!(
            "This lets {client_name} run AppleScript on {vm_name}. A script can change or delete files, control apps, use the network, and leave items running that can act later (including on a Shared Folder attached afterwards). Results and error messages from Mac OS 9 will be sent outside SheepStation to {client_name}."
        ),
        McpCapability::Lifecycle => format!(
            "This lets {client_name} pause, resume, save a snapshot of, restart, or shut down {vm_name}. Unsaved work inside Mac OS could be affected."
        ),
    };
    (title, body)
}

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
struct PromptKey {
    client_id: String,
    vm_id: String,
    capability: McpCapability,
}

struct InFlightEntry {
    prompt: PendingConsentPrompt,
    decision: Option<ConsentDecision>,
    cancelled: bool,
    waiters: usize,
}

struct BrokerInner {
    next_seq: u64,
    active: HashMap<PromptKey, Arc<(Mutex<InFlightEntry>, Condvar)>>,
    by_id: BTreeMap<String, PromptKey>,
}

/// Coordinates blocking MCP calls waiting on interactive UI consent decisions.
///
/// Only one prompt per `(client_id, vm_id, capability)` is active at any time; concurrent calls
/// join the same prompt and receive the same decision.
pub struct ConsentBroker {
    inner: Mutex<BrokerInner>,
    timeout: Duration,
    on_change: Mutex<Option<Box<dyn Fn() + Send + Sync>>>,
}

impl Default for ConsentBroker {
    fn default() -> Self {
        Self::new(Duration::from_secs(60))
    }
}

impl ConsentBroker {
    pub fn new(timeout: Duration) -> Self {
        Self {
            inner: Mutex::new(BrokerInner {
                next_seq: 1,
                active: HashMap::new(),
                by_id: BTreeMap::new(),
            }),
            timeout,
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

    pub fn pending_prompts(&self) -> Vec<PendingConsentPrompt> {
        let Ok(guard) = self.inner.lock() else {
            return Vec::new();
        };
        let mut prompts = Vec::new();
        for key in guard.by_id.values() {
            if let Some(entry_arc) = guard.active.get(key) {
                if let Ok(entry) = entry_arc.0.lock() {
                    if entry.decision.is_none() && !entry.cancelled {
                        prompts.push(entry.prompt.clone());
                    }
                }
            }
        }
        prompts
    }

    /// Block the calling MCP worker until the user responds, the prompt is cancelled, or the
    /// consent timeout expires.
    pub fn request_and_wait(
        &self,
        client_id: &str,
        client_name: &str,
        vm_id: &str,
        vm_name: &str,
        capability: McpCapability,
        disconnected: &dyn Fn() -> bool,
    ) -> Result<ConsentDecision, String> {
        let key = PromptKey {
            client_id: client_id.to_string(),
            vm_id: vm_id.to_string(),
            capability,
        };
        let (entry_arc, is_leader) = {
            let mut guard = self
                .inner
                .lock()
                .map_err(|_| "Consent broker lock poisoned".to_string())?;
            if let Some(existing) = guard.active.get(&key) {
                let mut e = existing
                    .0
                    .lock()
                    .map_err(|_| "Consent entry lock poisoned".to_string())?;
                e.waiters += 1;
                (Arc::clone(existing), false)
            } else {
                let seq = guard.next_seq;
                guard.next_seq += 1;
                let request_id = format!("consent-{seq}");
                let (title, body) = prompt_copy(client_name, vm_name, capability);
                let created_at_ms = SystemTime::now()
                    .duration_since(UNIX_EPOCH)
                    .map(|d| d.as_millis() as u64)
                    .unwrap_or(0);
                let prompt = PendingConsentPrompt {
                    request_id: request_id.clone(),
                    client_id: client_id.to_string(),
                    client_name: client_name.to_string(),
                    vm_id: vm_id.to_string(),
                    vm_name: vm_name.to_string(),
                    capability,
                    capability_label: capability.display_name().to_string(),
                    title,
                    body,
                    created_at_ms,
                    session_only: capability.session_only(),
                };
                let entry_arc = Arc::new((
                    Mutex::new(InFlightEntry {
                        prompt,
                        decision: None,
                        cancelled: false,
                        waiters: 1,
                    }),
                    Condvar::new(),
                ));
                guard.active.insert(key.clone(), Arc::clone(&entry_arc));
                guard.by_id.insert(request_id, key.clone());
                (entry_arc, true)
            }
        };

        if is_leader {
            self.notify_change();
        }

        let deadline = Instant::now() + self.timeout;
        let (lock, cvar) = &*entry_arc;
        let outcome = {
            let mut entry = lock
                .lock()
                .map_err(|_| "Consent entry lock poisoned".to_string())?;
            loop {
                // Only retire this waiter. Another connection can share its prompt.
                if disconnected() {
                    break Err("client-disconnected".to_string());
                }
                if entry.cancelled {
                    break Err("consent-cancelled".to_string());
                }
                if let Some(decision) = entry.decision {
                    break Ok(decision);
                }
                let now = Instant::now();
                if now >= deadline {
                    break Err("consent-timeout".to_string());
                }
                let (next_entry, _) = cvar
                    .wait_timeout(entry, (deadline - now).min(Duration::from_millis(50)))
                    .map_err(|_| "Consent condvar wait failed".to_string())?;
                entry = next_entry;
            }
        };

        // Clean up once the last waiter wakes up.
        let mut removed = false;
        if let Ok(mut guard) = self.inner.lock() {
            if let Ok(mut entry) = entry_arc.0.lock() {
                entry.waiters = entry.waiters.saturating_sub(1);
                if entry.waiters == 0 {
                    let req_id = entry.prompt.request_id.clone();
                    guard.by_id.remove(&req_id);
                    guard.active.remove(&key);
                    removed = true;
                }
            }
        }
        if removed {
            self.notify_change();
        }

        outcome
    }

    pub fn respond(&self, request_id: &str, decision: ConsentDecision) -> Result<(), String> {
        let entry_arc = {
            let guard = self
                .inner
                .lock()
                .map_err(|_| "Consent broker lock poisoned".to_string())?;
            let key = guard
                .by_id
                .get(request_id)
                .ok_or_else(|| "Consent prompt is no longer active.".to_string())?;
            guard
                .active
                .get(key)
                .cloned()
                .ok_or_else(|| "Consent prompt is no longer active.".to_string())?
        };
        {
            let mut entry = entry_arc
                .0
                .lock()
                .map_err(|_| "Consent entry lock poisoned".to_string())?;
            if decision == ConsentDecision::AllowAlways && entry.prompt.session_only {
                return Err(session_only_error(entry.prompt.capability));
            }
            entry.decision = Some(decision);
            entry_arc.1.notify_all();
        }
        self.notify_change();
        Ok(())
    }

    pub fn cancel_for_client(&self, client_id: &str) {
        self.cancel_matching(|key| key.client_id == client_id);
    }

    pub fn cancel_for_vm(&self, vm_id: &str) {
        self.cancel_matching(|key| key.vm_id == vm_id);
    }

    pub fn cancel_all(&self) {
        self.cancel_matching(|_| true);
    }

    fn cancel_matching(&self, pred: impl Fn(&PromptKey) -> bool) {
        let matching: Vec<_> = {
            let Ok(guard) = self.inner.lock() else {
                return;
            };
            guard
                .active
                .iter()
                .filter(|(k, _)| pred(k))
                .map(|(_, v)| Arc::clone(v))
                .collect()
        };
        let mut changed = false;
        for entry_arc in matching {
            if let Ok(mut entry) = entry_arc.0.lock() {
                if !entry.cancelled && entry.decision.is_none() {
                    entry.cancelled = true;
                    entry_arc.1.notify_all();
                    changed = true;
                }
            }
        }
        if changed {
            self.notify_change();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn screen_content_and_ui_observation_copy_are_distinct() {
        let (_, ui_body) = prompt_copy("Claude Desktop", "Mac OS 9.2.2", McpCapability::ObserveUi);
        let (_, screen_body) =
            prompt_copy("Claude Desktop", "Mac OS 9.2.2", McpCapability::ShareScreen);
        assert!(ui_body.contains("does not share screen images"));
        assert!(screen_body.contains("capture images of what is currently"));
        assert!(screen_body.contains("sent outside SheepStation to Claude Desktop"));
    }

    #[test]
    fn reading_files_is_asked_for_plainly_and_never_for_good() {
        let (title, body) = prompt_copy("Claude Desktop", "My Mac", McpCapability::ReadFiles);
        assert_eq!(title, "\"Claude Desktop\" wants to read files in Mac OS 9 on \"My Mac\"");
        for needed in ["System Folder", "mail", "saved passwords", "sent outside SheepStation to Claude Desktop"] {
            assert!(body.contains(needed), "{needed}: {body}");
        }
        let (_, agent) = prompt_copy("Claude Desktop", "My Mac", McpCapability::AgentVerbs);
        assert!(!agent.contains("read any file"));

        let broker = Arc::new(ConsentBroker::new(Duration::from_secs(5)));
        let asked = Arc::clone(&broker);
        let caller = std::thread::spawn(move || {
            asked.request_and_wait("c1", "Client", "mac1", "Mac 1", McpCapability::ReadFiles, &|| false)
        });
        while broker.pending_prompts().is_empty() {
            std::thread::sleep(Duration::from_millis(5));
        }
        let prompt = broker.pending_prompts().remove(0);
        assert!(prompt.session_only);
        // Refused, and the prompt stays up for a real answer.
        assert!(broker.respond(&prompt.request_id, ConsentDecision::AllowAlways).is_err());
        assert_eq!(broker.pending_prompts().len(), 1);
        broker.respond(&prompt.request_id, ConsentDecision::AllowSession).unwrap();
        assert_eq!(caller.join().unwrap(), Ok(ConsentDecision::AllowSession));
    }

    #[test]
    fn running_scripts_is_session_only_and_shows_indicator() {
        assert!(McpCapability::RunScripts.session_only());
        assert!(McpCapability::RunScripts.shows_control_indicator());
        assert_eq!(McpCapability::RunScripts.as_str(), "run_scripts");
        assert_eq!(McpCapability::parse("run_scripts"), Some(McpCapability::RunScripts));
        assert_eq!(
            McpCapability::RunScripts.display_name(),
            "Run AppleScript in Mac OS 9"
        );
        assert!(McpCapability::ALL.contains(&McpCapability::RunScripts));

        let (title, body) = prompt_copy("Claude Desktop", "My Mac", McpCapability::RunScripts);
        assert_eq!(
            title,
            "\"Claude Desktop\" wants to run AppleScript in Mac OS 9 on \"My Mac\""
        );
        for needed in [
            "change or delete files",
            "control apps",
            "network",
            "Shared Folder",
            "sent outside SheepStation to Claude Desktop",
        ] {
            assert!(body.contains(needed), "{needed}: {body}");
        }

        let broker = Arc::new(ConsentBroker::new(Duration::from_secs(5)));
        let asked = Arc::clone(&broker);
        let caller = std::thread::spawn(move || {
            asked.request_and_wait(
                "c1",
                "Client",
                "mac1",
                "Mac 1",
                McpCapability::RunScripts,
                &|| false,
            )
        });
        while broker.pending_prompts().is_empty() {
            std::thread::sleep(Duration::from_millis(5));
        }
        let prompt = broker.pending_prompts().remove(0);
        assert!(prompt.session_only);
        assert_eq!(prompt.capability_label, "Run AppleScript in Mac OS 9");
        assert!(broker
            .respond(&prompt.request_id, ConsentDecision::AllowAlways)
            .is_err());
        assert_eq!(broker.pending_prompts().len(), 1);
        broker
            .respond(&prompt.request_id, ConsentDecision::AllowSession)
            .unwrap();
        assert_eq!(caller.join().unwrap(), Ok(ConsentDecision::AllowSession));
    }

    #[test]
    fn single_flight_deduplicates_concurrent_prompts() {
        let broker = Arc::new(ConsentBroker::new(Duration::from_secs(5)));
        let b1 = Arc::clone(&broker);
        let b2 = Arc::clone(&broker);
        let h1 = std::thread::spawn(move || {
            b1.request_and_wait("c1", "Client", "mac1", "Mac 1", McpCapability::ShareScreen, &|| false)
        });
        // Wait until prompt appears.
        let deadline = Instant::now() + Duration::from_secs(2);
        while broker.pending_prompts().is_empty() && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(5));
        }
        let pending = broker.pending_prompts();
        assert_eq!(pending.len(), 1);
        let req_id = pending[0].request_id.clone();

        let h2 = std::thread::spawn(move || {
            b2.request_and_wait("c1", "Client", "mac1", "Mac 1", McpCapability::ShareScreen, &|| false)
        });
        // Wait until the second caller has joined the in-flight entry before responding.
        let deadline = Instant::now() + Duration::from_secs(2);
        loop {
            let waiters = {
                let guard = broker.inner.lock().unwrap();
                guard
                    .active
                    .values()
                    .next()
                    .and_then(|e| e.0.lock().ok().map(|entry| entry.waiters))
                    .unwrap_or(0)
            };
            if waiters == 2 || Instant::now() >= deadline {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(broker.pending_prompts().len(), 1);

        broker.respond(&req_id, ConsentDecision::AllowSession).unwrap();
        assert_eq!(h1.join().unwrap().unwrap(), ConsentDecision::AllowSession);
        assert_eq!(h2.join().unwrap().unwrap(), ConsentDecision::AllowSession);
        assert!(broker.pending_prompts().is_empty());
    }

    #[test]
    fn disconnect_retires_waiter_before_consent_deadline() {
        let broker = ConsentBroker::new(Duration::from_secs(2));
        let polls = std::cell::Cell::new(0);
        let result = broker.request_and_wait("c", "Client", "vm", "Mac",
            McpCapability::ControlInput, &|| polls.replace(1) == 1);
        assert_eq!(result.unwrap_err(), "client-disconnected");
        assert!(broker.pending_prompts().is_empty());
        assert!(broker.respond("consent-1", ConsentDecision::AllowAlways).is_err());
    }

    #[test]
    fn timeout_fails_closed() {
        let broker = ConsentBroker::new(Duration::from_millis(30));
        let err = broker
            .request_and_wait("c1", "Client", "mac1", "Mac 1", McpCapability::ControlInput, &|| false)
            .unwrap_err();
        assert_eq!(err, "consent-timeout");
    }
}
