"""P1 lifecycle scenario: boot -> host->guest shutdown hook -> assert clean exit."""
from __future__ import annotations

import os
import re
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

from . import drive, guest_clock, imagecmp, observe, shutdown_wait, uidump, workload
from .runner import Runner, attach_runner_console
from .vnc import Vnc
from .workload import WorkloadResult, WorkloadSpec


@dataclass
class Result:
    ok: bool
    reason: str
    log: str


def _request_and_await_shutdown(runner: Runner,
                                base_s: float) -> shutdown_wait.WaitResult:
    """Send the authentic Shut Down request and wait with the #2502 progress-aware rule.

    The base bound is the caller's own shutdown_timeout; it is extended only while the
    emulator log shows in-band shutdown progress (sse2e/shutdown_wait.py). The returned
    exit code feeds the caller's unchanged clean-shutdown check. A timeout here is still a
    failed scenario: these runners have no UNMEASURED exit, so a load-confounded verdict
    is reported in the reason text but scored FAIL, never PASS.
    """
    tail = shutdown_wait.TextTail(runner.log_text)
    runner.request_shutdown()
    return shutdown_wait.wait_for_shutdown(
        poll=runner.wait, read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(float(base_s)))


def run_lifecycle(
    *,
    emulator: str,
    prefs: str,
    vncport: int,
    boot_timeout: float = 90.0,
    shutdown_timeout: float = 30.0,
    artifact_dir: Path | None = None,
) -> Result:
    dump_dir = tempfile.mkdtemp(prefix="ss-ui-")
    os.environ["NS_UI_DUMP_DIR"] = dump_dir

    runner = Runner(argv=[emulator, "--config", prefs])
    runner.start()
    try:
        # 1. Wait for the deterministic boot-ready signal.
        ev = _await_boot_ready(runner, boot_timeout)
        if ev is None:
            return Result(False, "boot timed out (no [BOOT] idle) — if the guest shows the '?' "
                          "no-boot-disk icon, a stray SheepShaver likely holds the disk image "
                          "(check `pgrep SheepShaver`)", runner.log_text())
        if not observe.is_desktop_ready(ev):
            return Result(
                False,
                f"boot blocked on dialog (frontApp={ev.front_app!r} modal={ev.modal})",
                runner.log_text(),
            )

        # 2. Wait for the SETTLED-desktop signal ([READY]) before shutting down — more robust than the
        #    first [BOOT] idle, which can fire while the Finder is still drawing / startup items launch.
        #    Fall back to a short blind settle if [READY] doesn't arrive (e.g. a medium that never
        #    fully settles), so the smoke can't hang waiting on it.
        if not _await_ready(runner, READY_TIMEOUT):
            time.sleep(2.0)

        # Introspection corroboration (non-fatal): log the actual on-screen window list at the
        # settled desktop. Proves the harness can "see" the guest UI; does not gate the result yet.
        try:
            snap = uidump.snapshot(dump_dir, timeout=10.0)
            wins = ", ".join(f"[{w.index}]{w.title!r}({w.window_class})" for w in snap.windows) or "(none)"
            print(f"  [ui] desktop snapshot: {len(snap.windows)} windows, modal={snap.modal_active}: {wins}",
                  flush=True)
            # The Finder installs File/Edit/View incrementally after the desktop settles, so poll a
            # few seconds for the full menu bar before the self-check (non-fatal).
            mb = snap.menu_bar
            deadline = time.monotonic() + 20.0
            while (mb is None or mb.menu("File") is None) and time.monotonic() < deadline:
                time.sleep(1.0)
                try:
                    mb = uidump.snapshot(dump_dir, timeout=8.0).menu_bar
                except TimeoutError:
                    pass  # emulator briefly non-idle; keep polling
            if mb is not None:
                titles = [m.title for m in mb.menus]
                fm = mb.menu("File")
                fkeys = {it.text: it.cmd_key for it in fm.items if it.cmd_key} if fm else {}
                file_ok = (len(titles) >= 3 and titles[1] == "File" and titles[2] == "Edit")
                print(f"  [ui] menu bar: {len(mb.menus)} menus {titles} | File/Edit_ok={file_ok} "
                      f"File keys={fkeys}", flush=True)
        except Exception as e:
            print(f"  [ui] snapshot unavailable (non-fatal): {e}", flush=True)

        # 3. Request a clean shutdown via the host->guest hook (SIGUSR1 -> the emulator injects
        #    the ADB Power key + Return; the guest runs its real shutdown from its own event loop).
        #    No VNC menu-clicking — the only VNC use is an optional, best-effort boot screenshot.
        if artifact_dir:
            v = None
            try:
                v = attach_runner_console(runner, legacy_port=vncport, vnc_factory=Vnc)
                v.capture(str(artifact_dir / "01-desktop.png"))
            except Exception:
                pass  # screenshot is a debugging artifact, not on the critical path
            finally:
                if v is not None:
                    try:
                        v.close()
                    except Exception:
                        pass
                # ALWAYS stop vncdotool's reactor — even if connect/capture raised. Otherwise the
                # orphaned non-daemon reactor thread blocks interpreter exit (process hangs after the
                # PASS line). api.shutdown() is safe to call whether or not the reactor came up.
                drive.reactor_shutdown()
        # 3. Assert clean exit: process exits on its own, log shows both signatures.
        waited = _request_and_await_shutdown(runner, shutdown_timeout)
        code = waited.exit_code
        if code is None:
            return Result(False, "shutdown timed out — process did not exit (had to kill): "
                          + waited.error_text(), runner.log_text())
        text = runner.log_text()
        if drive.clean_shutdown(code, text):
            return Result(True, "clean lifecycle: booted to Finder, clean shutdown, exit 0", text)
        return Result(
            False,
            f"unclean exit (code={code}, clean_signatures={observe.saw_clean_shutdown(text)})",
            text,
        )
    finally:
        runner.terminate()


# Aliases for the moved primitives — kept for any import that references scenario.READY_TIMEOUT
# (harness.py, tests). All gate/drive logic now lives in drive.py.
READY_TIMEOUT = drive.READY_TIMEOUT
_nlines = drive._nlines
_await_boot_ready = drive._await_boot_ready
_await_ready = drive._await_ready
_await_since = drive._await_since
_drive_until = drive._drive_until
_await_front_app = drive._await_front_app
_await_app = drive._await_app


# --- Benchmark scenario (Speedometer) -------------------------------------------------

# Speedometer auto-launches from the guest Startup Items; we wait for its [APP] signal (deterministic)
# to detect both the launch AND the "tests are done!" dialog (modal=1) — no fixed benchmark sleep.
SPEEDO_LAUNCH_TIMEOUT = 90.0   # max wait for Speedometer to launch + idle on its splash
BENCH_DONE_TIMEOUT = 240.0     # max wait for the "tests are done!" dialog (suite is ~90s)


@dataclass
class BenchResult:
    ok: bool
    reason: str
    log: str
    result_image: str | None = None
    duration_s: float | None = None  # measured suite runtime (a coarse perf signal)
    report_saved: bool = False       # whether the in-guest Cmd-T text-report save was driven
    guest_clock: dict[str, object] | None = None


def run_benchmark(
    *,
    emulator: str,
    prefs: str,
    vncport: int,
    boot_timeout: float = 90.0,
    shutdown_timeout: float = 30.0,
    artifact_dir: Path,
    select_existing_report: bool = False,
) -> BenchResult:
    """Boot the benchmark disk, drive Speedometer's full suite, capture results, shut down.

    Sequence (Speedometer auto-launches from the guest Startup Items):
      splash -> Return; registration -> Esc; Cmd+A (run all) -> "choose drive" dialog ->
      Return (OK = the main Desktop disk) -> ~90 s benchmark -> screenshot results.
    """
    dump_dir = tempfile.mkdtemp(prefix="ss-ui-")
    os.environ["NS_UI_DUMP_DIR"] = dump_dir

    runner = Runner(argv=[emulator, "--config", prefs],
                    env={**os.environ, "NS_GUEST_CLOCK_TRACE": "1", "NS_TIME_SCALE": "1"})
    runner.start()
    vnc = None
    try:
        ev = _await_boot_ready(runner, boot_timeout)
        if ev is None:
            return BenchResult(False, "boot timed out (no [BOOT] idle) — if the guest shows the '?' "
                               "no-boot-disk icon, a stray SheepShaver likely holds the disk image "
                               "(check `pgrep SheepShaver`)", runner.log_text())

        # Wait DETERMINISTICALLY for Speedometer to auto-launch and idle on its splash (the [APP]
        # signal), instead of a fixed sleep — boot+launch time is highly variable.
        if not _await_app(runner, "Speedometer", SPEEDO_LAUNCH_TIMEOUT):
            return BenchResult(False, "Speedometer did not launch (no [APP] frontApp='Speedometer')",
                               runner.log_text())
        vnc = attach_runner_console(runner, legacy_port=vncport, vnc_factory=Vnc)

        # Every drive step is SIGNAL-GATED on the actual guest window transition (the enriched [APP]
        # title=/modal= signals) instead of a fixed sleep: we proceed the instant the guest reaches
        # the next state, each gate prints its elapsed time (perf instrumentation), and a key that
        # didn't take is resent (_drive_until). Faster than fixed sleeps when the guest is quick, and
        # robust — never races ahead, self-corrects if a key lands before the window is input-ready.
        timings: dict[str, float] = {}

        # Splash -> main window. Predicate is sound because the splash is the ONLY Speedometer state
        # before the main window, and it is modal — so the first non-modal Speedometer event is the
        # main window. Resend Enter every 3 s until then (the splash drops input for a variable
        # ~10-24 s).
        t = _drive_until(runner, vnc, "enter", lambda e: "Speedometer" in e.app and not e.modal,
                         "splash->main", timeout=40.0, resend=3.0)
        if t is None:
            return BenchResult(False, "splash did not dismiss to Speedometer's main window",
                               runner.log_text())
        timings["splash"] = t

        vnc.key("esc"); time.sleep(0.5)          # dismiss the optional registration prompt (absent on
                                                 # this build, so there's no signal to gate on — brief)

        # Cmd+A = "run all" -> "choose a disk" dialog. Predicate `e.modal` is sound here because the
        # main window (just reached) is non-modal, so the first modal event AFTER Cmd+A is this dialog.
        t = _drive_until(runner, vnc, "super-a", lambda e: e.modal, "choose-disk dialog",
                         timeout=20.0, resend=4.0)
        if t is None:
            return BenchResult(False, "choose-disk dialog did not appear after Cmd+A",
                               runner.log_text())
        timings["choose"] = t

        # [Plan 2a] Live verification + de-facto dialog identity: log the choose-disk dialog's DITL
        # items. Non-fatal — a hiccup here must not fail the benchmark.
        try:
            snap = uidump.snapshot(dump_dir, timeout=8.0)
            dlg = snap.front_dialog()
            if dlg is not None:
                def _fmt(it):
                    s = f"{it.type}:{it.text!r}@({it.rect.left},{it.rect.top})"
                    if it.value is not None:
                        ok = (it.crect is not None
                              and it.crect.left == it.rect.left and it.crect.top == it.rect.top
                              and it.crect.right == it.rect.right and it.crect.bottom == it.rect.bottom)
                        s += f" val={it.value} hil={it.hilite} crect_ok={ok}"
                    return s
                items = ", ".join(_fmt(it) for it in dlg.items) or "(none)"
                print(f"  [ui] choose-disk dialog: refCon={dlg.ref_con} default={dlg.default_item} "
                      f"{len(dlg.items)} items: {items}", flush=True)
            else:
                _fw = snap.front_window()
                _ft = _fw.title if _fw is not None else None
                print(f"  [ui] choose-disk: front is not a dialog (front={_ft!r})", flush=True)
        except Exception as e:
            print(f"  [ui] dialog snapshot unavailable (non-fatal): {e}", flush=True)

        since = _nlines(runner)
        vnc.key("enter")                         # OK = the main Desktop disk -> benchmark runs
        # The benchmark-finished signal is Speedometer's "All Done!" alert (title=) — unambiguous,
        # unlike the older modal=1 count, which also matched the choose-disk dialog.
        duration_s = _await_since(runner, since, lambda e: "All Done" in e.title,
                                  BENCH_DONE_TIMEOUT, "benchmark")
        if duration_s is None:
            return BenchResult(False, "benchmark did not finish (no 'All Done!' alert within timeout)",
                               runner.log_text())
        # Qualify the clock over the score-producing interval itself, from the
        # Run-All action to the All-Done signal. A healthy clock later during
        # shutdown must never bless scores produced under a bad clock.
        benchmark_log = "\n".join(runner.log_text().splitlines()[since:])
        benchmark_clock = guest_clock.qualify(
            benchmark_log, require_guest_owner=True, require_timescale_one=True,
            config_text=runner.log_text(),
        ).to_dict()

        time.sleep(1.0)                          # let the alert settle before the screenshot
        img = str(artifact_dir / "benchmark-result.png")
        try:
            vnc.capture(img)                     # capture the results (with the "All Done!" alert up)
        except Exception:
            pass                                 # the screenshot is a debugging artifact, not critical
        vnc.key("enter"); time.sleep(1.5)        # dismiss "All Done!" -> guest returns to idle

        # Save the text report onto the (throwaway) run-copy disk so the host can extract it after
        # shutdown, then quit Speedometer back to the Finder (the Power-key shutdown hook only raises
        # the Shut Down dialog at the Finder, not over a frontmost app). Report export remains best-
        # effort, but reaching a stable Finder is a lifecycle prerequisite: requesting Power over a
        # still-frontmost Speedometer only manufactures a shutdown timeout.
        report_saved = False
        try:
            report_saved = _save_text_report(
                runner, vnc, dump_dir=dump_dir, select_existing=select_existing_report)
        except Exception as exc:
            print(f"  [ui] report save unavailable (non-fatal): {exc}", flush=True)
        try:
            at_finder = _quit_to_finder(runner, vnc, dump_dir=dump_dir)
        except Exception as exc:
            print(f"  [ui] quit-to-Finder failed: {exc}", flush=True)
            at_finder = False
        if not at_finder:
            failure_img = str(artifact_dir / "benchmark-shutdown-failure.png")
            try:
                vnc.capture(failure_img)
            except Exception:
                failure_img = img
            vnc.close()
            return BenchResult(False,
                               "Speedometer did not reach a stable Finder; shutdown was not requested",
                               runner.log_text(), failure_img, duration_s,
                               report_saved=report_saved, guest_clock=benchmark_clock)
        vnc.close()

        waited = _request_and_await_shutdown(runner, shutdown_timeout)
        code = waited.exit_code
        log = runner.log_text()
        gates = " ".join(f"{k}={v:.1f}s" for k, v in timings.items())
        ok, reason = _benchmark_verdict(code, log)   # honest PASS: requires a real clean shutdown
        if code is None:
            reason = f"{reason}: {waited.error_text()}"
        if not ok:
            return BenchResult(False, reason, log, img, duration_s,
                               report_saved=report_saved, guest_clock=benchmark_clock)
        return BenchResult(True,
                           f"benchmark complete in {duration_s:.0f}s (gates: {gates}); results + log captured",
                           log, img, duration_s, report_saved=report_saved,
                           guest_clock=benchmark_clock)
    finally:
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        # ALWAYS tear down vncdotool's Twisted (non-daemon) reactor. A benchmark that returns early
        # (a drive gate timed out) or raises mid-drive would otherwise leave the reactor thread alive
        # and HANG the process after printing the result line — the exact trap vnc.py / run_smoke.py
        # warn about. api.shutdown() is safe on every path (whether or not a Vnc was created / the
        # reactor came up); the happy path already closed it, so this is the catch-all. (run_lifecycle
        # does the same in its finally — keep them consistent.)
        drive.reactor_shutdown()
        # Always save the emulator log (even on early failure) — terminal output for analysis.
        try:
            (artifact_dir / "benchmark-emulator.log").write_text(runner.log_text())
        except Exception:
            pass
        runner.terminate()


def _benchmark_verdict(code: int | None, log: str) -> tuple[bool, str]:
    """Decide PASS/FAIL from the emulator's exit code + log. HONEST PASS: a clean exit *code* alone
    isn't enough — require the guest's real clean-shutdown signatures (`observe.saw_clean_shutdown`:
    "Shutdown complete." + the atexit session line), so a green benchmark means the harness genuinely
    drove an unattended shutdown, not that the process merely exited. Returns (ok, reason)."""
    if code is None:
        return False, "shutdown timed out after benchmark (had to kill)"
    if not drive.clean_shutdown(code, log):
        clean = observe.saw_clean_shutdown(log)
        return False, (f"benchmark ran but the shutdown was not clean "
                       f"(exit={code}, clean_signatures={clean})")
    return True, "shutdown clean"


def _focused_report_filename(snap, dlg, edits):
    """Authenticate the filename owner; DITL text cannot establish focus."""
    if len(edits) != 1 or not snap.clickable(dlg) or not snap.nonce:
        return None
    edit = edits[0]
    live = edit.live
    saves = [item for item in dlg.items if item.type == "button" and item.text == "Save"]
    if (not dlg._d.get("ptr") or edit.hidden or edit.actionable is False
            or edit.live_state != "live" or live is None or live.source != "TERecord"
            or live.focused is not True or live.complete is not True
            or not isinstance(live.text, str) or live.text != edit.text
            or live.length != len(live.text.encode("mac-roman", errors="replace"))
            or len(saves) != 1):
        return None
    save = saves[0]
    if (not save.enabled or not save.is_default or save.actionable is not True
            or save.live_state != "live" or save.live is None
            or save.live.source != "ControlRecord"):
        return None
    return edit


def _save_text_report(runner: Runner, vnc: Vnc, dump_dir: str | None = None,
                      select_existing: bool = False) -> bool:
    """Drive Cmd-T "Save Text Report" and save it under the deterministic `e2e-report` name.

    Standard File may supply an empty field or a nonempty default filename. A focused live
    nonempty field is replaced once, then read back before Save; the legacy empty-field/list
    selection route remains separate. Builds without UIDUMP retain the historical default-name
    fallback. Returns True if the modal opened and committed (and Replace was seen when required).
    """
    since = _nlines(runner)
    vnc.key("super-t")                                # File > Save Text Report...
    if _await_since(runner, since, lambda e: e.modal, 8.0, "save-dialog") is None:
        return False                                  # no save dialog appeared
    if dump_dir is not None:
        deadline = time.monotonic() + 15.0
        special_accepted = False
        name_attempts = 0
        existing_entered = False
        existing_entered_at = 0.0
        named = False
        save_clicked = False
        replace_clicked = False
        focused_name_target = None
        focused_name_nonce = None
        while time.monotonic() < deadline:
            try:
                snap = uidump.snapshot(
                    dump_dir, timeout=min(2.0, max(0.5, deadline - time.monotonic())))
            except TimeoutError:
                continue
            dlg = snap.front_dialog()
            if dlg is None:
                if save_clicked and (not select_existing or replace_clicked):
                    print("  [gate] text-report-save: committed", flush=True)
                    return True
                time.sleep(0.2)
                continue
            texts = {it.text for it in dlg.items}
            static = " ".join(it.text or "" for it in dlg.items if it.type == "staticText")
            if (focused_name_target is not None and not save_clicked
                    and (dlg._d.get("ptr") != focused_name_target[0] or "Save" not in texts)):
                print("  [ui] text report: pending filename dialog changed", flush=True)
                break
            if "special information about your system" in static and not special_accepted:
                # UIDUMP proves OK is the enabled default. Keyboard activation is
                # preferable here because it is equally authentic and does not
                # depend on absolute-pointer convergence on NewWorld.
                vnc.key("enter")
                special_accepted = True
                print("  [ui] text report: accepted optional system-information prompt", flush=True)
                time.sleep(0.3)
                continue
            if "special information about your system" in static:
                time.sleep(0.2)                       # same prompt has not retired yet
                continue
            edits = [it for it in dlg.items if it.type == "editText" and it.enabled]
            # A nonempty Standard File default is an actual filename, not the
            # empty-field file-list protocol below. Bind its live TE owner and
            # edit once. Keeping this pending state separate prevents a transient
            # empty/partial read from sending the list-selection Enter too early.
            if not save_clicked and (focused_name_target is not None or
                    (name_attempts == 0 and "Save" in texts and any(it.text for it in edits))):
                edit = _focused_report_filename(snap, dlg, edits)
                if edit is None or "Save" not in texts:
                    print("  [ui] text report: filename ownership unavailable", flush=True)
                    break
                target = (dlg._d["ptr"], edit.index)
                if focused_name_target is not None and target != focused_name_target:
                    print("  [ui] text report: filename owner changed", flush=True)
                    break
                if focused_name_target is None:
                    focused_name_target = target
                    if edit.text != "e2e-report":
                        if time.monotonic() >= deadline:
                            break
                        vnc.key("super-a")
                        if time.monotonic() >= deadline:
                            break
                        vnc.type_text("e2e-report", delay=0.02)
                        focused_name_nonce = snap.nonce
                        time.sleep(min(0.2, max(0, deadline - time.monotonic())))
                        continue
                # Readback must be a new snapshot of the same focused field,
                # including after delayed input. Never resend or reset deadline.
                if (snap.nonce == focused_name_nonce or edit.text != "e2e-report"):
                    time.sleep(min(0.2, max(0, deadline - time.monotonic())))
                    continue
                if time.monotonic() >= deadline:
                    break
                named = True
            if (edits and "Save" in texts and not edits[0].text and select_existing
                    and name_attempts == 0):
                # Classic Standard File makes the empty filename field the
                # keyboard target even though UIDUMP has no focus bit for it.
                # Type directly: Tab and Cmd-A are not neutral here and were
                # live-observed leaving the field empty on NewWorld.
                vnc.type_text("e2e-report", delay=0.02)
                name_attempts = 1
                time.sleep(0.3)
                continue
            if (edits and "Save" in texts and not edits[0].text and not select_existing
                    and name_attempts == 0):
                # OldWorld/HLE has reliable absolute clicks and Standard File's
                # edit control is the established path.  Keep it separate from
                # NewWorld's pre-seeded list-selection protocol.
                uidump.click_item(vnc, snap, dlg, type="editText")
                vnc.key("super-a")
                vnc.type_text("e2e-report", delay=0.02)
                name_attempts = 2
                time.sleep(0.3)
                continue
            if (edits and "Save" in texts and not edits[0].text and select_existing
                    and name_attempts == 1 and not existing_entered):
                # NewWorld Standard File leaves keyboard focus on its file-list
                # userItem.  The caller pre-seeds e2e-report in this directory,
                # so the typing above type-selects that real entry even though
                # UIDUMP still sees a blank editText.  Return chooses it and
                # advances to the guest-owned Replace confirmation.
                vnc.key("enter")
                existing_entered = True
                existing_entered_at = time.monotonic()
                print("  [ui] text report: selected pre-seeded 'e2e-report'", flush=True)
                time.sleep(0.5)
                continue
            if (edits and "Save" in texts and not edits[0].text and select_existing
                    and existing_entered):
                if time.monotonic() - existing_entered_at < 2.0:
                    time.sleep(0.2)
                    continue
                print("  [ui] text report: pre-seeded selection did not advance", flush=True)
                break
            if (edits and "Save" in texts and not edits[0].text and name_attempts == 1
                    and not select_existing):
                # If the Standard File implementation did not grant initial
                # keyboard focus, use the verified edit rectangle as a bounded
                # fallback and give the native NewWorld cursor time to settle.
                uidump.click_item(vnc, snap, dlg, type="editText", settle=1.0)
                vnc.type_text("e2e-report", delay=0.02)
                name_attempts = 2
                time.sleep(0.3)
                continue
            if name_attempts and any(it.text == "e2e-report" for it in edits):
                named = True
                print("  [ui] text report: verified name 'e2e-report'", flush=True)
            if named and "Save" in texts and not save_clicked:
                vnc.key("enter")
                save_clicked = True
                time.sleep(0.3)
                continue
            if save_clicked and "Save" in texts:
                time.sleep(0.2)                       # same dialog has not retired yet
                continue
            if "Replace" in texts and "Replace existing" in static and not replace_clicked:
                replace = uidump.find_item(dlg, type="button", text="Replace")
                print("  [ui] text report: verified Replace for pre-seeded target "
                      f"(default={replace.is_default})", flush=True)
                if replace.is_default:
                    vnc.key("enter")
                else:
                    # Classic Standard File deliberately defaults this destructive
                    # confirmation to Cancel.  Click only the guest-verified Replace
                    # rectangle, then prove the modal retired and the report parses.
                    uidump.click_item(vnc, snap, dlg, type="button", text="Replace", settle=1.5)
                replace_clicked = True
                save_clicked = True
                time.sleep(0.3)
                continue
            print("  [ui] text report blocked by unexpected dialog: " + ", ".join(
                f"{it.type}:{it.text!r}" for it in dlg.items), flush=True)
            break
        print("  [gate] text-report-save: TIMEOUT", flush=True)
    else:
        since = _nlines(runner)
        vnc.key("enter")                              # legacy default-name fallback
        if _await_since(runner, since, lambda e: not e.modal, 8.0,
                        "save-commit") is not None:
            return True
    since = _nlines(runner)                            # dialog stuck — Escape it so it can't block quit
    vnc.key("esc")
    _await_since(runner, since, lambda e: not e.modal, 5.0, "save-cancel")
    return False


_SPEEDOMETER_WINDOW_TITLES = {
    "Benchmark Mix", "Color Benchmarks", "FPU Benchmarks",
    "Hardware Information", "Performance Test", "System Comparison",
    "Text File",
}


def _finder_snapshot(snap) -> tuple[bool, str | None]:
    """Classify one UIDUMP without trusting the noisy frontApp telemetry stream."""
    speedometer_visible = any(
        win.visible and win.title in _SPEEDOMETER_WINDOW_TITLES for win in snap.windows
    )
    fw = snap.front_window()
    visible = [win for win in snap.windows if win.visible]
    # Backend A sometimes labels the Finder backdrop role=desktop/title=Desktop, and sometimes
    # exposes the same active backdrop as the sole visible, untitled non-dialog WindowRecord. Both
    # forms were captured on authentic post-Speedometer Finder screens; the Speedometer-window
    # absence plus three-snapshot dwell keeps the untitled form fail-closed against a transient.
    finder_front = (fw is not None and not fw.is_dialog and (
        fw.role == "desktop" or fw.title == "Desktop" or
        (fw.title == "" and getattr(fw, "active", False) and len(visible) == 1)
    ))
    return finder_front and not speedometer_visible, fw.title if fw is not None else None


def _await_finder_via_ui(runner: Runner, dump_dir: str, timeout: float,
                         stable_samples: int = 3):
    """Definitive 'back at the Finder' check via UI introspection: Speedometer has no window left
    and the front window is a non-dialog (the Desktop / a Finder window). Returns True if reached,
    False if it timed out with Speedometer still present, or None if introspection produced no
    snapshot at all (so the caller can fall back to the front-app settle heuristic). A single
    Desktop sample is insufficient: the idle-hook stream is known to expose transient Finder frames
    while Speedometer remains alive, so require consecutive fresh snapshots."""
    deadline = time.monotonic() + timeout
    first = True
    stable = 0
    front_title = None
    while time.monotonic() < deadline:
        try:
            snap = uidump.snapshot(dump_dir, timeout=min(3.0, max(0.5, deadline - time.monotonic())))
        except TimeoutError:
            if first:
                return None            # no snapshots at all -> let the caller fall back
            time.sleep(0.3); continue
        first = False
        is_finder, front_title = _finder_snapshot(snap)
        stable = stable + 1 if is_finder else 0
        if stable >= stable_samples:
            print(f"  [gate] ui:Finder stable={stable_samples} "
                  f"(Speedometer gone, front={front_title!r})", flush=True)
            return True
        time.sleep(0.3)
    return False


def _quit_to_finder(runner: Runner, vnc: Vnc, timeout: float = 18.0,
                    dump_dir: str | None = None) -> bool:
    """Quit Speedometer and prove a stable Finder before the Power-key lifecycle step.

    UIDUMP is the authoritative path. It confirms a dialog and its enabled default button before
    pressing Return, instead of racing Return against a generic modal edge. It also reissues Cmd-Q
    when Speedometer is still non-modal and requires three consecutive Finder snapshots. The old
    frontApp heuristic remains only as a compatibility fallback when UIDUMP is unavailable.
    """
    since = _nlines(runner)
    if dump_dir is not None:
        vnc.key("super-q")
        deadline = time.monotonic() + timeout
        got_snapshot = False
        stable = 0
        last_dialog = None
        last_action = 0.0
        records_name_entered = False
        next_quit = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            try:
                snap = uidump.snapshot(
                    dump_dir, timeout=min(3.0, max(0.5, deadline - time.monotonic())))
            except TimeoutError:
                time.sleep(0.3)
                continue
            got_snapshot = True
            is_finder, front_title = _finder_snapshot(snap)
            stable = stable + 1 if is_finder else 0
            if stable >= 3:
                print("  [gate] ui:Finder stable=3 "
                      f"(Speedometer gone, front={front_title!r})", flush=True)
                return True

            dlg = snap.front_dialog()
            if dlg is not None:
                item_text = {it.text for it in dlg.items}
                help_text = " ".join(it.text or "" for it in dlg.items
                                     if it.type == "staticText")
                if {"Yes", "No", "Cancel"}.issubset(item_text):
                    # The benchmark has already saved its text report.  This is
                    # Speedometer asking separately whether to save its mutable
                    # Machine Records database; choosing Yes creates the second
                    # Standard File flow users observed.  It is not benchmark
                    # evidence, so choose the verified No control and quit.
                    signature = ("discard-records", tuple(
                        (it.type, it.text) for it in dlg.items))
                    now = time.monotonic()
                    if signature != last_dialog or now - last_action >= 1.0:
                        print("  [ui] quit: declining unrelated Machine Records save", flush=True)
                        uidump.click_item(vnc, snap, dlg, type="button", text="No", settle=1.5)
                        last_dialog, last_action = signature, now
                    time.sleep(0.3)
                    continue
                # Speedometer's records save uses a two-stage Standard File dialog. An empty
                # "Save as" field eventually opens an "Open existing ... or choose New" chooser;
                # accepting its (disabled) Open default was the reproduced quit loop. Give the
                # throwaway run copy a deterministic records name, and explicitly choose New if
                # the chooser is nevertheless reached.
                if "Save as:" in item_text and not records_name_entered:
                    print("  [ui] quit records: naming throwaway file 'e2e-speedometer-records'",
                          flush=True)
                    vnc.type_text("e2e-speedometer-records", delay=0.02)
                    records_name_entered = True
                    time.sleep(0.3)
                    continue
                if "choose New" in help_text and "New" in item_text:
                    signature = ("choose-new", tuple((it.type, it.text) for it in dlg.items))
                    now = time.monotonic()
                    if signature != last_dialog or now - last_action >= 1.0:
                        print("  [ui] quit records: choosing New file", flush=True)
                        uidump.click_item(vnc, snap, dlg, type="button", text="New")
                        last_dialog, last_action = signature, now
                    time.sleep(0.3)
                    continue
                if "Replace" in item_text and "Replace existing" in help_text:
                    signature = ("replace", tuple((it.type, it.text) for it in dlg.items))
                    now = time.monotonic()
                    if signature != last_dialog or now - last_action >= 1.0:
                        print("  [ui] quit records: confirming Replace", flush=True)
                        uidump.click_item(vnc, snap, dlg, type="button", text="Replace")
                        last_dialog, last_action = signature, now
                    time.sleep(0.3)
                    continue
                defaults = [it for it in dlg.items
                            if it.type == "button" and it.is_default and it.enabled
                            and not it.dimmed]
                if not defaults:
                    print(f"  [ui] quit blocked: dialog {dlg.title!r} has no enabled default button",
                          flush=True)
                    time.sleep(0.3)
                    continue
                signature = (dlg.title, tuple((it.type, it.text, it.is_default)
                                               for it in dlg.items))
                now = time.monotonic()
                if signature != last_dialog or now - last_action >= 1.0:
                    print(f"  [ui] quit dialog {dlg.title!r}: accepting default "
                          f"{defaults[0].text!r}", flush=True)
                    vnc.key("enter")
                    last_dialog, last_action = signature, now
                time.sleep(0.3)
                continue

            # Cmd-Q can be dropped while the application changes windows. Reissue it only after a
            # fresh snapshot proves that Speedometer is still visible and no modal owns input.
            speedometer_visible = any(
                win.visible and win.title in _SPEEDOMETER_WINDOW_TITLES for win in snap.windows)
            if speedometer_visible and time.monotonic() >= next_quit:
                vnc.key("super-q")
                next_quit = time.monotonic() + 2.0
            time.sleep(0.3)
        if got_snapshot:
            return False

    # Compatibility fallback for builds without UIDUMP. This stream is noisy, so preserve its
    # existing settle requirement and never use it if authoritative snapshots were available.
    since = drive.quit_app(runner, vnc)
    return _await_front_app(runner, since, want="Finder", avoid="Speedometer",
                            timeout=timeout) is not None


# --- Generic real-world workload scenario (S4-S5) ----------------------------------------
#
# Unlike the Speedometer benchmark (which auto-launches + reads a text report), a workload app is
# launched by Finder type-select and its progress is read from the SCREEN, not the window list: a
# Carbon/fullscreen app doesn't present a standard WindowRecord while it renders,
# so launch/render/quit are gated on the screenshot perceptual hash. See sse2e/workload.py.


def _phash_dist(frame_path, baseline_hash) -> int:
    """Masked-pHash hamming distance from a freshly captured frame to a precomputed baseline hash."""
    return imagecmp.phash_masked(frame_path) - baseline_hash


def _screen_size(dump_dir: str) -> tuple[int, int]:
    try:
        scr = uidump.snapshot(dump_dir, timeout=8.0).raw.get("screen") or {}
        w, h = int(scr.get("width", 0)), int(scr.get("height", 0))
        if w > 0 and h > 0:
            return w, h
    except Exception:
        pass
    return 800, 600



def _await_launch(runner: Runner, vnc: Vnc, spec: WorkloadSpec, baseline_hash, baseline_mb,
                  artifact_dir: Path, since: int) -> tuple[float | None, str | None]:
    """Wait for the app to take the screen. Returns (launch_elapsed, error_text).

    The discriminator is the MENU BAR: classic Mac OS gives it to the frontmost app, so a changed
    menu-bar strip = an app launched, while a Finder error dialog (e.g. CarbonLib 'could not be
    found') leaves the Finder menu bar intact. This is the ONLY reliable signal here: that modal
    alert services no idle hook, so it emits no [APP] modal=1 and introspection of it times out
    (verified 2026-06-06) -- the screenshot is the sole evidence. A 'dialog' verdict must persist a
    couple of polls before it is called a failure (the alert takes a moment to draw)."""
    poll = artifact_dir / f"{spec.name}-launch-poll.png"
    t0 = time.monotonic()
    dialog_polls = 0
    while time.monotonic() - t0 < spec.launch_timeout:
        # Bonus early-confirm for NON-Carbon apps (whose CurApName changes); Carbon/fullscreen apps
        # keep CurApName='Finder', so the menu-bar check below is the real signal for them.
        if spec.app_signal:
            for ln in runner.log_text().splitlines()[since:]:
                fa = observe.front_app(ln)
                if fa is not None and spec.app_signal in fa:
                    return time.monotonic() - t0, None
        try:
            vnc.capture(str(poll))
            mb_dist = imagecmp.region_phash(str(poll)) - baseline_mb
            full_dist = _phash_dist(str(poll), baseline_hash)
        except Exception:
            time.sleep(1.0); continue
        verdict = workload.classify_launch(mb_dist, full_dist, spec.menubar_change, spec.launch_diverge)
        if verdict == "launched":
            print(f"  [gate] launch: app owns the menu bar (menu-bar Δ={mb_dist}) at "
                  f"{time.monotonic() - t0:.1f}s", flush=True)
            return time.monotonic() - t0, None
        if verdict == "dialog":
            dialog_polls += 1
            if dialog_polls >= 2:                       # sustained Finder dialog -> launch failure
                try:
                    vnc.capture(str(artifact_dir / f"{spec.name}-launch-error.png"))
                except Exception:
                    pass
                return None, (f"app did not take the menu bar; a Finder dialog is up "
                              f"(menu-bar Δ={mb_dist}, screen Δ={full_dist}) -- likely a launch "
                              f"failure. See {spec.name}-launch-error.png")
        else:
            dialog_polls = 0
        time.sleep(1.0)
    return None, None


def _await_render_stable(vnc: Vnc, spec: WorkloadSpec, artifact_dir: Path) -> tuple[float, bool]:
    """Poll screenshots until the render settles (pHash stops changing) or `max_render_s`.
    Returns (elapsed_s, stabilized). A render that animates forever returns (max, False) — not a
    failure, just an uncaptured-stable workload."""
    poll = artifact_dir / f"{spec.name}-render-poll.png"
    distances: list[int] = []
    prev = None
    t0 = time.monotonic()
    while time.monotonic() - t0 < spec.max_render_s:
        time.sleep(spec.poll_interval)
        try:
            vnc.capture(str(poll))
            h = imagecmp.phash_masked(str(poll))
        except Exception:
            continue
        if prev is not None:
            distances.append(h - prev)
        prev = h
        if workload.stable_run(distances, spec.stable_threshold, spec.stable_frames):
            print(f"  [gate] render stable: {time.monotonic() - t0:.1f}s "
                  f"(last distances {distances[-spec.stable_frames:]})", flush=True)
            return time.monotonic() - t0, True
    print(f"  [gate] render did not stabilize within {spec.max_render_s:.0f}s "
          f"(distances {distances[-4:]})", flush=True)
    return time.monotonic() - t0, False


def _quit_workload(runner: Runner, vnc: Vnc, spec: WorkloadSpec, baseline_hash,
                   artifact_dir: Path) -> bool:
    """Cmd-Q, answer the save/confirm chain with Return, then confirm the screen converges back to the
    Finder baseline (the fullscreen app vanished). Front-app settle is the fallback."""
    since = drive.quit_app(runner, vnc)
    poll = artifact_dir / f"{spec.name}-quit-poll.png"
    t0 = time.monotonic()
    while time.monotonic() - t0 < spec.quit_timeout:
        try:
            vnc.capture(str(poll))
            if _phash_dist(str(poll), baseline_hash) <= spec.quit_converge:
                print(f"  [gate] quit:Finder (screen back to baseline): "
                      f"{time.monotonic() - t0:.1f}s", flush=True)
                return True
        except Exception:
            pass
        time.sleep(1.0)
    return _await_front_app(runner, since, want="Finder", avoid=spec.app, timeout=4.0) is not None


_APP_TITLE_RE = re.compile(r"\[APP\] frontApp='[^']*' modal=\d+ win=\S+ title='(?P<title>[^']*)'")


def front_window_title(log_text: str) -> str | None:
    """Title of the most recent `[APP] ... title='X'` line, i.e. the front window the
    emulator last reported, or None when the log has no such line yet."""
    last = None
    for m in _APP_TITLE_RE.finditer(log_text):
        last = m.group("title")
    return last


def run_workload(
    *,
    emulator: str,
    prefs: str,
    vncport: int,
    spec: WorkloadSpec,
    boot_timeout: float = 120.0,
    shutdown_timeout: float = 60.0,
    artifact_dir: Path,
) -> WorkloadResult:
    """Boot -> type-select launch `spec.app` from `spec.volume` -> screenshot/pHash-gated launch,
    render-timing, and quit-to-Finder -> clean shutdown. The headline perf signal is `render_s`
    (launch -> pHash-stable); the result frame's pHash is a visual fingerprint."""
    dump_dir = tempfile.mkdtemp(prefix="ss-ui-")
    os.environ["NS_UI_DUMP_DIR"] = dump_dir
    res = WorkloadResult(False, "incomplete", "", workload=spec.name)

    runner = Runner(argv=[emulator, "--config", prefs])
    runner.start()
    vnc = None
    try:
        ev = _await_boot_ready(runner, boot_timeout)
        if ev is None:
            res.reason = "boot timed out (no [BOOT] idle)"; res.log = runner.log_text()
            return res
        _await_ready(runner, READY_TIMEOUT)
        time.sleep(3.0)

        vnc = attach_runner_console(runner, legacy_port=vncport, vnc_factory=Vnc)
        w, h = _screen_size(dump_dir)
        ex, ey = w // 2, h - 30

        # Finder type-select launch: click empty desktop -> type volume -> Cmd-O (open the volume
        # window) -> type app -> Cmd-O (launch).
        since = _nlines(runner)
        print(f"  [workload] launch {spec.app!r} from volume {spec.volume!r}", flush=True)
        # Converge on the volume window before typing the app name (#2189). WHY: the Finder
        # restores open windows from the disk, and when one is key the volume type-select can land
        # inside it -- measured: the Classilla folder opened, the app type-select then matched
        # nothing, and Cmd-O opened `bloaturls.txt` (6/6 failures, both AltiVec arms). Plain terms:
        # check the front window is the volume before typing into it; otherwise close what opened
        # and retry. Not established: that the volume window is KEY for keyboard input, only that
        # the emulator reports it as the front window.
        front = None
        for attempt in range(3):
            vnc.click(ex, ey); time.sleep(1.0)
            vnc.type_text(spec.volume); time.sleep(1.2); vnc.key("super-o"); time.sleep(4.0)
            front = front_window_title(runner.log_text())
            if front is not None and front.startswith(spec.volume):
                break
            print(f"  [workload] volume open landed on {front!r}, not {spec.volume!r}* "
                  f"(attempt {attempt + 1}/3); closing it and retrying", flush=True)
            vnc.key("super-w"); time.sleep(1.5)
        else:
            res.reason = (f"launch failed — the {spec.volume!r} volume window never came to the front "
                          f"(last front window {front!r})")
            try:
                vnc.capture(str(artifact_dir / f"{spec.name}-volume-open-error.png"))
            except Exception:
                pass
            res.log = runner.log_text()
            return res

        # Baseline AFTER the volume window is open: launch-divergence then measures the APP taking the
        # screen, not the volume window we just opened (which also differs from the bare desktop).
        base = artifact_dir / f"{spec.name}-00-baseline.png"
        vnc.capture(str(base))
        baseline_hash = imagecmp.phash_masked(str(base))
        baseline_mb = imagecmp.region_phash(str(base))   # Finder menu-bar strip (the frontmost-app tell)

        vnc.type_text(spec.app); time.sleep(1.2); vnc.key("super-o")

        launch_s, err = _await_launch(runner, vnc, spec, baseline_hash, baseline_mb,
                                      artifact_dir, since)
        if err is not None:
            res.launch_error = err
            res.reason = f"launch failed — on-screen alert: {err}"
            try:
                vnc.capture(str(artifact_dir / f"{spec.name}-launch-error.png"))
            except Exception:
                pass
            res.log = runner.log_text()
            return res
        if launch_s is None:
            res.reason = f"{spec.app!r} did not take the screen within {spec.launch_timeout:.0f}s"
            res.log = runner.log_text()
            return res
        res.launched = True
        res.launch_s = launch_s
        print(f"  [workload] launched in {launch_s:.1f}s", flush=True)

        render_s, stable = _await_render_stable(vnc, spec, artifact_dir)
        res.render_s = render_s
        res.stable = stable

        result_img = artifact_dir / f"{spec.name}-result.png"
        try:
            vnc.capture(str(result_img))
            res.result_image = str(result_img)
            rh = imagecmp.phash_masked(str(result_img))
            res.result_phash = str(rh)
            if spec.golden_image and Path(spec.golden_image).exists():
                _, dist = imagecmp.compare(str(result_img), spec.golden_image,
                                           threshold=spec.regression_threshold)
                res.regression_dist = dist
        except Exception:
            pass

        try:
            _quit_workload(runner, vnc, spec, baseline_hash, artifact_dir)
        except Exception:
            pass
        vnc.close(); vnc = None

        waited = _request_and_await_shutdown(runner, shutdown_timeout)
        code = waited.exit_code
        log = runner.log_text()
        res.log = log
        res.clean_shutdown = drive.clean_shutdown(code, log)

        reg = "" if res.regression_dist is None else f", regression={res.regression_dist}"
        stab = "stable" if res.stable else f"capped at {spec.max_render_s:.0f}s"
        if res.launched and res.clean_shutdown:
            res.ok = True
            res.reason = (f"{spec.name}: launched {launch_s:.1f}s, render {render_s:.1f}s ({stab}){reg}; "
                          f"clean shutdown")
        else:
            res.reason = (f"{spec.name}: launched={res.launched} render={render_s:.1f}s "
                          f"clean_shutdown={res.clean_shutdown} (exit={code})")
        return res
    finally:
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        drive.reactor_shutdown()
        try:
            (artifact_dir / f"{spec.name}-emulator.log").write_text(runner.log_text())
        except Exception:
            pass
        runner.terminate()
