//! #3013 Part 2: notice a Shut Down that has not powered the Mac off, and name a likely cause.
//!
//! WHY (technical): `request_guest_shutdown` sends one SIGUSR1; the emulator presses the ADB
//! Power key and confirms Mac OS's own Shut Down dialog, then waits for the guest's
//! OP_POWEROFF/Cuda POWERDOWN. Mac OS 9.2.2's weekly Software Update check (#3011, #3013) makes
//! the guest dismiss a confirmed Shut Down and keep running while its background "Software
//! Update Engine" is alive; the check did not finish 240 s later. The app used to show a 4-5 s
//! toast and nothing else.
//! WHY (plain): the user saw a Mac that silently refused to shut down, with Force Stop the only
//! way out and no word about why.
//!
//! The signal is lines the emulator ALREADY prints on stderr in every product build, read by the
//! supervisor's existing line reader (no new emulator work, nothing when no Shut Down is
//! pending):
//!   * `[BOOT] host shutdown requested` (emul_op.cpp, the Power-key state machine at the request);
//!   * `[BOOT] dialog cleared; awaiting guest OP_POWEROFF` (same machine, after the confirm);
//!   * `[APP] frontApp='<name>' ...` (the always-on SynchIdleTime sampler of CurApName [$910],
//!     debounced ~0.5 s on app churn);
//!   * `[POWER-RECEIPT] when=confirmed+20s ... app='<name>'` (JIT-heartbeat receipts at
//!     confirm+20 s and every 30 s after, at most eight, while the guest has not powered off).
//!
//! Signature semantics follow the harness's tested predicate, which is the oracle:
//! `SheepShaver/e2e/sse2e/guest_software_update.py` (`Report.signature`, #3012). The Engine
//! counts only when sampled AFTER the request (an Engine seen earlier may have finished), the
//! dialog must have been confirmed and cleared, and a panel sighting BEFORE the request refuses
//! the cause. A panel sighting after the request also keeps the existing conservative refusal:
//! the product may fall back to generic copy in more cases than the harness, never fewer.
//!
//! What this does NOT establish: that the Engine caused the stall (only that it was seen
//! running after the request); that a Mac without the sighting is not running it (`[APP]`
//! samples the CURRENT process, so absence is not proof). It never stops the Mac itself.

use serde::Serialize;

/// Process names, spelled as the harness spells them (guest_software_update.py).
pub const ENGINE: &str = "Software Update Engine";
/// Named so a test can pin that the Scheduler alone is NOT the Engine (the harness counts it
/// separately); the watch itself never acts on it.
#[cfg_attr(not(test), allow(dead_code))]
pub const SCHEDULER: &str = "Software Update Scheduler";
pub const UI_APP: &str = "Software Update";

pub const REQUEST_MARKER: &str = "[BOOT] host shutdown requested";
pub const CLEARED_MARKER: &str = "[BOOT] dialog cleared; awaiting guest OP_POWEROFF";

/// A Shut Down still running after this long is reported as not finished.
///
/// From data (PR body): 1,027 harness Shut Downs that DID power off (`shutdown-wait/1`
/// records under the shared dumps, 2026-10-20..11-15, many on diagnostic lanes at load5 well
/// above 20) took p50 4.4 s, p90 17.5 s, p99 30.5 s and at most 57.9 s from the request; the
/// product-shaped 9.2.2 lanes on 2026-11-14 took 1.0-3.9 s. At 30 s about 1 in 100 healthy
/// Shut Downs would have been told "has not shut down yet"; at 60 s none of the 1,027 would.
/// The stalled Software Update case never finishes (still running at 240 s), so waiting 60 s
/// instead of 30 s costs that user half a minute and spares a slow healthy one a false notice.
/// The earlier conditional clock hint offers only Open Mac. This watch never stops a guest.
pub const STALL_AFTER_MS: u64 = 60_000;

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct ShutdownWatch {
    /// Wall-clock ms of the first Shut Down request in this run; None = no request pending.
    pub requested_at_ms: Option<u64>,
    /// The emulator printed its own request line (the Power key went down).
    pub power_key_sent: bool,
    pub dialog_cleared: bool,
    /// Software Update Engine sampled after the request ([APP] or a POWER-RECEIPT).
    pub engine_after_request: u32,
    // Background process slices are a reason to check for a warning, never
    // proof that a notification exists or that it prevented power-off.
    time_samples: u8,
    confirmed_wait: bool,
    /// The harness refuses attribution if the panel appeared before the request. Retain it
    /// for this run so a later Engine sample cannot override that conservative refusal.
    pub panel_before_request: bool,
    /// The "Software Update" panel app sampled after the request: also refuses the SU cause.
    pub panel_after_request: u32,
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct ShutdownWatchView {
    pub requested_at_ms: u64,
    /// Milliseconds after the request at which the app calls it not finished.
    pub stall_after_ms: u64,
    pub check_network_time: bool,
    pub dialog_cleared: bool,
    /// The cause the copy may name: `software-update` or `unknown`.
    pub cause: &'static str,
}

/// The quoted app name of an `[APP] frontApp='..'` or `[POWER-RECEIPT] ... app='..'` line.
fn sampled_app(line: &str) -> Option<&str> {
    let key = if line.contains("[APP] frontApp='") {
        "frontApp='"
    } else if line.contains("[POWER-RECEIPT]") {
        " app='"
    } else {
        return None;
    };
    let start = line.find(key)? + key.len();
    let end = line[start..].find('\'')? + start;
    Some(&line[start..end])
}

impl ShutdownWatch {
    /// The app asked this run to shut down. Only the first request starts the clock: a second
    /// click must not restart the wait the user has already sat through.
    pub fn request(&mut self, now_ms: u64) {
        if self.requested_at_ms.is_none() {
            self.requested_at_ms = Some(now_ms);
        }
    }

    /// Feed one emulator stderr line. Before the request only a panel refusal is retained;
    /// an earlier Engine sample cannot prove it was still running when Shut Down was requested.
    pub fn observe(&mut self, line: &str, now_ms: u64) {
        if line.contains(REQUEST_MARKER) {
            // The emulator's own line also covers a request that did not come through
            // `request_guest_shutdown` (e.g. a second app instance): start the clock if unset.
            self.request(now_ms);
            // The first marker can arrive after the dialog line. Only a
            // second Power key needs fresh evidence. Keep the original deadline.
            if self.power_key_sent {
                self.dialog_cleared = false;
                self.engine_after_request = 0;
                self.time_samples = 0;
                self.confirmed_wait = false;
            }
            self.power_key_sent = true;
            return;
        }
        if self.requested_at_ms.is_none() {
            if sampled_app(line) == Some(UI_APP) {
                self.panel_before_request = true;
            }
            return;
        }
        if line.contains(CLEARED_MARKER) {
            self.dialog_cleared = true;
            return;
        }
        if self.dialog_cleared && line.starts_with("[POWER-RECEIPT] when=confirmed+")
            && line.contains(" kind=shutdown ") {
            self.confirmed_wait = true;
        }
        match sampled_app(line) {
            Some("Time Synchronizer") if self.dialog_cleared => {
                self.time_samples = self.time_samples.saturating_add(1);
            }
            Some(ENGINE) => self.engine_after_request += 1,
            Some(UI_APP) => self.panel_after_request += 1,
            _ => {}
        }
    }

    pub fn software_update_cause(&self) -> bool {
        // Match Report.signature's confirmation and pre-request refusal gates. Without them,
        // an unconfirmed dialog or an earlier panel visit could be mislabeled as this stall.
        // This remains observational attribution, not proof the Engine caused the stall.
        self.requested_at_ms.is_some()
            && self.dialog_cleared
            && self.engine_after_request > 0
            && !self.panel_before_request
            && self.panel_after_request == 0
    }

    pub fn view(&self) -> Option<ShutdownWatchView> {
        let requested_at_ms = self.requested_at_ms?;
        Some(ShutdownWatchView {
            requested_at_ms,
            stall_after_ms: STALL_AFTER_MS,
            check_network_time: self.confirmed_wait && self.time_samples >= 2,
            dialog_cleared: self.dialog_cleared,
            cause: if self.software_update_cause() { "software-update" } else { "unknown" },
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const REQUEST: &str = "[BOOT] host shutdown requested — ADB Power key down";
    const CLEARED: &str = "[BOOT] dialog cleared; awaiting guest OP_POWEROFF";

    fn app(name: &str) -> String {
        format!("[APP] frontApp='{name}' modal=0 win=0xec4d000 title='' ticks=3000")
    }
    fn receipt(name: &str) -> String {
        format!("[POWER-RECEIPT] when=confirmed+20s kind=shutdown t=+21.0s phase=6 KeyMap=00 \
                 mods=none AF0=0000 verdict=none fw=0ec4d000 app='{name}'")
    }
    fn feed(lines: &[String]) -> ShutdownWatch {
        let mut w = ShutdownWatch::default();
        for (i, l) in lines.iter().enumerate() {
            w.observe(l, 1000 + i as u64);
        }
        w
    }

    #[test]
    fn network_time_hint_requires_repeated_post_dialog_samples_and_a_wait() {
        let clock = app("Time Synchronizer");
        let mut w = feed(&[clock.clone(), REQUEST.into(), clock.clone(), CLEARED.into(),
                           app("Time Synchronizer Helper"), clock.clone(), receipt("Finder")]);
        assert!(!w.view().unwrap().check_network_time);
        w.observe(&clock, 25000);
        let view = w.view().unwrap();
        assert!(view.check_network_time);
        assert_eq!(view.cause, "unknown");
        w.observe(REQUEST, 26000);
        w.observe(&clock, 27000);
        w.observe(&clock, 28000);
        w.observe(&receipt("Finder"), 49000);
        assert!(!w.view().unwrap().dialog_cleared);
        assert!(!w.view().unwrap().check_network_time);
        let w = feed(&[REQUEST.into(), CLEARED.into(), clock.clone(), clock]);
        assert!(!w.view().unwrap().check_network_time);
    }

    #[test]
    fn nothing_pending_has_no_view() {
        let w = feed(&[app(ENGINE), app("Finder")]);
        assert_eq!(w.view(), None);
    }

    #[test]
    fn engine_after_request_names_software_update() {
        let w = feed(&[app("Finder"), REQUEST.into(), CLEARED.into(), receipt(ENGINE)]);
        let v = w.view().unwrap();
        assert_eq!(v.cause, "software-update");
        assert!(v.dialog_cleared);
        assert_eq!(v.stall_after_ms, STALL_AFTER_MS);
    }

    #[test]
    fn engine_only_before_request_does_not_count() {
        let w = feed(&[app(ENGINE), app(SCHEDULER), REQUEST.into(), CLEARED.into(), app("Finder")]);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn engine_without_cleared_dialog_does_not_name_the_cause() {
        let w = feed(&[REQUEST.into(), app(ENGINE)]);
        assert!(!w.view().unwrap().dialog_cleared);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn panel_before_request_refuses_the_cause() {
        let w = feed(&[app(UI_APP), REQUEST.into(), app(ENGINE), CLEARED.into()]);
        assert_eq!(w.engine_after_request, 1, "the qualifying Engine sample was observed");
        assert!(w.view().unwrap().dialog_cleared);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn panel_before_app_request_also_refuses_the_cause() {
        let mut w = feed(&[app(UI_APP)]);
        assert_eq!(w.view(), None);
        w.request(2_000);
        w.observe(&app(ENGINE), 2_100);
        w.observe(CLEARED, 2_200);
        w.request(9_000);
        assert_eq!(w.view().unwrap().requested_at_ms, 2_000);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn a_new_run_does_not_inherit_the_previous_panels() {
        let previous = feed(&[app(UI_APP), REQUEST.into(), app(ENGINE), CLEARED.into()]);
        assert_eq!(previous.view().unwrap().cause, "unknown");
        let current = feed(&[REQUEST.into(), app(ENGINE), CLEARED.into()]);
        assert_eq!(current.view().unwrap().cause, "software-update");
    }

    #[test]
    fn panel_after_request_refuses_the_cause() {
        let w = feed(&[REQUEST.into(), app(ENGINE), app(UI_APP), CLEARED.into()]);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn app_request_starts_the_clock_and_later_lines_in_any_order_count() {
        let mut w = ShutdownWatch::default();
        w.request(500);
        // Engine sampled before the emulator printed its request line: still after OUR request.
        w.observe(&app(ENGINE), 600);
        w.observe(CLEARED, 700);
        w.observe(REQUEST, 800);
        let v = w.view().unwrap();
        assert_eq!(v.requested_at_ms, 500, "the first request owns the clock");
        assert_eq!(v.cause, "software-update");
        assert!(w.power_key_sent);
    }

    #[test]
    fn a_second_request_does_not_restart_the_wait() {
        let mut w = ShutdownWatch::default();
        w.request(500);
        w.request(9_000);
        assert_eq!(w.view().unwrap().requested_at_ms, 500);
    }

    #[test]
    fn scheduler_alone_is_not_the_engine() {
        let w = feed(&[REQUEST.into(), CLEARED.into(), app(SCHEDULER), receipt(SCHEDULER)]);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn unrelated_lines_and_unread_names_are_ignored() {
        let w = feed(&[REQUEST.into(), receipt("UNREAD"),
                       "[POWER-RECEIPT] when=request UNMEASURED: guest low-memory read refused".into(),
                       "[HB 10.0s] blocks=1.2M".into()]);
        assert_eq!(w.engine_after_request, 0);
        assert_eq!(w.view().unwrap().cause, "unknown");
    }

    #[test]
    fn view_serialises_camel_case_for_the_frontend() {
        let w = feed(&[REQUEST.into()]);
        let json = serde_json::to_value(w.view().unwrap()).unwrap();
        for key in ["requestedAtMs", "stallAfterMs", "dialogCleared", "cause"] {
            assert!(json.get(key).is_some(), "{key} missing");
        }
    }
}
