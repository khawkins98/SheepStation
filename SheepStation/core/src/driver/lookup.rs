//! Find a named target in a `ui_snapshot`: a menu item, a pop-up choice or a control.
//!
//! Ported from `sse2e/{menus,uidump}.py`; `ui-lookup-contract-v1` holds both to the rules they
//! share. This version is stricter: it needs proof that a target is usable, and where Python
//! prefers one of several matches it refuses.
//!
//! One rule compares every name, see [`names_match`]; Python wants the exact name. Two matches are a refusal, even if one is
//! disabled or matches the case exactly: nothing here can tell which the caller meant.

use super::menu::{locate_row, Bounds, GuestImage, LocateError, MenuPlace};
use serde_json::Value;

/// Why there is no target. `message` quotes only names the caller gave, never the guest's.
/// Callers without permission to read the screen must not pass on `code` either.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Refusal {
    pub code: &'static str,
    pub message: String,
}

fn refuse<T>(code: &'static str, message: impl Into<String>) -> Result<T, Refusal> {
    Err(Refusal { code, message: message.into() })
}

/// Finder puts NULs before some names, such as the Apple menu's own items.
fn clean(name: &str) -> &str {
    name.trim_start_matches('\0').trim()
}

/// Leading NULs and surrounding spaces are ignored, and so is the case of ASCII letters. Three dots
/// equal the ellipsis character. The whole name must match, and an empty name matches nothing.
pub(super) fn names_match(name: &str, wanted: &str) -> bool {
    let plain = |s: &str| clean(s).replace("...", "\u{2026}");
    let wanted = plain(wanted);
    !wanted.is_empty() && plain(name).eq_ignore_ascii_case(&wanted)
}

pub(super) fn name_of(record: &Value) -> &str {
    ["text", "title", "name", "label"].iter().find_map(|k| record[*k].as_str()).unwrap_or("")
}

fn is_separator(name: &str) -> bool {
    let name = clean(name);
    name == "-" || name.starts_with("(-")
}

fn int(v: &Value) -> Option<i32> {
    v.as_i64().and_then(|n| i32::try_from(n).ok())
}

pub fn screen_size(snapshot: &Value) -> Option<(i32, i32)> {
    let screen = &snapshot["screen"];
    let size = (int(&screen["width"])?, int(&screen["height"])?);
    (size.0 > 0 && size.1 > 0).then_some(size)
}

/// The rows of a menu, submenu or pop-up, and the one to choose.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MenuRows {
    /// Unknown until Mac OS has measured the menu.
    pub width: Option<i32>,
    pub height: Option<i32>,
    pub separators: Vec<bool>,
    pub target: usize,
}

impl MenuRows {
    /// Find the target's row in a capture of the open menu. There is deliberately no estimate
    /// to fall back on.
    pub fn locate(
        &self, png: &[u8], guest_size: Option<(i32, i32)>, place: &MenuPlace,
    ) -> Result<Bounds, LocateError> {
        let image = GuestImage::from_png(png, guest_size)?;
        locate_row(&image, place, self.width, self.height, &self.separators, self.target)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MenuTarget {
    pub title_center: (i32, i32),
    pub bar_height: i32,
    pub menu_left: i32,
    /// The item, or the parent item when `submenu` is set.
    pub rows: MenuRows,
    pub submenu: Option<MenuRows>,
    /// Set when the item is marked disabled. Many applications correct the marks only when the
    /// menu opens, so [`MenuTarget::check_open`] decides.
    pub disabled: Option<Refusal>,
}

impl MenuTarget {
    pub fn locate(&self, png: &[u8], guest_size: Option<(i32, i32)>) -> Result<Bounds, LocateError> {
        let place = MenuPlace::MenuBar { left: Some(self.menu_left), bar_height: self.bar_height };
        self.rows.locate(png, guest_size, &place)
    }

    /// Judge an item of the menu bar again from a snapshot taken while its menu is open: it must
    /// be enabled, and still in the row where [`MenuTarget::locate`] looks for it.
    ///
    /// A submenu that turns up only now is no refusal. Apple Menu Options gives the Apple menu's
    /// folders theirs as the menu opens, and choosing such an item opens the folder.
    pub fn check_open(
        &self, snapshot: &Value, menu_title: &str, item_title: &str,
    ) -> Result<(), Refusal> {
        let (menu, items) = find_menu(snapshot, menu_title.trim())?;
        let (index, item) = find_item(items, item_title.trim(), menu_title)?;
        refuse_disabled(item, item_title)?;
        let now = rows(menu, items, index);
        if (now.target, &now.separators) != (self.rows.target, &self.rows.separators) {
            return refuse("moved", format!("Menu '{menu_title}' changed as it opened"));
        }
        Ok(())
    }
}

/// The application menu at the right of the menu bar. Its title is an icon, so it has no name.
const APPLICATION_MENU_ID: i32 = -16489;

/// Whether `target` asks for the application menu. Its items name the running programs.
pub fn names_application_menu(target: &str) -> bool {
    names_match("application", target)
}

fn menu_title_matches(menu: &Value, target: &str) -> bool {
    // By this name only, so that callers can tell from the name alone that its items are private.
    if menu["id"] == APPLICATION_MENU_ID {
        return names_application_menu(target);
    }
    names_match(name_of(menu), target)
        || (names_match("apple", target) || target == "\u{0014}" || target == "\u{f8ff}")
            && menu["role"] == "apple"
}

/// The one item called `name`. A separator is a refusal.
fn find_item<'a>(items: &'a [Value], name: &str, menu: &str) -> Result<(usize, &'a Value), Refusal> {
    let mut found = None;
    for (idx, item) in items.iter().enumerate() {
        if !names_match(name_of(item), name) {
            continue;
        }
        if is_separator(name) {
            return refuse("separator", format!("'{name}' is a separator, not a menu item"));
        }
        if found.is_some() {
            return refuse(
                "ambiguous", format!("Menu '{menu}' has more than one item named '{name}'"),
            );
        }
        found = Some((idx, item));
    }
    found.map_or_else(
        || refuse("missing", format!("Menu item '{name}' was not found in menu '{menu}'")), Ok,
    )
}

fn refuse_disabled(item: &Value, name: &str) -> Result<(), Refusal> {
    if item["enabled"] == false {
        return refuse("disabled", format!("Menu item '{name}' is disabled"));
    }
    Ok(())
}

fn rows(menu: &Value, items: &[Value], target: usize) -> MenuRows {
    let size = |key: &str| int(&menu[key]).filter(|&v| v > 0);
    MenuRows {
        width: size("menuWidth"),
        height: size("menuHeight"),
        separators: items.iter().map(|i| is_separator(name_of(i))).collect(),
        target,
    }
}

/// Mac OS ignores a release over a submenu's parent, so the gesture would do nothing.
fn refuse_submenu_parent(item: &Value, name: &str) -> Result<(), Refusal> {
    if item["submenu"].is_null() {
        return Ok(());
    }
    refuse(
        "opens-submenu",
        format!("Menu item '{name}' opens a submenu and cannot be selected itself"),
    )
}

/// The one menu called `title`, and its items.
fn find_menu<'a>(snapshot: &'a Value, title: &str) -> Result<(&'a Value, &'a [Value]), Refusal> {
    let bar = &snapshot["menuBar"];
    let Some(menus) = bar["menus"].as_array().or_else(|| snapshot["menus"].as_array()) else {
        return refuse("missing", "UI snapshot does not contain menuBar.menus");
    };
    let mut matches = menus.iter().filter(|m| menu_title_matches(m, title));
    let Some(menu) = matches.next() else {
        return refuse("missing", format!("Menu '{title}' was not found in menu bar"));
    };
    if matches.next().is_some() {
        return refuse("ambiguous", format!("There is more than one menu named '{title}'"));
    }
    if menu["enabled"] == false {
        return refuse("disabled", format!("Menu '{title}' is currently disabled"));
    }
    match menu["items"].as_array() {
        Some(items) => Ok((menu, items)),
        None => refuse("missing", format!("Menu '{title}' has no items")),
    }
}

/// Find `item_title` in the menu bar, or `submenu_item_title` in the submenu it opens. Refuses an
/// item marked disabled.
pub fn resolve_menu_target(
    snapshot: &Value,
    menu_title: &str,
    item_title: &str,
    submenu_item_title: Option<&str>,
) -> Result<MenuTarget, Refusal> {
    let target = find_menu_target(snapshot, menu_title, item_title, submenu_item_title)?;
    target.disabled.clone().map_or(Ok(target), Err)
}

/// The same, but an item of the menu bar that is marked disabled is found, with the refusal in
/// `disabled`. Submenu items and what opens them must be marked enabled.
pub fn find_menu_target(
    snapshot: &Value,
    menu_title: &str,
    item_title: &str,
    submenu_item_title: Option<&str>,
) -> Result<MenuTarget, Refusal> {
    let bar = &snapshot["menuBar"];
    let bar_height = int(&bar["height"]).filter(|&h| h > 0).unwrap_or(20);
    let (menu_title, item_title) = (menu_title.trim(), item_title.trim());
    let (menu, items) = find_menu(snapshot, menu_title)?;
    let left = int(&menu["menuLeft"]);
    let right = if menu["id"] == APPLICATION_MENU_ID {
        // It reaches the edge of the screen, whether it shows the application's name or only its
        // icon. The engine reports the end of the left-hand menus here.
        screen_size(snapshot).map(|(width, _)| width)
    } else {
        // The last left-hand menu reports the far-right application menu as its neighbour.
        // Its title really ends at lastRight; the space between is empty menu bar.
        int(&menu["menuTitleRight"]).map(|r| match (left, int(&bar["lastRight"])) {
            (Some(left), Some(last)) if left < last => r.min(last),
            _ => r,
        })
    };
    let bounds = bounds_of(menu);
    let title_center = match (left, right, bounds) {
        (Some(l), Some(r), _) if r > l => ((l + r) / 2, bar_height / 2),
        (_, _, Some(b)) => center(b),
        _ => return refuse("no-geometry", format!("Menu '{menu_title}' has no title bounds")),
    };
    let menu_left =
        left.or(bounds.map(|b| b[0])).unwrap_or_else(|| title_center.0.saturating_sub(12));
    let (index, item) = find_item(items, item_title, menu_title)?;
    let marked = refuse_disabled(item, item_title);
    let (submenu, disabled) = match submenu_item_title.map(str::trim) {
        None => {
            refuse_submenu_parent(item, item_title)?;
            (None, marked.err())
        }
        Some(name) => {
            marked?;
            (Some(resolve_submenu(bar, item, item_title, name)?), None)
        }
    };
    Ok(MenuTarget {
        title_center, bar_height, menu_left, rows: rows(menu, items, index), submenu, disabled,
    })
}

fn resolve_submenu(
    bar: &Value, parent: &Value, parent_title: &str, name: &str,
) -> Result<MenuRows, Refusal> {
    let id = &parent["submenu"];
    if id.is_null() {
        return refuse("no-submenu", format!("Menu item '{parent_title}' does not open a submenu"));
    }
    let mut menus = bar["submenus"].as_array().into_iter().flatten().filter(|m| m["id"] == *id);
    let (Some(menu), None) = (menus.next(), menus.next()) else {
        return refuse(
            "missing", format!("The submenu of '{parent_title}' could not be identified"),
        );
    };
    if menu["enabled"] == false {
        return refuse("disabled", format!("The submenu of '{parent_title}' is disabled"));
    }
    let items = menu["items"].as_array().map(Vec::as_slice).unwrap_or_default();
    let (index, item) = find_item(items, name, parent_title)?;
    refuse_disabled(item, name)?;
    refuse_submenu_parent(item, name)?;
    Ok(rows(menu, items, index))
}

/// Mark the items that share a command key with `cmdKeyAmbiguous`. Shift, Option or Control tells
/// them apart, and Mac OS gives those only to the application. Items marked disabled count too,
/// because the marks can be out of date.
pub fn mark_ambiguous_keys(snapshot: &mut Value) {
    let Some(bar) = snapshot.get_mut("menuBar") else { return };
    let mut uses = std::collections::HashMap::<String, u32>::new();
    for counting in [true, false] {
        for list in ["menus", "submenus"] {
            let menus = bar.get_mut(list).and_then(Value::as_array_mut).into_iter().flatten();
            for item in menus.filter_map(|m| m.get_mut("items")?.as_array_mut()).flatten() {
                let Some(key) = item["cmdKey"].as_str().map(str::to_lowercase) else { continue };
                if counting {
                    *uses.entry(key).or_default() += 1;
                } else if uses[&key] > 1 {
                    item["cmdKeyAmbiguous"] = true.into();
                }
            }
        }
    }
}

/// A control in the front window, ready to be pressed.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ControlTarget {
    /// The window and control records' identity, so a look-alike that takes their place between
    /// two snapshots does not compare equal.
    window: Value,
    index: Value,
    pub bounds: Bounds,
    pub point: (i32, i32),
    /// From the same snapshot as `bounds`, which mean nothing without it.
    pub guest_size: (i32, i32),
    /// Where a button pressed on this control can come up without effect: in the menu bar,
    /// straight above it. The Control Manager reports no hit for a release off the control, and
    /// `PopUpMenuSelect` no choice for one outside the pop-up, which Mac OS keeps clear of the
    /// menu bar. Nor does it pull a menu down, because the press did not start in the menu bar.
    /// The control itself would not do: a release there clicks it, or picks the choice that an
    /// open pop-up draws on top of it. `None` when there is no menu bar above the control.
    pub release: Option<(i32, i32)>,
    /// Other controls that lie over parts of this one and take the clicks there.
    over: Vec<Bounds>,
}

impl ControlTarget {
    /// Whether a click at `point` lands on this control.
    pub fn takes(&self, point: (i32, i32)) -> bool {
        contains(self.bounds, point) && !self.over.iter().any(|&o| contains(o, point))
    }

    /// This control in a later snapshot, if its window still has it in the same place.
    pub(super) fn find_in<'a>(&self, snapshot: &'a Value) -> Option<&'a Value> {
        let window = snapshot["windows"].as_array()?.iter().find(|w| {
            w["visible"] == true && w["suspect"] != true && window_identity(w) == self.window
        })?;
        visible_controls(window)
            .find(|i| i["index"] == self.index && rect(&i["rect"]) == Some(self.bounds))
    }
}

/// A closed window's address can be used again, so the title is part of it.
pub(super) fn window_identity(window: &Value) -> Value {
    serde_json::json!([window["ptr"], window["title"]])
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PopupTarget {
    pub control: ControlTarget,
    pub release: (i32, i32),
    menu_left: i32,
    rows: MenuRows,
}

impl PopupTarget {
    pub fn locate(&self, png: &[u8]) -> Result<Bounds, LocateError> {
        let place = MenuPlace::Popup { left: self.menu_left, control: self.control.bounds };
        self.rows.locate(png, Some(self.control.guest_size), &place)
    }

    /// Position of the wanted choice, from 0.
    pub(super) fn choice(&self) -> usize {
        self.rows.target
    }
}

/// The first visible window, which is the one that takes clicks, if it is active. Its title must
/// be `title` when one is given; a window further back never qualifies.
fn front_window<'a>(snapshot: &'a Value, title: Option<&str>) -> Result<&'a Value, Refusal> {
    let front = &snapshot["frontWindowIndex"];
    let window = snapshot["windows"]
        .as_array()
        .and_then(|ws| ws.iter().find(|w| w["index"].is_i64() && w["index"] == *front))
        .filter(|w| title.is_none_or(|t| names_match(name_of(w), t)));
    let Some(window) = window else {
        return refuse("missing", "No such front window");
    };
    // The engine marks a window it could not read properly as suspect.
    if window["visible"] != true || window["active"] != true || window["collapsed"] == true
        || window["suspect"] == true
    {
        return refuse("not-actionable", "The front window cannot be used");
    }
    Ok(window)
}

/// Controls of a window that someone looking at it could see. Hidden ones are no candidates:
/// dialogs keep hidden doubles of their visible buttons.
fn visible_controls(window: &Value) -> impl Iterator<Item = &Value> {
    window["items"].as_array().into_iter().flatten().filter(|i| {
        i["hidden"] != true
            && matches!(
                i["type"].as_str(),
                Some("button" | "checkbox" | "radio" | "control" | "popupMenu")
            )
    })
}

/// The engine stops at 255 controls or at one it cannot read. A name could then match one it left
/// out, or a control left out could lie over the target.
fn all_listed(window: &Value) -> Result<(), Refusal> {
    if window["itemsIncomplete"] == true {
        return refuse("incomplete", "Not all of the window's controls could be listed");
    }
    Ok(())
}

fn only<'a>(mut found: impl Iterator<Item = &'a Value>) -> Result<&'a Value, Refusal> {
    match (found.next(), found.next()) {
        (Some(one), None) => Ok(one),
        (None, _) => refuse("missing", "No such control"),
        _ => refuse("ambiguous", "More than one such control"),
    }
}

fn usable(snapshot: &Value, window: &Value, item: &Value) -> Result<ControlTarget, Refusal> {
    // Null means the engine could not tell, which is not good enough to press on.
    if item["actionable"] != true || item["enabled"] == false {
        return refuse("not-actionable", "The control cannot be used");
    }
    let (Some(guest_size), Some(bounds), Some(content)) =
        (screen_size(snapshot), rect(&item["rect"]), rect(&window["contentBounds"]))
    else {
        return refuse("no-geometry", "The control has no usable position");
    };
    let point = center(bounds);
    // Beyond the window's edge the press would land on whatever is behind it.
    if !contains(content, point) || !contains([0, 0, guest_size.0, guest_size.1], point) {
        return refuse("no-geometry", "The control is not inside its window");
    }
    // Controls inside a titled group box take the clicks on it. A control that encloses this one
    // is the group box around it.
    let over = visible_controls(window)
        .filter(|i| !std::ptr::eq(*i, item))
        .filter_map(|other| rect(&other["rect"]))
        .filter(|o| {
            let encloses = *o != bounds
                && o[0] <= bounds[0] && o[1] <= bounds[1] && o[2] >= bounds[2] && o[3] >= bounds[3];
            !encloses
                && o[0] < bounds[2] && o[2] > bounds[0] && o[1] < bounds[3] && o[3] > bounds[1]
        })
        .collect();
    let release = int(&snapshot["menuBar"]["height"])
        .filter(|&h| h > 0 && bounds[1] >= h)
        .map(|h| (point.0, h / 2));
    let target = ControlTarget {
        window: window_identity(window),
        index: item["index"].clone(),
        bounds, point, guest_size, release, over,
    };
    if !target.takes(point) {
        return refuse("covered", "Another control lies over this one");
    }
    Ok(target)
}

/// Find a button, checkbox, radio button or other titled control in the front window.
pub fn resolve_control(
    snapshot: &Value, title: &str, window_title: Option<&str>,
) -> Result<ControlTarget, Refusal> {
    let window = front_window(snapshot, window_title)?;
    all_listed(window)?;
    let item = only(visible_controls(window).filter(|i| names_match(name_of(i), title)))?;
    // A pop-up's text is its current choice, and a click would only open and close it.
    if item["type"] == "popupMenu" {
        return refuse("wrong-type", "The control is a pop-up menu");
    }
    let control = usable(snapshot, window, item)?;
    if control.release.is_none() {
        return refuse("no-geometry", "An interrupted click could not be let go safely");
    }
    Ok(control)
}

/// Find `choice` in the front window's pop-up menu. `current` is the choice it shows now, and is
/// needed when the window has several.
pub fn resolve_popup(
    snapshot: &Value, choice: &str, current: Option<&str>, window_title: Option<&str>,
) -> Result<PopupTarget, Refusal> {
    let window = front_window(snapshot, window_title)?;
    all_listed(window)?;
    let item = only(visible_controls(window).filter(|i| {
        // Ordinary buttons carry a `popup` record too, with the state "unavailable".
        i["type"] == "popupMenu"
            && i["popup"]["state"] == "available"
            && current.is_none_or(|c| {
                names_match(i["popup"]["selectedLabel"].as_str().unwrap_or(""), c)
            })
    }))?;
    let control = usable(snapshot, window, item)?;
    let Some(release) = control.release else {
        return refuse("no-geometry", "There is nowhere safe to let go of the pop-up");
    };
    let popup = &item["popup"];
    let items = popup["items"].as_array().map(Vec::as_slice).unwrap_or_default();
    let (index, entry) = find_item(items, choice, "")?;
    if entry["enabled"] != true {
        return refuse("disabled", "The choice is disabled");
    }
    refuse_submenu_parent(entry, choice)?;
    let rows = rows(popup, items, index);
    let [left, _, right, _] = control.bounds;
    // The menu lines up with the control's right edge; a title may take up the left part.
    let menu_left = rows.width.map_or(left, |w| left.max(right - w));
    Ok(PopupTarget { control, release, menu_left, rows })
}

/// A record's own rectangle, in any of the forms it has had.
fn bounds_of(record: &Value) -> Option<Bounds> {
    rect(record.get("bounds").or_else(|| record.get("rect")).unwrap_or(record))
}

fn rect(b: &Value) -> Option<Bounds> {
    let r = if let Some([l, t, r, bottom]) = b.as_array().map(Vec::as_slice) {
        [int(l)?, int(t)?, int(r)?, int(bottom)?]
    } else {
        let left = int(&b["left"]).or_else(|| int(&b["x"]))?;
        let top = int(&b["top"]).or_else(|| int(&b["y"]))?;
        match (int(&b["right"]), int(&b["bottom"])) {
            (Some(right), Some(bottom)) => [left, top, right, bottom],
            _ => [
                left, top,
                left.checked_add(int(&b["width"])?)?, top.checked_add(int(&b["height"])?)?,
            ],
        }
    };
    (r[2] > r[0] && r[3] > r[1]).then_some(r)
}

pub fn contains([l, t, r, b]: Bounds, (x, y): (i32, i32)) -> bool {
    (l..r).contains(&x) && (t..b).contains(&y)
}

fn center([l, t, r, b]: Bounds) -> (i32, i32) {
    ((l + r) / 2, (t + b) / 2)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn contract() -> Value {
        let path = crate::test_support::repo_root()
            .join("SheepShaver/e2e/tests/fixtures/ui-lookup-contract-v1/cases.json");
        serde_json::from_slice(&std::fs::read(path).unwrap()).unwrap()
    }

    /// What a contract case resolves to, in the form its `expect` uses.
    fn answer(snapshot: &Value, case: &Value) -> Result<Value, Refusal> {
        let arg = |key: &str| case[key].as_str();
        let name = |key: &str| arg(key).unwrap();
        match name("find") {
            "menu_item" => {
                resolve_menu_target(snapshot, name("menu"), name("item"), arg("submenu_item"))
                    .map(|t| json!({ "row": t.submenu.unwrap_or(t.rows).target }))
            }
            "popup" => resolve_popup(snapshot, name("choice"), arg("current"), None)
                .map(|t| json!({ "control": t.control.index, "row": t.rows.target })),
            "control" => {
                resolve_control(snapshot, name("text"), None).map(|t| json!({ "control": t.index }))
            }
            other => panic!("{other}"),
        }
    }

    #[test]
    fn shared_lookup_cases_match_the_python_driver() {
        let contract = contract();
        let cases = contract["cases"].as_array().unwrap();
        assert!(cases.len() >= 20);
        for case in cases {
            let snapshot = &contract["snapshots"][case["snapshot"].as_str().unwrap()];
            let got = answer(snapshot, case).ok();
            assert_eq!(got, Some(case["expect"].clone()).filter(|e| !e.is_null()), "{}", case["name"]);
        }
    }

    /// Edit the shared dialog and resolve again.
    fn dialog(edit: impl Fn(&mut Value)) -> Value {
        let mut snapshot = contract()["snapshots"]["dialog"].clone();
        edit(&mut snapshot);
        snapshot
    }

    fn item<'a>(snapshot: &'a mut Value, text: &str) -> &'a mut Value {
        snapshot["windows"][0]["items"]
            .as_array_mut()
            .unwrap()
            .iter_mut()
            .find(|i| i["text"] == text)
            .unwrap()
    }

    fn code<T>(got: Result<T, Refusal>) -> &'static str {
        got.err().map_or("found", |e| e.code)
    }

    /// Python takes these; this version needs proof.
    #[test]
    fn a_control_without_proof_is_refused() {
        let press = |s: &Value| code(resolve_control(s, "Save", None));
        assert_eq!(press(&dialog(|_| {})), "found");
        let cases: [(&str, fn(&mut Value)); 13] = [
            ("incomplete", |s| s["windows"][0]["itemsIncomplete"] = json!(true)),
            ("not-actionable", |s| item(s, "Save")["actionable"] = Value::Null),
            ("not-actionable", |s| item(s, "Save")["enabled"] = json!(false)),
            ("not-actionable", |s| s["windows"][0]["active"] = json!(false)),
            ("not-actionable", |s| s["windows"][0]["visible"] = json!(false)),
            ("not-actionable", |s| s["windows"][0]["suspect"] = json!(true)),
            ("not-actionable", |s| s["frontWindowIndex"] = json!(1)),
            ("missing", |s| s["frontWindowIndex"] = Value::Null),
            ("missing", |s| item(s, "Save")["type"] = json!("staticText")),
            ("wrong-type", |s| item(s, "Save")["type"] = json!("popupMenu")),
            // A disabled double leaves no way to tell which was meant.
            ("ambiguous", |s| {
                item(s, "Cancel")["actionable"] = json!(false);
                item(s, "Cancel")["text"] = json!(" SAVE");
            }),
            ("no-geometry", |s| s["screen"] = Value::Null),
            ("no-geometry", |s| s["windows"][0]["contentBounds"]["bottom"] = json!(210)),
        ];
        for (n, (want, edit)) in cases.into_iter().enumerate() {
            assert_eq!(press(&dialog(edit)), want, "case {n}");
        }
        for (window, want) in [("save as", "found"), ("Behind", "missing"), ("", "missing")] {
            assert_eq!(code(resolve_control(&dialog(|_| {}), "Save", Some(window))), want);
        }
        assert_eq!(code(resolve_control(&dialog(|_| {}), " \0", None)), "missing");
    }

    #[test]
    fn a_control_under_another_is_refused_but_not_one_in_a_group_box() {
        // `Save` in the middle of a titled group box.
        let snapshot = dialog(|s| {
            let save = item(s, "Save").clone();
            let [l, t, r, b] = rect(&save["rect"]).unwrap();
            let mut group = save;
            group["index"] = json!(900);
            group["text"] = json!("Options");
            group["rect"] = json!({ "left": l - 9, "top": t - 9, "right": r + 9, "bottom": b + 9 });
            s["windows"][0]["items"].as_array_mut().unwrap().push(group);
        });
        let click = |title| code(resolve_control(&snapshot, title, None).map(|_| ()));
        assert_eq!(click("Options"), "covered");
        assert_eq!(click("Save"), "found");

        // Off the middle, it takes only the clicks that are not on the group box.
        let snapshot = dialog(|s| {
            let [l, t, r, b] = rect(&item(s, "Save")["rect"]).unwrap();
            let mut other = item(s, "Save").clone();
            other["index"] = json!(900);
            other["text"] = json!("Options");
            other["rect"] = json!({ "left": l, "top": (t + b) / 2 + 3, "right": r, "bottom": b + 20 });
            s["windows"][0]["items"].as_array_mut().unwrap().push(other);
        });
        let save = resolve_control(&snapshot, "Save", None).unwrap();
        let (x, y) = save.point;
        assert!(save.takes((x, y + 2)) && !save.takes((x, y + 3)));
    }

    #[test]
    fn a_control_with_no_menu_bar_above_it_is_refused() {
        let snapshot = dialog(|s| s["menuBar"]["height"] = json!(0));
        assert_eq!(code(resolve_control(&snapshot, "Save", None)), "no-geometry");
    }

    #[test]
    fn a_popup_without_proof_is_refused() {
        let choose = |s: &Value, current| code(resolve_popup(s, "High", current, None));
        assert_eq!(choose(&dialog(|_| {}), Some("Low")), "found");
        assert_eq!(choose(&dialog(|_| {}), None), "ambiguous");
        let cases: [(&str, fn(&mut Value)); 8] = [
            ("not-actionable", |s| item(s, "Low")["actionable"] = Value::Null),
            ("missing", |s| item(s, "Low")["type"] = json!("button")),
            ("missing", |s| item(s, "Low")["popup"]["state"] = json!("unavailable")),
            ("disabled", |s| item(s, "Low")["popup"]["items"][1]["enabled"] = Value::Null),
            ("opens-submenu", |s| item(s, "Low")["popup"]["items"][1]["submenu"] = json!(9)),
            ("missing", |s| item(s, "Low")["popup"]["items"] = Value::Null),
            // A second pop-up with the same current value.
            ("ambiguous", |s| item(s, "Plain Text")["popup"]["selectedLabel"] = json!("Low")),
            // Without a menu bar there is nowhere safe to let go.
            ("no-geometry", |s| s["menuBar"]["height"] = json!(0)),
        ];
        for (n, (want, edit)) in cases.into_iter().enumerate() {
            assert_eq!(choose(&dialog(edit), Some("Low")), want, "case {n}");
        }
    }

    #[test]
    fn a_popup_is_let_go_outside_itself_and_outside_its_control() {
        let popup = resolve_popup(&dialog(|_| {}), "High", Some("Low"), None).unwrap();
        assert_eq!(popup.release, (popup.control.point.0, 10));
        assert!(popup.release.1 < 20 && popup.control.bounds[1] >= 20);
    }

    /// Python counts any control with a `popup` record, which ordinary buttons have too.
    #[test]
    fn an_ordinary_button_does_not_make_a_single_popup_ambiguous() {
        let mut snapshot = contract()["snapshots"]["one-popup"].clone();
        item(&mut snapshot, "OK")["popup"] = json!({ "state": "unavailable" });
        assert_eq!(code(resolve_popup(&snapshot, "Rich Text", None, None)), "found");
    }

    #[test]
    fn a_replaced_window_is_not_the_same_target() {
        let find = |s: &Value| resolve_control(s, "Save", None).unwrap();
        let before = find(&dialog(|_| {}));
        assert_eq!(before, find(&dialog(|_| {})));
        assert_ne!(before, find(&dialog(|s| s["windows"][0]["ptr"] = json!("0x2"))));
        assert_ne!(before, find(&dialog(|s| item(s, "Save")["rect"]["left"] = json!(215))));
    }

    #[test]
    fn menus_that_cannot_be_told_apart_are_refused() {
        let find = |s: &Value, item, sub| code(resolve_menu_target(s, "File", item, sub));
        assert_eq!(find(&dialog(|_| {}), "Open", None), "found");
        let twice = dialog(|s| {
            let file = s["menuBar"]["menus"][0].clone();
            s["menuBar"]["menus"].as_array_mut().unwrap().push(file);
        });
        assert_eq!(find(&twice, "Open", None), "ambiguous");
        let twice = dialog(|s| {
            let sub = s["menuBar"]["submenus"][0].clone();
            s["menuBar"]["submenus"].as_array_mut().unwrap().push(sub);
        });
        assert_eq!(find(&twice, "Open Recent", Some("Letter")), "missing");
        assert_eq!(find(&dialog(|_| {}), "Open Recent", Some("More")), "opens-submenu");
        assert_eq!(find(&dialog(|_| {}), "Open Recent", Some("-")), "separator");
    }

    #[test]
    fn refusals_name_only_what_the_caller_named() {
        let snapshot = dialog(|_| {});
        for refusal in [
            resolve_menu_target(&snapshot, "File", "x", None).unwrap_err(),
            resolve_menu_target(&snapshot, "File", "Open", Some("x")).unwrap_err(),
            resolve_menu_target(&snapshot, "File", "Open Recent", Some("x")).unwrap_err(),
            resolve_popup(&snapshot, "x", Some("Low"), None).unwrap_err(),
            resolve_control(&snapshot, "x", None).unwrap_err(),
        ] {
            for name in ["Letter", "New Folder", "High", "Low", "Save"] {
                assert!(!refusal.message.contains(name), "{refusal:?}");
            }
        }
    }

    #[test]
    fn menu_target_refuses_items_that_a_release_cannot_select() {
        let snap = serde_json::json!({
            "menuBar": {
                "height": 20,
                "menus": [{
                    "id": 1, "menuLeft": 10, "menuTitleRight": 36, "enabled": true,
                    "role": "apple", "title": "\u{f8ff}",
                    "items": [
                        { "index": 1, "enabled": true, "text": "About This Computer" },
                        { "index": 2, "enabled": true, "text": "-" },
                        { "index": 3, "enabled": true, "text": "Control Panels", "submenu": 201 },
                        { "index": 4, "enabled": true, "text": "Chooser" },
                        { "index": 5, "enabled": true, "text": "Same Name" },
                        { "index": 6, "enabled": false, "text": "Same Name" }
                    ]
                }],
                "submenus": []
            }
        });
        // Positive control: an ordinary neighbour still resolves.
        let ok = resolve_menu_target(&snap, "Apple", "Chooser", None).unwrap();
        assert_eq!(ok.rows.target, 3);

        let refused = |item: &str| resolve_menu_target(&snap, "Apple", item, None).unwrap_err().message;
        assert!(refused("Control Panels").contains("opens a submenu"));
        assert!(refused("-").contains("separator"));
        assert!(refused("Same Name").contains("more than one"));
    }

    /// Shapes seen on a live 9.2.2 Finder: names with leading NULs, and Help reporting the
    /// far-right application menu's left edge as the end of its own title.
    #[test]
    fn menu_target_handles_live_finder_records() {
        let snap = serde_json::json!({ "menuBar": { "height": 20, "lastRight": 318, "menus": [
            { "id": 256, "menuLeft": 10, "menuTitleRight": 38, "role": "apple", "title": "\u{f8ff}",
              "items": [{ "enabled": true, "text": "\u{0}\u{0}AirPort" }] },
            { "id": -16490, "menuLeft": 277, "menuTitleRight": 556, "title": "Help",
              "items": [{ "enabled": true, "text": "Help Center" }] },
            { "id": -16489, "menuLeft": 556, "menuTitleRight": 318, "title": "Finder",
              "items": [{ "enabled": true, "text": "Hide Finder" }] }
        ] } });
        assert_eq!(resolve_menu_target(&snap, "Apple", "AirPort", None).unwrap().title_center, (24, 10));
        assert_eq!(resolve_menu_target(&snap, "Help", "Help Center", None).unwrap().title_center, (297, 10));
        assert!(resolve_menu_target(&snap, "Finder", "Hide Finder", None).is_err());
    }

    #[test]
    fn three_dots_and_the_ellipsis_are_one_name() {
        let snapshot = |names: &[&str]| {
            let items: Vec<_> =
                names.iter().map(|n| json!({ "enabled": true, "text": n })).collect();
            dialog(|s| s["menuBar"]["menus"][0]["items"] = json!(items))
        };
        let find = |names: &[&str], wanted| {
            resolve_menu_target(&snapshot(names), "File", wanted, None).map(|t| t.rows.target)
        };
        for names in [["Save", "Save As..."], ["Save", "Save As\u{2026}"]] {
            for wanted in ["Save As...", "save as\u{2026}"] {
                assert_eq!(find(&names, wanted), Ok(1), "{names:?} {wanted}");
            }
            assert_eq!(find(&names, "Save"), Ok(0));
            assert_eq!(code(find(&names, "Save As")), "missing");
        }
        let twins = ["Save As...", "Save As\u{2026}"];
        assert_eq!(twins.map(|wanted| code(find(&twins, wanted))), ["ambiguous"; 2]);
        let snapshot = dialog(|s| item(s, "Save")["text"] = json!("Options\u{2026}"));
        assert_eq!(code(resolve_control(&snapshot, "Options...", None)), "found");
    }

    /// As on a live 9.2.2 SimpleText and Finder: the title is an icon suite, and what the engine
    /// reports as its right edge is where the left-hand menus end.
    #[test]
    fn the_application_menu_is_found_by_name_whatever_its_width() {
        let snapshot = |left: i32| json!({
            "screen": { "width": 640, "height": 480 },
            "menuBar": { "height": 20, "lastRight": 326, "menus": [
                { "id": 128, "menuLeft": 38, "menuTitleRight": 73, "title": "File", "items": [] },
                { "id": -16489, "menuLeft": left, "menuTitleRight": 326, "title": "\u{1}\u{f}8\u{18}\u{0}",
                  "items": [
                    { "enabled": true, "text": "Hide SimpleText" }, { "enabled": true, "text": "-" },
                    { "enabled": true, "text": "Finder" }, { "enabled": true, "text": "SimpleText" }] }
            ] }
        });
        // With the application's name beside the icon, and without.
        for (left, x) in [(527, 583), (601, 620)] {
            let target = resolve_menu_target(&snapshot(left), "application", "Finder", None).unwrap();
            assert_eq!((target.title_center, target.menu_left, target.rows.target), ((x, 10), left, 2));
        }
        let find = |s: &Value, item| code(resolve_menu_target(s, "Application", item, None));
        assert_eq!(find(&snapshot(527), "-"), "separator");
        let by_its_title = resolve_menu_target(&snapshot(527), "\u{1}\u{f}8\u{18}\u{0}", "Finder", None);
        assert_eq!(code(by_its_title), "missing");
        let mut unsized_screen = snapshot(527);
        unsized_screen["screen"] = Value::Null;
        assert_eq!(find(&unsized_screen, "Finder"), "no-geometry");
        let mut twice = snapshot(527);
        twice["menuBar"]["menus"][0]["title"] = json!("Application");
        assert_eq!(find(&twice, "Finder"), "ambiguous");
    }

    #[test]
    fn only_an_item_of_the_menu_bar_may_be_found_while_marked_disabled() {
        let snapshot = dialog(|_| {});
        let found = find_menu_target(&snapshot, "File", "Print", None).unwrap();
        assert_eq!((found.rows.target, found.disabled.unwrap().code), (4, "disabled"));
        assert_eq!(code(resolve_menu_target(&snapshot, "File", "Print", None)), "disabled");
        assert_eq!(find_menu_target(&snapshot, "File", "Open", None).unwrap().disabled, None);

        let dimmed = dialog(|s| s["menuBar"]["menus"][0]["items"][3]["enabled"] = json!(false));
        let find = |s: &Value, menu, item, sub| code(find_menu_target(s, menu, item, sub));
        assert_eq!(find(&snapshot, "File", "Open Recent", Some("Old")), "disabled");
        assert_eq!(find(&dimmed, "File", "Open Recent", Some("Letter")), "disabled");
        assert_eq!(find(&dimmed, "File", "Open Recent", None), "opens-submenu");
        assert_eq!(find(&snapshot, "Edit", "Undo", None), "disabled");
    }

    /// Live 9.2.2 with Apple Menu Options: Control Panels has a submenu only while the menu is open.
    #[test]
    fn an_open_menu_may_gain_submenus_but_not_move_or_lose_the_item() {
        let before = dialog(|_| {});
        let open = resolve_menu_target(&before, "File", "Open", None).unwrap();
        let check = |edit: fn(&mut Vec<Value>)| {
            let now = dialog(|s| edit(s["menuBar"]["menus"][0]["items"].as_array_mut().unwrap()));
            code(open.check_open(&now, "File", "Open"))
        };
        assert_eq!(check(|_| {}), "found");
        assert_eq!(check(|items| items[2]["submenu"] = json!(200)), "found");
        assert_eq!(check(|items| items[2]["enabled"] = json!(false)), "disabled");
        assert_eq!(check(|items| items.swap(0, 2)), "moved");
        assert_eq!(check(|items| items[4]["text"] = json!("-")), "moved");
        assert_eq!(check(|items| items[2]["text"] = json!("Close")), "missing");
        assert_eq!(check(|items| items[0]["text"] = json!("open")), "ambiguous");
    }

    #[test]
    fn items_that_share_a_command_key_are_marked() {
        // Save and Save As as AppleWorks has them, one of them marked disabled.
        let mut snapshot = json!({ "menuBar": {
            "menus": [{ "title": "File", "items": [
                { "text": "Save", "cmdKey": "S", "enabled": false },
                { "text": "Save As", "cmdKey": "S", "style": 128 },
                { "text": "Close", "cmdKey": "W" }, { "text": "Revert" }] }],
            "submenus": [{ "title": "Window", "items": [{ "text": "Tile", "cmdKey": "w" }] }]
        } });
        mark_ambiguous_keys(&mut snapshot);
        let bar = &snapshot["menuBar"];
        let marks: Vec<_> = [&bar["menus"][0], &bar["submenus"][0]].into_iter()
            .flat_map(|m| m["items"].as_array().unwrap())
            .map(|i| i.get("cmdKeyAmbiguous").cloned())
            .collect();
        let yes = Some(json!(true));
        assert_eq!(marks, [yes.clone(), yes.clone(), yes.clone(), None, yes]);

        for mut untouched in [dialog(|_| {}), json!({}), json!({ "menuBar": null })] {
            let before = untouched.clone();
            mark_ambiguous_keys(&mut untouched);
            assert_eq!(untouched, before);
        }
    }
}
