#!/usr/bin/env python3
"""#1046 live gate: source-labelled live dialog-item state against a REAL guest.

Drives the Mac OS Setup Assistant "quit" alert -- the exact scenario the committed research
fixture (`tests/fixtures/uidump-assistant-quit-alert.json`) came from, and the one #1027 hit
directly: a reported default-button rect that was the unexpanded, possibly-stale authored DITL
template rather than where the live button actually was. Fresh 9.2.2 installs always raise this
alert (Setup Assistant intercepts the first Power-key/quit request), and it reliably carries BOTH
things #1046 needs live evidence for: `^0`/`^1` ParamText substitution, and the +16384
HideDialogItem hidden-button convention (its "Don't Save" button).

MECHANISM REUSED, UNCHANGED: booting the ISO, installing, and booting the installed target to a
settled Finder with Setup Assistant present is `run_native_atapi_install.py`'s own proven journey
-- this script imports and calls its `main()` directly rather than re-deriving any of that. The
ONE behavior this script changes is HOW the Setup Assistant's quit alert(s) get dismissed: it
monkeypatches `run_siliconsheep_install.quit_first_boot_assistant` (the function
`run_native_atapi_install.py` already calls) for the duration of that one call, substituting
`click_through_setup_assistant_quit` below -- which reuses the SAME positive-identification
predicates (`assistant_still_owns_machine`/`alert_is_awaiting_acknowledgement`/
`assistant_is_gathering_system_information`) so "does an alert need answering" is unchanged, and
only replaces the answer itself: `uidump.click_item` on the live default button BY NAME, never a
blind Return. This is a pure runtime patch -- it never edits `run_siliconsheep_install.py` or
`run_native_atapi_install.py` on disk, and the original function is restored in a `finally`.

TIMING: three of this journey's phases (the installer-boot [SYSV] wait, the drive_installer() copy
deadline, and bare `uidump.snapshot` calls) turned out to need more real wall-clock time than
their original hardcoded defaults on this host -- see NATIVE_ATAPI_ENV_OVERRIDES below. Earlier
drafts of this runner used three separate runner-only monkeypatches for these; per review, that
shape does not hold up (three stacked patches, un-overridable-by-design upstream timeouts that
block ordinary agent automation). Instead, `run_native_atapi_install.py` and
`run_siliconsheep_install.py` now expose these as explicit, EXPLICITLY DOCUMENTED, environment-
overridable module constants with UNCHANGED defaults (see their own comments) -- a real,
behavior-preserving upstream parameterization, not a patch. This runner sets those env vars for
the duration of its own `run_native_atapi_install.main()` call and restores them afterward.

What gets captured, the first time an alert with `^0`/`^1` or a hidden item appears:
  - the raw Backend-A snapshot (becomes the new measured live fixture, with provenance)
  - a screenshot + pixel/ring evidence at the reported (live) default-button rect
  - the outcome of asking `click_item` to click the alert's HIDDEN item by name (must refuse)
  - a 1s-later stability snapshot before the real click
  - the actual `click_item` call on the live default button, and the journey's own PASS/FAIL

(#1046 also drove a heavy-finder Shut Down dialog via `NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1`; three
attempts reached [READY] and delivered the Power key but the dialog never appeared within a
240s-900s budget. This was investigated at length (#1185/#1187): the legacy patch_68k()
pattern matcher genuinely doesn't recognize the NewWorld JSR-based trap shape, but that finding
turned out NOT to explain these 3 failures -- an admitted NewWorld ROM's sealed cutover installs
the SAME OP_IDLE_TIME hook via its own independent site (rom_compat_plan.hpp), and
`NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1` was directly verified live to work correctly on an admitted
NewWorld boot (#1193). The original 3 failures here were most likely a bad boot-asset mistake
(this repo hit that exact mistake class twice more while investigating #1187), not a mechanism
gap. If retrying this, first confirm the boot asset actually reaches Finder before assuming the
idle hook is the problem.)

Run from SheepShaver/e2e/:  .venv/bin/python run_uidump_live_items.py
Requires a logged-in macOS GUI session (SDL needs a live WindowServer) + the native-ATAPI 9.2.2
install ISO asset. Heavy: a full install + two boots, realistically 10-20+ minutes.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import sys
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from PIL import Image

# #1046: values are a reasoned ~2-3x buffer over what attempt #6 measured, not a round guess: that
# attempt reached [SYSV]+[READY] fine (247s, well under the original 150s marker-wait default),
# got through Drive Setup init and 7 installer wizard steps, and was still making real progress
# (JIT dec_expiries climbing) when the original 1200s outer boot budget and 900s drive_installer()
# copy budget both elapsed with the copy still running -- boot.log also showed
# `[SATURATION] jit-chain-sites high_water=131072/131072 dropped=494086 ** BOUND **` (see the
# #1046 follow-up issue on that). These numbers give the copy phase real room while keeping an
# absolute ceiling: this is a bounded run, not unbounded patience -- if attempt #7 exhausts this
# budget too, that is itself the signal to stop retrying, not to raise these again.
NATIVE_ATAPI_ENV_OVERRIDES = {
    "NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT": "3600",   # was 1200; ~3x
    "NS_E2E_NATIVE_ATAPI_SYSV_TIMEOUT": "450",              # was 150; ~3x (247s already observed)
    "NS_E2E_NATIVE_ATAPI_SNAPSHOT_TIMEOUT": "60",           # was 5; matches the earlier-measured floor
    "NS_E2E_INSTALLER_COPY_TIMEOUT": "3000",                # was 900; ~3x, still inside the 3600s ceiling
}

# MUST run (a) only when this file is the entry point, and (b) before importing
# run_native_atapi_install/run_siliconsheep_install below -- both read these via
# `os.environ.get(...)` as MODULE-LEVEL constants (one also feeds a function's default parameter
# value), which Python evaluates exactly once, at import time; setting them later (e.g. around the
# `main()` call, as an earlier draft of this runner did with a scoped context manager) has NO
# EFFECT on the already-bound values. Gating on `__name__ == "__main__"` (rather than an
# unconditional module-level side effect) matters just as much as the ordering: an EARLIER version
# set these unconditionally, which silently poisoned every other test in the same pytest process
# the instant anything imported this module -- `os.environ` is process-wide and outlives any
# `finally`-based "restore" once a later import has already read the polluted value. `setdefault`
# (not a plain assignment) so an external caller's own override of one of these vars still wins.
if __name__ == "__main__":
    for _env_key, _env_value in NATIVE_ATAPI_ENV_OVERRIDES.items():
        os.environ.setdefault(_env_key, _env_value)

from sse2e import harness, uidump

import run_native_atapi_install
import run_siliconsheep_install as installer

HERE = Path(__file__).resolve().parent
FIXTURES_DIR = HERE / "tests" / "fixtures"
DEFAULT_FIXTURE_JSON = FIXTURES_DIR / "uidump-live-setup-assistant-quit-alert.json"
DEFAULT_FIXTURE_PNG = FIXTURES_DIR / "uidump-live-setup-assistant-quit-alert.png"


class GateFailure(RuntimeError):
    """A measured product failure (or a harness step that could not be completed)."""


# Exceptions this run's main loop treats as a bounded, recorded FAIL rather than an uncaught
# crash: our own GateFailure, a `uidump.wait_for_window`/`.snapshot` TimeoutError (the guest never
# produced what we needed), and an AssertionError from `uidump.find_item`/`.click_item` (the
# dialog didn't have what we expected). Any of these must still run cleanup and leave a bounded
# result -- not skip straight past the FAIL branch into an unrecorded stack trace.
EXPECTED_FAILURE_TYPES = (GateFailure, TimeoutError, AssertionError)


def log(message: str) -> None:
    print(message, flush=True)


def failure_result(exc: BaseException) -> dict[str, str]:
    """Map one of EXPECTED_FAILURE_TYPES to the `result` dict fields recording a FAIL verdict."""
    return {"verdict": "FAIL", "error": f"{type(exc).__name__}: {exc}"}


def source_identity(path: Path) -> dict | None:
    if not path.exists():
        return None
    st = path.stat()
    return {"path": str(path), "size": st.st_size, "mtime": st.st_mtime}


def _corner_background(img: "Image.Image") -> tuple[int, int, int]:
    w, h = img.size
    corners = [img.getpixel((0, 0)), img.getpixel((w - 1, 0)),
               img.getpixel((0, h - 1)), img.getpixel((w - 1, h - 1))]
    return tuple(sum(c[i] for c in corners) // 4 for i in range(3))


def nonbackground_fraction(png_path: Path, rect, *, tolerance: int = 24) -> float:
    """Fraction of pixels inside `rect` that differ from the image's corner background color by
    more than `tolerance` per channel -- a cheap "is there real drawn content here" pixel proof."""
    img = Image.open(png_path).convert("RGB")
    w, h = img.size
    bg = _corner_background(img)
    left, top = max(0, rect.left), max(0, rect.top)
    right, bottom = min(w, rect.right), min(h, rect.bottom)
    if right <= left or bottom <= top:
        return 0.0
    px = img.load()
    total = non_bg = 0
    for y in range(top, bottom):
        for x in range(left, right):
            total += 1
            r, g, b = px[x, y]
            if abs(r - bg[0]) > tolerance or abs(g - bg[1]) > tolerance or abs(b - bg[2]) > tolerance:
                non_bg += 1
    return non_bg / total if total else 0.0


def dark_ring_fraction(png_path: Path, rect, *, margin: int = 4, dark_max: int = 110) -> float:
    """Fraction of pixels in a `margin`-px band OUTSIDE `rect` that are dark -- the default-button
    highlight ring classic Mac OS draws around the dialog's default button."""
    img = Image.open(png_path).convert("RGB")
    w, h = img.size
    px = img.load()
    dark = total = 0
    for y in range(max(0, rect.top - margin), min(h, rect.bottom + margin)):
        for x in range(max(0, rect.left - margin), min(w, rect.right + margin)):
            if rect.left <= x < rect.right and rect.top <= y < rect.bottom:
                continue   # inside the button itself -- not the ring
            total += 1
            r, g, b = px[x, y]
            if (r + g + b) / 3 < dark_max:
                dark += 1
    return dark / total if total else 0.0


def _dismiss_alert_by_click(vnc, dump_dir: str, snap, dlg, fixture_capture: dict) -> None:
    """Answer one Setup Assistant alert. Captures the #1046 fixture bundle the first time the
    alert has ParamText or a hidden item; always dismisses via click_item on the live default
    button (falls back to Return only if #1046 could not prove any button actionable)."""
    default = uidump.default_button(dlg)
    if default is None:
        log("[assistant] no #1046-actionable default button on this alert -- falling back to "
           "Return (the pre-#1046 path)")
        vnc.key("enter")
        return

    is_fixture_shape = any(it.hidden or it.has_params for it in dlg.items)
    if is_fixture_shape and not fixture_capture.get("captured"):
        shot = Path(dump_dir) / "setup-assistant-quit-alert.png"
        vnc.capture(str(shot))
        content_fraction = nonbackground_fraction(shot, default.rect)
        ring_fraction = dark_ring_fraction(shot, default.rect)
        hidden_item = next((it for it in dlg.items if it.hidden), None)
        hidden_refusal = None
        if hidden_item is not None:
            try:
                uidump.click_item(vnc, snap, dlg, text=hidden_item.text)
                hidden_refusal = "NOT REFUSED -- click_item accepted a hidden item by name"
            except AssertionError as exc:
                hidden_refusal = str(exc)
        param_items = [
            {"authored": it.authored.text if it.authored else None, "live_text": it.text,
             "live_state": it.live_state, "live": vars(it.live) if it.live else None}
            for it in dlg.items if it.has_params
        ]
        time.sleep(1.0)
        try:
            snap2 = uidump.snapshot(dump_dir, timeout=5.0)
            dlg2 = snap2.front_window()
            stable = bool(dlg2 is not None and dlg2.is_dialog and not dlg2.title)
        except TimeoutError:
            snap2, dlg2, stable = None, None, False
        fixture_capture.update({
            "captured": True,
            "dump_dir": dump_dir,
            "raw_snapshot": snap.raw,
            "screenshot": str(shot),
            "default_button_text": default.text,
            "default_button_rect_source": default.rect_source,
            "default_button_text_source": default.text_source,
            "content_fraction": content_fraction,
            "ring_fraction": ring_fraction,
            "hidden_item_text": hidden_item.text if hidden_item else None,
            "hidden_item_refusal": hidden_refusal,
            "param_items": param_items,
            "stable_1s_later": stable,
        })
        log(f"[fixture] captured: default={default.text!r} content={content_fraction:.1%} "
           f"ring={ring_fraction:.1%} hidden={hidden_item.text if hidden_item else None} "
           f"params={[p['authored'] for p in param_items]}")
        if dlg2 is not None:
            snap, dlg = snap2, dlg2

    uidump.click_item(vnc, snap, dlg, default=True)


def click_through_setup_assistant_quit(vnc, dump_dir, proc, boot_log, *,
                                       appearance_timeout: float = 20.0,
                                       timeout: float = 90.0,
                                       fixture_capture: dict) -> None:
    """Drop-in replacement for `installer.quit_first_boot_assistant` (same call signature),
    monkeypatched in by `main()` for exactly one call. See module docstring.

    `run_native_atapi_install.main()`'s own top-level handler only catches `JourneyError` /
    `installer.siliconsheep.AcceptanceError` / `subprocess.CalledProcessError` -- a raw
    TimeoutError/AssertionError from a `uidump` call in here would otherwise escape uncaught
    through that unmodified call site and crash the whole ~15+ minute journey's caller. Re-wrap
    as AcceptanceError so any failure here surfaces through the SAME graceful path the original
    function used.
    """
    try:
        _click_through_setup_assistant_quit(vnc, dump_dir, proc, boot_log,
                                            appearance_timeout=appearance_timeout,
                                            timeout=timeout, fixture_capture=fixture_capture)
    except installer.siliconsheep.AcceptanceError:
        raise
    except (TimeoutError, AssertionError) as exc:
        raise installer.siliconsheep.AcceptanceError(
            f"{type(exc).__name__} in click_through_setup_assistant_quit: {exc}") from exc


def _click_through_setup_assistant_quit(vnc, dump_dir, proc, boot_log, *,
                                        appearance_timeout: float, timeout: float,
                                        fixture_capture: dict) -> None:
    dump_dir = str(dump_dir)
    appearance_deadline = time.monotonic() + appearance_timeout
    while time.monotonic() < appearance_deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            time.sleep(0.3)
            continue
        if snap.find(title="Mac OS Setup Assistant"):
            break
        time.sleep(0.3)
    else:
        raise installer.siliconsheep.AcceptanceError(
            f"Setup Assistant did not appear within {appearance_timeout:.0f}s of Finder readiness")

    deadline = time.monotonic() + timeout
    busy_deadline = time.monotonic() + 60.0
    last_quit_request = 0.0
    gone_confirmations = 0
    clicks_done = 0

    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            time.sleep(0.3)
            continue
        if not installer.assistant_still_owns_machine(snap):
            gone_confirmations += 1
            if gone_confirmations >= 3:
                return
            time.sleep(0.7)
            continue
        gone_confirmations = 0
        if installer.assistant_is_gathering_system_information(snap):
            if time.monotonic() >= busy_deadline:
                raise installer.siliconsheep.AcceptanceError(
                    "Setup Assistant remained in system-information initialization")
            time.sleep(0.5)
            continue
        now = time.monotonic()
        if installer.alert_is_awaiting_acknowledgement(snap) and last_quit_request > 0.0:
            if clicks_done >= installer.MAX_MODAL_RETURNS:
                raise installer.siliconsheep.AcceptanceError(
                    f"Setup Assistant's quit modal stayed up after {clicks_done} click attempts")
            dlg = snap.front_window()
            _dismiss_alert_by_click(vnc, dump_dir, snap, dlg, fixture_capture)
            clicks_done += 1
            time.sleep(2.5)
        elif now - last_quit_request >= 6.0:
            vnc.key("super-q")
            last_quit_request = now
        time.sleep(0.3)

    detail = ""
    try:
        vnc.capture(f"{dump_dir}/assistant-quit-giveup.png")
        detail = "\n" + uidump.snapshot(dump_dir, timeout=5.0).render()
    except Exception:
        detail = "\n(no guest UI snapshot at give-up)"
    raise installer.siliconsheep.AcceptanceError(
        f"Setup Assistant did not return control to Finder after {clicks_done} "
        f"click attempts; screen saved to {dump_dir}/assistant-quit-giveup.png{detail}")


def _target_disk_size(work: Path) -> int | None:
    """Actual allocated bytes of work/target.dsk (a sparse file) -- host-side, independent of the
    guest/UIDUMP entirely, so it stays observable even while the emulator is unresponsive."""
    target = work / "target.dsk"
    try:
        return target.stat().st_blocks * 512
    except OSError:
        return None


def _monitor_copy_progress(work: Path, stop_event, interval: float = 20.0) -> None:
    """Background thread: log work/target.dsk's allocated size every `interval`s so a failure can
    be read as "converging, just slow" (steady growth) vs. "stalled" (flat) -- see main()'s
    docstring reference to the manager's instrumentation requirement for attempt #7."""
    last = _target_disk_size(work)
    log(f"[copy-progress] monitoring {work / 'target.dsk'} every {interval:g}s "
       f"(initial allocated={last if last is not None else 'unknown'} bytes)")
    while not stop_event.wait(interval):
        size = _target_disk_size(work)
        if size is None:
            log("[copy-progress] target.dsk not statable right now")
            continue
        delta = "" if last is None else f" ({'+' if size >= last else ''}{(size - last) / 1e6:.1f}MB)"
        log(f"[copy-progress] {time.strftime('%H:%M:%S')} allocated={size / 1e6:.1f}MB{delta}")
        last = size


# On a journey failure, capture what was ACTUALLY happening before this run's own cleanup tears
# the emulator down -- independent of UIDUMP (which is exactly what was starved when this fires).
# Read-only, bounded, and must never suppress cleanup: see `_capture_diagnostics_before_cleanup`'s
# own try/except-per-step design and its caller in main().
DIAGNOSTIC_CAPTURE_BUDGET = 15.0


def _find_lease_for_dump_dir(dump_dir: Path) -> dict[str, str] | None:
    """Read-only: find the slot lease whose recorded launch env used this exact NS_UI_DUMP_DIR --
    used only to locate a VNC port / boot log / emulator pid for OUR OWN diagnostic capture,
    never to act on (or even identify) another run's lease by any other means."""
    needle = f"NS_UI_DUMP_DIR={dump_dir}"
    for lease_path in Path("/tmp/ss-slots").glob("slot*/lease"):
        try:
            text = lease_path.read_text()
        except OSError:
            continue
        if needle in text:
            fields: dict[str, str] = {}
            for line in text.splitlines():
                if "=" in line:
                    key, _, value = line.partition("=")
                    fields[key] = value
            return fields
    return None


def _capture_diagnostics_before_cleanup(work: Path, receipt_dir: Path) -> dict[str, object]:
    """Best-effort, bounded (`DIAGNOSTIC_CAPTURE_BUDGET`s), NEVER raises: on a journey failure,
    grab an independent VNC screenshot, the frontApp/modal sampler's last line, a bounded boot-log
    tail, and the current UIDUMP handshake files -- all read-only, before `main()`'s `finally`
    tears the emulator down. Each step is wrapped separately so one failure (e.g. VNC itself not
    responding) cannot hide the others; every unavailable step is annotated with why, never
    silently dropped. Returns what was captured (paths + sizes) or why not, for the result/log.
    """
    result: dict[str, object] = {}
    deadline = time.monotonic() + DIAGNOSTIC_CAPTURE_BUDGET
    dump_dir = work / "ui"
    try:
        receipt_dir.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        return {"error": f"could not create receipt dir: {exc}"}

    lease = _find_lease_for_dump_dir(dump_dir)
    if lease is None:
        result["error"] = "could not locate this run's slot lease for diagnostic capture"
        return result
    result["lease_label"] = lease.get("label")
    rundir = Path(lease["rundir"]) if "rundir" in lease else None

    try:
        port = None
        if rundir is not None and (rundir / "prefs").exists() and time.monotonic() < deadline:
            prefs_text = (rundir / "prefs").read_text()
            port = next((line.split()[1] for line in prefs_text.splitlines()
                        if line.startswith("vncport ")), None)
        if rundir is None or not (rundir / "boot.log").exists():
            result["screenshot"] = "unavailable (no boot.log found in run-local dir)"
        else:
            from sse2e import rpc as rpc_mod, session as session_mod
            transport = session_mod.resolve_console_transport()
            if transport == "vnc" and port is None:
                result["screenshot"] = "unavailable (no vncport found in run-local prefs)"
            elif transport != "vnc" and rpc_mod.socket_path_from_log((rundir / "boot.log").read_text(errors="replace")) is None:
                result["screenshot"] = "unavailable (no C2.0 RPC endpoint found in run-local boot.log)"
            else:
                vnc = session_mod.open_console_for_log(
                    rundir / "boot.log",
                    legacy_port=int(port) if port else None,
                    timeout=min(5.0, max(0.1, deadline - time.monotonic())),
                )
                try:
                    shot = receipt_dir / "diagnostic-screenshot.png"
                    vnc.capture(str(shot))
                    result["screenshot"] = str(shot)
                    result["screenshot_bytes"] = shot.stat().st_size
                finally:
                    vnc.close(shutdown_reactor=False)
    except Exception as exc:
        result["screenshot"] = f"unavailable ({type(exc).__name__}: {exc})"

    try:
        if rundir is not None and (rundir / "boot.log").exists() and time.monotonic() < deadline:
            lines = (rundir / "boot.log").read_text(errors="replace").splitlines()
            app_lines = [ln for ln in lines if ln.startswith("[APP]")]
            result["last_app_sample"] = app_lines[-1] if app_lines else "unavailable (no [APP] line in this boot)"
            result["boot_log_tail"] = "\n".join(lines[-40:])
        else:
            result["last_app_sample"] = "unavailable (no boot.log found for this run's lease)"
    except Exception as exc:
        result["last_app_sample"] = f"unavailable ({type(exc).__name__}: {exc})"

    try:
        copied = []
        if dump_dir.exists():
            for name in ("ns_ui.req", ".ns_ui.req.consumed", "ns_ui.A.json", "ns_ui.done"):
                src = dump_dir / name
                if src.exists():
                    dst = receipt_dir / name.lstrip(".")
                    shutil.copy2(src, dst)
                    copied.append(str(dst))
        result["handshake_files_copied"] = copied
    except Exception as exc:
        result["handshake_files_copied"] = f"unavailable ({type(exc).__name__}: {exc})"

    return result


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fixture-json", type=Path, default=DEFAULT_FIXTURE_JSON,
                    help="where to write the captured #1046 live fixture (measured oracle)")
    ap.add_argument("--fixture-png", type=Path, default=DEFAULT_FIXTURE_PNG,
                    help="where to save the captured alert screenshot")
    ap.add_argument("--work", type=Path, default=None,
                    help="pin the native-install journey's work dir (default: a fresh tempdir, "
                         "removed after the fixture/receipt are extracted)")
    args = ap.parse_args()

    fixture_capture: dict = {}
    original_quit = installer.quit_first_boot_assistant

    def _patched_quit(vnc, dump_dir, proc, boot_log, appearance_timeout=20.0, timeout=90.0):
        return click_through_setup_assistant_quit(
            vnc, dump_dir, proc, boot_log, appearance_timeout=appearance_timeout,
            timeout=timeout, fixture_capture=fixture_capture)

    own_work = args.work is None
    # The native journey refuses to adopt an existing directory. Keep a private
    # temp parent for cleanup, but hand it a child which does not exist yet.
    owned_parent = (Path(tempfile.mkdtemp(prefix="i1046-setup-assistant-"))
                    if own_work else None)
    work = args.work or (owned_parent / "native-journey")
    installer.quit_first_boot_assistant = _patched_quit
    stop_progress = threading.Event()
    progress_thread = threading.Thread(target=_monitor_copy_progress, args=(work, stop_progress),
                                       daemon=True)
    progress_thread.start()
    try:
        log(f"[journey] calling run_native_atapi_install.main() -- work={work}")
        exit_code = run_native_atapi_install.main(["--work", str(work)])
    except (run_native_atapi_install.JourneyError, installer.siliconsheep.AcceptanceError,
            subprocess.CalledProcessError, TimeoutError) as exc:
        # run_native_atapi_install.py's OWN `if __name__` guard is what normally catches the first
        # three (never inside main() itself) and runs its cleanup -- calling main() as a library
        # function bypasses both, which is exactly how the first attempt at this leaked a live
        # emulator + held slot lease. Reproduce that same catch + cleanup sequence here. TimeoutError
        # is added because run_native_atapi_install.py's own bare `uidump.snapshot`/`.wait_for_window`
        # calls raise it directly and uncaught (line 603's repeated failure) -- it deserves the SAME
        # bounded-FAIL treatment as the other three, not an escaped traceback.
        log(f"[journey] FAIL: {exc}")
        exit_code = 3
        # BEFORE cleanup/teardown: capture what was actually on screen/in the handshake/in the
        # boot log while the emulator is still alive. Never let this suppress cleanup below.
        try:
            diagnostics = _capture_diagnostics_before_cleanup(work, work / "diagnostics")
            log("[diagnostics] " + json.dumps(diagnostics, default=str)[:4000])
        except Exception as diag_exc:
            log(f"[diagnostics] capture itself failed, proceeding to cleanup: {diag_exc}")
    finally:
        stop_progress.set()
        progress_thread.join(timeout=5.0)
        installer.quit_first_boot_assistant = original_quit
        run_native_atapi_install.cleanup()
        installer.cleanup_active_launches()
        installer.vnc_driver.shutdown()

    result: dict[str, object] = {
        "schema_version": 1,
        "native_install_exit_code": exit_code,
        "fixture_captured": bool(fixture_capture.get("captured")),
    }
    for key in ("default_button_text", "default_button_rect_source", "default_button_text_source",
               "content_fraction", "ring_fraction", "hidden_item_text", "hidden_item_refusal",
               "param_items", "stable_1s_later"):
        if key in fixture_capture:
            result[key] = fixture_capture[key]

    if not fixture_capture.get("captured"):
        result["verdict"] = "FAIL"
        result["error"] = ("no ParamText/hidden alert was encountered during the Setup "
                           "Assistant quit sequence")
    elif fixture_capture.get("hidden_item_text") is not None and \
            fixture_capture.get("hidden_item_refusal", "").startswith("NOT REFUSED"):
        result["verdict"] = "FAIL"
        result["error"] = "click_item did not refuse the hidden item"
    elif exit_code != 0:
        # The fixture is still valid evidence even if a LATER, unrelated journey step failed --
        # report both rather than let one obscure the other.
        result["verdict"] = "FAIL"
        result["error"] = f"fixture captured, but the native install journey exited {exit_code}"
    else:
        result["verdict"] = "PASS"

    if fixture_capture.get("raw_snapshot") is not None:
        args.fixture_json.parent.mkdir(parents=True, exist_ok=True)
        fixture_doc = {
            "_provenance": {
                "captured": "live, from a real native-ATAPI Mac OS 9.2.2 install/boot (#1046)",
                "producer": "SheepShaver/e2e/run_uidump_live_items.py:click_through_setup_assistant_quit",
                "role": "measured live oracle -- see docs/UI-INTROSPECTION.md 'Live item state'; "
                        "contrast with the byte-identical uidump-assistant-quit-alert.json, which "
                        "is unmeasured legacy (schema-v1, no live/authored/actionable fields)",
            },
            **fixture_capture["raw_snapshot"],
        }
        args.fixture_json.write_text(json.dumps(fixture_doc, indent=2) + "\n")
        result["fixture_json"] = str(args.fixture_json)
        screenshot = fixture_capture.get("screenshot")
        if screenshot and Path(screenshot).exists():
            args.fixture_png.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(screenshot, args.fixture_png)
            result["fixture_png"] = str(args.fixture_png)
            result["fixture_png_bytes"] = args.fixture_png.stat().st_size

    if own_work:
        size_before = sum(f.stat().st_size for f in work.rglob("*") if f.is_file())
        shutil.rmtree(owned_parent, ignore_errors=True)
        result["work_dir_cleaned_up"] = str(owned_parent)
        result["work_dir_bytes_before_cleanup"] = size_before

    log(json.dumps({k: v for k, v in result.items() if k != "param_items"}, indent=2, default=str))
    if "param_items" in result:
        log("param_items: " + json.dumps(result["param_items"], indent=2))
    return 0 if result["verdict"] == "PASS" else 1


if __name__ == "__main__":
    try:
        if "-h" not in sys.argv[1:] and "--help" not in sys.argv[1:]:
            run_native_atapi_install.require_install_admission(cli=True)
    except run_native_atapi_install.JourneyError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(3)
    harness.hard_exit(main())
