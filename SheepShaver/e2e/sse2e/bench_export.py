"""Extract, parse, archive and compare Speedometer text reports (e2e benchmark history).

Host-side only. Reads the saved report TEXT file off the run-copy HFS image via hfsutils
(no boot), parses the Key:Value scores, archives each run under a timestamped dir + an
append-only history.csv, and formats the delta vs the previous run. Every entry point is
best-effort: callers treat failures as "no history this run", never as a benchmark failure.
"""
from __future__ import annotations

import csv
import os
import re
import shutil
import statistics
import subprocess
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

# Speedometer's "Save Text Report" (Cmd-T) saves under its own default name — "Power Macintosh
# Report" on a Power Mac. We accept that default in-guest (typing a custom name proved unreliable
# over VNC), and match it host-side by this case-insensitive substring of the filename.
REPORT_MATCH = "report"
REPORT_SENTINEL = "NEEDS GUEST SPEEDOMETER OVERWRITE"
REQUIRED_SCORES = ("cpu", "graphics", "disk", "math")

_HMOUNT = "/opt/homebrew/bin/hmount"
_HUMOUNT = "/opt/homebrew/bin/humount"
_HPWD = "/opt/homebrew/bin/hpwd"
_HLS = "/opt/homebrew/bin/hls"
_HCOPY = "/opt/homebrew/bin/hcopy"
_HATTRIB = "/opt/homebrew/bin/hattrib"


def hfsutils_available() -> bool:
    return all(Path(p).exists() for p in (_HMOUNT, _HUMOUNT, _HPWD, _HLS, _HCOPY))


def _run(args, home):
    # Isolate hfsutils' $HOME/.hcwd state from the user's real HOME. Decode output as MacRoman:
    # HFS filenames are classic-Mac MacRoman and routinely contain bytes that are invalid UTF-8
    # (e.g. "Apple FM Radio ®") — MacRoman is a total single-byte codec, so it never raises.
    env = dict(os.environ, HOME=home)
    return subprocess.run(args, env=env, capture_output=True, encoding="mac_roman")


def _mount_args(disk_path: str, partition: int | None) -> list[str]:
    """Build hmount argv; partition is the ordinal HFS partition, not APM index."""
    if partition is not None and partition < 1:
        raise ValueError("HFS partition ordinal must be at least 1")
    return [_HMOUNT, disk_path, *([str(partition)] if partition is not None else [])]


def _walk_listing(listing: str):
    """Yield (folder, filename) for every *file* entry in `hls -R -F` output.

    The root listing has no header (folder == ""); subfolders appear as ':Folder:' (or nested
    ':Folder:Sub:') headers. Folder *entries* (trailing ':') and the headers are not files.
    """
    folder = ""  # current directory context; "" == volume root
    for line in listing.splitlines():
        if not line.strip():
            continue
        m = re.match(r"^:(.*):$", line)
        if m:
            folder = m.group(1)  # e.g. "Desktop Folder" or "System Folder:Extensions"
            continue
        entry = line.rstrip("*").rstrip()
        if entry.endswith(":"):
            continue  # a subfolder entry within a listing, not a file
        yield folder, entry


def _find_in_listing(listing: str, name: str) -> str | None:
    """Return the colon-path folder containing file `name`, or None (root files give "")."""
    for folder, entry in _walk_listing(listing):
        if entry == name:
            return folder
    return None


def _find_report(listing: str, name: str | None) -> tuple[str, str] | None:
    """Locate the report's (folder, filename) in `hls -R -F` output.

    With an explicit `name`, match it exactly. Otherwise match the first file whose name contains
    REPORT_MATCH case-insensitively (Speedometer's default 'Power Macintosh Report').
    """
    if name:
        folder = _find_in_listing(listing, name)
        return (folder, name) if folder is not None else None
    for folder, entry in _walk_listing(listing):
        if REPORT_MATCH in entry.lower():
            return folder, entry
    return None


def seed_text_file(disk_path: str, *, folder: str, name: str, text: str,
                   partition: int | None = None) -> bool:
    """Create a disposable TEXT file on an unmounted HFS image.

    This is used by the NewWorld benchmark as a Standard File type-selection target.  The
    subsequent extraction/parser remains the proof that the guest replaced the sentinel with a
    real Speedometer report; merely creating this file can never produce a benchmark result.
    """
    if not hfsutils_available() or not Path(_HATTRIB).exists():
        return False
    home = tempfile.mkdtemp(prefix="hfs-home-")
    try:
        source = Path(home) / "seed.txt"
        source.write_text(text, encoding="mac_roman")
        if _run(_mount_args(disk_path, partition), home).returncode != 0:
            return False
        try:
            vol = _run([_HPWD], home).stdout.strip().rstrip(":")
            dest = f"{vol}:{folder}:{name}" if folder else f"{vol}:{name}"
            copied = _run([_HCOPY, "-t", str(source), dest], home)
            if copied.returncode != 0:
                return False
            attributed = _run([_HATTRIB, "-t", "TEXT", "-c", "ttxt", dest], home)
            if attributed.returncode != 0:
                return False
            listing = _run([_HLS, "-R", "-F"], home).stdout
            return _find_in_listing(listing, name) == folder
        finally:
            _run([_HUMOUNT], home)
    finally:
        shutil.rmtree(home, ignore_errors=True)


def extract_report(disk_path: str, name: str | None = None,
                   partition: int | None = None) -> str | None:
    """Pull the saved text report off an unmounted HFS image; return its text, or None.

    With no `name`, finds Speedometer's default-named report (any file matching REPORT_MATCH).
    None means: hfsutils missing, mount failed, the report was not found, or the copy
    failed. Callers treat None as "no history this run" (never a benchmark failure).
    """
    if not hfsutils_available():
        return None
    home = tempfile.mkdtemp(prefix="hfs-home-")
    try:
        if _run(_mount_args(disk_path, partition), home).returncode != 0:
            return None
        try:
            vol = _run([_HPWD], home).stdout.strip().rstrip(":")
            listing = _run([_HLS, "-R", "-F"], home).stdout
            match = _find_report(listing, name)
            if match is None:
                return None
            folder, fname = match
            src = f"{vol}:{folder}:{fname}" if folder else f"{vol}:{fname}"
            out = Path(home) / "report.txt"
            if _run([_HCOPY, "-t", src, str(out)], home).returncode != 0 or not out.exists():
                return None
            # Decode as MacRoman to match the listing (and faithfully archive classic-Mac text).
            # An empty extraction means the data fork was empty (e.g. a binary resource-fork file
            # like "Machine Records") — treat that as "not a real text report", not a blank row.
            text = out.read_text(encoding="mac_roman")
            return text or None
        finally:
            _run([_HUMOUNT], home)
    finally:
        shutil.rmtree(home, ignore_errors=True)


def list_files(disk_path: str, partition: int | None = None) -> list[str]:
    """Diagnostic: the non-folder file entries on an HFS image (as 'folder:name'), or [].

    Used to enrich the "report not extracted" message so the first verification boot reveals
    at a glance whether the save name got mangled vs. the report never saved at all.
    """
    if not hfsutils_available():
        return []
    home = tempfile.mkdtemp(prefix="hfs-home-")
    try:
        if _run(_mount_args(disk_path, partition), home).returncode != 0:
            return []
        try:
            listing = _run([_HLS, "-R", "-F"], home).stdout
        finally:
            _run([_HUMOUNT], home)
    finally:
        shutil.rmtree(home, ignore_errors=True)
    return [f"{folder}:{name}" if folder else name for folder, name in _walk_listing(listing)]


# Speedometer score label -> normalized column. Exact label match so "Nominal CPU" can't be
# captured as "CPU". PR may render as "PR" or "PowerRating"; Math may render as "Math" or "FPU".
_SCORE_KEYS = {
    "cpu": ("CPU",),
    "graphics": ("Graphics",),
    "disk": ("Disk",),
    "math": ("Math", "FPU"),
    "pr": ("PR", "PowerRating", "Power Rating"),
}


@dataclass
class Report:
    scores: dict = field(default_factory=dict)      # {pr,cpu,graphics,disk,math} -> float
    rom_version: str | None = None
    ram_k: int | None = None
    fields: dict = field(default_factory=dict)      # every "Key: Value" pair, raw


def _num(s: str):
    m = re.search(r"-?\d+(?:\.\d+)?", s)
    return float(m.group()) if m else None


def parse_report(text: str) -> Report:
    fields: dict[str, str] = {}
    for line in text.splitlines():
        m = re.match(r"^\s*(.+?):\s+(.+?)\s*$", line)
        if m:
            fields.setdefault(m.group(1).strip(), m.group(2).strip())  # first wins
    scores: dict[str, float] = {}
    for col, labels in _SCORE_KEYS.items():
        for label in labels:
            if label in fields and _num(fields[label]) is not None:
                scores[col] = _num(fields[label])
                break
    ram_k = None
    for label in ("Physical RAM", "Logical RAM"):
        if label in fields:
            m = re.search(r"(\d+)", fields[label])
            if m:
                ram_k = int(m.group(1))
                break
    return Report(scores=scores, rom_version=fields.get("ROM Version"),
                  ram_k=ram_k, fields=fields)


# `jit_blocks` stays a column so existing history files keep their shape, but nothing
# fills it (#2246). Its parser looked for `JIT: N blocks` in the emulator LOG; that string
# only ever lived in the SDL3 title bar (#2208 shortened it), so every row ever written
# carries "". The log's `JIT cache flush, blocks compiled so far: N` is not a substitute:
# it counts blocks up to the last flush, not the live total, so reusing the column for it
# would silently change what the column means.
HISTORY_COLUMNS = ["timestamp", "pr", "cpu", "graphics", "disk", "math",
                   "duration_s", "guest_clock_hz", "guest_clock_seconds",
                   "guest_clock_valid", "rom_version", "ram_k", "jit_blocks", "git_sha",
                   "experiment_id", "arm", "treatment_env", "treatment_value",
                   "binary_sha256", "git_revision"]


def _git_sha() -> str:
    try:
        r = subprocess.run(["git", "rev-parse", "--short", "HEAD"],
                           capture_output=True, text=True)
        return r.stdout.strip() if r.returncode == 0 else ""
    except Exception:
        return ""


def _git_revision() -> str:
    try:
        r = subprocess.run(["git", "rev-parse", "HEAD"],
                           capture_output=True, text=True)
        return r.stdout.strip() if r.returncode == 0 else ""
    except Exception:
        return ""


def _row(report: Report, timestamp: str, duration_s, jit_blocks: str,
         guest_clock: dict | None = None, metadata: dict | None = None) -> dict:
    clock = guest_clock or {}
    meta = metadata or {}
    return {
        "timestamp": timestamp,
        "pr": report.scores.get("pr", ""),
        "cpu": report.scores.get("cpu", ""),
        "graphics": report.scores.get("graphics", ""),
        "disk": report.scores.get("disk", ""),
        "math": report.scores.get("math", ""),
        "duration_s": "" if duration_s is None else round(duration_s, 1),
        "guest_clock_hz": clock.get("rate_hz", "") if clock.get("rate_hz") is not None else "",
        "guest_clock_seconds": clock.get("duration_seconds", ""),
        "guest_clock_valid": "1" if clock.get("valid") is True else "0",
        "rom_version": report.rom_version or "",
        "ram_k": "" if report.ram_k is None else report.ram_k,
        "jit_blocks": jit_blocks,
        "git_sha": _git_sha(),
        "experiment_id": meta.get("experiment_id", ""),
        "arm": meta.get("arm", ""),
        "treatment_env": meta.get("treatment_env", ""),
        "treatment_value": meta.get("treatment_value", ""),
        "binary_sha256": meta.get("binary_sha256", ""),
        "git_revision": meta.get("git_revision") or _git_revision(),
    }


def archive_run(*, report: Report, raw_text: str, png, history_root: Path,
                timestamp: str, duration_s=None, jit_blocks: str = "",
                guest_clock: dict | None = None,
                metadata: dict | None = None) -> Path:
    """Write the per-run dir (report.txt + scores.csv [+ result.png]) and append history.csv."""
    run_dir = history_root / timestamp
    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / "report.txt").write_text(raw_text)
    row = _row(report, timestamp, duration_s, jit_blocks, guest_clock, metadata)
    with (run_dir / "scores.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=HISTORY_COLUMNS)
        w.writeheader()
        w.writerow(row)
    hist = history_root / "history.csv"
    history_columns = list(HISTORY_COLUMNS)
    if hist.exists():
        with hist.open(newline="") as f:
            reader = csv.DictReader(f)
            old_columns = reader.fieldnames or []
            old_rows = list(reader)
        history_columns = list(old_columns)
        history_columns.extend(name for name in HISTORY_COLUMNS if name not in history_columns)
        if history_columns != old_columns:
            # One-time forward migration: legacy score rows lack clock evidence
            # and are deliberately marked non-comparable, never silently blessed.
            # Preserve unrelated/future columns instead of destructively narrowing
            # a user's append-only history to this version's schema.
            with hist.open("w", newline="") as f:
                writer = csv.DictWriter(f, fieldnames=history_columns)
                writer.writeheader()
                for old in old_rows:
                    writer.writerow({name: old.get(name, "") for name in history_columns})
    first = not hist.exists()
    with hist.open("a", newline="") as f:
        w = csv.DictWriter(f, fieldnames=history_columns)
        if first:
            w.writeheader()
        w.writerow({name: row.get(name, "") for name in history_columns})
    if png is not None and Path(png).exists():
        shutil.copyfile(png, run_dir / "result.png")
    return run_dir


def read_history(history_csv: Path) -> list[dict]:
    """All rows of history.csv as dicts (oldest first), or [] if absent/empty."""
    p = Path(history_csv)
    if not p.exists():
        return []
    with p.open(newline="") as f:
        return list(csv.DictReader(f))


def format_delta(history_csv: Path) -> str:
    rows = read_history(history_csv)
    if not rows:
        return "benchmark history: (no runs recorded)"
    metrics = [("PR", "pr"), ("CPU", "cpu"), ("Graphics", "graphics"),
               ("Disk", "disk"), ("Math", "math")]
    cur = rows[-1]
    if cur.get("guest_clock_valid") != "1":
        rate = cur.get("guest_clock_hz") or "unavailable"
        return (f"benchmark history: {cur['timestamp']} — scores NOT COMPARABLE "
                f"(guest clock {rate} Hz was unqualified)")
    comparable = [row for row in rows[:-1] if row.get("guest_clock_valid") == "1"]
    lines: list[str] = []
    if not comparable:
        lines.append(f"benchmark history: {cur['timestamp']}  (first recorded run)")
        for label, key in metrics:
            if cur.get(key):
                lines.append(f"  {label:<9} {cur[key]}")
    else:
        prev = comparable[-1]
        lines.append(f"benchmark history: {cur['timestamp']}  (vs {prev['timestamp']})")
        for label, key in metrics:
            c, p = cur.get(key, ""), prev.get(key, "")
            if c and p:
                try:
                    cv, pv = float(c), float(p)
                    pct = (cv - pv) / pv * 100 if pv else 0.0
                    lines.append(f"  {label:<9} {pv:>11} -> {cv:>11}  ({pct:+.1f}%)")
                except ValueError:
                    lines.append(f"  {label:<9} {p} -> {c}")
            elif c:
                lines.append(f"  {label:<9} {c}")
    return "\n".join(lines)


# Metrics worth aggregating. Deliberately NO `pr` (PowerRating): it's a disk-weighted composite,
# so it inherits the Disk metric's high run-to-run noise and misleads as a "performance" number.
_AGG_METRICS = [("cpu", "CPU"), ("graphics", "Graphics"), ("disk", "Disk"), ("math", "Math")]
NOISY_CV_PCT = 5.0  # coefficient-of-variation above which a metric is flagged unreliable


def _scores_of(r):
    """Accept a parsed Report (has .scores) or a plain score/CSV-row dict."""
    return r.scores if hasattr(r, "scores") else r


def _score_row_is_comparable(r) -> bool:
    scores = _scores_of(r)
    return "guest_clock_valid" not in scores or scores.get("guest_clock_valid") == "1"


def summarize(reports, metrics=("cpu", "graphics", "disk", "math")) -> dict:
    """Aggregate a batch of runs per metric: {n, median, min, max, cv_pct}.

    The point is a LESS NOISY signal than a single run: `median` is robust to a one-off
    host-load spike, and `cv_pct` (coefficient of variation = stdev/mean, %) quantifies the
    run-to-run noise — low for compute-bound metrics (CPU/Math), high for I/O-bound ones
    (Disk). Accepts parsed Reports or plain dicts; non-numeric/missing values are skipped.
    """
    out: dict = {}
    for m in metrics:
        vals: list[float] = []
        for r in reports:
            if not _score_row_is_comparable(r):
                continue
            v = _scores_of(r).get(m)
            try:
                vals.append(float(v))
            except (TypeError, ValueError):
                pass
        if not vals:
            continue
        mean = statistics.fmean(vals)
        cv = (statistics.pstdev(vals) / mean * 100.0) if len(vals) > 1 and mean else 0.0
        out[m] = {"n": len(vals), "median": statistics.median(vals),
                  "min": min(vals), "max": max(vals), "cv_pct": cv}
    return out


def format_summary(summary: dict, label: str = "batch") -> str:
    """Pretty-print a `summarize()` result: median ± run-to-run noise, flagging noisy metrics."""
    if not summary:
        return f"benchmark summary ({label}): (no scores)"
    lines = [f"benchmark summary ({label}) — median ± run-to-run noise (lower noise = more trustworthy):"]
    for key, name in _AGG_METRICS:
        s = summary.get(key)
        if not s:
            continue
        flag = "  <- noisy, treat with caution" if s["cv_pct"] >= NOISY_CV_PCT else ""
        lines.append(f"  {name:<9} {s['median']:>11.3f}  ±{s['cv_pct']:>5.1f}%  "
                     f"[{s['min']:.3f}..{s['max']:.3f}] n={s['n']}{flag}")
    # One-line legend so the numbers are self-explaining in the terminal (no README round-trip).
    if any(s["cv_pct"] >= NOISY_CV_PCT for s in summary.values()):
        lines.append(f"  (±% = run-to-run noise; >{NOISY_CV_PCT:.0f}% flagged. High CPU/Math noise "
                     f"usually means the host was busy — re-run on an idle machine. Disk is noisy by "
                     f"nature; trust CPU/Math for JIT trends. PR is not trended — see the README.)")
    return "\n".join(lines)
