//! Shared console gesture, region-capture, pointer-convergence, held-menu, and stale-session
//! mechanics matching `SheepShaver/e2e/tests/fixtures/console-gesture-contract-v1.json` (#156, #161).

use serde_json::Value;

pub const MENU_DRAG_MAX_STEPS: usize = 20;
pub const DEFAULT_CLICK_SETTLE_MS: u64 = 200;
pub const CONVERGED_CLICK_SETTLE_MS: u64 = 3000;
pub const DEFAULT_POINTER_TOLERANCE_PX: i32 = 8;
pub const MAX_COORDINATE: i32 = 4096;
pub const DEFAULT_MENU_BAR_Y: i32 = 10;

pub fn map_display_axis(value: i32, from_extent: i32, to_extent: i32) -> i32 {
    if from_extent <= 1 || to_extent <= 1 {
        return value;
    }
    let clamped = value.clamp(0, from_extent - 1);
    (clamped * (to_extent - 1) + (from_extent - 1) / 2) / (from_extent - 1)
}

/// Map a guest point `(x, y)` to host canvas coordinates, validating bounds `[0, guest_w) x [0, guest_h)`.
pub fn map_guest_to_canvas(
    guest_size: (i32, i32),
    canvas_size: (i32, i32),
    guest_point: (i32, i32),
) -> Result<(i32, i32), String> {
    let (gw, gh) = guest_size;
    let (cw, ch) = canvas_size;
    let (gx, gy) = guest_point;
    if gw <= 0 || gh <= 0 || cw <= 0 || ch <= 0 {
        return Err(format!(
            "Display dimensions must be positive: guest={gw}x{gh}, canvas={cw}x{ch}"
        ));
    }
    if gx < 0 || gy < 0 || gx >= gw || gy >= gh {
        return Err(format!(
            "Guest pointer ({gx}, {gy}) out of bounds for {gw}x{gh}"
        ));
    }
    if (gw, gh) == (cw, ch) {
        return Ok((gx, gy));
    }
    Ok((
        map_display_axis(gx, gw, cw),
        map_display_axis(gy, gh, ch),
    ))
}

/// Validate and map a guest `(left, top, right, bottom)` box to `(canvas_crop_box, cropped_size)`.
pub fn map_region_to_canvas(
    box_rect: [i32; 4],
    guest_size: Option<(i32, i32)>,
    canvas_size: (i32, i32),
) -> Result<([i32; 4], [i32; 2]), String> {
    let [left, top, right, bottom] = box_rect;
    let (cw, ch) = canvas_size;
    if cw <= 0 || ch <= 0 {
        return Err(format!("Canvas size must be positive: {cw}x{ch}"));
    }
    if left < 0 || top < 0 || right <= left || bottom <= top {
        return Err(format!("Invalid capture region box {box_rect:?}"));
    }
    let (ref_w, ref_h) = match guest_size {
        Some((gw, gh)) => {
            if gw <= 0 || gh <= 0 {
                return Err(format!("Guest geometry must be positive: {gw}x{gh}"));
            }
            (gw, gh)
        }
        None => (cw, ch),
    };
    if right > ref_w || bottom > ref_h {
        return Err(format!(
            "Region box {box_rect:?} exceeds {ref_w}x{ref_h} bounds"
        ));
    }
    let crop = if (ref_w, ref_h) == (cw, ch) {
        [left, top, right, bottom]
    } else {
        let ml = map_display_axis(left, ref_w, cw).clamp(0, cw);
        let mt = map_display_axis(top, ref_h, ch).clamp(0, ch);
        let mr = (map_display_axis(right - 1, ref_w, cw) + 1).clamp(0, cw);
        let mb = (map_display_axis(bottom - 1, ref_h, ch) + 1).clamp(0, ch);
        [ml, mt, mr, mb]
    };
    let size = [crop[2] - crop[0], crop[3] - crop[1]];
    if size[0] <= 0 || size[1] <= 0 {
        return Err(format!("Mapped crop size is empty: {size:?}"));
    }
    Ok((crop, size))
}

/// Crop an RGBA/RGB PNG image to `[left, top, right, bottom]` and re-encode as RGBA PNG.
pub fn crop_png_region(png_bytes: &[u8], crop: [i32; 4]) -> Result<Vec<u8>, String> {
    let decoder = png::Decoder::new(std::io::Cursor::new(png_bytes));
    let mut reader = decoder
        .read_info()
        .map_err(|e| format!("Failed to decode PNG frame: {e}"))?;
    let mut buf = vec![0u8; reader.output_buffer_size()];
    let info = reader
        .next_frame(&mut buf)
        .map_err(|e| format!("Failed to read PNG pixels: {e}"))?;
    let src_w = info.width as i32;
    let src_h = info.height as i32;
    let [left, top, right, bottom] = crop;
    if left < 0 || top < 0 || right > src_w || bottom > src_h || right <= left || bottom <= top {
        return Err(format!(
            "Crop rect {crop:?} out of PNG bounds {src_w}x{src_h}"
        ));
    }
    let out_w = (right - left) as usize;
    let out_h = (bottom - top) as usize;
    let channels = match info.color_type {
        png::ColorType::Rgba => 4usize,
        png::ColorType::Rgb => 3usize,
        other => {
            return Err(format!("Unsupported PNG color type for crop: {other:?}"));
        }
    };
    let src_stride = info.line_size;
    let mut out_rgba = Vec::with_capacity(out_w * out_h * 4);
    for y in (top as usize)..(bottom as usize) {
        let row_start = y * src_stride;
        for x in (left as usize)..(right as usize) {
            let px = row_start + x * channels;
            if channels == 4 {
                out_rgba.extend_from_slice(&buf[px..px + 4]);
            } else {
                out_rgba.extend_from_slice(&[buf[px], buf[px + 1], buf[px + 2], 0xff]);
            }
        }
    }
    let mut encoded = Vec::new();
    {
        let mut encoder = png::Encoder::new(&mut encoded, out_w as u32, out_h as u32);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        let mut writer = encoder
            .write_header()
            .map_err(|e| format!("PNG crop header error: {e}"))?;
        writer
            .write_image_data(&out_rgba)
            .map_err(|e| format!("PNG crop write error: {e}"))?;
    }
    Ok(encoded)
}

fn modifier_keycode(name: &str) -> Option<i32> {
    match name {
        "shift" | "lshift" | "shift_l" => Some(0x38),
        "rshift" | "shift_r" => Some(0x7b),
        "ctrl" | "control" | "lctrl" | "control_l" => Some(0x36),
        "rctrl" | "control_r" => Some(0x7d),
        "alt" | "option" | "opt" | "lalt" | "alt_l" | "lopt" | "loption" => Some(0x3a),
        "ralt" | "alt_r" | "ropt" | "roption" => Some(0x7c),
        "super" | "meta" | "cmd" | "command" | "lsuper" | "lmeta" | "lcmd" | "super_l"
        | "meta_l" | "rsuper" | "rmeta" | "rcmd" | "super_r" | "meta_r" => Some(0x37),
        "capslock" | "caps_lock" | "caps" => Some(0x39),
        _ => None,
    }
}

fn is_shift_modifier(code: i32) -> bool {
    code == 0x38 || code == 0x7b
}

fn unshifted_char_keycode(ch: char) -> Option<i32> {
    match ch {
        'a' => Some(0x00),
        'b' => Some(0x0b),
        'c' => Some(0x08),
        'd' => Some(0x02),
        'e' => Some(0x0e),
        'f' => Some(0x03),
        'g' => Some(0x05),
        'h' => Some(0x04),
        'i' => Some(0x22),
        'j' => Some(0x26),
        'k' => Some(0x28),
        'l' => Some(0x25),
        'm' => Some(0x2e),
        'n' => Some(0x2d),
        'o' => Some(0x1f),
        'p' => Some(0x23),
        'q' => Some(0x0c),
        'r' => Some(0x0f),
        's' => Some(0x01),
        't' => Some(0x11),
        'u' => Some(0x20),
        'v' => Some(0x09),
        'w' => Some(0x0d),
        'x' => Some(0x07),
        'y' => Some(0x10),
        'z' => Some(0x06),
        '1' => Some(0x12),
        '2' => Some(0x13),
        '3' => Some(0x14),
        '4' => Some(0x15),
        '5' => Some(0x17),
        '6' => Some(0x16),
        '7' => Some(0x1a),
        '8' => Some(0x1c),
        '9' => Some(0x19),
        '0' => Some(0x1d),
        '`' => Some(0x32),
        '-' => Some(0x1b),
        '=' => Some(0x18),
        '[' => Some(0x21),
        ']' => Some(0x1e),
        '\\' => Some(0x2a),
        ';' => Some(0x29),
        '\'' => Some(0x27),
        ',' => Some(0x2b),
        '.' => Some(0x2f),
        '/' => Some(0x2c),
        ' ' => Some(0x31),
        '\n' | '\r' => Some(0x24),
        '\t' => Some(0x30),
        _ => None,
    }
}

fn shifted_char_base(ch: char) -> Option<char> {
    if ch.is_ascii_uppercase() {
        return Some(ch.to_ascii_lowercase());
    }
    match ch {
        '~' => Some('`'),
        '!' => Some('1'),
        '@' => Some('2'),
        '#' => Some('3'),
        '$' => Some('4'),
        '%' => Some('5'),
        '^' => Some('6'),
        '&' => Some('7'),
        '*' => Some('8'),
        '(' => Some('9'),
        ')' => Some('0'),
        '_' => Some('-'),
        '+' => Some('='),
        '{' => Some('['),
        '}' => Some(']'),
        '|' => Some('\\'),
        ':' => Some(';'),
        '"' => Some('\''),
        '<' => Some(','),
        '>' => Some('.'),
        '?' => Some('/'),
        _ => None,
    }
}

fn named_keycode(lower: &str) -> Option<i32> {
    if let Some(m) = modifier_keycode(lower) {
        return Some(m);
    }
    match lower {
        "return" | "enter" => Some(0x24),
        "tab" => Some(0x30),
        "space" => Some(0x31),
        "bsp" | "backspace" => Some(0x33),
        "delete" | "del" | "forwarddelete" => Some(0x75),
        "insert" | "ins" | "help" => Some(0x72),
        "home" => Some(0x73),
        "end" => Some(0x77),
        "pgup" | "pageup" | "page_up" => Some(0x74),
        "pgdn" | "pagedown" | "page_down" | "pgdown" => Some(0x79),
        "esc" | "escape" => Some(0x35),
        "up" => Some(0x3e),
        "down" => Some(0x3d),
        "left" => Some(0x3b),
        "right" => Some(0x3c),
        "numlock" | "num_lock" | "clear" => Some(0x47),
        "f1" => Some(0x7a),
        "f2" => Some(0x78),
        "f3" => Some(0x63),
        "f4" => Some(0x76),
        "f5" => Some(0x60),
        "f6" => Some(0x61),
        "f7" => Some(0x62),
        "f8" => Some(0x64),
        "f9" => Some(0x65),
        "f10" => Some(0x6d),
        "f11" => Some(0x67),
        "f12" => Some(0x6f),
        "f13" | "printscreen" | "print_screen" => Some(0x69),
        "f14" | "scrolllock" | "scroll_lock" => Some(0x6b),
        "f15" | "pause" => Some(0x71),
        "kp0" | "kp_0" => Some(0x52),
        "kp1" | "kp_1" => Some(0x53),
        "kp2" | "kp_2" => Some(0x54),
        "kp3" | "kp_3" => Some(0x55),
        "kp4" | "kp_4" => Some(0x56),
        "kp5" | "kp_5" => Some(0x57),
        "kp6" | "kp_6" => Some(0x58),
        "kp7" | "kp_7" => Some(0x59),
        "kp8" | "kp_8" => Some(0x5b),
        "kp9" | "kp_9" => Some(0x5c),
        "kp." | "kp_period" | "kp_decimal" => Some(0x41),
        "kp+" | "kp_plus" => Some(0x45),
        "kp-" | "kp_minus" => Some(0x4e),
        "kp*" | "kp_multiply" => Some(0x43),
        "kp/" | "kp_divide" => Some(0x4b),
        "kp_enter" | "kp-enter" => Some(0x4c),
        "kp=" | "kp_equals" => Some(0x51),
        "grave" => Some(0x32),
        "minus" => Some(0x1b),
        "equal" | "equals" => Some(0x18),
        "leftbracket" | "lbracket" | "bracketleft" => Some(0x21),
        "rightbracket" | "rbracket" | "bracketright" => Some(0x1e),
        "backslash" => Some(0x2a),
        "semicolon" => Some(0x29),
        "apostrophe" | "quote" => Some(0x27),
        "comma" => Some(0x2b),
        "period" | "dot" => Some(0x2f),
        "slash" => Some(0x2c),
        _ => None,
    }
}

fn shifted_named_keycode(lower: &str) -> Option<i32> {
    let base = match lower {
        "asciitilde" => '`',
        "exclam" => '1',
        "at" => '2',
        "numbersign" => '3',
        "dollar" => '4',
        "percent" => '5',
        "asciicircum" => '6',
        "ampersand" => '7',
        "asterisk" => '8',
        "parenleft" => '9',
        "parenright" => '0',
        "underscore" => '-',
        "plus" => '=',
        "braceleft" => '[',
        "braceright" => ']',
        "bar" => '\\',
        "colon" => ';',
        "quotedbl" => '\'',
        "less" => ',',
        "greater" => '.',
        "question" => '/',
        _ => return None,
    };
    unshifted_char_keycode(base)
}

pub fn resolve_mac_key_chord(name: &str) -> Result<(Vec<i32>, i32), String> {
    if name.is_empty() {
        return Err("Key name must not be empty".to_string());
    }
    let mut chars = name.chars();
    if let (Some(ch), None) = (chars.next(), chars.next()) {
        if let Some(code) = unshifted_char_keycode(ch) {
            return Ok((Vec::new(), code));
        }
        if let Some(base) = shifted_char_base(ch) {
            return Ok((vec![0x38], unshifted_char_keycode(base).unwrap()));
        }
        return Err(format!("Unsupported key character: {ch:?}"));
    }

    let lower = name.to_ascii_lowercase();
    if let Some(code) = named_keycode(&lower) {
        return Ok((Vec::new(), code));
    }
    if let Some(code) = shifted_named_keycode(&lower) {
        return Ok((vec![0x38], code));
    }

    let mut mods: Vec<i32> = Vec::new();
    let mut rest = name;
    while let Some((head, tail)) = rest.split_once('-') {
        if tail.is_empty() {
            break;
        }
        let Some(mod_code) = modifier_keycode(&head.to_ascii_lowercase()) else {
            break;
        };
        if !mods.contains(&mod_code) {
            mods.push(mod_code);
        }
        rest = tail;
    }

    if mods.is_empty() {
        return Err(format!("Unknown key name: {name:?}"));
    }

    let mut rest_chars = rest.chars();
    if let (Some(ch), None) = (rest_chars.next(), rest_chars.next()) {
        if let Some(code) = unshifted_char_keycode(ch) {
            return Ok((mods, code));
        }
        if let Some(base) = shifted_char_base(ch) {
            if !mods.iter().any(|&m| is_shift_modifier(m)) {
                mods.push(0x38);
            }
            return Ok((mods, unshifted_char_keycode(base).unwrap()));
        }
        return Err(format!("Unsupported key character in chord {name:?}: {ch:?}"));
    }

    let rest_lower = rest.to_ascii_lowercase();
    if let Some(code) = named_keycode(&rest_lower) {
        return Ok((mods, code));
    }
    if let Some(code) = shifted_named_keycode(&rest_lower) {
        if !mods.iter().any(|&m| is_shift_modifier(m)) {
            mods.push(0x38);
        }
        return Ok((mods, code));
    }

    Err(format!("Unknown key {rest:?} in chord {name:?}"))
}

pub fn key_chord_events(name: &str) -> Result<Vec<(i32, bool)>, String> {
    let (mods, keycode) = resolve_mac_key_chord(name)?;
    let mut events = Vec::with_capacity(mods.len() * 2 + 2);
    for &m in &mods {
        events.push((m, true));
    }
    events.push((keycode, true));
    events.push((keycode, false));
    for &m in mods.iter().rev() {
        events.push((m, false));
    }
    Ok(events)
}

fn raw_char_keycode(ch: char) -> Result<i32, String> {
    if let Some(code) = unshifted_char_keycode(ch) {
        return Ok(code);
    }
    if let Some(base) = shifted_char_base(ch) {
        return Ok(unshifted_char_keycode(base).unwrap());
    }
    Err(format!("Unsupported key character: {ch:?}"))
}

pub fn type_text_events(text: &str) -> Result<Vec<(i32, bool)>, String> {
    // Validate whole string before emitting any events.
    let mut per_char = Vec::with_capacity(text.len());
    for ch in text.chars() {
        let mut s = [0u8; 4];
        per_char.push(key_chord_events(ch.encode_utf8(&mut s))?);
    }
    let mut events = Vec::new();
    for evs in per_char {
        events.extend(evs);
    }
    Ok(events)
}

pub fn type_text_with_modifier_events(
    text: &str,
    modifier: &str,
) -> Result<Vec<(i32, bool)>, String> {
    let mod_code = modifier_keycode(&modifier.to_ascii_lowercase())
        .ok_or_else(|| format!("Unknown modifier {modifier:?}"))?;
    let mut char_codes = Vec::with_capacity(text.len());
    for ch in text.chars() {
        char_codes.push(raw_char_keycode(ch)?);
    }
    let mut events = Vec::with_capacity(char_codes.len() * 2 + 2);
    events.push((mod_code, true));
    for code in char_codes {
        events.push((code, true));
        events.push((code, false));
    }
    events.push((mod_code, false));
    Ok(events)
}

pub fn pointer_within_tolerance(actual: (i32, i32), target: (i32, i32), tolerance_px: i32) -> bool {
    (actual.0 - target.0).abs() <= tolerance_px && (actual.1 - target.1).abs() <= tolerance_px
}

/// Evaluate pointer convergence over an observed cursor sample stream without ever clicking if
/// unconverged (`console-gesture-contract-v1.json`).
pub fn evaluate_pointer_convergence(
    samples: &[(i32, i32)],
    target_guest: (i32, i32),
    tolerance_px: i32,
) -> bool {
    samples
        .iter()
        .any(|&sample| pointer_within_tolerance(sample, target_guest, tolerance_px))
}

pub fn interpolate_drag(from: (i32, i32), to: (i32, i32)) -> Vec<(i32, i32)> {
    let distance = (to.0 - from.0).abs().max((to.1 - from.1).abs());
    if distance <= 0 {
        return vec![to];
    }
    let steps = MENU_DRAG_MAX_STEPS.min(distance as usize) as i32;
    let mut points = Vec::with_capacity(steps as usize);
    for idx in 1..=steps {
        let ix = from.0 + ((to.0 - from.0) * idx + steps / 2).div_euclid(steps);
        let iy = from.1 + ((to.1 - from.1) * idx + steps / 2).div_euclid(steps);
        points.push((ix, iy));
    }
    points
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum GestureStep {
    Pointer(i32, i32),
    Button(i32, bool),
    Capture(usize),
}

pub fn plan_menu_select(menu: (i32, i32), item: (i32, i32)) -> Vec<GestureStep> {
    let mut steps = vec![GestureStep::Pointer(menu.0, menu.1), GestureStep::Button(0, true)];
    for pt in interpolate_drag(menu, item) {
        steps.push(GestureStep::Pointer(pt.0, pt.1));
    }
    steps.push(GestureStep::Button(0, false));
    steps
}

pub fn plan_open_menu_and_capture(menu: (i32, i32)) -> Vec<GestureStep> {
    vec![
        GestureStep::Pointer(menu.0, menu.1),
        GestureStep::Button(0, true),
        GestureStep::Capture(1),
        GestureStep::Pointer(menu.0, menu.1),
        GestureStep::Button(0, false),
    ]
}

pub fn plan_held_click(target: (i32, i32)) -> Vec<GestureStep> {
    vec![
        GestureStep::Pointer(target.0, target.1),
        GestureStep::Button(0, true),
        GestureStep::Button(0, false),
    ]
}

pub fn plan_open_submenu_and_capture(menu: (i32, i32), item: (i32, i32)) -> Vec<GestureStep> {
    let mut steps = vec![GestureStep::Pointer(menu.0, menu.1), GestureStep::Button(0, true)];
    for pt in interpolate_drag(menu, item) {
        steps.push(GestureStep::Pointer(pt.0, pt.1));
    }
    steps.push(GestureStep::Capture(1));
    steps.push(GestureStep::Pointer(menu.0, menu.1));
    steps.push(GestureStep::Button(0, false));
    steps
}

pub fn validate_held_menu_bounds(
    bounds: [i32; 4],
    guest_size: Option<(i32, i32)>,
) -> Result<(i32, i32), String> {
    let [left, top, right, bottom] = bounds;
    if left >= right || top >= bottom || left < 0 || top < 0 {
        return Err(format!("Held-menu bounds {bounds:?} are empty or inverted"));
    }
    if let Some((gw, gh)) = guest_size {
        if right > gw || bottom > gh {
            return Err(format!(
                "Held-menu bounds {bounds:?} exceed guest dimensions {gw}x{gh}"
            ));
        }
    }
    Ok(((left + right) / 2, (top + bottom) / 2))
}

pub fn plan_held_menu_review_select(
    origin: (i32, i32),
    bounds: [i32; 4],
    guest_size: Option<(i32, i32)>,
) -> Result<(Vec<GestureStep>, (i32, i32)), Vec<GestureStep>> {
    match validate_held_menu_bounds(bounds, guest_size) {
        Ok(target) => {
            let mut steps = vec![
                GestureStep::Pointer(origin.0, origin.1),
                GestureStep::Button(0, true),
                GestureStep::Capture(1),
            ];
            for pt in interpolate_drag(origin, target) {
                steps.push(GestureStep::Pointer(pt.0, pt.1));
            }
            steps.push(GestureStep::Button(0, false));
            Ok((steps, target))
        }
        Err(_) => Err(vec![
            GestureStep::Pointer(origin.0, origin.1),
            GestureStep::Button(0, false),
        ]),
    }
}

pub fn plan_submenu_select(
    menu: (i32, i32),
    parent: (i32, i32),
    item: (i32, i32),
) -> Vec<GestureStep> {
    let waypoints = [menu, parent, (item.0, parent.1), item];
    let mut steps = vec![GestureStep::Pointer(menu.0, menu.1), GestureStep::Button(0, true)];
    let mut cur = menu;
    for &wp in &waypoints[1..] {
        for pt in interpolate_drag(cur, wp) {
            steps.push(GestureStep::Pointer(pt.0, pt.1));
        }
        cur = wp;
    }
    steps.push(GestureStep::Button(0, false));
    steps
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SessionSnapshot {
    pub session_id: u64,
    pub peer_pid: u32,
    pub epoch: u64,
    pub generation: u64,
    pub sequence: u64,
    pub canvas_size: (i32, i32),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StaleSessionReason {
    Restart,
    Resize,
    Exit,
    StaleFrame,
}

impl StaleSessionReason {
    pub fn as_str(self) -> &'static str {
        match self {
            StaleSessionReason::Restart => "restart",
            StaleSessionReason::Resize => "resize",
            StaleSessionReason::Exit => "exit",
            StaleSessionReason::StaleFrame => "stale_frame",
        }
    }
}

pub fn validate_session_continuity(
    before: &SessionSnapshot,
    after: &SessionSnapshot,
    pinned_generation: bool,
) -> Result<(), StaleSessionReason> {
    if after.peer_pid == 0 || after.peer_pid != before.peer_pid {
        return Err(StaleSessionReason::Exit);
    }
    if after.epoch != before.epoch || after.session_id != before.session_id {
        return Err(StaleSessionReason::Restart);
    }
    if pinned_generation {
        if after.canvas_size != before.canvas_size {
            return Err(StaleSessionReason::Resize);
        }
        // `RpcFrameTracker` reports generation=0 before the first `capture_frame`, while
        // `video_sdl3.cpp` starts `s_console_frame_generation` at 1. Do not treat initial
        // 0 -> >=1 attachment as a resize; enforce exact generation equality once >= 1.
        if before.generation > 0 && after.generation != before.generation {
            return Err(StaleSessionReason::Resize);
        }
    }
    if before.generation > 0
        && (after.generation < before.generation
            || (after.generation == before.generation && after.sequence < before.sequence))
    {
        return Err(StaleSessionReason::StaleFrame);
    }
    Ok(())
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MenuTargetInfo {
    pub title_center: (i32, i32),
    pub bar_height: i32,
    pub menu_left: i32,
    pub menu_width: Option<i32>,
    pub menu_height: Option<i32>,
    pub target_item_index: usize,
    pub items_is_separator: Vec<bool>,
    pub explicit_item_bounds: Option<[i32; 4]>,
}

fn menu_title_matches(menu: &Value, target: &str) -> bool {
    let title = menu
        .get("title")
        .or_else(|| menu.get("name"))
        .and_then(|v| v.as_str())
        .unwrap_or("");
    if title.eq_ignore_ascii_case(target) {
        return true;
    }
    if target.eq_ignore_ascii_case("apple") || target == "\u{0014}" || target == "\u{f8ff}" {
        return menu.get("role").and_then(|v| v.as_str()) == Some("apple");
    }
    false
}

/// Internal menu-bar hit-testing against `ui_introspect.cpp`'s `menuBar` JSON schema
/// (`height`, `menus[].{menuLeft, menuTitleRight, menuWidth, menuHeight, items[].{text, enabled}}`),
/// returning zero UI text to the MCP client.
pub fn resolve_menu_target(
    snapshot: &Value,
    menu_title: &str,
    item_title: &str,
) -> Result<MenuTargetInfo, String> {
    let menu_bar = snapshot.get("menuBar");
    let bar_height = menu_bar
        .and_then(|mb| mb.get("height"))
        .and_then(|v| v.as_i64())
        .map(|h| h as i32)
        .filter(|&h| h > 0)
        .unwrap_or(20);
    let menus = menu_bar
        .and_then(|mb| mb.get("menus"))
        .or_else(|| snapshot.get("menus"))
        .and_then(|v| v.as_array())
        .ok_or_else(|| "UI snapshot does not contain menuBar.menus".to_string())?;
    let target_menu = menu_title.trim();
    let target_item = item_title.trim();
    for menu in menus {
        if !menu_title_matches(menu, target_menu) {
            continue;
        }
        if menu.get("enabled").and_then(|v| v.as_bool()) == Some(false) {
            return Err(format!("Menu '{target_menu}' is currently disabled"));
        }
        let menu_left_opt = menu.get("menuLeft").and_then(|v| v.as_i64()).map(|v| v as i32);
        let menu_title_right_opt = menu
            .get("menuTitleRight")
            .and_then(|v| v.as_i64())
            .map(|v| v as i32);
        let title_center = match (menu_left_opt, menu_title_right_opt) {
            (Some(l), Some(r)) if r > l => ((l + r) / 2, bar_height / 2),
            _ => extract_bounds_center(menu)
                .ok_or_else(|| format!("Menu '{target_menu}' has no title bounds"))?,
        };
        let menu_left = menu_left_opt
            .or_else(|| extract_bounds_rect(menu).map(|r| r[0]))
            .unwrap_or(title_center.0.saturating_sub(12));
        let menu_width = menu
            .get("menuWidth")
            .and_then(|v| v.as_i64())
            .map(|v| v as i32)
            .filter(|&v| v > 0);
        let menu_height = menu
            .get("menuHeight")
            .and_then(|v| v.as_i64())
            .map(|v| v as i32)
            .filter(|&v| v > 0);
        let items = menu
            .get("items")
            .and_then(|v| v.as_array())
            .ok_or_else(|| format!("Menu '{target_menu}' has no items"))?;
        let mut items_is_separator = Vec::with_capacity(items.len());
        let mut matched_idx = None;
        let mut explicit_item_bounds = None;
        for (idx, item) in items.iter().enumerate() {
            let text = item
                .get("text")
                .or_else(|| item.get("title"))
                .or_else(|| item.get("name"))
                .and_then(|v| v.as_str())
                .unwrap_or("");
            let trimmed = text.trim();
            items_is_separator.push(trimmed == "-" || trimmed.starts_with("(-"));
            if trimmed.eq_ignore_ascii_case(target_item) {
                if items_is_separator[idx] {
                    return Err(format!("'{target_item}' is a separator, not a menu item"));
                }
                // Two rows with one name give no way to tell which the caller meant.
                if matched_idx.is_some() {
                    return Err(format!(
                        "Menu '{target_menu}' has more than one item named '{target_item}'"
                    ));
                }
                matched_idx = Some(idx);
                explicit_item_bounds = extract_bounds_rect(item);
            }
        }
        let target_item_index = matched_idx.ok_or_else(|| {
            format!("Menu item '{target_item}' was not found in menu '{target_menu}'")
        })?;
        let matched = &items[target_item_index];
        if matched.get("enabled").and_then(|v| v.as_bool()) == Some(false) {
            return Err(format!("Menu item '{target_item}' is disabled"));
        }
        // Mac OS ignores a release over a submenu's parent, so the gesture would do nothing.
        // This refuses the parent only. Choosing an item inside the submenu is not supported yet.
        if matched.get("submenu").is_some_and(|v| !v.is_null()) {
            return Err(format!(
                "Menu item '{target_item}' opens a submenu and cannot be selected itself"
            ));
        }
        return Ok(MenuTargetInfo {
            title_center,
            bar_height,
            menu_left,
            menu_width,
            menu_height,
            target_item_index,
            items_is_separator,
            explicit_item_bounds,
        });
    }
    Err(format!("Menu '{target_menu}' was not found in menu bar"))
}

pub fn locate_menu_item_bounds_from_frame_or_geometry(
    target: &MenuTargetInfo,
    png_bytes: Option<&[u8]>,
    guest_size: Option<(i32, i32)>,
) -> Result<[i32; 4], String> {
    if let Some(bounds) = target.explicit_item_bounds {
        return Ok(bounds);
    }
    if let Some(bytes) = png_bytes {
        if let Some(bounds) = locate_menu_item_bounds_visual(target, bytes, guest_size) {
            return Ok(bounds);
        }
    }
    compute_menu_item_bounds_from_geometry(target)
}

pub fn compute_menu_item_bounds_from_geometry(target: &MenuTargetInfo) -> Result<[i32; 4], String> {
    if target.items_is_separator.is_empty()
        || target.target_item_index >= target.items_is_separator.len()
    {
        return Err("Menu target has no items".to_string());
    }
    let width = target.menu_width.unwrap_or(140).max(24);
    let weights: Vec<i32> = target
        .items_is_separator
        .iter()
        .map(|&sep| if sep { 10 } else { 18 })
        .collect();
    let total_weight: i32 = weights.iter().sum();
    let height = target.menu_height.unwrap_or(total_weight + 2).max(16);
    let inner_left = target.menu_left + 1;
    let inner_right = target.menu_left + width - 1;
    let inner_top = target.bar_height + 1;
    let inner_bottom = target.bar_height + height - 1;
    let inner_h = (inner_bottom - inner_top).max(target.items_is_separator.len() as i32 * 4);

    let mut acc = 0i32;
    for (idx, &w) in weights.iter().enumerate() {
        let next_acc = acc + w;
        if idx == target.target_item_index {
            let y0 = inner_top + (acc * inner_h) / total_weight;
            let y1 = inner_top + (next_acc * inner_h) / total_weight;
            let safe_y1 = y1.max(y0 + 4);
            return Ok([inner_left, y0, inner_right, safe_y1]);
        }
        acc = next_acc;
    }
    Err("Menu item index out of range".to_string())
}

fn is_dark_border_rgb(r: u8, g: u8, b: u8) -> bool {
    (r as i32) <= 95 && (g as i32) <= 95 && (b as i32) <= 95
}

fn is_light_bg_rgb(r: u8, g: u8, b: u8) -> bool {
    (r as i32) >= 145 && (g as i32) >= 145 && (b as i32) >= 145
}

fn locate_menu_item_bounds_visual(
    target: &MenuTargetInfo,
    png_bytes: &[u8],
    guest_size: Option<(i32, i32)>,
) -> Option<[i32; 4]> {
    let decoder = png::Decoder::new(std::io::Cursor::new(png_bytes));
    let mut reader = decoder.read_info().ok()?;
    let mut buf = vec![0u8; reader.output_buffer_size()];
    let info = reader.next_frame(&mut buf).ok()?;
    let src_w = info.width as i32;
    let src_h = info.height as i32;
    let channels = match info.color_type {
        png::ColorType::Rgba => 4usize,
        png::ColorType::Rgb => 3usize,
        _ => return None,
    };
    let (gw, gh) = guest_size.unwrap_or((src_w, src_h));
    if gw <= 0 || gh <= 0 || src_w <= 0 || src_h <= 0 {
        return None;
    }
    let pixel = |gx: i32, gy: i32| -> (u8, u8, u8) {
        let sx = map_display_axis(gx, gw, src_w).clamp(0, src_w - 1) as usize;
        let sy = map_display_axis(gy, gh, src_h).clamp(0, src_h - 1) as usize;
        let idx = sy * info.line_size + sx * channels;
        (buf[idx], buf[idx + 1], buf[idx + 2])
    };

    let min_x = (target.menu_left - 8).max(0);
    let max_x = (target.menu_left + 8).min(gw - 20);
    let min_y = (target.bar_height - 4).max(0);
    let max_y = (target.bar_height + 4).min(gh - 20);

    let mut best_box: Option<(i32, [i32; 4])> = None;
    if let (Some(exp_w), Some(exp_h)) = (target.menu_width, target.menu_height) {
        for y_top in min_y..=max_y {
            for left in min_x..=max_x {
                let right_border = left + exp_w - 1;
                let y_bot = y_top + exp_h - 1;
                if right_border >= gw
                    || y_bot >= gh
                    || right_border <= left + 16
                    || y_bot <= y_top + 12
                {
                    continue;
                }
                let (tl_r, tl_g, tl_b) = pixel(left, y_top);
                let (tr_r, tr_g, tr_b) = pixel(right_border, y_top);
                let (bl_r, bl_g, bl_b) = pixel(left, y_bot);
                let (br_r, br_g, br_b) = pixel(right_border, y_bot);
                if !is_dark_border_rgb(tl_r, tl_g, tl_b)
                    || !is_dark_border_rgb(tr_r, tr_g, tr_b)
                    || !is_dark_border_rgb(bl_r, bl_g, bl_b)
                    || !is_dark_border_rgb(br_r, br_g, br_b)
                {
                    continue;
                }
                let mid = pixel((left + right_border) / 2, (y_top + y_bot) / 2);
                if !is_light_bg_rgb(mid.0, mid.1, mid.2) {
                    continue;
                }
                let penalty = (left - target.menu_left).abs() + (y_top - target.bar_height).abs();
                if best_box.is_none_or(|(best_p, _)| penalty < best_p) {
                    best_box = Some((penalty, [left, y_top, right_border + 1, y_bot + 1]));
                }
            }
        }
    } else {
        // When Classic Mac OS reports sentinel -1 for unmeasured menuWidth/menuHeight, scan
        // the captured framebuffer from the top-left corner near (menu_left, bar_height)
        // for the drawn 1px dark Platinum border enclosing a light menu interior.
        for y_top in min_y..=max_y {
            for left in min_x..=max_x {
                let tl = pixel(left, y_top);
                let side = pixel(left, y_top + 4);
                let inside = pixel(left + 2, y_top + 4);
                if !is_dark_border_rgb(tl.0, tl.1, tl.2)
                    || !is_dark_border_rgb(side.0, side.1, side.2)
                    || !is_light_bg_rgb(inside.0, inside.1, inside.2)
                {
                    continue;
                }
                let max_r = (gw - 1).min(left + 380);
                let mut found_right = None;
                for rx in (left + 24)..=max_r {
                    let rb = pixel(rx, y_top + 4);
                    let r_top = pixel(rx, y_top);
                    let r_in = pixel(rx - 1, y_top + 4);
                    if is_dark_border_rgb(rb.0, rb.1, rb.2)
                        && is_dark_border_rgb(r_top.0, r_top.1, r_top.2)
                        && is_light_bg_rgb(r_in.0, r_in.1, r_in.2)
                    {
                        found_right = Some(rx);
                        break;
                    }
                }
                let Some(right_border) = found_right else {
                    continue;
                };
                if let Some(exp_w) = target.menu_width {
                    if (right_border - left + 1 - exp_w).abs() > 8 {
                        continue;
                    }
                }
                let max_b = (gh - 1).min(y_top + 460);
                let mid_x = (left + right_border) / 2;
                let mut found_bot = None;
                for by in (y_top + 16)..=max_b {
                    let b_l = pixel(left, by);
                    let b_l2 = pixel(left + 2, by);
                    let b_m = pixel(mid_x, by);
                    let b_r2 = pixel(right_border - 2, by);
                    let b_r = pixel(right_border, by);
                    let above = pixel(left + 2, by - 1);
                    if is_dark_border_rgb(b_l.0, b_l.1, b_l.2)
                        && is_dark_border_rgb(b_l2.0, b_l2.1, b_l2.2)
                        && is_dark_border_rgb(b_m.0, b_m.1, b_m.2)
                        && is_dark_border_rgb(b_r2.0, b_r2.1, b_r2.2)
                        && is_dark_border_rgb(b_r.0, b_r.1, b_r.2)
                        && is_light_bg_rgb(above.0, above.1, above.2)
                    {
                        found_bot = Some(by);
                        break;
                    }
                }
                let Some(y_bot) = found_bot else {
                    continue;
                };
                let penalty = (left - target.menu_left).abs() + (y_top - target.bar_height).abs();
                if best_box.is_none_or(|(best_p, _)| penalty < best_p) {
                    best_box = Some((penalty, [left, y_top, right_border + 1, y_bot + 1]));
                }
            }
        }
    }

    let [bl, bt, br, bb] = best_box?.1;
    let inner_left = bl + 1;
    let inner_right = br - 1;
    let inner_top = bt + 1;
    let inner_bottom = bb - 1;
    let inner_h = (inner_bottom - inner_top).max(1);
    let weights: Vec<i32> = target
        .items_is_separator
        .iter()
        .map(|&sep| if sep { 10 } else { 18 })
        .collect();
    let total_weight: i32 = weights.iter().sum::<i32>().max(1);
    let mut acc = 0i32;
    for (idx, &w) in weights.iter().enumerate() {
        let next_acc = acc + w;
        if idx == target.target_item_index {
            let y0 = inner_top + (acc * inner_h) / total_weight;
            let y1 = inner_top + (next_acc * inner_h) / total_weight;
            return Some([inner_left, y0, inner_right, y1.max(y0 + 4)]);
        }
        acc = next_acc;
    }
    None
}

pub fn find_menu_center(snapshot: &Value, menu_title: &str) -> Result<(i32, i32), String> {
    let menu_bar = snapshot.get("menuBar");
    let bar_height = menu_bar
        .and_then(|mb| mb.get("height"))
        .and_then(|v| v.as_i64())
        .map(|h| h as i32)
        .filter(|&h| h > 0)
        .unwrap_or(20);
    let menus = menu_bar
        .and_then(|mb| mb.get("menus"))
        .or_else(|| snapshot.get("menus"))
        .and_then(|v| v.as_array())
        .ok_or_else(|| "UI snapshot does not contain menuBar.menus".to_string())?;
    let target = menu_title.trim();
    for menu in menus {
        if menu_title_matches(menu, target) {
            if let (Some(l), Some(r)) = (
                menu.get("menuLeft").and_then(|v| v.as_i64()).map(|v| v as i32),
                menu.get("menuTitleRight").and_then(|v| v.as_i64()).map(|v| v as i32),
            ) {
                if r > l {
                    return Ok(((l + r) / 2, bar_height / 2));
                }
            }
            if let Some((cx, cy)) = extract_bounds_center(menu) {
                return Ok((cx, cy));
            }
        }
    }
    Err(format!("Menu '{target}' was not found in menu bar"))
}

pub fn find_menu_item_bounds(snapshot: &Value, menu_title: &str, item_title: &str) -> Option<[i32; 4]> {
    let target = resolve_menu_target(snapshot, menu_title, item_title).ok()?;
    locate_menu_item_bounds_from_frame_or_geometry(&target, None, None).ok()
}

fn extract_bounds_rect(obj: &Value) -> Option<[i32; 4]> {
    let b = obj.get("bounds").or_else(|| obj.get("rect")).unwrap_or(obj);
    if let Some(arr) = b.as_array() {
        if arr.len() == 4 {
            let l = arr[0].as_i64()? as i32;
            let t = arr[1].as_i64()? as i32;
            let r = arr[2].as_i64()? as i32;
            let bot = arr[3].as_i64()? as i32;
            return Some([l, t, r, bot]);
        }
    }
    let left = b.get("left").or_else(|| b.get("x")).and_then(|v| v.as_i64())? as i32;
    let top = b.get("top").or_else(|| b.get("y")).and_then(|v| v.as_i64())? as i32;
    if let (Some(right), Some(bottom)) = (
        b.get("right").and_then(|v| v.as_i64()),
        b.get("bottom").and_then(|v| v.as_i64()),
    ) {
        return Some([left, top, right as i32, bottom as i32]);
    }
    let w = b.get("width").and_then(|v| v.as_i64())? as i32;
    let h = b.get("height").and_then(|v| v.as_i64())? as i32;
    Some([left, top, left + w, top + h])
}

fn extract_bounds_center(obj: &Value) -> Option<(i32, i32)> {
    let [l, t, r, b] = extract_bounds_rect(obj)?;
    if r <= l || b <= t {
        return None;
    }
    Some(((l + r) / 2, (t + b) / 2))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn load_shared_gesture_fixture() -> Value {
        let fixture_path = crate::test_support::repo_root()
            .join("SheepShaver/e2e/tests/fixtures/console-gesture-contract-v1.json");
        let raw = std::fs::read_to_string(&fixture_path)
            .unwrap_or_else(|e| panic!("Cannot read {}: {e}", fixture_path.display()));
        serde_json::from_str(&raw).expect("parse console-gesture-contract-v1.json")
    }

    #[test]
    fn shared_wave1_step2_gesture_contract_fixtures_all_pass() {
        let fix = load_shared_gesture_fixture();
        assert_eq!(fix["contract_id"], "console-gesture-contract-v1");

        // 1. Constants parity
        assert_eq!(fix["constants"]["menu_drag_max_steps"], MENU_DRAG_MAX_STEPS as i64);
        assert_eq!(fix["constants"]["default_click_settle_ms"], DEFAULT_CLICK_SETTLE_MS);
        assert_eq!(fix["constants"]["converged_click_settle_ms"], CONVERGED_CLICK_SETTLE_MS);
        assert_eq!(fix["constants"]["default_pointer_tolerance_px"], DEFAULT_POINTER_TOLERANCE_PX);
        assert_eq!(fix["constants"]["max_coordinate"], MAX_COORDINATE);
        assert_eq!(fix["constants"]["default_menu_bar_y"], DEFAULT_MENU_BAR_Y);

        // 2. Geometry mapping cases
        for case in fix["geometry_mapping_cases"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let gs = (
                case["guest_size"][0].as_i64().unwrap() as i32,
                case["guest_size"][1].as_i64().unwrap() as i32,
            );
            let cs = (
                case["canvas_size"][0].as_i64().unwrap() as i32,
                case["canvas_size"][1].as_i64().unwrap() as i32,
            );
            let gp = (
                case["guest_point"][0].as_i64().unwrap() as i32,
                case["guest_point"][1].as_i64().unwrap() as i32,
            );
            let res = map_guest_to_canvas(gs, cs, gp);
            if case["expect_error"].as_bool().unwrap() {
                assert!(res.is_err(), "{id} expected error, got {res:?}");
            } else {
                let expected = (
                    case["expected_canvas_point"][0].as_i64().unwrap() as i32,
                    case["expected_canvas_point"][1].as_i64().unwrap() as i32,
                );
                assert_eq!(res.unwrap(), expected, "{id}");
            }
        }

        // 3. Region capture cases
        for case in fix["region_capture_cases"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let gs = case["guest_size"].as_array().map(|a| {
                (a[0].as_i64().unwrap() as i32, a[1].as_i64().unwrap() as i32)
            });
            let cs = (
                case["canvas_size"][0].as_i64().unwrap() as i32,
                case["canvas_size"][1].as_i64().unwrap() as i32,
            );
            let b = case["box"].as_array().unwrap();
            let box_rect = [
                b[0].as_i64().unwrap() as i32,
                b[1].as_i64().unwrap() as i32,
                b[2].as_i64().unwrap() as i32,
                b[3].as_i64().unwrap() as i32,
            ];
            let res = map_region_to_canvas(box_rect, gs, cs);
            if case["expect_error"].as_bool().unwrap() {
                assert!(res.is_err(), "{id} expected error, got {res:?}");
            } else {
                let (crop, size) = res.unwrap();
                let exp_crop: Vec<i32> = case["expected_canvas_crop"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .map(|v| v.as_i64().unwrap() as i32)
                    .collect();
                let exp_size: Vec<i32> = case["expected_size"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .map(|v| v.as_i64().unwrap() as i32)
                    .collect();
                assert_eq!(crop.to_vec(), exp_crop, "{id}");
                assert_eq!(size.to_vec(), exp_size, "{id}");
            }
        }

        // 4. Keyboard cases
        for case in fix["keyboard_cases"]["chords"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let name = case["name"].as_str().unwrap();
            let expected: Vec<(i32, bool)> = case["expected_events"]
                .as_array()
                .unwrap()
                .iter()
                .map(|pair| (pair[0].as_i64().unwrap() as i32, pair[1].as_bool().unwrap()))
                .collect();
            assert_eq!(key_chord_events(name).unwrap(), expected, "{id}");
        }
        for case in fix["keyboard_cases"]["type_text"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let text = case["text"].as_str().unwrap();
            let expected: Vec<(i32, bool)> = case["expected_events"]
                .as_array()
                .unwrap()
                .iter()
                .map(|pair| (pair[0].as_i64().unwrap() as i32, pair[1].as_bool().unwrap()))
                .collect();
            assert_eq!(type_text_events(text).unwrap(), expected, "{id}");
        }
        for case in fix["keyboard_cases"]["type_text_with_modifier"]
            .as_array()
            .unwrap()
        {
            let id = case["id"].as_str().unwrap();
            let text = case["text"].as_str().unwrap();
            let modifier = case["modifier"].as_str().unwrap();
            let expected: Vec<(i32, bool)> = case["expected_events"]
                .as_array()
                .unwrap()
                .iter()
                .map(|pair| (pair[0].as_i64().unwrap() as i32, pair[1].as_bool().unwrap()))
                .collect();
            assert_eq!(
                type_text_with_modifier_events(text, modifier).unwrap(),
                expected,
                "{id}"
            );
        }
        for case in fix["keyboard_cases"]["invalid_inputs_emit_no_events"]
            .as_array()
            .unwrap()
        {
            let kind = case["kind"].as_str().unwrap();
            let val = case["value"].as_str().unwrap();
            match kind {
                "key" => assert!(key_chord_events(val).is_err()),
                "type_text" => assert!(type_text_events(val).is_err()),
                "type_text_with_modifier" => {
                    let mod_name = case["modifier"].as_str().unwrap();
                    assert!(type_text_with_modifier_events(val, mod_name).is_err());
                }
                other => panic!("unexpected keyboard kind {other}"),
            }
        }

        // 5. Pointer convergence cases
        for case in fix["pointer_convergence_cases"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let gs = (
                case["guest_size"][0].as_i64().unwrap() as i32,
                case["guest_size"][1].as_i64().unwrap() as i32,
            );
            let cs = (
                case["canvas_size"][0].as_i64().unwrap() as i32,
                case["canvas_size"][1].as_i64().unwrap() as i32,
            );
            let tg = (
                case["target_guest_point"][0].as_i64().unwrap() as i32,
                case["target_guest_point"][1].as_i64().unwrap() as i32,
            );
            let exp_cp = (
                case["expected_canvas_point"][0].as_i64().unwrap() as i32,
                case["expected_canvas_point"][1].as_i64().unwrap() as i32,
            );
            assert_eq!(map_guest_to_canvas(gs, cs, tg).unwrap(), exp_cp, "{id}");
            let tol = case["tolerance_px"].as_i64().unwrap() as i32;
            let samples: Vec<(i32, i32)> = case["cursor_samples"]
                .as_array()
                .unwrap()
                .iter()
                .map(|p| (p[0].as_i64().unwrap() as i32, p[1].as_i64().unwrap() as i32))
                .collect();
            assert_eq!(
                evaluate_pointer_convergence(&samples, tg, tol),
                case["expect_click"].as_bool().unwrap(),
                "{id}"
            );
        }

        // 6. Held menu and drag cases
        let drags = &fix["held_menu_and_drag_cases"]["drag_interpolations"];
        for case in drags.as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let from = (
                case["from"][0].as_i64().unwrap() as i32,
                case["from"][1].as_i64().unwrap() as i32,
            );
            let to = (
                case["to"][0].as_i64().unwrap() as i32,
                case["to"][1].as_i64().unwrap() as i32,
            );
            let pts = interpolate_drag(from, to);
            assert_eq!(
                pts.len(),
                case["expected_step_count"].as_u64().unwrap() as usize,
                "{id}"
            );
            let exp: Vec<(i32, i32)> = case["expected_points"]
                .as_array()
                .unwrap()
                .iter()
                .map(|p| (p[0].as_i64().unwrap() as i32, p[1].as_i64().unwrap() as i32))
                .collect();
            assert_eq!(pts, exp, "{id}");
        }

        let ms = &fix["held_menu_and_drag_cases"]["menu_select"];
        let ms_steps = plan_menu_select(
            (ms["menu"][0].as_i64().unwrap() as i32, ms["menu"][1].as_i64().unwrap() as i32),
            (ms["item"][0].as_i64().unwrap() as i32, ms["item"][1].as_i64().unwrap() as i32),
        );
        let pointers: Vec<(i32, i32)> = ms_steps
            .iter()
            .filter_map(|s| match s {
                GestureStep::Pointer(x, y) => Some((*x, *y)),
                _ => None,
            })
            .collect();
        let buttons: Vec<(i32, bool)> = ms_steps
            .iter()
            .filter_map(|s| match s {
                GestureStep::Button(b, d) => Some((*b, *d)),
                _ => None,
            })
            .collect();
        assert_eq!(
            *pointers.first().unwrap(),
            (
                ms["expected_first_pointer"][0].as_i64().unwrap() as i32,
                ms["expected_first_pointer"][1].as_i64().unwrap() as i32
            )
        );
        assert_eq!(
            *pointers.last().unwrap(),
            (
                ms["expected_last_pointer"][0].as_i64().unwrap() as i32,
                ms["expected_last_pointer"][1].as_i64().unwrap() as i32
            )
        );
        assert_eq!(buttons, vec![(0, true), (0, false)]);

        let om = &fix["held_menu_and_drag_cases"]["open_menu_and_capture"];
        let om_steps = plan_open_menu_and_capture((
            om["menu"][0].as_i64().unwrap() as i32,
            om["menu"][1].as_i64().unwrap() as i32,
        ));
        assert_eq!(
            om_steps,
            vec![
                GestureStep::Pointer(120, 10),
                GestureStep::Button(0, true),
                GestureStep::Capture(1),
                GestureStep::Pointer(120, 10),
                GestureStep::Button(0, false),
            ]
        );

        let hc = &fix["held_menu_and_drag_cases"]["held_click"];
        let hc_steps = plan_held_click((
            hc["target"][0].as_i64().unwrap() as i32,
            hc["target"][1].as_i64().unwrap() as i32,
        ));
        assert_eq!(
            hc_steps,
            vec![
                GestureStep::Pointer(80, 90),
                GestureStep::Button(0, true),
                GestureStep::Button(0, false),
            ]
        );

        let os = &fix["held_menu_and_drag_cases"]["open_submenu_and_capture"];
        let os_steps = plan_open_submenu_and_capture(
            (os["menu"][0].as_i64().unwrap() as i32, os["menu"][1].as_i64().unwrap() as i32),
            (os["item"][0].as_i64().unwrap() as i32, os["item"][1].as_i64().unwrap() as i32),
        );
        assert_eq!(os_steps.first().unwrap(), &GestureStep::Pointer(120, 10));
        assert!(os_steps.contains(&GestureStep::Pointer(160, 80)));
        assert_eq!(
            &os_steps[os_steps.len() - 2..],
            &[GestureStep::Pointer(120, 10), GestureStep::Button(0, false)]
        );

        let hmr = &fix["held_menu_and_drag_cases"]["held_menu_review_select"];
        let origin = (
            hmr["origin"][0].as_i64().unwrap() as i32,
            hmr["origin"][1].as_i64().unwrap() as i32,
        );
        let vb = hmr["valid_bounds"].as_array().unwrap();
        let (_, target) = plan_held_menu_review_select(
            origin,
            [
                vb[0].as_i64().unwrap() as i32,
                vb[1].as_i64().unwrap() as i32,
                vb[2].as_i64().unwrap() as i32,
                vb[3].as_i64().unwrap() as i32,
            ],
            None,
        )
        .unwrap();
        assert_eq!(
            target,
            (
                hmr["expected_target"][0].as_i64().unwrap() as i32,
                hmr["expected_target"][1].as_i64().unwrap() as i32
            )
        );
        for cancel in hmr["cancel_cases"].as_array().unwrap() {
            let b = cancel["bounds"].as_array().unwrap();
            let gs = cancel["guest_size"].as_array().map(|a| {
                (a[0].as_i64().unwrap() as i32, a[1].as_i64().unwrap() as i32)
            });
            let tail = plan_held_menu_review_select(
                origin,
                [
                    b[0].as_i64().unwrap() as i32,
                    b[1].as_i64().unwrap() as i32,
                    b[2].as_i64().unwrap() as i32,
                    b[3].as_i64().unwrap() as i32,
                ],
                gs,
            )
            .unwrap_err();
            assert_eq!(
                tail,
                vec![GestureStep::Pointer(130, 10), GestureStep::Button(0, false)]
            );
        }

        let sub = &fix["held_menu_and_drag_cases"]["submenu_select"];
        let sub_steps = plan_submenu_select(
            (sub["menu"][0].as_i64().unwrap() as i32, sub["menu"][1].as_i64().unwrap() as i32),
            (sub["parent"][0].as_i64().unwrap() as i32, sub["parent"][1].as_i64().unwrap() as i32),
            (sub["item"][0].as_i64().unwrap() as i32, sub["item"][1].as_i64().unwrap() as i32),
        );
        let sub_pts: Vec<(i32, i32)> = sub_steps
            .iter()
            .filter_map(|s| match s {
                GestureStep::Pointer(x, y) => Some((*x, *y)),
                _ => None,
            })
            .collect();
        for wp in sub["expected_waypoints"].as_array().unwrap() {
            let p = (wp[0].as_i64().unwrap() as i32, wp[1].as_i64().unwrap() as i32);
            assert!(sub_pts.contains(&p), "missing waypoint {p:?}");
        }

        // 7. Resize and geometry cases
        for case in fix["resize_and_geometry_cases"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let gs = (
                case["guest_size"][0].as_i64().unwrap() as i32,
                case["guest_size"][1].as_i64().unwrap() as i32,
            );
            let rs = (
                case["resized"]["size"][0].as_i64().unwrap() as i32,
                case["resized"]["size"][1].as_i64().unwrap() as i32,
            );
            let gb = case["guest_box"].as_array().unwrap();
            let (_, size) = map_region_to_canvas(
                [
                    gb[0].as_i64().unwrap() as i32,
                    gb[1].as_i64().unwrap() as i32,
                    gb[2].as_i64().unwrap() as i32,
                    gb[3].as_i64().unwrap() as i32,
                ],
                Some(gs),
                rs,
            )
            .unwrap();
            let exp: Vec<i32> = case["expected_resized_crop_size"]
                .as_array()
                .unwrap()
                .iter()
                .map(|v| v.as_i64().unwrap() as i32)
                .collect();
            assert_eq!(size.to_vec(), exp, "{id}");
        }

        // 8. Stale session cases
        for case in fix["stale_session_cases"].as_array().unwrap() {
            let id = case["id"].as_str().unwrap();
            let b = &case["before"];
            let before = SessionSnapshot {
                session_id: b["session_id"].as_u64().unwrap(),
                peer_pid: b["peer_pid"].as_u64().unwrap() as u32,
                epoch: b["epoch"].as_u64().unwrap(),
                generation: b["generation"].as_u64().unwrap(),
                sequence: b.get("sequence").and_then(|v| v.as_u64()).unwrap_or(1),
                canvas_size: (
                    b["canvas_size"][0].as_i64().unwrap() as i32,
                    b["canvas_size"][1].as_i64().unwrap() as i32,
                ),
            };
            let expected_reason = case["expected_rejection_reason"].as_str().unwrap();
            if let Some(variants) = case["after_variants"].as_array() {
                for v in variants {
                    let after = SessionSnapshot {
                        generation: v["generation"].as_u64().unwrap(),
                        sequence: v["sequence"].as_u64().unwrap(),
                        ..before.clone()
                    };
                    let err = validate_session_continuity(&before, &after, false).unwrap_err();
                    assert_eq!(err.as_str(), expected_reason, "{id}");
                }
            } else {
                let a = &case["after"];
                let after = SessionSnapshot {
                    session_id: a["session_id"].as_u64().unwrap(),
                    peer_pid: a["peer_pid"].as_u64().unwrap() as u32,
                    epoch: a["epoch"].as_u64().unwrap(),
                    generation: a["generation"].as_u64().unwrap(),
                    sequence: a.get("sequence").and_then(|v| v.as_u64()).unwrap_or(1),
                    canvas_size: (
                        a["canvas_size"][0].as_i64().unwrap() as i32,
                        a["canvas_size"][1].as_i64().unwrap() as i32,
                    ),
                };
                let pinned = expected_reason == "resize";
                let err = validate_session_continuity(&before, &after, pinned).unwrap_err();
                assert_eq!(err.as_str(), expected_reason, "{id}");
                if expected_reason == "resize" && case["unpinned_succeeds"].as_bool() == Some(true) {
                    assert!(validate_session_continuity(&before, &after, false).is_ok(), "{id}");
                }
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
        let ok = resolve_menu_target(&snap, "Apple", "Chooser").unwrap();
        assert_eq!(ok.target_item_index, 3);

        let refused = |item: &str| resolve_menu_target(&snap, "Apple", item).unwrap_err();
        assert!(refused("Control Panels").contains("opens a submenu"));
        assert!(refused("-").contains("separator"));
        assert!(refused("Same Name").contains("more than one"));
    }

    #[test]
    fn ui_introspect_menu_bar_schema_and_visual_frame_hit_testing() {
        let snap = serde_json::json!({
            "schemaVersion": 1,
            "menuBar": {
                "height": 20,
                "lastRight": 140,
                "menus": [
                    {
                        "id": 1,
                        "menuLeft": 10,
                        "menuWidth": 130,
                        "menuHeight": 50,
                        "menuTitleRight": 36,
                        "enabled": true,
                        "role": "apple",
                        "title": "\u{f8ff}",
                        "items": [
                            { "index": 1, "enabled": true, "text": "About This Computer" }
                        ]
                    },
                    {
                        "id": 2,
                        "menuLeft": 36,
                        "menuWidth": 120,
                        "menuHeight": 82,
                        "menuTitleRight": 70,
                        "enabled": true,
                        "title": "File",
                        "items": [
                            { "index": 1, "enabled": true, "text": "New Folder", "cmdKey": "N" },
                            { "index": 2, "enabled": true, "text": "-" },
                            { "index": 3, "enabled": true, "text": "Open", "cmdKey": "O" },
                            { "index": 4, "enabled": false, "text": "Save" }
                        ]
                    }
                ],
                "submenus": []
            }
        });

        // Apple menu lookup via "Apple" alias.
        let apple_target = resolve_menu_target(&snap, "Apple", "About This Computer").unwrap();
        assert_eq!(apple_target.title_center, (23, 10));

        // Disabled menu item is refused cleanly.
        assert!(resolve_menu_target(&snap, "File", "Save").is_err());

        // Real ui_introspect.cpp menuBar fields produce exact inner item bounds.
        let open_target = resolve_menu_target(&snap, "File", "Open").unwrap();
        assert_eq!(open_target.title_center, (53, 10));
        let geom_bounds = locate_menu_item_bounds_from_frame_or_geometry(&open_target, None, None).unwrap();
        assert_eq!(geom_bounds[0], 37);
        assert_eq!(geom_bounds[2], 155);
        assert!(geom_bounds[1] >= 40 && geom_bounds[3] <= 101 && geom_bounds[3] > geom_bounds[1]);

        // Visual frame with 1px dark Platinum box + light interior aligns cleanly too.
        let w = 240u32;
        let h = 140u32;
        let mut rgba = vec![0x88u8; (w * h * 4) as usize];
        for y in 20..102 {
            for x in 36..156 {
                let border = x == 36 || x == 155 || y == 20 || y == 101;
                let c = if border { 0x10 } else { 0xdd };
                let idx = ((y * w + x) * 4) as usize;
                rgba[idx] = c;
                rgba[idx + 1] = c;
                rgba[idx + 2] = c;
                rgba[idx + 3] = 0xff;
            }
        }
        let mut png_bytes = Vec::new();
        {
            let mut enc = png::Encoder::new(&mut png_bytes, w, h);
            enc.set_color(png::ColorType::Rgba);
            enc.set_depth(png::BitDepth::Eight);
            enc.write_header().unwrap().write_image_data(&rgba).unwrap();
        }
        let vis_bounds = locate_menu_item_bounds_from_frame_or_geometry(
            &open_target,
            Some(&png_bytes),
            Some((240, 140)),
        )
        .unwrap();
        assert_eq!(vis_bounds, geom_bounds);

        // Also verify sentinel menuWidth/menuHeight = -1 resolves exact visual bounds from PNG.
        let mut unmeasured_target = open_target.clone();
        unmeasured_target.menu_width = None;
        unmeasured_target.menu_height = None;
        let scanned_bounds = locate_menu_item_bounds_from_frame_or_geometry(
            &unmeasured_target,
            Some(&png_bytes),
            Some((240, 140)),
        )
        .unwrap();
        assert_eq!(scanned_bounds, vis_bounds);

        // Initial 0 -> 1 attachment passes pinned continuity; 1 -> 2 fails as Resize.
        let before_untracked = SessionSnapshot {
            session_id: 1,
            peer_pid: 4242,
            epoch: 1,
            generation: 0,
            sequence: 0,
            canvas_size: (800, 600),
        };
        let after_initial = SessionSnapshot {
            generation: 1,
            sequence: 1,
            ..before_untracked.clone()
        };
        assert!(validate_session_continuity(&before_untracked, &after_initial, true).is_ok());

        let after_resized = SessionSnapshot {
            generation: 2,
            sequence: 2,
            ..after_initial.clone()
        };
        assert_eq!(
            validate_session_continuity(&after_initial, &after_resized, true),
            Err(StaleSessionReason::Resize)
        );
    }
}
