//! Progress-aware wait policy and in-band scanner for authentic guest Shut Down.
//!
//! Clean-room port of `SheepShaver/e2e/sse2e/shutdown_wait.py` (#2502).

use std::collections::HashSet;

pub const SCHEMA: &str = "shutdown-wait/1";
pub const PROGRESS_WINDOW_S: f64 = 60.0;
pub const EXTENSION_STEP_S: f64 = 30.0;
pub const PROGRESS_CAP_S: f64 = 300.0;
pub const LOAD5_CONFOUND_THRESHOLD: f64 = 4.0;
pub const CAP_ENV: &str = "NS_E2E_SHUTDOWN_PROGRESS_CAP_S";

pub const LOAD_CONFOUNDED: &str = "load-confounded shutdown";
pub const TIMEOUT_TEXT: &str = "authentic guest shutdown timed out";

const PHASES: &[(&str, &str)] = &[
    ("keyUp", "[BOOT] Power key up"),
    ("modalCandidate", "[BOOT] modal candidate"),
    ("actionReady", "[BOOT] action control ready"),
    ("confirmSent", "[BOOT] confirming stable"),
    ("resent", "[BOOT] dialog still modal"),
    ("dialogLost", "[BOOT] Shut Down dialog disappeared"),
    ("dialogCleared", "[BOOT] dialog cleared"),
    ("acknowledged", "[CUDA] authentic guest"),
    ("acknowledged", "[PMU] authentic guest"),
];

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct WaitPolicy {
    pub base_s: f64,
    pub step_s: f64,
    pub cap_s: f64,
    pub window_s: f64,
    pub load5_threshold: f64,
}

impl WaitPolicy {
    pub fn for_base(base_s: f64) -> Self {
        Self::for_base_with(base_s, std::env::var(CAP_ENV).ok().as_deref())
            .unwrap_or_else(|_| Self {
                base_s,
                step_s: EXTENSION_STEP_S,
                cap_s: base_s.max(PROGRESS_CAP_S),
                window_s: PROGRESS_WINDOW_S,
                load5_threshold: LOAD5_CONFOUND_THRESHOLD,
            })
    }

    pub fn for_base_with(base_s: f64, raw_cap: Option<&str>) -> Result<Self, String> {
        let mut cap = PROGRESS_CAP_S;
        if let Some(raw) = raw_cap {
            let trimmed = raw.trim();
            if !trimmed.is_empty() {
                let parsed: f64 = trimmed
                    .parse()
                    .map_err(|_| format!("{CAP_ENV}={raw:?} is not a number of seconds"))?;
                if parsed.is_nan() || parsed < 0.0 {
                    return Err(format!(
                        "{CAP_ENV}={raw:?} must be a non-negative number of seconds"
                    ));
                }
                cap = parsed;
            }
        }
        Ok(Self {
            base_s,
            step_s: EXTENSION_STEP_S,
            cap_s: base_s.max(cap),
            window_s: PROGRESS_WINDOW_S,
            load5_threshold: LOAD5_CONFOUND_THRESHOLD,
        })
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct ProgressEvent {
    pub kind: String,
    pub detail: String,
    pub t: f64,
}

#[derive(Debug, Default)]
pub struct ProgressScanner {
    partial: String,
    pub armed: bool,
    pub request_kind: Option<String>,
    phases: HashSet<&'static str>,
    apps: HashSet<(String, String, String)>,
    pub regions: usize,
    pub confirmed: bool,
    pub acknowledged: bool,
    pub last_hb_cpu_percent: Option<u32>,
    pub receipts: Vec<String>,
}

impl ProgressScanner {
    pub fn feed(&mut self, text: &str, now: f64) -> Vec<ProgressEvent> {
        let combined = format!("{}{}", self.partial, text);
        let mut parts: Vec<&str> = combined.split('\n').collect();
        self.partial = parts.pop().unwrap_or("").to_string();
        let mut events = Vec::new();
        for raw_line in parts {
            let line = raw_line.trim_end_matches('\r');
            if let Some(mut ev) = self.scan_line(line) {
                ev.t = now;
                events.push(ev);
            }
        }
        events
    }

    fn scan_line(&mut self, line: &str) -> Option<ProgressEvent> {
        if !self.armed {
            if let Some(rest) = line.strip_prefix("[BOOT] host ") {
                if rest.starts_with("shutdown requested") {
                    self.armed = true;
                    self.request_kind = Some("shutdown".to_string());
                } else if rest.starts_with("restart requested") {
                    self.armed = true;
                    self.request_kind = Some("restart".to_string());
                }
            }
            return None;
        }
        if line.starts_with("[HB ") {
            if let Some(idx) = line.find("cpu=") {
                let tail = &line[idx + 4..];
                if let Some(pct_end) = tail.find('%') {
                    if let Ok(pct) = tail[..pct_end].parse::<u32>() {
                        self.last_hb_cpu_percent = Some(pct);
                    }
                }
            }
            return None;
        }
        if line.starts_with("[POWER-RECEIPT] when=") {
            if self.receipts.len() < 16 {
                let truncated: String = line.chars().take(400).collect();
                self.receipts.push(truncated);
            }
            return None;
        }
        if let Some(region) = parse_jit_region(line) {
            self.regions += 1;
            return Some(ProgressEvent {
                kind: "region".to_string(),
                detail: region.to_ascii_lowercase(),
                t: 0.0,
            });
        }
        for &(name, prefix) in PHASES {
            if line.starts_with(prefix) {
                if name == "acknowledged" && !line.contains("acknowledged") {
                    return None;
                }
                if name == "confirmSent" {
                    self.confirmed = true;
                }
                if name == "acknowledged" {
                    self.acknowledged = true;
                }
                if !self.phases.insert(name) {
                    return None;
                }
                return Some(ProgressEvent {
                    kind: "phase".to_string(),
                    detail: name.to_string(),
                    t: 0.0,
                });
            }
        }
        if let Some((app, modal, title)) = parse_app_line(line) {
            let key = (app, modal, title);
            if !self.apps.insert(key.clone()) {
                return None;
            }
            let detail: String = format!("{}|modal={}|{}", key.0, key.1, key.2)
                .chars()
                .take(120)
                .collect();
            return Some(ProgressEvent {
                kind: "app".to_string(),
                detail,
                t: 0.0,
            });
        }
        None
    }
}

fn parse_jit_region(line: &str) -> Option<&str> {
    let rest = line.strip_prefix("[JIT ")?;
    let s_end = rest.find("s] first compile in 64KB region ")?;
    let time_part = &rest[..s_end];
    if time_part.is_empty() || !time_part.bytes().all(|b| b.is_ascii_digit() || b == b'.') {
        return None;
    }
    let hex_part = &rest[s_end + "s] first compile in 64KB region ".len()..];
    let hex = hex_part.get(..8)?;
    if hex.bytes().all(|b| b.is_ascii_hexdigit()) {
        Some(hex)
    } else {
        None
    }
}

fn parse_app_line(line: &str) -> Option<(String, String, String)> {
    let rest = line.strip_prefix("[APP] frontApp='")?;
    let app_end = rest.find('\'')?;
    let app = &rest[..app_end];
    let after_app = &rest[app_end + 1..];
    let modal_rest = after_app.strip_prefix(" modal=")?;
    let modal_end = modal_rest.find(' ')?;
    let modal = &modal_rest[..modal_end];
    if modal.is_empty() || !modal.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let after_modal = &modal_rest[modal_end + 1..];
    let title_idx = after_modal.find(" title='")?;
    let title_rest = &after_modal[title_idx + " title='".len()..];
    let title_end = title_rest.find('\'')?;
    Some((
        app.to_string(),
        modal.to_string(),
        title_rest[..title_end].to_string(),
    ))
}

pub fn next_deadline(
    policy: WaitPolicy,
    deadline_s: f64,
    elapsed_s: f64,
    since_progress_s: f64,
) -> Option<f64> {
    if since_progress_s > policy.window_s || deadline_s >= policy.cap_s {
        return None;
    }
    Some((deadline_s.max(elapsed_s) + policy.step_s).min(policy.cap_s))
}

pub fn classify_expiry(
    policy: WaitPolicy,
    since_progress_s: f64,
    load5: Option<f64>,
) -> (&'static str, String) {
    if since_progress_s > policy.window_s {
        if since_progress_s.is_infinite() {
            return (
                "FAIL",
                format!(
                    "shutdown stalled: no in-band progress after the request (window {:.0} s)",
                    policy.window_s
                ),
            );
        }
        return (
            "FAIL",
            format!(
                "shutdown stalled: no in-band progress for {since_progress_s:.0} s (window {:.0} s)",
                policy.window_s
            ),
        );
    }
    let Some(load5) = load5 else {
        return (
            "FAIL",
            "slow shutdown: in-band progress continued to the cap but host load was unreadable (missing evidence is not a quiet host)".into(),
        );
    };
    if load5 > policy.load5_threshold {
        return (
            "UNMEASURED",
            format!(
                "{LOAD_CONFOUNDED}: in-band progress continued to the {:.0} s cap at load5={load5:.2} > {}",
                policy.cap_s, policy.load5_threshold
            ),
        );
    }
    (
        "FAIL",
        format!(
            "slow shutdown: in-band progress continued to the {:.0} s cap on a host at load5={load5:.2} <= {}",
            policy.cap_s, policy.load5_threshold
        ),
    )
}

#[cfg(unix)]
pub fn read_loadavg() -> Option<(f64, f64)> {
    let mut avg = [0.0f64; 3];
    let n = unsafe { libc::getloadavg(avg.as_mut_ptr(), 3) };
    if n >= 2 {
        Some((avg[0], avg[1]))
    } else {
        None
    }
}

#[cfg(not(unix))]
pub fn read_loadavg() -> Option<(f64, f64)> {
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn policy_validates_cap_env() {
        let p = WaitPolicy::for_base_with(90.0, None).unwrap();
        assert_eq!(p.cap_s, 300.0);
        let p_low = WaitPolicy::for_base_with(90.0, Some("45")).unwrap();
        assert_eq!(p_low.cap_s, 90.0);
        assert!(WaitPolicy::for_base_with(90.0, Some("bogus")).is_err());
        assert!(WaitPolicy::for_base_with(90.0, Some("-1")).is_err());
    }

    #[test]
    fn scanner_tracks_phases_regions_and_deduplicates_apps() {
        let mut s = ProgressScanner::default();
        assert!(s.feed("[JIT 1.0s] first compile in 64KB region 00001234\n", 1.0).is_empty());
        assert!(s.feed("[BOOT] host shutdown requested\n", 2.0).is_empty());
        assert!(s.armed);
        let evs = s.feed(
            "[BOOT] Power key up\n\
             [BOOT] confirming stable\n\
             [JIT 2.5s] first compile in 64KB region 0000ABCD\n\
             [APP] frontApp='Finder' modal=0 win=0x1 title=''\n\
             [APP] frontApp='Finder' modal=0 win=0x2 title=''\n\
             [HB 1m] cpu=27%\n",
            3.0,
        );
        assert_eq!(evs.len(), 4); // 2 phases + 1 region + 1 unique app
        assert_eq!(s.regions, 1);
        assert!(s.confirmed);
        assert_eq!(s.last_hb_cpu_percent, Some(27));
    }

    #[test]
    fn expiry_classification_respects_progress_and_load_threshold() {
        let p = WaitPolicy::for_base_with(90.0, Some("300")).unwrap();
        assert_eq!(classify_expiry(p, 70.0, Some(8.0)).0, "FAIL");
        assert_eq!(classify_expiry(p, f64::INFINITY, Some(8.0)).0, "FAIL");
        assert_eq!(classify_expiry(p, 10.0, None).0, "FAIL");
        assert_eq!(classify_expiry(p, 10.0, Some(2.5)).0, "FAIL");
        assert_eq!(classify_expiry(p, 10.0, Some(5.5)).0, "UNMEASURED");
        assert_eq!(next_deadline(p, 90.0, 90.0, 15.0), Some(120.0));
        assert_eq!(next_deadline(p, 300.0, 300.0, 15.0), None);
    }
}
