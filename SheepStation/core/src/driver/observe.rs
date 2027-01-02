//! What a series of snapshots shows: whether a wait is over, and what a gesture changed.
//!
//! The caller takes the snapshots. `waits` in `ui-lookup-contract-v1` holds the window rules to
//! those of `uidump.py`.

use super::lookup::{
    name_of, names_match, resolve_control, resolve_menu_target, window_identity, ControlTarget,
    PopupTarget,
};
use serde_json::Value;

/// One snapshot can miss a window while the guest changes its window list.
const ABSENCE_SAMPLES: u32 = 2;

/// Only a qualified snapshot is known to show the front application, not a background one.
fn is_foreground(snapshot: &Value) -> bool {
    snapshot["uiOwnership"]["status"] == "QUALIFIED"
}

/// Admits snapshots of the front application that are newer than the last one admitted. The
/// freshness rule is that of `finder.py`: another nonce, and guest ticks that did not go back.
#[derive(Debug, Default)]
pub struct Fresh {
    last: Option<(String, i64)>,
}

impl Fresh {
    pub fn after(snapshot: &Value) -> Self {
        Self { last: Self::stamp(snapshot) }
    }

    fn stamp(snapshot: &Value) -> Option<(String, i64)> {
        let nonce = snapshot["nonce"].as_str().filter(|n| !n.is_empty())?;
        Some((nonce.to_string(), snapshot["ticks"].as_i64()?))
    }

    pub fn admit<'a>(&mut self, snapshot: Option<&'a Value>) -> Option<&'a Value> {
        let snapshot = snapshot.filter(|s| is_foreground(s))?;
        let new = Self::stamp(snapshot)?;
        if self.last.as_ref().is_some_and(|last| new.0 == last.0 || new.1 < last.1) {
            return None;
        }
        self.last = Some(new);
        Some(snapshot)
    }
}

/// Something to wait for in the front application.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Condition {
    WindowPresent { title: String },
    WindowAbsent { title: String },
    /// The item is there and marked enabled. The mark can be out of date until the menu opens, and
    /// a wait must not open menus.
    MenuReady { menu: String, item: String, submenu_item: Option<String> },
    /// `click_control` would accept the control.
    ControlActionable { title: String, window: Option<String> },
}

impl Condition {
    pub const NAMES: [&'static str; 4] =
        ["window_present", "window_absent", "menu_ready", "control_actionable"];

    /// `None` when the snapshot cannot tell.
    fn holds(&self, snapshot: &Value) -> Option<bool> {
        match self {
            Self::WindowPresent { title } => window_listed(snapshot, title),
            Self::WindowAbsent { title } => {
                // An empty list also turns up in passing, so it proves nothing.
                if snapshot["windows"].as_array()?.is_empty() {
                    return None;
                }
                window_listed(snapshot, title).map(|listed| !listed)
            }
            Self::MenuReady { menu, item, submenu_item } => {
                Some(resolve_menu_target(snapshot, menu, item, submenu_item.as_deref()).is_ok())
            }
            Self::ControlActionable { title, window } => {
                Some(resolve_control(snapshot, title, window.as_deref()).is_ok())
            }
        }
    }
}

/// Whether a visible window has this title. `None` if one that could not be read might.
fn window_listed(snapshot: &Value, title: &str) -> Option<bool> {
    let mut unread = false;
    for window in snapshot["windows"].as_array()?.iter().filter(|w| w["visible"] == true) {
        if names_match(name_of(window), title) {
            return if window["suspect"] == true { None } else { Some(true) };
        }
        unread |= window["suspect"] == true && name_of(window).is_empty();
    }
    (!unread).then_some(false)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Progress {
    Met,
    /// It holds, but another snapshot must agree.
    Confirming,
    NotMet,
    Unreadable,
}

/// Three matching samples leave room for a redraw after a window first appears.
/// A quiet display alone cannot establish that the command succeeded.
#[derive(Default)]
pub(crate) struct FrameStability {
    last: Option<String>,
    streak: u32,
}

impl FrameStability {
    /// The caller checks that the capture is fresh and from the same display.
    /// A known starting image (for example a blank window) never counts.
    pub(crate) fn look(&mut self, signature: String, since: Option<&str>) -> Progress {
        if since == Some(&signature) {
            *self = Self::default();
            return Progress::NotMet;
        }
        if self.last.as_ref() != Some(&signature) {
            let first = self.last.is_none();
            self.last = Some(signature);
            self.streak = 1;
            // A change ends a single check, but starts a new streak on a timed wait.
            return if first { Progress::Confirming } else { Progress::NotMet };
        }
        self.streak += 1;
        if self.streak >= 3 { Progress::Met } else { Progress::Confirming }
    }
}

pub struct Wait {
    condition: Condition,
    fresh: Fresh,
    streak: u32,
}

impl Wait {
    pub fn new(condition: Condition) -> Self {
        Self { condition, fresh: Fresh::default(), streak: 0 }
    }

    /// Take the next snapshot into account; `None` if there was none to be had.
    pub fn look(&mut self, snapshot: Option<&Value>) -> Progress {
        let holds = self.fresh.admit(snapshot).and_then(|s| self.condition.holds(s));
        if holds != Some(true) {
            self.streak = 0;
            return if holds.is_none() { Progress::Unreadable } else { Progress::NotMet };
        }
        self.streak += 1;
        let absence = matches!(self.condition, Condition::WindowAbsent { .. });
        if absence && self.streak < ABSENCE_SAMPLES {
            Progress::Confirming
        } else {
            Progress::Met
        }
    }
}

/// What the snapshots around a gesture say about its effect.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Effect {
    /// The one change this gesture is for was seen.
    Observed,
    /// What should have changed could be read, and had not.
    NotObserved,
    Unknown,
}

impl Effect {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Observed => "observed",
            Self::NotObserved => "not-observed",
            Self::Unknown => "unknown",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Judgement {
    pub effect: Effect,
    pub evidence: &'static str,
    /// Later snapshots will not say more.
    pub settled: bool,
}

fn settled(effect: Effect, evidence: &'static str) -> Judgement {
    Judgement { effect, evidence, settled: true }
}

fn so_far(effect: Effect, evidence: &'static str) -> Judgement {
    Judgement { effect, evidence, settled: false }
}

/// `None` when the front window could not be read; null when there is none.
fn front_window_identity(snapshot: &Value) -> Option<Value> {
    let front = snapshot["frontWindowIndex"].as_i64()?;
    if front < 0 {
        return Some(Value::Null);
    }
    let window = snapshot["windows"].as_array()?.iter().find(|w| w["index"] == front)?;
    (window["suspect"] != true).then(|| window_identity(window))
}

/// A command can do anything, and windows also come and go by themselves. So the effect stays
/// unknown even when something changed.
pub fn menu_effect(before: &Value, after: &Value) -> Judgement {
    match (front_window_identity(before), front_window_identity(after)) {
        (Some(before), Some(after)) if before != after => {
            settled(Effect::Unknown, "front-window-changed")
        }
        (Some(_), Some(_)) => so_far(Effect::Unknown, "no-change-seen"),
        _ => so_far(Effect::Unknown, "ui-unreadable"),
    }
}

/// The control is not where it was. Its window may only be in the middle of redrawing.
fn target_not_found(before: &Value, after: &Value) -> Judgement {
    match menu_effect(before, after) {
        Judgement { evidence: "no-change-seen", .. } => {
            so_far(Effect::Unknown, "target-not-found")
        }
        change => Judgement { settled: false, ..change },
    }
}

pub fn popup_effect(target: &PopupTarget, before: &Value, after: &Value) -> Judgement {
    let popup = |snapshot| {
        target.control.find_in(snapshot).map(|i| &i["popup"]).filter(|p| p["state"] == "available")
    };
    let (Some(was), Some(is)) = (popup(before), popup(after)) else {
        return target_not_found(before, after);
    };
    let selection = |p: &Value| (p["selectedIndex"].clone(), p["selectedLabel"].clone());
    let wanted = &was["items"][target.choice()];
    let wanted = (wanted["index"].clone(), wanted["label"].clone());
    if selection(is) == wanted {
        return if selection(was) == wanted {
            settled(Effect::Unknown, "already-selected")
        } else {
            settled(Effect::Observed, "choice-selected")
        };
    }
    if selection(is) == selection(was) {
        so_far(Effect::NotObserved, "selection-unchanged")
    } else {
        so_far(Effect::NotObserved, "other-choice-selected")
    }
}

pub fn control_effect(target: &ControlTarget, before: &Value, after: &Value) -> Judgement {
    let Some(was) = target.find_in(before) else {
        return so_far(Effect::Unknown, "ui-unreadable");
    };
    // Outside dialogs the engine calls every titled control a button.
    let kind = was["type"].as_str().unwrap_or_default();
    let has_value = matches!(kind, "checkbox" | "radio");
    let Some(is) = target.find_in(after) else {
        let gone = target_not_found(before, after);
        // A push button often closes its window, and there is nothing else to wait for.
        return Judgement { settled: !has_value && gone.evidence == "front-window-changed", ..gone };
    };
    let (Some(was), Some(is)) = (was["value"].as_i64(), is["value"].as_i64()) else {
        return if has_value {
            so_far(Effect::Unknown, "ui-unreadable")
        } else {
            menu_effect(before, after)
        };
    };
    if kind == "radio" && was != 0 {
        settled(Effect::Unknown, "already-selected")
    } else if was != is {
        // A push button's value never changes, so this one was a checkbox or the like.
        settled(Effect::Observed, "value-changed")
    } else if has_value {
        so_far(Effect::NotObserved, "value-unchanged")
    } else {
        menu_effect(before, after)
    }
}

#[cfg(test)]
mod tests {
    use super::super::lookup::resolve_popup;
    use super::*;
    use serde_json::json;

    fn contract() -> Value {
        let path = crate::test_support::repo_root()
            .join("SheepShaver/e2e/tests/fixtures/ui-lookup-contract-v1/cases.json");
        serde_json::from_slice(&std::fs::read(path).unwrap()).unwrap()
    }

    /// The shared dialog as the front application's `n`th snapshot.
    fn dialog(n: i64, edit: impl Fn(&mut Value)) -> Value {
        let mut snapshot = contract()["snapshots"]["dialog"].clone();
        stamp(&mut snapshot, n);
        edit(&mut snapshot);
        snapshot
    }

    fn stamp(snapshot: &mut Value, n: i64) {
        snapshot["nonce"] = json!(format!("rpc-{n}"));
        snapshot["ticks"] = json!(1000 + n);
        snapshot["uiOwnership"] = json!({ "status": "QUALIFIED" });
    }

    fn item(snapshot: &mut Value, index: usize) -> &mut Value {
        &mut snapshot["windows"][0]["items"][index - 1]
    }

    #[test]
    fn stable_frames_must_be_consecutive_and_different_from_the_starting_image() {
        use Progress::{Confirming, Met, NotMet};
        let mut frames = FrameStability::default();
        let mut look = |s: &str| frames.look(s.to_string(), Some("blank"));
        for _ in 0..4 {
            assert_eq!(look("blank"), NotMet);
        }
        assert_eq!(look("title"), Confirming);
        assert_eq!(look("title"), Confirming);
        assert_eq!(look("blank"), NotMet);
        assert_eq!(look("title"), Confirming);
        assert_eq!(look("partial"), NotMet);
        assert_eq!(look("partial"), Confirming);
        assert_eq!(look("drawn"), NotMet);
        assert_eq!(look("drawn"), Confirming);
        assert_eq!(look("drawn"), Met);
    }

    #[test]
    fn shared_wait_cases_match_the_python_driver() {
        let contract = contract();
        let cases = contract["waits"].as_array().unwrap();
        assert!(cases.len() >= 10);
        for case in cases {
            let title = case["title"].as_str().unwrap().to_string();
            let mut wait = Wait::new(match case["find"].as_str().unwrap() {
                "window_present" => Condition::WindowPresent { title },
                _ => Condition::WindowAbsent { title },
            });
            let met = case["samples"].as_array().unwrap().iter().enumerate().any(|(n, name)| {
                let snapshot = name.as_str().map(|name| {
                    let mut snapshot = contract["snapshots"][name].clone();
                    stamp(&mut snapshot, n as i64);
                    snapshot
                });
                wait.look(snapshot.as_ref()) == Progress::Met
            });
            assert_eq!(json!(met), case["expect"], "{}", case["name"]);
        }
    }

    #[test]
    fn a_stale_or_background_sample_resets_the_count() {
        let edits: [(&str, fn(&mut Value)); 7] = [
            ("same nonce", |s| s["nonce"] = json!("rpc-1")),
            ("ticks went back", |s| s["ticks"] = json!(1000)),
            ("no nonce", |s| s["nonce"] = Value::Null),
            ("no ticks", |s| s["ticks"] = Value::Null),
            ("background", |s| s["uiOwnership"]["status"] = json!("UNQUALIFIED")),
            ("no window list", |s| s["windows"] = Value::Null),
            ("a window without a readable title", |s| {
                s["windows"][1]["suspect"] = json!(true);
                s["windows"][1]["title"] = json!("");
            }),
        ];
        for (name, edit) in edits {
            let mut wait = Wait::new(Condition::WindowAbsent { title: "Print".into() });
            assert_eq!(wait.look(Some(&dialog(1, |_| {}))), Progress::Confirming, "{name}");
            assert_eq!(wait.look(Some(&dialog(2, edit))), Progress::Unreadable, "{name}");
            assert_eq!(wait.look(Some(&dialog(3, |_| {}))), Progress::Confirming, "{name}");
            // Ticks may stand still.
            let still = dialog(4, |s| s["ticks"] = json!(1003));
            assert_eq!(wait.look(Some(&still)), Progress::Met, "{name}");
        }
    }

    #[test]
    fn menus_and_controls_are_ready_when_their_tools_would_accept_them() {
        let look = |condition: &Condition, edit: fn(&mut Value)| {
            Wait::new(condition.clone()).look(Some(&dialog(1, edit)))
        };
        let menu = |item: &str, sub: Option<&str>| Condition::MenuReady {
            menu: "File".into(), item: item.into(), submenu_item: sub.map(Into::into),
        };
        assert_eq!(look(&menu("Open", None), |_| {}), Progress::Met);
        assert_eq!(look(&menu("Open Recent", Some("Notes")), |_| {}), Progress::Met);
        for refused in [menu("Print", None), menu("Open Recent", None), menu("Absent", None)] {
            assert_eq!(look(&refused, |_| {}), Progress::NotMet, "{refused:?}");
        }
        let save = Condition::ControlActionable { title: "Save".into(), window: None };
        assert_eq!(look(&save, |_| {}), Progress::Met);
        assert_eq!(look(&save, |s| item(s, 2)["actionable"] = json!(false)), Progress::NotMet);
        let elsewhere =
            Condition::ControlActionable { title: "Save".into(), window: Some("Behind".into()) };
        assert_eq!(look(&elsewhere, |_| {}), Progress::NotMet);
        // Hidden windows do not count as there.
        let window = Condition::WindowPresent { title: "Save As".into() };
        assert_eq!(look(&window, |s| s["windows"][0]["visible"] = json!(false)), Progress::NotMet);
    }

    fn check(got: Judgement, effect: Effect, evidence: &str, case: &str) {
        assert_eq!((got.effect, got.evidence), (effect, evidence), "{case}");
        // Only a change can end the search early, never the lack of one.
        assert!(!(got.settled && effect == Effect::NotObserved), "{case}");
    }

    const OTHER_FRONT: fn(&mut Value) = |s| s["frontWindowIndex"] = json!(1);
    const CLOSED: fn(&mut Value) = |s| {
        s["windows"].as_array_mut().unwrap().remove(0);
        s["frontWindowIndex"] = json!(1);
    };

    #[test]
    fn popup_effects() {
        let before = dialog(1, |_| {});
        let high = resolve_popup(&before, "High", Some("Low"), None).unwrap();
        fn select(s: &mut Value, index: i64, label: &str) {
            item(s, 9)["popup"]["selectedIndex"] = json!(index);
            item(s, 9)["popup"]["selectedLabel"] = json!(label);
        }
        let cases: [(&str, fn(&mut Value), Effect, &str); 7] = [
            ("chosen", |s| select(s, 2, "High"), Effect::Observed, "choice-selected"),
            // Choosing can also bring up another window.
            ("chosen, now behind", |s| { select(s, 2, "High"); OTHER_FRONT(s) },
                Effect::Observed, "choice-selected"),
            ("as before", |_| {}, Effect::NotObserved, "selection-unchanged"),
            ("another entry in its place", |s| select(s, 2, "Medium"),
                Effect::NotObserved, "other-choice-selected"),
            ("window closed", CLOSED, Effect::Unknown, "front-window-changed"),
            ("unreadable", |s| item(s, 9)["popup"]["state"] = json!("unavailable"),
                Effect::Unknown, "target-not-found"),
            ("moved", |s| item(s, 9)["rect"]["left"] = json!(301),
                Effect::Unknown, "target-not-found"),
        ];
        for (name, edit, effect, evidence) in cases {
            check(popup_effect(&high, &before, &dialog(2, edit)), effect, evidence, name);
        }
        let low = resolve_popup(&before, "Low", Some("Low"), None).unwrap();
        check(popup_effect(&low, &before, &before), Effect::Unknown, "already-selected", "same");
    }

    #[test]
    fn control_effects() {
        const TICK: fn(&mut Value) = |s| item(s, 6)["value"] = json!(1);
        let cases: [(&str, &str, fn(&mut Value), Effect, &str); 9] = [
            ("checkbox", "ticked", TICK, Effect::Observed, "value-changed"),
            ("checkbox", "not ticked", |_| {}, Effect::NotObserved, "value-unchanged"),
            ("checkbox", "no value", |s| item(s, 6)["value"] = Value::Null,
                Effect::Unknown, "ui-unreadable"),
            ("checkbox", "closed", CLOSED, Effect::Unknown, "front-window-changed"),
            ("radio", "chosen", TICK, Effect::Observed, "value-changed"),
            ("button", "nothing", |_| {}, Effect::Unknown, "no-change-seen"),
            ("button", "closed", CLOSED, Effect::Unknown, "front-window-changed"),
            ("button", "window in front", OTHER_FRONT, Effect::Unknown, "front-window-changed"),
            ("button", "gone", |s| item(s, 6)["hidden"] = json!(true),
                Effect::Unknown, "target-not-found"),
        ];
        for (kind, name, edit, effect, evidence) in cases {
            let with_kind = |s: &mut Value| {
                item(s, 6)["type"] = json!(kind);
                item(s, 6)["value"] = json!(0);
            };
            let before = dialog(1, with_kind);
            let target = resolve_control(&before, "Stationery", None).unwrap();
            let after = dialog(2, |s| { with_kind(s); edit(s) });
            check(control_effect(&target, &before, &after), effect, evidence, name);
        }
        let before = dialog(1, |s| {
            item(s, 6)["type"] = json!("radio");
            item(s, 6)["value"] = json!(1);
        });
        let target = resolve_control(&before, "Stationery", None).unwrap();
        check(control_effect(&target, &before, &before), Effect::Unknown, "already-selected", "on");
    }

    #[test]
    fn a_menu_item_never_has_an_observed_effect() {
        let before = dialog(1, |_| {});
        let cases: [(fn(&mut Value), &str); 5] = [
            (|_| {}, "no-change-seen"),
            (OTHER_FRONT, "front-window-changed"),
            (|s| s["frontWindowIndex"] = json!(-1), "front-window-changed"),
            (|s| s["windows"][0]["suspect"] = json!(true), "ui-unreadable"),
            (|s| s["frontWindowIndex"] = Value::Null, "ui-unreadable"),
        ];
        for (edit, evidence) in cases {
            check(menu_effect(&before, &dialog(2, edit)), Effect::Unknown, evidence, evidence);
        }
    }
}
