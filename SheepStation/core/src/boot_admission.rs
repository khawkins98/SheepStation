//! Launch status and post-launch failure tracking for SheepStation (#2979, #3512, #39).
//!
//! WHY (technical): end-user SheepStation Macs are uncapped (#39): every app boot sets
//! `NS_SHEEP_BOOT_NO_TOKEN=1` so it launches directly through `ss-slot-boot.sh` without taking a
//! dev-host admission token or queuing behind development gates. This module still tracks:
//!   - pre-launch launcher failures (non-zero exit before `ss-slot-boot: launching ` or
//!     `[BOOT-ADMISSION] state=admitted`), surfaced as "<Mac> did not start";
//!   - post-launch fail-closed `EX_SOFTWARE` exits (exit 70, #3512, e.g. same-PID Restart failure);
//!   - optional `[BOOT-ADMISSION]` / queue lines if an operator explicitly runs the app under a
//!     dev-host admission wrapper.

/// Environment variable set on every SheepStation app boot so end-user Macs run uncapped (#39).
pub const UNLOCKED_BOOT_ENV: (&str, &str) = ("NS_SHEEP_BOOT_NO_TOKEN", "1");

/// Legacy exit status if a developer wrapper reports a bounded admission timeout.
pub const ADMISSION_TIMEOUT_EXIT_CODE: i32 = 76;

/// `EX_SOFTWARE` exit status recorded when the emulator fails closed during
/// an internal reset/runtime transition (for example #3512 `StartRuntime()`
/// failure on same-PID Restart).
pub const SOFTWARE_FAILURE_EXIT_CODE: i32 = 70;

/// Whether this launch is still queued behind another emulator run on this Mac.
///
/// `ss-slot-boot.sh` and `ns-boot-lock.sh` serialise boots host-wide: while another run holds the
/// machine-wide benchmark lease or the boot lock, the launcher prints one "waiting" line and then
/// sleeps without starting the emulator. The Console used to read that silence as a failed display
/// connection and said "Interactive display unavailable", which suggests something is broken when
/// the Mac is merely queued. `purpose` is the lock owner's `--purpose` text when the launcher
/// printed it; it is NOT an identity of the other run and is shown only as a hint.
///
/// #2979 adds what the `[BOOT-ADMISSION]` lines report: `reason` (`shared-cap`, `exclusive` or
/// `stale`), the wait bound and token cap, and `timed_out` once the launcher refused the start.
#[derive(Clone, Debug, Default, PartialEq, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LaunchQueueState {
    pub waiting: bool,
    pub purpose: Option<String>,
    pub reason: Option<String>,
    pub bound_s: Option<u32>,
    pub max: Option<u32>,
    pub timed_out: bool,
    /// Wall-clock ms (UNIX epoch) when this launch's bounded wait was first reported, so every
    /// Console -- including one opened late -- counts down from the same start. Wall clock, not
    /// a window's monotonic timer, because the reader thread and the windows are different
    /// processes' clocks; the front end clamps the result to `0..=bound_s`.
    pub waiting_since_ms: Option<u64>,
    /// The launcher exited before admission for another reason (not the bound, not Cancel).
    pub failed: bool,
    /// After admission, the emulator exited fail-closed with `EX_SOFTWARE` (exit 70, #3512)
    /// rather than stopping normally or hitting an uncaught crash signal.
    #[serde(default)]
    pub runtime_failed: bool,
    /// True when the `EX_SOFTWARE` failure was accompanied by a fatal same-PID Restart marker.
    #[serde(default)]
    pub restart_failed: bool,
    /// That exit's status, and the launcher's last line. The line is for diagnostics only (it
    /// can hold paths and pids): the front end never puts it in the Console copy or the
    /// Library banner; it stays in the Activity log and the Mac's log (fourth review).
    pub exit_code: Option<i32>,
    /// Set instead of `exit_code` when a signal ended the run, e.g. `signal 9 (SIGKILL)`.
    pub exit_signal: Option<String>,
    pub last_line: Option<String>,
    /// The engine refused to start because something else is using this Mac's disk: `mac`, `macos`,
    /// `self` or `unknown` (see [`disk_in_use_holder`]). Set from the log line as it arrives, not
    /// from the log tail, which is kept across runs and could hold an older run's refusal.
    #[serde(default)]
    pub disk_in_use: Option<String>,
    /// Set by the `state=admitted` line. After it, `[BOOT-ADMISSION]` lines are ignored (they can
    /// only come from a nested launcher or from guest output), and an exit with
    /// [`ADMISSION_TIMEOUT_EXIT_CODE`] is the payload's own status, not a refusal.
    #[serde(skip)]
    pub admitted: bool,
}

/// One parsed `[BOOT-ADMISSION]` line.
#[derive(Clone, Debug, PartialEq)]
pub enum AdmissionLine {
    Waiting { reason: String, bound_s: Option<u32>, max: Option<u32> },
    Admitted,
    Timeout { reason: String, bound_s: Option<u32> },
}

const REASONS: [&str; 3] = ["shared-cap", "exclusive", "stale"];

/// Parse a `[BOOT-ADMISSION]` line. Anchored at the start of the line, with a closed set of
/// states and reasons, so a reworded or foreign line is ignored rather than misread.
pub fn parse_admission_line(line: &str) -> Option<AdmissionLine> {
    let body = line.trim().strip_prefix("[BOOT-ADMISSION] ")?;
    let field = |key: &str| {
        body.split_whitespace()
            .find_map(|token| token.strip_prefix(key).and_then(|v| v.strip_prefix('=')))
    };
    let number = |key: &str| field(key).and_then(|v| v.parse::<u32>().ok());
    let reason = || field("reason").filter(|r| REASONS.contains(r)).map(str::to_string);
    match field("state")? {
        "waiting" => Some(AdmissionLine::Waiting {
            reason: reason()?,
            bound_s: number("bound_s"),
            max: number("max"),
        }),
        "admitted" => Some(AdmissionLine::Admitted),
        "timeout" => Some(AdmissionLine::Timeout { reason: reason()?, bound_s: number("bound_s") }),
        _ => None,
    }
}

/// The words the engine uses for what is using a busy disk (`SheepShaver/src/Unix/ata_image_open.cpp`).
const DISK_HOLDERS: [&str; 4] = ["mac", "macos", "self", "unknown"];

/// Who is using this Mac's disk, when `line` is the engine's `[ATA] IN-USE:` refusal, else `None`.
///
/// Anchored at the start of the line. A missing or new word is `unknown`: the refusal is certain,
/// only its cause is not, so the app then says "another program" instead of guessing.
pub fn disk_in_use_holder(line: &str) -> Option<&'static str> {
    let body = line.trim_start().strip_prefix("[ATA] IN-USE:")?;
    let word = body.trim_start().strip_prefix("holder=").and_then(|v| v.split_whitespace().next());
    Some(DISK_HOLDERS.into_iter().find(|known| word == Some(known)).unwrap_or("unknown"))
}

/// `Some(purpose)` when `line` is one of the launcher's human queue-wait announcements, else `None`.
///
/// Anchored on the two launchers' own `log()` prefixes so guest or emulator output that merely
/// mentions a lease cannot queue the UI. The strings are the exact ones printed by
/// `SheepShaver/tools/ss-slot-boot.sh` and `ns-boot-lock.sh`; a reworded launcher line degrades to
/// the old "connecting/unavailable" copy rather than to a wrong claim.
pub fn launch_queue_wait(line: &str) -> Option<Option<String>> {
    let line = line.trim();
    if let Some(body) = line.strip_prefix("ss-slot-boot: ") {
        let waiting = (body.starts_with("machine-wide benchmark lease is active (")
            && body.ends_with("waiting"))
            || (body.starts_with("--exclusive: an ns-boot-lock.sh exclusive run holds ")
                && body.ends_with("waiting"))
            || body == "--exclusive: waiting for running SheepShaver/QEMU processes to exit";
        return waiting.then_some(None);
    }
    let body = line.strip_prefix("ns-boot-lock: ")?;
    if !body.starts_with("waiting for ") {
        return None;
    }
    // ns-boot-lock prints the holder's owner file inline, one `key=value` per line joined by
    // spaces: "(held: pid=.. started=.. purpose=TEXT expires=..)" (older owners wrote `mode=`).
    // The purpose is free text that may contain spaces, so it ends at the next " key=" token.
    let purpose = body.split_once("purpose=").and_then(|(_, rest)| {
        let end = rest
            .match_indices(' ')
            .map(|(i, _)| i)
            .find(|&i| {
                let tail = &rest[i + 1..];
                tail.split_once('=').is_some_and(|(key, _)| {
                    !key.is_empty() && key.chars().all(|c| c.is_ascii_lowercase() || c == '_')
                })
            })
            .unwrap_or(rest.len());
        let text = rest[..end].trim().trim_end_matches(')').trim();
        (!text.is_empty()).then(|| text.to_string())
    });
    Some(purpose)
}

/// The queue state after the launcher printed `line`, or `None` when it is unchanged.
///
/// Before admission, `[BOOT-ADMISSION]` lines own the state; the older human wait lines (still
/// printed beside them, and the only report from ss-slot-boot.sh's own waits) mark a wait and
/// keep any reason already known. Any other line while waiting means the launcher moved on --
/// it prints nothing else while it sleeps -- so it clears the wait, as before #2979.
pub fn next_launch_queue(prev: &LaunchQueueState, line: &str, now_ms: u64) -> Option<LaunchQueueState> {
    // The engine is ending. Nothing it prints on the way out changes why.
    if prev.disk_in_use.is_some() {
        return None;
    }
    if let Some(holder) = disk_in_use_holder(line) {
        return Some(LaunchQueueState {
            disk_in_use: Some(holder.into()),
            admitted: prev.admitted,
            ..LaunchQueueState::default()
        });
    }
    if !prev.admitted {
        // #39: uncapped app boots (NS_SHEEP_BOOT_NO_TOKEN=1) bypass ns-boot-lock and do not
        // print `[BOOT-ADMISSION] state=admitted`. `ss-slot-boot: launching ` marks the exact
        // handoff from a wrapper launch to the emulator process, and `CONFIG-FP: ` marks the
        // direct Rust emulator launch crossing out of preflight/init into guest execution, so
        // pre-launch/startup failures still surface as "did not start" while post-launch
        // exit 70 (#3512) classifies cleanly.
        let trimmed = line.trim();
        if trimmed.starts_with("ss-slot-boot: launching ") || trimmed.starts_with("CONFIG-FP: ") {
            return Some(LaunchQueueState { admitted: true, ..Default::default() });
        }
        if let Some(event) = parse_admission_line(line) {
            return Some(match event {
                AdmissionLine::Waiting { reason, bound_s, max } => LaunchQueueState {
                    waiting: true,
                    purpose: prev.purpose.clone(),
                    reason: Some(reason),
                    bound_s,
                    max,
                    timed_out: false,
                    // A change of reason continues the same bounded wait.
                    waiting_since_ms: prev.waiting_since_ms.or(Some(now_ms)),
                    admitted: false,
                    ..LaunchQueueState::default()
                },
                AdmissionLine::Admitted => LaunchQueueState { admitted: true, ..Default::default() },
                AdmissionLine::Timeout { reason, bound_s } => LaunchQueueState {
                    waiting: false,
                    purpose: prev.purpose.clone(),
                    reason: Some(reason),
                    bound_s: bound_s.or(prev.bound_s),
                    max: prev.max,
                    timed_out: true,
                    waiting_since_ms: prev.waiting_since_ms,
                    admitted: false,
                    ..LaunchQueueState::default()
                },
            });
        }
    }
    if let Some(purpose) = launch_queue_wait(line) {
        return Some(LaunchQueueState {
            waiting: true,
            purpose: purpose.or_else(|| prev.purpose.clone()),
            ..prev.clone()
        });
    }
    prev.waiting.then(|| LaunchQueueState { admitted: prev.admitted, ..Default::default() })
}

/// Whether a stopped launch ended because its admission wait ran out: the launcher's timeout
/// line, or -- if that line was lost -- the timeout exit status from a run that was never
/// admitted. After admission the same status belongs to the payload and is NOT a refusal.
pub fn admission_timed_out(state: &LaunchQueueState, exit_code: Option<i32>) -> bool {
    state.timed_out || (!state.admitted && exit_code == Some(ADMISSION_TIMEOUT_EXIT_CODE))
}

/// Exit statuses that mean the user stopped the start (Cancel/Force Stop: the lock script's
/// TERM/INT trap exits 130; a TERM that reached a child may surface as 143).
pub const CANCEL_EXIT_CODES: [i32; 2] = [130, 143];

/// Whether a stderr line records a fail-closed same-PID Restart refusal (#3512).
pub fn is_restart_fatal_line(line: &str) -> bool {
    line.contains("[RESTART] FATAL:")
        || line.contains("[CUDA] authentic guest RESET refused:")
        || line.contains("[PMU] authentic guest RESET refused:")
}

/// What the Library/Console should say about a run that stopped, or `None` for an ordinary stop.
///
/// A bounded-wait timeout is reported as such. Any OTHER non-zero exit of a sheep-managed run
/// that never reported `state=admitted` or `ss-slot-boot: launching ` (a launcher error, a
/// refused launch, a crash of the wrapper) is a start that did not happen: it gets "did not
/// start" plus the launcher's last line, not a silent "stopped". End-user app boots run uncapped
/// (`NS_SHEEP_BOOT_NO_TOKEN=1`) and transition to admitted on `ss-slot-boot: launching `. Direct,
/// non-sheep launches print no admission lines and are never judged here. Cancel exits and a
/// clean 0 are ordinary stops. After admission, `EX_SOFTWARE` (exit 70, #3512) is surfaced as
/// a fail-closed software/restart stop rather than a silent normal quit. A disk that is in use
/// ([`LaunchQueueState::disk_in_use`]) ends with the same exit code but is a named refusal.
pub fn launch_refusal(
    state: &LaunchQueueState,
    exit_code: Option<i32>,
    managed_by_sheep: bool,
    last_line: Option<&str>,
) -> Option<LaunchQueueState> {
    if admission_timed_out(state, exit_code) {
        return Some(LaunchQueueState { waiting: false, timed_out: true, ..state.clone() });
    }
    let code = exit_code?;
    if !managed_by_sheep || code == 0 || CANCEL_EXIT_CODES.contains(&code) {
        return None;
    }
    let trimmed = last_line.map(|l| l.trim().chars().take(300).collect());
    // A busy disk stops the engine before the guest runs, so this is a start that did not happen
    // even when the slot launcher had already reported the engine as launched.
    if state.disk_in_use.is_some() && code == SOFTWARE_FAILURE_EXIT_CODE {
        return Some(LaunchQueueState {
            failed: true,
            disk_in_use: state.disk_in_use.clone(),
            exit_code: Some(code),
            last_line: trimmed,
            ..LaunchQueueState::default()
        });
    }
    if state.admitted {
        if code == SOFTWARE_FAILURE_EXIT_CODE {
            return Some(LaunchQueueState {
                runtime_failed: true,
                restart_failed: last_line.is_some_and(is_restart_fatal_line),
                exit_code: Some(code),
                last_line: trimmed,
                ..LaunchQueueState::default()
            });
        }
        return None;
    }
    Some(LaunchQueueState {
        failed: true,
        exit_code: Some(code),
        last_line: trimmed,
        ..LaunchQueueState::default()
    })
}

/// Evaluate a stopped run against both the last non-empty log line and any preceding lines
/// in the supervisor's recent `log_tail`, so teardown output (e.g. `[DUMP-DONE]`) printed
/// after `[RESTART] FATAL:` never hides the restart failure classification.
pub fn exit_report(
    state: &LaunchQueueState,
    exit_code: Option<i32>,
    managed_by_sheep: bool,
    log_tail: &[String],
) -> Option<LaunchQueueState> {
    let last_line = log_tail.iter().rev().find(|l| !l.trim().is_empty()).map(String::as_str);
    let mut report = launch_refusal(state, exit_code, managed_by_sheep, last_line)?;
    if report.runtime_failed && !report.restart_failed {
        report.restart_failed = log_tail.iter().rev().any(|l| is_restart_fatal_line(l));
    }
    Some(report)
}

/// `signal 9 (SIGKILL)`, or just the number for one without a name here.
pub fn describe_signal(signal: i32) -> String {
    let name = match signal {
        libc::SIGHUP => "SIGHUP",
        libc::SIGINT => "SIGINT",
        libc::SIGQUIT => "SIGQUIT",
        libc::SIGILL => "SIGILL",
        libc::SIGTRAP => "SIGTRAP",
        libc::SIGABRT => "SIGABRT",
        libc::SIGBUS => "SIGBUS",
        libc::SIGFPE => "SIGFPE",
        libc::SIGKILL => "SIGKILL",
        libc::SIGSEGV => "SIGSEGV",
        libc::SIGSYS => "SIGSYS",
        libc::SIGPIPE => "SIGPIPE",
        libc::SIGTERM => "SIGTERM",
        _ => return format!("signal {signal}"),
    };
    format!("signal {signal} ({name})")
}

/// Signals that ask the engine to do something, so none of them is a crash: Cancel and Force Stop
/// (TERM, INT, as in [`CANCEL_EXIT_CODES`]), Shut Down (USR1) and Restart (HUP). The app can send
/// them before the engine has installed its handlers, and their default action then ends it.
const REQUEST_SIGNALS: [i32; 4] = [libc::SIGTERM, libc::SIGINT, libc::SIGUSR1, libc::SIGHUP];

/// The [`exit_report`] for a run that a signal ended, which has no exit code to judge.
///
/// A wrapper used to turn such a death into exit `128 + n`; a directly launched engine does not.
/// [`REQUEST_SIGNALS`] end a run on request, and `force_stopped` covers the SIGKILL that Force
/// Stop itself sends. Bounded to a run that was never admitted, like every other
/// "did not start": this says nothing about a crash after the guest started.
pub fn signal_exit_report(
    state: &LaunchQueueState,
    signal: i32,
    managed_by_sheep: bool,
    force_stopped: bool,
    log_tail: &[String],
) -> Option<LaunchQueueState> {
    if !managed_by_sheep
        || state.admitted
        || force_stopped
        || REQUEST_SIGNALS.contains(&signal)
    {
        return None;
    }
    let last_line = log_tail.iter().rev().find(|l| !l.trim().is_empty());
    Some(LaunchQueueState {
        failed: true,
        exit_signal: Some(describe_signal(signal)),
        last_line: last_line.map(|l| l.trim().chars().take(300).collect()),
        ..LaunchQueueState::default()
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_signal_before_admission_is_a_named_failed_start() {
        let initial = LaunchQueueState::default();
        let tail = vec!["[ROM] loading".to_string(), String::new()];
        for (signal, name) in [
            (libc::SIGKILL, "signal 9 (SIGKILL)"),
            (libc::SIGSEGV, "signal 11 (SIGSEGV)"),
            (libc::SIGABRT, "signal 6 (SIGABRT)"),
        ] {
            let report = signal_exit_report(&initial, signal, true, false, &tail).unwrap();
            assert!(report.failed && !report.runtime_failed && !report.timed_out);
            assert_eq!(report.exit_code, None);
            assert_eq!(report.exit_signal.as_deref(), Some(name));
            assert_eq!(report.last_line.as_deref(), Some("[ROM] loading"));
            // The app's own Force Stop ends in SIGKILL when the engine ignores SIGTERM.
            assert_eq!(signal_exit_report(&initial, signal, true, true, &tail), None);
            assert_eq!(signal_exit_report(&initial, signal, false, false, &tail), None);
        }
        // Shut Down (USR1) and Restart (HUP) end an engine that has not installed handlers yet.
        for cancel in [libc::SIGTERM, libc::SIGINT, libc::SIGUSR1, libc::SIGHUP] {
            assert_eq!(signal_exit_report(&initial, cancel, true, false, &tail), None);
        }
        let admitted = run(&["[BOOT-ADMISSION] state=admitted waited_s=0"]);
        assert_eq!(signal_exit_report(&admitted, libc::SIGSEGV, true, false, &tail), None);
        assert_eq!(describe_signal(63), "signal 63");
    }

    fn run(lines: &[&str]) -> LaunchQueueState {
        let mut state = LaunchQueueState::default();
        for line in lines {
            if let Some(next) = next_launch_queue(&state, line, 1_000) {
                state = next;
            }
        }
        state
    }

    #[test]
    fn app_boot_env_opts_out_of_dev_host_token_cap() {
        assert_eq!(UNLOCKED_BOOT_ENV, ("NS_SHEEP_BOOT_NO_TOKEN", "1"));
        assert_eq!(ADMISSION_TIMEOUT_EXIT_CODE, 76);
    }

    #[test]
    fn slot_boot_launching_line_marks_uncapped_boot_as_admitted() {
        let launched = run(&[
            "sheep: NS_SHEEP_BOOT_NO_TOKEN=1 -- booting WITHOUT a shared boot token",
            "ss-slot-boot: acquired slot0",
            "ss-slot-boot: launching (timeout=0s label=siliconsheep) -> /tmp/boot.log",
        ]);
        assert!(launched.admitted && !launched.waiting && !launched.timed_out);
        let tail = vec![
            "[RESTART] FATAL: NewWorld producers failed to restart".to_string(),
            "[DUMP-DONE] exit=70".to_string(),
        ];
        let report = exit_report(&launched, Some(SOFTWARE_FAILURE_EXIT_CODE), true, &tail).unwrap();
        assert!(report.runtime_failed && report.restart_failed && !report.failed);

        // A failure before `ss-slot-boot: launching ` still reports as a pre-launch refusal.
        let pre_launch = run(&["ss-slot-boot: ERROR: missing ROM"]);
        assert!(!pre_launch.admitted);
        let refused = exit_report(&pre_launch, Some(2), true, &["ss-slot-boot: ERROR: missing ROM".into()]).unwrap();
        assert!(refused.failed && !refused.runtime_failed);
    }

    #[test]
    fn parses_the_launchers_admission_lines() {
        assert_eq!(
            parse_admission_line("[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=60 max=3"),
            Some(AdmissionLine::Waiting { reason: "shared-cap".into(), bound_s: Some(60), max: Some(3) })
        );
        assert_eq!(
            parse_admission_line("[BOOT-ADMISSION] state=waiting reason=exclusive bound_s=60 max=3"),
            Some(AdmissionLine::Waiting { reason: "exclusive".into(), bound_s: Some(60), max: Some(3) })
        );
        assert_eq!(parse_admission_line("[BOOT-ADMISSION] state=admitted waited_s=4"), Some(AdmissionLine::Admitted));
        assert_eq!(
            parse_admission_line("[BOOT-ADMISSION] state=admitted waited_s=0 via=parent"),
            Some(AdmissionLine::Admitted)
        );
        assert_eq!(
            parse_admission_line("[BOOT-ADMISSION] state=timeout reason=shared-cap waited_s=61 bound_s=60"),
            Some(AdmissionLine::Timeout { reason: "shared-cap".into(), bound_s: Some(60) })
        );
        // Unknown states/reasons, unanchored or human lines are not admission reports.
        assert_eq!(parse_admission_line("[BOOT-ADMISSION] state=waiting reason=bogus"), None);
        assert_eq!(parse_admission_line("[BOOT-ADMISSION] state=paused"), None);
        assert_eq!(parse_admission_line("guest: [BOOT-ADMISSION] state=timeout reason=exclusive"), None);
        assert_eq!(parse_admission_line("ns-boot-lock: timed out waiting for a shared boot token"), None);
    }

    #[test]
    fn waiting_then_admitted_clears_the_wait() {
        let waiting = run(&[
            "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=60 max=3",
            "ns-boot-lock: waiting for a shared boot token (max 3)",
        ]);
        assert!(waiting.waiting && !waiting.timed_out);
        // The human line that follows keeps the machine reason.
        assert_eq!(waiting.reason.as_deref(), Some("shared-cap"));
        assert_eq!((waiting.bound_s, waiting.max), (Some(60), Some(3)));
        let admitted = run(&[
            "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=60 max=3",
            "ns-boot-lock: shared token 0 of 3 acquired (sheep boot --profile p)",
            "[BOOT-ADMISSION] state=admitted waited_s=9",
        ]);
        assert!(!admitted.waiting && !admitted.timed_out && admitted.admitted);
    }

    #[test]
    fn a_change_of_reason_is_reported() {
        let state = run(&[
            "[BOOT-ADMISSION] state=waiting reason=stale bound_s=60 max=3",
            "[BOOT-ADMISSION] state=waiting reason=exclusive bound_s=60 max=3",
        ]);
        assert_eq!(state.reason.as_deref(), Some("exclusive"));
        assert!(state.waiting);
    }

    #[test]
    fn timeout_line_marks_the_launch_timed_out_not_waiting() {
        let state = run(&[
            "[BOOT-ADMISSION] state=waiting reason=exclusive bound_s=60 max=3",
            "ns-boot-lock: waiting for a shared boot token (max 3)",
            "[BOOT-ADMISSION] state=timeout reason=exclusive waited_s=60 bound_s=60",
            "ns-boot-lock: timed out waiting for a shared boot token",
            "exclusive /tmp/ns-boot-lock: LIVE",
        ]);
        assert!(state.timed_out && !state.waiting);
        assert_eq!(state.reason.as_deref(), Some("exclusive"));
        assert!(admission_timed_out(&state, Some(ADMISSION_TIMEOUT_EXIT_CODE)));
        // The line alone decides, whatever the exit status.
        assert!(admission_timed_out(&state, Some(1)));
    }

    #[test]
    fn stale_wait_and_timeout_keep_their_reason_and_start_time() {
        let mut state = LaunchQueueState::default();
        state = next_launch_queue(&state, "[BOOT-ADMISSION] state=waiting reason=stale bound_s=60 max=3", 5_000).unwrap();
        assert_eq!((state.reason.as_deref(), state.waiting_since_ms), (Some("stale"), Some(5_000)));
        // A later waiting line (another reason) does not restart the countdown.
        state = next_launch_queue(&state, "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=60 max=3", 9_000).unwrap();
        assert_eq!(state.waiting_since_ms, Some(5_000));
        state = next_launch_queue(&state, "[BOOT-ADMISSION] state=waiting reason=stale bound_s=60 max=3", 9_500).unwrap();
        state = next_launch_queue(&state, "[BOOT-ADMISSION] state=timeout reason=stale waited_s=60 bound_s=60", 65_000).unwrap();
        assert!(state.timed_out && !state.waiting);
        assert_eq!(state.reason.as_deref(), Some("stale"));
        assert!(admission_timed_out(&state, Some(ADMISSION_TIMEOUT_EXIT_CODE)));
    }

    #[test]
    fn an_unexpected_launcher_exit_before_admission_is_a_named_refusal() {
        let never = LaunchQueueState::default();
        let line = "ns-boot-lock: ERROR: strict mkdir failed for shared token /tmp/x (status 0)";
        let refused = launch_refusal(&never, Some(2), true, Some(line)).unwrap();
        assert!(refused.failed && !refused.timed_out);
        assert_eq!(refused.exit_code, Some(2));
        assert_eq!(refused.last_line.as_deref(), Some(line));
        // The bound is still reported as a timeout, not a generic failure.
        assert!(launch_refusal(&never, Some(ADMISSION_TIMEOUT_EXIT_CODE), true, None).unwrap().timed_out);
        // Ordinary stops: clean exit, Cancel, a run that was admitted, a non-sheep launch, a signal.
        assert_eq!(launch_refusal(&never, Some(0), true, None), None);
        assert_eq!(launch_refusal(&never, Some(130), true, None), None);
        assert_eq!(launch_refusal(&never, Some(143), true, None), None);
        let admitted = LaunchQueueState { admitted: true, ..Default::default() };
        assert_eq!(launch_refusal(&admitted, Some(2), true, Some(line)), None);
        assert_eq!(launch_refusal(&never, Some(2), false, Some(line)), None);
        assert_eq!(launch_refusal(&never, None, true, Some(line)), None);
    }

    #[test]
    fn post_admission_exit_70_surfaces_as_runtime_or_restart_failure() {
        let admitted = run(&["[BOOT-ADMISSION] state=admitted waited_s=0"]);
        let tail = vec![
            "[RESTART] FATAL: NewWorld producers failed to restart".to_string(),
            "[DUMP-DONE] exit=70".to_string(),
        ];
        let report = exit_report(&admitted, Some(SOFTWARE_FAILURE_EXIT_CODE), true, &tail).unwrap();
        assert!(!report.failed);
        assert!(!report.timed_out);
        assert!(report.runtime_failed);
        assert!(report.restart_failed);
        assert_eq!(report.exit_code, Some(70));
        assert_eq!(report.last_line.as_deref(), Some("[DUMP-DONE] exit=70"));

        // Non-restart EX_SOFTWARE (e.g. host remap failure) still surfaces cleanly.
        let generic = exit_report(
            &admitted,
            Some(SOFTWARE_FAILURE_EXIT_CODE),
            true,
            &["fatal host remap error".to_string()],
        )
        .unwrap();
        assert!(generic.runtime_failed);
        assert!(!generic.restart_failed);
        assert!(!generic.failed);

        // Clean stops and Force Stop / Cancel stay None even with restart lines in tail.
        assert_eq!(exit_report(&admitted, Some(0), true, &tail), None);
        assert_eq!(exit_report(&admitted, Some(130), true, &tail), None);
        assert_eq!(exit_report(&admitted, Some(143), true, &tail), None);
    }

    /// The log of the refused Mac in the guest check of PR 402, shortened. The engine then printed
    /// about 120 more lines, ending with its settings, so the last line says nothing useful.
    fn refused_log(holder: &str) -> Vec<String> {
        let mut log = vec![
            "[MACHINE] profile=newworld mmio_bus=yes".to_string(),
            format!(
                "[ATA] IN-USE: holder={holder} cannot open disk image '/Volumes/a holder=mac/x.dsk': \
                 another Mac is using it. Shut that Mac down, then start this Mac again."
            ),
            "[S1-LOWMEM] REPORT mode=off verifies=0".to_string(),
        ];
        log.extend((0..250).map(|n| format!("[XLATE] REPORT line {n}")));
        log.push("  vncport = 5901".into());
        log
    }

    #[test]
    fn a_busy_disk_is_a_named_refusal_that_says_who_is_using_it() {
        for (word, holder) in [
            ("mac", "mac"),
            ("macos", "macos"),
            ("self", "self"),
            ("unknown", "unknown"),
            ("something-new", "unknown"),
            ("", "unknown"),
        ] {
            let log = refused_log(word);
            // Direct engine launch, and the slot launcher, which reports the launch first.
            for launcher in [&[][..], &["ss-slot-boot: launching (label=x) -> /tmp/boot.log"][..]] {
                let mut lines = launcher.to_vec();
                lines.extend(log.iter().map(String::as_str));
                let state = run(&lines);
                let tail = &log[log.len() - 200..]; // the app keeps this many lines
                let report = exit_report(&state, Some(SOFTWARE_FAILURE_EXIT_CODE), true, tail).unwrap();
                assert_eq!(report.disk_in_use.as_deref(), Some(holder));
                assert!(report.failed && !report.runtime_failed && !report.timed_out);
                // Cancel, and any other ending, is not blamed on the disk.
                assert_eq!(exit_report(&state, Some(143), true, tail), None);
                for code in [0, 1] {
                    let other = exit_report(&state, Some(code), true, tail);
                    assert!(other.map_or(true, |r| r.disk_in_use.is_none()));
                }
            }
        }
    }

    #[test]
    fn nothing_after_a_busy_disk_line_replaces_the_reason() {
        let refused = run(&["[ATA] IN-USE: holder=macos cannot open disk image '/x'"]);
        for line in [
            "CONFIG-FP: rom=v02.28",
            "ss-slot-boot: launching (label=x) -> /tmp/boot.log",
            "[BOOT-ADMISSION] state=admitted waited_s=0",
            "[ATA] IN-USE: holder=unknown cannot open disk image '/y'",
            "any other line",
        ] {
            assert_eq!(next_launch_queue(&refused, line, 5), None, "{line}");
        }
    }

    #[test]
    fn only_the_engines_own_line_reports_a_busy_disk() {
        for line in [
            "guest: [ATA] IN-USE: holder=mac",
            "[ATA] backend: /tmp/IN-USE holder=mac (4194304 sectors, read-write)",
            "[ATA] NOTE: the volume holding '/x' does not support file locks (errno=45)",
        ] {
            assert_eq!(disk_in_use_holder(line), None, "{line}");
        }
        // An older run's refusal is still in the log tail. It must not explain this run's stop.
        let tail = refused_log("mac");
        let report = exit_report(&LaunchQueueState::default(), Some(70), true, &tail).unwrap();
        assert!(report.failed && report.disk_in_use.is_none());
    }

    #[test]
    fn exit_status_maps_to_timeout_only_before_admission() {
        let never_admitted = LaunchQueueState::default();
        assert!(admission_timed_out(&never_admitted, Some(ADMISSION_TIMEOUT_EXIT_CODE)));
        assert!(!admission_timed_out(&never_admitted, Some(1)));
        assert!(!admission_timed_out(&never_admitted, Some(0)));
        assert!(!admission_timed_out(&never_admitted, None));
        let admitted = run(&["[BOOT-ADMISSION] state=admitted waited_s=0"]);
        assert!(!admission_timed_out(&admitted, Some(ADMISSION_TIMEOUT_EXIT_CODE)));
    }

    #[test]
    fn admission_lines_after_admission_are_ignored() {
        // Guest output or a nested launcher cannot re-queue or fail a running Mac.
        let state = run(&[
            "[BOOT-ADMISSION] state=admitted waited_s=0",
            "[BOOT-ADMISSION] state=timeout reason=shared-cap waited_s=60 bound_s=60",
            "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=60 max=3",
        ]);
        assert!(!state.timed_out && !state.waiting && state.admitted);
    }

    #[test]
    fn unrelated_lines_change_nothing_unless_waiting() {
        let idle = LaunchQueueState::default();
        assert_eq!(next_launch_queue(&idle, "[HB 1.0s] blocks=1", 0), None);
        let waiting = run(&["ns-boot-lock: waiting for a shared boot token (max 3)"]);
        assert!(waiting.waiting);
        let cleared = next_launch_queue(&waiting, "ss-slot-boot: slot 2 acquired", 0).unwrap();
        assert!(!cleared.waiting);
    }

    /// Dogfood item 5: only the launchers' own queue-wait lines mark a launch as queued.
    #[test]
    fn launch_queue_wait_reads_the_launchers_own_lines() {
        use super::launch_queue_wait as w;
        assert_eq!(
            w("ss-slot-boot: machine-wide benchmark lease is active (owner=4242) — waiting"),
            Some(None)
        );
        assert_eq!(
            w("ss-slot-boot: --exclusive: an ns-boot-lock.sh exclusive run holds /tmp/ns-boot-lock -- waiting"),
            Some(None)
        );
        assert_eq!(
            w("ss-slot-boot: --exclusive: waiting for running SheepShaver/QEMU processes to exit"),
            Some(None)
        );
        assert_eq!(w("ns-boot-lock: waiting for a shared boot token (max 3)"), Some(None));
        assert_eq!(
            w("ns-boot-lock: waiting for /tmp/ns-boot-lock (held: pid=7 started=2026-10-26T01:02:03Z purpose=golden e2e run mode=exclusive )"),
            Some(Some("golden e2e run".to_string()))
        );
        // Verbatim from a live ns-boot-lock wait on 2026-10-26 (owner file has `expires=`).
        assert_eq!(
            w("ns-boot-lock: waiting for /tmp/ns-boot-lock (held: pid=76701 started=2026-10-26T11:20:47+01:00 purpose=tools/gates.sh golden: SheepStation multi-lifecycle journey expires=2026-10-26T12:50:47+01:00 )"),
            Some(Some("tools/gates.sh golden: SheepStation multi-lifecycle journey".to_string()))
        );
        // Proceeding, unrelated, or spoofed lines do not queue the UI.
        assert_eq!(w("ss-slot-boot: --exclusive: acquired machine-wide lease /tmp/x (owner=1)"), None);
        assert_eq!(w("ss-slot-boot: stale machine-wide benchmark lease (owner=1) and no emulator remains — reclaiming"), None);
        assert_eq!(w("[GUEST] machine-wide benchmark lease is active (owner=1) — waiting"), None);
        assert_eq!(w("ns-boot-lock: timed out waiting for a shared boot token"), None);
    }

    #[test]
    fn immediate_direct_launch_exit_1_or_2_before_admission_surfaces_did_not_start() {
        let initial = LaunchQueueState::default();
        assert!(!initial.admitted);

        for code in [1, 2] {
            let silent = exit_report(&initial, Some(code), true, &[]).unwrap();
            assert!(silent.failed && !silent.runtime_failed && !silent.timed_out);
            assert_eq!(silent.exit_code, Some(code));
            assert_eq!(silent.last_line, None);

            let with_reason = exit_report(
                &initial,
                Some(code),
                true,
                &["[ARCHITECTURE] REFUSED architecture=newclassic".to_string()],
            )
            .unwrap();
            assert!(with_reason.failed && !with_reason.runtime_failed);
            assert_eq!(with_reason.exit_code, Some(code));
            assert_eq!(
                with_reason.last_line.as_deref(),
                Some("[ARCHITECTURE] REFUSED architecture=newclassic")
            );
        }

        // Direct emulator admission (`CONFIG-FP: ...`) transitions admitted=true so later
        // exit 70 is classified as runtime_failed and normal non-zero exits do not claim
        // "did not start".
        let admitted = run(&[
            "ns-boot-lock: waiting for /tmp/ns-boot-lock (held: pid=12 started=2026-10-26T01:02:03Z purpose=bench expires=2026-10-26T02:02:03Z)",
            "ss-slot-boot: machine-wide benchmark lease is active (owner=12) — waiting",
            "CONFIG-FP: gates=(none) engine=jit kdp=live profile=newworld-native-product-v0228",
        ]);
        assert!(admitted.admitted && !admitted.waiting);
        assert_eq!(exit_report(&admitted, Some(1), true, &[]), None);
        let sw = exit_report(&admitted, Some(SOFTWARE_FAILURE_EXIT_CODE), true, &[]).unwrap();
        assert!(sw.runtime_failed && !sw.failed);
    }
}
