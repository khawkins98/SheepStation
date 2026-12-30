//! Find a row of an open classic Mac OS menu, submenu or pop-up in a captured frame.
//!
//! MCP and the Python harness both use it. `menu-locator-contract-v1` records its answers, and the
//! harness's tests check them against menus whose rows they drew themselves.
//! It measures drawn rows and never estimates them from item counts, and it refuses when the
//! menu is not visible. An estimate can land on a neighbouring item.

type Rgb = [u8; 3];
/// Guest pixels as `[left, top, right, bottom)`.
pub type Bounds = [i32; 4];

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum LocateError {
    BadImage(String),
    /// No open menu was found where it should be.
    FrameNotFound,
    /// The drawn rows do not line up with the menu's items.
    RowsMismatch { bands: usize, items: usize },
}

impl std::fmt::Display for LocateError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::BadImage(e) => write!(f, "menu frame is not a readable image: {e}"),
            Self::FrameNotFound => write!(f, "open menu frame not found"),
            Self::RowsMismatch { bands, items } => {
                write!(f, "could not align visual rows ({bands} band(s)) with {items} item(s)")
            }
        }
    }
}

pub struct GuestImage {
    w: i32,
    h: i32,
    px: Vec<Rgb>,
}

impl GuestImage {
    /// Decode a capture and scale it to guest coordinates, nearest pixel centre.
    pub fn from_png(png: &[u8], guest_size: Option<(i32, i32)>) -> Result<Self, LocateError> {
        let bad = |e: String| LocateError::BadImage(e);
        let mut decoder = png::Decoder::new(std::io::Cursor::new(png));
        decoder.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
        let mut reader = decoder.read_info().map_err(|e| bad(e.to_string()))?;
        let mut buf = vec![0u8; reader.output_buffer_size()];
        let info = reader.next_frame(&mut buf).map_err(|e| bad(e.to_string()))?;
        let n = info.color_type.samples();
        let (sw, sh) = (info.width as usize, info.height as usize);
        let (w, h) = guest_size.unwrap_or((sw as i32, sh as i32));
        if w <= 0 || h <= 0 || w > 16384 || h > 16384 {
            return Err(bad(format!("guest size {w}x{h}")));
        }
        let mut px = Vec::with_capacity(w as usize * h as usize);
        for y in 0..h as usize {
            let sy = (2 * y + 1) * sh / (2 * h as usize);
            for x in 0..w as usize {
                let sx = (2 * x + 1) * sw / (2 * w as usize);
                let i = sy * info.line_size + sx * n;
                px.push(if n >= 3 { [buf[i], buf[i + 1], buf[i + 2]] } else { [buf[i]; 3] });
            }
        }
        Ok(Self { w, h, px })
    }

    fn at(&self, x: i32, y: i32) -> Rgb {
        self.px[(y * self.w + x) as usize]
    }

    fn dark(&self, x: i32, y: i32) -> bool {
        self.at(x, y).iter().all(|&c| c <= 105)
    }

    fn light(&self, x: i32, y: i32) -> bool {
        self.at(x, y).iter().all(|&c| c >= 140)
    }

    fn dark_in_row(&self, y: i32, x0: i32, x1: i32) -> i32 {
        (x0..x1).filter(|&x| self.dark(x, y)).count() as i32
    }

    /// Dark share of column `x` over `y0..=y1`.
    fn edge(&self, x: i32, y0: i32, y1: i32) -> f64 {
        let span = y1 - y0 + 1;
        if span <= 0 {
            return 0.0;
        }
        (y0..=y1).filter(|&y| self.dark(x, y)).count() as f64 / span as f64
    }

    fn dark_runs(&self, y: i32, x0: i32, x1: i32, min_w: i32) -> Vec<(i32, i32)> {
        let mut runs = Vec::new();
        let mut start = None;
        for x in x0..=x1 {
            if x < x1 && self.dark(x, y) {
                start.get_or_insert(x);
            } else if let Some(s) = start.take() {
                if x - s >= min_w {
                    runs.push((s, x));
                }
            }
        }
        runs
    }
}

/// Where the open menu should be.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MenuPlace {
    MenuBar { left: Option<i32>, bar_height: i32 },
    /// `parent` is the bounds of the item that opens the submenu.
    Submenu { parent: Bounds },
    /// `control` is the pop-up control's rectangle.
    Popup { left: i32, control: Bounds },
}

/// Bounds of row `target` in the open menu. `width` and `height` are the menu record's own
/// values; Mac OS leaves them at -1 until it has measured the menu, which counts as unknown.
pub fn locate_row(
    image: &GuestImage,
    place: &MenuPlace,
    width: Option<i32>,
    height: Option<i32>,
    separators: &[bool],
    target: usize,
) -> Result<Bounds, LocateError> {
    let exp_w = width.filter(|&v| v > 0);
    let exp_h = height.filter(|&v| v > 0);
    let frame = find_frame(image, place, exp_w, exp_h).ok_or(LocateError::FrameNotFound)?;
    // Icons sit 2 px apart and join their rows into one band. So also look at the labels alone.
    let passes: Vec<_> = std::iter::once(0)
        .chain(ICON_COLUMNS)
        .filter(|&skip| frame[2] - frame[0] >= 2 * skip)
        .map(|skip| segment_rows(image, frame, skip))
        .collect();
    let bands = &passes[0];
    passes
        .iter()
        .enumerate()
        .filter(|&(i, rows)| !passes[i + 1..].iter().any(|labels| joins_rows(rows, labels)))
        .find_map(|(i, rows)| match i {
            0 => match_row(rows, separators, frame, target),
            _ => match_labels(bands, rows, separators, frame, target),
        })
        .ok_or(LocateError::RowsMismatch { bands: bands.len(), items: separators.len() })
}

/// Limits on the search for a menu's frame. Real menus need under 1000 tries; a screen full of
/// stripes or a grid offers millions, and the mouse button is held down meanwhile.
const MAX_FRAMES: i32 = 20_000;
const MAX_BORDERS: usize = 64;

/// Split a wide run on the menu-bar divider at the menu's own vertical borders.
fn vertical_spans(
    im: &GuestImage, y_top: i32, x0: i32, x1: i32, min_w: i32, exp_h: Option<i32>,
) -> Vec<(i32, i32)> {
    let span = exp_h.filter(|&h| h > 4).map_or(11, |h| 11.min(h - 2));
    let (y0, y1) = (y_top + 1, (im.h - 1).min(y_top + span));
    if y1 < y0 {
        return Vec::new();
    }
    let mut clusters: Vec<(i32, i32)> = Vec::new();
    for x in (x0..x1).filter(|&x| im.edge(x, y0, y1) >= 0.80) {
        match clusters.last_mut() {
            Some(c) if x == c.1 + 1 => c.1 = x,
            _ => clusters.push((x, x)),
        }
    }
    if clusters.len() > MAX_BORDERS {
        return Vec::new();
    }
    // With a border beside its shadow, the innermost column is the border.
    let mut spans = Vec::new();
    for &(_, left) in &clusters {
        for &(start, _) in &clusters {
            if start + 1 - left >= min_w {
                spans.push((left, start + 1));
            }
        }
    }
    spans
}

fn find_frame(
    im: &GuestImage, place: &MenuPlace, exp_w: Option<i32>, exp_h: Option<i32>,
) -> Option<Bounds> {
    let (w, h) = (im.w, im.h);
    let min_w = exp_w.map_or(24, |v| 24.max(v - 24));
    let slack_w = |v: i32| 28.max(v / 2);
    let width_ok = |bw: i32| exp_w.is_none_or(|v| (bw - v).abs() <= slack_w(v));
    let popup = matches!(place, MenuPlace::Popup { .. });
    let (y_min, y_max, x_min, x_max) = match *place {
        MenuPlace::MenuBar { left, bar_height } => {
            let (x0, x1) = match (left, exp_w) {
                (Some(l), Some(v)) => {
                    let widest = v + slack_w(v);
                    (0.max((l - 64).min(w - widest - 64)), w.min(l + widest + 64))
                }
                // Unmeasured width: stay near the title so document windows are left out.
                // Assumes an unmeasured right-aligned menu is at most 360 px wide.
                (Some(l), None) => (0.max((l - 64).min(0.max(w - 360))), w.min(l + 384)),
                (None, _) => (0, w),
            };
            (0.max(bar_height - 4), (h - 12).min(bar_height + 10), x0, x1)
        }
        MenuPlace::Submenu { parent: [pl, pt, pr, _] } => {
            let reach = exp_w.unwrap_or(260) + 24;
            (0.max(pt - exp_h.unwrap_or(240)), (h - 12).min(pt + 16), 0.max(pl - reach), w.min(pr + reach))
        }
        MenuPlace::Popup { left, control: [cl, ct, cr, cb] } => {
            let (ax, ay) = ((cl + cr) / 2, (ct + cb) / 2);
            let reach = exp_w.unwrap_or(280) + 48;
            (
                0.max(ay.min(h - 12) - exp_h.unwrap_or(h)),
                ay.min(h - 12),
                0.max((cl - 48).min(cr - exp_w.unwrap_or(0) - 48).min(left - 48)),
                w.min((cr + 48).max(cl + reach).max(ax + reach).max(left + reach)),
            )
        }
    };
    if x_max - x_min < min_w || y_max < y_min {
        return None;
    }

    let mut best: Option<(f64, Bounds)> = None;
    let mut checked = 0;
    let dark: Vec<i32> = (0..h).map(|y| im.dark_in_row(y, x_min, x_max)).collect();
    for y_top in y_min..=y_max {
        let mut spans: Vec<(i32, i32)> = Vec::new();
        let add = |s: (i32, i32), spans: &mut Vec<(i32, i32)>| {
            if !spans.contains(&s) {
                spans.push(s);
            }
        };
        let (p0, p1) = (y_top + 1, (h - 1).min(y_top + 6));
        for (l, r) in im.dark_runs(y_top, x_min, x_max, min_w) {
            let direct = width_ok(r - l);
            if direct {
                add((l, r), &mut spans);
            }
            // A 1 px drop shadow that reaches the top row: also try the border inside it.
            if r - l > 24 && r - 1 - l >= min_w && p1 >= p0 && im.edge(r - 2, p0, p1) >= 0.80 {
                add((l, r - 1), &mut spans);
            }
            let open_sided =
                p1 >= p0 && (im.edge(l, p0, p1) < 0.80 || im.edge(r - 1, p0, p1) < 0.80);
            // A pop-up's top edge can run on into the control it covers.
            if popup || !direct || open_sided {
                for s in vertical_spans(im, y_top, l, r, min_w, exp_h) {
                    add(s, &mut spans);
                }
            }
        }
        // The pointer or an icon can break the top border into pieces. Sweep the vertical
        // borders too, and accept a span whose top edge is still mostly there.
        if !popup && !im.dark_runs(y_top, x_min, x_max, 8).is_empty() {
            for (l, r) in vertical_spans(im, y_top, x_min, x_max, min_w, exp_h) {
                if width_ok(r - l)
                    && im.dark_in_row(y_top, l, r) as f64 / (r - l) as f64 >= 0.70
                {
                    add((l, r), &mut spans);
                }
            }
        }

        for (l, r) in spans {
            let bw = r - l;
            if !width_ok(bw) {
                continue;
            }
            match *place {
                MenuPlace::Popup { control: [cl, _, cr, _], .. } if r <= cl - 16 || l >= cr + 16 => continue,
                MenuPlace::Submenu { parent: [pl, _, pr, _] }
                    if (l - pr).abs() > 18 && (r - pl).abs() > 18 => continue,
                _ => {}
            }
            let (mut b_min, mut b_max) = (y_top + 12, h - 1);
            if let MenuPlace::Popup { control: [_, ct, _, cb], .. } = *place {
                b_min = b_min.max((ct + cb) / 2);
            }
            if let Some(v) = exp_h {
                b_min = b_min.max(y_top + 12.max(v - 28));
                b_max = b_max.min(y_top + v + 28);
            }
            for y_bot in b_min..=b_max {
                // Too little ink on the whole line for a bottom edge.
                if (dark[y_bot as usize] as f64) < 0.85 * bw as f64 {
                    continue;
                }
                checked += 1;
                if checked > MAX_FRAMES {
                    return None;
                }
                if !is_frame(im, l, r, y_top, y_bot) {
                    continue;
                }
                let corners = im.dark(l, y_bot) && im.dark(r - 1, y_bot);
                let mut penalty = 0.0;
                if let Some(v) = exp_w {
                    penalty += (bw - v).abs() as f64;
                }
                match exp_h {
                    Some(v) => penalty += (y_bot + 1 - y_top - v).abs() as f64,
                    // Prefer the full outer border over an internal separator.
                    None => penalty -= 0.05 * (y_bot - y_top) as f64,
                }
                if !corners {
                    penalty += 10.0;
                }
                // The outermost column is a shadow when the one inside it is a border too.
                if bw > 24 && r - 2 > l + 2 && im.edge(r - 2, y_top, y_bot) >= 0.80 {
                    penalty += 10.0;
                }
                match *place {
                    MenuPlace::MenuBar { left, bar_height } => {
                        if let Some(v) = left {
                            penalty += 0.5 * (l - v).abs() as f64;
                        }
                        penalty += 0.5 * (y_top - bar_height).abs() as f64;
                    }
                    MenuPlace::Submenu { parent: [pl, pt, pr, _] } => {
                        penalty += 0.25 * (y_top - pt).abs() as f64;
                        // A submenu overlaps its parent, so the parent's own border (and shadow)
                        // is not its edge. With a window behind, that border can make a taller
                        // frame, which would win while the submenu's height is unknown. This
                        // only ranks: such a frame still counts when there is no other.
                        if l == pr || l == pr + 1 || r == pl {
                            penalty += 20.0;
                        }
                    }
                    MenuPlace::Popup { left, .. } => penalty += 0.5 * (l - left).abs() as f64,
                }
                if best.is_none_or(|(p, _)| penalty < p) {
                    best = Some((penalty, [l, y_top, r, y_bot + 1]));
                }
                // Height unknown: a border that ends right below this line closes the menu.
                // Without this a dark window underneath could pass for a taller menu.
                let ends = |x| !im.dark(x, y_bot + 1) && !im.dark(x, y_bot + 2);
                if exp_h.is_none() && corners && y_bot + 2 < h && (ends(l) || ends(r - 1)) {
                    break;
                }
            }
        }
    }
    best.map(|(_, b)| b)
}

/// A dark border on all sides around a mostly light body.
fn is_frame(im: &GuestImage, l: i32, r: i32, y_top: i32, y_bot: i32) -> bool {
    let bw = r - l;
    if (im.dark_in_row(y_bot, l, r) as f64 / bw as f64) < 0.85 {
        return false;
    }
    // The last few rows count separately, so a window line below cannot extend the frame.
    let tail = y_top.max(y_bot - 8);
    for x in [l, r - 1] {
        if im.edge(x, y_top, y_bot) < 0.80 || im.edge(x, tail, y_bot) < 0.75 {
            return false;
        }
    }
    let xs: Vec<i32> = (l + 2..r - 1).step_by(1.max(bw / 12) as usize).collect();
    let row_light = |y: i32| xs.iter().filter(|&&x| im.light(x, y)).count();
    let ys: Vec<i32> = (y_top + 2..y_bot - 1).step_by(1.max((y_bot - y_top) / 12) as usize).collect();
    let total = xs.len() * ys.len();
    let light: usize = ys.iter().map(|&y| row_light(y)).sum();
    if total == 0 || (light as f64 / total as f64) < 0.40 {
        return false;
    }
    // A highlighted row is at most about 18 px. A taller dark slab is some other window.
    if y_bot - y_top >= 26 {
        let mut run = 0;
        for y in y_top + 2..y_bot {
            run = if (row_light(y) as f64 / xs.len() as f64) < 0.25 { run + 1 } else { 0 };
            if run >= 22 {
                return false;
            }
        }
    }
    true
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Line {
    Blank,
    Text,
    Highlight,
    Rule,
}

fn background(im: &GuestImage, l: i32, t: i32, r: i32, b: i32) -> Rgb {
    let pad = i32::from(b - t >= 8);
    let step = 1.max((r - l) / 24) as usize;
    let mut channels: [Vec<u8>; 3] = Default::default();
    for y in t + pad..b - pad {
        for x in (l + 1..(l + 2).max(r - 1)).step_by(step) {
            if im.light(x, y) {
                let px = im.at(x, y);
                (0..3).for_each(|c| channels[c].push(px[c]));
            }
        }
    }
    if channels[0].is_empty() {
        return [221; 3];
    }
    channels.map(|mut c| {
        c.sort_unstable();
        c[c.len() / 2]
    })
}

/// Width of the mark and icon columns before a label, measured on live 9.2.2 menus: the Apple
/// menu, and Finder's label colors.
const ICON_COLUMNS: [i32; 2] = [34, 40];
/// A text band this tall is several rows joined by their icons. One row, even with a 32 px
/// icon, is shorter.
const MERGED_BAND: i32 = 33;
/// Labels of adjacent rows are at most about 12 px apart. A wider gap hides a row.
const ROW_GAP: i32 = 16;

/// Split the frame's interior into `(is_separator, top, bottom)` bands, leaving out `skip`
/// pixels at the left of each row.
fn segment_rows(im: &GuestImage, frame: Bounds, skip: i32) -> Vec<(bool, i32, i32)> {
    let [l, t, r, b] = [frame[0] + 1, frame[1] + 1, frame[2] - 1, frame[3] - 1];
    if r - l < 8 || b - t < 6 {
        return Vec::new();
    }
    let bg = background(im, l, t, r, b);
    let ink = |x: i32, y: i32| {
        let px = im.at(x, y);
        (0..3).any(|c| px[c].abs_diff(bg[c]) > 28)
    };
    let (m0, m1) = (l + 1, (r - 1).min(l + 5));
    let (b0, b1) = (l + 2 + skip, r - 2);
    let bw = 1.max(b1 - b0);

    let mut lines: Vec<Line> = (t..b)
        .map(|y| {
            let margin =
                (m0..m1).filter(|&x| ink(x, y)).count() as f64 / 1.max(m1 - m0) as f64;
            let (mut hits, mut changes, mut prev) = (0, 0, false);
            let mut buckets = [false; 8];
            let (mut ink_run, mut max_ink, mut gap_run, mut max_gap) = (0, 0, 0, 0);
            for x in b0..b1 {
                let on = ink(x, y);
                if on != prev {
                    changes += 1;
                    prev = on;
                }
                if on {
                    hits += 1;
                    buckets[7.min((x - b0) * 8 / bw) as usize] = true;
                    ink_run += 1;
                    max_ink = max_ink.max(ink_run);
                    gap_run = 0;
                } else {
                    gap_run += 1;
                    max_gap = max_gap.max(gap_run);
                    ink_run = 0;
                }
            }
            let share = hits as f64 / bw as f64;
            let spread = buckets.iter().filter(|&&v| v).count() as f64 / 8.0;
            // Solid rules, or evenly dotted ones that reach the margin. The crossbars of a
            // long label can be wide, but they are neither.
            let solid = share >= 0.82 && spread >= 0.875 && changes <= 6;
            let dotted = share >= 0.40 && spread >= 0.875 && margin >= 0.25 && max_ink <= 2 && max_gap <= 3;
            if solid || dotted {
                Line::Rule
            } else if margin >= 0.60 && share >= 0.50 {
                Line::Highlight
            } else if hits > 0 {
                Line::Text
            } else {
                Line::Blank
            }
        })
        .collect();

    // White text breaks a highlighted row into rules and text. No label reaches both margins, so
    // a run of full-width lines thicker than a rule is one highlighted row.
    let n = lines.len();
    let full = |y: i32| {
        let left = (m0..m1).filter(|&x| ink(x, y)).count() as f64 / 1.max(m1 - m0) as f64;
        left >= 0.60 && (m1.max(r - 5)..r - 1).filter(|&x| ink(x, y)).count() >= 3
    };
    let mut i = 0;
    while i < n {
        let end = (i..n).find(|&k| !full(t + k as i32)).unwrap_or(n);
        if end - i > 4 {
            lines[i..end].fill(Line::Highlight);
        }
        i = end + 1;
    }

    // A thick rule is a highlighted row. A thin one against the frame is the bevel.
    let mut i = 0;
    while i < n {
        if lines[i] != Line::Rule {
            i += 1;
            continue;
        }
        let end = (i..n).find(|&k| lines[k] != Line::Rule).unwrap_or(n);
        let kind = match end - i {
            1..=4 if i == 0 || end == n => Line::Blank,
            1..=4 => Line::Rule,
            _ => Line::Highlight,
        };
        lines[i..end].fill(kind);
        i = end;
    }
    // Join a glyph across gaps of one or two lines, such as the dot of an i.
    for i in 1..n.saturating_sub(1) {
        if lines[i] == Line::Blank && lines[i - 1] == Line::Text {
            if lines[i + 1] == Line::Text {
                lines[i] = Line::Text;
            } else if i + 2 < n && lines[i + 1] == Line::Blank && lines[i + 2] == Line::Text {
                lines[i..=i + 1].fill(Line::Text);
            }
        }
    }

    let mut bands = Vec::new();
    let mut i = 0;
    while i < n {
        let kind = lines[i];
        let end = (i..n).find(|&k| lines[k] != kind).unwrap_or(n);
        let keep = match kind {
            Line::Blank => false,
            Line::Rule => true,
            Line::Highlight => end - i >= 4,
            Line::Text => end - i >= 3,
        };
        if keep {
            bands.push((kind == Line::Rule, t + i as i32, t + end as i32));
        }
        i = end;
    }
    bands
}

/// Whether one of `bands` holds several labels. Two compact rows are no taller than one with a
/// large icon, so height alone cannot tell.
fn joins_rows(bands: &[(bool, i32, i32)], labels: &[(bool, i32, i32)]) -> bool {
    bands.iter().any(|&(sep, top, bottom)| {
        !sep && labels.iter().filter(|b| !b.0 && b.2 > top && b.1 < bottom).count() > 1
    })
}

/// Pick from `labels`, the bands seen when the icon column is left out.
///
/// A name short enough to end inside that column vanishes with it, and a menu that gained a row
/// then has the expected count again. So a single row that only `bands` shows counts as a row, the
/// result must match the whole menu in order, and it must account for all of `bands`.
fn match_labels(
    bands: &[(bool, i32, i32)], labels: &[(bool, i32, i32)], separators: &[bool], frame: Bounds,
    target: usize,
) -> Option<Bounds> {
    let missing = bands.iter().filter(|&&(sep, y0, y1)| {
        !sep && y1 - y0 < ROW_GAP && !labels.iter().any(|b| !b.0 && b.2 > y0 && b.1 < y1)
    });
    let mut labels: Vec<_> = labels.iter().chain(missing).copied().collect();
    labels.sort_by_key(|b| b.1);
    if bands.len() >= separators.len() || !labels.iter().map(|b| b.0).eq(separators.iter().copied()) {
        return None;
    }
    for &(_, top, bottom) in bands.iter().filter(|b| !b.0) {
        let mut inside = labels.iter().filter(|b| !b.0 && b.2 > top && b.1 < bottom).peekable();
        inside.peek()?;
        let mut covered = top;
        for &(_, y0, y1) in inside {
            if y0 - covered >= ROW_GAP {
                return None;
            }
            covered = y1;
        }
        if bottom - covered >= ROW_GAP {
            return None;
        }
    }
    labels.get(target).map(|&(_, y0, y1)| [frame[0] + 1, y0, frame[2] - 1, y1])
}

/// Pair bands with items section by section between separators, so one odd section cannot
/// shift the rows of another.
fn match_row(
    bands: &[(bool, i32, i32)], separators: &[bool], frame: Bounds, target: usize,
) -> Option<Bounds> {
    if bands.is_empty() || target >= separators.len() {
        return None;
    }
    let row = |(_, y0, y1): (bool, i32, i32)| Some([frame[0] + 1, y0, frame[2] - 1, y1]);
    let merged = |&(sep, y0, y1): &(bool, i32, i32)| !sep && y1 - y0 >= MERGED_BAND;
    let items: Vec<(usize, bool)> = separators.iter().copied().enumerate().collect();
    let want: Vec<_> = items.split(|&(_, sep)| sep).collect();
    let seen: Vec<_> = bands.split(|&(sep, ..)| sep).collect();
    if want.len() == seen.len() {
        for (w, s) in want.iter().zip(&seen) {
            if let Some(pos) = w.iter().position(|&(i, _)| i == target) {
                return if w.len() == s.len() && !s.iter().any(merged) { row(s[pos]) } else { None };
            }
        }
    }
    // A separator may be drawn so that it does not look like one. Accept a one-to-one count, but
    // not when a visible separator sits where an item should be: that is a different menu.
    let fits = bands.len() == separators.len()
        && bands.iter().zip(separators).all(|(band, &sep)| (sep || !band.0) && !merged(band));
    if fits { row(bands[target]) } else { None }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    /// Draw a menu as RGBA. `rows` is true for separators; returns each row's `(top, bottom)`.
    pub(crate) fn draw_menu(
        rgba: &mut [u8], canvas_w: i32, [l, t, r, b]: Bounds, rows: &[bool],
    ) -> Vec<(i32, i32)> {
        let mut put = |x: i32, y: i32, c: u8| {
            let i = ((y * canvas_w + x) * 4) as usize;
            rgba[i..i + 4].copy_from_slice(&[c, c, c, 255]);
        };
        for y in t..b {
            for x in l..r {
                let edge = x == l || x == r - 1 || y == t || y == b - 1;
                put(x, y, if edge { 0 } else { 221 });
            }
        }
        let mut y = t + 4;
        rows.iter()
            .map(|&sep| {
                let top = y;
                y += if sep { 10 } else { 18 };
                for x in l + 2..r - 2 {
                    if sep {
                        put(x, top + 5, 90);
                    } else if x >= l + 14 && x < r - 14 && (x - l) % 4 < 2 {
                        (top + 3..top + 14).for_each(|y| put(x, y, 0));
                    }
                }
                (top, y)
            })
            .collect()
    }

    /// Live 9.2.2: Finder's File > Get Info over a folder window, opened for the first time, so
    /// that Mac OS had not measured the submenu yet.
    #[test]
    fn an_unmeasured_submenu_is_found_in_front_of_a_window() {
        let (w, h) = (640, 480);
        let mut rgba = [99, 99, 156, 255].repeat((w * h) as usize);
        draw_menu(&mut rgba, w, [7, 86, 423, 331], &[]);
        draw_menu(&mut rgba, w, [12, 106, 418, 311], &[]);
        draw_menu(&mut rgba, w, [37, 19, 217, 311], &[]);
        let rows = draw_menu(&mut rgba, w, [211, 105, 410, 167], &[false; 3]);
        let px = rgba.chunks(4).map(|c| [c[0], c[1], c[2]]).collect();
        let image = GuestImage { w, h, px };
        let place = MenuPlace::Submenu { parent: [38, 108, 216, 119] };
        for size in [Some(-1), None] {
            let [l, t, r, b] = locate_row(&image, &place, size, size, &[false; 3], 1).unwrap();
            assert_eq!((l, r), (212, 409));
            assert!(rows[1].0 <= t && b <= rows[1].1, "{t}..{b} is not in {:?}", rows[1]);
        }
    }

    #[test]
    fn recorded_contract_cases_still_get_the_same_answers() {
        let dir = crate::test_support::repo_root()
            .join("SheepShaver/e2e/tests/fixtures/menu-locator-contract-v1");
        let cases: serde_json::Value =
            serde_json::from_slice(&std::fs::read(dir.join("cases.json")).unwrap()).unwrap();
        let cases = cases["cases"].as_array().unwrap();
        assert!(cases.iter().any(|c| c["bounds"].is_null()), "refusal cases are required");
        assert!(cases.len() >= 20);
        for c in cases {
            let int = |v: &serde_json::Value| v.as_i64().map(|v| v as i32);
            let rect = |v: &serde_json::Value| -> Bounds {
                std::array::from_fn(|i| int(&v[i]).unwrap())
            };
            let place = match c["mode"].as_str().unwrap() {
                "menubar" => MenuPlace::MenuBar { left: int(&c["left"]), bar_height: 20 },
                "submenu" => MenuPlace::Submenu { parent: rect(&c["anchor"]) },
                "popup" => MenuPlace::Popup { left: int(&c["left"]).unwrap(), control: rect(&c["anchor"]) },
                m => panic!("{m}"),
            };
            let png = std::fs::read(dir.join(c["png"].as_str().unwrap())).unwrap();
            let size = (int(&c["guest"][0]).unwrap(), int(&c["guest"][1]).unwrap());
            let image = GuestImage::from_png(&png, Some(size)).unwrap();
            let seps: Vec<bool> =
                c["separators"].as_array().unwrap().iter().map(|v| v.as_bool().unwrap()).collect();
            let got = locate_row(&image, &place, int(&c["width"]), int(&c["height"]), &seps,
                c["target"].as_u64().unwrap() as usize);
            let want = (!c["bounds"].is_null()).then(|| rect(&c["bounds"]));
            let refused = got.as_ref().err().map(|e| match e {
                LocateError::FrameNotFound => "frame-not-found",
                LocateError::RowsMismatch { .. } => "rows-mismatch",
                LocateError::BadImage(_) => "bad-image",
            });
            assert_eq!(refused, c["refused"].as_str(), "{}", c["name"]);
            assert_eq!(got.ok(), want, "{}", c["name"]);
        }
    }
}
