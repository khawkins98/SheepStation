#!/usr/bin/env python3
"""#2087: two more 9.2.2 gate rows on the supported arm (default guest VM policy, #3451).

Lane `sound-panel`: guest sound from a CONTROL PANEL, not the Shut Down alert that
`run_audio_922.py` measures. The harness opens System Folder > Control Panels > Sound on a
private clone of the productivity disk, presses the Main Volume slider thumb (the panel answers a
volume change with a sample sound through the Sound Manager; the alert list rows, Play and the
Alert Volume slider made no sound in discovery, so they are not claimed), and scores like `run_audio_922`: the
emulator's [AUDIO-OUT] receipt and the SDL disk-driver PCM capture must agree. The run does NOT
set NS_QUIET_SHUTDOWN=0, so the Shut Down alert at the end stays host-quiet and every audible
burst is attributable to the click: bursts are counted only between the click and the Quit.

Lane `simpletext`: a cheap, deterministic app lifecycle that is not AppleWorks: launch SimpleText,
type a line, save it, Quit, authentic Shut Down, then read the saved file back from the stopped
clone's HFS+ catalog (the same independent witness the AppleWorks lane uses).

Verdicts: PASS (exit 0), FAIL (1), UNMEASURED/INCONCLUSIVE (4). Fail closed: a missing receipt,
device, stimulus or PCM file is UNMEASURED, never PASS. Both lanes follow the emulator's default
guest VM policy (#3451: guest-controlled on this 256 MiB exact-v02.28 Coherent profile, hybrid
elsewhere), check that its receipts agree (sse2e/vm_policy.py), and record which ran in
result.json `vm` and on the verdict line. They are functional lanes, not timing baselines, so they
do not pin the policy.

Guest Software Update (#3011): the productivity disk's Mac OS 9 has a weekly Software Update
check scheduled (Saturday from 18:07 local, read from its 'scpp' record), and while the check runs
the guest abandons a confirmed Shut Down. Both lanes therefore declare `--guest-su-schedule off`
by default: the private clone's schedule weekday mask is cleared before boot (two bytes; the
source disk is never written; sse2e/guest_software_update.py), and every verdict line says so
with `su_schedule=` and the observed `guest_su=`. `--guest-su-schedule as-installed` boots the
clone unedited; a Shut Down stall then carrying the Software Update signature is
UNMEASURED(guest-software-update-running), never PASS, and a stall without it stays FAIL.

What this does NOT measure: CoreAudio routing or volume (the disk driver stands in), VM-on, any
sound path other than the Sound control panel alert list, or application correctness beyond the
typed-and-saved line. With the default `off` it does not exercise Mac OS 9's scheduled Software
Update at all; that is a separate product question (#3011).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import sys
import tempfile
import time
import uuid
from contextlib import nullcontext, suppress
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageChops

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
import ns_hfs_disk_receipt as hfsplus  # noqa: E402
from sheeplib import assets as sheep_assets  # noqa: E402
from sse2e import (
    drive,
    fast_path,
    file_dialog,
    finder as finder_mod,
    guards,
    journey,
    native_nvram,
    observe,
    ocr,
    scenario,
    session,
    uidump,
    vm_policy,
    waits,
)
from sse2e import guest_software_update as gsu
from sse2e import host_pasteboard
from sse2e.audio_receipt import (
    AUDIO_FORMAT_RE,
    BURST_RE,
    DISK_DRIVER_MARK,
    EXIT_RE,
    parse_kv,
    pcm_nonzero_frames,
)
from sse2e.driver import UiDriver
from sse2e.process_census import CensusUnmeasured
from sse2e.session import (
    LeaseBoundClient,
    LifecycleLeaseError,
    SlotRunner,
    file_sha256,
    wait_for_port,
)
from sse2e.vnc import Vnc

HERE = Path(__file__).resolve().parent
PROFILE = "newworld-e2e-v0228"
# #2851 New Classic census: NS_E2E_CENSUS_PROFILE swaps the product profile for an
# explicitly named profile (e.g. newclassic-*) so the same runner can score New Classic. Unset (the
# default, and every product/gate run) leaves PROFILE byte-identical. It does NOT make the
# runner's product-only witnesses ([VM-STATE] policy, GMAC, cutover) apply to newclassic;
# a failure on those is a contract mismatch, not a guest result.
PROFILE = os.environ.get("NS_E2E_CENSUS_PROFILE") or PROFILE
DISK_ASSET = "disk-apps-922"
VOLUME = "untitled"
SAVE_NAME = "NSSTSmoke"
TEXT_WITNESS = b"NewSheep SimpleText lifecycle line."


# RGB crop hashes from the fixed 640x480 Sound panel profile. They bind the
# visible title, Main Volume label, and the control under the click point.
# A different layout must refuse before using the pinned slider coordinate.
SOUND_PANEL_REGIONS = (
    ((285, 26, 354, 41), "ab6bb1f7574286db9fe557c675af33637e192834bc189f470448a47dff12c520"),
    ((128, 368, 217, 388), "4f4740f2871f1a651feaa32d896771c2c3833a75ac9a3ac3c466304550e48338"),
    ((350, 367, 401, 388), "6972b0366a99e79a8d175772c0ed114ce87742bfb8c8f5b79074223aec608b3d"),
)


def _sound_panel_frame_matches(path: Path) -> bool:
    with Image.open(path) as frame:
        if frame.size != (640, 480):
            return False
        rgb = frame.convert("RGB")
        return all(hashlib.sha256(rgb.crop(rect).tobytes()).hexdigest() == digest
                   for rect, digest in SOUND_PANEL_REGIONS)


def _sound_panel_snapshot_matches(snapshot: uidump.Snapshot, expected_window: str) -> bool | None:
    screen = snapshot.raw.get("screen", {})
    if (screen.get("width"), screen.get("height")) != (640, 480):
        return False
    front = snapshot.front_window()
    if front is None or front.suspect:
        return None
    bounds = front.content_bounds
    pointer = front._d.get("ptr", "")
    return (front.title == "Sound" and front.visible and front.active and not front.collapsed
            and re.fullmatch(r"0x[0-9a-fA-F]+", pointer) is not None
            and int(pointer, 16) == int(expected_window, 16)
            and (bounds.left, bounds.top, bounds.right, bounds.bottom) == (119, 46, 519, 393))


def _sound_env(pcm: Path) -> dict[str, str]:
    return {"SDL_AUDIODRIVER": "disk",
            "SDL_AUDIO_DISK_OUTPUT_FILE": str(pcm), "NS_AUDIO_OUT_RECEIPT": "1"}


def _bursts(log: str, since_line: int = 0, until_line: int | None = None) -> list[dict]:
    out = []
    for i, line in enumerate(log.splitlines()):
        if i < since_line or (until_line is not None and i >= until_line):
            continue
        m = BURST_RE.match(line)
        if m:
            b = {k: (v if k == "sources" else int(v)) for k, v in m.groupdict().items()}
            b["line"] = i + 1
            out.append(b)
    return out


def score_sound_panel(log: str, click_line: int, quit_line: int, pcm_nonzero: int | None) -> dict:
    """Pure scorer (offline-tested). UNMEASURED unless every instrument is present."""
    res: dict = {"verdict": "UNMEASURED", "reasons": []}
    exits = [m for m in (EXIT_RE.match(l) for l in log.splitlines()) if m]
    if not exits:
        res["reasons"].append("no [AUDIO-OUT] when=exit receipt (not armed, old binary, or died)")
        return res
    summary = parse_kv(exits[-1]["body"])
    res["receipt"] = summary
    if summary.get("device_open") != "1":
        res["reasons"].append("audio device never opened (device_open!=1)")
        return res
    if DISK_DRIVER_MARK not in log:
        res["reasons"].append("SDL did not use the disk driver: no PCM oracle")
        return res
    if pcm_nonzero is None:
        res["reasons"].append("PCM capture missing or unreadable")
        return res
    if click_line < 0:
        res["reasons"].append("the alert-sound click was never delivered")
        return res
    before = [b for b in _bursts(log, 0, click_line) if b["audible"]]
    after = [b for b in _bursts(log, click_line, quit_line) if b["audible"]]
    res.update(audible_before_click=len(before), audible_after_click=len(after),
               pcm_nonzero_frames=pcm_nonzero)
    out_nonsilent = int(summary.get("out_nonsilent", "0"))
    if not after:
        res["verdict"] = "FAIL"
        res["reasons"].append("no audible [AUDIO-OUT] burst between the click and Quit")
    elif pcm_nonzero == 0 or pcm_nonzero < out_nonsilent:
        res["verdict"] = "FAIL"
        res["reasons"].append(f"instruments disagree: out_nonsilent={out_nonsilent}, "
                              f"PCM non-zero frames={pcm_nonzero}")
    elif before:
        res["verdict"] = "UNMEASURED"
        res["reasons"].append(f"{len(before)} audible burst(s) before the click: "
                              "the click is not the only possible source")
    else:
        best = max(after, key=lambda b: b["out"])
        res["verdict"] = "PASS"
        res["reasons"].append(f"Sound control panel click produced {best['out']} non-silent frames "
                              f"(peak {best['peak']}, sources {best['sources']}); PCM file "
                              f"{pcm_nonzero} non-zero frames; silent before the click")
    return res


_HEX_PTR_RE = re.compile(r"0x0*[1-9a-fA-F][0-9a-fA-F]*")
_GUEST_CLOCK_TICKS_RE = re.compile(r"\[GUEST-CLOCK\].*?\bticks=(\d+)")
_GUEST_RESET_MARKER = "[CUDA] authentic guest RESET acknowledged"
_TRANSIENT_SOUND_BOUNCE_APPS = frozenset({"Finder", "Control Strip Extension"})
# Bounded tolerance for cooperative Finder / Control Strip Extension [APP] slices
# while the Sound Control Panel remains open (#3399, same class as #3127 / #3388).
# Observed on 9.2.2: 0..10 tick single-event Finder slices immediately after open
# (ticks=2823..2848) and every ~300 ticks while idle; cap both tail length and
# guest-tick span tightly so a genuinely closed panel fails closed promptly.
_SOUND_BOUNCE_MAX_TAIL_EVENTS = 2
_SOUND_BOUNCE_MAX_SPAN_TICKS = 60
_SOUND_FRONT_TIMEOUT_S = 3.0
_SOUND_FRONT_MAX_RETRIES = 20
_SOUND_FRONT_POLL_S = 0.13


def _same_window_ptr(left: str, right: str) -> bool:
    return (_HEX_PTR_RE.fullmatch(left) is not None
            and _HEX_PTR_RE.fullmatch(right) is not None
            and int(left, 16) == int(right, 16))


def _has_incomplete_app_line(log: str) -> bool:
    if not log or log.endswith("\n"):
        return False
    pending = log.rsplit("\n", 1)[-1]
    return "[APP]" in pending and observe.parse_app(pending) is None


def _is_sound_panel(event: observe.AppEvent) -> bool:
    return (event.app == event.title == "Sound" and event.modal
            and _HEX_PTR_RE.fullmatch(event.win) is not None)


def _sound_panel_front(log: str, since: int) -> observe.AppEvent | None:
    if observe.saw_guest_crash(log) or _has_incomplete_app_line(log):
        return None
    for line in reversed(log.splitlines()[since:]):
        event = observe.parse_app(line)
        if event is not None:
            return event if _is_sound_panel(event) else None
    return None


def _transient_sound_panel_bounce(
    log: str, since: int, *, expected_win: str | None = None
) -> bool:
    """Return True only when the log ends in a bounded transient bounce after Sound.

    WHY (technical): on 9.2.2, immediately after the Sound Control Panel opens
    (``ticks=2823``) and every ~300 ticks while idle, Finder (``modal=0``) or
    Control Strip Extension (``modal=0``, ``title=''``) can take a brief
    cooperative ``[APP]`` slice (observed 0..10 ticks in ``#3399``) before
    ``Sound`` (``modal=1``) immediately regains front ownership.  Corroborating
    against the post-``since`` ``[APP]`` stream lets ``_await_sound_panel_front``
    re-poll across that transient slice instead of failing on a single sample,
    while failing closed immediately on any guest crash/reset, modal dialog,
    unrelated app, window-pointer change, >2 consecutive non-Sound ``[APP]``
    events, or bounce span >= 60 guest ticks (1.0 s).

    WHY (plain): do not abort the Sound panel lane just because a log read landed
    during a 2-tick Finder/Control Strip flicker while Sound is still open, and
    never treat a closed Sound panel or a new dialog/crash as transient.

    WHAT THIS DOES NOT ESTABLISH: it never authorizes clicking the slider or
    proves Sound will regain front ownership; callers must still enforce a
    bounded retry budget and wall-clock deadline and require
    ``_sound_panel_front()`` to return an authentic Sound event before acting.
    """
    if observe.saw_guest_crash(log):
        return False
    incomplete_app = _has_incomplete_app_line(log)
    lines = log.splitlines()[since:]
    if incomplete_app and lines:
        lines = lines[:-1]
    if any(_GUEST_RESET_MARKER in line for line in lines):
        return False
    indexed_events = [
        (idx, ev) for idx, line in enumerate(lines)
        if (ev := observe.parse_app(line)) is not None
    ]
    last_sound_pos = next(
        (pos for pos in range(len(indexed_events) - 1, -1, -1)
         if _is_sound_panel(indexed_events[pos][1])),
        None,
    )
    if last_sound_pos is None:
        return False
    _, last_sound = indexed_events[last_sound_pos]
    if expected_win is not None and not _same_window_ptr(last_sound.win, expected_win):
        return False
    tail = indexed_events[last_sound_pos + 1:]
    if not tail:
        # Only retry with an empty tail when _sound_panel_front rejected a mid-flush
        # trailing [APP] line immediately after an authentic Sound event.
        return incomplete_app
    if len(tail) > _SOUND_BOUNCE_MAX_TAIL_EVENTS:
        return False
    prev_ticks = last_sound.ticks
    for _, ev in tail:
        if ev.modal or ev.app not in _TRANSIENT_SOUND_BOUNCE_APPS:
            return False
        if ev.app == "Control Strip Extension" and ev.title != "":
            return False
        if ev.ticks < prev_ticks:
            return False
        prev_ticks = ev.ticks
    first_tail_line, first_tail = tail[0]
    latest_ticks = tail[-1][1].ticks
    for line in lines[first_tail_line + 1:]:
        match = _GUEST_CLOCK_TICKS_RE.search(line)
        if match is not None:
            clock_ticks = int(match.group(1))
            if clock_ticks > latest_ticks:
                latest_ticks = clock_ticks
    return 0 <= latest_ticks - first_tail.ticks < _SOUND_BOUNCE_MAX_SPAN_TICKS


def _await_sound_panel_front(
    runner,
    since: int,
    *,
    expected_win: str | None = None,
    timeout: float = _SOUND_FRONT_TIMEOUT_S,
    max_retries: int = _SOUND_FRONT_MAX_RETRIES,
    poll_interval: float = _SOUND_FRONT_POLL_S,
    monotonic=None,
    sleep=None,
) -> tuple[observe.AppEvent, str]:
    """Confirm Sound Control Panel is currently frontmost, riding out brief Finder/Control Strip bounces.

    WHY (technical): ``_sound_panel_front()`` is a strict point-in-time check on
    one log snapshot and must stay strict so a closed Sound panel is never forged
    as open.  Polling here on a non-harmonic 0.13 s cadence (bounded by both
    ``max_retries`` and wall-clock ``timeout``) tolerates the observed 2..10 tick
    Finder / Control Strip cooperative slices (#3399) while failing closed on
    emulator exit, guest crash, modal dialog, unrelated app, window-pointer drift,
    or any bounce that outlives the retry budget or deadline.

    WHY (plain): wait a moment for Sound to bounce back from a brief background
    tick before deciding it was lost, but give up promptly and fail closed if
    Sound really closed or anything else went wrong.
    """
    clock = time.monotonic if monotonic is None else monotonic
    wait = time.sleep if sleep is None else sleep
    deadline = clock() + timeout
    retries = 0
    while True:
        if drive._runner_exited(runner):
            raise RuntimeError("emulator exited while confirming Sound control panel front-window witness")
        log = runner.log_text()
        if drive._runner_exited(runner):
            raise RuntimeError("emulator exited while confirming Sound control panel front-window witness")
        if observe.saw_guest_crash(log):
            raise RuntimeError("guest crashed while confirming Sound control panel front-window witness")
        front = _sound_panel_front(log, since)
        if front is not None:
            if expected_win is not None and not _same_window_ptr(front.win, expected_win):
                raise RuntimeError("Sound control panel lost its front-window witness")
            return front, log
        if not _transient_sound_panel_bounce(log, since, expected_win=expected_win):
            raise RuntimeError("Sound control panel lost its front-window witness")
        if retries >= max_retries:
            raise RuntimeError("Sound control panel lost its front-window witness")
        remaining = deadline - clock()
        if remaining <= 0:
            raise RuntimeError("Sound control panel lost its front-window witness")
        retries += 1
        wait(min(poll_interval, remaining))


class MissingMedia(RuntimeError):
    """No source to measure; distinct from a clone, launch, or guest failure."""


class GuestSoftwareUpdateStall(RuntimeError):
    """Shut Down stalled with the guest Software Update signature (#3011): UNMEASURED, not FAIL."""


SU_MODES = ("off", "as-installed")


def _apply_su_schedule(mode: str, source: Path, media: Path, result: dict) -> None:
    """The lane's declared Software Update step on its PRIVATE clone (#3011).

    WHY (technical): the source disk schedules a weekly Software Update check whose Engine makes
    the guest abandon Shut Down while it runs; clearing the weekday mask in the clone's 'scpp'
    record stops the Scheduler launching it, so the authentic Shut Down this lane certifies is
    measured on every date. WHY (plain): without it the lane fails every Saturday evening for a
    Mac OS feature. Only mode "off" edits, only the clone, and the receipt is the before/after
    record; "as-installed" must leave the clone byte-identical to the source.
    """
    result["guest_su_schedule"] = mode
    if mode != "off":
        result["su_schedule_edit"] = None
        return
    try:
        # gsu.apply_off: an absent schedule is scored normally and labelled absent(...); any
        # other shape is refused, because an edit we cannot verify must not be presented as
        # applied.
        result["su_schedule_edit"] = gsu.apply_off(media, source=source)
    except gsu.ScheduleError as exc:
        raise MissingMedia(f"cannot apply --guest-su-schedule off: {exc}") from None


def su_tokens(result: dict) -> str:
    """`su_schedule=... guest_su=...` for every verdict line this runner prints."""
    edit = result.get("su_schedule_edit") if result.get("guest_su_schedule") == "off" else None
    if result.get("guest_su_schedule") == "off" and edit is None:
        sched = "su_schedule=off-not-applied"
    else:
        sched = gsu.summary_token(edit)
    seen = result.get("guest_su")
    report = gsu.Report(**{k: v for k, v in seen.items() if k != "signature"}) if seen else None
    return f"{sched} {report.token() if report else 'guest_su=unread'}"


def _ocr(path: Path) -> str:
    """Read custom-control/document text via ``sse2e.ocr``.

    Failure raises ``ocr.OcrUnmeasured``, which ``_report_failure`` scores as
    ``INCONCLUSIVE`` (exit 4), never ``FAIL``.
    """
    return ocr.read(path)


def _write_result(artifacts: Path, result: dict[str, object]) -> None:
    journey.write_result(artifacts, result)


def _record_pass(runner: SlotRunner, result: dict[str, object]) -> None:
    journey.record_pass(runner, result)


def _report_failure(
    runner: SlotRunner | None,
    artifacts: Path,
    result: dict[str, object],
    exc: Exception,
    *,
    label: str,
    log_name: str,
) -> int:
    return journey.report_failure(runner, artifacts, result, exc, label=label, log_name=log_name)


def _refresh_failure(
    runner: SlotRunner,
    artifacts: Path,
    result: dict[str, object],
    *,
    log_name: str,
) -> None:
    journey.refresh_failure(runner, artifacts, result, log_name=log_name)


def _validate_provenance(runner: SlotRunner) -> tuple[Path, dict[str, str], dict[str, str]]:
    return journey.validate_provenance(runner)


def _clone_disk(source: Path, output: Path) -> Path:
    return session.clone_disk(source, output)


def _capture(vnc: Vnc, artifacts: Path, stem: str) -> None:
    error: Exception | None = None
    for _ in range(5):
        try:
            vnc.capture(str(artifacts / f"{stem}.png"))
            return
        except LifecycleLeaseError:
            raise
        except Exception as exc:
            error = exc
            time.sleep(0.5)
    raise RuntimeError(f"could not capture {stem}: {error}")


def _open_selected(vnc: Vnc, name: str, delay: float = 3.0) -> None:
    """Type-to-select + Cmd-O with optional PRIM settle when caller owns convergence."""
    uidump.finder_open(vnc, name)
    if delay > 0:
        # PRIM settle after Cmd-O only when the caller explicitly passes delay > 0
        # (e.g. qualified WP3 _open_app_from_finder or legacy compatibility callers).
        time.sleep(delay)


def _restoration_seen(log: str) -> bool:
    ready = log.rfind("[READY]")
    if ready < 0:
        return False
    return any(
        event is not None and event.app == "Finder" and event.title == "AppleWorks 6"
        for event in map(observe.parse_app, log[ready:].splitlines())
    )


def _await_window_restoration(runner: SlotRunner, timeout: float = 60.0) -> float | None:
    """Wait, without input, for Finder to restore this medium's saved windows."""
    started = time.monotonic()
    try:
        waits.wait_until(
            lambda: _restoration_seen(runner.log_text()),
            step="finder_window_restoration",
            timeout=timeout,
            poll=0.5,
            guards_pipeline=None,
            lease=runner,
            session=runner,
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        return time.monotonic() - started
    except waits.WaitTimeoutError:
        return None


def _await_finder_answers(runner: SlotRunner, timeout: float = 90.0) -> float:
    """Wait until Finder services one UIDUMP request, without sending input."""
    started = time.monotonic()
    try:
        waits.wait_until(
            lambda remaining: uidump.snapshot(runner.dump_dir, timeout=min(5.0, max(0.05, remaining))),
            step="finder_answers_uidump",
            timeout=timeout,
            poll=0.0,
            transient_exceptions=(TimeoutError,),
            guards_pipeline=None,
            lease=runner,
            session=runner,
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        return time.monotonic() - started
    except waits.WaitTimeoutError as exc:
        raise RuntimeError(
            f"Finder did not answer a UI snapshot within {timeout:.0f}s of READY"
        ) from exc


# ---------------------------------------------------------------------------
# Qualified foreground-v1 Finder navigation (WP3 stage-1 protocol)
# ---------------------------------------------------------------------------


def _actionable_finder_window(
    log: str,
    snap: uidump.Snapshot,
    *,
    observing_open: bool = False,
    read: dict | None = None,
) -> int | None:
    if read is not None:
        read.update(
            end_chars=len(log),
            reason=None,
            first_conflicting_app_row=None,
            pending_app_fragment=None,
        )
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (
        not snap.nonce
        or type(ticks) is not int
        or snap.raw.get("modalActive") is not False
        or not uidump.qualified_finder_owner(snap)
        or front is None
        or not front.active
        or not front.visible
        or front.suspect
        or front.is_dialog
    ):
        if read is not None:
            read["reason"] = "snapshot-not-actionable"
        return None
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x0*[1-9a-fA-F][0-9a-fA-F]*", ptr):
        if read is not None:
            read["reason"] = "invalid-window-pointer"
        return None
    window = int(ptr, 16)
    complete, _, pending = log.rpartition("\n")
    if "[APP]" in pending:
        if read is not None:
            read.update(reason="pending-app-row", pending_app_fragment=pending[:512])
        return None
    conflict = None
    for line in reversed(complete.splitlines()):
        event = observe.parse_app(line)
        if event is None:
            continue
        if event.ticks < ticks:
            break
        if (
            observing_open
            and event.app == "Control Strip Extension"
            and not event.modal
            and event.win
            and int(event.win, 16) not in (0, window)
        ):
            continue
        if (
            event.app != "Finder"
            or event.modal
            or event.title != front.title
            or not event.win
            or int(event.win, 16) != window
        ):
            if read is None:
                return None
            conflict = line
    if conflict is not None:
        read.update(reason="app-conflict", first_conflicting_app_row=conflict)
        return None
    return window


def _finder_reply_advanced(snap: uidump.Snapshot, before: uidump.Snapshot) -> bool:
    ticks = snap.raw.get("ticks")
    return snap.nonce != before.nonce and type(ticks) is int and ticks > before.raw["ticks"]


def _app_suffix(log: str, boundary: str) -> list[observe.AppEvent]:
    suffix = log[len(boundary) :]
    if boundary and not boundary.endswith("\n"):
        suffix = suffix.partition("\n")[2]
    return [
        event
        for line in suffix[: suffix.rfind("\n") + 1].splitlines()
        if (event := observe.parse_app(line)) is not None
    ]


def _finder_opened(
    events: list[observe.AppEvent], snap: uidump.Snapshot, title: str
) -> observe.AppEvent | None:
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (
        not snap.nonce
        or type(ticks) is not int
        or front is None
        or snap.raw.get("modalActive") is not False
        or snap.front_window_is_dialog_record is not False
        or front.is_dialog
    ):
        return None
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x0*[1-9a-fA-F][0-9a-fA-F]*", ptr):
        return None
    split = next((index for index, event in enumerate(events) if event.ticks > ticks), len(events))
    if not split:
        return None
    target = events[split - 1]
    window = int(ptr, 16)
    if target.app == "Control Strip Extension":
        if (
            split < 2
            or not target.win
            or int(target.win, 16) != window
            or target.title != front.title
            or target.modal
            or not 0 <= ticks - target.ticks < 30
            or target.ticks - events[split - 2].ticks != 1
        ):
            return None
        extension = target
        target = events[split - 2]
    else:
        extension = None
        if (
            not target.win
            or int(target.win, 16) != window
            or front.title != title
            or not front.active
            or not front.visible
            or front.suspect
        ):
            return None
    if (
        target.app != "Finder"
        or target.modal
        or target.title != title
        or not target.win
        or int(target.win, 16) == 0
        or (extension and int(target.win, 16) == window)
    ):
        return None
    for event in events[split:]:
        if not event.modal and (event.app, event.win, event.title) == (
            target.app,
            target.win,
            target.title,
        ):
            continue
        if extension is None or event.modal or (event.app, event.win, event.title) != (
            extension.app,
            extension.win,
            extension.title,
        ):
            return None
    return target


@dataclass(frozen=True)
class _FinderOpenEvidence:
    before: uidump.Snapshot
    log_at_dispatch: str
    title: str

    def saw_target(self, log: str) -> bool:
        return any(
            event.app == "Finder"
            and event.title == self.title
            and event.ticks >= self.before.raw["ticks"]
            for event in _app_suffix(log, self.log_at_dispatch)
        )

    def matches(self, log: str, window: int, ticks: int) -> bool:
        for front in self.before.windows:
            ptr = front._d.get("ptr")
            if front.title == self.title or (
                isinstance(ptr, str)
                and re.fullmatch(r"0x[0-9a-fA-F]+", ptr)
                and int(ptr, 16) == window
            ):
                return False
        for event in _app_suffix(self.log_at_dispatch, ""):
            if event.app == "Finder" and event.win and int(event.win, 16) == window:
                return False
        before_ticks = self.before.raw["ticks"]
        confirmed = False
        for event in _app_suffix(log, self.log_at_dispatch):
            same_window = bool(event.win) and int(event.win, 16) == window
            if same_window and (event.modal or event.title != self.title):
                return False
            if event.app != "Finder":
                continue
            if event.title == self.title and event.ticks >= before_ticks:
                if not same_window:
                    return False
                if before_ticks < event.ticks <= ticks:
                    confirmed = True
        return confirmed

    def current_target(self, log: str, snap: uidump.Snapshot) -> int | None:
        front = snap.front_window()
        if front is None or front.title != self.title or not _finder_reply_advanced(snap, self.before):
            return None
        window = _actionable_finder_window(log, snap, observing_open=True)
        if window is not None and self.matches(log, window, snap.raw["ticks"]):
            return window
        return None


class _FinderInputRefused(RuntimeError):
    pass


def _dispatch_finder_input(
    runner: SlotRunner,
    vnc: Vnc,
    snap: uidump.Snapshot,
    window: int,
    send,
    *,
    deadline: float,
    retry: _FinderOpenEvidence | None = None,
    close: dict | None = None,
) -> str:
    if isinstance(vnc, LeaseBoundClient):
        if vnc.runner is not runner:
            raise LifecycleLeaseError("Finder input client is bound to a different slot runner")
        vnc = vnc.client

    def dispatch(log: str) -> str:
        read = None
        if close is not None:
            read = close["final_guard"] = {}
        reason = None
        if _actionable_finder_window(log, snap, read=read) != window:
            reason = "final-window-refused"
        elif retry is not None and retry.saw_target(log):
            reason = "retry-target-observed"
        elif time.monotonic() >= deadline:
            reason = "final-deadline-expired"
        if reason is not None:
            if close is not None:
                close["decision"] = reason
            raise _FinderInputRefused(
                f"fresh actionable Finder receipt required for {snap.front_window().title!r}"
            )
        if close is not None:
            close["dispatch"] = "key-call-entered"
        send(vnc)
        if close is not None:
            close["dispatch"] = "key-call-returned"
        return log

    return runner.action_with_log(dispatch)


def _finder_input(
    runner: SlotRunner,
    vnc: Vnc,
    title: str,
    send,
    *,
    window: int | None = None,
    retry: _FinderOpenEvidence | None = None,
) -> tuple[uidump.Snapshot, int, str | None]:
    deadline = time.monotonic() + 5.0
    with uidump.lease_bound_snapshots(runner.verify), uidump.foreground_snapshots():
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                snap = uidump.snapshot(runner.dump_dir, timeout=remaining)
            except (uidump.ForegroundBudgetExpired, CensusUnmeasured):
                time.sleep(0.2)
                continue
            except TimeoutError:
                break
            front = snap.front_window()
            if front is not None and (retry is None or _finder_reply_advanced(snap, retry.before)):
                if retry is not None and front.title == retry.title:
                    current = retry.current_target(runner.log_text(), snap)
                    if current is not None and time.monotonic() < deadline:
                        return snap, current, None
                elif front.title == title:
                    current = _actionable_finder_window("", snap)
                    if current is not None and window in (None, current):
                        try:
                            log = _dispatch_finder_input(
                                runner, vnc, snap, current, send, deadline=deadline, retry=retry
                            )
                        except _FinderInputRefused:
                            pass
                        else:
                            return snap, current, log
            time.sleep(0.2)
    raise RuntimeError(f"fresh actionable Finder receipt required for {title!r}")


def _open_app_from_finder(
    runner: SlotRunner, vnc: Vnc, window: tuple[str, int], name: str, *, delay: float
) -> None:
    title, ptr = window
    _finder_input(runner, vnc, title, lambda client: client.type_text(name, delay=0.06), window=ptr)
    time.sleep(uidump.FINDER_SELECT_SETTLE)
    _finder_input(runner, vnc, title, lambda client: client.key("super-o"), window=ptr)
    if delay > 0:
        time.sleep(delay)


def _settle_qualified_finder_desktop(runner: SlotRunner, vnc: Vnc, artifacts: Path) -> None:
    deadline = time.monotonic() + 60.0
    closed: set[int] = set()
    limit = 320
    samples: list[dict[str, object]] = []
    omitted = 0
    outcome = "interrupted"
    pending_progress = None

    def note_progress(window: int, entry: dict[str, object]) -> None:
        nonlocal pending_progress
        if pending_progress is None:
            return
        before_ptr, before = pending_progress
        observation = {key: entry[key] for key in ("nonce", "ticks", "window")}
        if before["next_actionable_window"] is None:
            before["next_actionable_window"] = observation
        if window != before_ptr or entry["window"]["title"] != before["window"]["title"]:
            before["first_actionable_window_change"] = observation
            pending_progress = None

    try:
        with uidump.lease_bound_snapshots(runner.verify), uidump.foreground_snapshots():
            while (remaining := deadline - time.monotonic()) > 0:
                action_deadline = min(deadline, time.monotonic() + 5.0)
                entry: dict[str, object] = dict(
                    nonce=None,
                    ticks=None,
                    window=None,
                    precheck=None,
                    final_guard=None,
                    decision="snapshot-interrupted",
                    dispatch="not-attempted",
                )
                if len(samples) < limit:
                    samples.append(entry)
                else:
                    omitted += 1
                try:
                    snap = uidump.snapshot(runner.dump_dir, timeout=min(3.0, remaining))
                except (uidump.ForegroundBudgetExpired, CensusUnmeasured) as exc:
                    entry.update(decision="foreground-refused", detail=str(exc))
                    if isinstance(exc, uidump.ForegroundBudgetExpired):
                        entry.update(
                            decision="foreground-budget-expired",
                            nonce=exc.nonce,
                            ticks=exc.receipt.get("ticks"),
                        )
                    time.sleep(0.2)
                    continue
                except TimeoutError as exc:
                    entry.update(decision="snapshot-timeout", detail=str(exc))
                    continue
                front = snap.front_window()
                entry.update(
                    nonce=snap.nonce,
                    ticks=snap.raw.get("ticks"),
                    window=None
                    if front is None
                    else dict(
                        ptr=front._d.get("ptr"),
                        title=front.title,
                        window_class=front.window_class,
                    ),
                    decision="precheck-read-interrupted",
                )
                entry["precheck"] = {}
                window = _actionable_finder_window("", snap, read=entry["precheck"])
                check_log = window is not None and (front.title == "Desktop" or window in closed)
                if check_log:
                    window = _actionable_finder_window(
                        runner.log_text(), snap, read=entry["precheck"]
                    )
                    if window is not None:
                        note_progress(window, entry)
                entry["precheck"]["app_checked"] = check_log
                in_time = window is not None and time.monotonic() < deadline
                if window is None:
                    entry["decision"] = "precheck-refused"
                elif not in_time:
                    entry["decision"] = "precheck-deadline-expired"
                elif front.title == "Desktop":
                    entry["decision"] = outcome = "desktop-observed"
                    return
                elif (
                    front.title not in ("AppleWorks 6", "Applications (Mac OS 9)", "untitled")
                    or front.window_class != "document"
                ):
                    entry["decision"] = "window-outside-close-policy"
                    if pending_progress is not None:
                        checked = _actionable_finder_window(
                            runner.log_text(), snap, read=entry["precheck"]
                        )
                        entry["precheck"]["app_checked"] = True
                        if checked is not None:
                            note_progress(checked, entry)
                elif window in closed:
                    entry["decision"] = "close-already-sent"
                else:
                    entry["decision"] = "guarded-action-interrupted"
                    try:
                        _dispatch_finder_input(
                            runner,
                            vnc,
                            snap,
                            window,
                            lambda client: client.key("super-w"),
                            deadline=action_deadline,
                            close=entry,
                        )
                    except _FinderInputRefused:
                        pass
                    except BaseException as exc:
                        entry["error_type"] = type(exc).__name__
                        raise
                    else:
                        note_progress(window, entry)
                        closed.add(window)
                        entry.update(
                            decision="close-dispatched",
                            next_actionable_window=None,
                            first_actionable_window_change=None,
                        )
                        pending_progress = (window, entry)
                        time.sleep(1.0)
                        continue
                time.sleep(0.2)
        outcome = "settle-timeout"
        raise RuntimeError("qualified Finder did not settle to Desktop within 60s")
    finally:
        try:
            (artifacts / "startup-close.json").write_text(
                json.dumps(
                    dict(
                        schema_version=1,
                        outcome=outcome,
                        samples=samples,
                        omitted_samples=omitted,
                        log_boundary_unit="decoded characters",
                        guest_key_delivery="UNMEASURED",
                    ),
                    indent=2,
                )
                + "\n"
            )
        except OSError as exc:
            print(f"startup Close receipt UNMEASURED: {exc}", file=sys.stderr)


def _capture_snapshot_state(
    vnc: Vnc, dump_dir: Path, artifacts: Path, stem: str
) -> uidump.Snapshot | None:
    try:
        vnc.capture(str(artifacts / f"{stem}.png"))
    except Exception as exc:
        (artifacts / f"{stem}-capture-error.txt").write_text(f"{exc}\n")
    try:
        snap = uidump.snapshot(dump_dir, timeout=10.0)
        (artifacts / f"{stem}.txt").write_text(snap.render() + "\n")
        (artifacts / f"{stem}.json").write_text(
            json.dumps(snap.raw, indent=2, sort_keys=True) + "\n"
        )
        return snap
    except TimeoutError:
        return None


def _open_finder_path(
    runner: SlotRunner,
    vnc: Vnc,
    artifacts: Path,
    components: tuple[str, ...],
    *,
    qualified_navigation: bool = False,
):
    if not qualified_navigation:
        driver = UiDriver(
            session=runner,
            vnc=vnc,
            snapshot_transport=session.FilePollSnapshotTransport(runner.dump_dir),
            dump_dir=runner.dump_dir,
            artifacts_dir=artifacts,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        try:
            finder_mod.open_path(driver, components, timeout=60.0)
        except (finder_mod.FinderError, finder_mod.FinderOpenError) as exc:
            raise RuntimeError(str(exc)) from exc
        return None

    _settle_qualified_finder_desktop(runner, vnc, artifacts)
    opened_window = None
    for component_index, component in enumerate(components):
        opened = False
        parent_title = "Desktop" if component_index == 0 else components[component_index - 1]
        parent_window = opened_window[1] if opened_window is not None else None
        evidence = None
        foreground_open = None
        for attempt in range(3):
            selection_text = component.split(" (", 1)[0]
            current, parent_window, selection_log = _finder_input(
                runner,
                vnc,
                parent_title,
                lambda client: client.type_text(selection_text, delay=0.06),
                window=parent_window,
                retry=evidence,
            )
            if selection_log is None:
                foreground_open = current
                opened_window = (component, parent_window)
                opened = True
                break
            time.sleep(2.0)
            before_open, window, dispatch_log = _finder_input(
                runner,
                vnc,
                parent_title,
                lambda client: client.key("super-o"),
                window=parent_window,
                retry=evidence,
            )
            if dispatch_log is None:
                foreground_open = before_open
                opened_window = (component, window)
                opened = True
                break
            evidence = _FinderOpenEvidence(before_open, dispatch_log, component)
            time.sleep(3.0)
            stem = f"00-finder-path-{component_index}-{attempt}"
            with uidump.lease_bound_snapshots(runner.verify):
                snap = _capture_snapshot_state(vnc, runner.dump_dir, artifacts, stem)
            if snap is not None:
                log = runner.log_text()
                target = _finder_opened(_app_suffix(log, dispatch_log), snap, component)
                if target is not None and evidence.matches(log, int(target.win, 16), target.ticks):
                    opened_window = (target.title, int(target.win, 16))
                    opened = True
                    break
            deadline = time.monotonic() + 10.0
            with uidump.lease_bound_snapshots(runner.verify), uidump.foreground_snapshots():
                while (remaining := deadline - time.monotonic()) > 0:
                    try:
                        snap = uidump.snapshot(runner.dump_dir, timeout=min(2.0, remaining))
                    except (TimeoutError, CensusUnmeasured):
                        snap = None
                    if snap is not None:
                        window = evidence.current_target(runner.log_text(), snap)
                        if window is not None:
                            runner.verify()
                            if time.monotonic() < deadline:
                                foreground_open = snap
                                opened_window = (component, window)
                                opened = True
                                break
                    time.sleep(0.2)
            if opened:
                break
            time.sleep(1.0)
        if not opened:
            raise RuntimeError(f"Finder did not open path component {component!r}")
        if foreground_open is not None:
            (artifacts / f"{stem}-foreground.json").write_text(
                json.dumps(foreground_open.raw, indent=2, sort_keys=True) + "\n"
            )
    return opened_window


def _boot(lane: str, artifacts: Path, result: dict, extra_env: dict[str, str],
          sound: bool = False, native=None, su_mode: str = "off", *,
          profile: str | None = None, owner: dict | None = None,
          functional_slot: bool = False, expected_source: tuple[Path, str] | None = None,
          clipboard: bool = False):
    # Resolver precedence includes the existing lane override first. A missing explicit
    # path must refuse instead of silently booting a different maintainer disk. Existence
    # establishes only a source candidate, not a bootable or application-qualified image.
    resolved = sheep_assets.resolve(DISK_ASSET)
    if not resolved.ok:
        raise MissingMedia(f"missing asset {DISK_ASSET}: {resolved.describe_remedy()}")
    source = resolved.path.resolve()
    work = Path(tempfile.mkdtemp(prefix=f"ns-{lane}-"))
    media = work / "system.dsk"
    if owner is not None:
        owner["work"] = work
    try:
        _clone_disk(source, media)
        result["source_disk"] = str(source)
        result["source_sha256"] = file_sha256(source)
        if expected_source is not None:
            if (source, result["source_sha256"]) != expected_source:
                raise MissingMedia("productivity source disk changed after preflight")
            if not media.is_file() or media.is_symlink() or media.samefile(source):
                raise MissingMedia("private clone did not produce an independent disk file")
        _apply_su_schedule(su_mode, source, media, result)
    except BaseException:
        # main() learns `work` only when this returns; a refused clone or schedule step must
        # not leave a 2 GiB clone behind (#3012 review). Nothing has launched yet.
        shutil.rmtree(work, ignore_errors=True)
        raise
    dump_dir = artifacts / "ui"
    dump_dir.mkdir()
    env = dict(extra_env)
    slot_override = os.environ.get("NS_E2E_SLOT")
    slot = int(slot_override) if slot_override is not None else (None if functional_slot else 3)
    runner = SlotRunner(media, dump_dir, slot, profile=profile or PROFILE, extra_env=env,
                        # #561: other lanes keep host clipboard sharing off (the host pasteboard
                        # is external mutable state); only the #3741 clipboard lane turns it on.
                        emulator_args=("--mousebus", "adb",
                                       "--noclipboard", "false" if clipboard else "true",
                                       *(("--nosound", "false") if sound else ())),
                        slot_exclusive=not functional_slot, native=native,
                        functional_admission=functional_slot)
    if functional_slot:
        result["boot_admission"] = runner.boot_admission
    if owner is not None:
        owner["runner"] = runner
    runner.start()
    return runner, media, work


def _ready(runner: SlotRunner, artifacts: Path, result: dict, *, guarded: bool = False,
           allow_guarded_repair: bool = False) -> Vnc:
    result["launch_provenance"] = dict(zip(("binary", "experiment", "launch"),
                                           map(lambda x: x if isinstance(x, dict) else str(x),
                                               _validate_provenance(runner))))
    port = runner.vnc_port()
    if port <= 0 or not wait_for_port(port):
        raise RuntimeError("emulator did not expose VNC")
    client = Vnc(port=port)
    vnc = runner.guarded_client(client) if guarded else client
    # WHY (technical): Vnc() starts vncdotool's non-daemon Twisted reactor thread, and only
    # Vnc.close() stops it. main()'s finally closes ctx["vnc"], but the lanes store it there
    # only after this function returns, so a failure in the waits below (no settled Finder,
    # Finder not answering) left the reactor running and the process blocked in Py_Finalize
    # after printing FAIL (#2851 PK-14 st-P: 30 min until killed by PID).
    # WHY (plain): a failed run must exit, not hang the queue behind it.
    # This closes only on the failure path; a successful return hands ownership to the caller.
    try:
        repair_client = vnc if not guarded or allow_guarded_repair else None
        if not drive._await_ready(runner, 240.0, vnc=repair_client,
                                  artifacts=artifacts, stats=result):
            raise RuntimeError("emulator did not reach settled Finder")
        waits.restore_settle(
            4.0,
            reason="post-READY Finder spatial RESTORE settle before 00-ready capture (READINESS-WAITS.md §5)",
            guards_pipeline=None,
            session=runner,
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        _capture(vnc, artifacts, "00-ready")
        result["window_restoration_s"] = _await_window_restoration(runner)
        result["finder_answer_s"] = _await_finder_answers(runner)
    except BaseException:
        with suppress(Exception):
            client.close()
        raise
    return client


def _native_check(native: native_nvram.LaunchInputs, log: str, result: dict) -> None:
    """The arm is part of the claim: unproven is UNMEASURED, a bad stopped Store is FAIL."""
    record = {**native.record(), "witness": native_nvram.witness(log, native.mode)}
    result["native_nvram"] = record
    if not record["witness"]["ok"]:
        raise native_nvram.Unavailable(record["witness"]["reason"])
    if native.mode == "on":
        record["store"] = native_nvram.store_witness(native)
        if not record["store"]["ok"]:
            if record["store"]["readable"]:
                raise RuntimeError(record["store"]["reason"])
            raise native_nvram.Unavailable(record["store"]["reason"])


def _shutdown(runner: SlotRunner, vnc: Vnc, artifacts: Path, result: dict, *,
              before_request=None) -> str:
    vnc.close()
    if before_request is not None:
        before_request()
    runner.request_shutdown()
    code = runner.wait(90.0)
    log = runner.log_text()
    result["shutdown_exit_code"] = code
    clean = code == 0 and drive.clean_shutdown(code, log)
    report = gsu.scan(log)
    result["guest_su"] = report.to_dict()
    if not clean:
        # #3011/#3012: the shared predicate decides; it excuses only a timeout (code None from
        # runner.wait) with no crash, a clear $AF0 and the Software Update signature, judged on
        # the log read here, before terminate(). Any exit or error stays this lane's FAIL.
        excuse = gsu.stall_excuse(log, timed_out=code is None, exit_code=code)
        result["guest_su_excuse"] = {"granted": excuse.granted, "reason": excuse.reason}
        if excuse.granted:
            raise GuestSoftwareUpdateStall(gsu.explain(report, excuse))
        raise RuntimeError(f"lifecycle did not shut down cleanly (exit={code})")
    shutil.copy2(runner.boot_log, artifacts / "emulator.log")
    result["clean_shutdown"] = True
    # #3451: either published VM policy is accepted, but its receipts must agree with each
    # other (no decline under guest-controlled, no fallback state under hybrid). Whether this
    # disk asks for VM is not asserted here: the lane scores the app, not the VM start.
    result["vm"] = vm_policy.read(log).to_dict()
    vm_fail = vm_policy.policy_failures(log)
    if vm_fail:
        raise RuntimeError("VM receipts disagree: " + "; ".join(vm_fail))
    if runner.native is not None:
        _native_check(runner.native, log, result)
    return log


def run_sound_panel(artifacts: Path, result: dict, ctx: dict) -> int:
    token = uuid.uuid4().hex
    pcm = artifacts / f"capture-{token}.pcm"
    result["token"] = token
    runner, _, _ = _boot("sound-panel", artifacts, result, _sound_env(pcm), sound=True,
                         native=ctx["native"], su_mode=ctx["su_mode"], owner=ctx,
                         functional_slot=True)
    client = _ready(runner, artifacts, result, guarded=True, allow_guarded_repair=True)
    ctx["vnc"] = client
    vnc = runner.guarded_client(client)
    _open_finder_path(runner, vnc, artifacts, (VOLUME, "System Folder", "Control Panels"))
    _capture(vnc, artifacts, "01-control-panels")
    open_line = scenario._nlines(runner)
    _open_selected(vnc, "Sound", delay=0.0)
    # The rendered panel and its front-app receipt can be present while UIDUMP
    # publishes a suspect window with empty title/bounds. Wait for the actual
    # post-open modal event within the former 4s delay plus 10s snapshot budget.
    open_budget = 14.0
    open_wait = scenario._await_since(runner, open_line, _is_sound_panel, open_budget,
                                     "Sound control panel open")
    if open_wait is None:
        raise RuntimeError("Sound control panel did not open")
    try:
        front, _ = _await_sound_panel_front(runner, open_line)
    except RuntimeError:
        if not drive._runner_exited(runner):
            with suppress(Exception):
                _capture(vnc, artifacts, "02-sound-panel")
        raise
    _capture(vnc, artifacts, "02-sound-panel")
    # Idle first so a sound produced by opening the panel counts before the
    # click. The APP observer can omit a pointer-only change. Capture the
    # current owned framebuffer after this dwell to check the visible control
    # before sending fixed-coordinate input.
    # DUR: pre-click audio idle window so panel-open sounds settle before click_line (READINESS-WAITS.md §3).
    time.sleep(5.0)
    snapshot = None
    snapshot_budget = min(2.0, open_budget - open_wait)
    if snapshot_budget > 0:
        with uidump.lease_bound_snapshots(runner.verify), suppress(TimeoutError):
            snapshot = uidump.snapshot(runner.dump_dir, timeout=snapshot_budget)
    matches = _sound_panel_snapshot_matches(snapshot, front.win) if snapshot else None
    if matches is False:
        raise RuntimeError("current UI snapshot disagrees with the opened Sound panel layout")
    if matches:
        result["sound_stimulus_proof"] = {"method": "uidump", "nonce": snapshot.nonce}
    else:
        _capture(vnc, artifacts, "02b-sound-before-click")
        frame = artifacts / "02b-sound-before-click.png"
        if not _sound_panel_frame_matches(frame):
            raise RuntimeError("current framebuffer does not match the calibrated Sound slider")
        result["sound_stimulus_proof"] = {"method": "frame", "file": frame.name}
    _, log = _await_sound_panel_front(runner, open_line, expected_win=front.win)
    result["sound_open_witness"] = {"win": front.win, "ticks": front.ticks}
    click_line = len(log.splitlines())
    # Fixed 640x480 profile (frame 02-sound-panel.png): press and release the Main Volume slider
    # thumb without moving it. The panel answers a volume change with a sample sound through
    # the Sound Manager, so this is a guest-initiated sound from a control panel with no state
    # change. Measured 2026-10-24: clicking alert-list rows, Play, and the Alert Volume slider
    # produced NO [AUDIO-OUT] burst in 6 discovery boots (selection highlight never drew), so
    # this lane claims only the Main Volume feedback sound, not the alert list.
    vnc.held_click(376, 377, settle=3.0, hold=0.5)
    # DUR: audio playback window for the Sound Manager sample burst before Cmd-W (READINESS-WAITS.md §3).
    time.sleep(4.0)
    _capture(vnc, artifacts, "03-main-volume-clicked")
    vnc.key("super-w")
    # PACE: allow Sound panel Cmd-W close before Shut Down (READINESS-WAITS.md §3).
    time.sleep(2.0)
    quit_line = scenario._nlines(runner)
    log = _shutdown(runner, vnc, artifacts, result)
    ctx["vnc"] = None
    fmt = next((AUDIO_FORMAT_RE.match(l) for l in log.splitlines() if AUDIO_FORMAT_RE.match(l)), None)
    count = None
    if pcm.is_file() and fmt:
        with suppress(ValueError):
            count = pcm_nonzero_frames(pcm, int(fmt["channels"]), int(fmt["bits"]))
    result["format"] = fmt.groupdict() if fmt else None
    scored = score_sound_panel(log, click_line, quit_line, count)
    result.update(scored)
    result["click_line"], result["quit_line"] = click_line, quit_line
    result["bootLogReceipts"] = fast_path.receipts(
        log, runner="apps-922 (sound-panel)", best_effort_warning=True)
    _write_result(artifacts, result)
    print(f"SOUND-PANEL-922-VERDICT: {scored['verdict']} " + "; ".join(scored["reasons"])
          + f" vm={result.get('vm', {}).get('label', 'vm-unmeasured')} {su_tokens(result)}")
    if scored["verdict"] == "PASS":
        _record_pass(runner, result)
        return 0
    result.setdefault("verdict", scored["verdict"])
    return 1 if scored["verdict"] == "FAIL" else 4


def _find_saved(image: Path, name: str) -> tuple[str, bytes, list[str]]:
    """Read the one file called `name` from the stopped clone's HFS+ catalog (never mounted)."""
    reader = hfsplus.Reader(image)
    try:
        _p, volume, _r = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))
        same = [i for i in volume.catalog_inventory() if i["type"] == "file" and i["name"] == name]
        # A save also leaves recent-item aliases of the same name; the real file is the one
        # with a data fork (aliases carry their data in the resource fork).
        real = [i for i in same if i["dataFork"]["size"] > 0]
        if len(real) != 1:
            raise RuntimeError(f"expected exactly one data-bearing file {name!r}, "
                               f"found {len(real)} of {[i['path'] for i in same]}")
        fork = real[0]["dataFork"]
        if fork["extentCoverage"] != "full":
            raise RuntimeError("saved file needs extents-overflow records: UNMEASURED")
        data = volume.read_fork(
            hfsplus.Fork(fork["size"], fork["totalBlocks"],
                         [hfsplus.Extent(a, c) for a, c in fork["extents"]]), "saved data fork")
        return real[0]["path"], data, sorted(i["path"] for i in same)
    finally:
        reader.close()


_SIMPLETEXT_TYPED_BOX = (20, 45, 500, 200)
_CARET_DIFF_MAX_WIDTH = 4
_CARET_DIFF_MIN_HEIGHT = 4
_CARET_DIFF_MAX_HEIGHT = 24


def _is_caret_blink_diff(before: Image.Image, after: Image.Image) -> bool:
    """True when two crops differ only within one narrow insertion-caret-sized box."""
    bbox = ImageChops.difference(before, after).getbbox()
    if bbox is None:
        return False
    left, top, right, bottom = bbox
    return (
        (right - left) <= _CARET_DIFF_MAX_WIDTH
        and _CARET_DIFF_MIN_HEIGHT <= (bottom - top) <= _CARET_DIFF_MAX_HEIGHT
    )


def _wait_simpletext_typed_settle(
    driver: UiDriver,
    box: tuple[int, int, int, int] = _SIMPLETEXT_TYPED_BOX,
    *,
    poll: float = 0.25,
    timeout: float = 5.0,
) -> None:
    """Wait for typed text in ``box`` to stop changing, tolerating a 2-phase blinking caret."""
    history: list[tuple[bytes, Image.Image]] = []
    attempts = 0
    with tempfile.TemporaryDirectory(prefix="sse2e-simpletext-settle-") as tmp_dir:
        tmp_root = Path(tmp_dir)

        def _settled() -> bool:
            nonlocal attempts
            attempts += 1
            frame_path = tmp_root / f"frame-{attempts:04d}.png"
            try:
                driver.capture_screen(frame_path)
            except TimeoutError:
                history.clear()
                raise
            with Image.open(frame_path) as opened:
                crop = opened.convert("RGB").crop(box)
            raw = crop.tobytes()
            if history and raw == history[-1][0]:
                return True
            if (
                len(history) >= 2
                and raw == history[-2][0]
                and _is_caret_blink_diff(history[-1][1], crop)
            ):
                return True
            history.append((raw, crop))
            if len(history) > 2:
                del history[:-2]
            return False

        waits.wait_until(
            _settled,
            step="simpletext_typed_settle",
            timeout=timeout,
            poll=poll,
            transient_exceptions=(TimeoutError,),
            guards_pipeline=None,
            session=driver.session,
            vnc=driver.vnc,
            log_fn=driver._log_fn,
            artifacts_dir=driver.artifacts_dir,
            capture_bundle_on_failure=True,
            clock=driver._clock,
            sleep=driver._sleep,
        )


def _launch_simpletext(runner, vnc, artifacts: Path, *, phase=None,
                       qualified: bool | None = None) -> UiDriver:
    """Open SimpleText from the Finder to an empty Untitled window; returns the UI driver.

    ``qualified=None`` follows the boot's NS_UI_FOREGROUND_SNAPSHOT gate (the WP3
    lifecycle arms it for qualified navigation). The clipboard lane arms the gate only
    for its Quit check and passes ``qualified=False`` to keep this launch path unchanged.
    """
    path = (VOLUME, "Applications (Mac OS 9)")
    # The WP3 lifecycle explicitly arms the guest foreground provider. Keep
    # ordinary SimpleText and the other shared Finder callers on their own protocol.
    if qualified is None:
        qualified = runner.extra_env.get("NS_UI_FOREGROUND_SNAPSHOT") == "1"
    driver = UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=session.FilePollSnapshotTransport(runner.dump_dir),
        dump_dir=runner.dump_dir,
        artifacts_dir=artifacts,
        clock=time.monotonic,
        sleep=time.sleep,
    )
    folder = _open_finder_path(runner, vnc, artifacts, path, qualified_navigation=qualified)
    if phase is not None:
        phase("app-begin")
    if qualified:
        since = scenario._nlines(runner)
        _open_app_from_finder(runner, vnc, folder, "SimpleText", delay=1.0)
        if scenario._await_since(
            runner, since, lambda e: "simpletext" in e.app.casefold(), 60.0, "SimpleText launch"
        ) is None:
            with suppress(Exception):
                _capture(vnc, artifacts, "99-launch-failed")
            raise RuntimeError("SimpleText did not launch")
        # WP3 foreground-v1 settle before phase("app-active") without extra UIDUMP polls.
        time.sleep(4.0)
    else:
        launch_cursor = len(runner.log_text().splitlines())
        try:
            finder_mod.open_app(
                driver,
                "SimpleText",
                parent_title=path[-1],
                timeout=60.0,
            )
            waits.wait_for_app_event(
                runner.log_text,
                lambda e: "simpletext" in e.app.casefold(),
                cursor=launch_cursor,
                step="simpletext_app_event",
                timeout=30.0,
                guards_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
                ),
                session=runner,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=True,
                clock=time.monotonic,
                sleep=time.sleep,
            )
            driver.wait_for(
                lambda s: not s.modal_active
                and (fw := finder_mod.effective_front_window(s)) is not None
                and not fw.is_dialog
                and not finder_mod.is_finder_owner(s)
                and re.fullmatch(r"Untitled(?: \d+)?", fw.title or "", re.I) is not None,
                step="simpletext_untitled_window",
                timeout=15.0,
            )
        except (finder_mod.FinderOpenError, waits.WaitTimeoutError, guards.GuardTrippedError) as exc:
            with suppress(Exception):
                _capture(vnc, artifacts, "99-launch-failed")
            raise RuntimeError("SimpleText did not launch") from exc
    _capture(vnc, artifacts, "01-simpletext")
    if phase is not None:
        phase("app-active")
    return driver


def _simpletext_activity(runner, vnc, artifacts: Path, *, phase=None,
                         qualified_launch: bool | None = None,
                         qualified_quit: bool = False) -> None:
    driver = _launch_simpletext(runner, vnc, artifacts, phase=phase, qualified=qualified_launch)
    # One short line: under ~30 characters cannot overflow the 64-edge ADB key ring (#2058),
    # and the paced delay keeps the longer line below that bound anyway.
    vnc.type_text(TEXT_WITNESS.decode(), delay=0.08)
    _wait_simpletext_typed_settle(driver)
    _capture(vnc, artifacts, "02-typed")
    _require_ocr_text(artifacts / "02-typed.png", "simpletext", "lifecycle")
    _simpletext_save_and_quit(runner, vnc, artifacts, driver, phase=phase,
                              qualified_quit=qualified_quit)


def _simpletext_save_and_quit(runner, vnc, artifacts: Path, driver: UiDriver, *,
                              phase=None, qualified_quit: bool = False) -> None:
    """Save the front SimpleText document as SAVE_NAME, then Quit back to the Finder.

    ``qualified_quit=True`` reads the Quit check through foreground-v1 snapshots and
    requires the boot to have armed NS_UI_FOREGROUND_SNAPSHOT=1 (see the Quit block).
    """
    if qualified_quit and runner.extra_env.get("NS_UI_FOREGROUND_SNAPSHOT") != "1":
        raise ValueError("qualified_quit needs the guest gate NS_UI_FOREGROUND_SNAPSHOT=1 at boot")
    non_modal_guards = guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
    )
    vnc.key("super-s")
    save_snap = file_dialog.wait_for_dialog(
        driver,
        mode="save",
        timeout=15.0,
    )
    _capture(vnc, artifacts, "03-save-dialog")
    if phase is not None:
        phase("save-dialog")
    dlg = file_dialog.is_file_dialog(save_snap, mode="save")
    if dlg is None:
        raise RuntimeError("SimpleText Save dialog disappeared before naming")
    edit = file_dialog.find_edit_field(dlg)
    is_terecord = False
    if edit is not None:
        live = getattr(edit, "live", None)
        is_terecord = live is not None and getattr(live, "source", None) == "TERecord"
        if edit.text:
            vnc.key("super-a")
    vnc.type_text(SAVE_NAME, delay=0.08)
    if is_terecord:
        before_nonce = getattr(save_snap, "nonce", "")
        save_snap = waits.wait_for_snapshot(
            driver._snapshot_for_wait,
            lambda s: (
                (d := file_dialog.is_file_dialog(s, mode="save")) is not None
                and (not before_nonce or getattr(s, "nonce", "") != before_nonce)
                and (ef := file_dialog.find_edit_field(d)) is not None
                and ef.text.strip() == SAVE_NAME
            ),
            step="simpletext_save_name_readback",
            timeout=10.0,
            guards_pipeline=non_modal_guards,
            session=runner,
            artifacts_dir=artifacts,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        dlg = file_dialog.is_file_dialog(save_snap, mode="save") or dlg
    else:
        # PACE: allow ADB name typing into StandardFile edit field when TERecord is unavailable.
        time.sleep(0.4)
    _capture(vnc, artifacts, "03b-save-named")
    save_btn = file_dialog.find_button(dlg, "Save", require_actionable=True)
    if save_btn is not None:
        uidump.sync_guest_geometry(vnc, save_snap)
        # NewWorld --mousebus adb moves via relative reports (~740 px/s); wait
        # for cursor convergence (>=3.0s) instead of clicking mid-flight at 0.2s.
        if hasattr(vnc, "click_when_converged"):
            vnc.click_when_converged(*save_btn.rect.center)
        else:
            vnc.click(*save_btn.rect.center, settle=3.0)
    else:
        vnc.key("return")
    file_dialog.wait_dialog_dismissed(
        driver,
        dlg,
        successor=lambda s: any(w.title == SAVE_NAME and w.visible for w in s.windows),
        timeout=20.0,
    )
    _capture(vnc, artifacts, "04-saved")
    if phase is not None:
        phase("app-saved")

    quit_since = len(runner.log_text().splitlines())
    # Why qualified_quit exists (ns3748f, PR #3748): a plain Backend A snapshot is served
    # from the guest idle hook of whichever process is *current*, and reads that process's
    # switched low memory (CurApName, WindowList, MenuList). At an idle Finder the Control
    # Strip Extension (and Folder Actions) wake about every 30 ticks, and the guest idles in
    # the last process that ran. The phase between those wakes and the Finder's is set per
    # boot: in failing runs the guest idled in the Control Strip Extension for 12-25 of every
    # 30 ticks, so most samples came back as frontApp='Control Strip Extension', an empty
    # menu bar and its untitled window, which reset the 3-frame streak below until the
    # timeout, while the screen showed the Finder frontmost. A foreground-v1 request
    # makes the guest wait (within its 2.5 s budget) for an idle where GetCurrentProcess ==
    # GetFrontProcess, so every sample is the real front process. The 3-frame streak, the
    # Save-prompt policy and the timeout stay as they are. Bound: this changes only which
    # process context a sample is read from, not what counts as a settled Finder.
    quit_scope = uidump.foreground_snapshots() if qualified_quit else nullcontext()
    try:
        # Pass app_name=None because Finder keeps "untitled" / "Applications (Mac OS 9)" open.
        with quit_scope:
            finder_mod.quit_to_finder(
                driver,
                session=runner,
                vnc=vnc,
                app_name=None,
                avoid_titles=(SAVE_NAME,),
                save_policy="fail",
                settle_frames=3,
                timeout=30.0,
                reissue_after=5.0,
                max_reissues=2,
                qualified=qualified_quit,
            )
        quit_lines = runner.log_text().splitlines()[quit_since:]
        tail_events = [
            ev
            for ln in quit_lines
            if (ev := observe.parse_app(ln)) is not None
        ]
        if tail_events and "simpletext" in tail_events[-1].app.casefold():
            waits.wait_for_app_event(
                runner.log_text,
                lambda ev: ev.app == "Finder" and not ev.modal,
                cursor=quit_since + len(quit_lines),
                step="simpletext_quit_app_event",
                timeout=10.0,
                guards_pipeline=non_modal_guards,
                session=runner,
                artifacts_dir=artifacts,
                clock=time.monotonic,
                sleep=time.sleep,
            )
    except (finder_mod.FinderQuitError, guards.GuardTrippedError, waits.WaitTimeoutError) as exc:
        with suppress(Exception):
            _capture(vnc, artifacts, "99-quit-refused")
        raise RuntimeError("SimpleText Quit did not return to Finder (a save-changes alert?)") from exc
    _capture(vnc, artifacts, "05-finder-after-quit")
    if phase is not None:
        phase("app-end")


def _simpletext_readback(media: Path, result: dict) -> None:
    path, data, same = _find_saved(media, SAVE_NAME)
    result["saved_document"] = {"path": path, "same_name_paths": same, "data_bytes": len(data),
                                "text_witness_count": data.count(TEXT_WITNESS)}
    if TEXT_WITNESS not in data:
        raise RuntimeError(f"saved file {path} ({len(data)} bytes) lacks the typed line")


def run_simpletext(artifacts: Path, result: dict, ctx: dict) -> int:
    # Arm foreground-v1 at boot for _simpletext_save_and_quit (#3753); launch/typing
    # stay unqualified (qualified_launch=False, matching run_clipboard #3748).
    # run_wp3_stage1.py calls _simpletext_activity() without qualified_quit=True and
    # keeps its measurement Quit scope untouched by design.
    runner, media, _ = _boot("simpletext", artifacts, result,
                             {"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                             native=ctx["native"], su_mode=ctx["su_mode"],
                             owner=ctx, functional_slot=True)
    client = _ready(runner, artifacts, result, guarded=True, allow_guarded_repair=True)
    ctx["vnc"] = client
    vnc = runner.guarded_client(client)
    _simpletext_activity(runner, vnc, artifacts, qualified_launch=False, qualified_quit=True)
    log = _shutdown(runner, vnc, artifacts, result)
    ctx["vnc"] = None
    _simpletext_readback(media, result)
    path = result["saved_document"]["path"]
    size = result["saved_document"]["data_bytes"]
    result["verified"] = True
    _record_pass(runner, result)
    result["bootLogReceipts"] = fast_path.receipts(
        log, runner="apps-922 (simpletext)", best_effort_warning=True)
    _write_result(artifacts, result)
    print(f"SIMPLETEXT-922-VERDICT: PASS launched, typed, saved {path} ({size} bytes, "
          f"typed line found), quit to Finder, authentic Shut Down clean "
          f"vm={result.get('vm', {}).get('label', 'vm-unmeasured')} "
          f"{su_tokens(result)}")
    return 0


# #3741: the emulator prints one bounded receipt per completed host -> guest import.
CLIP_IMPORT_RE = re.compile(
    r"\[CLIPBOARD\] host import #(?P<n>\d+) change_count=(?P<cc>-?\d+) "
    r"text=(?P<text>\d+) styl=(?P<styl>\d+) utxt=(?P<utxt>\d+) pict=(?P<pict>\d+) "
    r"other=(?P<other>\d+)")
CLIP_IMPORT_TIMEOUT_S = 30.0


def _clip_imports(log: str) -> list[dict[str, int]]:
    return [{k: int(v) for k, v in m.groupdict().items()} for m in CLIP_IMPORT_RE.finditer(log)]


def run_clipboard(artifacts: Path, result: dict, ctx: dict) -> int:
    """#3741: host <-> guest clipboard with sharing ON, on a private named pasteboard.

    On Mac OS 9.2.2 with guest VM on, importing the host clipboard once froze the guest
    inside GetScrap: the bridge ran guest calls nested inside the GetScrap EmulOp, where
    DEC and external interrupts stay deferred. Two triggers were measured: a styled copy
    (a nested Font Manager call; fixed in #3746) and a long plain-text copy (a nested
    PutScrap of 57,674 bytes of 'utxt'; fixed by replaying the import from the GetScrap
    ROM stub; the long-text hang also happened with guest VM off). This lane pastes, in
    one SimpleText session and in order, each step of `ctx["clipboard_steps"]` (default CLIP_DEFAULT_STEPS; a step may repeat):
      long   28,837+ characters of lane-generated plain text (trigger 2);
      styled a token as RTF plus plain text (trigger 1);
      image  a 64x48 lane-generated PNG (imported as 'PICT');
      short  a short ASCII token, which is then copied back guest -> host and saved.
    In-band witnesses per step: the emulator's `[CLIPBOARD] host import` receipt for the
    step's change count with that step's flavour sizes, and the host change count not
    bumped by the import (the replay's own PutScrap is not exported back). For `short`:
    a guest Copy that puts the token on the host pasteboard, a following Paste that does
    NOT re-import it (no echo loop), and the token in the saved file read back from the
    stopped clone. Load5 is recorded at the start and end.

    Pasteboard isolation: the lane never touches the host's general pasteboard. It boots the
    emulator with NS_CLIPBOARD_PASTEBOARD_NAME naming a fresh private pasteboard, requires the
    emulator's `pasteboard=named:<name>` witness, writes only lane-generated data there, and
    releases it when the lane ends (pass or fail). Only change counts, types, sizes and a
    token-found boolean are recorded, never contents. Not measured: non-Roman scripts,
    which flavour an app reads (SimpleText reads TEXT/styl), large images.
    """
    pb_name = host_pasteboard.private_name("clip")
    result["host_pasteboard_name"] = pb_name
    try:
        return _run_clipboard_on(pb_name, artifacts, result, ctx)
    finally:
        # The private pasteboard holds only lane data; release it on every exit path.
        with suppress(Exception):
            host_pasteboard.release(pb_name)


CLIP_STEPS = ("long", "styled", "image", "short")
# Two long imports: one long import into a freshly booted guest returned even on the
# nested (pre-fix) path (ns3741s repro-base-long-1c, 1 of 1); #3746's two hangs both
# came on a long import after an earlier large scrap, so the default repeats it.
CLIP_DEFAULT_STEPS = ("long", "short", "long", "styled", "image", "short")
# 28,837 characters is the measured #3741 trigger-2 copy; the lane uses a little more.
# SimpleText documents hold at most 32,767 characters, so the step clears the window
# before the next paste.
CLIP_LONG_CHARS = 29000
CLIP_ECHO_WINDOW_S = 4.0
CLIP_REPLAY_RE = re.compile(r"staged=(?P<staged>\d+) put=(?P<put>\d+) put_err=(?P<put_err>\d+) "
                            r"skipped=(?P<skipped>\d+) echo_swallowed=(?P<echo>\d+)"
                            r"(?: depth=(?P<depth>[a-z0-9-]+))?")


def _clip_long_text(token: str) -> str:
    words = ("sheep", "station", "clipboard", "replay", "depth", "stub", "paste", "classic")
    body, i = [token], 0
    while sum(len(w) + 1 for w in body) < CLIP_LONG_CHARS:
        body.append(words[i % len(words)] + str(i % 97))
        i += 1
    return " ".join(body)[:CLIP_LONG_CHARS]


def _clip_wait_receipt(runner, vnc, artifacts: Path, result: dict, written, step: str) -> dict:
    deadline = time.monotonic() + CLIP_IMPORT_TIMEOUT_S
    receipt = None
    while receipt is None and time.monotonic() < deadline:
        time.sleep(0.5)
        receipt = next((r for r in _clip_imports(runner.log_text())
                        if r["cc"] >= written.change_count), None)
    if receipt is None:
        # The arm is part of the claim even without a Shut Down (where `vm` is normally read).
        result["vm"] = vm_policy.read(runner.log_text()).to_dict()
        log = runner.log_text()
        stalled = "[CUDA-STALL]" in log
        nested = "[NESTED-STUCK]" in log
        result["clipboard_failed_step"] = step
        with suppress(Exception):
            _capture(vnc, artifacts, f"99-{step}-no-import")
        raise RuntimeError(
            f"step {step}: no [CLIPBOARD] host import receipt for change_count={written.change_count} "
            f"within {CLIP_IMPORT_TIMEOUT_S:.0f} s (cuda_stall={int(stalled)} nested_stuck={int(nested)}); "
            f"the #3741 hang signature")
    line = next((m for m in CLIP_IMPORT_RE.finditer(runner.log_text())
                 if int(m.group("cc")) == receipt["cc"]), None)
    tail = CLIP_REPLAY_RE.search(runner.log_text(), line.end()) if line else None
    if tail is not None and tail.start() - line.end() < 4:
        fields = tail.groupdict()
        depth = fields.pop("depth")
        receipt.update({k: int(v) for k, v in fields.items()})
        if depth is not None:
            receipt["depth"] = depth
    return receipt


def _clip_check_replay(step: str, receipt: dict, *, require_stub: bool) -> None:
    """Refuse a receipt whose staged replay did not put every staged flavour."""
    # The default (fix) arm must prove the staged replay ran: a build without the
    # GetScrap stub prints the old receipt (no depth=stub, no put=) and would
    # otherwise pass. --clipboard-base-arm drops only this requirement, for
    # before/after runs on a base build; every other witness still applies.
    if require_stub and (receipt.get("depth") != "stub" or "put" not in receipt):
        raise RuntimeError(f"step {step}: import receipt lacks the staged replay "
                           f"(depth=stub, put=) ({receipt}); the fix did not run")
    if "put" in receipt and (receipt["put"] != receipt["staged"] or receipt["skipped"]):
        raise RuntimeError(f"step {step}: replay put {receipt['put']} of {receipt['staged']} "
                           f"staged flavours ({receipt})")


def _clip_clear_window(vnc) -> None:
    vnc.key("super-a")
    time.sleep(0.3)
    vnc.key("bsp")
    time.sleep(0.5)


def _run_clipboard_on(pb_name: str, artifacts: Path, result: dict, ctx: dict) -> int:
    steps = tuple(ctx.get("clipboard_steps") or CLIP_DEFAULT_STEPS)
    result["clipboard_steps"] = list(steps)
    require_stub = ctx.get("clipboard_require_stub", True)
    result["clipboard_require_stub"] = require_stub
    result["load_avg_start"] = list(os.getloadavg())
    before = host_pasteboard.state(pb_name)   # Unavailable off macOS -> UNMEASURED
    result["host_pasteboard_before"] = before.to_dict()
    # NS_NESTED_STUCK_MS is observation only (#2067): it prints [NESTED-STUCK] when a nested
    # execute stalls past 4 s, the in-band witness for the #3741 hang. It never intervenes.
    # NS_UI_FOREGROUND_SNAPSHOT=1 arms the guest's foreground-v1 reply. Only the final Quit
    # check asks for it (see _simpletext_save_and_quit); launch and paste steps keep plain
    # snapshots, so no Process Manager query runs while an import is in flight.
    env = {"NS_CLIPBOARD_PASTEBOARD_NAME": pb_name, "NS_NESTED_STUCK_MS": "4000",
           "NS_UI_FOREGROUND_SNAPSHOT": "1"}
    if ctx.get("clipboard_vm_off"):
        env["NS_M18_GUEST_VM_OFF"] = "1"
    runner, media, _ = _boot("clipboard", artifacts, result, env, native=ctx["native"],
                             su_mode=ctx["su_mode"], owner=ctx, functional_slot=True,
                             clipboard=True)
    client = _ready(runner, artifacts, result, guarded=True, allow_guarded_repair=True)
    ctx["vnc"] = client
    vnc = runner.guarded_client(client)
    # Refuse unless the emulator is on this lane's private pasteboard: a run that fell back
    # to the general pasteboard would neither isolate the user's clipboard nor see the token.
    if f"[CLIPBOARD] host sharing enabled pasteboard=named:{pb_name}" not in runner.log_text():
        raise RuntimeError("emulator did not report host clipboard sharing on this lane's "
                           "private pasteboard (NS_CLIPBOARD_PASTEBOARD_NAME)")
    driver = _launch_simpletext(runner, vnc, artifacts, qualified=False)

    token = "NSClip" + uuid.uuid4().hex[:12].upper()
    result["token_length"] = len(token)
    imports: dict[str, dict] = {}
    result["clipboard_imports"] = imports
    for index, step in enumerate(steps):
        if step == "long":
            written = host_pasteboard.write_plain(pb_name, _clip_long_text(token))
        elif step == "styled":
            written = host_pasteboard.write_styled_token(pb_name, token)
        elif step == "image":
            written = host_pasteboard.write_image(pb_name)
        elif step == "short":
            written = host_pasteboard.write_plain(pb_name, token)
        else:
            raise ValueError(f"unknown clipboard step {step!r}")
        vnc.key("super-v")
        receipt = _clip_wait_receipt(runner, vnc, artifacts, result, written, step)
        after = host_pasteboard.state(pb_name)
        receipt["host_change_count_after"] = after.change_count
        receipt["written"] = written.to_dict()
        imports[f"{index}:{step}"] = receipt
        if after.change_count != written.change_count:
            raise RuntimeError(f"step {step}: importing bumped the host change count "
                               f"{written.change_count} -> {after.change_count} (echo)")
        want = {"long": ("text", CLIP_LONG_CHARS), "styled": ("styl", 1),
                "image": ("pict", 1), "short": ("text", len(token))}[step]
        if receipt[want[0]] < want[1]:
            raise RuntimeError(f"step {step}: import carried too little {want[0]} ({receipt})")
        if step == "long" and receipt["utxt"] < 2 * CLIP_LONG_CHARS:
            raise RuntimeError(f"step long: no full 'utxt' flavour ({receipt}); trigger 2 not exercised")
        _clip_check_replay(step, receipt, require_stub=require_stub)
        _wait_simpletext_typed_settle(driver)
        _capture(vnc, artifacts, f"02-{step}-pasted")
        if index != len(steps) - 1:
            _clip_clear_window(vnc)

    last_key = f"{len(steps) - 1}:{steps[-1]}"
    if steps[-1] == "short":
        # Guest -> host: Copy exports through the PutScrap patch to the private pasteboard.
        imported_cc = imports[last_key]["cc"]
        vnc.key("super-a")
        time.sleep(0.3)
        vnc.key("super-c")
        deadline = time.monotonic() + CLIP_IMPORT_TIMEOUT_S
        check = host_pasteboard.has_token(pb_name, token)
        while check.change_count <= imports[last_key]["host_change_count_after"] and \
                time.monotonic() < deadline:
            time.sleep(0.5)
            check = host_pasteboard.has_token(pb_name, token)
        export = {"change_count": check.change_count, "token_found": check.found,
                  "text_length": check.length}
        result["clipboard_export"] = export
        if not check.found:
            raise RuntimeError(f"guest Copy did not put the token on the host pasteboard ({export})")
        # No echo loop: a Paste now must not re-import our own export, and the host change
        # count must stay put.
        vnc.key("super-v")
        time.sleep(CLIP_ECHO_WINDOW_S)
        settled = host_pasteboard.state(pb_name).change_count
        reimports = [r for r in _clip_imports(runner.log_text()) if r["cc"] > imported_cc]
        export.update(change_count_after_paste=settled, reimports=len(reimports))
        if settled != check.change_count or reimports:
            raise RuntimeError(f"guest -> host copy echoed back ({export})")
        _wait_simpletext_typed_settle(driver)
        _capture(vnc, artifacts, "02-short-copied-pasted")
    _simpletext_save_and_quit(runner, vnc, artifacts, driver, qualified_quit=True)
    log = _shutdown(runner, vnc, artifacts, result)
    ctx["vnc"] = None
    result["host_pasteboard_after"] = host_pasteboard.state(pb_name).to_dict()
    path, data, same = _find_saved(media, SAVE_NAME)
    found = data.count(token.encode())
    result["saved_document"] = {"path": path, "same_name_paths": same, "data_bytes": len(data),
                                "token_count": found}
    # Every text step carries the token; an image-only final paste saves no text.
    if not found and steps[-1] != "image":
        raise RuntimeError(f"saved file {path} ({len(data)} bytes) lacks the pasted token")
    result["load_avg_end"] = list(os.getloadavg())
    result["verified"] = True
    _record_pass(runner, result)
    result["bootLogReceipts"] = fast_path.receipts(
        log, runner="apps-922 (clipboard)", best_effort_warning=True)
    _write_result(artifacts, result)
    sizes = " ".join(f"{k}:text={v['text']},styl={v['styl']},utxt={v['utxt']},pict={v['pict']}"
                     for k, v in imports.items())
    copy = (", guest->host copy exported without echo" if steps[-1] == "short" else "")
    print(f"CLIPBOARD-922-VERDICT: PASS host copies imported ({sizes}){copy}, saved {path} "
          f"with the token, quit to Finder, authentic Shut Down clean "
          f"vm={result.get('vm', {}).get('label', 'vm-unmeasured')} "
          f"load5={result['load_avg_start'][1]:.1f}->{result['load_avg_end'][1]:.1f} {su_tokens(result)}")
    return 0


def _verdict_prefix(lane: str) -> str:
    return {"simpletext": "SIMPLETEXT-922-VERDICT", "sound-panel": "SOUND-PANEL-922-VERDICT",
            "clipboard": "CLIPBOARD-922-VERDICT"}[lane]


def _require_ocr_text(path: Path, *needles: str) -> str:
    text = _ocr(path)
    if not any(n.casefold() in text.casefold() for n in needles):
        raise RuntimeError(f"typed text not visible (OCR saw {text!r})")
    return text


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("lane", choices=("sound-panel", "simpletext", "clipboard"))
    ap.add_argument("--artifact-dir", type=Path)
    native_nvram.add_argument(ap)
    ap.add_argument("--clipboard-steps", default=",".join(CLIP_DEFAULT_STEPS),
                    help="#3741 clipboard lane: comma-separated steps from "
                         f"{','.join(CLIP_STEPS)}, pasted in that order, repeats allowed "
                         f"(default: {','.join(CLIP_DEFAULT_STEPS)}); a final 'short' also "
                         "copies guest -> host")
    ap.add_argument("--clipboard-vm-off", action="store_true",
                    help="#3741 clipboard lane: boot with NS_M18_GUEST_VM_OFF=1 (VM-off arm)")
    ap.add_argument("--clipboard-base-arm", action="store_true",
                    help="#3741 clipboard lane: accept import receipts without the staged "
                         "replay (depth=stub), for before/after runs on a build without it")
    ap.add_argument("--guest-su-schedule", choices=SU_MODES, default="off",
                    help="#3011: 'off' (default) clears the clone's scheduled Software Update "
                         "before boot; 'as-installed' boots the clone unedited")
    args = ap.parse_args(argv)
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    artifacts = (args.artifact_dir or HERE / "artifacts" /
                 (time.strftime(f"apps922-{args.lane}-%Y%m%d-%H%M%S-") + uuid.uuid4().hex)).resolve()
    # Under the creator the parent already made artifacts/ for the device bundle alone.
    wrapped_fresh = (native_nvram.wrapped() and artifacts.is_dir()
                     and [p.name for p in artifacts.iterdir()] == ["native-nvram"])
    if artifacts.exists() and not wrapped_fresh:
        print(f"FAIL: artifact dir exists: {artifacts}")
        return 1
    if args.native_nvram == "on" and not native_nvram.wrapped():
        try:
            code = native_nvram.wrap([*raw_argv, "--artifact-dir", str(artifacts)],
                                     Path(__file__).resolve(), artifacts / "native-nvram")
        except native_nvram.Unavailable as exc:
            print(f"UNMEASURED: {args.lane}: {exc}")
            return 4
        return 4 if native_nvram.refused(code) else code
    artifacts.mkdir(parents=True, exist_ok=wrapped_fresh)
    # "vm" is filled from the boot log's published policy at Shut Down (#3451).
    result: dict = {"schema_version": 1, "lane": args.lane, "profile": PROFILE,
                    "vm": vm_policy.VmEvidence().to_dict()}
    ctx: dict = {"su_mode": args.guest_su_schedule}
    if args.lane == "clipboard":
        steps = tuple(x for x in args.clipboard_steps.split(",") if x)
        if not steps or len(steps) > 12 or any(x not in CLIP_STEPS for x in steps):
            print(f"FAIL: --clipboard-steps takes 1..12 names from {','.join(CLIP_STEPS)}")
            return 2
        ctx["clipboard_steps"] = steps
        ctx["clipboard_vm_off"] = args.clipboard_vm_off
        ctx["clipboard_require_stub"] = not args.clipboard_base_arm
    try:
        ctx["native"] = native_nvram.launch_inputs(args.native_nvram)
        result["native_nvram"] = ctx["native"].record()
        rc = {"sound-panel": run_sound_panel, "simpletext": run_simpletext,
              "clipboard": run_clipboard}[args.lane](
            artifacts, result, ctx)
        _write_result(artifacts, result)
        return rc
    except (MissingMedia, native_nvram.Unavailable, host_pasteboard.Unavailable) as exc:
        result.update(verdict="UNMEASURED", error=str(exc))
        _write_result(artifacts, result)
        print(f"UNMEASURED: {args.lane}: {exc}")
        print(f"artifacts: {artifacts}")
        return 4
    except GuestSoftwareUpdateStall as exc:
        runner = ctx.get("runner")
        if runner is not None:
            log = runner.report_log(result)
            if log is not None:
                (artifacts / "emulator.log").write_text(log)
        result.update(verdict=gsu.OUTCOME, error=str(exc))
        _write_result(artifacts, result)
        # str(exc) is gsu.explain(), which already starts with the outcome word.
        print(f"{_verdict_prefix(args.lane)}: {exc} {su_tokens(result)}")
        print(f"artifacts: {artifacts}")
        return 4
    except Exception as exc:
        runner = ctx.get("runner")
        rc = _report_failure(runner, artifacts, result, exc, label=args.lane,
                             log_name="emulator.log")
        if "guest_su_schedule" in result:
            print(f"{_verdict_prefix(args.lane)}: {result.get('verdict', 'FAIL')} {exc} "
                  f"{su_tokens(result)}")
        return rc
    finally:
        vnc = ctx.get("vnc")
        if vnc is not None:
            with suppress(Exception):
                vnc.close()
        runner = ctx.get("runner")
        work = ctx.get("work")
        if runner is not None:
            runner.stop_for_cleanup(work, result)
            receipts = (fast_path.journey_receipts(runner, runner=f"apps-922 ({args.lane})")
                        if "bootLogReceipts" not in result else None)
            if runner.guard is not None:
                _refresh_failure(runner, artifacts, result, log_name="emulator.log")
            if any(key in result for key in ("unbound_relay_cleanup", "cleanup_error",
                                             "cleanup_pending")):
                _write_result(artifacts, result)
            fast_path.publish_journey_receipts(artifacts, result, receipts)
        if work is not None and "cleanup_pending" not in result:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
